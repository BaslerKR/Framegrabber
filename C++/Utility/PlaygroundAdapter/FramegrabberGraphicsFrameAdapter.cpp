#include "FramegrabberGraphicsFrameAdapter.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <optional>

namespace
{
[[nodiscard]] GraphicsImagePixelFormat graphicsPixelFormat(
    const Framegrabber::PixelFormat format) noexcept
{
#define MAP_PIXEL_FORMAT(name) \
    case Framegrabber::PixelFormat::name: return GraphicsImagePixelFormat::name
    switch (format)
    {
    MAP_PIXEL_FORMAT(Unknown);
    MAP_PIXEL_FORMAT(Mono8);
    MAP_PIXEL_FORMAT(Mono10Packed);
    MAP_PIXEL_FORMAT(Mono12Packed);
    MAP_PIXEL_FORMAT(Mono14Packed);
    MAP_PIXEL_FORMAT(Mono16);
    MAP_PIXEL_FORMAT(Mono32);
    MAP_PIXEL_FORMAT(Binary);
    MAP_PIXEL_FORMAT(RGB24);
    MAP_PIXEL_FORMAT(BGR24);
    MAP_PIXEL_FORMAT(YCbCr422_8);
    MAP_PIXEL_FORMAT(YCbCr422_8_CbYCrY);
    MAP_PIXEL_FORMAT(RGBA32);
    MAP_PIXEL_FORMAT(RGB30);
    MAP_PIXEL_FORMAT(RGB48);
    MAP_PIXEL_FORMAT(BGR48);
    MAP_PIXEL_FORMAT(RGB10Packed);
    MAP_PIXEL_FORMAT(RGB12Packed);
    MAP_PIXEL_FORMAT(RGB14Packed);
    MAP_PIXEL_FORMAT(BGR10Packed);
    MAP_PIXEL_FORMAT(BGR12Packed);
    MAP_PIXEL_FORMAT(BGR14Packed);
    MAP_PIXEL_FORMAT(RGBA10Packed);
    MAP_PIXEL_FORMAT(RGBA12Packed);
    MAP_PIXEL_FORMAT(RGBA14Packed);
    MAP_PIXEL_FORMAT(RGBA64);
    MAP_PIXEL_FORMAT(BGRA32);
    MAP_PIXEL_FORMAT(BGRA10Packed);
    MAP_PIXEL_FORMAT(BGRA12Packed);
    MAP_PIXEL_FORMAT(BGRA14Packed);
    MAP_PIXEL_FORMAT(BGRA64);
    MAP_PIXEL_FORMAT(RGBX32);
    MAP_PIXEL_FORMAT(RGBX10Packed);
    MAP_PIXEL_FORMAT(RGBX12Packed);
    MAP_PIXEL_FORMAT(RGBX14Packed);
    MAP_PIXEL_FORMAT(RGBX64);
    MAP_PIXEL_FORMAT(BayerGR8);
    MAP_PIXEL_FORMAT(BayerGR10);
    MAP_PIXEL_FORMAT(BayerGR12);
    MAP_PIXEL_FORMAT(BayerGR14);
    MAP_PIXEL_FORMAT(BayerGR16);
    MAP_PIXEL_FORMAT(BayerRG8);
    MAP_PIXEL_FORMAT(BayerRG10);
    MAP_PIXEL_FORMAT(BayerRG12);
    MAP_PIXEL_FORMAT(BayerRG14);
    MAP_PIXEL_FORMAT(BayerRG16);
    MAP_PIXEL_FORMAT(BiColorRGBG8);
    MAP_PIXEL_FORMAT(BiColorRGBG10);
    MAP_PIXEL_FORMAT(BiColorRGBG12);
    MAP_PIXEL_FORMAT(BiColorGRGB8);
    MAP_PIXEL_FORMAT(BiColorGRGB10);
    MAP_PIXEL_FORMAT(BiColorGRGB12);
    MAP_PIXEL_FORMAT(BiColorBGRG8);
    MAP_PIXEL_FORMAT(BiColorBGRG10);
    MAP_PIXEL_FORMAT(BiColorBGRG12);
    MAP_PIXEL_FORMAT(BiColorGBGR8);
    MAP_PIXEL_FORMAT(BiColorGBGR10);
    MAP_PIXEL_FORMAT(BiColorGBGR12);
    MAP_PIXEL_FORMAT(Raw);
    MAP_PIXEL_FORMAT(Jpeg);
    }
#undef MAP_PIXEL_FORMAT
    return GraphicsImagePixelFormat::Unknown;
}

[[nodiscard]] GraphicsImageBitAlignment graphicsBitAlignment(
    const Framegrabber::BitAlignment alignment) noexcept
{
    switch (alignment)
    {
    case Framegrabber::BitAlignment::LeastSignificant:
        return GraphicsImageBitAlignment::LeastSignificant;
    case Framegrabber::BitAlignment::MostSignificant:
        return GraphicsImageBitAlignment::MostSignificant;
    case Framegrabber::BitAlignment::Packed:
        return GraphicsImageBitAlignment::Packed;
    }
    return GraphicsImageBitAlignment::Packed;
}

constexpr std::size_t kRawRowBytes = 4096U;

[[nodiscard]] bool hasLayout(const GraphicsImagePixelFormat format) noexcept
{
    return GraphicsImageValidation::packedBitsPerPixel(format) != 0;
}

/** Nearest GraphicsEngine layout for a bit depth whose SDK format has no layout of its own. */
[[nodiscard]] GraphicsImagePixelFormat nearestFormatForBits(const int bits) noexcept
{
    switch (bits)
    {
    case 1: return GraphicsImagePixelFormat::Binary;
    case 8: return GraphicsImagePixelFormat::Mono8;
    case 10: return GraphicsImagePixelFormat::Mono10Packed;
    case 12: return GraphicsImagePixelFormat::Mono12Packed;
    case 14: return GraphicsImagePixelFormat::Mono14Packed;
    case 16: return GraphicsImagePixelFormat::Mono16;
    case 24: return GraphicsImagePixelFormat::RGB24;
    case 30: return GraphicsImagePixelFormat::RGB30;
    case 32: return GraphicsImagePixelFormat::Mono32;
    case 36: return GraphicsImagePixelFormat::RGB12Packed;
    case 40: return GraphicsImagePixelFormat::RGBA10Packed;
    case 42: return GraphicsImagePixelFormat::RGB14Packed;
    case 48: return GraphicsImagePixelFormat::RGB48;
    case 56: return GraphicsImagePixelFormat::RGBA14Packed;
    case 64: return GraphicsImagePixelFormat::RGBA64;
    default: return GraphicsImagePixelFormat::Unknown;
    }
}

void noteAnomaly(
    FramegrabberDetail::FrameAnomalies* const anomalies,
    const FramegrabberDetail::FrameAnomalyReason reason,
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
    const FramegrabberGraphicsFrameAdapter::FittedImage& fit,
    const std::size_t plannedBytes) noexcept
{
    if (!anomalies) return;
    FramegrabberDetail::FrameAnomalyEvidence evidence;
    evidence.reason = reason;
    evidence.width = static_cast<std::uint32_t>(fit.width);
    evidence.height = static_cast<std::uint32_t>(fit.height);
    evidence.sourceStride = descriptor.stride > 0 ? static_cast<std::uint64_t>(descriptor.stride) : 0U;
    evidence.plannedBytes = plannedBytes;
    evidence.readableBytes = descriptor.size;
    evidence.sourceFormat = descriptor.fgFormat;
    anomalies->add(evidence);
}

/** True when an int-sized layout of @p strideBytes by @p height rows is addressable. */
[[nodiscard]] bool layoutAddressable(const std::size_t strideBytes, const std::size_t height) noexcept
{
    if (strideBytes == 0U
        || strideBytes > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        return false;
    }
    return height == 0U
        || strideBytes <= (std::numeric_limits<std::size_t>::max)() / height;
}
} // namespace

namespace FramegrabberGraphicsFrameAdapter
{
GraphicsImagePixelFormat graphicsPixelFormat(const Framegrabber::PixelFormat format) noexcept
{
    return ::graphicsPixelFormat(format);
}

GraphicsImageBitAlignment graphicsBitAlignment(const Framegrabber::BitAlignment alignment) noexcept
{
    return ::graphicsBitAlignment(alignment);
}

std::optional<FittedImage> fitImage(
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
    FramegrabberDetail::FrameAnomalies* const anomalies) noexcept
{
    using Reason = FramegrabberDetail::FrameAnomalyReason;
    // Zero bytes is the only input without data to publish; everything else is fitted.
    if (descriptor.size == 0U) return std::nullopt;

    const GraphicsImagePixelFormat declared = ::graphicsPixelFormat(descriptor.pixelFormat);
    GraphicsImagePixelFormat format = declared;
    bool formatMapped = false;
    if (!hasLayout(format))
    {
        format = nearestFormatForBits(descriptor.bitsPerPixel);
        formatMapped = hasLayout(format);
    }

    // First attempt: keep the delivered geometry in the (mapped) format, widening the stride or
    // trimming a column only where the format demands it.
    if (hasLayout(format) && descriptor.width > 0 && descriptor.height > 0 && descriptor.stride > 0)
    {
        FittedImage fit;
        fit.format = format;
        fit.width = descriptor.width;
        fit.height = descriptor.height;
        bool trimmed = false;
        if (GraphicsImageValidation::requiresEvenWidth(format) && (fit.width & 1) != 0)
        {
            --fit.width;
            trimmed = true;
        }
        const std::size_t minimumRow = fit.width > 0
            ? GraphicsImageValidation::minimumRowBytes(format, fit.width) : 0U;
        const auto sourceStride = static_cast<std::size_t>(descriptor.stride);
        const bool padded = minimumRow != 0U && sourceStride < minimumRow;
        fit.sourceStride = sourceStride;
        if (minimumRow != 0U && fit.width > 0
            && layoutAddressable(minimumRow, static_cast<std::size_t>(fit.height)))
        {
            const std::size_t plannedBytes = minimumRow * static_cast<std::size_t>(fit.height);
            if (formatMapped) noteAnomaly(anomalies, Reason::UnknownFormatMapped, descriptor, fit, plannedBytes);
            if (trimmed) noteAnomaly(anomalies, Reason::OddWidthTrimmed, descriptor, fit, plannedBytes);
            if (padded) noteAnomaly(anomalies, Reason::StridePadded, descriptor, fit, plannedBytes);
            return fit;
        }
    }

    // Last fit: no layout matches the delivered bytes, so publish them unchanged as Mono8 rows.
    const auto intMax = static_cast<std::size_t>((std::numeric_limits<int>::max)());
    std::size_t width = descriptor.stride > 0 && static_cast<std::size_t>(descriptor.stride) <= descriptor.size
        ? static_cast<std::size_t>(descriptor.stride)
        : (std::min)(descriptor.size, kRawRowBytes);
    if (descriptor.size / width + (descriptor.size % width != 0U ? 1U : 0U) > intMax)
    {
        width = descriptor.size / intMax + 1U;
    }
    if (width > intMax) return std::nullopt;
    const std::size_t height = descriptor.size / width + (descriptor.size % width != 0U ? 1U : 0U);
    if (height > intMax || !layoutAddressable(width, height)) return std::nullopt;
    FittedImage fit;
    fit.format = GraphicsImagePixelFormat::Mono8;
    fit.width = static_cast<int>(width);
    fit.height = static_cast<int>(height);
    fit.sourceStride = width;
    noteAnomaly(anomalies, hasLayout(format) ? Reason::InvalidGeometryRaw : Reason::UnknownFormatRaw,
                descriptor, fit, width * height);
    return fit;
}

FrameBuildOutcome buildFrame(
    GraphicsFrameBuilder& builder,
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
    FramegrabberDetail::CaptureCopyGate& copyGate,
    std::string* const failureReason)
{
    const auto fit = fitImage(descriptor, &copyGate.anomalies);
    if (!fit)
    {
        if (failureReason) *failureReason = "The DMA frame has no usable image layout.";
        return FrameBuildOutcome::Unusable;
    }

    auto image = builder.addImage("image", fit->width, fit->height, fit->format, "Image");
    image->bitsPerPixel = descriptor.bitsPerPixel;
    image->sourceFormat = descriptor.fgFormat;
    image->bitAlignment = ::graphicsBitAlignment(descriptor.bitAlignment);
    image->frameSequence = descriptor.frameSeq;

    std::uint8_t* const destination = image.data();
    if (!destination) return FrameBuildOutcome::StorageRefused;

    FramegrabberDetail::CaptureCopyPlan plan;
    plan.capacity = image->pixels.sizeBytes();
    plan.destinationStride = static_cast<std::size_t>(image->stride);
    plan.rows = static_cast<std::size_t>(image->height);
    plan.sourceStride = fit->sourceStride;
    if (!copyGate.copyAndVerify(destination, plan)) return FrameBuildOutcome::CopyDropped;

    GraphicsCaptureInfo& capture = image.capture();
    if (descriptor.captureFacts.timestampTicks)
    {
        capture.time.ticks = *descriptor.captureFacts.timestampTicks;
        capture.time.clock = GraphicsClock::Device;
    }
    if (descriptor.captureFacts.timestampFrequency)
    {
        capture.time.ticksPerSecond = *descriptor.captureFacts.timestampFrequency;
    }
    capture.camera.vendor = descriptor.camera.vendor;
    capture.camera.model = descriptor.camera.model;
    capture.camera.serialNumber = descriptor.camera.serialNumber;
    if (descriptor.camera.exposureTimeUs)
    {
        capture.attributes.setReal(GraphicsAttributeName::ExposureTime, *descriptor.camera.exposureTimeUs, "us");
    }

    GraphicsFrameMetadata& metadata = builder.metadata();
    if (descriptor.captureFacts.frameId)
    {
        metadata.frameId = std::to_string(*descriptor.captureFacts.frameId);
        metadata.frameIndex = *descriptor.captureFacts.frameId;
    }
    if (descriptor.captureFacts.imageTag)
    {
        metadata.attributes.setInteger(
            "framegrabber.imageTag", static_cast<std::int64_t>(*descriptor.captureFacts.imageTag));
    }
    metadata.attributes.setInteger(
        "framegrabber.captureSequence", static_cast<std::int64_t>(descriptor.frameSeq));

    return FrameBuildOutcome::Built;
}

bool supportsDirectFixedBuffer(
    const Framegrabber::PixelFormat format, const int width, const int height) noexcept
{
    if (width <= 0 || height <= 0) return false;
    switch (format)
    {
    case Framegrabber::PixelFormat::Mono8:
    case Framegrabber::PixelFormat::Mono16:
    case Framegrabber::PixelFormat::Mono32:
    case Framegrabber::PixelFormat::RGB24:
    case Framegrabber::PixelFormat::BGR24:
    case Framegrabber::PixelFormat::RGBA32:
    case Framegrabber::PixelFormat::BGRA32:
    case Framegrabber::PixelFormat::RGB48:
    case Framegrabber::PixelFormat::BGR48:
    case Framegrabber::PixelFormat::RGBA64:
    case Framegrabber::PixelFormat::BGRA64:
    case Framegrabber::PixelFormat::BayerGR8:
    case Framegrabber::PixelFormat::BayerGR16:
    case Framegrabber::PixelFormat::BayerRG8:
    case Framegrabber::PixelFormat::BayerRG16:
    case Framegrabber::PixelFormat::BayerGB8:
    case Framegrabber::PixelFormat::BayerGB16:
    case Framegrabber::PixelFormat::BayerBG8:
    case Framegrabber::PixelFormat::BayerBG16:
        return true;
    case Framegrabber::PixelFormat::YCbCr422_8:
    case Framegrabber::PixelFormat::YCbCr422_8_CbYCrY:
        return (width & 1) == 0;
    default:
        return false;
    }
}

FrameBuildOutcome buildFixedFrame(
    GraphicsFrameBuilder& builder,
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
    void* const bufferData,
    const std::size_t bufferBytes,
    const std::size_t readableBytes,
    FramegrabberDetail::FrameAnomalies* const anomalies,
    std::string* const failureReason)
{
    if (!bufferData || bufferBytes == 0U || readableBytes == 0U)
    {
        if (failureReason) *failureReason = "The DMA frame has no usable image bytes.";
        return FrameBuildOutcome::Unusable;
    }

    // Fast direct in-place path: unconverted formats whose rows fit cleanly in the DMA fixed buffer
    // stay in place (zero copy) with short-payload tail and row padding cleared by GraphicsFrameBuilder.
    bool placedDirect = false;
    std::optional<GraphicsFrameBuilder::Image> imageHandle;
    if (supportsDirectFixedBuffer(descriptor.pixelFormat, descriptor.width, descriptor.height))
    {
        const GraphicsImagePixelFormat format = ::graphicsPixelFormat(descriptor.pixelFormat);
        const std::size_t minimumRow = GraphicsImageValidation::minimumRowBytes(format, descriptor.width);
        const std::size_t stride = descriptor.stride > 0 ? static_cast<std::size_t>(descriptor.stride) : minimumRow;
        if (minimumRow != 0U && stride >= minimumRow
            && layoutAddressable(stride, static_cast<std::size_t>(descriptor.height)))
        {
            const std::size_t layoutBytes = stride * static_cast<std::size_t>(descriptor.height);
            if (layoutBytes <= bufferBytes)
            {
                GraphicsImageSource source;
                source.data = bufferData;
                source.width = descriptor.width;
                source.height = descriptor.height;
                source.format = format;
                source.stride = static_cast<int>(stride);
                source.bytes = (std::min)(readableBytes, layoutBytes);
                source.conversion = GraphicsImageConversion::Copy;
                if (format == GraphicsImagePixelFormat::Mono16
                    && descriptor.bitsPerPixel > 8 && descriptor.bitsPerPixel < 16)
                {
                    source.significantBits = static_cast<std::uint8_t>(descriptor.bitsPerPixel);
                }
                imageHandle.emplace(builder.addImage("image", source, "Image"));
                placedDirect = true;
            }
        }
    }

    if (!placedDirect)
    {
        // Fitted/packed/non-direct format on the same fixed-buffer builder: GraphicsFrameBuilder
        // places it into ordinary frame memory with one copy and Playground still returns the DMA buffer.
        FramegrabberDetail::CaptureFrameDescriptor effective = descriptor;
        effective.size = (std::min)(readableBytes, bufferBytes);
        const auto fit = fitImage(effective, anomalies);
        if (!fit)
        {
            if (failureReason) *failureReason = "The DMA frame has no usable image layout.";
            return FrameBuildOutcome::Unusable;
        }
        imageHandle.emplace(builder.addImage("image", fit->width, fit->height, fit->format, "Image"));
        std::uint8_t* const destination = imageHandle->data();
        if (!destination) return FrameBuildOutcome::StorageRefused;
        const auto* const sourceBytes = static_cast<const std::uint8_t*>(bufferData);
        const std::size_t destStride = static_cast<std::size_t>((*imageHandle)->stride);
        const std::size_t rows = static_cast<std::size_t>((*imageHandle)->height);
        const std::size_t srcStride = fit->sourceStride;
        const std::size_t available = (std::min)(readableBytes, bufferBytes);
        for (std::size_t row = 0U; row < rows; ++row)
        {
            std::uint8_t* const dstRow = destination + row * destStride;
            const std::size_t srcOffset = row * srcStride;
            const std::size_t rowAvail = srcOffset < available
                ? (std::min)(srcStride, available - srcOffset) : 0U;
            const std::size_t copyBytes = (std::min)(destStride, rowAvail);
            if (copyBytes != 0U) std::memcpy(dstRow, sourceBytes + srcOffset, copyBytes);
            if (copyBytes < destStride) std::memset(dstRow + copyBytes, 0, destStride - copyBytes);
        }
    }

    auto& image = *imageHandle;
    image->bitsPerPixel = descriptor.bitsPerPixel;
    image->sourceFormat = descriptor.fgFormat;
    image->bitAlignment = ::graphicsBitAlignment(descriptor.bitAlignment);
    image->frameSequence = descriptor.frameSeq;

    GraphicsCaptureInfo& capture = image.capture();
    if (descriptor.captureFacts.timestampTicks)
    {
        capture.time.ticks = *descriptor.captureFacts.timestampTicks;
        capture.time.clock = GraphicsClock::Device;
    }
    if (descriptor.captureFacts.timestampFrequency)
    {
        capture.time.ticksPerSecond = *descriptor.captureFacts.timestampFrequency;
    }
    capture.camera.vendor = descriptor.camera.vendor;
    capture.camera.model = descriptor.camera.model;
    capture.camera.serialNumber = descriptor.camera.serialNumber;
    if (descriptor.camera.exposureTimeUs)
    {
        capture.attributes.setReal(GraphicsAttributeName::ExposureTime, *descriptor.camera.exposureTimeUs, "us");
    }

    GraphicsFrameMetadata& metadata = builder.metadata();
    if (descriptor.captureFacts.frameId)
    {
        metadata.frameId = std::to_string(*descriptor.captureFacts.frameId);
        metadata.frameIndex = *descriptor.captureFacts.frameId;
    }
    if (descriptor.captureFacts.imageTag)
    {
        metadata.attributes.setInteger(
            "framegrabber.imageTag", static_cast<std::int64_t>(*descriptor.captureFacts.imageTag));
    }
    metadata.attributes.setInteger(
        "framegrabber.captureSequence", static_cast<std::int64_t>(descriptor.frameSeq));

    return FrameBuildOutcome::Built;
}
} // namespace FramegrabberGraphicsFrameAdapter
