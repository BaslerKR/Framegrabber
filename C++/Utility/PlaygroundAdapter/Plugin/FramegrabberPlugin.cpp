// The Framegrabber device plugin against the Playground Plugin SDK v1.
// One Device per board: open loads the active or power-up applet when the
// board has one, and the declared sources, parameters, actions and status
// lines follow the loaded applet.
#include <Playground/DevicePlugin.h>

#include "Framegrabber.h"
#include "FramegrabberCaptureTransaction.h"
#include "FramegrabberCameraXml.h"
#include "FramegrabberGraphicsFrameAdapter.h"
#include "FramegrabberSystem.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace
{

// ---------------------------------------------------------------------------------------------
// Vendor runtime environment
// ---------------------------------------------------------------------------------------------

/** The directory of this plugin module inside its staged package. */
[[nodiscard]] std::optional<std::filesystem::path> moduleDirectory()
{
#ifdef _WIN32
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(&moduleDirectory), &module))
    {
        return std::nullopt;
    }
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(module, buffer, static_cast<DWORD>(std::size(buffer)));
    FreeLibrary(module);
    if (length == 0 || length >= std::size(buffer)) return std::nullopt;
    return std::filesystem::path(std::wstring(buffer, length)).parent_path();
#else
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(&moduleDirectory), &info) == 0 || info.dli_fname == nullptr) return std::nullopt;
    std::filesystem::path path(info.dli_fname);
    if (path.is_relative()) path = std::filesystem::absolute(path);
    return path.parent_path();
#endif
}

void setEnvironmentVariable(const std::string& name, const std::filesystem::path& value)
{
#ifdef _WIN32
    _putenv_s(name.c_str(), value.string().c_str());
#else
    ::setenv(name.c_str(), value.string().c_str(), 1);
#endif
}

void prependToEnvironmentPath(const std::string& name, const std::vector<std::filesystem::path>& directories)
{
    std::string joined;
    for (const auto& directory : directories)
    {
        if (!joined.empty()) joined += ';';
        joined += directory.string();
    }
#ifdef _WIN32
    const char* const current = std::getenv(name.c_str());
    const std::string combined = current != nullptr && *current != '\0' ? joined + ';' + current : joined;
    _putenv_s(name.c_str(), combined.c_str());
#else
    const char* const current = std::getenv(name.c_str());
    std::string combined = joined;
    for (char& separator : combined)
    {
        if (separator == ';') separator = ':';
    }
    if (current != nullptr && *current != '\0') combined += std::string(":") + current;
    ::setenv(name.c_str(), combined.c_str(), 1);
#endif
}

/**
 * Points the vendor SDK at the runtime staged with this package, once,
 * before any SDK library is used. Without a staged runtime (a development
 * build against an installed SDK) the inherited environment stays in charge.
 */
void ensureVendorEnvironment()
{
    static std::once_flag once;
    std::call_once(once, [] {
        const auto directory = moduleDirectory();
        if (!directory) return;
        const std::filesystem::path runtime = *directory / "runtime";
        const std::filesystem::path bin = runtime / "bin";
        std::error_code error;
        if (!std::filesystem::is_regular_file(bin / "BaslerFgSdkLogging.properties", error)) return;
        setEnvironmentVariable("BASLER_FG_SDK_DIR", runtime);
        setEnvironmentVariable("BASLER_FGSDK_LOGGING_CONFIG", bin / "BaslerFgSdkLogging.properties");
        const std::vector<std::filesystem::path> libraryDirectories{
            bin, bin / "plugins", runtime / "lib"};
        prependToEnvironmentPath("PATH", libraryDirectories);
#ifndef _WIN32
        prependToEnvironmentPath("LD_LIBRARY_PATH", libraryDirectories);
#endif
    });
}

// ---------------------------------------------------------------------------------------------
// Small conversions shared by parameters and actions
// ---------------------------------------------------------------------------------------------

using CoreValue = Framegrabber::ParameterValue;
using CoreLimits = Framegrabber::AppletParameterLimits;

[[nodiscard]] std::optional<std::int64_t> signedInteger(const CoreValue& value)
{
    return std::visit([](const auto& typed) -> std::optional<std::int64_t> {
        using T = std::decay_t<decltype(typed)>;
        if constexpr (std::is_same_v<T, std::uint64_t>)
        {
            if (typed > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()))
                return std::nullopt;
            return static_cast<std::int64_t>(typed);
        }
        else if constexpr (std::is_integral_v<T>)
        {
            return static_cast<std::int64_t>(typed);
        }
        else
        {
            return std::nullopt;
        }
    }, value);
}

[[nodiscard]] std::optional<double> floatingValue(const CoreValue& value)
{
    if (const auto* number = std::get_if<double>(&value)) return *number;
    return std::nullopt;
}

/** Projects numeric limits reported for one feature; inconsistent limits are dropped. */
void applyNumericLimits(playground::ParameterState& state, const CoreLimits& limits, const bool floating)
{
    if (!floating)
    {
        const auto minimum = limits.minimum ? signedInteger(*limits.minimum) : std::nullopt;
        const auto maximum = limits.maximum ? signedInteger(*limits.maximum) : std::nullopt;
        const auto increment = limits.increment ? signedInteger(*limits.increment) : std::nullopt;
        if (minimum && maximum && *minimum > *maximum) return;
        if (minimum) state.minimum = playground::ParameterValue(*minimum);
        if (maximum) state.maximum = playground::ParameterValue(*maximum);
        if (minimum && increment && *increment > 1) state.step = playground::ParameterValue(*increment);
        return;
    }
    const auto minimum = limits.minimum ? floatingValue(*limits.minimum) : std::nullopt;
    const auto maximum = limits.maximum ? floatingValue(*limits.maximum) : std::nullopt;
    const auto increment = limits.increment ? floatingValue(*limits.increment) : std::nullopt;
    if (minimum && maximum && *minimum > *maximum) return;
    if (minimum && std::isfinite(*minimum)) state.minimum = playground::ParameterValue(*minimum);
    if (maximum && std::isfinite(*maximum)) state.maximum = playground::ParameterValue(*maximum);
    if (increment && std::isfinite(*increment) && *increment > 0)
        state.step = playground::ParameterValue(*increment);
}

[[nodiscard]] bool parameterPrototypeMatches(const CoreValue& prototype,
                                             const playground::ParameterType type) noexcept
{
    switch (type)
    {
    case playground::ParameterType::Integer:
    case playground::ParameterType::Boolean:
    case playground::ParameterType::Choice:
        return std::visit([](const auto& value) {
            return std::is_integral_v<std::decay_t<decltype(value)>>;
        }, prototype);
    case playground::ParameterType::Real:
        return std::holds_alternative<double>(prototype);
    case playground::ParameterType::Text:
        return std::holds_alternative<std::string>(prototype);
    }
    return false;
}

/** Stores an exact integer in the SDK type of the prototype, refusing overflow. */
[[nodiscard]] bool assignInteger(CoreValue& prototype, const std::int64_t value)
{
    return std::visit([value](auto& typed) -> bool {
        using T = std::decay_t<decltype(typed)>;
        if constexpr (std::is_integral_v<T>)
        {
            if constexpr (std::is_signed_v<T>)
            {
                if (value < static_cast<std::int64_t>((std::numeric_limits<T>::min)())
                    || value > static_cast<std::int64_t>((std::numeric_limits<T>::max)()))
                    return false;
            }
            else
            {
                if (value < 0
                    || static_cast<std::uint64_t>(value)
                        > static_cast<std::uint64_t>((std::numeric_limits<T>::max)()))
                    return false;
            }
            typed = static_cast<T>(value);
            return true;
        }
        else
        {
            return false;
        }
    }, prototype);
}

[[nodiscard]] std::string sdkErrorText(const int code)
{
    const char* const description = Fg_getErrorDescription(nullptr, code);
    return std::string(description != nullptr && *description != '\0' ? description : "SDK error");
}

[[nodiscard]] std::filesystem::path nativeFileSystemPath(const std::string& utf8Path)
{
#ifdef _WIN32
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8Path.data(), static_cast<int>(utf8Path.size()), nullptr, 0);
    if (length <= 0) return std::filesystem::path(utf8Path);
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8Path.data(), static_cast<int>(utf8Path.size()), wide.data(), length);
    return std::filesystem::path(wide);
#else
    return std::filesystem::path(utf8Path);
#endif
}

/**
 * The narrow Fg_Init(const char*) path uses the process ANSI code page on Windows.
 * Returns an empty string with an actionable reason when the path cannot be
 * represented losslessly.
 */
[[nodiscard]] std::string sdkFilePath(const std::string& utf8Path, std::string& reason)
{
    reason.clear();
#ifdef _WIN32
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8Path.data(), static_cast<int>(utf8Path.size()), nullptr, 0);
    if (length <= 0)
    {
        reason = "The file path cannot be represented in the current Windows code page; use an ASCII-only directory.";
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8Path.data(), static_cast<int>(utf8Path.size()), wide.data(), length);
    const int narrowLength = WideCharToMultiByte(CP_ACP, 0, wide.data(), length, nullptr, 0, nullptr, nullptr);
    if (narrowLength <= 0)
    {
        reason = "The file path cannot be represented in the current Windows code page; use an ASCII-only directory.";
        return {};
    }
    std::string narrow(static_cast<std::size_t>(narrowLength), '\0');
    WideCharToMultiByte(CP_ACP, 0, wide.data(), length, narrow.data(), narrowLength, nullptr, nullptr);
    const int backLength = MultiByteToWideChar(CP_ACP, 0, narrow.data(), narrowLength, nullptr, 0);
    std::wstring back(backLength > 0 ? static_cast<std::size_t>(backLength) : 0U, L'\0');
    if (backLength > 0)
    {
        MultiByteToWideChar(CP_ACP, 0, narrow.data(), narrowLength, back.data(), backLength);
    }
    if (back != wide)
    {
        reason = "The file path cannot be represented in the current Windows code page; use an ASCII-only directory.";
        return {};
    }
    return narrow;
#else
    return utf8Path;
#endif
}

/** Native applet libraries the SDK accepts for Fg_Init, case-insensitively. */
[[nodiscard]] bool isAllowedAppletFile(const std::filesystem::path& path)
{
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](const unsigned char value) { return static_cast<char>(std::tolower(value)); });
    return extension == ".hap" || extension == ".dll" || extension == ".so";
}

[[nodiscard]] std::string lowerExtension(const std::string& path)
{
    std::string extension = std::filesystem::path(path).extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](const unsigned char value) { return static_cast<char>(std::tolower(value)); });
    return extension;
}

[[nodiscard]] std::string appletScope(const unsigned dmaIndex)
{
    return "Applet:" + std::to_string(dmaIndex);
}

[[nodiscard]] std::string transportLabel(const Framegrabber::CameraTransport transport)
{
    switch (transport)
    {
    case Framegrabber::CameraTransport::CoaXPress: return "cxp";
    case Framegrabber::CameraTransport::CameraLink: return "cl";
    case Framegrabber::CameraTransport::None: break;
    }
    return "none";
}

[[nodiscard]] std::string cameraScope(const Framegrabber::CameraTransport transport, const unsigned dmaIndex)
{
    return "Camera:" + transportLabel(transport) + ":" + std::to_string(dmaIndex);
}

[[nodiscard]] playground::ParameterType appletParameterType(const Framegrabber::AppletFeatureKind kind)
{
    using Kind = Framegrabber::AppletFeatureKind;
    switch (kind)
    {
    case Kind::Integer: return playground::ParameterType::Integer;
    case Kind::Float: return playground::ParameterType::Real;
    case Kind::Boolean: return playground::ParameterType::Boolean;
    case Kind::Enumeration: return playground::ParameterType::Choice;
    default: return playground::ParameterType::Text;
    }
}

[[nodiscard]] playground::ParameterType cameraParameterType(const std::string& tag)
{
    if (tag == "Integer" || tag == "IntReg" || tag == "MaskedIntReg")
        return playground::ParameterType::Integer;
    if (tag == "Float" || tag == "FloatReg") return playground::ParameterType::Real;
    if (tag == "Boolean") return playground::ParameterType::Boolean;
    if (tag == "Enumeration") return playground::ParameterType::Choice;
    return playground::ParameterType::Text;
}

[[nodiscard]] playground::ParameterLevel levelOf(const FramegrabberCameraXml::Visibility visibility)
{
    switch (visibility)
    {
    case FramegrabberCameraXml::Visibility::Advanced: return playground::ParameterLevel::Advanced;
    case FramegrabberCameraXml::Visibility::Expert: return playground::ParameterLevel::Expert;
    case FramegrabberCameraXml::Visibility::Hidden: return playground::ParameterLevel::Hidden;
    case FramegrabberCameraXml::Visibility::Basic: break;
    }
    return playground::ParameterLevel::Basic;
}

[[nodiscard]] std::string accessName(const Framegrabber::AppletFeatureNode& node)
{
    return node.accessName.empty() ? node.name : node.accessName;
}

/** Finds one applet feature by parameter id anywhere in a feature tree. */
[[nodiscard]] std::optional<Framegrabber::AppletFeatureNode> findInModel(
    const std::vector<Framegrabber::AppletFeatureNode>& nodes, const std::int64_t parameterId)
{
    std::vector<const Framegrabber::AppletFeatureNode*> pending;
    for (const auto& node : nodes) pending.push_back(&node);
    for (std::size_t index = 0; index < pending.size(); ++index)
    {
        const Framegrabber::AppletFeatureNode& node = *pending[index];
        if (node.kind == Framegrabber::AppletFeatureKind::Category)
        {
            for (const auto& child : node.children) pending.push_back(&child);
        }
        else if (node.parameterId == parameterId)
        {
            return node;
        }
    }
    return std::nullopt;
}

/** The catalog path a reference resolves to, or nothing outside the catalog. */
[[nodiscard]] std::optional<std::string> catalogApplet(const Framegrabber& grabber, const std::string& reference)
{
    const std::string resolved = grabber.resolveAppletReference(reference);
    if (resolved.empty()) return std::nullopt;
    for (const auto& applet : grabber.appletCatalog())
    {
        std::error_code error;
        if (applet.path == resolved
            || (std::filesystem::equivalent(nativeFileSystemPath(applet.path),
                                            nativeFileSystemPath(resolved), error)
                && !error))
        {
            return applet.path;
        }
    }
    return std::nullopt;
}

/** The bounded enum options the installed catalog offers: a unique name, else the exact path. */
[[nodiscard]] std::vector<std::string> appletOptions(const Framegrabber& grabber)
{
    std::vector<std::string> options;
    const auto catalog = grabber.appletCatalog();
    std::map<std::string, int> nameCounts;
    for (const auto& applet : catalog)
    {
        if (!applet.name.empty()) ++nameCounts[applet.name];
    }
    for (const auto& applet : catalog)
    {
        if (options.size() >= 64) break;
        std::string option;
        if (!applet.name.empty() && nameCounts[applet.name] == 1)
            option = applet.name;
        else
            option = applet.path.empty() ? applet.file : applet.path;
        if (!option.empty() && std::find(options.begin(), options.end(), option) == options.end())
            options.push_back(option);
    }
    return options;
}

[[nodiscard]] std::string argumentText(playground::ActionCall& call, const std::string& name)
{
    const playground::ParameterValue* const value = call.argument(name);
    if (value == nullptr) return {};
    const auto* const text = std::get_if<std::string>(value);
    return text != nullptr ? *text : std::string{};
}

} // namespace

// ---------------------------------------------------------------------------------------------
// One board
// ---------------------------------------------------------------------------------------------

class BoardDevice final : public playground::Device
{
public:
    explicit BoardDevice(FramegrabberSystem::BoardInfo board) : m_board(std::move(board)) {}
    ~BoardDevice() override { close(); }

    BoardDevice(const BoardDevice&) = delete;
    BoardDevice& operator=(const BoardDevice&) = delete;

protected:
    void open() override
    {
        ensureVendorEnvironment();
        m_system = std::make_unique<FramegrabberSystem>(false);
        if (!m_system->isInitialized())
            throw playground::DeviceError("Frame grabber runtime initialization failed.",
                                          playground::DeviceErrorKind::Unavailable);
        m_system->setCachedBoardInfo({m_board});
        m_grabber = m_system->addFramegrabber();
        if (m_grabber == nullptr)
            throw playground::DeviceError("Failed to create a frame grabber session.",
                                          playground::DeviceErrorKind::Failed);

        FramegrabberDetail::CaptureTransactionAccess::enableManagedCaptureMode(*m_grabber);
        FramegrabberDetail::CaptureTransactionAccess::setCaptureTransaction(
            *m_grabber, [this](const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
                               FramegrabberDetail::CaptureCopyGate& gate) { return captureFrame(descriptor, gate); });

        m_statusCallback = m_grabber->registerStatusCallback(
            [this](const Framegrabber::Status status, const bool on) {
                (void)on;
                if (status == Framegrabber::GrabbingStatus)
                {
                    parametersChanged();
                    runLater([this] {
                        if (m_isOpen.load(std::memory_order_acquire)) refreshStatus();
                    });
                }
                else if (status == Framegrabber::ConnectionStatus || status == Framegrabber::ConfigurationStatus)
                {
                    parametersChanged();
                }
            });
        m_nodeCallback = m_grabber->registerNodeUpdatedCallback(
            [this](Framegrabber::FeatureSource, Framegrabber::CameraTransport, unsigned int,
                   const std::string&) { parametersChanged(); });
        m_captureEndedCallback = m_grabber->registerCaptureEndedCallback(
            [this](unsigned int, const std::string& reason) { captureFailed(reason); });

        m_grabber->refreshAppletCatalog(boardName());
        std::string bootApplet;
        for (const auto& applet : m_grabber->appletCatalog())
        {
            if (applet.active)
            {
                bootApplet = applet.path;
                break;
            }
            if (bootApplet.empty() && applet.powerUp) bootApplet = applet.path;
        }
        if (bootApplet.empty())
        {
            // The board still opens so that an applet can be loaded.
            log(playground::LogLevel::Info,
                "The board reports no active or power-up applet to load; load one to acquire images.");
        }
        else if (!m_grabber->loadApplet(bootApplet, boardName()))
        {
            throw playground::DeviceError(errorText("The board's opening applet could not be loaded."),
                                          playground::DeviceErrorKind::Failed);
        }
        m_mcfTracking = ConfigurationTracking::Clean;

        declare();
        m_isOpen.store(true, std::memory_order_release);
        scheduleStatusPoll();
    }

    void close() override
    {
        if (m_grabber == nullptr && m_system == nullptr) return;
        m_isOpen.store(false, std::memory_order_release);
        m_stopping.store(true, std::memory_order_release);
        if (m_grabber != nullptr)
        {
            m_grabber->stop();
            FramegrabberDetail::CaptureTransactionAccess::clearCaptureTransaction(*m_grabber);
            if (m_captureEndedCallback != 0) m_grabber->deregisterCaptureEndedCallback(m_captureEndedCallback);
            if (m_nodeCallback != 0) m_grabber->deregisterNodeUpdatedCallback(m_nodeCallback);
            if (m_statusCallback != 0) m_grabber->deregisterStatusCallback(m_statusCallback);
            m_captureEndedCallback = 0;
            m_nodeCallback = 0;
            m_statusCallback = 0;
            m_grabber->close();
            m_system->removeFramegrabber(m_grabber);
            m_grabber = nullptr;
        }
        m_system.reset();
        m_cameraDeclarations.clear();
        m_appletModels.clear();
        m_declaredScopes.clear();
        m_cameraScopes.clear();
    }

    void start(const playground::CaptureMode mode) override
    {
        if (m_grabber == nullptr || !m_grabber->isOpened())
            throw playground::DeviceError("No applet is loaded.", playground::DeviceErrorKind::Unavailable);
        m_stopping.store(false, std::memory_order_release);
        m_grabber->grab(mode == playground::CaptureMode::Single ? 1U : 0U);
        if (m_grabber->isGrabbing()) return;
        // Acquisition already ended on the starting thread (for example a DMA
        // worker that could not start). A finished Single is not a failure.
        if (mode == playground::CaptureMode::Single && singleDeliveredEverywhere()) return;
        throw playground::DeviceError(errorText("Acquisition could not start."),
                                      playground::DeviceErrorKind::Failed);
    }

    void stop() override
    {
        m_stopping.store(true, std::memory_order_release);
        if (m_grabber != nullptr) m_grabber->stop();
    }

    void beforeReading() override
    {
        m_appletModels.clear();
        if (m_grabber == nullptr || !m_grabber->isOpened()) return;
        for (int dma = 0; dma < m_dmaCount; ++dma)
        {
            refreshAppletModel(static_cast<unsigned>(dma));
        }
    }

private:
    using Outcome = FramegrabberDetail::CaptureTransactionOutcome;
    enum class ConfigurationTracking { Clean, Modified, Unknown };

    [[nodiscard]] std::string boardName() const { return m_board.displayName(); }
    [[nodiscard]] bool isOpened() const { return m_grabber != nullptr && m_grabber->isOpened(); }

    [[nodiscard]] std::string errorText(const std::string& fallback) const
    {
        if (m_grabber == nullptr) return fallback;
        const auto error = m_grabber->lastError();
        if (!error.message.empty()) return error.message;
        return fallback;
    }

    void refuseWhileGrabbing() const
    {
        if (m_grabber != nullptr && m_grabber->isGrabbing())
            throw playground::DeviceError("Stop acquisition explicitly first.",
                                          playground::DeviceErrorKind::Busy);
    }

    [[nodiscard]] bool singleDeliveredEverywhere() const
    {
        if (m_grabber == nullptr || m_dmaCount <= 0) return false;
        const auto statistics = m_grabber->acquisitionStatistics();
        if (static_cast<int>(statistics.size()) < m_dmaCount) return false;
        return std::all_of(statistics.begin(), statistics.begin() + m_dmaCount,
                           [](const Framegrabber::ChannelStatistics& channel) { return channel.delivered >= 1; });
    }

    // Frames ------------------------------------------------------------------

    [[nodiscard]] Outcome captureFrame(const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
                                       FramegrabberDetail::CaptureCopyGate& gate)
    {
        if (m_stopping.load(std::memory_order_acquire)) return Outcome::AbortedStop;
        const std::string where = "DMA(" + std::to_string(descriptor.dmaIndex) + ") ";
        try
        {
            auto builder = frameBuilder();
            std::string failure;
            const auto outcome = FramegrabberGraphicsFrameAdapter::buildFrame(builder, descriptor, gate, &failure);
            using BuildOutcome = FramegrabberGraphicsFrameAdapter::FrameBuildOutcome;
            if (outcome == BuildOutcome::Unusable)
            {
                frameFailed(where + failure, descriptor.dmaIndex);
                return Outcome::DroppedInvalidOrFailed;
            }
            if (outcome == BuildOutcome::StorageRefused)
            {
                // Publishing reports the refusal; deliver() counts it and ends Single with its reason.
                (void)deliver(builder.publish(), descriptor.dmaIndex);
                return Outcome::DroppedStorageRefused;
            }
            if (outcome == BuildOutcome::CopyDropped)
            {
                if (m_stopping.load(std::memory_order_acquire)) return Outcome::AbortedStop;
                log(playground::LogLevel::Warning,
                    where + "frame dropped because its buffer was overwritten during the copy.");
                return Outcome::DroppedInvalidOrFailed;
            }
            auto published = builder.publish();
            if (!published)
            {
                (void)deliver(published, descriptor.dmaIndex);
                switch (published.error())
                {
                case GraphicsFrameError::NoReadyCredit:
                case GraphicsFrameError::ClassRefused:
                case GraphicsFrameError::ClassNotPrepared:
                case GraphicsFrameError::Capacity:
                    return Outcome::DroppedStorageRefused;
                default:
                    return Outcome::DroppedInvalidOrFailed;
                }
            }
            if (deliver(published, descriptor.dmaIndex)) return Outcome::Delivered;
            return m_stopping.load(std::memory_order_acquire) ? Outcome::AbortedStop
                                                              : Outcome::DroppedStorageRefused;
        }
        catch (const std::exception& error)
        {
            frameFailed(where + "frame failed: " + error.what(), descriptor.dmaIndex);
            return Outcome::DroppedInvalidOrFailed;
        }
        catch (...)
        {
            frameFailed(where + "frame failed with an unknown exception.", descriptor.dmaIndex);
            return Outcome::DroppedInvalidOrFailed;
        }
    }

    // Declaration -----------------------------------------------------------

    void declare()
    {
        for (const std::string& scope : m_declaredScopes) removeParameters(scope);
        m_declaredScopes.clear();
        m_cameraDeclarations.clear();
        m_appletModels.clear();

        m_dmaCount = isOpened() ? m_grabber->getDMACount() : 0;
        std::vector<playground::DeviceSource> sources;
        for (int dma = 0; dma < m_dmaCount; ++dma)
        {
            sources.push_back({"dma." + std::to_string(dma), "DMA " + std::to_string(dma)});
        }
        setSources(std::move(sources));
        const std::string unavailable = m_dmaCount > 0 ? std::string{} : "No applet is loaded.";
        setCaptureUnavailable(playground::CaptureMode::Live, unavailable);
        setCaptureUnavailable(playground::CaptureMode::Single, unavailable);

        if (m_dmaCount > 0)
        {
            declareAppletParameters();
            declareCameraParameters();
        }
        addActions();
        refreshStatus();
    }

    const std::vector<Framegrabber::AppletFeatureNode>& refreshAppletModel(const unsigned dmaIndex)
    {
        auto& model = m_appletModels[dmaIndex];
        model = m_grabber->getAppletFeatureModel(dmaIndex);
        return model;
    }

    [[nodiscard]] std::optional<Framegrabber::AppletFeatureNode> findAppletNode(const unsigned dmaIndex,
                                                                                const std::int64_t parameterId)
    {
        if (const auto cached = m_appletModels.find(dmaIndex); cached != m_appletModels.end())
        {
            if (auto found = findInModel(cached->second, parameterId)) return found;
        }
        return findInModel(refreshAppletModel(dmaIndex), parameterId);
    }

    void declareAppletParameters()
    {
        for (int dma = 0; dma < m_dmaCount; ++dma)
        {
            const auto dmaIndex = static_cast<unsigned>(dma);
            const std::string scope = appletScope(dmaIndex);
            m_declaredScopes.push_back(scope);
            const auto model = refreshAppletModel(dmaIndex);
            std::vector<std::string> path;
            const std::function<void(const std::vector<Framegrabber::AppletFeatureNode>&)> flatten =
                [&](const std::vector<Framegrabber::AppletFeatureNode>& nodes) {
                    for (const auto& node : nodes)
                    {
                        if (node.kind == Framegrabber::AppletFeatureKind::Category)
                        {
                            const std::string segment = node.displayName.empty() ? node.name : node.displayName;
                            if (path.size() < 8 && !segment.empty() && segment.size() <= 96)
                            {
                                path.push_back(segment);
                                flatten(node.children);
                                path.pop_back();
                            }
                            continue;
                        }
                        using Kind = Framegrabber::AppletFeatureKind;
                        if (node.kind != Kind::Integer && node.kind != Kind::Float
                            && node.kind != Kind::Boolean && node.kind != Kind::String
                            && node.kind != Kind::Enumeration && node.kind != Kind::Command)
                        {
                            continue;
                        }
                        const std::string name = accessName(node);
                        const std::int64_t parameterId = node.parameterId;
                        const Kind kind = node.kind;
                        playground::Parameter parameter;
                        parameter.name = name;
                        parameter.type = appletParameterType(kind);
                        parameter.displayName = node.displayName.empty() ? name : node.displayName;
                        parameter.description = node.description.empty() ? node.toolTip : node.description;
                        parameter.group = path;
                        parameter.scope = scope;
                        if (kind == Kind::Command)
                        {
                            addCommand(std::move(parameter),
                                       [this, dmaIndex, parameterId] {
                                           executeAppletCommand(dmaIndex, parameterId);
                                       },
                                       [this, dmaIndex, parameterId, kind] {
                                           return readAppletCommandState(dmaIndex, parameterId, kind);
                                       });
                        }
                        else
                        {
                            addParameter(std::move(parameter),
                                         [this, dmaIndex, parameterId, kind] {
                                             return readAppletParameter(dmaIndex, parameterId, kind);
                                         },
                                         [this, dmaIndex, parameterId, kind, name](const playground::ParameterValue& value) {
                                             writeAppletParameter(dmaIndex, parameterId, kind, name, value);
                                         });
                        }
                    }
                };
            flatten(model);
        }
    }

    void declareCameraParameters()
    {
        m_cameraScopes.clear();
        if (m_grabber == nullptr) return;
        for (const auto& capability : m_grabber->cameraControlCapabilities())
        {
            if (!capability.canReadFeatures || capability.transport == Framegrabber::CameraTransport::None) continue;
            for (const auto& camera : m_grabber->getCachedCameraList(capability.transport))
            {
                if (!camera.connected) continue;
                const std::string scope = cameraScope(capability.transport, camera.dmaIndex);
                m_cameraScopes.push_back(scope);
                m_declaredScopes.push_back(scope);
                const auto declarations = cameraDeclarations(capability.transport, camera.dmaIndex);
                if (!declarations) continue;
                for (const auto& declaration : *declarations)
                {
                    playground::Parameter parameter;
                    parameter.name = declaration.name;
                    parameter.type = cameraParameterType(declaration.tag);
                    parameter.displayName = declaration.displayName;
                    parameter.description = declaration.description;
                    parameter.unit = declaration.unit;
                    parameter.group = declaration.categoryPath;
                    parameter.level = levelOf(declaration.visibility);
                    parameter.scope = scope;
                    if (declaration.tag == "Command")
                    {
                        addCommand(std::move(parameter),
                                   [this, capability, camera, declaration] {
                                       executeCameraCommand(capability.transport, camera.dmaIndex, declaration);
                                   },
                                   [this, capability, camera, declaration] {
                                       return readCameraParameter(capability.transport, camera.dmaIndex, declaration);
                                   });
                    }
                    else
                    {
                        addParameter(std::move(parameter),
                                     [this, capability, camera, declaration] {
                                         return readCameraParameter(capability.transport, camera.dmaIndex, declaration);
                                     },
                                     [this, capability, camera, declaration](const playground::ParameterValue& value) {
                                         writeCameraParameter(capability.transport, camera.dmaIndex, declaration, value);
                                     });
                    }
                }
            }
        }
    }

    [[nodiscard]] std::shared_ptr<const std::vector<FramegrabberCameraXml::Declaration>> cameraDeclarations(
        const Framegrabber::CameraTransport transport, const unsigned dmaIndex)
    {
        const std::string scope = cameraScope(transport, dmaIndex);
        const auto cached = m_cameraDeclarations.find(scope);
        if (cached != m_cameraDeclarations.end()) return cached->second;
        auto declarations = std::make_shared<const std::vector<FramegrabberCameraXml::Declaration>>();
        if (m_grabber != nullptr)
        {
            const std::string xml = m_grabber->getCameraFeatureXml(transport, dmaIndex);
            if (!xml.empty())
            {
                declarations = std::make_shared<const std::vector<FramegrabberCameraXml::Declaration>>(
                    FramegrabberCameraXml::parseDeclarations(xml));
            }
        }
        m_cameraDeclarations.emplace(scope, declarations);
        return declarations;
    }

    // Applet parameter access -------------------------------------------------

    [[nodiscard]] playground::ParameterState readAppletParameter(
        const unsigned dmaIndex, const std::int64_t parameterId, const Framegrabber::AppletFeatureKind kind)
    {
        playground::ParameterState state;
        using Kind = Framegrabber::AppletFeatureKind;
        const auto node = findAppletNode(dmaIndex, parameterId);
        if (!node || node->parameterId < 0)
        {
            state.unavailableReason = node ? "The parameter is not accessible in the current applet state."
                                           : "The applet description does not bind this feature to a parameter.";
            return state;
        }
        if (!node->readable && !node->writable)
        {
            state.unavailableReason = "The parameter is not accessible in the current applet state.";
            return state;
        }
        state.readable = node->readable;
        state.writable = node->writable;
        if (kind == Kind::Enumeration)
        {
            for (const auto& entry : node->enumEntries) state.choices.push_back(entry.name);
        }
        if (kind == Kind::Integer || kind == Kind::Float)
        {
            applyNumericLimits(state, m_grabber->getAppletParameterLimits(parameterId, dmaIndex),
                               kind == Kind::Float);
        }
        if (!state.readable) return state;

        CoreValue value = std::int64_t{0};
        if (!m_grabber->getAppletParameterById(parameterId, dmaIndex, value, true))
        {
            state.readable = false;
            state.value.reset();
            state.unavailableReason = "The SDK could not read the parameter.";
            return state;
        }
        const auto fail = [&state](const std::string& reason) {
            state.readable = false;
            state.value.reset();
            state.unavailableReason = reason;
        };
        switch (kind)
        {
        case Kind::Integer:
            if (const auto number = signedInteger(value)) state.value = *number;
            else fail("The value is not representable as a signed 64-bit integer.");
            break;
        case Kind::Boolean:
            if (const auto number = signedInteger(value)) state.value = *number != 0;
            else fail("The boolean parameter has a non-integer SDK type.");
            break;
        case Kind::Float:
            if (const auto number = floatingValue(value); number && std::isfinite(*number))
                state.value = *number;
            else if (const auto integral = signedInteger(value))
                state.value = static_cast<double>(*integral);
            else
                fail("Non-finite numeric observation.");
            break;
        case Kind::String:
            if (const auto* text = std::get_if<std::string>(&value)) state.value = *text;
            else fail("The string parameter has a non-string SDK type.");
            break;
        case Kind::Enumeration:
        {
            const auto number = signedInteger(value);
            bool found = false;
            for (const auto& entry : node->enumEntries)
            {
                if (number && entry.value == *number)
                {
                    state.value = entry.name;
                    found = true;
                    break;
                }
            }
            if (!found) fail("The current value is not a declared enumeration entry.");
            break;
        }
        case Kind::Command:
            break;
        default:
            break;
        }
        return state;
    }

    [[nodiscard]] playground::ParameterState readAppletCommandState(
        const unsigned dmaIndex, const std::int64_t parameterId, const Framegrabber::AppletFeatureKind)
    {
        playground::ParameterState state;
        const auto node = findAppletNode(dmaIndex, parameterId);
        if (!node || node->parameterId < 0)
        {
            state.unavailableReason = "The applet description does not bind this feature to a parameter.";
            return state;
        }
        state.writable = node->writable;
        if (!state.writable)
            state.unavailableReason = "The parameter is not accessible in the current applet state.";
        return state;
    }

    void writeAppletParameter(const unsigned dmaIndex, const std::int64_t parameterId,
                              const Framegrabber::AppletFeatureKind kind, const std::string& name,
                              const playground::ParameterValue& value)
    {
        using Kind = Framegrabber::AppletFeatureKind;
        const auto node = findAppletNode(dmaIndex, parameterId);
        if (!node)
            throw playground::DeviceError("Parameter was not found.", playground::DeviceErrorKind::NotFound);
        const auto prototype = m_grabber->appletParameterPrototype(parameterId, dmaIndex);
        if (!prototype)
        {
            throw playground::DeviceError(
                isOpened() ? "The SDK parameter type is not supported."
                           : "The applet closed before the SDK parameter type was resolved.",
                isOpened() ? playground::DeviceErrorKind::Failed : playground::DeviceErrorKind::Disconnected);
        }
        const playground::ParameterType type = appletParameterType(kind);
        if (!parameterPrototypeMatches(*prototype, type))
            throw playground::DeviceError("The SDK parameter type does not match the descriptor kind.",
                                          playground::DeviceErrorKind::Failed);
        CoreValue sdkValue = *prototype;
        bool converted = true;
        switch (kind)
        {
        case Kind::Integer:
            converted = assignInteger(sdkValue, std::get<std::int64_t>(value));
            break;
        case Kind::Boolean:
            converted = assignInteger(sdkValue, std::get<bool>(value) ? 1 : 0);
            break;
        case Kind::Enumeration:
        {
            converted = false;
            const std::string& entryName = std::get<std::string>(value);
            for (const auto& entry : node->enumEntries)
            {
                if (entry.name == entryName)
                {
                    converted = assignInteger(sdkValue, entry.value);
                    break;
                }
            }
            break;
        }
        case Kind::Float:
            if (auto* number = std::get_if<double>(&sdkValue)) *number = std::get<double>(value);
            else converted = false;
            break;
        case Kind::String:
            if (auto* text = std::get_if<std::string>(&sdkValue)) *text = std::get<std::string>(value);
            else converted = false;
            break;
        default:
            converted = false;
            break;
        }
        if (!converted)
            throw playground::DeviceError("The value is not representable by the SDK parameter type.",
                                          playground::DeviceErrorKind::InvalidValue);
        int sdkResult = 0;
        if (!m_grabber->setAppletParameterById(parameterId, dmaIndex, sdkValue, true, false, &sdkResult))
        {
            throw playground::DeviceError(
                "The SDK rejected the write: " + sdkErrorText(sdkResult) + " (" + std::to_string(sdkResult) + ").",
                playground::DeviceErrorKind::Failed);
        }
        (void)name;
        trackMcfModified();
    }

    void executeAppletCommand(const unsigned dmaIndex, const std::int64_t parameterId)
    {
        if (!findAppletNode(dmaIndex, parameterId))
            throw playground::DeviceError("Parameter was not found.", playground::DeviceErrorKind::NotFound);
        int sdkResult = 0;
        if (!m_grabber->executeAppletCommandById(dmaIndex, parameterId, &sdkResult))
        {
            throw playground::DeviceError(
                "The SDK rejected the command: " + sdkErrorText(sdkResult) + " (" + std::to_string(sdkResult) + ").",
                playground::DeviceErrorKind::Failed);
        }
        trackMcfModified();
    }

    void trackMcfModified()
    {
        if (!isOpened() || m_grabber->configurationPath().empty()) return;
        if (m_mcfTracking != ConfigurationTracking::Unknown) m_mcfTracking = ConfigurationTracking::Modified;
        refreshStatus();
    }

    // Camera parameter access -------------------------------------------------

    [[nodiscard]] std::optional<bool> readCameraGate(const Framegrabber::CameraTransport transport,
                                                     const unsigned dmaIndex, const std::string& feature)
    {
        CoreValue current = std::uint32_t{0};
        if (!m_grabber->getCameraFeature(transport, dmaIndex, feature, current)) return std::nullopt;
        const auto boolean = signedInteger(current);
        if (!boolean) return std::nullopt;
        return *boolean != 0;
    }

    struct CameraGates
    {
        bool implemented = true;
        bool locked = false;
        bool available = true;
        std::string error;
    };

    [[nodiscard]] CameraGates cameraGates(const Framegrabber::CameraTransport transport, const unsigned dmaIndex,
                                          const FramegrabberCameraXml::Declaration& declaration)
    {
        CameraGates gates;
        if (!declaration.implementedFeature.empty())
        {
            if (const auto value = readCameraGate(transport, dmaIndex, declaration.implementedFeature))
                gates.implemented = *value;
            else
                gates.error = "The camera implementation state could not be read.";
        }
        if (gates.error.empty() && gates.implemented && !declaration.lockedFeature.empty())
        {
            if (const auto value = readCameraGate(transport, dmaIndex, declaration.lockedFeature))
                gates.locked = *value;
            else
                gates.error = "The camera lock state could not be read.";
        }
        gates.available = gates.implemented;
        if (gates.error.empty() && gates.implemented && !declaration.availableFeature.empty())
        {
            if (const auto value = readCameraGate(transport, dmaIndex, declaration.availableFeature))
                gates.available = *value;
            else
                gates.error = "The camera availability state could not be read.";
        }
        return gates;
    }

    [[nodiscard]] playground::ParameterState readCameraParameter(
        const Framegrabber::CameraTransport transport, const unsigned dmaIndex,
        const FramegrabberCameraXml::Declaration& declaration)
    {
        playground::ParameterState state;
        const bool isCommand = declaration.tag == "Command";
        const playground::ParameterType type = cameraParameterType(declaration.tag);
        const CameraGates gates = cameraGates(transport, dmaIndex, declaration);
        if (!gates.error.empty())
        {
            state.unavailableReason = gates.error;
            return state;
        }
        const std::string mode = trimmedCopy(declaration.accessMode);
        const bool readableMode = mode.empty() || mode == "RW" || mode == "RO";
        const bool writableMode = (mode.empty() || mode == "RW" || mode == "WO")
            && !(m_grabber != nullptr && m_grabber->isGrabbing());
        state.readable = gates.available && readableMode && !isCommand;
        state.writable = gates.available && writableMode && !gates.locked;
        const bool usable = gates.available && (state.readable || state.writable || (isCommand && writableMode && !gates.locked));
        if (!gates.available)
            state.unavailableReason = "The device reports this feature as unavailable.";
        else if (!usable)
            state.unavailableReason = "The camera does not allow this feature in its current access mode.";

        if (type == playground::ParameterType::Choice) state.choices = declaration.enumEntries;
        if (gates.available && (state.readable || state.writable)
            && (type == playground::ParameterType::Integer || type == playground::ParameterType::Real))
        {
            applyNumericLimits(state,
                               m_grabber->getCameraFeatureLimits(transport, dmaIndex, declaration.name,
                                                                 type == playground::ParameterType::Real),
                               type == playground::ParameterType::Real);
        }
        if (isCommand || !state.readable) return state;

        CoreValue value = std::int64_t{0};
        if (type == playground::ParameterType::Real) value = 0.0;
        else if (type == playground::ParameterType::Text || type == playground::ParameterType::Choice)
            value = std::string{};
        else if (type == playground::ParameterType::Boolean)
            value = std::uint32_t{0};
        if (!m_grabber->getCameraFeature(transport, dmaIndex, declaration.name, value))
        {
            state.readable = false;
            state.value.reset();
            state.unavailableReason = "The SDK could not read the camera feature.";
            return state;
        }
        const auto fail = [&state](const std::string& reason) {
            state.readable = false;
            state.value.reset();
            state.unavailableReason = reason;
        };
        switch (type)
        {
        case playground::ParameterType::Integer:
            if (const auto number = signedInteger(value)) state.value = *number;
            else fail("The value is not representable as a signed 64-bit integer.");
            break;
        case playground::ParameterType::Boolean:
            if (const auto number = signedInteger(value)) state.value = *number != 0;
            else fail("The boolean feature has a non-integer SDK type.");
            break;
        case playground::ParameterType::Real:
            if (const auto number = floatingValue(value); number && std::isfinite(*number))
                state.value = *number;
            else if (const auto integral = signedInteger(value))
                state.value = static_cast<double>(*integral);
            else
                fail("Non-finite numeric observation.");
            break;
        case playground::ParameterType::Text:
            if (const auto* text = std::get_if<std::string>(&value)) state.value = *text;
            else fail("The string feature has a non-string SDK type.");
            break;
        case playground::ParameterType::Choice:
            if (const auto* entry = std::get_if<std::string>(&value)) state.value = *entry;
            else fail("The enumeration feature has a non-string SDK type.");
            break;
        }
        return state;
    }

    static std::string trimmedCopy(const std::string& text)
    {
        const std::size_t first = text.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return {};
        const std::size_t last = text.find_last_not_of(" \t\r\n");
        return text.substr(first, last - first + 1);
    }

    void checkCameraWritable(const Framegrabber::CameraTransport transport, const unsigned dmaIndex,
                             const FramegrabberCameraXml::Declaration& declaration)
    {
        const CameraGates gates = cameraGates(transport, dmaIndex, declaration);
        if (!gates.error.empty())
            throw playground::DeviceError(gates.error, playground::DeviceErrorKind::Failed);
        if (!gates.available)
            throw playground::DeviceError("The device reports this feature as unavailable.",
                                          playground::DeviceErrorKind::Unavailable);
        if (gates.locked)
            throw playground::DeviceError("The camera reports this feature as locked.",
                                          playground::DeviceErrorKind::Unavailable);
        const std::string mode = trimmedCopy(declaration.accessMode);
        const bool writableMode = mode.empty() || mode == "RW" || mode == "WO";
        if (!writableMode)
            throw playground::DeviceError("The camera does not allow writing this feature in its current access mode.",
                                          playground::DeviceErrorKind::InvalidValue);
    }

    void writeCameraParameter(const Framegrabber::CameraTransport transport, const unsigned dmaIndex,
                              const FramegrabberCameraXml::Declaration& declaration,
                              const playground::ParameterValue& value)
    {
        checkCameraWritable(transport, dmaIndex, declaration);
        const playground::ParameterType type = cameraParameterType(declaration.tag);
        CoreValue sdkValue = std::int64_t{0};
        const auto require = [](const bool condition, const char* message) {
            if (!condition) throw playground::DeviceError(message, playground::DeviceErrorKind::InvalidValue);
        };
        switch (type)
        {
        case playground::ParameterType::Integer:
            require(std::holds_alternative<std::int64_t>(value), "The value is not an integer.");
            sdkValue = std::get<std::int64_t>(value);
            break;
        case playground::ParameterType::Boolean:
            require(std::holds_alternative<bool>(value), "The value is not a boolean.");
            sdkValue = std::int64_t(std::get<bool>(value) ? 1 : 0);
            break;
        case playground::ParameterType::Real:
            require(std::holds_alternative<double>(value), "The value is not a number.");
            sdkValue = std::get<double>(value);
            break;
        case playground::ParameterType::Text:
        case playground::ParameterType::Choice:
            require(std::holds_alternative<std::string>(value), "The value is not text.");
            sdkValue = std::get<std::string>(value);
            break;
        }
        if (!m_grabber->setCameraFeature(transport, dmaIndex, declaration.name, sdkValue, true))
            throw playground::DeviceError("The SDK rejected the camera write.", playground::DeviceErrorKind::Failed);
    }

    void executeCameraCommand(const Framegrabber::CameraTransport transport, const unsigned dmaIndex,
                              const FramegrabberCameraXml::Declaration& declaration)
    {
        checkCameraWritable(transport, dmaIndex, declaration);
        if (!m_grabber->executeCameraCommand(transport, dmaIndex, declaration.name))
            throw playground::DeviceError("The SDK rejected the camera command.", playground::DeviceErrorKind::Failed);
    }

    // Actions -----------------------------------------------------------------

    void addActions()
    {
        const std::vector<std::string> options = m_grabber != nullptr ? appletOptions(*m_grabber)
                                                                      : std::vector<std::string>{};
        const auto appletArgument = [&options](const bool required) {
            playground::ActionArgument argument;
            argument.name = "applet";
            argument.type = playground::ParameterType::Choice;
            argument.displayName = "Applet";
            argument.description = "An installed applet, selected by its catalog name or path.";
            argument.required = required;
            argument.choices = options;
            return argument;
        };
        const auto fileArgument = [](const std::string& name, const std::string& displayName,
                                     const std::string& description, const playground::ParameterEditor editor,
                                     const std::vector<std::string>& patterns) {
            playground::ActionArgument argument;
            argument.name = name;
            argument.type = playground::ParameterType::Text;
            argument.displayName = displayName;
            argument.description = description;
            argument.required = true;
            argument.editor = editor;
            argument.filePatterns = patterns;
            return argument;
        };

        {
            playground::Action action;
            action.name = "framegrabber.state";
            action.displayName = "Frame grabber state";
            action.description = "Observe the loaded board/applet, last SDK error and per-DMA acquisition counters.";
            action.changesDevice = false;
            addAction(std::move(action), [this](playground::ActionCall& call) { fillState(call); });
        }
        {
            playground::Action action;
            action.name = "framegrabber.applets";
            action.displayName = "Loadable applets";
            action.description = "Copy the applets the SDK enumerated as loadable for this board.";
            action.changesDevice = false;
            addAction(std::move(action), [this](playground::ActionCall& call) { fillApplets(call); });
        }
        {
            playground::Action action;
            action.name = "framegrabber.applet-load";
            action.displayName = "Load applet";
            action.description =
                "Initialize the board with an installed applet selected by an enumerated unique name or path "
                "(Fg_Init). Acquisition must be stopped.";
            action.icon = "plug-connected";
            action.arguments = {appletArgument(true)};
            addAction(std::move(action), [this](playground::ActionCall& call) {
                refuseWhileGrabbing();
                const std::string applet = argumentText(call, "applet");
                if (!catalogApplet(*m_grabber, applet))
                {
                    throw playground::DeviceError(
                        "Only applets listed by framegrabber.applets can be loaded; '" + applet
                            + "' is not in the installed catalog for this board.",
                        playground::DeviceErrorKind::InvalidValue);
                }
                call.progress(0, 1, "Loading applet '" + applet + "'.");
                if (!m_grabber->loadApplet(applet, boardName()))
                    throw playground::DeviceError(errorText("Failed to load the applet."),
                                                  playground::DeviceErrorKind::Failed);
                call.progress(1, 1, "Loading applet '" + applet + "'.");
                afterAppletReplaced();
                fillState(call);
            });
        }
        {
            playground::Action action;
            action.name = "framegrabber.applet-load-file";
            action.displayName = "Load applet file";
            action.description =
                "Initialize the board with an applet file chosen in a file dialog (Fg_Init). The path must "
                "exist and end in .hap, .dll or .so. Acquisition must be stopped.";
            action.icon = "opened-folder";
            action.arguments = {fileArgument("appletFile", "Applet file", "The applet file to load.",
                                             playground::ParameterEditor::OpenFile,
                                             {"Applet libraries (*.hap *.dll *.so)", "All files (*)"})};
            addAction(std::move(action), [this](playground::ActionCall& call) {
                refuseWhileGrabbing();
                const std::string appletFile = argumentText(call, "appletFile");
                const std::filesystem::path path = nativeFileSystemPath(appletFile);
                std::error_code error;
                const bool exists = std::filesystem::is_regular_file(path, error) && !error;
                std::string reason;
                const std::string sdkPath = sdkFilePath(appletFile, reason);
                if (!isAllowedAppletFile(path))
                    throw playground::DeviceError("Unsupported applet file extension: use .hap, .dll or .so.",
                                                  playground::DeviceErrorKind::InvalidValue);
                if (!exists)
                    throw playground::DeviceError("The applet file does not exist: " + appletFile + ".",
                                                  playground::DeviceErrorKind::InvalidValue);
                if (!reason.empty())
                    throw playground::DeviceError(reason, playground::DeviceErrorKind::InvalidValue);
                call.progress(0, 1, "Loading applet '" + appletFile + "'.");
                if (!m_grabber->loadApplet(sdkPath, boardName()))
                    throw playground::DeviceError(errorText("Failed to load the applet from '" + appletFile + "'."),
                                                  playground::DeviceErrorKind::Failed);
                call.progress(1, 1, "Loading applet '" + appletFile + "'.");
                afterAppletReplaced();
                fillState(call);
            });
        }
        {
            playground::Action action;
            action.name = "framegrabber.configuration-load";
            action.displayName = "Load configuration";
            action.description =
                "Apply an .mcf file: Fg_InitConfig, or Fg_loadConfig when its applet is loaded. An applet "
                "argument selects an installed applet that replaces the MCF applet reference.";
            action.icon = "opened-folder";
            action.arguments = {
                fileArgument("configuration", "Configuration", "The .mcf file to apply.",
                             playground::ParameterEditor::OpenFile, {"*.mcf"}),
                appletArgument(false)};
            addAction(std::move(action), [this](playground::ActionCall& call) { loadConfiguration(call); });
        }
        {
            playground::Action action;
            action.name = "framegrabber.configuration-save";
            action.displayName = "Save configuration";
            action.description =
                "Write the current applet parameters to an .mcf file (Fg_saveConfig) on the host file system.";
            action.icon = "save";
            action.arguments = {fileArgument("configuration", "Configuration", "The .mcf file to write.",
                                             playground::ParameterEditor::SaveFile, {"*.mcf"})};
            addAction(std::move(action), [this](playground::ActionCall& call) {
                refuseWhileGrabbing();
                if (!isOpened())
                    throw playground::DeviceError("No applet is loaded.", playground::DeviceErrorKind::Unavailable);
                const std::string configurationText = argumentText(call, "configuration");
                std::string reason;
                const std::string configuration = sdkFilePath(configurationText, reason);
                if (!reason.empty())
                    throw playground::DeviceError(reason, playground::DeviceErrorKind::InvalidValue);
                if (lowerExtension(configurationText) != ".mcf")
                    throw playground::DeviceError("Configuration files must use the .mcf extension.",
                                                  playground::DeviceErrorKind::InvalidValue);
                if (!m_grabber->saveConfiguration(configuration))
                    throw playground::DeviceError(errorText("Failed to save the configuration."),
                                                  playground::DeviceErrorKind::Failed);
                m_mcfTracking = ConfigurationTracking::Clean;
                refreshStatus();
                fillState(call);
            });
        }
        {
            playground::Action action;
            action.name = "framegrabber.cameras";
            action.displayName = "CoaXPress cameras";
            action.description = "Copy the cameras found by the last CXP discovery.";
            action.changesDevice = false;
            addAction(std::move(action), [this](playground::ActionCall& call) { fillCameras(call); });
        }
        {
            playground::Action action;
            action.name = "framegrabber.cameras-refresh";
            action.displayName = "Rediscover cameras";
            action.description =
                "Restart CXP discovery and reconnect cameras; topology mismatches are reported.";
            action.icon = "cameras";
            addAction(std::move(action), [this](playground::ActionCall& call) {
                refuseWhileGrabbing();
                if (!isOpened())
                    throw playground::DeviceError("No applet is loaded.", playground::DeviceErrorKind::Unavailable);
                const bool refreshed = m_grabber->refreshCameras(Framegrabber::CameraTransport::CoaXPress);
                const auto discovery = m_grabber->lastCameraDiscovery();
                if (!refreshed && !discovery.topologyMismatch)
                {
                    const std::string message = discovery.message.empty()
                        ? "CXP camera discovery failed."
                        : discovery.message + " (" + std::to_string(discovery.sdkResult) + ").";
                    throw playground::DeviceError(message, playground::DeviceErrorKind::Unavailable);
                }
                for (const std::string& scope : m_cameraScopes) removeParameters(scope);
                m_declaredScopes.erase(std::remove_if(m_declaredScopes.begin(), m_declaredScopes.end(),
                                                      [this](const std::string& scope) {
                                                          return std::find(m_cameraScopes.begin(), m_cameraScopes.end(),
                                                                         scope) != m_cameraScopes.end();
                                                      }),
                                       m_declaredScopes.end());
                m_cameraDeclarations.clear();
                declareCameraParameters();
                fillCameras(call);
            });
        }
    }

    void afterAppletReplaced()
    {
        m_mcfTracking = ConfigurationTracking::Clean;
        declare();
    }

    void loadConfiguration(playground::ActionCall& call)
    {
        refuseWhileGrabbing();
        const std::string configurationText = argumentText(call, "configuration");
        std::string reason;
        const std::string configuration = sdkFilePath(configurationText, reason);
        if (!reason.empty())
            throw playground::DeviceError(reason, playground::DeviceErrorKind::InvalidValue);
        if (lowerExtension(configurationText) != ".mcf")
            throw playground::DeviceError("Select an existing .mcf configuration file.",
                                          playground::DeviceErrorKind::InvalidValue);
        std::error_code error;
        if (std::filesystem::path(nativeFileSystemPath(configurationText)).is_absolute()
            && !std::filesystem::is_regular_file(nativeFileSystemPath(configurationText), error))
        {
            throw playground::DeviceError("The configuration file does not exist: " + configurationText + ".",
                                          playground::DeviceErrorKind::InvalidValue);
        }
        std::string applet = argumentText(call, "applet");
        if (applet.empty())
        {
            const std::string configured = m_grabber->appletPathFromConfiguration(configuration, boardName());
            if (!configured.empty() && !catalogApplet(*m_grabber, configured))
            {
                const std::vector<std::string> options = appletOptions(*m_grabber);
                if (options.empty())
                {
                    throw playground::DeviceError(
                        "The configuration does not reference an applet listed by framegrabber.applets, and no "
                        "installed applet can be selected.",
                        playground::DeviceErrorKind::InvalidValue);
                }
                call.ask("applet",
                         "The configuration references an applet that is not installed; choose an installed applet.",
                         options);
            }
        }
        else if (!catalogApplet(*m_grabber, applet))
        {
            throw playground::DeviceError(
                "Only applets listed by framegrabber.applets can be loaded; '" + applet
                    + "' is not in the installed catalog for this board.",
                playground::DeviceErrorKind::InvalidValue);
        }
        call.progress(0, 1, "Applying configuration '" + configurationText + "'.");
        const std::string previousConfiguration = m_grabber->configurationPath();
        if (!m_grabber->loadAppletConfiguration(applet, configuration, boardName()))
        {
            // Publish the actual backend state after a failed load: a clean rollback kept the
            // previous configuration, a changed path is an uncertain baseline.
            if (isOpened())
            {
                if (m_grabber->configurationPath() != previousConfiguration)
                    m_mcfTracking = ConfigurationTracking::Unknown;
            }
            else
            {
                m_mcfTracking = ConfigurationTracking::Clean;
            }
            refreshStatus();
            throw playground::DeviceError(errorText("Failed to apply the configuration."),
                                          playground::DeviceErrorKind::Failed);
        }
        call.progress(1, 1, "Applying configuration '" + configurationText + "'.");
        afterAppletReplaced();
        fillState(call);
    }

    void fillState(playground::ActionCall& call)
    {
        const bool connected = isOpened();
        const Framegrabber::OperationError error = m_grabber != nullptr ? m_grabber->lastError()
                                                                        : Framegrabber::OperationError{};
        call.result("connected", connected);
        call.result("live", connected && m_grabber->isGrabbing());
        call.result("busy", connected && m_grabber->controlBusy());
        call.result("board", connected ? m_grabber->getConnectedFramegrabberName() : std::string{});
        call.result("appletName", connected ? m_grabber->getLoadedAppletName() : std::string{});
        call.result("appletPath", connected ? m_grabber->appletPath() : std::string{});
        call.result("appletVersion", connected ? m_grabber->getLoadedAppletVersion() : std::string{});
        call.result("configuration", connected ? m_grabber->configurationPath() : std::string{});
        call.result("dmaCount", std::int64_t{connected ? m_grabber->getDMACount() : 0});
        call.result("lastError", error.message);
        call.result("lastErrorCode", std::int64_t{error.code});
        fillDiscovery(call);
        if (m_grabber != nullptr)
        {
            for (const auto& channel : m_grabber->acquisitionStatistics())
            {
                std::uint64_t anomalies = 0;
                for (const auto total : channel.anomalies) anomalies += total;
                call.addRow("statistics",
                            {{"dma", std::int64_t{static_cast<std::int64_t>(channel.dmaIndex)}},
                             {"delivered", std::to_string(channel.delivered)},
                             {"skipped", std::to_string(channel.skipped)},
                             {"overwritten", std::to_string(channel.overwritten)},
                             {"rejected", std::to_string(channel.rejected)},
                             {"anomalies", std::to_string(anomalies)}});
            }
        }
    }

    void fillDiscovery(playground::ActionCall& call) const
    {
        const auto discovery = m_grabber != nullptr ? m_grabber->lastCameraDiscovery()
                                                   : Framegrabber::CameraDiscovery{};
        call.result("cameraDiscoveryResult", std::int64_t{discovery.sdkResult});
        call.result("cameraDiscoveryMessage", discovery.message);
        call.result("cameraDiscoveryTopologyMismatch", discovery.topologyMismatch);
    }

    void fillApplets(playground::ActionCall& call) const
    {
        const std::string loadedPath = isOpened() ? m_grabber->appletPath() : std::string{};
        if (m_grabber == nullptr) return;
        for (const auto& applet : m_grabber->appletCatalog())
        {
            call.addRow("applets",
                        {{"path", applet.path},
                         {"name", applet.name},
                         {"file", applet.file},
                         {"version", applet.version},
                         {"description", applet.description},
                         {"dmaCount", std::int64_t{applet.dmaCount}},
                         {"cameraCount", std::int64_t{applet.cameraCount}},
                         {"active", applet.active},
                         {"powerUp", applet.powerUp},
                         {"cameraControl", applet.supportsCameraControl},
                         {"loaded", !loadedPath.empty() && loadedPath == applet.path}});
        }
    }

    void fillCameras(playground::ActionCall& call) const
    {
        if (m_grabber != nullptr)
        {
            for (const auto& camera : m_grabber->getCachedCameraList(Framegrabber::CameraTransport::CoaXPress))
            {
                call.addRow("cameras",
                            {{"dma", std::int64_t{static_cast<std::int64_t>(camera.dmaIndex)}},
                             {"vendor", camera.vendor},
                             {"model", camera.model},
                             {"serial", camera.serial},
                             {"connected", camera.connected}});
            }
        }
        fillDiscovery(call);
    }

    // Status ------------------------------------------------------------------

    void scheduleStatusPoll()
    {
        runLater([this] {
            if (!m_isOpen.load(std::memory_order_acquire)) return;
            refreshStatus();
            scheduleStatusPoll();
        }, std::chrono::seconds(1));
    }

    void refreshStatus()
    {
        if (m_grabber == nullptr) return;
        const bool opened = isOpened();

        playground::DeviceStatus applet;
        applet.id = "applet";
        applet.label = "Applet";
        applet.shortLabel = "Applet";
        applet.group = "Configuration";
        applet.actions = {"framegrabber.applet-load", "framegrabber.applet-load-file"};
        const std::string appletName = opened ? m_grabber->getLoadedAppletName() : std::string{};
        const std::string appletPath = opened ? m_grabber->appletPath() : std::string{};
        if (!appletName.empty())
            applet.value = appletName;
        else if (!appletPath.empty())
            applet.value = appletPath;
        else
            applet.state = "Not loaded";
        setStatus(applet);

        playground::DeviceStatus configuration;
        configuration.id = "configuration";
        configuration.label = "MCF";
        configuration.shortLabel = "MCF";
        configuration.group = "Configuration";
        configuration.actions = {"framegrabber.configuration-load", "framegrabber.configuration-save"};
        const std::string configurationPath = opened ? m_grabber->configurationPath() : std::string{};
        if (m_mcfTracking == ConfigurationTracking::Unknown && opened)
        {
            // No value and no word: the panel shows the line as unknown.
        }
        else if (configurationPath.empty())
        {
            configuration.state = "Not loaded";
        }
        else
        {
            configuration.value = configurationPath;
            if (m_mcfTracking == ConfigurationTracking::Modified)
            {
                configuration.state = "Modified";
                configuration.tone = playground::StatusTone::Attention;
            }
        }
        setStatus(configuration);

        const int dmaCount = opened ? m_grabber->getDMACount() : 0;
        std::map<unsigned, Framegrabber::ChannelStatistics> byDma;
        if (opened)
        {
            for (const auto& channel : m_grabber->acquisitionStatistics()) byDma[channel.dmaIndex] = channel;
        }
        for (int dma = 0; dma < dmaCount; ++dma)
        {
            playground::DeviceStatus line;
            line.id = "dma-" + std::to_string(dma);
            line.label = "DMA " + std::to_string(dma);
            line.shortLabel = line.label;
            line.group = "DMA statistics";
            const auto found = byDma.find(static_cast<unsigned>(dma));
            if (found != byDma.end())
            {
                std::uint64_t anomalies = 0;
                for (const auto total : found->second.anomalies) anomalies += total;
                line.value = "delivered " + std::to_string(found->second.delivered)
                    + ", skipped " + std::to_string(found->second.skipped)
                    + ", overwritten " + std::to_string(found->second.overwritten)
                    + ", rejected " + std::to_string(found->second.rejected)
                    + ", anomalies " + std::to_string(anomalies);
            }
            setStatus(std::move(line));
        }
        for (int dma = dmaCount; dma < m_statusDmaCount; ++dma)
        {
            removeStatus("dma-" + std::to_string(dma));
        }
        m_statusDmaCount = dmaCount;
    }

    FramegrabberSystem::BoardInfo m_board;
    std::unique_ptr<FramegrabberSystem> m_system;
    Framegrabber* m_grabber = nullptr;
    Framegrabber::CallbackId m_statusCallback = 0;
    Framegrabber::CallbackId m_nodeCallback = 0;
    Framegrabber::CallbackId m_captureEndedCallback = 0;
    std::atomic<bool> m_isOpen{false};
    std::atomic<bool> m_stopping{true};
    ConfigurationTracking m_mcfTracking = ConfigurationTracking::Clean;
    int m_dmaCount = 0;
    int m_statusDmaCount = 0;
    std::vector<std::string> m_declaredScopes;
    std::vector<std::string> m_cameraScopes;
    std::map<unsigned, std::vector<Framegrabber::AppletFeatureNode>> m_appletModels;
    std::map<std::string, std::shared_ptr<const std::vector<FramegrabberCameraXml::Declaration>>>
        m_cameraDeclarations;
};

// ---------------------------------------------------------------------------------------------
// The plugin
// ---------------------------------------------------------------------------------------------

class FramegrabberPlugin final : public playground::DevicePlugin
{
public:
    FramegrabberPlugin() { ensureVendorEnvironment(); }

protected:
    std::vector<playground::DeviceInfo> findDevices() override
    {
        ensureVendorEnvironment();
        std::unique_ptr<FramegrabberSystem> system;
        try
        {
            system = std::make_unique<FramegrabberSystem>();
        }
        catch (const std::exception& error)
        {
            throw playground::DeviceError(error.what(), playground::DeviceErrorKind::Unavailable);
        }
        if (!system->isInitialized())
            throw playground::DeviceError("Frame grabber runtime initialization failed.",
                                          playground::DeviceErrorKind::Unavailable);
        std::vector<FramegrabberSystem::BoardInfo> boards = system->getCachedBoardInfo();
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_boards = boards;
        }
        if (boards.empty()) searchProblem("No frame grabber board was detected.");

        std::vector<playground::DeviceInfo> devices;
        devices.reserve(boards.size());
        for (const auto& board : boards)
        {
            playground::DeviceInfo info;
            info.id = board.displayName();
            info.name = board.displayName();
            const auto detail = [&info](const std::string& label, const std::string& value) {
                if (!value.empty()) info.details.emplace_back(label, value);
            };
            detail("Serial number", board.serial);
            detail("Firmware", board.firmware);
            detail("Driver", board.driver);
            detail("Hardware", board.hardware);
            info.exclusiveKey = playground::frameGrabberKey(board.serial);
            devices.push_back(std::move(info));
        }
        return devices;
    }

    std::unique_ptr<playground::Device> createDevice(const playground::DeviceInfo& info) override
    {
        FramegrabberSystem::BoardInfo board;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (const auto& candidate : m_boards)
            {
                if (candidate.displayName() == info.id)
                {
                    board = candidate;
                    break;
                }
            }
        }
        if (board.displayName().empty())
        {
            board.name = info.name.empty() ? info.id : info.name;
            for (const auto& [label, value] : info.details)
            {
                if (label == "Serial number") board.serial = value;
                else if (label == "Firmware") board.firmware = value;
            }
        }
        return std::make_unique<BoardDevice>(std::move(board));
    }

private:
    std::mutex m_mutex;
    std::vector<FramegrabberSystem::BoardInfo> m_boards;
};

PLAYGROUND_DEVICE_PLUGIN(FramegrabberPlugin)
