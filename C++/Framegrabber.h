#ifndef FRAMEGRABBER_H
#define FRAMEGRABBER_H

/**
 * @file Framegrabber.h
 * @brief Wrapper for one Basler frame grabber board, acquisition channels, and cameras.
 *
 * The module owns every SDK handle and DMA buffer. Consumers receive an owning
 * Image value and never need to include or retain a raw SDK image pointer.
 */

#include "basler_fg.h"
#include "siso_genicam.h"

#include "FramegrabberFrameAnomalies.h"
#include "FramegrabberStopSequence.h"
#include "FramegrabberSystem.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <variant>
#include <vector>

class Framegrabber;

namespace FramegrabberDetail
{
struct CaptureCameraFacts;
struct CaptureTransactionAccess;
struct CaptureTransactionSlot;
struct FixedBufferHooks;
}

class Framegrabber
{
    friend class FramegrabberSystem;
    friend struct FramegrabberCatalogTestAccess;
    friend struct FramegrabberDetail::CaptureTransactionAccess;

public:
    using CallbackId = std::size_t;
    /** @brief Per-run producer observations, independent of DMA selection policy. */
    struct RuntimeDiagnostics {
        bool grabbing = false;
        std::uint64_t delivered = 0;
        std::uint64_t failed = 0;
    };
    /** @brief Copies one DMA channel, or aggregates every channel when omitted. */
    [[nodiscard]] RuntimeDiagnostics runtimeDiagnostics(std::optional<unsigned> dmaIndex = {}) const;
    using AppletInfo = FramegrabberSystem::AppletInfo;

    /**
     * @brief Identifies the state transition reported to status callbacks.
     * @note ConfigurationStatus reports applet parameters replaced without reopening the
     *       board (MCF load). ControlStatus reports the shared lifecycle gate; `on` is busy.
     */
    enum Status
    {
        GrabbingStatus,
        ConnectionStatus,
        ConfigurationStatus,
        ControlStatus
    };

    /** @brief Copies the SDK result of the last failed lifecycle operation. */
    struct OperationError
    {
        int code = 0;
        std::string message;
    };

    /**
     * @brief Counts per-DMA outcomes of the current or most recent acquisition run.
     * @note `skipped` frames were never read: a newer frame was already complete (ACQ_STANDARD delivers the
     *       newest frame), or every buffer of the consumer was in use when they arrived. `overwritten` frames were copied but
     *       dropped because the driver may have reused their buffer during the copy.
     */
    struct ChannelStatistics
    {
        unsigned int dmaIndex = 0;
        std::uint64_t delivered = 0;
        std::uint64_t consumerDelivered = 0; ///< Frames reaching at least one grab consumer.
        std::uint64_t failed = 0; ///< Acquire failures and callback exceptions; excludes idle polls.
        std::uint64_t skipped = 0;
        std::uint64_t overwritten = 0;
        std::uint64_t rejected = 0;
        std::uint64_t poolExhausted = 0;
        /** Anomalies fitted into frames (short, padded, oversized or unknown-format transfers); nothing was dropped for them. */
        FramegrabberDetail::FrameAnomalyTotals anomalies{};
    };

    /** @brief Reports the outcome of the last CoaXPress discovery. */
    struct CameraDiscovery
    {
        int sdkResult = 0;
        std::string message;
        bool topologyMismatch = false;
    };

    enum class PixelFormat
    {
        Unknown,
        Mono8,
        Mono10Packed,
        Mono12Packed,
        Mono14Packed,
        Mono16,
        Mono32,
        Binary,
        RGB24,
        BGR24,
        YCbCr422_8,
        YCbCr422_8_CbYCrY,
        RGBA32,
        RGB30,
        RGB48,
        BGR48,
        RGB10Packed,
        RGB12Packed,
        RGB14Packed,
        BGR10Packed,
        BGR12Packed,
        BGR14Packed,
        RGBA10Packed,
        RGBA12Packed,
        RGBA14Packed,
        RGBA64,
        BGRA32,
        BGRA10Packed,
        BGRA12Packed,
        BGRA14Packed,
        BGRA64,
        RGBX32,
        RGBX10Packed,
        RGBX12Packed,
        RGBX14Packed,
        RGBX64,
        BayerGR8,
        BayerGR10,
        BayerGR12,
        BayerGR14,
        BayerGR16,
        BayerRG8,
        BayerRG10,
        BayerRG12,
        BayerRG14,
        BayerRG16,
        BayerGB8,
        BayerGB10,
        BayerGB12,
        BayerGB14,
        BayerGB16,
        BayerBG8,
        BayerBG10,
        BayerBG12,
        BayerBG14,
        BayerBG16,
        BiColorRGBG8,
        BiColorRGBG10,
        BiColorRGBG12,
        BiColorGRGB8,
        BiColorGRGB10,
        BiColorGRGB12,
        BiColorBGRG8,
        BiColorBGRG10,
        BiColorBGRG12,
        BiColorGBGR8,
        BiColorGBGR10,
        BiColorGBGR12,
        Raw,
        Jpeg
    };

    enum class BitAlignment
    {
        Packed,
        LeastSignificant,
        MostSignificant
    };

    struct Image
    {
        std::shared_ptr<const std::uint8_t> storage;
        std::size_t size = 0;
        int width = 0;
        int height = 0;
        int stride = 0;
        int bitsPerPixel = 0;
        int bytesPerPixel = 0;
        int fgFormat = 0;
        PixelFormat pixelFormat = PixelFormat::Unknown;
        BitAlignment bitAlignment = BitAlignment::Packed;
        unsigned int dmaIndex = 0;
        std::uint64_t frameSeq = 0;

        [[nodiscard]] const std::uint8_t* data() const noexcept
        {
            return storage.get();
        }

        [[nodiscard]] bool isValid() const noexcept
        {
            if (data() == nullptr || width <= 0 || height <= 0 || stride <= 0
                || bitsPerPixel <= 0)
            {
                return false;
            }
            const auto pixelCount = static_cast<std::size_t>(width);
            const auto pixelBits = static_cast<std::size_t>(bitsPerPixel);
            if (pixelCount > (std::numeric_limits<std::size_t>::max)() / pixelBits)
            {
                return false;
            }
            const auto rowBits = pixelCount * pixelBits;
            const auto minimumStride = rowBits / 8U + (rowBits % 8U != 0U ? 1U : 0U);
            return static_cast<std::size_t>(stride) >= minimumStride
                && static_cast<std::size_t>(stride) <= size / static_cast<std::size_t>(height);
        }
    };

    enum class FeatureSource
    {
        Applet,
        Camera
    };

    enum class CameraTransport
    {
        None,
        CoaXPress,
        CameraLink
    };

    struct CameraControlCapability
    {
        CameraTransport transport = CameraTransport::None;
        bool canDiscover = false;
        bool canConnect = false;
        bool canReadFeatures = false;
    };

    using ParameterValue = std::variant<std::int32_t,
                                        std::uint32_t,
                                        std::int64_t,
                                        std::uint64_t,
                                        double,
                                        std::string>;

    struct CameraInfo
    {
        CameraTransport transport = CameraTransport::None;
        unsigned int dmaIndex = 0;
        std::string vendor;
        std::string model;
        std::string serial;
        bool connected = false;

        [[nodiscard]] std::string displayName() const;
    };

    enum class AppletFeatureKind
    {
        Category,
        Integer,
        Float,
        Boolean,
        String,
        Enumeration,
        Command,
        Unknown
    };

    struct AppletEnumEntry
    {
        std::string name;
        std::string displayName;
        std::int64_t value = 0;
    };

    struct AppletFeatureNode
    {
        std::string name;
        std::string accessName;
        std::string displayName;
        std::string toolTip;
        std::string description;
        std::int64_t parameterId = -1;
        AppletFeatureKind kind = AppletFeatureKind::Unknown;
        bool readable = true;
        bool writable = false;
        std::vector<AppletEnumEntry> enumEntries;
        std::vector<AppletFeatureNode> children;
    };

    explicit Framegrabber(FramegrabberSystem* parent, int allottedNumber = 0,
                          FramegrabberSystem::ResourceClaimFn resourceClaim = {});
    ~Framegrabber();

    Framegrabber(const Framegrabber&) = delete;
    Framegrabber& operator=(const Framegrabber&) = delete;

    using StatusCallback = std::function<void(Status status, bool on)>;
    CallbackId registerStatusCallback(StatusCallback callback);
    bool deregisterStatusCallback(CallbackId id);
    void clearStatusCallbacks();

    using GrabCallback = std::function<void(const Image& image, std::size_t frame)>;
    CallbackId registerGrabCallback(GrabCallback callback);
    bool deregisterGrabCallback(CallbackId id);
    void clearGrabCallbacks();

    using NodeCallback = std::function<void(FeatureSource source,
                                            CameraTransport transport,
                                            unsigned int dmaIndex,
                                            const std::string& nodeName)>;
    CallbackId registerNodeUpdatedCallback(NodeCallback callback);
    bool deregisterNodeUpdatedCallback(CallbackId id);
    void clearNodeUpdatedCallbacks();

    /**
     * @brief Reports that one DMA worker ended acquisition by itself.
     * @note Called from the DMA worker when the driver ends the transfer, when
     *       acquisition cannot start on the worker, when camera startup fails
     *       after grab() returned, or when the camera or the board stops answering
     *       while no image arrives. @p boardLost means that the board itself is
     *       gone. It is not called for a requested stop or for reaching the frame
     *       limit of grab(frames).
     */
    using CaptureEndedCallback = std::function<void(unsigned int dmaIndex,
                                                    const std::string& reason,
                                                    bool boardLost)>;
    CallbackId registerCaptureEndedCallback(CaptureEndedCallback callback);
    bool deregisterCaptureEndedCallback(CallbackId id);
    void clearCaptureEndedCallbacks();

    void setAppletPath(std::string path);
    [[nodiscard]] std::string appletPath() const;
    void setConfigurationPath(std::string path);
    [[nodiscard]] std::string configurationPath() const;

    /**
     * @brief Re-enumerates the board's loadable applets (FG_AIS_FILESYSTEM, FG_AF_IS_LOADABLE).
     * @note Enumeration runs only while this instance has no open applet; otherwise the
     *       cached catalog is kept and false is returned.
     */
    bool refreshAppletCatalog(const std::string& boardName = "");
    /** @brief Returns the last enumerated catalog for the board it was refreshed for. */
    [[nodiscard]] std::vector<AppletInfo> appletCatalog() const;
    /**
     * @brief Resolves an applet file path, catalog path, applet name or file name.
     * @returns The absolute applet path, or an empty string when the reference is unknown
     *          or ambiguous.
     */
    [[nodiscard]] std::string resolveAppletReference(const std::string& reference) const;

    /**
     * @brief Initializes the board with an applet (Fg_Init), replacing the loaded applet.
     * @param reference Applet path, or an applet name/file from the catalog.
     * @note Pre-validation failures leave the current applet untouched. When Fg_Init fails
     *       after the previous applet was released, the previous applet and configuration
     *       are restored. Acquisition must be stopped first.
     */
    bool loadApplet(const std::string& reference, const std::string& boardName = "");
    [[nodiscard]] std::string appletPathFromConfiguration(
        const std::string& configurationPath,
        const std::string& boardName = "") const;
    /**
     * @brief Applies an MCF configuration file.
     * @param appletPath Empty to let the SDK initialize from the MCF (Fg_InitConfig), or an
     *        applet that replaces the MCF's applet reference (Fg_Init + Fg_loadConfig).
     * @note When the MCF references the applet that is already loaded, only Fg_loadConfig
     *       runs, so the CXP control board is kept. Every Fg_loadConfig site confirms
     *       only on FG_OK plus a clean NULL last-error channel sampled immediately before
     *       and after the call, so a split result never establishes the configuration
     *       association and a channel value already present before the call stays
     *       unconfirmed with a separate diagnostic. The different-applet Fg_InitConfig
     *       path relies on its returned handle.
     */
    bool loadAppletConfiguration(const std::string& appletPath,
                                 const std::string& configurationPath,
                                 const std::string& boardName = "");
    bool open(const std::string& boardName = "");
    [[nodiscard]] bool isOpened() const;
    void close();
    [[nodiscard]] std::string getConnectedFramegrabberName() const;
    [[nodiscard]] std::string getLoadedAppletName() const;
    [[nodiscard]] std::string getLoadedAppletVersion() const;
    /** @brief Increments each time an applet is opened; identifies one open generation. */
    [[nodiscard]] std::uint64_t connectionGeneration() const;
    /** @brief Returns the SDK error of the last failed lifecycle operation, if any. */
    [[nodiscard]] OperationError lastError() const;

    bool loadConfiguration(const std::string& path);
    bool saveConfiguration(const std::string& path);

    /**
     * @brief Serializes lifecycle commands from every control surface (GUI and API).
     * @returns false when another command holds the gate or the caller is a callback.
     */
    bool tryBeginControl();
    /** @returns false when no gate is held or the caller is a callback. */
    bool endControl();
    [[nodiscard]] bool controlBusy() const noexcept;

    void grab(std::size_t frames = 0);
    /**
     * @brief Stops acquisition and joins the DMA workers.
     * @return False with @p errorMessage set when a hardware stop step failed after
     *         the cleanup finished; the reason is reported once, a second stop
     *         returns true. From a callback or acquisition thread this only
     *         requests the stop and returns true.
     */
    bool stop(std::string* errorMessage = nullptr);
    void requestStop();

    [[nodiscard]] bool isGrabbing() const noexcept;
    [[nodiscard]] int getDMACount() const;
    [[nodiscard]] std::vector<ChannelStatistics> acquisitionStatistics() const;
    [[nodiscard]] std::vector<std::string> getUpdatedFramegrabberList() const;
    [[nodiscard]] std::vector<std::string> getCachedFramegrabberList() const;
    [[nodiscard]] std::vector<FramegrabberSystem::BoardInfo> getCachedBoardInfo() const;
    [[nodiscard]] std::string getBoardAppletPath(
        const std::string& boardName = "") const;

    /** @brief Sets the DMA frame-buffer count for the next acquisition; values below 2 are raised to 2. */
    void setDMABufferCount(std::size_t count);
    [[nodiscard]] std::size_t dmaBufferCount() const;

    [[nodiscard]] std::string getAppletFeatureXml(unsigned int dmaIndex) const;
    [[nodiscard]] std::vector<AppletFeatureNode> getAppletFeatureModel(
        unsigned int dmaIndex) const;
    bool getAppletParameter(const std::string& name,
                            unsigned int dmaIndex,
                            ParameterValue& value,
                            bool silent = false) const;
    bool getAppletParameterById(std::int64_t parameterId,
                                unsigned int dmaIndex,
                                ParameterValue& value,
                                bool silent = false) const;
    bool setAppletParameter(const std::string& name,
                            unsigned int dmaIndex,
                            const ParameterValue& value,
                            bool silent = false,
                            bool verifyReadBack = true);
    /** @param sdkResult Optional output of the Fg_setParameterWithType result. */
    bool setAppletParameterById(std::int64_t parameterId,
                                unsigned int dmaIndex,
                                const ParameterValue& value,
                                bool silent = false,
                                bool verifyReadBack = true,
                                int* sdkResult = nullptr);
    bool executeAppletCommand(unsigned int dmaIndex, const std::string& name);
    /**
     * @brief Executes an integral applet command parameter by writing 1.
     * @param sdkResult Optional output of the SDK result; FG_INVALID_PARAMETER when the
     *        parameter type is unavailable or not integral.
     */
    bool executeAppletCommandById(unsigned int dmaIndex, std::int64_t parameterId,
                                  int* sdkResult = nullptr);
    /**
     * @brief Returns a value of the parameter's SDK type (FG_PARAM_TYPE_*) without reading it.
     * @note Required for write-only parameters and commands.
     */
    [[nodiscard]] std::optional<ParameterValue> appletParameterPrototype(
        std::int64_t parameterId,
        unsigned int dmaIndex) const;

    /** @brief Copies PROP_ID_MIN, PROP_ID_MAX and PROP_ID_STEP where the SDK reports them. */
    struct AppletParameterLimits
    {
        std::optional<ParameterValue> minimum;
        std::optional<ParameterValue> maximum;
        std::optional<ParameterValue> increment;
    };
    [[nodiscard]] AppletParameterLimits getAppletParameterLimits(
        std::int64_t parameterId,
        unsigned int dmaIndex) const;
    /** @brief Resolves an SDK access name and queries that parameter's numeric limits. */
    [[nodiscard]] AppletParameterLimits getAppletParameterLimits(
        const std::string& name, unsigned int dmaIndex) const;

    [[nodiscard]] std::vector<CameraControlCapability> cameraControlCapabilities() const;
    /** @brief Restarts CXP discovery (SGC_SP_FLAG_RESET_DISCOVERY_INFOS) and reconnects. */
    bool refreshCameras(CameraTransport transport);
    [[nodiscard]] CameraDiscovery lastCameraDiscovery() const;
    [[nodiscard]] std::vector<CameraInfo> getCachedCameraList(CameraTransport transport) const;
    bool connectCamera(CameraTransport transport, unsigned int dmaIndex);
    void disconnectCamera(CameraTransport transport, unsigned int dmaIndex);
    [[nodiscard]] std::string getCameraFeatureXml(CameraTransport transport,
                                                  unsigned int dmaIndex) const;
    bool getCameraFeature(CameraTransport transport,
                          unsigned int dmaIndex,
                          const std::string& name,
                          ParameterValue& value) const;
    /** @brief Queries live camera numeric limits; absent properties remain unspecified. */
    [[nodiscard]] AppletParameterLimits getCameraFeatureLimits(
        CameraTransport transport, unsigned int dmaIndex, const std::string& name,
        bool floatingPoint) const;
    bool setCameraFeature(CameraTransport transport,
                          unsigned int dmaIndex,
                          const std::string& name,
                          const ParameterValue& value,
                          bool verifyReadBack = true);
    bool executeCameraCommand(CameraTransport transport,
                              unsigned int dmaIndex,
                              const std::string& name);

private:
    struct DmaChannel;
    struct CameraEntry;
    struct LifecycleLock;
    struct CallbackReentry;

    template<typename Callback>
    using CallbackMap = std::unordered_map<CallbackId, Callback>;

    /** @brief Claims the board serial without reopening an already held key. */
    bool ensureResourceClaim(const FramegrabberSystem::BoardInfo& board, std::string& error);
    /** @brief Drops the current consumption-side claim. */
    void releaseResourceClaim();

    FramegrabberSystem* _system = nullptr;
    int _allottedNumber = 0;
    FramegrabberSystem::ResourceClaimFn _resourceClaim;
    std::shared_ptr<void> _heldResourceClaim;
    std::string _heldResourceSerial;

    mutable std::mutex _lifecycleMutex;
    mutable std::mutex _stateMutex;
    // Serializes camera startup with stopping hardware; never held while joining workers.
    std::mutex _cameraStartupMutex;
    Fg_Struct* _handle = nullptr;
    SgcBoardHandle* _cxpBoard = nullptr;
    bool _cameraControlRequired = false;
    std::string _appletPath;
    std::string _loadedAppletName;
    std::string _loadedAppletVersion;
    std::string _configurationPath;
    std::string _connectedBoardName;
    unsigned int _boardIndex = 0;
    std::size_t _dmaBufferCount = 6;
    std::mutex _captureTransactionMutex;
    std::shared_ptr<const FramegrabberDetail::CaptureTransactionSlot> _captureTransaction;
    std::shared_ptr<const FramegrabberDetail::FixedBufferHooks> _fixedBufferHooks;
    std::atomic<bool> _managedCaptureMode{false};
    std::vector<std::unique_ptr<DmaChannel>> _channels;
    /** @brief Hardware stop failures of the current run, reported by stop(); guarded by its own mutex. */
    FramegrabberStopSequence::Collector _stopFailures;
    struct RetainedDmaMemory
    {
        dma_mem* memory = nullptr;
        bool userMemoryHead = false;
        std::shared_ptr<void> owner;
    };
    /** @brief DMA memory kept after a failed stop; guarded by _stateMutex, released before the next grab. */
    std::map<unsigned int, RetainedDmaMemory> _retainedDmaMemories;
    std::vector<CameraEntry> _cxpCameras;
    std::vector<AppletInfo> _appletCatalog;
    std::uint64_t _connectionGeneration = 0;
    OperationError _lastError;
    CameraDiscovery _lastCameraDiscovery;
    std::vector<ChannelStatistics> _lastStatistics;

    std::atomic<bool> _controlBusy{false};
    std::atomic<bool> _controlGateReentryWarningLogged{false};
    std::atomic<bool> _isRunning{false};
    std::atomic<bool> _grabbingStatusPublished{false};
    std::atomic<bool> _startingChannels{false};
    std::atomic<std::uint64_t> _frameSeq{0};
    std::atomic<unsigned int> _activeChannels{0};
    /** @brief Counts camera feature writes, after which an earlier exposure may not hold. */
    std::atomic<std::uint64_t> _cameraWrites{0};

    mutable std::mutex _statusCallbackMutex;
    CallbackMap<StatusCallback> _statusCallbacks;
    std::atomic<CallbackId> _nextStatusCallbackId{1};

    mutable std::mutex _grabCallbackMutex;
    CallbackMap<GrabCallback> _grabCallbacks;
    std::atomic<CallbackId> _nextGrabCallbackId{1};

    mutable std::mutex _nodeCallbackMutex;
    CallbackMap<NodeCallback> _nodeCallbacks;
    std::atomic<CallbackId> _nextNodeCallbackId{1};

    mutable std::mutex _captureEndedCallbackMutex;
    CallbackMap<CaptureEndedCallback> _captureEndedCallbacks;
    std::atomic<CallbackId> _nextCaptureEndedCallbackId{1};

    mutable std::mutex _appletFeatureModelMutex;
    mutable std::unordered_map<unsigned int, std::vector<AppletFeatureNode>>
        _appletFeatureModels;

    static PixelFormat toPixelFormat(int sdkFormat);
    static int bitsPerPixel(PixelFormat pixelFormat);

    struct PreviousApplet;

    bool loadAppletUnlocked(const std::string& reference, const std::string& boardName);
    bool openUnlocked(const std::string& boardName);
    bool loadConfigurationUnlocked(const std::string& path);
    bool refreshAppletCatalogUnlocked(const FramegrabberSystem::BoardInfo& board);
    /** @brief Resolves catalog metadata, falling back to SDK tags for an external applet file. */
    [[nodiscard]] AppletInfo catalogEntry(const std::string& appletPath,
                                          const std::string& boardName) const;

    /** @brief Pure catalog/metadata resolution used by catalogEntry and its focused test. */
    static AppletInfo resolveCatalogEntry(const std::vector<AppletInfo>& catalog,
        const std::string& appletPath, const std::string& boardName,
        const std::function<FramegrabberSystem::AppletMetadata(const std::string&, const std::string&)>& lookup,
        const std::function<void(const std::string&, bool)>& log);
    [[nodiscard]] std::string findCatalogApplet(const std::string& reference) const;
    [[nodiscard]] PreviousApplet capturePreviousApplet() const;
    void restorePreviousApplet(const PreviousApplet& previous);
    Fg_Struct* initializeBoard(const FramegrabberSystem::BoardInfo& board,
                               const std::string& appletPath);
    void adoptBoard(Fg_Struct* handle,
                    const FramegrabberSystem::BoardInfo& board,
                    const std::string& appletPath,
                    const std::string& configurationPath);
    bool closeUnlocked(bool notifyConnectionStatus);
    bool refreshCamerasUnlocked(bool resetDiscovery);
    /** @brief Connects one CXP camera; the caller owns the lifecycle gate. */
    bool connectCameraUnlocked(CameraTransport transport, unsigned int dmaIndex);
    /** @brief Returns whether the applet declares the named parameter. */
    [[nodiscard]] bool hasAppletParameter(const std::string& name) const;
    /** @brief Aligns one connected CXP camera's Width/Height with the applet. */
    bool synchronizeCameraGeometry(unsigned int dmaIndex);
    /** @brief Aligns connected CXP camera Width/Height with the applet dimensions. */
    bool synchronizeCameraGeometryToApplet();
    void setLastError(int code, std::string message);
    void setLastSdkError(const std::string& context, int code);
    void clearLastError();
    [[nodiscard]] bool rejectLifecycleReentry(const char* operation);
    void publishAcquisitionStopped();
    void requestStopChannels();
    [[nodiscard]] bool isAcquisitionThread() const;
    [[nodiscard]] bool isLifecycleThread() const noexcept;
    bool joinStoppedChannels();
    void releaseHandles();
    void startChannel(unsigned int dmaIndex, std::size_t frames);
    void finishChannel(DmaChannel& channel);
    /**
     * @brief Starts the camera of one DMA after reading what @p facts needs.
     * @returns An empty string, or why the camera did not start, in words for the user.
     */
    [[nodiscard]] std::string startCameraAcquisitionForChannel(unsigned int dmaIndex,
                                                               FramegrabberDetail::CaptureCameraFacts& facts);
    /** @brief Reads the identity and the exposure of one connected camera. */
    void readCameraFacts(unsigned int dmaIndex, FramegrabberDetail::CaptureCameraFacts& facts) const;
    /** @brief Asks the camera of one DMA whether it is there, without writing anything. */
    [[nodiscard]] bool cameraAnswers(unsigned int dmaIndex) const;
    /** @brief Asks the driver whether the board is there and alive. */
    [[nodiscard]] bool boardAnswers() const;
    /** @brief Stops one channel's hardware in documented order (camera stream, then DMA). */
    void stopChannelHardware(DmaChannel& channel, Fg_Struct* handle);
    void retainDmaMemory(unsigned int dmaIndex, dma_mem* memory,
                         bool userMemoryHead = false, std::shared_ptr<void> owner = {});
    /** @brief Retries stop+free for memory kept after a failed stop; true when released. */
    bool releaseRetainedDmaMemory(unsigned int dmaIndex);
    void clearAppletFeatureModels();
    void clearAppletFeatureModel(unsigned int dmaIndex);
    void refreshAppletFeatureAccess(std::vector<AppletFeatureNode>& model,
                                    unsigned int dmaIndex) const;
    CameraEntry* findCamera(CameraTransport transport, unsigned int dmaIndex);
    const CameraEntry* findCamera(CameraTransport transport, unsigned int dmaIndex) const;

    void notifyStatus(Status status, bool on);
    void notifyNode(FeatureSource source,
                    CameraTransport transport,
                    unsigned int dmaIndex,
                    const std::string& nodeName);
    void notifyCaptureEnded(unsigned int dmaIndex, const std::string& reason, bool boardLost = false);
    void log(const std::string& message, bool warning = false) const;
};

#endif // FRAMEGRABBER_H
