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

/**
 * @brief One DMA descriptor fitted into a GraphicsEngine image layout.
 *
 * `sourceStride` is the row spacing in the original DMA bytes.
 * A separately derived image uses tightly packed rows in `packing`.
 */
struct FittedImage
{
    GraphicsImagePixelFormat format = GraphicsImagePixelFormat::Mono8;
    int width = 0;
    int height = 0;
    std::size_t sourceStride = 0;
    GraphicsImagePacking packing = GraphicsImagePacking::Packed;
};

/**
 * @brief Fits a known DMA sample format for a typed presentation, recording every fit.
 *
 * Unknown, raw and unrepresentable layouts have no typed presentation; the original
 * readable source bytes still become a frame. Known short rows may be zero-filled
 * in a separate derived presentation, never in the original source.
 */
[[nodiscard]] std::optional<FittedImage> fitImage(
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
    FramegrabberDetail::FrameAnomalies* anomalies = nullptr) noexcept;

enum class FrameBuildOutcome
{
    Built,
    /** No readable DMA bytes; nothing was copied. */
    Unusable,
    /** The builder could not obtain frame memory; publish() reports the refusal. */
    StorageRefused,
    /** The DMA copy was dropped (for example the buffer was overwritten during the copy). */
    CopyDropped
};

/**
 * @brief Copies the readable DMA extent once through the synchronous overwrite-check gate.
 *
 * The final frame preserves the source bytes and vendor format. An exact standard
 * layout gets a read-only alias; a known incompatible presentation is derived
 * from the retained source. On CopyDropped do not publish the builder.
 */
[[nodiscard]] FrameBuildOutcome buildFrame(
    GraphicsFrameBuilder& builder,
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
    FramegrabberDetail::CaptureCopyGate& copyGate,
    std::string* failureReason = nullptr);

/**
 * @brief Retains the bytes already written by DMA into a fixed buffer.
 *
 * Exact source spans retain their original storage and readable padding; any
 * fitted or converted typed presentation is a separately owned derived view.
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
