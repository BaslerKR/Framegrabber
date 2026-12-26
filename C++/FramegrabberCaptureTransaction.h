#pragma once

/**
 * @file FramegrabberCaptureTransaction.h
 * @brief Module-private synchronous capture/destination transaction for Framegrabber.
 *
 * Keeps the core Framegrabber library independent of GraphicsEngine and Playground
 * while allowing the Playground adapter to supply a checked destination buffer,
 * copy once from DMA, and run the ACQ_STANDARD overwrite check before sealing.
 */

#include "Framegrabber.h"
#include "FramegrabberCaptureFacts.h"
#include "FramegrabberFrameAnomalies.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>

namespace FramegrabberDetail
{

/**
 * @brief Fitted SDK DMA frame descriptor passed synchronously before sample copy.
 *
 * `size`, `width`, `height` and `stride` describe the planned presentation layout.
 * `readableBytes` is the addressable source extent used by the copy gate, not the size of
 * the planned layout. `reportedTransferBytes` is present only when the SDK provided the
 * transfer length; `reportedWidth` keeps FG_WIDTH even when the presentation was narrowed.
 * `bitsPerPixel` is the resolved source depth; `reportedPixelBits` keeps the actual
 * SDK response separate from the nominal format fallback.
 */
struct CaptureFrameDescriptor
{
    std::size_t size = 0;
    int width = 0;
    int height = 0;
    int stride = 0;
    int bitsPerPixel = 0;
    int fgFormat = 0;
    Framegrabber::PixelFormat pixelFormat = Framegrabber::PixelFormat::Unknown;
    unsigned int dmaIndex = 0;
    std::uint64_t frameSeq = 0;
    /** Same-transfer capture facts; absent facts stay absent and valid zero remains zero. */
    CaptureFrameFacts captureFacts;
    /** The camera of this DMA; empty without camera control. */
    CaptureCameraFacts camera;
    std::size_t readableBytes = 0U;
    std::optional<std::size_t> reportedTransferBytes;
    int reportedWidth = 0;
    std::optional<int> reportedPixelBits;
};

/** @brief Destination layout the consumer fitted for one frame copy. */
struct CaptureCopyPlan
{
    /** Writable bytes behind the destination; equals `destinationStride * rows`. */
    std::size_t capacity = 0;
    std::size_t destinationStride = 0;
    std::size_t rows = 0;
    /** Source row spacing to read with; equal to `destinationStride` for a linear byte copy. */
    std::size_t sourceStride = 0;
};

/**
 * @brief Synchronous copy and ACQ_STANDARD overwrite-check gate valid only for one frame call.
 *
 * No raw DMA pointer leaves Framegrabber; the callee passes its writable destination buffer
 * and the destination layout it fitted, and Framegrabber copies once row by row, reading only
 * bytes the SDK buffer holds and zero-filling the rest, then verifies Fg_getStatusEx before
 * returning. The gate also carries the frame's anomaly record: Framegrabber seeds it with the
 * transfer fits and the consumer appends its own before the call returns.
 */
class CaptureCopyGate
{
public:
    virtual ~CaptureCopyGate() = default;
    [[nodiscard]] virtual bool copyAndVerify(
        std::uint8_t* destination, const CaptureCopyPlan& plan) noexcept = 0;

    /** @brief Fixed-capacity anomalies fitted into this frame; counted after the call. */
    FrameAnomalies anomalies;
};

enum class CaptureTransactionOutcome : std::uint8_t
{
    Delivered,
    DroppedNoCredit,
    DroppedStorageRefused,
    DroppedInvalidOrFailed,
    AbortedStop
};

using CaptureTransactionFn = std::function<CaptureTransactionOutcome(
    const CaptureFrameDescriptor& descriptor,
    CaptureCopyGate& copyGate)>;

struct CaptureTransactionSlot
{
    CaptureTransactionFn fn;
};

/** @brief Consumer-owned page-aligned buffers registered via Fg_AllocMemHead/Fg_AddMem for ACQ_BLOCK. */
struct FixedBufferAllocation
{
    std::vector<void*> buffers;
    std::size_t bytes = 0;
    /** Consumer-owned handle kept alive until Fg_FreeMemHead() finishes. */
    std::shared_ptr<void> owner;
};

/** @brief Optional zero-copy fixed-buffer hooks for managed capture mode (ACQ_BLOCK + FG_UNBLOCK). */
struct FixedBufferHooks
{
    std::function<FixedBufferAllocation(
        unsigned int dmaIndex,
        std::size_t bytes,
        std::size_t minCount,
        std::function<void(std::size_t)> reuse)> acquire;
    std::function<CaptureTransactionOutcome(
        const CaptureFrameDescriptor& descriptor,
        const std::shared_ptr<void>& owner,
        std::size_t bufferIndex,
        std::size_t readableBytes,
        FrameAnomalies& anomalies,
        bool& deliveredOut)> deliver;
};

struct CaptureTransactionAccess
{
    static void enableManagedCaptureMode(Framegrabber& grabber) noexcept;
    static void setCaptureTransaction(
        Framegrabber& grabber,
        CaptureTransactionFn transaction);
    static void clearCaptureTransaction(Framegrabber& grabber) noexcept;
    static std::shared_ptr<const CaptureTransactionSlot> snapshot(Framegrabber& grabber) noexcept;
    static void setFixedBufferHooks(Framegrabber& grabber, FixedBufferHooks hooks);
    static void clearFixedBufferHooks(Framegrabber& grabber) noexcept;
    static std::shared_ptr<const FixedBufferHooks> snapshotFixedBufferHooks(Framegrabber& grabber) noexcept;
};

} // namespace FramegrabberDetail
