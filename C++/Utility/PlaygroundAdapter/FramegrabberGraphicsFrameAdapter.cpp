#include "FramegrabberGraphicsFrameAdapter.h"
#include "FramegrabberImageLayout.h"

#include <GraphicsEngine/frame/GraphicsSourceView.h>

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
    MAP_PIXEL_FORMAT(Mono10);
    MAP_PIXEL_FORMAT(Mono12);
    MAP_PIXEL_FORMAT(Mono14);
    MAP_PIXEL_FORMAT(Mono16);
    MAP_PIXEL_FORMAT(Mono32);
    MAP_PIXEL_FORMAT(Binary);
    MAP_PIXEL_FORMAT(RGB24);
    MAP_PIXEL_FORMAT(BGR24);
    MAP_PIXEL_FORMAT(YCbCr422_8);
    MAP_PIXEL_FORMAT(YCbCr422_8_CbYCrY);
    MAP_PIXEL_FORMAT(RGBA32);
    MAP_PIXEL_FORMAT(RGB48);
    MAP_PIXEL_FORMAT(BGR48);
    MAP_PIXEL_FORMAT(RGB10);
    MAP_PIXEL_FORMAT(RGB12);
    MAP_PIXEL_FORMAT(RGB14);
    MAP_PIXEL_FORMAT(BGR10);
    MAP_PIXEL_FORMAT(BGR12);
    MAP_PIXEL_FORMAT(BGR14);
    MAP_PIXEL_FORMAT(RGBA10);
    MAP_PIXEL_FORMAT(RGBA12);
    MAP_PIXEL_FORMAT(RGBA14);
    MAP_PIXEL_FORMAT(RGBA64);
    MAP_PIXEL_FORMAT(BGRA32);
    MAP_PIXEL_FORMAT(BGRA10);
    MAP_PIXEL_FORMAT(BGRA12);
    MAP_PIXEL_FORMAT(BGRA14);
    MAP_PIXEL_FORMAT(BGRA64);
    MAP_PIXEL_FORMAT(RGBX32);
    MAP_PIXEL_FORMAT(RGBX10);
    MAP_PIXEL_FORMAT(RGBX12);
    MAP_PIXEL_FORMAT(RGBX14);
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
    MAP_PIXEL_FORMAT(BayerGB8);
    MAP_PIXEL_FORMAT(BayerGB10);
    MAP_PIXEL_FORMAT(BayerGB12);
    MAP_PIXEL_FORMAT(BayerGB14);
    MAP_PIXEL_FORMAT(BayerGB16);
    MAP_PIXEL_FORMAT(BayerBG8);
    MAP_PIXEL_FORMAT(BayerBG10);
    MAP_PIXEL_FORMAT(BayerBG12);
    MAP_PIXEL_FORMAT(BayerBG14);
    MAP_PIXEL_FORMAT(BayerBG16);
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

[[nodiscard]] bool hasLayout(const GraphicsImagePixelFormat format) noexcept
{
    return GraphicsImageValidation::packedBitsPerPixel(format) != 0;
}

[[nodiscard]] std::size_t minimumRowBytes(const GraphicsImagePixelFormat format, const int width,
                                         const GraphicsImagePacking packing) noexcept
{
    return GraphicsImageValidation::minimumRowBytes(format, packing, width);
}

/** Basler FG_FORMAT is a vendor code, not a PFNC identifier. Only equate storage that is documented
 * by the SDK and the output-format chapter of the supported applets. In particular, the actual
 * output depth distinguishes packed RGB10/12 from RGB10/12 in 16-bit component containers.
 * https://docs.baslerweb.com/frame-grabbers/sdk/fg__define_8h
 * imaFlex CXP-12 Penta Acq_PentaCXP12Line, sections 1.6 and 17.1.
 */
struct StandardPhysicalLayout
{
    std::uint32_t code;
    int bits;
    GraphicsSampleByteOrder byteOrder;
    GraphicsSampleBitOrder bitOrder = GraphicsSampleBitOrder::NotApplicable;
};

[[nodiscard]] std::optional<StandardPhysicalLayout> standardPhysicalLayout(
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor) noexcept
{
    constexpr auto bytes = GraphicsSampleByteOrder::NotApplicable;
    constexpr auto words = GraphicsSampleByteOrder::LittleEndian;
    constexpr auto lsb = GraphicsSampleBitOrder::LeastSignificantFirst;
    if (!descriptor.reportedPixelBits) return std::nullopt;
    const int actualBits = *descriptor.reportedPixelBits;
    std::optional<StandardPhysicalLayout> layout;
    switch (descriptor.fgFormat)
    {
    case FG_GRAY: layout = StandardPhysicalLayout{0x01080001U, 8, bytes}; break;
    case FG_GRAY10: layout = StandardPhysicalLayout{0x010A0046U, 10, bytes, lsb}; break;
    case FG_GRAY12: layout = StandardPhysicalLayout{0x010C0047U, 12, bytes, lsb}; break;
    case FG_GRAY14: layout = StandardPhysicalLayout{0x010E0104U, 14, bytes, lsb}; break;
    case FG_GRAY16: layout = StandardPhysicalLayout{0x01100007U, 16, words}; break;
    case FG_RGB8: layout = StandardPhysicalLayout{0x02180014U, 24, bytes}; break;
    case FG_COL24: layout = StandardPhysicalLayout{0x02180015U, 24, bytes}; break;
    case FG_RGB16: layout = StandardPhysicalLayout{0x02300033U, 48, words}; break;
    case FG_COL48: layout = StandardPhysicalLayout{0x0230004BU, 48, words}; break;
    case FG_RGBA8: layout = StandardPhysicalLayout{0x02200016U, 32, bytes}; break;
    case FG_BGRA8: layout = StandardPhysicalLayout{0x02200017U, 32, bytes}; break;
    case FG_COL30: layout = StandardPhysicalLayout{0x021E0048U, 30, bytes, lsb}; break;
    case FG_COL36: layout = StandardPhysicalLayout{0x02240049U, 36, bytes, lsb}; break;
    case FG_RGB10:
        layout = actualBits == 48 ? StandardPhysicalLayout{0x02300018U, 48, words}
                                               : StandardPhysicalLayout{0x021E005CU, 30, bytes, lsb};
        break;
    case FG_RGB12:
        layout = actualBits == 48 ? StandardPhysicalLayout{0x0230001AU, 48, words}
                                               : StandardPhysicalLayout{0x0224005DU, 36, bytes, lsb};
        break;
    case FG_RGB14: // No established contiguous RGB14p identity in the current standard registry.
        if (actualBits == 48) layout = StandardPhysicalLayout{0x0230005EU, 48, words};
        break;
#define BAYER(pattern, code8, code10, code12, code14, code16) \
    case FG_BAYER##pattern##8: layout = StandardPhysicalLayout{code8, 8, bytes}; break; \
    case FG_BAYER##pattern##10: layout = StandardPhysicalLayout{code10, 10, bytes, lsb}; break; \
    case FG_BAYER##pattern##12: layout = StandardPhysicalLayout{code12, 12, bytes, lsb}; break; \
    case FG_BAYER##pattern##14: layout = StandardPhysicalLayout{code14, 14, bytes, lsb}; break; \
    case FG_BAYER##pattern##16: layout = StandardPhysicalLayout{code16, 16, words}; break;
    BAYER(GR, 0x01080008U, 0x010A0056U, 0x010C0057U, 0x010E0105U, 0x0110002EU)
    BAYER(RG, 0x01080009U, 0x010A0058U, 0x010C0059U, 0x010E0106U, 0x0110002FU)
    BAYER(GB, 0x0108000AU, 0x010A0054U, 0x010C0055U, 0x010E0107U, 0x01100030U)
    BAYER(BG, 0x0108000BU, 0x010A0052U, 0x010C0053U, 0x010E0108U, 0x01100031U)
#undef BAYER
    case FG_BICOLOR_RGBG8: layout = StandardPhysicalLayout{0x021000A5U, 16, bytes}; break;
    case FG_BICOLOR_RGBG10: layout = StandardPhysicalLayout{0x021400A8U, 20, bytes, lsb}; break;
    case FG_BICOLOR_RGBG12: layout = StandardPhysicalLayout{0x021800ACU, 24, bytes, lsb}; break;
    case FG_BICOLOR_BGRG8: layout = StandardPhysicalLayout{0x021000A6U, 16, bytes}; break;
    case FG_BICOLOR_BGRG10: layout = StandardPhysicalLayout{0x021400AAU, 20, bytes, lsb}; break;
    case FG_BICOLOR_BGRG12: layout = StandardPhysicalLayout{0x021800AEU, 24, bytes, lsb}; break;
    default: break;
    }
    if (!layout || layout->bits != actualBits
        || !GraphicsFormatRegistry::find(GraphicsFormatAuthority::Pfnc, layout->code)) return std::nullopt;
    return layout;
}

[[nodiscard]] bool knownRaster(const GraphicsImagePixelFormat format) noexcept
{
    return format != GraphicsImagePixelFormat::Unknown && format != GraphicsImagePixelFormat::Raw
        && format != GraphicsImagePixelFormat::Jpeg && hasLayout(format);
}

[[nodiscard]] GraphicsSampleComponentLayout sourceLayout(
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor)
{
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Vendor,
        static_cast<std::uint32_t>(descriptor.fgFormat), std::nullopt, "Basler Framegrabber FG_FORMAT"};
    layout.parts.resize(1U);
    auto& part = layout.parts.front();
    if (descriptor.reportedWidth > 0) part.source.reportedWidth = static_cast<std::uint64_t>(descriptor.reportedWidth);
    if (descriptor.height > 0) part.source.reportedHeight = static_cast<std::uint64_t>(descriptor.height);
    const auto known = standardPhysicalLayout(descriptor);
    if (known)
    {
        layout.standardLayoutFormat = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, known->code, std::nullopt, {}};
        part.byteOrder = known->byteOrder;
        part.bitOrder = known->bitOrder;
    }
    const auto format = ::graphicsPixelFormat(descriptor.pixelFormat);
    if (format == GraphicsImagePixelFormat::Jpeg)
    {
        part.kind = GraphicsSampleStorageKind::Encoded;
        part.encoding = layout.format;
    }
    else if (knownRaster(format) && descriptor.width > 0 && descriptor.height > 0 && descriptor.stride > 0)
    {
        part.kind = GraphicsSampleStorageKind::Raster;
        layout.extent = GraphicsSampleExtent{static_cast<std::uint64_t>(descriptor.width),
                                             static_cast<std::uint64_t>(descriptor.height)};
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,
                                            static_cast<std::uint64_t>(descriptor.stride) * 8U};
        // Preserve the declared grid and spacing even for a short transfer. A part
        // with no readable final-row start has no complete addressable sample grid.
        const auto stride = static_cast<std::size_t>(descriptor.stride);
        if (descriptor.readableBytes != 0U
            && static_cast<std::size_t>(descriptor.height - 1) <= (descriptor.readableBytes - 1U) / stride)
            part.extent = layout.extent;
    }
    return layout;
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
    evidence.readableBytes = descriptor.readableBytes;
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

/** Capture facts share the unchanged timestamp/calibration/identity representation. */
GraphicsCaptureInfo captureMetadata(const FramegrabberDetail::CaptureFrameDescriptor& descriptor)
{
    GraphicsCaptureInfo capture;
    if (descriptor.captureFacts.timestampTicks)
    {
        capture.time.ticks = *descriptor.captureFacts.timestampTicks;
        capture.time.clock = GraphicsClock::Device;
    }
    if (descriptor.captureFacts.timestampFrequency)
        capture.time.ticksPerSecond = *descriptor.captureFacts.timestampFrequency;
    capture.camera.vendor = descriptor.camera.vendor;
    capture.camera.model = descriptor.camera.model;
    capture.camera.serialNumber = descriptor.camera.serialNumber;
    if (descriptor.camera.exposureTimeUs)
        capture.attributes.setReal(GraphicsAttributeName::ExposureTime, *descriptor.camera.exposureTimeUs, "us");
    return capture;
}

void fillFrameMetadata(GraphicsFrameBuilder& builder, const FramegrabberDetail::CaptureFrameDescriptor& descriptor)
{
    GraphicsFrameMetadata& metadata = builder.metadata();
    if (descriptor.captureFacts.frameId)
    {
        metadata.frameId = std::to_string(*descriptor.captureFacts.frameId);
        metadata.frameIndex = *descriptor.captureFacts.frameId;
    }
    if (descriptor.captureFacts.imageTag)
        metadata.attributes.setInteger("framegrabber.imageTag", static_cast<std::int64_t>(*descriptor.captureFacts.imageTag));
    metadata.attributes.setInteger("framegrabber.captureSequence", static_cast<std::int64_t>(descriptor.frameSeq));
}

void fillImageMetadata(GraphicsFrameBuilder::Image& image, const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
                       const GraphicsCaptureInfo& capture)
{
    image->bitsPerPixel = descriptor.bitsPerPixel;
    image->sourceFormat = descriptor.fgFormat;
    image->frameSequence = descriptor.frameSeq;
    if (image->pixelFormat == GraphicsImagePixelFormat::Mono16 && descriptor.bitsPerPixel > 8
        && descriptor.bitsPerPixel < 16)
        image->declaredMonoSourceBits = static_cast<std::uint8_t>(descriptor.bitsPerPixel);
    image.capture() = capture;
}

void addOriginal(GraphicsFrameBuilder& builder, const GraphicsSampleComponentLayout& layout,
                 const FramegrabberDetail::CaptureFrameDescriptor& descriptor, const std::uint8_t* const bytes,
                 const GraphicsCaptureInfo& capture)
{
    const auto source = builder.addSourceComponent("dma-source", layout,
        {{bytes, descriptor.readableBytes}}, "DMA original");
    source.capture() = capture;
    if (descriptor.reportedPixelBits)
        source.capture().attributes.setInteger("framegrabber.reportedBitsPerPixel", *descriptor.reportedPixelBits);
    if (descriptor.reportedTransferBytes
        && *descriptor.reportedTransferBytes <= static_cast<std::size_t>((std::numeric_limits<std::int64_t>::max)()))
        source.capture().attributes.setInteger("framegrabber.reportedTransferBytes",
            static_cast<std::int64_t>(*descriptor.reportedTransferBytes));
}

using FittedImage = FramegrabberGraphicsFrameAdapter::FittedImage;
using Outcome = FramegrabberGraphicsFrameAdapter::FrameBuildOutcome;

GraphicsFrameBuilder::Image addDerived(GraphicsFrameBuilder& builder, const FittedImage& fit)
{
    auto image = builder.addImage("image", fit.width, fit.height, fit.format, "Image", {}, 0, fit.packing);
    image.descriptor().derivedFromSources.push_back({"dma-source", 0U});
    return image;
}

Outcome finishFrame(GraphicsFrameBuilder& builder, const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
                    const GraphicsSampleComponentLayout& layout, const std::uint8_t* const original,
                    const std::optional<FittedImage>& fit, std::optional<GraphicsFrameBuilder::Image>& image,
                    const bool alias)
{
    const auto capture = captureMetadata(descriptor);
    addOriginal(builder, layout, descriptor, original, capture);
    if (alias) image.emplace(builder.addSourceImageView("image", "dma-source", 0U, "Image"));
    if (image)
    {
        if (!alias)
        {
            // Only a genuinely separate fitted/converted presentation is written.
            auto* const target = image->data();
            if (!target) return Outcome::StorageRefused;
            FramegrabberDetail::copyPayloadRows(target, static_cast<std::size_t>((*image)->stride),
                static_cast<std::size_t>((*image)->height), original, fit->sourceStride, descriptor.readableBytes);
        }
        fillImageMetadata(*image, descriptor, capture);
    }
    fillFrameMetadata(builder, descriptor);
    return Outcome::Built;
}
} // namespace

namespace FramegrabberGraphicsFrameAdapter
{
GraphicsImagePixelFormat graphicsPixelFormat(const Framegrabber::PixelFormat format) noexcept
{
    return ::graphicsPixelFormat(format);
}

std::optional<FittedImage> fitImage(
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
    FramegrabberDetail::FrameAnomalies* const anomalies) noexcept
{
    using Reason = FramegrabberDetail::FrameAnomalyReason;
    if (descriptor.readableBytes == 0U) return std::nullopt;
    FittedImage fit;
    fit.format = ::graphicsPixelFormat(descriptor.pixelFormat);
    if (!knownRaster(fit.format))
    {
        noteAnomaly(anomalies, Reason::UnknownFormatRaw, descriptor, fit, descriptor.readableBytes);
        return std::nullopt;
    }
    if (descriptor.width <= 0 || descriptor.height <= 0 || descriptor.stride <= 0)
    {
        noteAnomaly(anomalies, Reason::InvalidGeometryRaw, descriptor, fit, descriptor.readableBytes);
        return std::nullopt;
    }
    fit.width = descriptor.width;
    fit.height = descriptor.height;
    fit.sourceStride = static_cast<std::size_t>(descriptor.stride);
    const int packedBits = GraphicsImageValidation::packedBitsPerPixel(fit.format);
    // The word layout is selected only when the reported physical storage depth
    // matches it. Do not mistake a 48-bit RGB10/12/14 container for packed RGB.
    const auto wordBytes = minimumRowBytes(fit.format, 1, GraphicsImagePacking::LowBits);
    if (packedBits > 0 && descriptor.bitsPerPixel > packedBits && wordBytes != 0U
        && wordBytes * 8U == static_cast<std::size_t>(descriptor.bitsPerPixel))
        fit.packing = GraphicsImagePacking::LowBits;
    const bool significantMono16 = fit.format == GraphicsImagePixelFormat::Mono16
        && descriptor.bitsPerPixel > 8 && descriptor.bitsPerPixel < 16;
    if ((descriptor.bitsPerPixel > packedBits && fit.packing == GraphicsImagePacking::Packed)
        || (descriptor.bitsPerPixel > 0 && descriptor.bitsPerPixel < packedBits && !significantMono16))
    {
        noteAnomaly(anomalies, Reason::UnknownFormatRaw, descriptor, fit, descriptor.readableBytes);
        return std::nullopt;
    }
    const bool trimmed = GraphicsImageValidation::requiresEvenWidth(fit.format) && (fit.width & 1) != 0;
    if (trimmed) --fit.width;
    const std::size_t minimumRow = fit.width > 0 ? minimumRowBytes(fit.format, fit.width, fit.packing) : 0U;
    if (minimumRow == 0U || !layoutAddressable(minimumRow, static_cast<std::size_t>(fit.height)))
    {
        noteAnomaly(anomalies, Reason::InvalidGeometryRaw, descriptor, fit, descriptor.readableBytes);
        return std::nullopt;
    }
    const auto plannedBytes = minimumRow * static_cast<std::size_t>(fit.height);
    if (trimmed) noteAnomaly(anomalies, Reason::OddWidthTrimmed, descriptor, fit, plannedBytes);
    if (fit.sourceStride < minimumRow) noteAnomaly(anomalies, Reason::StridePadded, descriptor, fit, plannedBytes);
    return fit;
}

FrameBuildOutcome buildFrame(
    GraphicsFrameBuilder& builder,
    const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
    FramegrabberDetail::CaptureCopyGate& copyGate,
    std::string* const failureReason)
{
    if (descriptor.readableBytes == 0U)
    {
        if (failureReason) *failureReason = "The DMA frame has no readable source bytes.";
        return FrameBuildOutcome::Unusable;
    }
    const auto layout = sourceLayout(descriptor);
    const bool alias = graphicsSourceCanAliasImage(layout, 0U, descriptor.readableBytes);
    const auto fit = alias ? std::optional<FittedImage>{} : fitImage(descriptor, &copyGate.anomalies);
    std::optional<GraphicsFrameBuilder::Image> image;
    // Declare a derived destination before reserving the sole frame allocation.
    if (fit) image.emplace(addDerived(builder, *fit));
    auto* const original = builder.reserve(descriptor.readableBytes);
    if (!original) return FrameBuildOutcome::StorageRefused;
    const FramegrabberDetail::CaptureCopyPlan plan{descriptor.readableBytes, descriptor.readableBytes,
                                                 1U, descriptor.readableBytes};
    if (!copyGate.copyAndVerify(original, plan)) return FrameBuildOutcome::CopyDropped;
    return finishFrame(builder, descriptor, layout, original, fit, image, alias);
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
    FramegrabberDetail::CaptureFrameDescriptor effective = descriptor;
    effective.readableBytes = (std::min)(readableBytes, bufferBytes);
    if (!bufferData || effective.readableBytes == 0U)
    {
        if (failureReason) *failureReason = "The DMA frame has no readable source bytes.";
        return FrameBuildOutcome::Unusable;
    }
    const auto layout = sourceLayout(effective);
    const bool alias = graphicsSourceCanAliasImage(layout, 0U, effective.readableBytes);
    const auto fit = alias ? std::optional<FittedImage>{} : fitImage(effective, anomalies);
    std::optional<GraphicsFrameBuilder::Image> image;
    if (fit) image.emplace(addDerived(builder, *fit));
    return finishFrame(builder, effective, layout, static_cast<const std::uint8_t*>(bufferData), fit, image, alias);
}
} // namespace FramegrabberGraphicsFrameAdapter
