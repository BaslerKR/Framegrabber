#include "Framegrabber.h"

#include "FramegrabberConnectionWatch.h"
#include "FramegrabberCaptureTransaction.h"
#include <cassert>
#include "FramegrabberRuntimeDiagnostics.h"

#include "FramegrabberAcquisitionState.h"
#include "FramegrabberCameraGeometry.h"
#include "FramegrabberConfigLoad.h"
#include "FramegrabberImageLayout.h"
#include "FramegrabberOwnedBufferPool.h"
#include "FramegrabberSystem.h"

#include <GenApi/GenApi.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace
{
// The SDK interprets this timeout in seconds. Keep it short so a disconnected
// camera or an idle trigger source cannot delay stop()/close() for a long time.
constexpr int kFrameWaitTimeoutSeconds = 1;
constexpr std::uint32_t kCameraAnswerTimeoutMilliseconds = 1000;
// Time Sgc_scanPortsEx waits for at least one camera, as in the SDK discovery examples.
constexpr int kCameraDiscoveryTimeoutMilliseconds = 10000;

std::optional<std::int64_t> integerParameter(const Framegrabber::ParameterValue& value)
{
    return std::visit(
        [](const auto& current) -> std::optional<std::int64_t>
        {
            using T = std::decay_t<decltype(current)>;
            if constexpr (std::is_integral_v<T>)
            {
                return static_cast<std::int64_t>(current);
            }
            return std::nullopt;
        },
        value);
}

using ConfigLoadConfirmation = FramegrabberDetail::ConfigLoadConfirmation;

// Runs one Fg_loadConfig and confirms the effect at this call boundary by
// sampling the calling thread's NULL last-error channel immediately before
// and after the call. On SDK 5.11.10 the channel is thread-local and sticky
// across successful save/get/set calls, so a non-zero value that was already
// present before the call cannot be attributed to this call. A split result
// on a clean channel stays unconfirmed and never establishes a successful
// apply; a pre-existing channel value is reported separately.
ConfigLoadConfirmation loadConfigWithConfirmation(Fg_Struct* handle, const char* path)
{
    const int lastErrorBeforeCall = Fg_getLastErrorNumber(nullptr);
    const int result = Fg_loadConfig(handle, path);
    const int lastErrorAfterCall = Fg_getLastErrorNumber(nullptr);
    return FramegrabberDetail::confirmConfigLoad(result, lastErrorBeforeCall, lastErrorAfterCall);
}

template<typename Callback>
Framegrabber::CallbackId registerCallback(
    std::mutex& mutex,
    std::unordered_map<Framegrabber::CallbackId, Callback>& callbacks,
    std::atomic<Framegrabber::CallbackId>& nextId,
    Callback callback)
{
    if (!callback)
    {
        return 0;
    }

    const Framegrabber::CallbackId id = nextId.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(mutex);
    callbacks.emplace(id, std::move(callback));
    return id;
}

template<typename Callback>
bool deregisterCallback(
    std::mutex& mutex,
    std::unordered_map<Framegrabber::CallbackId, Callback>& callbacks,
    const Framegrabber::CallbackId id)
{
    std::lock_guard<std::mutex> lock(mutex);
    return callbacks.erase(id) != 0;
}

template<typename Callback>
void clearCallbacks(
    std::mutex& mutex,
    std::unordered_map<Framegrabber::CallbackId, Callback>& callbacks)
{
    std::lock_guard<std::mutex> lock(mutex);
    callbacks.clear();
}

std::string lowerExtension(const std::string& path)
{
    std::string extension = std::filesystem::path(path).extension().string();
    std::transform(
        extension.begin(),
        extension.end(),
        extension.begin(),
        [](const unsigned char value)
        {
            return static_cast<char>(std::tolower(value));
        });
    return extension;
}

std::string trimCopy(std::string value)
{
    const auto first = std::find_if_not(value.begin(), value.end(), [](const unsigned char character)
    {
        return std::isspace(character) != 0;
    });
    const auto last = std::find_if_not(value.rbegin(), value.rend(), [](const unsigned char character)
    {
        return std::isspace(character) != 0;
    }).base();
    return first < last ? std::string(first, last) : std::string{};
}

std::string lowercase(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](const unsigned char character)
    {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

bool appletReferenceMatchesPath(const std::string& appletReference,
                                const std::string& appletPath)
{
    const std::filesystem::path referencePath(appletReference);
    const std::filesystem::path candidatePath(appletPath);
    const std::string referenceFileName = lowercase(referencePath.filename().string());
    if (referenceFileName.empty())
    {
        return false;
    }
    if (lowercase(candidatePath.filename().string()) == referenceFileName)
    {
        return true;
    }
    return referencePath.extension().empty()
        && lowercase(candidatePath.stem().string()) == referenceFileName;
}

/**
 * Reads the DeviceVersion bootstrap register, which every CoaXPress camera has. The request goes to
 * the camera itself and not through the GenApi cache, so only a camera that is there answers.
 */
bool readsCameraRegister(SgcCameraHandle* handle)
{
    constexpr std::uint64_t kDeviceVersionAddress = 0x2070;
    char version[32] = {};
    return Sgc_memoryReadFromCameraWithTimeout(handle, version, kDeviceVersionAddress, sizeof(version),
                                               kCameraAnswerTimeoutMilliseconds) == SGC_OK;
}

std::string safeString(const char* value)
{
    return value ? value : "";
}

std::string configLoadFailureMessage(const std::string& context,
                                     const ConfigLoadConfirmation& confirmation)
{
    const std::string description =
        safeString(Fg_getErrorDescription(nullptr, confirmation.detailCode));
    if (confirmation.preExistingChannelValue)
    {
        return context
            + ": confirmation unavailable because the SDK last-error channel already reported "
            + (description.empty() ? std::string("SDK error") : description)
            + " (" + std::to_string(confirmation.detailCode) + ") before the call.";
    }
    return context + ": "
        + (description.empty() ? std::string("SDK error") : description)
        + " (" + std::to_string(confirmation.detailCode) + ").";
}

std::string readCameraXmlProperty(SgcCameraHandle* handle)
{
    if (!handle)
    {
        return {};
    }

    size_t xmlSize = 0;
    unsigned int propertyType = SGC_PROPERTY_TYPE_STRING;
    int result = Sgc_getCameraPropertyWithType(
        handle,
        CAM_PROP_XML_DATA,
        nullptr,
        &propertyType,
        &xmlSize);
    if (result != SGC_OK || xmlSize == 0
        || xmlSize == (std::numeric_limits<std::size_t>::max)())
    {
        return {};
    }

    std::vector<char> buffer(xmlSize + 1, '\0');
    propertyType = SGC_PROPERTY_TYPE_STRING;
    result = Sgc_getCameraPropertyWithType(
        handle,
        CAM_PROP_XML_DATA,
        buffer.data(),
        &propertyType,
        &xmlSize);
    if (result != SGC_OK || xmlSize == 0)
    {
        return {};
    }

    return std::string(buffer.data());
}

Framegrabber::AppletFeatureKind appletFeatureKind(
    const GenApi::EInterfaceType interfaceType)
{
    switch (interfaceType)
    {
    case GenApi::intfICategory:
        return Framegrabber::AppletFeatureKind::Category;
    case GenApi::intfIInteger:
        return Framegrabber::AppletFeatureKind::Integer;
    case GenApi::intfIFloat:
        return Framegrabber::AppletFeatureKind::Float;
    case GenApi::intfIBoolean:
        return Framegrabber::AppletFeatureKind::Boolean;
    case GenApi::intfIString:
        return Framegrabber::AppletFeatureKind::String;
    case GenApi::intfIEnumeration:
        return Framegrabber::AppletFeatureKind::Enumeration;
    case GenApi::intfICommand:
        return Framegrabber::AppletFeatureKind::Command;
    default:
        return Framegrabber::AppletFeatureKind::Unknown;
    }
}

std::string genApiText(const GenICam::gcstring& text)
{
    return text.c_str();
}

bool parameterValuesMatch(const Framegrabber::ParameterValue& expected,
                          const Framegrabber::ParameterValue& actual)
{
    if (expected.index() != actual.index())
    {
        return false;
    }
    return std::visit(
        [](const auto& left, const auto& right)
        {
            using Left = std::decay_t<decltype(left)>;
            using Right = std::decay_t<decltype(right)>;
            if constexpr (!std::is_same_v<Left, Right>)
            {
                return false;
            }
            else if constexpr (std::is_same_v<Left, double>)
            {
                const double scale = (std::max)(
                    {1.0, std::abs(left), std::abs(right)});
                return std::abs(left - right)
                    <= std::numeric_limits<double>::epsilon() * scale * 8.0;
            }
            else
            {
                return left == right;
            }
        },
        expected,
        actual);
}

bool readAppletAccessFlags(Fg_Struct* handle,
                           const int parameterId,
                           const unsigned int dmaIndex,
                           std::int32_t& access)
{
    std::uint64_t accessParameterId = 0;
    if (Fg_getParameterPropertyWithTypeEx(
            handle,
            parameterId,
            PROP_ID_ACCESS_ID,
            &accessParameterId,
            dmaIndex) == FG_OK
        && accessParameterId > 0
        && accessParameterId <= static_cast<std::uint64_t>(
            (std::numeric_limits<int>::max)()))
    {
        int dynamicAccess = 0;
        if (Fg_getParameter(
                handle,
                static_cast<int>(accessParameterId),
                &dynamicAccess,
                dmaIndex) == FG_OK)
        {
            access = static_cast<std::int32_t>(dynamicAccess);
            return true;
        }
    }

    return Fg_getParameterPropertyWithTypeEx(
               handle,
               parameterId,
               PROP_ID_ACCESS,
               &access,
               dmaIndex) == FG_OK
        && access != 0;
}

bool appletParameterWritable(const std::int32_t access, const bool grabbing)
{
    return (access & FP_PARAMETER_PROPERTY_ACCESS_WRITE) != 0
        && (access & FP_PARAMETER_PROPERTY_ACCESS_LOCKED) == 0
        && (!grabbing
            || (access & FP_PARAMETER_PROPERTY_ACCESS_MODIFY) != 0);
}

bool appletStaticAccess(GenApi::INode* node,
                        bool& readable,
                        bool& writable,
                        std::unordered_set<std::string>& visited)
{
    if (!node)
    {
        return false;
    }
    const std::string name = genApiText(node->GetName());
    if (!visited.insert(name).second)
    {
        return false;
    }

    GenICam::gcstring accessMode;
    GenICam::gcstring attributes;
    if (node->GetProperty("AccessMode", accessMode, attributes))
    {
        const std::string mode = genApiText(accessMode);
        if (mode == "RW" || mode == "RO" || mode == "WO")
        {
            readable = mode == "RW" || mode == "RO";
            writable = mode == "RW" || mode == "WO";
            return true;
        }
    }
    if (dynamic_cast<GenApi::IRegister*>(node))
    {
        try
        {
            const GenApi::EAccessMode mode = node->GetAccessMode();
            if (mode == GenApi::RW || mode == GenApi::RO || mode == GenApi::WO)
            {
                readable = mode == GenApi::RW || mode == GenApi::RO;
                writable = mode == GenApi::RW || mode == GenApi::WO;
                return true;
            }
        }
        catch (...)
        {
        }
    }

    for (const char* propertyName : {"pValue", "pCommandValue"})
    {
        GenICam::gcstring referenceValue;
        if (!node->GetProperty(propertyName, referenceValue, attributes))
        {
            continue;
        }
        const std::string reference = genApiText(referenceValue);
        const std::size_t separator = reference.find('\t');
        if (appletStaticAccess(
                node->GetNodeMap()->GetNode(
                    reference.substr(0, separator).c_str()),
                readable,
                writable,
                visited))
        {
            return true;
        }
    }

    for (const GenApi::ELinkType linkType :
         {GenApi::ctWritingChildren, GenApi::ctReadingChildren})
    {
        GenApi::NodeList_t children;
        node->GetChildren(children, linkType);
        for (GenApi::INode* child : children)
        {
            if (appletStaticAccess(
                    child,
                    readable,
                    writable,
                    visited))
            {
                return true;
            }
        }
    }
    return false;
}

std::int64_t appletParameterId(
    GenApi::INode* node,
    std::unordered_set<std::string>& visited)
{
    if (!node)
    {
        return -1;
    }

    const std::string name = genApiText(node->GetName());
    if (!visited.insert(name).second)
    {
        return -1;
    }

    if (auto* parameter = dynamic_cast<GenApi::IRegister*>(node))
    {
        try
        {
            return parameter->GetAddress(false);
        }
        catch (...)
        {
            return -1;
        }
    }

    GenICam::gcstring_vector propertyNames;
    node->GetPropertyNames(propertyNames);
    for (const GenICam::gcstring& propertyName : propertyNames)
    {
        const std::string property = genApiText(propertyName);
        if (property != "pValue" && property != "pCommandValue")
        {
            continue;
        }

        GenICam::gcstring value;
        GenICam::gcstring attributes;
        if (!node->GetProperty(propertyName, value, attributes))
        {
            continue;
        }
        const std::string reference = genApiText(value);
        const std::size_t separator = reference.find('\t');
        GenApi::INode* child = node->GetNodeMap()->GetNode(
            reference.substr(0, separator).c_str());
        const std::int64_t parameterId = appletParameterId(child, visited);
        if (parameterId >= 0)
        {
            return parameterId;
        }
    }

    for (const GenApi::ELinkType linkType :
         {GenApi::ctWritingChildren, GenApi::ctReadingChildren})
    {
        GenApi::NodeList_t children;
        node->GetChildren(children, linkType);
        for (GenApi::INode* child : children)
        {
            const std::int64_t parameterId = appletParameterId(child, visited);
            if (parameterId >= 0)
            {
                return parameterId;
            }
        }
    }
    return -1;
}

bool buildAppletFeatureNode(
    GenApi::INode* node,
    Framegrabber::AppletFeatureNode& output,
    std::unordered_set<std::string>& visiting)
{
    if (!node || node->GetVisibility() == GenApi::Invisible)
    {
        return false;
    }

    output.name = genApiText(node->GetName());
    if (output.name.empty() || !visiting.insert(output.name).second)
    {
        return false;
    }

    output.displayName = genApiText(node->GetDisplayName());
    if (output.displayName.empty())
    {
        output.displayName = output.name;
    }
    output.toolTip = genApiText(node->GetToolTip());
    output.description = genApiText(node->GetDescription());
    output.kind = appletFeatureKind(node->GetPrincipalInterfaceType());
    if (output.kind != Framegrabber::AppletFeatureKind::Category)
    {
        std::unordered_set<std::string> visited;
        output.parameterId = appletParameterId(node, visited);
        visited.clear();
        appletStaticAccess(
            node,
            output.readable,
            output.writable,
            visited);
    }

    if (output.kind == Framegrabber::AppletFeatureKind::Category)
    {
        if (auto* category = dynamic_cast<GenApi::ICategory*>(node))
        {
            GenApi::FeatureList_t features;
            category->GetFeatures(features);
            output.children.reserve(features.size());
            for (GenApi::IValue* value : features)
            {
                GenApi::INode* feature = value != nullptr ? value->GetNode() : nullptr;
                Framegrabber::AppletFeatureNode child;
                if (buildAppletFeatureNode(feature, child, visiting))
                {
                    output.children.push_back(std::move(child));
                }
            }
        }
    }
    else if (output.kind == Framegrabber::AppletFeatureKind::Enumeration)
    {
        if (auto* enumeration = dynamic_cast<GenApi::IEnumeration*>(node))
        {
            GenApi::NodeList_t entries;
            enumeration->GetEntries(entries);
            output.enumEntries.reserve(entries.size());
            for (GenApi::INode* entryNode : entries)
            {
                if (!entryNode || entryNode->GetVisibility() == GenApi::Invisible)
                {
                    continue;
                }
                auto* entry = dynamic_cast<GenApi::IEnumEntry*>(entryNode);
                if (!entry)
                {
                    continue;
                }
                Framegrabber::AppletEnumEntry item;
                item.name = genApiText(entry->GetSymbolic());
                GenICam::gcstring displayName;
                GenICam::gcstring attributes;
                if (entryNode->GetProperty(
                        "DisplayName",
                        displayName,
                        attributes))
                {
                    item.displayName = genApiText(displayName);
                }
                if (item.displayName.empty())
                {
                    item.displayName = item.name;
                }
                item.value = entry->GetValue();
                output.enumEntries.push_back(std::move(item));
            }
        }
    }

    visiting.erase(output.name);
    return true;
}

}

using FramegrabberDetail::OwnedBufferPool;

namespace {

struct LifecycleFrame
{
    const Framegrabber* owner;
    const LifecycleFrame* previous;
};

thread_local const LifecycleFrame* lifecycleTop = nullptr;

struct CallbackFrame
{
    const Framegrabber* owner;
    CallbackFrame* previous;
    bool nodeCallback;
};

thread_local CallbackFrame* callbackTop = nullptr;

}

struct Framegrabber::CallbackReentry
{
    explicit CallbackReentry(Framegrabber& owner, const bool nodeCallback = false)
        : _frame{&owner, callbackTop, nodeCallback}
    {
        callbackTop = &_frame;
    }

    ~CallbackReentry()
    {
        callbackTop = _frame.previous;
    }

    CallbackReentry(const CallbackReentry&) = delete;
    CallbackReentry& operator=(const CallbackReentry&) = delete;

private:
    CallbackFrame _frame;
};

struct Framegrabber::LifecycleLock
{
    explicit LifecycleLock(Framegrabber& owner)
        : _owner(&owner), _frame{&owner, lifecycleTop}
    {
        owner._lifecycleMutex.lock();
        lifecycleTop = &_frame;
    }

    ~LifecycleLock()
    {
        lifecycleTop = _frame.previous;
        _owner->_lifecycleMutex.unlock();
    }

    LifecycleLock(const LifecycleLock&) = delete;
    LifecycleLock& operator=(const LifecycleLock&) = delete;

private:
    Framegrabber* _owner;
    LifecycleFrame _frame;
};

struct Framegrabber::DmaChannel
{
    struct FixedState
    {
        Fg_Struct* handle = nullptr;
        dma_mem* memory = nullptr;
        unsigned int dmaIndex = 0;
        std::vector<void*> bases;
        std::vector<frameindex_t> blockedPic;
        std::mutex mu;
        bool active = true;
    };

    unsigned int index = 0;
    dma_mem* memory = nullptr;
    bool userMemoryHead = false;
    std::shared_ptr<FixedState> fixedState;
    std::shared_ptr<void> fixedBufferOwner;
    std::thread thread;
    std::thread::id workerThreadId;
    std::mutex resourceMutex;
    /** @brief Serializes the whole hardware stop sequence of this channel. */
    std::mutex stopMutex;
    /** @brief Set under resourceMutex when the DMA stop failed; guards the free decision. */
    bool dmaStopFailed = false;
    std::shared_ptr<OwnedBufferPool> ownedBufferPool;
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> acquisitionStarted{false};
    std::atomic<bool> cameraStarted{false};
    /** @brief The camera stopped answering; stopping its stream cannot succeed. */
    std::atomic<bool> cameraLost{false};
    std::atomic<std::uint64_t> delivered{0};
    FramegrabberDetail::ProducerRuntimeCounters diagnostics;
    std::atomic<std::uint64_t> skipped{0};
    std::atomic<std::uint64_t> overwritten{0};
    std::atomic<std::uint64_t> rejected{0};
    std::atomic<std::uint64_t> poolExhausted{0};
    std::array<std::atomic<std::uint64_t>, FramegrabberDetail::kFrameAnomalyReasonCount> anomalies;

    DmaChannel()
    {
        for (auto& total : anomalies) total.store(0, std::memory_order_relaxed);
    }

    void copyAnomalies(FramegrabberDetail::FrameAnomalyTotals& out) const noexcept
    {
        for (std::size_t index = 0; index < anomalies.size(); ++index)
        {
            out[index] = anomalies[index].load(std::memory_order_relaxed);
        }
    }
};

struct Framegrabber::PreviousApplet
{
    bool opened = false;
    std::string appletPath;
    std::string configurationPath;
    std::string boardName;
};

struct Framegrabber::CameraEntry
{
    CameraInfo info;
    SgcCameraHandle* handle = nullptr;
    std::string featureXml;
    /** @brief Whether the register read of the connection check worked right after connecting. */
    bool answersReads = false;
    /** @brief Physical master port (CAM_PROP_MASTERPORT) from the scan; the DMA index is not a port. */
    bool portKnown = false;
    unsigned int masterPort = 0;
};

std::string Framegrabber::CameraInfo::displayName() const
{
    std::string result;
    if (!vendor.empty())
    {
        result += vendor;
    }
    if (!model.empty())
    {
        if (!result.empty())
        {
            result += " ";
        }
        result += model;
    }
    if (!serial.empty())
    {
        if (!result.empty())
        {
            result += " ";
        }
        result += "(" + serial + ")";
    }
    return result.empty() ? "Camera" : result;
}

Framegrabber::Framegrabber(FramegrabberSystem* parent, const int allottedNumber,
                           FramegrabberSystem::ResourceClaimFn resourceClaim)
    : _system(parent),
      _allottedNumber(allottedNumber),
      _resourceClaim(std::move(resourceClaim))
{
}

bool Framegrabber::ensureResourceClaim(const FramegrabberSystem::BoardInfo& board,
                                       std::string& error)
{
    error.clear();
    // Standalone consumers keep their existing open behavior. The Playground
    // plugin installs a callback and rejects a missing host service itself.
    if (!_resourceClaim)
    {
        return true;
    }
    if (board.serial.empty())
    {
        error = "The frame grabber board serial is unavailable for an exclusive resource claim.";
        return false;
    }
    if (_heldResourceClaim && _heldResourceSerial == board.serial)
    {
        return true;
    }

    releaseResourceClaim();
    std::shared_ptr<void> claim;
    CallbackReentry claimCallback(*this);
    try
    {
        claim = _resourceClaim(board.serial, error);
    }
    catch (const std::exception& exception)
    {
        error = exception.what();
        return false;
    }
    catch (...)
    {
        error = "The frame grabber board resource claim failed.";
        return false;
    }
    if (!claim)
    {
        if (error.empty())
        {
            error = "The frame grabber board resource claim was refused.";
        }
        return false;
    }
    _heldResourceClaim = std::move(claim);
    _heldResourceSerial = board.serial;
    return true;
}

void Framegrabber::releaseResourceClaim()
{
    _heldResourceClaim.reset();
    _heldResourceSerial.clear();
}

Framegrabber::~Framegrabber()
{
    close();
    clearCaptureEndedCallbacks();
    clearNodeUpdatedCallbacks();
    clearGrabCallbacks();
    clearStatusCallbacks();
}

Framegrabber::CallbackId Framegrabber::registerStatusCallback(StatusCallback callback)
{
    return registerCallback(
        _statusCallbackMutex,
        _statusCallbacks,
        _nextStatusCallbackId,
        std::move(callback));
}

bool Framegrabber::deregisterStatusCallback(const CallbackId id)
{
    return deregisterCallback(_statusCallbackMutex, _statusCallbacks, id);
}

void Framegrabber::clearStatusCallbacks()
{
    clearCallbacks(_statusCallbackMutex, _statusCallbacks);
}

Framegrabber::CallbackId Framegrabber::registerGrabCallback(GrabCallback callback)
{
    return registerCallback(
        _grabCallbackMutex,
        _grabCallbacks,
        _nextGrabCallbackId,
        std::move(callback));
}

bool Framegrabber::deregisterGrabCallback(const CallbackId id)
{
    return deregisterCallback(_grabCallbackMutex, _grabCallbacks, id);
}

void Framegrabber::clearGrabCallbacks()
{
    clearCallbacks(_grabCallbackMutex, _grabCallbacks);
}

Framegrabber::CallbackId Framegrabber::registerNodeUpdatedCallback(NodeCallback callback)
{
    return registerCallback(
        _nodeCallbackMutex,
        _nodeCallbacks,
        _nextNodeCallbackId,
        std::move(callback));
}

bool Framegrabber::deregisterNodeUpdatedCallback(const CallbackId id)
{
    return deregisterCallback(_nodeCallbackMutex, _nodeCallbacks, id);
}

void Framegrabber::clearNodeUpdatedCallbacks()
{
    clearCallbacks(_nodeCallbackMutex, _nodeCallbacks);
}

Framegrabber::CallbackId Framegrabber::registerCaptureEndedCallback(CaptureEndedCallback callback)
{
    return registerCallback(
        _captureEndedCallbackMutex,
        _captureEndedCallbacks,
        _nextCaptureEndedCallbackId,
        std::move(callback));
}

bool Framegrabber::deregisterCaptureEndedCallback(const CallbackId id)
{
    return deregisterCallback(_captureEndedCallbackMutex, _captureEndedCallbacks, id);
}

void Framegrabber::clearCaptureEndedCallbacks()
{
    clearCallbacks(_captureEndedCallbackMutex, _captureEndedCallbacks);
}

void Framegrabber::setAppletPath(std::string path)
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    _appletPath = std::move(path);
}

std::string Framegrabber::appletPath() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    return _appletPath;
}

void Framegrabber::setConfigurationPath(std::string path)
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    _configurationPath = std::move(path);
}

std::string Framegrabber::configurationPath() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    return _configurationPath;
}

bool Framegrabber::loadApplet(const std::string& path, const std::string& boardName)
{
    if (isLifecycleThread() || isAcquisitionThread())
        return rejectLifecycleReentry("Loading an applet");
    LifecycleLock lifecycleLock(*this);
    return loadAppletUnlocked(path, boardName);
}

std::string Framegrabber::appletPathFromConfiguration(
    const std::string& configurationPath,
    const std::string& boardName) const
{
    if (configurationPath.empty()
        || lowerExtension(configurationPath) != ".mcf"
        || !std::filesystem::is_regular_file(configurationPath))
    {
        return {};
    }

    const auto resolveReference = [this, &configurationPath, &boardName](
                                      const std::string& appletReference)
    {
        std::filesystem::path resolvedPath(appletReference);
        if (resolvedPath.is_relative())
        {
            resolvedPath = std::filesystem::path(configurationPath).parent_path() / resolvedPath;
        }
        resolvedPath = resolvedPath.lexically_normal();
        if (std::filesystem::is_regular_file(resolvedPath))
        {
            return resolvedPath.string();
        }

        std::string loadedAppletPath;
        bool isOpened = false;
        {
            std::lock_guard<std::mutex> lock(_stateMutex);
            loadedAppletPath = _appletPath;
            isOpened = _handle != nullptr;
        }
        if (std::filesystem::is_regular_file(loadedAppletPath)
            && appletReferenceMatchesPath(appletReference, loadedAppletPath))
        {
            return loadedAppletPath;
        }
        // SDK-saved MCF files name the applet ([fglib5] FileName='Acq_...'); the cached
        // catalog resolves it without an iterator query.
        const std::string cataloged = findCatalogApplet(
            std::filesystem::path(appletReference).filename().string());
        if (!cataloged.empty())
        {
            return cataloged;
        }

        // Siso GenICam keeps state associated with an initialized applet. Avoid a
        // filesystem iterator query while that applet is live; the user can select
        // a replacement when the current applet does not identify the MCF target.
        if (_system && !isOpened)
        {
            const std::string sdkPath = _system->resolveLoadableAppletPath(
                boardName,
                appletReference);
            if (!sdkPath.empty())
            {
                return sdkPath;
            }
        }
        return resolvedPath.string();
    };

    std::ifstream configuration(configurationPath);
    std::string line;
    std::string section;
    std::string fileNameReference;
    while (std::getline(configuration, line))
    {
        if (line.size() >= 3
            && static_cast<unsigned char>(line[0]) == 0xEF
            && static_cast<unsigned char>(line[1]) == 0xBB
            && static_cast<unsigned char>(line[2]) == 0xBF)
        {
            line.erase(0, 3);
        }
        const std::string trimmedLine = trimCopy(line);
        if (trimmedLine.size() >= 2
            && trimmedLine.front() == '['
            && trimmedLine.back() == ']')
        {
            section = lowercase(trimCopy(
                trimmedLine.substr(1, trimmedLine.size() - 2)));
            continue;
        }

        const std::size_t separator = line.find('=');
        if (separator == std::string::npos)
        {
            continue;
        }

        const std::string key = lowercase(trimCopy(line.substr(0, separator)));
        std::string appletReference = trimCopy(line.substr(separator + 1));
        if (!appletReference.empty() && appletReference.back() == ';')
        {
            appletReference.pop_back();
            appletReference = trimCopy(std::move(appletReference));
        }
        if (appletReference.size() >= 2
            && ((appletReference.front() == '\'' && appletReference.back() == '\'')
                || (appletReference.front() == '"' && appletReference.back() == '"')))
        {
            appletReference = appletReference.substr(1, appletReference.size() - 2);
        }
        if (appletReference.empty())
        {
            continue;
        }
        if (key == "hapname")
        {
            return resolveReference(appletReference);
        }
        if (section == "fglib5" && key == "filename")
        {
            fileNameReference = std::move(appletReference);
        }
    }
    return fileNameReference.empty() ? std::string{} : resolveReference(fileNameReference);
}

bool Framegrabber::loadAppletConfiguration(const std::string& appletPath,
                                            const std::string& configurationPath,
                                            const std::string& boardName)
{
    if (isLifecycleThread() || isAcquisitionThread())
        return rejectLifecycleReentry("Loading a configuration");
    LifecycleLock lifecycleLock(*this);
    clearLastError();
    if (configurationPath.empty()
        || lowerExtension(configurationPath) != ".mcf"
        || !std::filesystem::is_regular_file(configurationPath))
    {
        setLastError(FG_INVALID_FILENAME, "Select an existing .mcf configuration file.");
        return false;
    }
    if (_isRunning.load(std::memory_order_acquire))
    {
        setLastError(FG_ALREADY_STARTED, "Stop acquisition before loading a configuration.");
        return false;
    }
    FramegrabberSystem::BoardInfo board;
    if (!_system || !_system->isInitialized() || !_system->resolveBoard(boardName, board))
    {
        setLastError(FG_INVALID_BOARD_NUMBER, "No matching frame grabber board was found.");
        return false;
    }

    std::string overridePath;
    if (!appletPath.empty())
    {
        overridePath = resolveAppletReference(appletPath);
        if (overridePath.empty())
        {
            setLastError(FG_FILE_NOT_FOUND, "Applet '" + appletPath + "' is not available.");
            return false;
        }
    }

    std::string currentAppletPath;
    bool isOpened = false;
    bool sameBoard = false;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        currentAppletPath = _appletPath;
        isOpened = _handle != nullptr;
        sameBoard = isOpened && _boardIndex == board.index;
    }
    // The MCF applet reference is resolved without an iterator query while an applet
    // is open; see appletPathFromConfiguration().
    const std::string configuredPath = overridePath.empty()
        ? appletPathFromConfiguration(configurationPath, board.displayName())
        : overridePath;
    std::error_code error;
    const bool isCurrentApplet = sameBoard
        && !configuredPath.empty()
        && std::filesystem::equivalent(
            std::filesystem::path(currentAppletPath),
            std::filesystem::path(configuredPath),
            error)
        && !error;

    if (isCurrentApplet)
    {
        // Siso GenICam is not released and re-created for the same applet: Fg_loadConfig
        // replaces the parameters and the existing CXP board handle remains valid.
        if (!loadConfigurationUnlocked(configurationPath))
        {
            return false;
        }
        bool hasCameraControl = false;
        {
            std::lock_guard<std::mutex> lock(_stateMutex);
            hasCameraControl = _cxpBoard != nullptr;
        }
        if (hasCameraControl)
        {
            refreshCamerasUnlocked(true);
            synchronizeCameraGeometryToApplet();
        }
        // Notify after camera recovery and geometry synchronization so GUI observers
        // never read the camera feature model while this worker replaces or writes it.
        notifyStatus(ConfigurationStatus, true);
        return true;
    }

    const PreviousApplet previous = capturePreviousApplet();
    if (!closeUnlocked(true))
    {
        setLastError(FG_ERROR, "The previous applet could not be released.");
        return false;
    }
    refreshAppletCatalogUnlocked(board);

    std::string claimError;
    if (!ensureResourceClaim(board, claimError))
    {
        setLastError(FG_ERROR, claimError);
        restorePreviousApplet(previous);
        return false;
    }

    Fg_Struct* handle = nullptr;
    std::string loadedAppletPath = overridePath;
    if (overridePath.empty())
    {
        handle = Fg_InitConfig(configurationPath.c_str(), board.index);
        if (handle)
        {
            Fg_getStringSystemInformationForFgHandle(
                handle,
                INFO_APPLET_FULL_PATH,
                PROP_ID_VALUE,
                loadedAppletPath);
            if (loadedAppletPath.empty())
            {
                loadedAppletPath = configuredPath;
            }
            std::error_code sameError;
            if (!configuredPath.empty()
                && std::filesystem::is_regular_file(configuredPath)
                && !(std::filesystem::equivalent(loadedAppletPath, configuredPath, sameError)
                     && !sameError))
            {
                // SDK 5.11.8 and earlier can load the first applet of a board subfolder
                // instead of the MCF applet (fixed in 5.11.9, ticket 347258).
                log("Fg_InitConfig loaded " + loadedAppletPath + " instead of "
                        + configuredPath + "; applying the configuration to the configured applet.",
                    true);
                Fg_FreeGrabber(handle);
                handle = nullptr;
                loadedAppletPath = configuredPath;
            }
        }
        else
        {
            const int code = Fg_getLastErrorNumber(nullptr);
            if (configuredPath.empty() || !std::filesystem::is_regular_file(configuredPath))
            {
                setLastSdkError("Failed to initialize from '" + configurationPath + "'", code);
                restorePreviousApplet(previous);
                return false;
            }
            // The MCF names an applet the SDK cannot locate itself (for example an
            // absolute path from another machine); apply it to the locally resolved applet.
            log("Fg_InitConfig failed (" + safeString(Fg_getErrorDescription(nullptr, code))
                    + "); applying the configuration to " + configuredPath + ".",
                true);
            loadedAppletPath = configuredPath;
        }
    }
    if (!handle)
    {
        handle = initializeBoard(board, loadedAppletPath);
        if (!handle)
        {
            restorePreviousApplet(previous);
            return false;
        }
        const ConfigLoadConfirmation load =
            loadConfigWithConfirmation(handle, configurationPath.c_str());
        if (!load.confirmed)
        {
            setLastError(load.detailCode,
                configLoadFailureMessage(
                    "Failed to load configuration '" + configurationPath + "'", load));
            Fg_FreeGrabber(handle);
            restorePreviousApplet(previous);
            return false;
        }
    }
    adoptBoard(handle, board, loadedAppletPath, configurationPath);
    return true;
}

bool Framegrabber::loadAppletUnlocked(const std::string& reference, const std::string& boardName)
{
    clearLastError();
    if (!_system || !_system->isInitialized())
    {
        setLastError(FG_NOT_INIT, "Frame grabber system is not initialized.");
        return false;
    }
    FramegrabberSystem::BoardInfo board;
    if (!_system->resolveBoard(boardName, board))
    {
        setLastError(FG_INVALID_BOARD_NUMBER, "No matching frame grabber board was found.");
        return false;
    }
    if (reference.empty())
    {
        setLastError(FG_INVALID_FILENAME, "Select an applet before opening the board.");
        return false;
    }
    if (_isRunning.load(std::memory_order_acquire))
    {
        setLastError(FG_ALREADY_STARTED, "Stop acquisition before loading an applet.");
        return false;
    }

    // While an applet is open the catalog from its last closed state is used.
    const bool catalogRefreshed = refreshAppletCatalogUnlocked(board);
    const std::string path = resolveAppletReference(reference);
    if (path.empty())
    {
        setLastError(FG_FILE_NOT_FOUND,
            "Applet '" + reference + "' is not a loadable applet for " + board.displayName() + ".");
        return false;
    }

    const PreviousApplet previous = capturePreviousApplet();
    if (!closeUnlocked(true))
    {
        setLastError(FG_ERROR, "The previous applet could not be released.");
        return false;
    }
    if (!catalogRefreshed)
    {
        refreshAppletCatalogUnlocked(board);
    }

    std::string claimError;
    if (!ensureResourceClaim(board, claimError))
    {
        setLastError(FG_ERROR, claimError);
        restorePreviousApplet(previous);
        return false;
    }

    Fg_Struct* handle = initializeBoard(board, path);
    if (!handle)
    {
        restorePreviousApplet(previous);
        return false;
    }
    adoptBoard(handle, board, path, {});
    return true;
}

bool Framegrabber::open(const std::string& boardName)
{
    if (isLifecycleThread() || isAcquisitionThread())
        return rejectLifecycleReentry("Opening a board");
    LifecycleLock lifecycleLock(*this);
    return openUnlocked(boardName);
}

bool Framegrabber::openUnlocked(const std::string& boardName)
{
    return loadAppletUnlocked(appletPath(), boardName);
}

Framegrabber::PreviousApplet Framegrabber::capturePreviousApplet() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    PreviousApplet previous;
    previous.opened = _handle != nullptr;
    previous.appletPath = _appletPath;
    previous.configurationPath = _configurationPath;
    previous.boardName = _connectedBoardName;
    return previous;
}

void Framegrabber::restorePreviousApplet(const PreviousApplet& previous)
{
    if (!previous.opened || previous.appletPath.empty() || !_system)
    {
        releaseResourceClaim();
        std::lock_guard<std::mutex> lock(_stateMutex);
        _appletPath = previous.appletPath;
        _configurationPath = previous.configurationPath;
        return;
    }

    FramegrabberSystem::BoardInfo board;
    if (!_system->resolveBoard(previous.boardName, board))
    {
        releaseResourceClaim();
        return;
    }
    log("Restoring the previous frame grabber applet.", true);
    // Keep the error of the failed request; restoration reports only through the log.
    const OperationError requestError = lastError();
    std::string claimError;
    if (!ensureResourceClaim(board, claimError))
    {
        releaseResourceClaim();
        log("Could not restore the previous frame grabber applet: " + claimError, true);
        std::lock_guard<std::mutex> lock(_stateMutex);
        _lastError = requestError;
        return;
    }
    Fg_Struct* handle = initializeBoard(board, previous.appletPath);
    bool configurationConfirmed = previous.configurationPath.empty();
    if (!handle)
    {
        releaseResourceClaim();
    }
    else if (!previous.configurationPath.empty())
    {
        const ConfigLoadConfirmation load =
            loadConfigWithConfirmation(handle, previous.configurationPath.c_str());
        configurationConfirmed = load.confirmed;
        if (!load.confirmed)
        {
            log(configLoadFailureMessage(
                    "Failed to restore configuration '" + previous.configurationPath + "'", load),
                true);
        }
    }
    if (handle)
    {
        // Only a confirmed reinstall re-establishes the previous association;
        // an unverified rollback reopens the applet without assigning it.
        adoptBoard(handle, board, previous.appletPath,
                   configurationConfirmed ? previous.configurationPath : std::string{});
    }
    std::lock_guard<std::mutex> lock(_stateMutex);
    _lastError = requestError;
}

Fg_Struct* Framegrabber::initializeBoard(const FramegrabberSystem::BoardInfo& board,
                                         const std::string& appletPath)
{
    // Fg_Init is Fg_InitEx(..., FG_INIT_FLAG_DEFAULT): this process configures the FPGA.
    Fg_Struct* handle = Fg_Init(appletPath.c_str(), board.index);
    if (!handle)
    {
        setLastSdkError("Failed to load applet '" + appletPath + "'",
            Fg_getLastErrorNumber(nullptr));
    }
    return handle;
}

void Framegrabber::adoptBoard(Fg_Struct* handle,
                              const FramegrabberSystem::BoardInfo& board,
                              const std::string& appletPath,
                              const std::string& configurationPath)
{
    const AppletInfo applet = catalogEntry(appletPath, board.displayName());
    SgcBoardHandle* cxpBoard = nullptr;
    if (applet.supportsCameraControl)
    {
        const int result = Sgc_initBoard(handle, 0, &cxpBoard);
        if (result != SGC_OK)
        {
            cxpBoard = nullptr;
            log("CXP control module is unavailable for this applet: "
                    + safeString(Sgc_getErrorDescription(result)),
                true);
        }
    }

    std::string appletFileName;
    Fg_getStringSystemInformationForFgHandle(
        handle,
        INFO_APPLET_FILE_NAME,
        PROP_ID_VALUE,
        appletFileName);
    if (appletFileName.empty())
    {
        appletFileName = std::filesystem::path(appletPath).filename().string();
    }
    const std::string appletName = !applet.name.empty()
        ? applet.name
        : std::filesystem::path(appletFileName).stem().string();
    const int appletId = Fg_getAppletId(handle, nullptr);
    std::string appletVersion =
        appletId >= 0 ? safeString(Fg_getAppletVersion(handle, appletId)) : "";
    if (appletVersion.empty())
    {
        appletVersion = applet.version;
    }

    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        clearAppletFeatureModels();
        _handle = handle;
        _cxpBoard = cxpBoard;
        _cameraControlRequired = applet.supportsCameraControl;
        _boardIndex = board.index;
        _connectedBoardName = board.displayName();
        _appletPath = appletPath;
        _loadedAppletName = appletName;
        _loadedAppletVersion = appletVersion;
        _configurationPath = configurationPath;
        _channels.clear();
        _cxpCameras.clear();
        _lastStatistics.clear();
        _lastCameraDiscovery = {};
        ++_connectionGeneration;
    }

    if (cxpBoard)
    {
        // The first scan starts the SDK discovery thread; no reset is needed.
        refreshCamerasUnlocked(false);
        synchronizeCameraGeometryToApplet();
    }

    notifyStatus(ConnectionStatus, true);
    log("Opened " + board.displayName() + " with "
        + std::filesystem::path(appletPath).filename().string()
        + (configurationPath.empty() ? std::string{} : " and " + configurationPath) + ".");
}

bool Framegrabber::refreshAppletCatalog(const std::string& boardName)
{
    if (isLifecycleThread() || isAcquisitionThread())
        return rejectLifecycleReentry("Refreshing the applet catalog");
    LifecycleLock lifecycleLock(*this);
    if (!_system)
    {
        return false;
    }
    FramegrabberSystem::BoardInfo board;
    if (!_system->resolveBoard(boardName, board))
    {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (_handle)
        {
            return false;
        }
    }
    return refreshAppletCatalogUnlocked(board);
}

bool Framegrabber::refreshAppletCatalogUnlocked(const FramegrabberSystem::BoardInfo& board)
{
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (_handle || !_system)
        {
            return false;
        }
    }
    std::vector<AppletInfo> catalog = _system->getLoadableApplets(board.displayName());
    std::lock_guard<std::mutex> lock(_stateMutex);
    _appletCatalog = std::move(catalog);
    return true;
}

std::vector<Framegrabber::AppletInfo> Framegrabber::appletCatalog() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    return _appletCatalog;
}

Framegrabber::AppletInfo Framegrabber::catalogEntry(const std::string& appletPath,
                                                    const std::string& boardName) const
{
    std::vector<AppletInfo> catalog;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        catalog = _appletCatalog;
    }
    return resolveCatalogEntry(catalog, appletPath, boardName,
        [this](const std::string& board, const std::string& path) {
            return _system ? _system->getAppletMetadata(board, path)
                           : FramegrabberSystem::AppletMetadata{};
        },
        [this](const std::string& message, const bool warning) { log(message, warning); });
}

Framegrabber::AppletInfo Framegrabber::resolveCatalogEntry(const std::vector<AppletInfo>& catalog,
    const std::string& appletPath, const std::string& boardName,
    const std::function<FramegrabberSystem::AppletMetadata(const std::string&, const std::string&)>& lookup,
    const std::function<void(const std::string&, bool)>& log)
{
    for (const AppletInfo& applet : catalog)
    {
        std::error_code error;
        if (applet.path == appletPath
            || (std::filesystem::equivalent(applet.path, appletPath, error) && !error))
        {
            return applet;
        }
    }
    // A HAP outside the standard locations is loadable but not enumerated. Ask the SDK for its
    // tags so a CoaXPress file can initialize camera control exactly as a catalog entry does.
    AppletInfo applet;
    applet.path = appletPath;
    const FramegrabberSystem::AppletMetadata metadata = lookup
        ? lookup(boardName, appletPath)
        : FramegrabberSystem::AppletMetadata{};
    applet.version = metadata.version;
    applet.supportsCameraControl = metadata.supportsCameraControl;
    if (!metadata.supportsCameraControl && log)
        log("No SDK camera-control tag is available for an applet outside the installed "
            "catalog; CoaXPress cameras are not initialized for this file.", true);
    return applet;
}

std::string Framegrabber::resolveAppletReference(const std::string& reference) const
{
    if (reference.empty())
    {
        return {};
    }
    std::error_code error;
    if (std::filesystem::is_regular_file(reference, error))
    {
        return std::filesystem::absolute(reference, error).lexically_normal().string();
    }
    return findCatalogApplet(reference);
}

std::string Framegrabber::findCatalogApplet(const std::string& reference) const
{
    if (reference.empty())
    {
        return {};
    }
    const std::string normalized = lowercase(reference);
    std::vector<std::string> matches;
    std::lock_guard<std::mutex> lock(_stateMutex);
    for (const AppletInfo& applet : _appletCatalog)
    {
        const std::filesystem::path file(applet.file);
        if (lowercase(applet.path) == normalized
            || lowercase(applet.name) == normalized
            || lowercase(file.string()) == normalized
            || lowercase(file.stem().string()) == normalized)
        {
            if (std::find(matches.begin(), matches.end(), applet.path) == matches.end())
            {
                matches.push_back(applet.path);
            }
        }
    }
    // Duplicate names must be loaded by full path, as documented for Fg_Init.
    return matches.size() == 1 ? matches.front() : std::string{};
}

std::uint64_t Framegrabber::connectionGeneration() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    return _handle ? _connectionGeneration : 0;
}

Framegrabber::OperationError Framegrabber::lastError() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    return _lastError;
}

void Framegrabber::setLastError(const int code, std::string message)
{
    log(message, true);
    std::lock_guard<std::mutex> lock(_stateMutex);
    _lastError.code = code;
    _lastError.message = std::move(message);
}

void Framegrabber::setLastSdkError(const std::string& context, const int code)
{
    const std::string description = safeString(Fg_getErrorDescription(nullptr, code));
    setLastError(code, context + ": " + (description.empty() ? "SDK error" : description)
        + " (" + std::to_string(code) + ").");
}

void Framegrabber::clearLastError()
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    _lastError = {};
}

bool Framegrabber::tryBeginControl()
{
    if (isLifecycleThread())
    {
        setLastError(FG_ERROR, "The control gate cannot be acquired from a frame grabber callback.");
        return false;
    }
    bool expected = false;
    if (!_controlBusy.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        return false;
    }
    notifyStatus(ControlStatus, true);
    return true;
}

bool Framegrabber::endControl()
{
    if (isLifecycleThread())
    {
        setLastError(FG_ERROR, "The control gate cannot be released from a frame grabber callback.");
        if (!_controlGateReentryWarningLogged.exchange(true, std::memory_order_acq_rel))
        {
            log("A frame grabber callback cannot release another operation's control gate.", true);
        }
        return false;
    }
    if (!_controlBusy.exchange(false, std::memory_order_acq_rel))
    {
        return false;
    }
    notifyStatus(ControlStatus, false);
    return true;
}

bool Framegrabber::controlBusy() const noexcept
{
    return _controlBusy.load(std::memory_order_acquire);
}

bool Framegrabber::rejectLifecycleReentry(const char* operation)
{
    const std::string message = std::string(operation)
        + " cannot be called from a frame grabber callback.";
    setLastError(FG_ERROR, message);
    return false;
}

bool Framegrabber::isLifecycleThread() const noexcept
{
    for (const LifecycleFrame* frame = lifecycleTop; frame; frame = frame->previous)
    {
        if (frame->owner == this) return true;
    }
    for (const CallbackFrame* frame = callbackTop; frame; frame = frame->previous)
    {
        if (frame->owner == this) return true;
    }
    return false;
}

bool Framegrabber::isOpened() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    return _handle != nullptr;
}

void Framegrabber::close()
{
    if (isLifecycleThread() || isAcquisitionThread())
    {
        requestStopChannels();
        if (isLifecycleThread())
        {
            setLastError(FG_ERROR,
                "close() from a frame grabber callback only requests acquisition stop.");
        }
        return;
    }
    LifecycleLock lifecycleLock(*this);
    if (closeUnlocked(true))
    {
        releaseResourceClaim();
    }
}

bool Framegrabber::closeUnlocked(const bool notifyConnectionStatus)
{
    requestStopChannels();
    if (!joinStoppedChannels())
    {
        return false;
    }

    {
        std::vector<unsigned int> retainedDmas;
        {
            std::lock_guard<std::mutex> lock(_stateMutex);
            retainedDmas.reserve(_retainedDmaMemories.size());
            for (const auto& [dmaIndex, memory] : _retainedDmaMemories)
            {
                (void)memory;
                retainedDmas.push_back(dmaIndex);
            }
        }
        for (const unsigned int dmaIndex : retainedDmas)
        {
            // The board closes right after this; a failed release is logged
            // by releaseRetainedDmaMemory and the handle becomes invalid.
            (void)releaseRetainedDmaMemory(dmaIndex);
        }
    }

    bool wasOpened = false;
    std::map<unsigned int, RetainedDmaMemory> droppedRetained;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        wasOpened = _handle != nullptr;
        clearAppletFeatureModels();
        releaseHandles();
        _connectedBoardName.clear();
        _loadedAppletName.clear();
        _loadedAppletVersion.clear();
        _channels.clear();
        droppedRetained.swap(_retainedDmaMemories);
        _cxpCameras.clear();
    }
    // Destroy consumer-owned fixed buffer handles outside _stateMutex after Fg_FreeGrabber.
    droppedRetained.clear();

    if (wasOpened && notifyConnectionStatus)
    {
        notifyStatus(ConnectionStatus, false);
    }
    return true;
}

void Framegrabber::releaseHandles()
{
    for (CameraEntry& camera : _cxpCameras)
    {
        if (camera.handle && camera.info.connected)
        {
            Sgc_disconnectCamera(camera.handle);
            camera.info.connected = false;
        }
    }

    if (_cxpBoard)
    {
        Sgc_freeBoard(_cxpBoard);
        _cxpBoard = nullptr;
    }
    _cameraControlRequired = false;

    if (_handle)
    {
        Fg_FreeGrabber(_handle);
        _handle = nullptr;
    }
}

std::string Framegrabber::getConnectedFramegrabberName() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    return _connectedBoardName;
}

std::string Framegrabber::getLoadedAppletName() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    return _loadedAppletName;
}

std::string Framegrabber::getLoadedAppletVersion() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    return _loadedAppletVersion;
}

bool Framegrabber::loadConfiguration(const std::string& path)
{
    if (isLifecycleThread() || isAcquisitionThread())
        return rejectLifecycleReentry("Loading a configuration");
    LifecycleLock lifecycleLock(*this);
    clearLastError();
    if (!loadConfigurationUnlocked(path))
    {
        return false;
    }
    synchronizeCameraGeometryToApplet();
    notifyStatus(ConfigurationStatus, true);
    return true;
}

bool Framegrabber::loadConfigurationUnlocked(const std::string& path)
{
    if (path.empty()
        || lowerExtension(path) != ".mcf"
        || !std::filesystem::is_regular_file(path))
    {
        setLastError(FG_INVALID_FILENAME, "Select an existing .mcf configuration file.");
        return false;
    }

    int result = FG_NOT_INIT;
    bool loadAttempted = false;
    ConfigLoadConfirmation load;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (!_handle)
        {
            result = FG_NOT_INIT;
        }
        else if (_isRunning.load(std::memory_order_acquire))
        {
            result = FG_ALREADY_STARTED;
        }
        else
        {
            load = loadConfigWithConfirmation(_handle, path.c_str());
            loadAttempted = true;
            if (load.confirmed)
            {
                _configurationPath = path;
            }
        }
    }
    clearAppletFeatureModels();
    if (!load.confirmed)
    {
        if (loadAttempted)
        {
            setLastError(load.detailCode,
                configLoadFailureMessage("Failed to load configuration '" + path + "'", load));
        }
        else
        {
            setLastSdkError("Failed to load configuration '" + path + "'", result);
        }
        return false;
    }
    return true;
}

bool Framegrabber::saveConfiguration(const std::string& path)
{
    if (isLifecycleThread() || isAcquisitionThread())
        return rejectLifecycleReentry("Saving a configuration");
    LifecycleLock lifecycleLock(*this);
    clearLastError();
    // Fg_saveConfig writes the .mcf and, for field parameters, an .mfs with the same stem.
    if (path.empty() || lowerExtension(path) != ".mcf")
    {
        setLastError(FG_INVALID_FILENAME, "Configuration files must use the .mcf extension.");
        return false;
    }

    int result = FG_NOT_INIT;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (!_handle)
        {
            result = FG_NOT_INIT;
        }
        else if (_isRunning.load(std::memory_order_acquire))
        {
            result = FG_ALREADY_STARTED;
        }
        else
        {
            result = Fg_saveConfig(_handle, path.c_str());
            if (result == FG_OK)
            {
                _configurationPath = path;
            }
        }
    }
    if (result != FG_OK)
    {
        setLastSdkError("Failed to save configuration '" + path + "'", result);
        return false;
    }
    return true;
}

void Framegrabber::grab(const std::size_t frames)
{
    if (isLifecycleThread() || isAcquisitionThread())
    {
        static_cast<void>(rejectLifecycleReentry("Starting acquisition"));
        return;
    }
    if (_isRunning.load(std::memory_order_acquire))
    {
        return;
    }

    LifecycleLock lifecycleLock(*this);
    if (_isRunning.load(std::memory_order_acquire))
    {
        return;
    }

    // A new grab supersedes stop failures of the previous run that no stop()
    // reported; failures collected by the cleanup below stay for the next stop().
    _stopFailures.clear();
    requestStopChannels();
    if (!joinStoppedChannels())
    {
        return;
    }

    {
        std::vector<unsigned int> retainedDmas;
        {
            std::lock_guard<std::mutex> lock(_stateMutex);
            retainedDmas.reserve(_retainedDmaMemories.size());
            for (const auto& [dmaIndex, memory] : _retainedDmaMemories)
            {
                (void)memory;
                retainedDmas.push_back(dmaIndex);
            }
        }
        bool retainedReleased = true;
        for (const unsigned int dmaIndex : retainedDmas)
        {
            retainedReleased = releaseRetainedDmaMemory(dmaIndex) && retainedReleased;
        }
        if (!retainedReleased)
        {
            setLastError(FG_STILL_ACTIVE,
                "DMA buffer memory from the previous run is still active and could not "
                "be released; close and reopen the board, then start again.");
            return;
        }
    }

    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (!_handle)
        {
            return;
        }
    }
    if (_isRunning.exchange(true, std::memory_order_acq_rel))
    {
        return;
    }

    const int dmaCount = getDMACount();
    if (dmaCount <= 0)
    {
        _isRunning.store(false, std::memory_order_release);
        log("The active applet exposes no DMA channels.", true);
        return;
    }

    _frameSeq.store(0, std::memory_order_release);
    _activeChannels.store(0, std::memory_order_release);
    _startingChannels.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        _channels.clear();
        _channels.resize(static_cast<std::size_t>(dmaCount));
        _lastStatistics.clear();
    }

    _grabbingStatusPublished.store(true, std::memory_order_release);
    notifyStatus(GrabbingStatus, true);
    if (!_isRunning.load(std::memory_order_acquire))
    {
        _startingChannels.store(false, std::memory_order_release);
        publishAcquisitionStopped();
        return;
    }
    for (int dmaIndex = 0; dmaIndex < dmaCount; ++dmaIndex)
    {
        if (!_isRunning.load(std::memory_order_acquire)) break;
        startChannel(static_cast<unsigned int>(dmaIndex), frames);
    }

    _startingChannels.store(false, std::memory_order_release);
    if (_activeChannels.load(std::memory_order_acquire) == 0)
    {
        _isRunning.store(false, std::memory_order_release);
        publishAcquisitionStopped();
    }
}

void Framegrabber::startChannel(const unsigned int dmaIndex, const std::size_t frames)
{
    Fg_Struct* handle = nullptr;
    std::size_t bufferCount = 0;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        handle = _handle;
        bufferCount = _dmaBufferCount;
    }
    if (!handle || !_isRunning.load(std::memory_order_acquire))
    {
        return;
    }

    const auto readIntegerParameter = [handle, dmaIndex](const int parameterId,
                                                         std::int64_t& output) -> bool
    {
        const FgParamTypes type = Fg_getParameterTypeById(
            handle,
            parameterId,
            static_cast<int>(dmaIndex));
        switch (type)
        {
        case FG_PARAM_TYPE_INT32_T:
        {
            std::int32_t value = 0;
            const int result = Fg_getParameterWithType(
                handle,
                parameterId,
                &value,
                dmaIndex,
                type);
            output = value;
            return result == FG_OK;
        }
        case FG_PARAM_TYPE_UINT32_T:
        {
            std::uint32_t value = 0;
            const int result = Fg_getParameterWithType(
                handle,
                parameterId,
                &value,
                dmaIndex,
                type);
            output = value;
            return result == FG_OK;
        }
        case FG_PARAM_TYPE_INT64_T:
        {
            std::int64_t value = 0;
            const int result = Fg_getParameterWithType(
                handle,
                parameterId,
                &value,
                dmaIndex,
                type);
            output = value;
            return result == FG_OK;
        }
        case FG_PARAM_TYPE_UINT64_T:
        case FG_PARAM_TYPE_SIZE_T:
        {
            std::uint64_t value = 0;
            const int result = Fg_getParameterWithType(
                handle,
                parameterId,
                &value,
                dmaIndex,
                type);
            if (value > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()))
            {
                return false;
            }
            output = static_cast<std::int64_t>(value);
            return result == FG_OK;
        }
        default:
            return false;
        }
    };

    std::int64_t widthValue = 0;
    std::int64_t heightValue = 0;
    std::int64_t formatValue = 0;
    if (!readIntegerParameter(FG_WIDTH, widthValue)
        || !readIntegerParameter(FG_HEIGHT, heightValue)
        || !readIntegerParameter(FG_FORMAT, formatValue)
        || widthValue > (std::numeric_limits<int>::max)()
        || heightValue > (std::numeric_limits<int>::max)()
        || formatValue > (std::numeric_limits<int>::max)())
    {
        log("DMA(" + std::to_string(dmaIndex) + ") image geometry is unavailable.", true);
        return;
    }
    const int width = static_cast<int>(widthValue);
    const int height = static_cast<int>(heightValue);
    const int sdkFormat = static_cast<int>(formatValue);

    std::int64_t areaTriggerMode = -1;
    std::int64_t triggerState = -1;
    const bool hasAreaTriggerMode =
        readIntegerParameter(FG_AREATRIGGERMODE, areaTriggerMode);
    const bool hasTriggerState = readIntegerParameter(FG_TRIGGERSTATE, triggerState);
    if (hasAreaTriggerMode || hasTriggerState)
    {
        log(
            "DMA(" + std::to_string(dmaIndex) + ") starting with "
                + "FG_AREATRIGGERMODE="
                + (hasAreaTriggerMode ? std::to_string(areaTriggerMode) : "unavailable")
                + ", FG_TRIGGERSTATE="
                + (hasTriggerState ? std::to_string(triggerState) : "unavailable")
                + ".");
    }

    std::int64_t bitAlignmentValue = FG_RIGHT_ALIGNED;
    const bool hasBitAlignment = readIntegerParameter(FG_BITALIGNMENT, bitAlignmentValue);
    const BitAlignment bitAlignment = !hasBitAlignment
        ? BitAlignment::Packed
        : bitAlignmentValue == FG_LEFT_ALIGNED
            ? BitAlignment::MostSignificant
            : BitAlignment::LeastSignificant;

    const PixelFormat pixelFormat = toPixelFormat(sdkFormat);
    const int sdkPixelBits = Fg_getBitsPerPixel(sdkFormat);
    const int reportedPixelBits = sdkPixelBits > 0
        ? sdkPixelBits
        : bitsPerPixel(pixelFormat);
    // A format without a known depth is never refused: buffers are sized as raw bytes (one byte
    // per pixel) and the frames are delivered with the SDK format code for the consumer to fit.
    const int pixelBits = reportedPixelBits > 0 ? reportedPixelBits : 8;
    const int pixelBytes = (pixelBits + 7) / 8;
    if (reportedPixelBits <= 0)
    {
        log("DMA(" + std::to_string(dmaIndex) + ") has no known pixel layout for FG_FORMAT="
                + std::to_string(sdkFormat) + "; delivering the raw bytes unchanged.",
            true);
    }
    if (width <= 0 || height <= 0)
    {
        log("DMA(" + std::to_string(dmaIndex) + ") has an invalid image geometry: " + std::to_string(width)
                + "x" + std::to_string(height) + ".",
            true);
        return;
    }

    if (static_cast<std::size_t>(width)
        > (std::numeric_limits<std::size_t>::max)() / static_cast<std::size_t>(pixelBytes))
    {
        log("DMA(" + std::to_string(dmaIndex) + ") image row size overflows address space.", true);
        return;
    }
    const std::size_t rowBytes = static_cast<std::size_t>(width)
                                 * static_cast<std::size_t>(pixelBytes);
    if (rowBytes > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        log("DMA(" + std::to_string(dmaIndex) + ") image row size exceeds the supported stride range.", true);
        return;
    }
    if (static_cast<std::size_t>(height)
        > (std::numeric_limits<std::size_t>::max)() / rowBytes)
    {
        log("DMA(" + std::to_string(dmaIndex) + ") image size overflows address space.", true);
        return;
    }
    const std::size_t frameBytes = rowBytes * static_cast<std::size_t>(height);
    if (bufferCount > static_cast<std::size_t>(FRAMEINDEX_MAX)
        || bufferCount > (std::numeric_limits<std::size_t>::max)() / frameBytes)
    {
        log("DMA(" + std::to_string(dmaIndex) + ") buffer allocation is too large.", true);
        return;
    }

    const bool managedMode = _managedCaptureMode.load(std::memory_order_acquire);
    std::shared_ptr<const FramegrabberDetail::FixedBufferHooks> fixedHooks;
    {
        std::lock_guard<std::mutex> lock(_captureTransactionMutex);
        fixedHooks = _fixedBufferHooks;
    }

    dma_mem* memory = nullptr;
    bool usingFixedBuffers = false;
    std::shared_ptr<DmaChannel::FixedState> fixedState;
    std::shared_ptr<void> fixedOwner;
    std::size_t activeBufferCount = bufferCount;

    if (fixedHooks && fixedHooks->acquire && fixedHooks->deliver
        && frameBytes <= (std::numeric_limits<std::size_t>::max)() - 3U)
    {
        // Basler FramegrabberSDK requires per-buffer size divisible by 4 without remainder (-7080 otherwise).
        const std::size_t slotBytes = (frameBytes + 3U) & ~std::size_t{3U};
        auto state = std::make_shared<DmaChannel::FixedState>();
        state->handle = handle;
        state->dmaIndex = dmaIndex;
        std::weak_ptr<DmaChannel::FixedState> weakState(state);
        const auto reuse = [weakState](const std::size_t bufferIndex) {
            const auto live = weakState.lock();
            if (!live) return;
            std::lock_guard<std::mutex> lock(live->mu);
            if (!live->active || !live->handle || !live->memory
                || bufferIndex >= live->blockedPic.size())
            {
                return;
            }
            const frameindex_t pic = live->blockedPic[bufferIndex];
            if (pic <= 0) return;
            live->blockedPic[bufferIndex] = 0;
            // Keep live->mu across the leaf SDK unblock call so teardown cannot Fg_FreeMemHead
            // while FG_UNBLOCK is still referencing live->memory.
            (void)Fg_setStatusEx(live->handle, FG_UNBLOCK, pic, live->dmaIndex, live->memory);
        };
        // Whatever keeps the consumer's buffers from being used, this DMA can still run with its own.
        std::string refusal = "the consumer gave no usable buffers";
        FramegrabberDetail::FixedBufferAllocation alloc;
        try
        {
            alloc = fixedHooks->acquire(dmaIndex, slotBytes, bufferCount, reuse);
            state->blockedPic.assign(alloc.buffers.size(), 0);
        }
        catch (const std::exception& exception)
        {
            alloc = {};
            refusal = exception.what();
        }
        catch (...)
        {
            alloc = {};
            refusal = "unknown exception";
        }

        bool valid = !alloc.buffers.empty()
            && alloc.buffers.size() >= bufferCount
            && alloc.buffers.size() <= static_cast<std::size_t>(FRAMEINDEX_MAX)
            && alloc.bytes >= slotBytes
            && alloc.buffers.size() <= (std::numeric_limits<std::size_t>::max)() / slotBytes;
        if (valid)
        {
            for (void* const ptr : alloc.buffers)
            {
                if (!ptr || (reinterpret_cast<std::uintptr_t>(ptr) & 3U) != 0U)
                {
                    valid = false;
                    break;
                }
            }
        }
        if (valid)
        {
            dma_mem* const head = Fg_AllocMemHead(
                handle,
                slotBytes * alloc.buffers.size(),
                static_cast<frameindex_t>(alloc.buffers.size()));
            if (head)
            {
                bool addedAll = true;
                for (std::size_t i = 0; i < alloc.buffers.size(); ++i)
                {
                    if (Fg_AddMem(handle, alloc.buffers[i], slotBytes,
                                  static_cast<frameindex_t>(i), head) < 0)
                    {
                        addedAll = false;
                        break;
                    }
                }
                if (addedAll)
                {
                    state->memory = head;
                    state->bases = std::move(alloc.buffers);
                    memory = head;
                    usingFixedBuffers = true;
                    fixedState = std::move(state);
                    fixedOwner = std::move(alloc.owner);
                    activeBufferCount = fixedState->bases.size();
                }
                else
                {
                    refusal = "Fg_AddMem: " + safeString(Fg_getErrorDescription(nullptr, Fg_getLastErrorNumber(nullptr)));
                    Fg_FreeMemHead(handle, head);
                }
            }
            else
            {
                refusal = "Fg_AllocMemHead: " + safeString(Fg_getErrorDescription(nullptr, Fg_getLastErrorNumber(nullptr)));
            }
        }
        if (!usingFixedBuffers)
        {
            log("DMA(" + std::to_string(dmaIndex) + ") cannot write into the consumer's buffers, so frames are copied: "
                    + refusal, true);
            {
                std::lock_guard<std::mutex> lock(state->mu);
                state->active = false;
            }
            alloc.owner.reset();
        }
    }

    std::shared_ptr<OwnedBufferPool> ownedBufferPool;
    try
    {
        if (!managedMode)
        {
            ownedBufferPool = OwnedBufferPool::create(
                frameBytes,
                bufferCount);
        }
    }
    catch (const std::exception& exception)
    {
        log(
            "DMA(" + std::to_string(dmaIndex)
                + ") owned buffer pool allocation failed: "
                + exception.what(),
            true);
        return;
    }

    assert(!managedMode || !ownedBufferPool);

    if (!usingFixedBuffers)
    {
        memory = Fg_AllocMemEx(
            handle,
            frameBytes * bufferCount,
            static_cast<frameindex_t>(bufferCount));
        if (!memory)
        {
            log("DMA(" + std::to_string(dmaIndex) + ") buffer allocation failed.", true);
            return;
        }
    }

    auto channel = std::make_unique<DmaChannel>();
    channel->index = dmaIndex;
    channel->memory = memory;
    channel->userMemoryHead = usingFixedBuffers;
    channel->fixedState = fixedState;
    channel->fixedBufferOwner = fixedOwner;
    channel->ownedBufferPool = std::move(ownedBufferPool);
    DmaChannel* channelPtr = channel.get();
    std::unique_lock<std::mutex> registrationLock(_stateMutex);
    if (!_isRunning.load(std::memory_order_acquire))
    {
        registrationLock.unlock();
        if (usingFixedBuffers)
        {
            {
                std::lock_guard<std::mutex> lock(fixedState->mu);
                fixedState->active = false;
            }
            Fg_FreeMemHead(handle, memory);
            fixedOwner.reset();
        }
        else
        {
            Fg_FreeMemEx(handle, memory);
        }
        return;
    }
    _channels[dmaIndex] = std::move(channel);
    _activeChannels.fetch_add(1, std::memory_order_acq_rel);
    try
    {
        channelPtr->thread = std::thread(
            [this, channelPtr, handle, frames, width, height, sdkFormat, pixelFormat, pixelBits,
             reportedPixelBits, pixelBytes, bitAlignment, frameBytes,
             bufferCount = activeBufferCount, managedMode, usingFixedBuffers, fixedState, fixedHooks]
            {
                const unsigned int dmaIndex = channelPtr->index;
                {
                    std::lock_guard<std::mutex> lock(_stateMutex);
                    channelPtr->workerThreadId = std::this_thread::get_id();
                }
                const int acquireResult =
                    Fg_AcquireEx(handle, static_cast<int>(dmaIndex), GRAB_INFINITE,
                                 usingFixedBuffers ? ACQ_BLOCK : ACQ_STANDARD,
                                 channelPtr->memory);
                if (acquireResult != FG_OK)
                {
                    const std::string reason =
                        "DMA(" + std::to_string(dmaIndex) + ") acquisition start failed: " +
                        safeString(Fg_getErrorDescription(nullptr, acquireResult)) + ".";
                    log(reason, true);
                    if (!channelPtr->stopRequested.load(std::memory_order_acquire))
                    {
                        notifyCaptureEnded(dmaIndex, reason, acquireResult == FG_DEVICE_REMOVED);
                    }
                    finishChannel(*channelPtr);
                    return;
                }
                channelPtr->acquisitionStarted.store(true, std::memory_order_release);

                FramegrabberDetail::CaptureCameraFacts cameraFacts;
                const std::string startFailure = startCameraAcquisitionForChannel(dmaIndex, cameraFacts);
                if (!startFailure.empty())
                {
                    // A CXP channel cannot deliver frames without its camera stream.
                    // Stop the DMA worker instead of spinning the frame wait loop.
                    if (!channelPtr->stopRequested.load(std::memory_order_acquire))
                    {
                        notifyCaptureEnded(dmaIndex, startFailure);
                    }
                    finishChannel(*channelPtr);
                    return;
                }
                channelPtr->cameraStarted.store(true, std::memory_order_release);

                std::optional<std::uint64_t> timestampFrequency;
                if (std::uint64_t frequency = 0;
                    Fg_getParameterEx(handle, FG_TIMESTAMP_LONG_FREQUENCY, &frequency, 0, nullptr, 0) == FG_OK)
                {
                    timestampFrequency = frequency;
                }
                using Watch = FramegrabberDetail::ConnectionWatch;
                Watch watch([this] { return boardAnswers(); },
                            [this, dmaIndex] { return cameraAnswers(dmaIndex); }, Watch::Clock::now());
                const std::string boardLostReason =
                    "DMA(" + std::to_string(dmaIndex) + ") lost the frame grabber board: it no longer answers. "
                    "Check that the board is seated and powered, then search for devices again.";

                frameindex_t lastPicture = 0;
                // The number the board gave an image; it counts images that found no free buffer as well.
                const auto imageNumberOf = [&](const frameindex_t picture) -> std::optional<std::uint64_t> {
                    frameindex_t number = 0;
                    if (Fg_getParameterEx(handle, FG_IMAGE_NUMBER, &number, static_cast<int>(dmaIndex),
                                          channelPtr->memory, picture) != FG_OK || number < 0)
                        return std::nullopt;
                    return static_cast<std::uint64_t>(number);
                };
                std::optional<std::uint64_t> lastImageNumber;
                std::size_t delivered = 0;
                bool zeroBytesWarningLogged = false;
                bool storageWarningLogged = false;
                // Counts one frame's fitted anomalies and logs the first and every hundredth
                // occurrence per reason, like the other per-run warnings.
                const auto countAnomalies = [this, channelPtr, dmaIndex](
                    const FramegrabberDetail::FrameAnomalies& record)
                {
                    const auto countReason = [&](const FramegrabberDetail::FrameAnomalyReason reason,
                                                 const std::uint64_t amount,
                                                 const FramegrabberDetail::FrameAnomalyEvidence* evidence)
                    {
                        const auto before = channelPtr->anomalies[static_cast<std::size_t>(reason)]
                            .fetch_add(amount, std::memory_order_relaxed);
                        if (before != 0 && (before + amount) / 100U == before / 100U) return;
                        std::string message = "DMA(" + std::to_string(dmaIndex) + ") fitted frame anomaly "
                            + FramegrabberDetail::frameAnomalyName(reason) + " (count="
                            + std::to_string(before + amount) + ")";
                        if (evidence)
                        {
                            message += ": " + std::to_string(evidence->width) + "x"
                                + std::to_string(evidence->height) + ", stride="
                                + std::to_string(evidence->sourceStride) + ", planned="
                                + std::to_string(evidence->plannedBytes) + " bytes, readable="
                                + std::to_string(evidence->readableBytes) + " bytes, FG_FORMAT="
                                + std::to_string(evidence->sourceFormat);
                        }
                        log(message + "; the frame is published as fitted.", true);
                    };
                    for (std::size_t index = 0; index < record.count; ++index)
                    {
                        countReason(record.entries[index].reason, 1U, &record.entries[index]);
                    }
                    if (record.overflow == 0) return;
                    for (std::size_t index = 0; index < record.overflowByReason.size(); ++index)
                    {
                        if (record.overflowByReason[index] != 0)
                        {
                            countReason(static_cast<FramegrabberDetail::FrameAnomalyReason>(index),
                                        record.overflowByReason[index], nullptr);
                        }
                    }
                };
                while (!channelPtr->stopRequested.load(std::memory_order_acquire))
                {
                    const frameindex_t nextPicture =
                        lastPicture < FRAMEINDEX_MAX ? lastPicture + 1 : 1;
                    const frameindex_t picture = usingFixedBuffers
                        ? Fg_getImageEx(
                            handle,
                            SEL_NEXT_IMAGE,
                            0,
                            static_cast<int>(dmaIndex),
                            kFrameWaitTimeoutSeconds,
                            channelPtr->memory)
                        : Fg_getLastPicNumberBlockingEx(
                            handle,
                            nextPicture,
                            static_cast<int>(dmaIndex),
                            kFrameWaitTimeoutSeconds,
                            channelPtr->memory);
                    const bool stopping = channelPtr->stopRequested.load(std::memory_order_acquire);
                    const auto waitOutcome = channelPtr->diagnostics.noteWaitResult(picture, stopping);
                    using WaitOutcome = FramegrabberDetail::ProducerRuntimeCounters::WaitOutcome;
                    // The tested classification owns both loop action and failure accounting.
                    if (waitOutcome == WaitOutcome::Idle)
                    {
                        if (stopping) continue;
                        const Watch::State state = watch.waitedWithoutFrame(Watch::Clock::now());
                        if (state == Watch::State::Connected) continue;
                        // A stop that began while the hardware was asked is not a loss.
                        if (channelPtr->stopRequested.load(std::memory_order_acquire)) break;
                        const bool boardLost = state == Watch::State::BoardLost;
                        std::string reason = boardLostReason;
                        if (!boardLost)
                        {
                            channelPtr->cameraLost.store(true, std::memory_order_release);
                            reason = "DMA(" + std::to_string(dmaIndex) + ") lost the camera: it no longer answers. "
                                "Check the camera cable and power, then start again.";
                        }
                        log(reason, true);
                        notifyCaptureEnded(dmaIndex, reason, boardLost);
                        break;
                    }
                    if (waitOutcome == WaitOutcome::Ended)
                    {
                        if (!stopping)
                        {
                            // FG_TRANSFER_NOT_ACTIVE: the driver ended the acquisition, for
                            // example after its FG_TIMEOUT. Waiting again cannot succeed.
                            const bool boardLost = picture == FG_DEVICE_REMOVED || watch.boardGone();
                            const std::string reason = boardLost
                                ? boardLostReason
                                : "DMA(" + std::to_string(dmaIndex) + ") acquisition ended: "
                                    + safeString(Fg_getErrorDescription(nullptr, static_cast<int>(picture)))
                                    + " (" + std::to_string(picture) + ").";
                            log(reason, true);
                            notifyCaptureEnded(dmaIndex, reason, boardLost);
                        }
                        break;
                    }
                    watch.frameArrived(Watch::Clock::now());

                    const auto imageNumber = managedMode || usingFixedBuffers ? imageNumberOf(picture) : std::nullopt;
                    if (usingFixedBuffers)
                    {
                        // While every buffer is blocked the board drops images without giving them a picture number.
                        if (imageNumber && lastImageNumber && *imageNumber > *lastImageNumber + 1U)
                        {
                            channelPtr->skipped.fetch_add(*imageNumber - *lastImageNumber - 1U,
                                                          std::memory_order_relaxed);
                        }
                        lastImageNumber = imageNumber;
                    }
                    else if (picture > nextPicture)
                    {
                        // ACQ_STANDARD returns the newest frame; older frames are skipped.
                        channelPtr->skipped.fetch_add(
                            static_cast<std::uint64_t>(picture - nextPicture),
                            std::memory_order_relaxed);
                    }
                    lastPicture = picture;
                    const auto unblockIfFixed = [&]() {
                        if (usingFixedBuffers)
                            (void)Fg_setStatusEx(handle, FG_UNBLOCK, picture, dmaIndex, channelPtr->memory);
                    };
                    const auto* source = static_cast<const std::uint8_t*>(Fg_getImagePtrEx(
                        handle, picture, static_cast<int>(dmaIndex), channelPtr->memory));
                    if (!source)
                    {
                        unblockIfFixed();
                        channelPtr->rejected.fetch_add(1, std::memory_order_relaxed);
                        continue;
                    }

                    std::size_t transferLength = 0;
                    const int transferResult = Fg_getParameterEx(
                        handle,
                        FG_TRANSFER_LEN,
                        &transferLength,
                        static_cast<int>(dmaIndex),
                        channelPtr->memory,
                        picture);
                    FramegrabberDetail::FrameAnomalies layoutAnomalies;
                    FramegrabberDetail::PayloadInput payloadInput;
                    payloadInput.transferKnown = transferResult == FG_OK;
                    payloadInput.transferLength = transferLength;
                    payloadInput.height = height;
                    payloadInput.pixelBits = pixelBits;
                    payloadInput.configuredWidth = width;
                    payloadInput.frameBytes = frameBytes;
                    payloadInput.sourceFormat = sdkFormat;
                    const FramegrabberDetail::PayloadLayout payloadLayout =
                        FramegrabberDetail::resolvePayloadLayout(payloadInput, layoutAnomalies);
                    if (!payloadLayout.hasData)
                    {
                        // The device delivered zero bytes: there is nothing to fit or publish.
                        unblockIfFixed();
                        channelPtr->rejected.fetch_add(1, std::memory_order_relaxed);
                        if (!zeroBytesWarningLogged)
                        {
                            log("DMA(" + std::to_string(dmaIndex)
                                    + ") delivered a frame with zero bytes; nothing to publish.",
                                true);
                            zeroBytesWarningLogged = true;
                        }
                        continue;
                    }
                    const std::size_t payloadBytes = payloadLayout.bytes;
                    const std::size_t payloadStride = payloadLayout.stride;
                    const int imageWidth = payloadLayout.width;

                    if (channelPtr->stopRequested.load(std::memory_order_acquire))
                    {
                        unblockIfFixed();
                        break;
                    }

                    if (usingFixedBuffers)
                    {
                        std::size_t bufferIndex = fixedState->bases.size();
                        for (std::size_t i = 0; i < fixedState->bases.size(); ++i)
                        {
                            if (fixedState->bases[i] == source)
                            {
                                bufferIndex = i;
                                break;
                            }
                        }
                        if (bufferIndex >= fixedState->bases.size() || !fixedHooks || !fixedHooks->deliver)
                        {
                            unblockIfFixed();
                            channelPtr->rejected.fetch_add(1, std::memory_order_relaxed);
                            continue;
                        }

                        const std::uint64_t frameSeq =
                            _frameSeq.fetch_add(1, std::memory_order_acq_rel) + 1;
                        FramegrabberDetail::CaptureFrameDescriptor descriptor;
                        descriptor.size = payloadBytes;
                        descriptor.width = imageWidth;
                        descriptor.height = height;
                        descriptor.stride = static_cast<int>(payloadStride);
                        descriptor.bitsPerPixel = reportedPixelBits;
                        descriptor.bytesPerPixel = pixelBytes;
                        descriptor.fgFormat = sdkFormat;
                        descriptor.pixelFormat = pixelFormat;
                        descriptor.bitAlignment = bitAlignment;
                        descriptor.dmaIndex = dmaIndex;
                        descriptor.frameSeq = frameSeq;
                        descriptor.camera = cameraFacts;
                        if (_cameraWrites.load(std::memory_order_acquire) != cameraFacts.cameraWritesWhenRead)
                        {
                            descriptor.camera.exposureTimeUs.reset();
                        }
                        descriptor.captureFacts.timestampFrequency = timestampFrequency;
                        {
                            descriptor.captureFacts.frameId = imageNumber;
                            unsigned int imageTag = 0;
                            if (Fg_getParameterEx(handle, FG_IMAGE_TAG, &imageTag,
                                    static_cast<int>(dmaIndex), channelPtr->memory,
                                    picture) == FG_OK) {
                                descriptor.captureFacts.imageTag =
                                    static_cast<std::uint64_t>(imageTag);
                            }
                            std::uint64_t timestampTicks = 0;
                            if (Fg_getParameterEx(handle, FG_TIMESTAMP_LONG, &timestampTicks,
                                    static_cast<int>(dmaIndex), channelPtr->memory,
                                    picture) == FG_OK) {
                                descriptor.captureFacts.timestampTicks = timestampTicks;
                            }
                        }

                        // Record blocked picture BEFORE deliver() so a synchronous reuse() on
                        // shortage/drop/refusal unblocks it cleanly.
                        {
                            std::lock_guard<std::mutex> lock(fixedState->mu);
                            fixedState->blockedPic[bufferIndex] = picture;
                        }
                        bool deliveredToConsumer = false;
                        using Outcome = FramegrabberDetail::CaptureTransactionOutcome;
                        Outcome outcome = Outcome::DroppedInvalidOrFailed;
                        {
                            CallbackReentry callbackScope(*this);
                            try
                            {
                                outcome = fixedHooks->deliver(
                                    descriptor, channelPtr->fixedBufferOwner, bufferIndex,
                                    payloadLayout.readable, layoutAnomalies, deliveredToConsumer);
                            }
                            catch (const std::exception& exception)
                            {
                                channelPtr->diagnostics.noteFailure();
                                log(std::string("Fixed buffer delivery failed: ") + exception.what(), true);
                                outcome = Outcome::DroppedInvalidOrFailed;
                            }
                            catch (...)
                            {
                                channelPtr->diagnostics.noteFailure();
                                log("Fixed buffer delivery failed with an unknown exception.", true);
                                outcome = Outcome::DroppedInvalidOrFailed;
                            }
                        }
                        if (!deliveredToConsumer)
                        {
                            // Consumer did not take the buffer (reuse will not run); unblock now.
                            frameindex_t picToUnblock = 0;
                            {
                                std::lock_guard<std::mutex> lock(fixedState->mu);
                                picToUnblock = fixedState->blockedPic[bufferIndex];
                                fixedState->blockedPic[bufferIndex] = 0;
                            }
                            if (picToUnblock > 0)
                            {
                                (void)Fg_setStatusEx(handle, FG_UNBLOCK, picToUnblock, dmaIndex,
                                                     channelPtr->memory);
                            }
                        }

                        if (outcome == Outcome::AbortedStop
                            || channelPtr->stopRequested.load(std::memory_order_acquire))
                        {
                            break;
                        }
                        countAnomalies(layoutAnomalies);
                        switch (outcome)
                        {
                        case Outcome::Delivered:
                            channelPtr->diagnostics.noteFrameDelivered(true);
                            ++delivered;
                            channelPtr->delivered.fetch_add(1, std::memory_order_relaxed);
                            break;
                        case Outcome::DroppedNoCredit:
                        case Outcome::DroppedStorageRefused:
                            channelPtr->poolExhausted.fetch_add(1, std::memory_order_relaxed);
                            break;
                        case Outcome::DroppedInvalidOrFailed:
                            channelPtr->diagnostics.noteFailure();
                            channelPtr->diagnostics.noteFrameDelivered(false);
                            break;
                        case Outcome::AbortedStop:
                            break;
                        }
                        if (outcome == Outcome::Delivered && frames != 0 && delivered >= frames)
                        {
                            break;
                        }
                        continue;
                    }

                    if (managedMode)
                    {
                        std::shared_ptr<const FramegrabberDetail::CaptureTransactionSlot> transactionSlot;
                        {
                            std::lock_guard<std::mutex> lock(_captureTransactionMutex);
                            transactionSlot = _captureTransaction;
                        }
                        if (!transactionSlot || !transactionSlot->fn)
                        {
                            channelPtr->poolExhausted.fetch_add(1, std::memory_order_relaxed);
                            if (!storageWarningLogged)
                            {
                                log("DMA(" + std::to_string(dmaIndex)
                                        + ") managed capture transaction is not configured.",
                                    true);
                                storageWarningLogged = true;
                            }
                            continue;
                        }

                        const std::uint64_t frameSeq =
                            _frameSeq.fetch_add(1, std::memory_order_acq_rel) + 1;
                        FramegrabberDetail::CaptureFrameDescriptor descriptor;
                        descriptor.size = payloadBytes;
                        descriptor.width = imageWidth;
                        descriptor.height = height;
                        descriptor.stride = static_cast<int>(payloadStride);
                        descriptor.bitsPerPixel = reportedPixelBits;
                        descriptor.bytesPerPixel = pixelBytes;
                        descriptor.fgFormat = sdkFormat;
                        descriptor.pixelFormat = pixelFormat;
                        descriptor.bitAlignment = bitAlignment;
                        descriptor.dmaIndex = dmaIndex;
                        descriptor.frameSeq = frameSeq;
                        descriptor.camera = cameraFacts;
                        if (_cameraWrites.load(std::memory_order_acquire) != cameraFacts.cameraWritesWhenRead)
                        {
                            descriptor.camera.exposureTimeUs.reset();
                        }
                        descriptor.captureFacts.timestampFrequency = timestampFrequency;

                        // Sample all per-image facts against the same DMA buffer and picture
                        // number the transaction copies; failed or unavailable queries leave the
                        // optional fact absent instead of synthesizing zero.
                        {
                            descriptor.captureFacts.frameId = imageNumber;
                            unsigned int imageTag = 0;
                            if (Fg_getParameterEx(handle, FG_IMAGE_TAG, &imageTag,
                                    static_cast<int>(dmaIndex), channelPtr->memory,
                                    picture) == FG_OK) {
                                descriptor.captureFacts.imageTag =
                                    static_cast<std::uint64_t>(imageTag);
                            }
                            std::uint64_t timestampTicks = 0;
                            if (Fg_getParameterEx(handle, FG_TIMESTAMP_LONG, &timestampTicks,
                                    static_cast<int>(dmaIndex), channelPtr->memory,
                                    picture) == FG_OK) {
                                descriptor.captureFacts.timestampTicks = timestampTicks;
                            }
                        }

                        class DmaCopyGate final : public FramegrabberDetail::CaptureCopyGate
                        {
                        public:
                            DmaCopyGate(Fg_Struct* fgHandle,
                                        dma_mem* dmaMemory,
                                        unsigned int channelIndex,
                                        std::size_t bufferDepth,
                                        frameindex_t pic,
                                        const std::uint8_t* dmaSource,
                                        std::size_t readableBytes,
                                        const std::atomic<bool>& stopFlag) noexcept
                                : _handle(fgHandle)
                                , _memory(dmaMemory)
                                , _dmaIndex(channelIndex)
                                , _bufferCount(bufferDepth)
                                , _picture(pic)
                                , _source(dmaSource)
                                , _readable(readableBytes)
                                , _stopRequested(stopFlag)
                            {
                            }

                            bool copyAndVerify(
                                std::uint8_t* destination,
                                const FramegrabberDetail::CaptureCopyPlan& plan) noexcept override
                            {
                                if (_attempted || !destination || plan.destinationStride == 0
                                    || plan.rows == 0
                                    || plan.rows > plan.capacity / plan.destinationStride)
                                {
                                    return false;
                                }
                                _attempted = true;
                                if (_stopRequested.load(std::memory_order_acquire))
                                {
                                    _stopped = true;
                                    return false;
                                }
                                // Only bytes the SDK buffer holds are read; the rest is zero-filled.
                                FramegrabberDetail::copyPayloadRows(
                                    destination, plan.destinationStride, plan.rows, _source,
                                    plan.sourceStride, _readable);
                                if (_stopRequested.load(std::memory_order_acquire))
                                {
                                    _stopped = true;
                                    return false;
                                }

                                // ACQ_STANDARD does not protect frame buffers. Verify the driver
                                // did not advance into the reuse window while copying.
                                const frameindex_t grabbed = Fg_getStatusEx(
                                    _handle,
                                    NUMBER_OF_GRABBED_IMAGES,
                                    0,
                                    _dmaIndex,
                                    _memory);
                                if (grabbed > 0
                                    && grabbed - _picture
                                        >= static_cast<frameindex_t>(_bufferCount) - 1)
                                {
                                    _overwritten = true;
                                    return false;
                                }
                                return true;
                            }

                            [[nodiscard]] bool overwritten() const noexcept { return _overwritten; }
                            [[nodiscard]] bool stopped() const noexcept { return _stopped; }

                        private:
                            Fg_Struct* _handle;
                            dma_mem* _memory;
                            unsigned int _dmaIndex;
                            std::size_t _bufferCount;
                            frameindex_t _picture;
                            const std::uint8_t* _source;
                            std::size_t _readable;
                            const std::atomic<bool>& _stopRequested;
                            bool _attempted = false;
                            bool _overwritten = false;
                            bool _stopped = false;
                        };

                        DmaCopyGate copyGate(
                            handle,
                            channelPtr->memory,
                            dmaIndex,
                            bufferCount,
                            picture,
                            source,
                            payloadLayout.readable,
                            channelPtr->stopRequested);
                        copyGate.anomalies = layoutAnomalies;

                        using Outcome = FramegrabberDetail::CaptureTransactionOutcome;
                        Outcome outcome = Outcome::DroppedInvalidOrFailed;
                        {
                            CallbackReentry callbackScope(*this);
                            try
                            {
                                outcome = transactionSlot->fn(descriptor, copyGate);
                            }
                            catch (const std::exception& exception)
                            {
                                channelPtr->diagnostics.noteFailure();
                                log(std::string("Capture transaction failed: ") + exception.what(), true);
                                outcome = Outcome::DroppedInvalidOrFailed;
                            }
                            catch (...)
                            {
                                channelPtr->diagnostics.noteFailure();
                                log("Capture transaction failed with an unknown exception.", true);
                                outcome = Outcome::DroppedInvalidOrFailed;
                            }
                        }

                        if (copyGate.stopped()
                            || outcome == Outcome::AbortedStop
                            || channelPtr->stopRequested.load(std::memory_order_acquire))
                        {
                            break;
                        }
                        countAnomalies(copyGate.anomalies);
                        if (copyGate.overwritten())
                        {
                            channelPtr->overwritten.fetch_add(1, std::memory_order_relaxed);
                            continue;
                        }
                        switch (outcome)
                        {
                        case Outcome::Delivered:
                            channelPtr->diagnostics.noteFrameDelivered(true);
                            ++delivered;
                            channelPtr->delivered.fetch_add(1, std::memory_order_relaxed);
                            break;
                        case Outcome::DroppedNoCredit:
                        case Outcome::DroppedStorageRefused:
                            channelPtr->poolExhausted.fetch_add(1, std::memory_order_relaxed);
                            break;
                        case Outcome::DroppedInvalidOrFailed:
                            channelPtr->diagnostics.noteFailure();
                            channelPtr->diagnostics.noteFrameDelivered(false);
                            break;
                        case Outcome::AbortedStop:
                            break;
                        }
                        if (outcome == Outcome::Delivered && frames != 0 && delivered >= frames)
                        {
                            break;
                        }
                        continue;
                    }

                    assert(!managedMode);
                    OwnedBufferPool::Lease ownedBytes = channelPtr->ownedBufferPool
                        ? channelPtr->ownedBufferPool->acquire()
                        : OwnedBufferPool::Lease{};
                    if (!ownedBytes)
                    {
                        channelPtr->poolExhausted.fetch_add(1, std::memory_order_relaxed);
                        continue;
                    }
                    if (channelPtr->stopRequested.load(std::memory_order_acquire))
                    {
                        break;
                    }
                    FramegrabberDetail::copyPayloadRows(
                        ownedBytes.get(), payloadStride, static_cast<std::size_t>(height), source,
                        payloadStride, payloadLayout.readable);
                    countAnomalies(layoutAnomalies);

                    // ACQ_STANDARD does not protect frame buffers. The buffer of `picture`
                    // is reused by frame picture + bufferCount, whose transfer can start
                    // once picture + bufferCount - 1 is complete. Drop a copy that may
                    // contain data from that later transfer.
                    const frameindex_t grabbed = Fg_getStatusEx(
                        handle,
                        NUMBER_OF_GRABBED_IMAGES,
                        0,
                        dmaIndex,
                        channelPtr->memory);
                    if (grabbed > 0
                        && grabbed - picture
                            >= static_cast<frameindex_t>(bufferCount) - 1)
                    {
                        channelPtr->overwritten.fetch_add(1, std::memory_order_relaxed);
                        continue;
                    }

                    Image image;
                    image.storage = std::move(ownedBytes);
                    image.size = payloadBytes;
                    image.width = imageWidth;
                    image.height = height;
                    image.stride = static_cast<int>(payloadStride);
                    image.bitsPerPixel = pixelBits;
                    image.bytesPerPixel = pixelBytes;
                    image.fgFormat = sdkFormat;
                    image.pixelFormat = pixelFormat;
                    image.bitAlignment = bitAlignment;
                    image.dmaIndex = dmaIndex;
                    image.frameSeq = _frameSeq.fetch_add(1, std::memory_order_acq_rel) + 1;

                    std::vector<GrabCallback> callbacks;
                    {
                        std::lock_guard<std::mutex> lock(_grabCallbackMutex);
                        callbacks.reserve(_grabCallbacks.size());
                        for (const auto& item : _grabCallbacks)
                        {
                            callbacks.push_back(item.second);
                        }
                    }
                    bool consumerDelivered = false;
                    for (const GrabCallback& callback : callbacks)
                    {
                        CallbackReentry callbackScope(*this);
                        try
                        {
                            callback(image, image.frameSeq);
                            consumerDelivered = true;
                        }
                        catch (const std::exception& exception)
                        {
                            channelPtr->diagnostics.noteFailure();
                            log(std::string("Grab callback failed: ") + exception.what(), true);
                        }
                        catch (...)
                        {
                            channelPtr->diagnostics.noteFailure();
                            log("Grab callback failed with an unknown exception.", true);
                        }
                    }

                    channelPtr->diagnostics.noteFrameDelivered(consumerDelivered);
                    ++delivered;
                    channelPtr->delivered.fetch_add(1, std::memory_order_relaxed);
                    if (frames != 0 && delivered >= frames)
                    {
                        break;
                    }
                }

                finishChannel(*channelPtr);
            });
    }
    catch (const std::exception& exception)
    {
        channelPtr->memory = nullptr;
        channelPtr->fixedBufferOwner.reset();
        _channels[dmaIndex].reset();
        _activeChannels.fetch_sub(1, std::memory_order_acq_rel);
        registrationLock.unlock();
        if (usingFixedBuffers)
        {
            {
                std::lock_guard<std::mutex> lock(fixedState->mu);
                fixedState->active = false;
            }
            Fg_FreeMemHead(handle, memory);
            fixedOwner.reset();
        }
        else
        {
            Fg_FreeMemEx(handle, memory);
        }
        log("DMA(" + std::to_string(dmaIndex) + ") worker creation failed: " + exception.what(),
            true);
        return;
    }
    registrationLock.unlock();
}

void Framegrabber::finishChannel(DmaChannel& channel)
{
    Fg_Struct* handle = nullptr;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        handle = _handle;
        ChannelStatistics statistics;
        statistics.dmaIndex = channel.index;
        statistics.delivered = channel.delivered.load(std::memory_order_relaxed);
        statistics.consumerDelivered = channel.diagnostics.delivered();
        statistics.failed = channel.diagnostics.failed();
        statistics.skipped = channel.skipped.load(std::memory_order_relaxed);
        statistics.overwritten = channel.overwritten.load(std::memory_order_relaxed);
        statistics.rejected = channel.rejected.load(std::memory_order_relaxed);
        statistics.poolExhausted = channel.poolExhausted.load(std::memory_order_relaxed);
        channel.copyAnomalies(statistics.anomalies);
        _lastStatistics.push_back(statistics);
        std::uint64_t fitted = 0;
        for (const auto total : statistics.anomalies) fitted += total;
        if (statistics.skipped != 0 || statistics.overwritten != 0 || statistics.rejected != 0
            || statistics.poolExhausted != 0 || fitted != 0)
        {
            log("DMA(" + std::to_string(channel.index) + ") run finished: delivered="
                + std::to_string(statistics.delivered) + ", skipped="
                + std::to_string(statistics.skipped) + ", overwritten="
                + std::to_string(statistics.overwritten) + ", rejected="
                + std::to_string(statistics.rejected) + ", poolExhausted="
                + std::to_string(statistics.poolExhausted) + ", anomalies="
                + std::to_string(fitted) + ".",
                statistics.overwritten != 0 || statistics.poolExhausted != 0);
        }
    }

    stopChannelHardware(channel, handle);
    if (channel.fixedState)
    {
        std::lock_guard<std::mutex> fixedLock(channel.fixedState->mu);
        channel.fixedState->active = false;
    }
    std::shared_ptr<void> releasedOwner;
    {
        dma_mem* retained = nullptr;
        bool retainedUserHead = false;
        std::shared_ptr<void> retainedOwner;
        {
            std::lock_guard<std::mutex> resourceLock(channel.resourceMutex);
            if (handle && channel.memory)
            {
                if (FramegrabberStopSequence::shouldKeepDmaMemory(channel.dmaStopFailed))
                {
                    // The DMA may still write to this memory, and Fg_FreeMemEx / Fg_FreeMemHead
                    // refuses while a transfer is active. Keep the handle (and any user buffer
                    // owner) for the retry before the next start instead of freeing it. The buffers
                    // stay blocked: somebody may still read a frame that such a DMA would overwrite.
                    log("DMA(" + std::to_string(channel.index)
                            + ") buffer memory is kept because the DMA stop failed; "
                              "it is released before the next start.",
                        true);
                    retained = channel.memory;
                    retainedUserHead = channel.userMemoryHead;
                    retainedOwner = std::move(channel.fixedBufferOwner);
                }
                else
                {
                    if (channel.userMemoryHead)
                    {
                        (void)Fg_setStatusEx(handle, FG_UNBLOCK_ALL, 0, channel.index, channel.memory);
                    }
                    const char* const freeName = channel.userMemoryHead ? "Fg_FreeMemHead" : "Fg_FreeMemEx";
                    const int freeResult = channel.userMemoryHead
                        ? Fg_FreeMemHead(handle, channel.memory)
                        : Fg_FreeMemEx(handle, channel.memory);
                    if (freeResult != FG_OK)
                    {
                        const std::string text =
                            safeString(Fg_getErrorDescription(nullptr, freeResult));
                        log("DMA(" + std::to_string(channel.index) + ") " + freeName + " failed: " + text, true);
                        _stopFailures.add({channel.index, freeName, text});
                        retained = channel.memory;
                        retainedUserHead = channel.userMemoryHead;
                        retainedOwner = std::move(channel.fixedBufferOwner);
                    }
                    else
                    {
                        releasedOwner = std::move(channel.fixedBufferOwner);
                    }
                }
                channel.memory = nullptr;
                channel.userMemoryHead = false;
            }
            else
            {
                releasedOwner = std::move(channel.fixedBufferOwner);
            }
        }
        if (retained)
        {
            retainDmaMemory(channel.index, retained, retainedUserHead, std::move(retainedOwner));
        }
    }
    // Destroy consumer fixed buffers ONLY after Fg_FreeMemHead succeeded and outside all locks.
    releasedOwner.reset();

    const unsigned int previous = _activeChannels.fetch_sub(1, std::memory_order_acq_rel);
    if (FramegrabberDetail::acquisitionRunStopped(previous, _activeChannels, _startingChannels))
    {
        _isRunning.store(false, std::memory_order_release);
        publishAcquisitionStopped();
    }
}

bool Framegrabber::boardAnswers() const
{
    unsigned int boardIndex = 0;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        boardIndex = _boardIndex;
    }
    std::string status;
    return Fg_getStringSystemInformationForBoardIndex(boardIndex, INFO_BOARDSTATUS, PROP_ID_VALUE, status) == FG_OK
        && !status.empty()
        && (std::strtoull(status.c_str(), nullptr, 0) & INFO_BOARDSTATUS_DEAD) == 0;
}

bool Framegrabber::cameraAnswers(const unsigned int dmaIndex) const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    if (!_cameraControlRequired)
    {
        // Camera Link: the board sees the clock of the camera, also while no frame is triggered.
        int status = 0;
        return _handle
            && Fg_getParameterWithType(_handle, FG_CAMSTATUS, &status, dmaIndex, FG_PARAM_TYPE_INT32_T) == FG_OK
            && status > 0;
    }
    const CameraEntry* camera = findCamera(CameraTransport::CoaXPress, dmaIndex);
    return camera && camera->handle && camera->answersReads && readsCameraRegister(camera->handle);
}

void Framegrabber::readCameraFacts(const unsigned int dmaIndex,
                                   FramegrabberDetail::CaptureCameraFacts& facts) const
{
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        const CameraEntry* camera = findCamera(CameraTransport::CoaXPress, dmaIndex);
        if (!camera) return;
        facts.vendor = camera->info.vendor;
        facts.model = camera->info.model;
        facts.serialNumber = camera->info.serial;
    }
    const auto featureText = [this, dmaIndex](const char* name) -> std::optional<std::string>
    {
        ParameterValue value{std::string{}};
        if (!getCameraFeature(CameraTransport::CoaXPress, dmaIndex, name, value)) return std::nullopt;
        return std::get<std::string>(value);
    };
    // Read first: a write that arrives while the values are read makes the exposure doubtful.
    facts.cameraWritesWhenRead = _cameraWrites.load(std::memory_order_acquire);
    const auto mode = featureText("ExposureMode");
    const auto automatic = featureText("ExposureAuto");
    ParameterValue exposure{0.0};
    if (FramegrabberDetail::exposureIsFixed(
            mode, automatic, getCameraFeatureXml(CameraTransport::CoaXPress, dmaIndex))
        && getCameraFeature(CameraTransport::CoaXPress, dmaIndex, "ExposureTime", exposure))
    {
        facts.exposureTimeUs = std::get<double>(exposure);
    }
}

std::string Framegrabber::startCameraAcquisitionForChannel(const unsigned int dmaIndex,
                                                           FramegrabberDetail::CaptureCameraFacts& facts)
{
    // Startup runs on the DMA worker, not under _lifecycleMutex. Serialize it with
    // the stop phase so a stop that already cleared _isRunning cannot be followed
    // by a new camera acquisition start.
    std::lock_guard<std::mutex> startupLock(_cameraStartupMutex);
    const std::string dma = "DMA(" + std::to_string(dmaIndex) + ")";
    const auto failed = [this](std::string reason)
    {
        setLastError(FG_ERROR, reason);
        return reason;
    };
    if (!_isRunning.load(std::memory_order_acquire))
    {
        return dma + " acquisition was stopped before the camera started.";
    }

    bool cameraControlRequired = false;
    bool cameraControlAvailable = false;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        cameraControlRequired = _cameraControlRequired;
        cameraControlAvailable = _cxpBoard != nullptr;
    }
    if (!cameraControlRequired)
    {
        // Test and non-CXP applets generate DMA frames without a CXP camera.
        return {};
    }
    if (!cameraControlAvailable)
    {
        return failed(dma + " cannot start: the camera control of this applet is not available. "
                            "Load the applet again.");
    }

    const std::string noCamera = "No camera answered on the port of " + dma
        + ". Check the CoaXPress cable and the camera power, then use Rediscover cameras and start again.";
    if (!connectCameraUnlocked(CameraTransport::CoaXPress, dmaIndex))
    {
        return failed(noCamera);
    }
    SgcCameraHandle* cameraHandle = nullptr;
    bool answersReads = false;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (const CameraEntry* camera = findCamera(CameraTransport::CoaXPress, dmaIndex))
        {
            cameraHandle = camera->handle;
            answersReads = camera->answersReads;
        }
    }
    // A camera that was unplugged since discovery still has its handle. Say so instead of
    // reporting whatever the first access to it runs into.
    const auto silent = [this, dmaIndex, answersReads] { return answersReads && !cameraAnswers(dmaIndex); };
    // Synchronize before this DMA starts so a camera that connected late still
    // matches the applet geometry.
    if (!synchronizeCameraGeometry(dmaIndex))
    {
        return failed(silent() ? noCamera
                               : dma + " cannot start: the camera image size could not be set to the applet's.");
    }
    readCameraFacts(dmaIndex, facts);

    const int result = Sgc_startAcquisition(cameraHandle, 1);
    if (result != SGC_OK)
    {
        log(dma + " camera acquisition start failed: " + safeString(Sgc_getErrorDescription(result)), true);
        return failed(silent() ? noCamera
                               : dma + " cannot start: the camera refused to start acquisition. "
                                       "Check the camera cable and power, then start again.");
    }
    return {};
}

void Framegrabber::stopChannelHardware(DmaChannel& channel, Fg_Struct* handle)
{
    // The callbacks carry the exchange guards and the resource lock, so the
    // product and the unit test run the same sequence function.
    FramegrabberStopSequence::Callbacks callbacks;
    callbacks.stopCamera = [this, &channel](const unsigned int dmaIndex) {
        if (!channel.cameraStarted.exchange(false, std::memory_order_acq_rel))
        {
            return SGC_OK;
        }
        SgcCameraHandle* cameraHandle = nullptr;
        {
            std::lock_guard<std::mutex> lock(_stateMutex);
            if (CameraEntry* camera = findCamera(CameraTransport::CoaXPress, dmaIndex))
            {
                cameraHandle = camera->handle;
            }
        }
        if (!cameraHandle) return SGC_OK;
        const int result = Sgc_stopAcquisition(cameraHandle, 1);
        return channel.cameraLost.load(std::memory_order_acquire) ? SGC_OK : result;
    };
    callbacks.cameraConnected = [this](const unsigned int dmaIndex) {
        SgcCameraHandle* cameraHandle = nullptr;
        SgcBoardHandle* board = nullptr;
        std::vector<FramegrabberStopSequence::CameraPortEntry> ports;
        {
            std::lock_guard<std::mutex> lock(_stateMutex);
            board = _cxpBoard;
            if (CameraEntry* camera = findCamera(CameraTransport::CoaXPress, dmaIndex))
            {
                cameraHandle = camera->handle;
            }
            ports.reserve(_cxpCameras.size());
            for (const CameraEntry& camera : _cxpCameras)
            {
                ports.push_back({camera.info.dmaIndex, camera.portKnown, camera.masterPort});
            }
        }
        // Ask this very camera first: CAM_PROP_ISCONNECTED is the CXP connection
        // state of its handle (siso_genicam.h). No lock is held during the query;
        // guarding the handle lifetime stays with the lifecycle lock of the caller.
        if (cameraHandle)
        {
            unsigned int connected = 0;
            unsigned int propertyType = SGC_PROPERTY_TYPE_UINT;
            if (Sgc_getCameraPropertyWithType(
                    cameraHandle, CAM_PROP_ISCONNECTED, &connected, &propertyType, nullptr) == SGC_OK
                && propertyType == SGC_PROPERTY_TYPE_UINT)
            {
                return connected != 0;
            }
        }
        if (!board)
        {
            return true; // Undeterminable: keep the stop failure.
        }
        // Fall back to the physical master port remembered at the scan; the DMA
        // index is not a port and must never be queried as one.
        return !FramegrabberStopSequence::cameraDisconnected(
            ports, dmaIndex, [board](const unsigned int physicalPort) {
                return Sgc_isCameraAvailable(board, physicalPort) != 0;
            });
    };
    callbacks.cameraCodeIsDisconnected = [](const int code) {
        return code == ERR_SGC_NOT_CONNECTED;
    };
    callbacks.cameraErrorText = [](const int code) {
        return safeString(Sgc_getErrorDescription(code));
    };
    // FG_TRANSFER_NOT_ACTIVE ("Transmission was not started", basler_fg.h
    // Fg_stopAcquireEx) is the already-stopped case and stays unreported. One
    // predicate drives both the keep-memory decision below and the collector.
    const auto dmaCodeIsNormal = [](const int code) { return code == FG_TRANSFER_NOT_ACTIVE; };
    callbacks.dmaCodeIsNormal = dmaCodeIsNormal;
    callbacks.stopDma = [handle, &channel, dmaCodeIsNormal](const unsigned int) {
        std::lock_guard<std::mutex> resourceLock(channel.resourceMutex);
        if (!handle || !channel.memory
            || !channel.acquisitionStarted.exchange(false, std::memory_order_acq_rel))
        {
            return FG_OK;
        }
        const int result =
            Fg_stopAcquireEx(handle, static_cast<int>(channel.index), channel.memory, 0);
        if (result != FG_OK && !dmaCodeIsNormal(result))
        {
            // Recorded on the channel while the lock is held, before the
            // collector hears about it: finishChannel must never free memory
            // of a DMA that did not stop, even when it runs from another
            // thread while this one is between the call and its report.
            channel.dmaStopFailed = true;
        }
        return result;
    };
    callbacks.dmaErrorText = [](const int code) {
        return safeString(Fg_getErrorDescription(nullptr, code));
    };

    const std::size_t failuresBefore = _stopFailures.size();
    // Documented order: stop the camera stream, then the frame grabber DMA.
    // Both steps run even when the one before failed. stopMutex serializes the
    // whole sequence per channel: a second thread that finds an exchange
    // guard already taken waits here instead of continuing into the next
    // step while the first thread is still inside a vendor call.
    {
        std::lock_guard<std::mutex> stopLock(channel.stopMutex);
        FramegrabberStopSequence::stopChannel(channel.index, callbacks, _stopFailures);
    }
    for (const auto& failure : _stopFailures.failuresSince(failuresBefore))
    {
        log("DMA(" + std::to_string(failure.dmaIndex) + ") " + failure.call + " failed: "
                + failure.error,
            true);
    }
}

void Framegrabber::retainDmaMemory(const unsigned int dmaIndex, dma_mem* memory,
                                   const bool userMemoryHead, std::shared_ptr<void> owner)
{
    if (!memory)
    {
        return;
    }
    std::lock_guard<std::mutex> lock(_stateMutex);
    if (_retainedDmaMemories.count(dmaIndex) != 0)
    {
        log("DMA(" + std::to_string(dmaIndex) + ") already has retained buffer memory.", true);
        return;
    }
    _retainedDmaMemories[dmaIndex] = RetainedDmaMemory{memory, userMemoryHead, std::move(owner)};
}

bool Framegrabber::releaseRetainedDmaMemory(const unsigned int dmaIndex)
{
    Fg_Struct* handle = nullptr;
    dma_mem* memory = nullptr;
    bool userMemoryHead = false;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        handle = _handle;
        if (const auto retained = _retainedDmaMemories.find(dmaIndex); retained != _retainedDmaMemories.end())
        {
            memory = retained->second.memory;
            userMemoryHead = retained->second.userMemoryHead;
        }
    }
    if (!memory)
    {
        return true;
    }
    std::shared_ptr<void> releasedOwner;
    if (!handle)
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (const auto it = _retainedDmaMemories.find(dmaIndex); it != _retainedDmaMemories.end())
        {
            releasedOwner = std::move(it->second.owner);
            _retainedDmaMemories.erase(it);
        }
        return true;
    }
    const int stopResult = Fg_stopAcquireEx(handle, static_cast<int>(dmaIndex), memory, 0);
    if (stopResult != FG_OK && stopResult != FG_TRANSFER_NOT_ACTIVE)
    {
        log("DMA(" + std::to_string(dmaIndex)
                + ") previous buffer memory could not be stopped before release: "
                + safeString(Fg_getErrorDescription(nullptr, stopResult)) + ".",
            true);
        return false;
    }
    if (userMemoryHead)
    {
        (void)Fg_setStatusEx(handle, FG_UNBLOCK_ALL, 0, dmaIndex, memory);
    }
    const int freeResult = userMemoryHead
        ? Fg_FreeMemHead(handle, memory)
        : Fg_FreeMemEx(handle, memory);
    if (freeResult != FG_OK)
    {
        log("DMA(" + std::to_string(dmaIndex)
                + ") previous buffer memory could not be released: "
                + safeString(Fg_getErrorDescription(nullptr, freeResult)) + ".",
            true);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (const auto it = _retainedDmaMemories.find(dmaIndex); it != _retainedDmaMemories.end())
        {
            releasedOwner = std::move(it->second.owner);
            _retainedDmaMemories.erase(it);
        }
    }
    releasedOwner.reset();
    return true;
}

void Framegrabber::requestStop()
{
    if (isLifecycleThread() || isAcquisitionThread())
    {
        requestStopChannels();
        return;
    }
    LifecycleLock lifecycleLock(*this);
    requestStopChannels();
}

void Framegrabber::publishAcquisitionStopped()
{
    if (_grabbingStatusPublished.exchange(false, std::memory_order_acq_rel))
    {
        notifyStatus(GrabbingStatus, false);
    }
}

void Framegrabber::requestStopChannels()
{
    _isRunning.store(false, std::memory_order_release);
    publishAcquisitionStopped();

    std::vector<DmaChannel*> channels;
    Fg_Struct* handle = nullptr;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        handle = _handle;
        channels.reserve(_channels.size());
        for (const auto& channel : _channels)
        {
            if (!channel)
            {
                continue;
            }
            channel->stopRequested.store(true, std::memory_order_release);
            if (channel->ownedBufferPool)
            {
                channel->ownedBufferPool->stop();
            }
            channels.push_back(channel.get());
        }
    }

    // A startup that already passed its liveness check may still be writing camera
    // geometry or starting the CXP stream. Wait for it before stopping hardware.
    {
        std::lock_guard<std::mutex> startupLock(_cameraStartupMutex);
    }

    if (!handle)
    {
        return;
    }
    for (DmaChannel* channel : channels)
    {
        stopChannelHardware(*channel, handle);
    }
}

bool Framegrabber::stop(std::string* errorMessage)
{
    if (errorMessage)
    {
        errorMessage->clear();
    }
    if (isLifecycleThread() || isAcquisitionThread())
    {
        // Only a request here; the failures collected while the workers finish
        // are reported by the next synchronous stop().
        requestStopChannels();
        return true;
    }
    LifecycleLock lifecycleLock(*this);
    requestStopChannels();
    joinStoppedChannels();
    const auto failures = _stopFailures.take();
    if (failures.empty())
    {
        return true;
    }
    if (errorMessage)
    {
        *errorMessage = FramegrabberStopSequence::formatFailures(failures);
    }
    return false;
}

bool Framegrabber::isAcquisitionThread() const
{
    const auto current = std::this_thread::get_id();
    std::lock_guard<std::mutex> lock(_stateMutex);
    for (const auto& channel : _channels)
    {
        if (channel && channel->workerThreadId == current)
        {
            return true;
        }
    }
    return false;
}

bool Framegrabber::joinStoppedChannels()
{
    std::vector<std::pair<std::thread*, std::thread::id>> threads;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        for (const auto& channel : _channels)
        {
            if (channel && channel->thread.joinable())
            {
                threads.emplace_back(&channel->thread, channel->workerThreadId);
            }
        }
    }

    bool allThreadsJoined = true;
    for (const auto& [thread, threadId] : threads)
    {
        if (threadId == std::this_thread::get_id())
        {
            allThreadsJoined = false;
            continue;
        }
        thread->join();
    }

    if (!allThreadsJoined)
    {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        _channels.clear();
    }
    return true;
}

bool Framegrabber::isGrabbing() const noexcept
{
    return _isRunning.load(std::memory_order_acquire);
}

int Framegrabber::getDMACount() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    if (!_handle)
    {
        return 0;
    }
    // FG_NR_OF_DMAS exists once per applet process; its index argument is the process.
    std::int32_t processes = 0;
    if (Fg_getParameterWithType(_handle, FG_NR_OF_PROCESSES, &processes, 0u) != FG_OK
        || processes <= 0)
    {
        processes = 1;
    }
    int count = 0;
    for (std::int32_t process = 0; process < processes; ++process)
    {
        std::int32_t dmas = 0;
        if (Fg_getParameterWithType(
                _handle,
                FG_NR_OF_DMAS,
                &dmas,
                static_cast<unsigned int>(process)) != FG_OK)
        {
            return process == 0 ? 0 : count;
        }
        count += (std::max)(0, static_cast<int>(dmas));
    }
    return count;
}

std::vector<Framegrabber::ChannelStatistics> Framegrabber::acquisitionStatistics() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    std::vector<ChannelStatistics> result = _lastStatistics;
    for (const auto& channel : _channels)
    {
        if (!channel)
        {
            continue;
        }
        ChannelStatistics statistics;
        statistics.dmaIndex = channel->index;
        statistics.delivered = channel->delivered.load(std::memory_order_relaxed);
        statistics.consumerDelivered = channel->diagnostics.delivered();
        statistics.failed = channel->diagnostics.failed();
        statistics.skipped = channel->skipped.load(std::memory_order_relaxed);
        statistics.overwritten = channel->overwritten.load(std::memory_order_relaxed);
        statistics.rejected = channel->rejected.load(std::memory_order_relaxed);
        statistics.poolExhausted = channel->poolExhausted.load(std::memory_order_relaxed);
        channel->copyAnomalies(statistics.anomalies);
        const auto existing = std::find_if(result.begin(), result.end(),
            [&statistics](const ChannelStatistics& item)
            {
                return item.dmaIndex == statistics.dmaIndex;
            });
        if (existing == result.end())
        {
            result.push_back(statistics);
        }
    }
    std::sort(result.begin(), result.end(), [](const auto& left, const auto& right)
    {
        return left.dmaIndex < right.dmaIndex;
    });
    return result;
}

std::vector<std::string> Framegrabber::getUpdatedFramegrabberList() const
{
    return _system ? _system->getFramegrabberList() : std::vector<std::string>{};
}

std::vector<std::string> Framegrabber::getCachedFramegrabberList() const
{
    return _system ? _system->getCachedFramegrabberList() : std::vector<std::string>{};
}

std::vector<FramegrabberSystem::BoardInfo> Framegrabber::getCachedBoardInfo() const
{
    return _system ? _system->getCachedBoardInfo() : std::vector<FramegrabberSystem::BoardInfo>{};
}

std::string Framegrabber::getBoardAppletPath(const std::string& boardName) const
{
    return _system ? _system->getBoardAppletPath(boardName) : std::string{};
}

void FramegrabberDetail::CaptureTransactionAccess::enableManagedCaptureMode(
    Framegrabber& grabber) noexcept
{
    grabber._managedCaptureMode.store(true, std::memory_order_release);
}

void FramegrabberDetail::CaptureTransactionAccess::setCaptureTransaction(
    Framegrabber& grabber,
    CaptureTransactionFn transaction)
{
    grabber._managedCaptureMode.store(true, std::memory_order_release);
    auto slot = transaction
        ? std::make_shared<const CaptureTransactionSlot>(CaptureTransactionSlot{std::move(transaction)})
        : std::shared_ptr<const CaptureTransactionSlot>{};
    std::lock_guard<std::mutex> lock(grabber._captureTransactionMutex);
    grabber._captureTransaction = std::move(slot);
}

void FramegrabberDetail::CaptureTransactionAccess::clearCaptureTransaction(
    Framegrabber& grabber) noexcept
{
    std::lock_guard<std::mutex> lock(grabber._captureTransactionMutex);
    grabber._captureTransaction.reset();
}

std::shared_ptr<const FramegrabberDetail::CaptureTransactionSlot>
FramegrabberDetail::CaptureTransactionAccess::snapshot(Framegrabber& grabber) noexcept
{
    std::lock_guard<std::mutex> lock(grabber._captureTransactionMutex);
    return grabber._captureTransaction;
}

void FramegrabberDetail::CaptureTransactionAccess::setFixedBufferHooks(
    Framegrabber& grabber, FixedBufferHooks hooks)
{
    auto slot = std::make_shared<const FixedBufferHooks>(std::move(hooks));
    std::lock_guard<std::mutex> lock(grabber._captureTransactionMutex);
    grabber._fixedBufferHooks = std::move(slot);
}

void FramegrabberDetail::CaptureTransactionAccess::clearFixedBufferHooks(
    Framegrabber& grabber) noexcept
{
    std::lock_guard<std::mutex> lock(grabber._captureTransactionMutex);
    grabber._fixedBufferHooks.reset();
}

std::shared_ptr<const FramegrabberDetail::FixedBufferHooks>
FramegrabberDetail::CaptureTransactionAccess::snapshotFixedBufferHooks(
    Framegrabber& grabber) noexcept
{
    std::lock_guard<std::mutex> lock(grabber._captureTransactionMutex);
    return grabber._fixedBufferHooks;
}

void Framegrabber::setDMABufferCount(const std::size_t count)
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    if (!_isRunning.load(std::memory_order_acquire))
    {
        // A frame copy is valid only until the next transfer completes; one buffer would drop every frame.
        _dmaBufferCount = (std::max<std::size_t>)(2, count);
    }
}

std::size_t Framegrabber::dmaBufferCount() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    return _dmaBufferCount;
}

std::string Framegrabber::getAppletFeatureXml(const unsigned int dmaIndex) const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    if (!_handle)
    {
        return {};
    }

    std::size_t size = 0;
    Fg_getParameterInfoXML(_handle, static_cast<int>(dmaIndex), nullptr, &size);
    if (size == 0 || size == (std::numeric_limits<std::size_t>::max)())
    {
        return {};
    }

    std::vector<char> buffer(size + 1, '\0');
    if (Fg_getParameterInfoXML(
            _handle,
            static_cast<int>(dmaIndex),
            buffer.data(),
            &size) != FG_OK)
    {
        return {};
    }
    return std::string(buffer.data());
}

std::vector<Framegrabber::AppletFeatureNode>
Framegrabber::getAppletFeatureModel(const unsigned int dmaIndex) const
{
    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (!_handle) return {};
        generation = _connectionGeneration;
    }
    std::vector<AppletFeatureNode> cachedModel;
    {
        std::lock_guard<std::mutex> lock(_appletFeatureModelMutex);
        const auto cached = _appletFeatureModels.find(dmaIndex);
        if (cached != _appletFeatureModels.end())
        {
            cachedModel = cached->second;
        }
    }
    if (!cachedModel.empty())
    {
        {
            std::lock_guard<std::mutex> lock(_stateMutex);
            if (!_handle || _connectionGeneration != generation) return {};
        }
        refreshAppletFeatureAccess(cachedModel, dmaIndex);
        std::lock_guard<std::mutex> lock(_stateMutex);
        return _handle && _connectionGeneration == generation ? cachedModel : std::vector<AppletFeatureNode>{};
    }

    const std::string xml = getAppletFeatureXml(dmaIndex);
    if (xml.empty())
    {
        return {};
    }

    std::vector<AppletFeatureNode> model;
    try
    {
        GenApi::CNodeMapRef nodeMap("FramegrabberApplet");
        nodeMap._LoadXMLFromString(xml.c_str());
        auto* root = dynamic_cast<GenApi::ICategory*>(nodeMap._GetNode("Root"));
        if (root)
        {
            GenApi::FeatureList_t features;
            root->GetFeatures(features);
            model.reserve(features.size());
            std::unordered_set<std::string> visiting;
            for (GenApi::IValue* value : features)
            {
                GenApi::INode* feature = value != nullptr ? value->GetNode() : nullptr;
                AppletFeatureNode node;
                if (buildAppletFeatureNode(feature, node, visiting))
                {
                    model.push_back(std::move(node));
                }
            }
        }
    }
    catch (const std::exception& exception)
    {
        log(std::string("Failed to build applet GenApi node map: ") + exception.what(), true);
        return {};
    }
    catch (...)
    {
        log("Failed to build applet GenApi node map.", true);
        return {};
    }

    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (!_handle || _connectionGeneration != generation)
        {
            return {};
        }
        std::function<void(std::vector<AppletFeatureNode>&)> enrich =
            [&](std::vector<AppletFeatureNode>& nodes)
            {
                for (AppletFeatureNode& node : nodes)
                {
                    if (node.kind == AppletFeatureKind::Category)
                    {
                        enrich(node.children);
                        continue;
                    }

                    int parameterId = node.parameterId >= 0
                        && node.parameterId <= (std::numeric_limits<int>::max)()
                        ? static_cast<int>(node.parameterId)
                        : Fg_getParameterIdByName(_handle, node.name.c_str());
                    if (parameterId < 0)
                    {
                        continue;
                    }
                    node.parameterId = parameterId;

                    if (const char* accessName = Fg_getParameterNameById(
                            _handle,
                            static_cast<unsigned int>(parameterId),
                            dmaIndex))
                    {
                        node.accessName = accessName;
                    }
                    if (node.accessName.empty())
                    {
                        node.accessName = node.name;
                    }

                    std::string symbolicName;
                    if (node.displayName == node.name
                        && Fg_getParameterPropertyWithTypeEx(
                               _handle,
                               parameterId,
                               PROP_ID_NAME,
                               symbolicName,
                               dmaIndex) == FG_OK
                        && !symbolicName.empty())
                    {
                        node.displayName = std::move(symbolicName);
                    }

                }
            };
        enrich(model);
    }

    refreshAppletFeatureAccess(model, dmaIndex);
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (!_handle || _connectionGeneration != generation)
        {
            return {};
        }
        std::lock_guard<std::mutex> modelLock(_appletFeatureModelMutex);
        _appletFeatureModels[dmaIndex] = model;
    }
    return model;
}

void Framegrabber::clearAppletFeatureModels()
{
    std::lock_guard<std::mutex> lock(_appletFeatureModelMutex);
    _appletFeatureModels.clear();
}

void Framegrabber::clearAppletFeatureModel(const unsigned int dmaIndex)
{
    std::lock_guard<std::mutex> lock(_appletFeatureModelMutex);
    _appletFeatureModels.erase(dmaIndex);
}

void Framegrabber::refreshAppletFeatureAccess(
    std::vector<AppletFeatureNode>& model,
    const unsigned int dmaIndex) const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    if (!_handle)
    {
        return;
    }

    std::function<void(std::vector<AppletFeatureNode>&)> refresh =
        [&](std::vector<AppletFeatureNode>& nodes)
        {
            for (AppletFeatureNode& node : nodes)
            {
                if (node.kind == AppletFeatureKind::Category)
                {
                    refresh(node.children);
                    continue;
                }
                if (node.parameterId < 0
                    || node.parameterId > (std::numeric_limits<int>::max)())
                {
                    node.readable = false;
                    node.writable = false;
                    continue;
                }

                std::int32_t access = 0;
                if (readAppletAccessFlags(
                        _handle,
                        static_cast<int>(node.parameterId),
                        dmaIndex,
                        access))
                {
                    node.readable =
                        (access & FP_PARAMETER_PROPERTY_ACCESS_READ) != 0;
                    node.writable = appletParameterWritable(
                        access,
                        _isRunning.load(std::memory_order_acquire));
                }
                else
                {
                    node.writable = node.writable
                        && !_isRunning.load(std::memory_order_acquire);
                }
            }
        };
    refresh(model);
}

bool Framegrabber::hasAppletParameter(const std::string& name) const
{
    if (name.empty())
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(_stateMutex);
    return _handle != nullptr && Fg_getParameterIdByName(_handle, name.c_str()) >= 0;
}

bool Framegrabber::getAppletParameter(const std::string& name,
                                      const unsigned int dmaIndex,
                                      ParameterValue& value,
                                      const bool silent) const
{
    int parameterId = -1;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (!_handle || name.empty())
        {
            return false;
        }
        parameterId = Fg_getParameterIdByName(_handle, name.c_str());
    }
    if (parameterId >= 0)
    {
        return getAppletParameterById(parameterId, dmaIndex, value, silent);
    }
    if (!silent)
    {
        log("Unknown applet parameter '" + name + "'.", true);
    }
    return false;
}

bool Framegrabber::getAppletParameterById(const std::int64_t parameterId,
                                          const unsigned int dmaIndex,
                                          ParameterValue& value,
                                          const bool silent) const
{
    if (parameterId < 0 || parameterId > (std::numeric_limits<int>::max)())
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(_stateMutex);
    if (!_handle)
    {
        return false;
    }
    const int sdkParameterId = static_cast<int>(parameterId);
    const FgParamTypes type = Fg_getParameterTypeById(
        _handle,
        sdkParameterId,
        static_cast<int>(dmaIndex));
    int result = FG_ERROR;
    switch (type)
    {
    case FG_PARAM_TYPE_INT32_T:
    {
        std::int32_t output = 0;
        result = Fg_getParameterWithType(_handle, sdkParameterId, &output, dmaIndex, type);
        value = output;
        break;
    }
    case FG_PARAM_TYPE_UINT32_T:
    {
        std::uint32_t output = 0;
        result = Fg_getParameterWithType(_handle, sdkParameterId, &output, dmaIndex, type);
        value = output;
        break;
    }
    case FG_PARAM_TYPE_INT64_T:
    {
        std::int64_t output = 0;
        result = Fg_getParameterWithType(_handle, sdkParameterId, &output, dmaIndex, type);
        value = output;
        break;
    }
    case FG_PARAM_TYPE_UINT64_T:
    {
        std::uint64_t output = 0;
        result = Fg_getParameterWithType(_handle, sdkParameterId, &output, dmaIndex, type);
        value = output;
        break;
    }
    case FG_PARAM_TYPE_SIZE_T:
    {
        std::size_t output = 0;
        result = Fg_getParameterWithType(_handle, sdkParameterId, &output, dmaIndex, type);
        value = static_cast<std::uint64_t>(output);
        break;
    }
    case FG_PARAM_TYPE_DOUBLE:
    {
        double output = 0.0;
        result = Fg_getParameterWithType(_handle, sdkParameterId, &output, dmaIndex, type);
        value = output;
        break;
    }
    case FG_PARAM_TYPE_CHAR_PTR:
    {
        // The std::string overload reads an SDK-allocated string of any length.
        std::string output;
        result = Fg_getParameterWithType(_handle, sdkParameterId, output, dmaIndex);
        value = std::move(output);
        break;
    }
    default:
        return false;
    }

    if (result != FG_OK && !silent)
    {
        log(
            "Failed to read applet parameter ID "
                + std::to_string(sdkParameterId) + " (SDK result "
                + std::to_string(result) + ").",
            true);
    }
    return result == FG_OK;
}

bool Framegrabber::setAppletParameter(const std::string& name,
                                      const unsigned int dmaIndex,
                                      const ParameterValue& value,
                                      const bool silent,
                                      const bool verifyReadBack)
{
    int parameterId = -1;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (!_handle || name.empty())
        {
            return false;
        }

        parameterId = Fg_getParameterIdByName(_handle, name.c_str());
    }
    return parameterId >= 0
        && setAppletParameterById(
            parameterId,
            dmaIndex,
            value,
            silent,
            verifyReadBack);
}

bool Framegrabber::setAppletParameterById(const std::int64_t parameterId,
                                          const unsigned int dmaIndex,
                                          const ParameterValue& value,
                                          const bool silent,
                                          const bool verifyReadBack,
                                          int* sdkResult)
{
    int result = FG_ERROR;
    struct ResultCopy
    {
        int* output;
        const int& result;
        ~ResultCopy()
        {
            if (output) *output = result;
        }
    } resultCopy{sdkResult, result};
    if (parameterId < 0 || parameterId > (std::numeric_limits<int>::max)())
    {
        result = FG_INVALID_PARAMETER;
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (!_handle)
        {
            result = FG_NOT_INIT;
            return false;
        }
        const int sdkParameterId = static_cast<int>(parameterId);
        std::int32_t access = 0;
        if (readAppletAccessFlags(
                _handle,
                sdkParameterId,
                dmaIndex,
                access)
            && !appletParameterWritable(
                access,
                _isRunning.load(std::memory_order_acquire)))
        {
            if (!silent)
            {
                log(
                    "Applet parameter ID " + std::to_string(parameterId)
                        + " is not writable in the current state.",
                    true);
            }
            result = FG_WRITE_ACCESS_DENIED;
            return false;
        }
        const FgParamTypes type = Fg_getParameterTypeById(
            _handle,
            sdkParameterId,
            static_cast<int>(dmaIndex));

        try
        {
            switch (type)
            {
            case FG_PARAM_TYPE_INT32_T:
            {
                const auto typed = std::get<std::int32_t>(value);
                result = Fg_setParameterWithType(_handle, sdkParameterId, &typed, dmaIndex, type);
                break;
            }
            case FG_PARAM_TYPE_UINT32_T:
            {
                const auto typed = std::get<std::uint32_t>(value);
                result = Fg_setParameterWithType(_handle, sdkParameterId, &typed, dmaIndex, type);
                break;
            }
            case FG_PARAM_TYPE_INT64_T:
            {
                const auto typed = std::get<std::int64_t>(value);
                result = Fg_setParameterWithType(_handle, sdkParameterId, &typed, dmaIndex, type);
                break;
            }
            case FG_PARAM_TYPE_UINT64_T:
            {
                const auto typed = std::get<std::uint64_t>(value);
                result = Fg_setParameterWithType(_handle, sdkParameterId, &typed, dmaIndex, type);
                break;
            }
            case FG_PARAM_TYPE_SIZE_T:
            {
                const auto typed = static_cast<std::size_t>(std::get<std::uint64_t>(value));
                result = Fg_setParameterWithType(_handle, sdkParameterId, &typed, dmaIndex, type);
                break;
            }
            case FG_PARAM_TYPE_DOUBLE:
            {
                const auto typed = std::get<double>(value);
                result = Fg_setParameterWithType(_handle, sdkParameterId, &typed, dmaIndex, type);
                break;
            }
            case FG_PARAM_TYPE_CHAR_PTR:
            {
                const auto& typed = std::get<std::string>(value);
                result = Fg_setParameterWithType(
                    _handle,
                    sdkParameterId,
                    typed.c_str(),
                    dmaIndex,
                    type);
                break;
            }
            default:
                result = FG_INVALID_PARAMETER;
                return false;
            }
        }
        catch (const std::bad_variant_access&)
        {
            result = FG_INVALID_PARAMETER;
            if (!silent)
            {
                log(
                    "Type mismatch for applet parameter ID "
                        + std::to_string(sdkParameterId) + ".",
                    true);
            }
            return false;
        }
    }

    if (result == FG_OK)
    {
        if (verifyReadBack)
        {
            ParameterValue actual = value;
            if (!getAppletParameterById(
                    parameterId,
                    dmaIndex,
                    actual,
                    true))
            {
                clearAppletFeatureModel(dmaIndex);
                if (!silent)
                {
                    log(
                        "Applet parameter ID " + std::to_string(parameterId)
                            + " was written but read-back verification failed.",
                        true);
                }
                return false;
            }
            if (!parameterValuesMatch(value, actual))
            {
                clearAppletFeatureModel(dmaIndex);
                if (!silent)
                {
                    log(
                        "Applet parameter ID " + std::to_string(parameterId)
                            + " read-back value does not match the requested value.",
                        true);
                }
                return false;
            }
        }
        clearAppletFeatureModel(dmaIndex);
        notifyNode(
            FeatureSource::Applet,
            CameraTransport::None,
            dmaIndex,
            std::to_string(parameterId));
        return true;
    }
    if (!silent)
    {
        log(
            "Failed to set applet parameter ID " + std::to_string(parameterId)
                + " (SDK result " + std::to_string(result) + ").",
            true);
    }
    return false;
}

bool Framegrabber::executeAppletCommand(const unsigned int dmaIndex, const std::string& name)
{
    int parameterId = -1;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (!_handle || name.empty())
        {
            return false;
        }
        parameterId = Fg_getParameterIdByName(_handle, name.c_str());
    }
    return parameterId >= 0 && executeAppletCommandById(dmaIndex, parameterId);
}

bool Framegrabber::executeAppletCommandById(
    const unsigned int dmaIndex,
    const std::int64_t parameterId,
    int* sdkResult)
{
    // Applet commands are often write-only; build the value from the declared SDK type
    // instead of reading the parameter first.
    std::optional<ParameterValue> command = appletParameterPrototype(parameterId, dmaIndex);
    if (!command)
    {
        if (sdkResult) *sdkResult = FG_INVALID_PARAMETER;
        return false;
    }
    bool integral = false;
    std::visit(
        [&integral](auto& value)
        {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_integral_v<T>)
            {
                value = static_cast<T>(1);
                integral = true;
            }
        },
        *command);
    if (!integral)
    {
        if (sdkResult) *sdkResult = FG_INVALID_PARAMETER;
        return false;
    }
    return setAppletParameterById(parameterId, dmaIndex, *command, false, false, sdkResult);
}

std::optional<Framegrabber::ParameterValue> Framegrabber::appletParameterPrototype(
    const std::int64_t parameterId,
    const unsigned int dmaIndex) const
{
    if (parameterId < 0 || parameterId > (std::numeric_limits<int>::max)())
    {
        return std::nullopt;
    }
    std::lock_guard<std::mutex> lock(_stateMutex);
    if (!_handle)
    {
        return std::nullopt;
    }
    switch (Fg_getParameterTypeById(_handle, static_cast<int>(parameterId), dmaIndex))
    {
    case FG_PARAM_TYPE_INT32_T:
        return ParameterValue{std::int32_t{0}};
    case FG_PARAM_TYPE_UINT32_T:
        return ParameterValue{std::uint32_t{0}};
    case FG_PARAM_TYPE_INT64_T:
        return ParameterValue{std::int64_t{0}};
    case FG_PARAM_TYPE_UINT64_T:
    case FG_PARAM_TYPE_SIZE_T:
        return ParameterValue{std::uint64_t{0}};
    case FG_PARAM_TYPE_DOUBLE:
        return ParameterValue{0.0};
    case FG_PARAM_TYPE_CHAR_PTR:
        return ParameterValue{std::string{}};
    default:
        return std::nullopt;
    }
}

Framegrabber::AppletParameterLimits Framegrabber::getAppletParameterLimits(
    const std::string& name, const unsigned int dmaIndex) const
{
    int parameterId = -1;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (!_handle || name.empty()) return {};
        parameterId = Fg_getParameterIdByName(_handle, name.c_str());
    }
    return getAppletParameterLimits(parameterId, dmaIndex);
}

Framegrabber::AppletParameterLimits Framegrabber::getAppletParameterLimits(
    const std::int64_t parameterId,
    const unsigned int dmaIndex) const
{
    AppletParameterLimits limits;
    if (parameterId < 0 || parameterId > (std::numeric_limits<int>::max)())
    {
        return limits;
    }
    std::lock_guard<std::mutex> lock(_stateMutex);
    if (!_handle)
    {
        return limits;
    }
    const int id = static_cast<int>(parameterId);
    const auto read = [this, id, dmaIndex](const FgProperty property, auto typed)
        -> std::optional<ParameterValue>
    {
        if (Fg_getParameterPropertyWithTypeEx(_handle, id, property, &typed, dmaIndex) != FG_OK)
        {
            return std::nullopt;
        }
        return ParameterValue{typed};
    };
    const auto readAll = [&](auto typed)
    {
        limits.minimum = read(PROP_ID_MIN, typed);
        limits.maximum = read(PROP_ID_MAX, typed);
        limits.increment = read(PROP_ID_STEP, typed);
    };
    switch (Fg_getParameterTypeById(_handle, id, dmaIndex))
    {
    case FG_PARAM_TYPE_INT32_T:
        readAll(std::int32_t{0});
        break;
    case FG_PARAM_TYPE_UINT32_T:
        readAll(std::uint32_t{0});
        break;
    case FG_PARAM_TYPE_INT64_T:
        readAll(std::int64_t{0});
        break;
    case FG_PARAM_TYPE_UINT64_T:
    case FG_PARAM_TYPE_SIZE_T:
        readAll(std::uint64_t{0});
        break;
    case FG_PARAM_TYPE_DOUBLE:
        readAll(0.0);
        break;
    default:
        break;
    }
    return limits;
}

std::vector<Framegrabber::CameraControlCapability>
Framegrabber::cameraControlCapabilities() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    std::vector<CameraControlCapability> capabilities;
    if (_cxpBoard)
    {
        capabilities.push_back(
            {CameraTransport::CoaXPress, true, true, true});
    }
    return capabilities;
}

bool Framegrabber::refreshCameras(const CameraTransport transport)
{
    if (isLifecycleThread() || isAcquisitionThread())
        return rejectLifecycleReentry("Refreshing cameras");
    if (transport != CameraTransport::CoaXPress)
    {
        return false;
    }
    LifecycleLock lifecycleLock(*this);
    const bool refreshed = refreshCamerasUnlocked(true);
    // Synchronize every camera that connected even when another channel failed.
    // Acquisition running is already rejected by refreshCamerasUnlocked.
    if (!_isRunning.load(std::memory_order_acquire))
    {
        synchronizeCameraGeometryToApplet();
    }
    return refreshed;
}

Framegrabber::CameraDiscovery Framegrabber::lastCameraDiscovery() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    return _lastCameraDiscovery;
}

bool Framegrabber::refreshCamerasUnlocked(const bool resetDiscovery)
{
    // The lifecycle lock keeps _cxpBoard alive; _stateMutex is not held during the
    // discovery wait so GUI and API state reads stay responsive.
    SgcBoardHandle* board = nullptr;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (!_cxpBoard || _isRunning.load(std::memory_order_acquire))
        {
            return false;
        }
        board = _cxpBoard;
        for (CameraEntry& camera : _cxpCameras)
        {
            if (camera.handle && camera.info.connected)
            {
                Sgc_disconnectCamera(camera.handle);
            }
        }
        _cxpCameras.clear();
    }

    // A single process scans every physical port. The mask must cover the actual
    // board port count: a Penta board has five CXP ports, so a fixed 0xf silently
    // omits port 4 and can hide the camera's control link. A repeated
    // Sgc_scanPorts only synchronizes with the first discovery; a reset restarts it.
    unsigned int portCount = 0;
    if (Sgc_getBoardPropertyWithType(
            board,
            BOARD_PROP_NR_OF_PORTS,
            &portCount,
            SGC_PROPERTY_TYPE_UINT,
            nullptr) != SGC_OK
        || portCount == 0
        || portCount > 32)
    {
        portCount = 4;
    }
    const unsigned int portMask = portCount == 32
        ? 0xffffffffu
        : ((1u << portCount) - 1u);
    const int scanResult = Sgc_scanPortsEx(
        board,
        portMask,
        kCameraDiscoveryTimeoutMilliseconds,
        LINK_SPEED_NONE,
        resetDiscovery ? SGC_SP_FLAG_RESET_DISCOVERY_INFOS : 0u);
    CameraDiscovery discovery;
    discovery.sdkResult = scanResult;
    discovery.topologyMismatch = scanResult == ERR_SGC_TOPOLOGY_MISMATCH;
    discovery.message = scanResult == SGC_OK
        ? std::string{}
        : safeString(Sgc_getErrorDescription(scanResult));
    if (discovery.topologyMismatch)
    {
        discovery.message += " Select an applet whose camera and link layout matches the "
                             "connected cameras; image data cannot be transferred correctly.";
    }
    if (scanResult != SGC_OK && !discovery.topologyMismatch)
    {
        log("CXP camera discovery: " + discovery.message + " (" + std::to_string(scanResult)
                + ").",
            true);
        std::lock_guard<std::mutex> lock(_stateMutex);
        _lastCameraDiscovery = std::move(discovery);
        return false;
    }
    if (discovery.topologyMismatch)
    {
        log("CXP camera discovery: " + discovery.message, true);
    }

    std::vector<CameraEntry> discovered;
    const int count = Sgc_getCameraCount(board);
    discovered.reserve(static_cast<std::size_t>((std::max)(0, count)));
    for (int index = 0; index < count; ++index)
    {
        SgcCameraHandle* handle = nullptr;
        if (Sgc_getCameraByIndex(board, static_cast<unsigned int>(index), &handle) != SGC_OK
            || !handle)
        {
            continue;
        }

        CameraEntry entry;
        entry.handle = handle;
        entry.info.transport = CameraTransport::CoaXPress;
        if (const SgcCameraInfo* info = Sgc_getCameraInfo(handle))
        {
            entry.info.vendor = safeString(info->deviceVendorName);
            entry.info.model = safeString(info->deviceModelName);
            entry.info.serial = safeString(info->deviceSerialNumber);
        }

        unsigned int propertyType = SGC_PROPERTY_TYPE_UINT;
        unsigned int dmaIndex = (std::numeric_limits<unsigned int>::max)();
        const int operatorResult = Sgc_getCameraPropertyWithType(
            handle,
            CAM_PROP_APPLETOPERATORINDEX,
            &dmaIndex,
            &propertyType,
            nullptr);
        if (operatorResult != SGC_OK)
        {
            // Without the applet operator index the camera cannot be bound to a DMA.
            log("CXP camera " + entry.info.displayName()
                    + " has no applet operator index: "
                    + safeString(Sgc_getErrorDescription(operatorResult)),
                true);
            continue;
        }
        entry.info.dmaIndex = dmaIndex;
        // The physical master port is not the DMA index (multi-link cameras and
        // crossed cables differ); remember it for the stop-time presence query.
        unsigned int masterPort = 0;
        if (Sgc_getCameraPropertyWithType(
                handle, CAM_PROP_MASTERPORT, &masterPort, &propertyType, nullptr) == SGC_OK)
        {
            entry.portKnown = true;
            entry.masterPort = masterPort;
        }
        discovered.push_back(std::move(entry));
    }

    bool allConnected = true;
    for (CameraEntry& camera : discovered)
    {
        if (!camera.handle || Sgc_connectCamera(camera.handle) != SGC_OK)
        {
            allConnected = false;
            log(
                "Failed to connect the discovered CXP camera on DMA "
                    + std::to_string(camera.info.dmaIndex) + ".",
                true);
            continue;
        }
        camera.info.connected = true;
        camera.answersReads = readsCameraRegister(camera.handle);
        camera.featureXml = readCameraXmlProperty(camera.handle);
        if (camera.featureXml.empty() && Sgc_loadCameraXml(camera.handle) == SGC_OK)
        {
            camera.featureXml = readCameraXmlProperty(camera.handle);
        }
    }

    std::lock_guard<std::mutex> lock(_stateMutex);
    _cxpCameras = std::move(discovered);
    _lastCameraDiscovery = std::move(discovery);
    return allConnected;
}

bool Framegrabber::synchronizeCameraGeometryToApplet()
{
    std::vector<unsigned int> dmaIndices;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        for (const CameraEntry& camera : _cxpCameras)
        {
            if (camera.info.connected)
            {
                dmaIndices.push_back(camera.info.dmaIndex);
            }
        }
    }

    bool allApplied = true;
    for (const unsigned int dmaIndex : dmaIndices)
    {
        allApplied = synchronizeCameraGeometry(dmaIndex) && allApplied;
    }
    return allApplied;
}

bool Framegrabber::synchronizeCameraGeometry(const unsigned int dmaIndex)
{
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        const CameraEntry* camera = findCamera(CameraTransport::CoaXPress, dmaIndex);
        if (!camera || !camera->info.connected)
        {
            return true;
        }
    }

    FramegrabberCameraGeometry::Callbacks callbacks;
    callbacks.readApplet =
        [this, dmaIndex](FramegrabberCameraGeometry::Size& size, std::string& error)
        {
            const bool hasWidthParameter = hasAppletParameter("FG_WIDTH");
            const bool hasHeightParameter = hasAppletParameter("FG_HEIGHT");
            if (!hasWidthParameter && !hasHeightParameter)
            {
                return FramegrabberCameraGeometry::ReadStatus::NotApplicable;
            }
            if (!hasWidthParameter || !hasHeightParameter)
            {
                error = "The applet exposes only one of FG_WIDTH and FG_HEIGHT.";
                return FramegrabberCameraGeometry::ReadStatus::Failed;
            }

            ParameterValue widthValue;
            ParameterValue heightValue;
            if (!getAppletParameter("FG_WIDTH", dmaIndex, widthValue, true)
                || !getAppletParameter("FG_HEIGHT", dmaIndex, heightValue, true))
            {
                error = "The applet geometry exists but could not be read.";
                return FramegrabberCameraGeometry::ReadStatus::Failed;
            }
            const auto width = integerParameter(widthValue);
            const auto height = integerParameter(heightValue);
            if (!width || !height)
            {
                error = "The applet geometry is not integral.";
                return FramegrabberCameraGeometry::ReadStatus::Failed;
            }
            size = {*width, *height};
            return FramegrabberCameraGeometry::ReadStatus::Available;
        };
    callbacks.readCamera =
        [this, dmaIndex](FramegrabberCameraGeometry::Size& size, std::string& error)
        {
            ParameterValue widthValue{std::int64_t{0}};
            ParameterValue heightValue{std::int64_t{0}};
            if (!getCameraFeature(CameraTransport::CoaXPress, dmaIndex, "Width", widthValue)
                || !getCameraFeature(CameraTransport::CoaXPress, dmaIndex, "Height", heightValue))
            {
                error = "The camera Width/Height could not be read.";
                return false;
            }
            const auto width = integerParameter(widthValue);
            const auto height = integerParameter(heightValue);
            if (!width || !height)
            {
                error = "The camera geometry is not integral.";
                return false;
            }
            size = {*width, *height};
            return true;
        };
    callbacks.writeCamera =
        [this, dmaIndex](const FramegrabberCameraGeometry::Size& target, std::string& error)
        {
            if (!setCameraFeature(
                    CameraTransport::CoaXPress, dmaIndex, "Width", target.width))
            {
                error = "The camera Width write failed.";
                return false;
            }
            if (!setCameraFeature(
                    CameraTransport::CoaXPress, dmaIndex, "Height", target.height))
            {
                error = "The camera Height write failed.";
                return false;
            }
            return true;
        };

    std::string error;
    const auto result = FramegrabberCameraGeometry::synchronize(callbacks, &error);
    if (result == FramegrabberCameraGeometry::Result::NotApplicable)
    {
        log(
            "Camera geometry synchronization is not applicable on DMA "
                + std::to_string(dmaIndex)
                + ": the applet exposes no FG_WIDTH/FG_HEIGHT.",
            false);
        return true;
    }
    if (result == FramegrabberCameraGeometry::Result::Failed)
    {
        setLastError(
            FG_ERROR,
            "Camera geometry synchronization failed on DMA "
                + std::to_string(dmaIndex) + ": " + error);
        return false;
    }
    return true;
}

std::vector<Framegrabber::CameraInfo>
Framegrabber::getCachedCameraList(const CameraTransport transport) const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    std::vector<CameraInfo> cameras;
    if (transport != CameraTransport::CoaXPress)
    {
        return cameras;
    }
    cameras.reserve(_cxpCameras.size());
    for (const CameraEntry& entry : _cxpCameras)
    {
        cameras.push_back(entry.info);
    }
    return cameras;
}

bool Framegrabber::connectCamera(const CameraTransport transport,
                                 const unsigned int dmaIndex)
{
    if (isLifecycleThread() || isAcquisitionThread())
        return rejectLifecycleReentry("Connecting a camera");
    // The lifecycle gate prevents a manual connect from racing grab(), close(),
    // refreshCameras() or configuration loading.
    LifecycleLock lifecycleLock(*this);
    clearLastError();
    if (_isRunning.load(std::memory_order_acquire))
    {
        setLastError(FG_ALREADY_STARTED, "A camera cannot be connected while acquisition is running.");
        return false;
    }
    if (!connectCameraUnlocked(transport, dmaIndex))
    {
        setLastError(FG_ERROR, "The camera could not be connected.");
        return false;
    }
    // Return this DMA's synchronization result, not the aggregate state of every
    // connected camera. A failed geometry write leaves the camera connected but
    // reports false and retains the diagnostic in lastError.
    return synchronizeCameraGeometry(dmaIndex);
}

bool Framegrabber::connectCameraUnlocked(const CameraTransport transport,
                                         const unsigned int dmaIndex)
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    CameraEntry* camera = findCamera(transport, dmaIndex);
    if (!camera || !camera->handle)
    {
        return false;
    }
    if (camera->info.connected)
    {
        return true;
    }
    if (Sgc_connectCamera(camera->handle) != SGC_OK)
    {
        return false;
    }
    camera->info.connected = true;
    camera->answersReads = readsCameraRegister(camera->handle);
    camera->featureXml = readCameraXmlProperty(camera->handle);
    if (camera->featureXml.empty() && Sgc_loadCameraXml(camera->handle) == SGC_OK)
    {
        camera->featureXml = readCameraXmlProperty(camera->handle);
    }
    return true;
}

void Framegrabber::disconnectCamera(const CameraTransport transport,
                                    const unsigned int dmaIndex)
{
    if (isLifecycleThread() || isAcquisitionThread())
    {
        static_cast<void>(rejectLifecycleReentry("Disconnecting a camera"));
        return;
    }
    // Serialize a manual disconnect with startup, grab, close and refresh. A live
    // camera must be stopped explicitly before it can be disconnected.
    LifecycleLock lifecycleLock(*this);
    clearLastError();
    if (_isRunning.load(std::memory_order_acquire))
    {
        setLastError(FG_ALREADY_STARTED, "A camera cannot be disconnected while acquisition is running.");
        return;
    }
    int result = SGC_OK;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        CameraEntry* camera = findCamera(transport, dmaIndex);
        if (camera && camera->handle && camera->info.connected)
        {
            result = Sgc_disconnectCamera(camera->handle);
            if (result == SGC_OK)
            {
                camera->info.connected = false;
                camera->featureXml.clear();
            }
        }
    }
    if (result != SGC_OK)
    {
        setLastError(
            FG_ERROR,
            "Failed to disconnect the CXP camera: "
                + safeString(Sgc_getErrorDescription(result)));
    }
}

std::string Framegrabber::getCameraFeatureXml(const CameraTransport transport,
                                              const unsigned int dmaIndex) const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    const CameraEntry* camera = findCamera(transport, dmaIndex);
    if (!camera || !camera->handle || !camera->info.connected)
    {
        return {};
    }

    return camera->featureXml;
}

bool Framegrabber::getCameraFeature(const CameraTransport transport,
                                    const unsigned int dmaIndex,
                                    const std::string& name,
                                    ParameterValue& value) const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    const CameraEntry* camera = findCamera(transport, dmaIndex);
    if (!camera || !camera->handle || !camera->info.connected)
    {
        return false;
    }

    return std::visit(
        [&](auto& current) -> bool
        {
            using T = std::decay_t<decltype(current)>;
            if constexpr (std::is_same_v<T, std::int32_t>
                          || std::is_same_v<T, std::int64_t>)
            {
                std::int64_t output = 0;
                if (Sgc_getIntegerValue(camera->handle, name.c_str(), &output) != SGC_OK)
                {
                    unsigned int booleanValue = 0;
                    if (Sgc_getBooleanValue(
                            camera->handle,
                            name.c_str(),
                            &booleanValue) != SGC_OK)
                    {
                        return false;
                    }
                    output = booleanValue;
                }
                current = static_cast<T>(output);
                return true;
            }
            else if constexpr (std::is_same_v<T, std::uint32_t>
                               || std::is_same_v<T, std::uint64_t>)
            {
                std::int64_t output = 0;
                if (Sgc_getIntegerValue(camera->handle, name.c_str(), &output) != SGC_OK)
                {
                    unsigned int booleanValue = 0;
                    if (Sgc_getBooleanValue(
                            camera->handle,
                            name.c_str(),
                            &booleanValue) != SGC_OK)
                    {
                        return false;
                    }
                    output = booleanValue;
                }
                current = static_cast<T>(output);
                return true;
            }
            else if constexpr (std::is_same_v<T, double>)
            {
                return Sgc_getFloatValue(camera->handle, name.c_str(), &current) == SGC_OK;
            }
            else
            {
                const char* output = nullptr;
                if (Sgc_getStringValue(camera->handle, name.c_str(), &output) != SGC_OK)
                {
                    if (Sgc_getEnumerationValueAsString(
                            camera->handle,
                            name.c_str(),
                            &output) != SGC_OK)
                    {
                        return false;
                    }
                }
                current = safeString(output);
                return true;
            }
        },
        value);
}

Framegrabber::AppletParameterLimits Framegrabber::getCameraFeatureLimits(
    const CameraTransport transport, const unsigned int dmaIndex,
    const std::string& name, const bool floatingPoint) const
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    const CameraEntry* camera = findCamera(transport, dmaIndex);
    if (!camera || !camera->handle || !camera->info.connected) return {};
    AppletParameterLimits limits;
    if (floatingPoint) {
        double minimum = 0, maximum = 0, increment = 0;
        if (Sgc_getFloatValueLimits(camera->handle, name.c_str(), &minimum, &maximum, &increment) == SGC_OK) {
            limits.minimum = minimum; limits.maximum = maximum; limits.increment = increment;
        }
    } else {
        std::int64_t minimum = 0, maximum = 0, increment = 0;
        if (Sgc_getIntegerValueLimits(camera->handle, name.c_str(), &minimum, &maximum, &increment) == SGC_OK) {
            limits.minimum = minimum; limits.maximum = maximum; limits.increment = increment;
        }
    }
    return limits;
}

bool Framegrabber::setCameraFeature(const CameraTransport transport,
                                    const unsigned int dmaIndex,
                                    const std::string& name,
                                    const ParameterValue& value,
                                    const bool verifyReadBack)
{
    bool success = false;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        CameraEntry* camera = findCamera(transport, dmaIndex);
        if (!camera || !camera->handle || !camera->info.connected)
        {
            return false;
        }

        // Before the write, so that no frame taken with the new value carries the old exposure.
        _cameraWrites.fetch_add(1, std::memory_order_acq_rel);
        success = std::visit(
            [&](const auto& current) -> bool
            {
                using T = std::decay_t<decltype(current)>;
                if constexpr (std::is_integral_v<T>)
                {
                    if (Sgc_setIntegerValue(
                            camera->handle,
                            name.c_str(),
                            static_cast<std::int64_t>(current)) == SGC_OK)
                    {
                        return true;
                    }
                    return Sgc_setBooleanValue(
                               camera->handle,
                               name.c_str(),
                               current != 0 ? 1u : 0u)
                           == SGC_OK;
                }
                else if constexpr (std::is_same_v<T, double>)
                {
                    return Sgc_setFloatValue(camera->handle, name.c_str(), current) == SGC_OK;
                }
                else
                {
                    if (Sgc_setStringValue(
                            camera->handle,
                            name.c_str(),
                            current.c_str()) == SGC_OK)
                    {
                        return true;
                    }
                    return Sgc_setEnumerationValue(
                               camera->handle,
                               name.c_str(),
                               current.c_str())
                           == SGC_OK;
                }
            },
            value);
    }

    if (success && verifyReadBack)
    {
        ParameterValue actual = value;
        if (!getCameraFeature(transport, dmaIndex, name, actual))
        {
            log(
                "Camera feature " + name
                    + " was written but read-back verification failed.",
                true);
            return false;
        }
        if (!parameterValuesMatch(value, actual))
        {
            log(
                "Camera feature " + name
                    + " read-back value does not match the requested value.",
                true);
            return false;
        }
    }
    if (success)
    {
        notifyNode(FeatureSource::Camera, transport, dmaIndex, name);
    }
    return success;
}

bool Framegrabber::executeCameraCommand(const CameraTransport transport,
                                        const unsigned int dmaIndex,
                                        const std::string& name)
{
    bool success = false;
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        CameraEntry* camera = findCamera(transport, dmaIndex);
        _cameraWrites.fetch_add(1, std::memory_order_acq_rel);
        success = camera
                  && camera->handle
                  && camera->info.connected
                  && Sgc_executeCommand(camera->handle, name.c_str()) == SGC_OK;
    }
    if (success)
    {
        notifyNode(FeatureSource::Camera, transport, dmaIndex, name);
    }
    return success;
}

Framegrabber::CameraEntry* Framegrabber::findCamera(const CameraTransport transport,
                                                    const unsigned int dmaIndex)
{
    if (transport != CameraTransport::CoaXPress)
    {
        return nullptr;
    }
    const auto it = std::find_if(
        _cxpCameras.begin(),
        _cxpCameras.end(),
        [dmaIndex](const CameraEntry& camera)
        {
            return camera.info.dmaIndex == dmaIndex;
        });
    return it == _cxpCameras.end() ? nullptr : &*it;
}

const Framegrabber::CameraEntry*
Framegrabber::findCamera(const CameraTransport transport,
                         const unsigned int dmaIndex) const
{
    if (transport != CameraTransport::CoaXPress)
    {
        return nullptr;
    }
    const auto it = std::find_if(
        _cxpCameras.begin(),
        _cxpCameras.end(),
        [dmaIndex](const CameraEntry& camera)
        {
            return camera.info.dmaIndex == dmaIndex;
        });
    return it == _cxpCameras.end() ? nullptr : &*it;
}

Framegrabber::PixelFormat Framegrabber::toPixelFormat(const int sdkFormat)
{
    switch (sdkFormat)
    {
    case FG_GRAY:
    case FG_GRAY_PLUS_PICNR:
        return PixelFormat::Mono8;
    case FG_GRAY10:
        return PixelFormat::Mono10Packed;
    case FG_GRAY12:
        return PixelFormat::Mono12Packed;
    case FG_GRAY14:
        return PixelFormat::Mono14Packed;
    case FG_GRAY16:
    case FG_GRAY16_PLUS_PICNR:
        return PixelFormat::Mono16;
    case FG_GRAY32:
        return PixelFormat::Mono32;
    case FG_BINARY:
        return PixelFormat::Binary;
    case FG_COL24:
        return PixelFormat::BGR24;
    case FG_COL32:
        return PixelFormat::RGBA32;
    case FG_COL48:
        return PixelFormat::BGR48;
    case FG_RGB8:
        return PixelFormat::RGB24;
    case FG_RGB10:
        return PixelFormat::RGB10Packed;
    case FG_RGB12:
        return PixelFormat::RGB12Packed;
    case FG_RGB14:
        return PixelFormat::RGB14Packed;
    case FG_RGB16:
        return PixelFormat::RGB48;
    case FG_RGBA8:
        return PixelFormat::RGBA32;
    case FG_RGBA10:
        return PixelFormat::RGBA10Packed;
    case FG_RGBA12:
        return PixelFormat::RGBA12Packed;
    case FG_RGBA14:
        return PixelFormat::RGBA14Packed;
    case FG_RGBA16:
        return PixelFormat::RGBA64;
    case FG_BGRA8:
        return PixelFormat::BGRA32;
    case FG_BGRA10:
        return PixelFormat::BGRA10Packed;
    case FG_BGRA12:
        return PixelFormat::BGRA12Packed;
    case FG_BGRA14:
        return PixelFormat::BGRA14Packed;
    case FG_BGRA16:
        return PixelFormat::BGRA64;
    case FG_COL30:
        return PixelFormat::BGR10Packed;
    case FG_COL36:
        return PixelFormat::BGR12Packed;
    case FG_COL42:
        return PixelFormat::BGR14Packed;
    case FG_RGBX32:
        return PixelFormat::RGBX32;
    case FG_RGBX40:
        return PixelFormat::RGBX10Packed;
    case FG_RGBX48:
        return PixelFormat::RGBX12Packed;
    case FG_RGBX56:
        return PixelFormat::RGBX14Packed;
    case FG_RGBX64:
        return PixelFormat::RGBX64;
    case YUV422_8:
    case FG_YUV422_8:
        return PixelFormat::YCbCr422_8;
    case FG_YCBCR422_8:
        return PixelFormat::YCbCr422_8_CbYCrY;
    case FG_BAYERGR8:
        return PixelFormat::BayerGR8;
    case FG_BAYERGR10:
        return PixelFormat::BayerGR10;
    case FG_BAYERGR12:
        return PixelFormat::BayerGR12;
    case FG_BAYERGR14:
        return PixelFormat::BayerGR14;
    case FG_BAYERGR16:
        return PixelFormat::BayerGR16;
    case FG_BAYERRG8:
        return PixelFormat::BayerRG8;
    case FG_BAYERRG10:
        return PixelFormat::BayerRG10;
    case FG_BAYERRG12:
        return PixelFormat::BayerRG12;
    case FG_BAYERRG14:
        return PixelFormat::BayerRG14;
    case FG_BAYERRG16:
        return PixelFormat::BayerRG16;
    case FG_BAYERGB8:
        return PixelFormat::BayerGB8;
    case FG_BAYERGB10:
        return PixelFormat::BayerGB10;
    case FG_BAYERGB12:
        return PixelFormat::BayerGB12;
    case FG_BAYERGB14:
        return PixelFormat::BayerGB14;
    case FG_BAYERGB16:
        return PixelFormat::BayerGB16;
    case FG_BAYERBG8:
        return PixelFormat::BayerBG8;
    case FG_BAYERBG10:
        return PixelFormat::BayerBG10;
    case FG_BAYERBG12:
        return PixelFormat::BayerBG12;
    case FG_BAYERBG14:
        return PixelFormat::BayerBG14;
    case FG_BAYERBG16:
        return PixelFormat::BayerBG16;
    case FG_BICOLOR_RGBG8:
        return PixelFormat::BiColorRGBG8;
    case FG_BICOLOR_RGBG10:
        return PixelFormat::BiColorRGBG10;
    case FG_BICOLOR_RGBG12:
        return PixelFormat::BiColorRGBG12;
    case FG_BICOLOR_GRGB8:
        return PixelFormat::BiColorGRGB8;
    case FG_BICOLOR_GRGB10:
        return PixelFormat::BiColorGRGB10;
    case FG_BICOLOR_GRGB12:
        return PixelFormat::BiColorGRGB12;
    case FG_BICOLOR_BGRG8:
        return PixelFormat::BiColorBGRG8;
    case FG_BICOLOR_BGRG10:
        return PixelFormat::BiColorBGRG10;
    case FG_BICOLOR_BGRG12:
        return PixelFormat::BiColorBGRG12;
    case FG_BICOLOR_GBGR8:
        return PixelFormat::BiColorGBGR8;
    case FG_BICOLOR_GBGR10:
        return PixelFormat::BiColorGBGR10;
    case FG_BICOLOR_GBGR12:
        return PixelFormat::BiColorGBGR12;
    case FG_RAW:
        return PixelFormat::Raw;
    case FG_JPEG:
        return PixelFormat::Jpeg;
    default:
        return PixelFormat::Unknown;
    }
}

int Framegrabber::bitsPerPixel(const PixelFormat pixelFormat)
{
    switch (pixelFormat)
    {
    case PixelFormat::Binary:
        return 1;
    case PixelFormat::Mono8:
    case PixelFormat::BayerGR8:
    case PixelFormat::BayerRG8:
    case PixelFormat::BayerGB8:
    case PixelFormat::BayerBG8:
    case PixelFormat::BiColorRGBG8:
    case PixelFormat::BiColorGRGB8:
    case PixelFormat::BiColorBGRG8:
    case PixelFormat::BiColorGBGR8:
        return 8;
    case PixelFormat::Mono10Packed:
    case PixelFormat::BayerGR10:
    case PixelFormat::BayerRG10:
    case PixelFormat::BayerGB10:
    case PixelFormat::BayerBG10:
    case PixelFormat::BiColorRGBG10:
    case PixelFormat::BiColorGRGB10:
    case PixelFormat::BiColorBGRG10:
    case PixelFormat::BiColorGBGR10:
        return 10;
    case PixelFormat::Mono12Packed:
    case PixelFormat::BayerGR12:
    case PixelFormat::BayerRG12:
    case PixelFormat::BayerGB12:
    case PixelFormat::BayerBG12:
    case PixelFormat::BiColorRGBG12:
    case PixelFormat::BiColorGRGB12:
    case PixelFormat::BiColorBGRG12:
    case PixelFormat::BiColorGBGR12:
        return 12;
    case PixelFormat::Mono14Packed:
    case PixelFormat::BayerGR14:
    case PixelFormat::BayerRG14:
    case PixelFormat::BayerGB14:
    case PixelFormat::BayerBG14:
        return 14;
    case PixelFormat::Mono16:
    case PixelFormat::BayerGR16:
    case PixelFormat::BayerRG16:
    case PixelFormat::BayerGB16:
    case PixelFormat::BayerBG16:
    case PixelFormat::YCbCr422_8:
    case PixelFormat::YCbCr422_8_CbYCrY:
        return 16;
    case PixelFormat::RGB24:
    case PixelFormat::BGR24:
        return 24;
    case PixelFormat::RGB30:
    case PixelFormat::RGB10Packed:
    case PixelFormat::BGR10Packed:
        return 30;
    case PixelFormat::Mono32:
    case PixelFormat::RGBA32:
    case PixelFormat::BGRA32:
    case PixelFormat::RGBX32:
        return 32;
    case PixelFormat::RGB12Packed:
    case PixelFormat::BGR12Packed:
        return 36;
    case PixelFormat::RGBA10Packed:
    case PixelFormat::BGRA10Packed:
    case PixelFormat::RGBX10Packed:
        return 40;
    case PixelFormat::RGB14Packed:
    case PixelFormat::BGR14Packed:
        return 42;
    case PixelFormat::RGB48:
    case PixelFormat::BGR48:
    case PixelFormat::RGBA12Packed:
    case PixelFormat::BGRA12Packed:
    case PixelFormat::RGBX12Packed:
        return 48;
    case PixelFormat::RGBA14Packed:
    case PixelFormat::BGRA14Packed:
    case PixelFormat::RGBX14Packed:
        return 56;
    case PixelFormat::RGBA64:
    case PixelFormat::BGRA64:
    case PixelFormat::RGBX64:
        return 64;
    case PixelFormat::Unknown:
    case PixelFormat::Raw:
    case PixelFormat::Jpeg:
        return 0;
    }
    return 0;
}

void Framegrabber::notifyStatus(const Status status, const bool on)
{
    CallbackReentry callbackReentry(*this);
    if (status == GrabbingStatus)
    {
        clearAppletFeatureModels();
    }

    std::vector<StatusCallback> callbacks;
    {
        std::lock_guard<std::mutex> lock(_statusCallbackMutex);
        callbacks.reserve(_statusCallbacks.size());
        for (const auto& item : _statusCallbacks)
        {
            callbacks.push_back(item.second);
        }
    }
    for (const StatusCallback& callback : callbacks)
    {
        try
        {
            callback(status, on);
        }
        catch (const std::exception& exception)
        {
            log(std::string("Status callback failed: ") + exception.what(), true);
        }
        catch (...)
        {
            log("Status callback failed with an unknown exception.", true);
        }
    }
}

void Framegrabber::notifyNode(const FeatureSource source,
                              const CameraTransport transport,
                              const unsigned int dmaIndex,
                              const std::string& nodeName)
{
    for (const CallbackFrame* frame = callbackTop; frame; frame = frame->previous)
    {
        if (frame->owner == this && frame->nodeCallback) return;
    }
    CallbackReentry callbackReentry(*this, true);
    std::vector<NodeCallback> callbacks;
    {
        std::lock_guard<std::mutex> lock(_nodeCallbackMutex);
        callbacks.reserve(_nodeCallbacks.size());
        for (const auto& item : _nodeCallbacks)
        {
            callbacks.push_back(item.second);
        }
    }
    for (const NodeCallback& callback : callbacks)
    {
        try
        {
            callback(source, transport, dmaIndex, nodeName);
        }
        catch (const std::exception& exception)
        {
            log(std::string("Node callback failed: ") + exception.what(), true);
        }
        catch (...)
        {
            log("Node callback failed with an unknown exception.", true);
        }
    }
}

void Framegrabber::notifyCaptureEnded(const unsigned int dmaIndex, const std::string& reason,
                                      const bool boardLost)
{
    CallbackReentry callbackReentry(*this);
    std::vector<CaptureEndedCallback> callbacks;
    {
        std::lock_guard<std::mutex> lock(_captureEndedCallbackMutex);
        callbacks.reserve(_captureEndedCallbacks.size());
        for (const auto& item : _captureEndedCallbacks)
        {
            callbacks.push_back(item.second);
        }
    }
    for (const CaptureEndedCallback& callback : callbacks)
    {
        try
        {
            callback(dmaIndex, reason, boardLost);
        }
        catch (const std::exception& exception)
        {
            log(std::string("Capture-ended callback failed: ") + exception.what(), true);
        }
        catch (...)
        {
            log("Capture-ended callback failed with an unknown exception.", true);
        }
    }
}

void Framegrabber::log(const std::string& message, const bool warning) const
{
    if (_system) _system->log(message, warning);
}

Framegrabber::RuntimeDiagnostics Framegrabber::runtimeDiagnostics(std::optional<unsigned> dmaIndex) const
{
    return FramegrabberDetail::sumRuntimeDiagnostics(isGrabbing(), acquisitionStatistics(), dmaIndex);
}
