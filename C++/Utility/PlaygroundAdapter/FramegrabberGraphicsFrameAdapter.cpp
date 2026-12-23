#include "FramegrabberGraphicsFrameAdapter.h"

#include <algorithm>
#include <limits>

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
        const std::size_t addStride = padded ? minimumRow : sourceStride;
        if (minimumRow != 0U && fit.width > 0
            && layoutAddressable(addStride, static_cast<std::size_t>(fit.height))
            && layoutAddressable(minimumRow, static_cast<std::size_t>(fit.height)))
        {
            fit.addStride = static_cast<int>(addStride);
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
    fit.addStride = static_cast<int>(width);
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

    GraphicsImageSource source;
    source.data = nullptr;
    source.width = fit->width;
    source.height = fit->height;
    source.format = fit->format;
    source.stride = fit->addStride;
    auto image = builder.addImage("image", source, "Image");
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

    GraphicsFrameMetadata& metadata = builder.metadata();
    metadata.frameIndex = descriptor.frameSeq;
    if (descriptor.captureFacts.frameId)
    {
        metadata.frameId = std::to_string(*descriptor.captureFacts.frameId);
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
