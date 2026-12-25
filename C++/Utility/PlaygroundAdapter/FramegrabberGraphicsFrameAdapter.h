#pragma once

#include "Framegrabber.h"
#include "FramegrabberCaptureTransaction.h"

#include <GraphicsEngine/GraphicsFrame.h>

#include <cstddef>
#include <optional>
#include <string>

namespace FramegrabberGraphicsFrameAdapter
{
/** Maps a Framegrabber pixel format to GraphicsEngine's pixel format enum. */
[[nodiscard]] GraphicsImagePixelFormat graphicsPixelFormat(
    Framegrabber::PixelFormat format) noexcept;

/** Maps a Framegrabber bit alignment to GraphicsEngine's bit alignment enum. */
[[nodiscard]] GraphicsImageBitAlignment graphicsBitAlignment(
    Framegrabber::BitAlignment alignment) noexcept;

/**
 * @brief One DMA descriptor fitted into a GraphicsEngine image layout.
 *
 * `sourceStride` is the row spacing to read the delivered bytes with.
 * The rows of the image follow each other without padding.
 */
struct FittedImage
{
    GraphicsImagePixelFormat format = GraphicsImagePixelFormat::Mono8;
    int width = 0;
    int height = 0;
    std::size_t sourceStride = 0;
};

/**
 * @brief Fits @p descriptor into an image layout, recording every fit.
 *
 * Device data is never refused for a validation reason: an unknown format maps to the nearest
 * GraphicsEngine format by bit depth (otherwise the raw bytes become Mono8), a stride below the
 * format's row size is widened, an odd YCbCr 4:2:2 width loses its last column, and an unusable
 * geometry falls back to Mono8 rows. Each fit is appended to @p anomalies. Only a descriptor
 * with zero bytes, or one whose bytes cannot be addressed by an int-sized layout, fails.
 */
[[nodiscard]] std::optional<FittedImage> fitImage(
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
    FramegrabberDetail::FrameAnomalies* anomalies = nullptr) noexcept;

enum class FrameBuildOutcome
{
    Built,
    /** The descriptor cannot become an image; nothing was copied. */
    Unusable,
    /** The builder could not obtain frame memory; publish() reports the refusal. */
    StorageRefused,
    /** The DMA copy was dropped (for example the buffer was overwritten during the copy). */
    CopyDropped
};

/**
 * @brief Fills @p builder with one DMA frame after the checked copy.
 *
 * Fits the layout, adds the image, copies the DMA bytes into the builder's
 * memory through `copyGate` (including its overwrite check), then sets the
 * capture facts and the camera on the image and the frame metadata. The caller publishes
 * the builder and delivers the result; on CopyDropped the builder must not
 * be published.
 */
[[nodiscard]] FrameBuildOutcome buildFrame(
    GraphicsFrameBuilder& builder,
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
    FramegrabberDetail::CaptureCopyGate& copyGate,
    std::string* failureReason = nullptr);

/** @brief True when @p format and geometry match a GraphicsEngine layout directly with no copy/unpacking. */
[[nodiscard]] bool supportsDirectFixedBuffer(
    Framegrabber::PixelFormat format, int width, int height) noexcept;

/**
 * @brief Completes a zero-copy frame already written by DMA into a fixed buffer.
 *
 * Unwritten bytes (short payloads or row padding) are cleared in place by @p builder.
 */
[[nodiscard]] FrameBuildOutcome buildFixedFrame(
    GraphicsFrameBuilder& builder,
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
    void* bufferData,
    std::size_t bufferBytes,
    std::size_t readableBytes,
    FramegrabberDetail::FrameAnomalies* anomalies = nullptr,
    std::string* failureReason = nullptr);
} // namespace FramegrabberGraphicsFrameAdapter
