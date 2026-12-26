#include "FramegrabberGraphicsFrameAdapter.h"
#include "FramegrabberImageLayout.h"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{

class TestCopyGate final : public FramegrabberDetail::CaptureCopyGate
{
public:
    explicit TestCopyGate(std::vector<std::uint8_t> source, const bool rejectOverwrite = false)
        : _source(std::move(source))
        , _rejectOverwrite(rejectOverwrite)
    {
    }

    bool copyAndVerify(std::uint8_t* destination,
                       const FramegrabberDetail::CaptureCopyPlan& plan) noexcept override
    {
        ++copyAttempts;
        lastPlan = plan;
        lastDestination = destination;
        if (!destination || plan.destinationStride == 0 || plan.rows == 0
            || plan.rows > plan.capacity / plan.destinationStride)
        {
            return false;
        }
        // Same row-by-row, zero-filling copy as the DMA gate: only bytes that exist are read.
        FramegrabberDetail::copyPayloadRows(destination, plan.destinationStride, plan.rows,
                                            _source.data(), plan.sourceStride, _source.size());
        return !_rejectOverwrite;
    }

    int copyAttempts = 0;
    const std::uint8_t* lastDestination = nullptr;
    FramegrabberDetail::CaptureCopyPlan lastPlan;

private:
    std::vector<std::uint8_t> _source;
    bool _rejectOverwrite = false;
};

using BuildOutcome = FramegrabberGraphicsFrameAdapter::FrameBuildOutcome;
using Anomaly = FramegrabberDetail::FrameAnomalyReason;

struct Built
{
    BuildOutcome outcome = BuildOutcome::CopyDropped;
    std::optional<GraphicsFrame> frame;
    std::string failure;
    int copyAttempts = 0;
    const std::uint8_t* originalDestination = nullptr;
    FramegrabberDetail::CaptureCopyPlan plan{};
    FramegrabberDetail::FrameAnomalies anomalies;
};

Built build(const FramegrabberDetail::CaptureFrameDescriptor& descriptor,
            std::vector<std::uint8_t> source,
            const bool rejectOverwrite = false)
{
    Built result;
    GraphicsFrameBuilder builder;
    TestCopyGate gate(std::move(source), rejectOverwrite);
    result.outcome = FramegrabberGraphicsFrameAdapter::buildFrame(builder, descriptor, gate, &result.failure);
    result.copyAttempts = gate.copyAttempts;
    result.originalDestination = gate.lastDestination;
    result.plan = gate.lastPlan;
    result.anomalies = gate.anomalies;
    if (result.outcome == BuildOutcome::Built)
    {
        auto published = builder.publish();
        assert(published.hasValue());
        result.frame = std::move(published).value();
    }
    return result;
}

FramegrabberDetail::CaptureFrameDescriptor mono8Descriptor(const std::size_t size, const int width,
                                                           const int height, const int stride)
{
    FramegrabberDetail::CaptureFrameDescriptor descriptor;
    descriptor.size = size;
    descriptor.readableBytes = size;
    descriptor.reportedWidth = width;
    descriptor.width = width;
    descriptor.height = height;
    descriptor.stride = stride;
    descriptor.bitsPerPixel = 8;
    descriptor.reportedPixelBits = 8;
    descriptor.fgFormat = FG_GRAY;
    descriptor.pixelFormat = Framegrabber::PixelFormat::Mono8;
    descriptor.frameSeq = 9U;
    return descriptor;
}

class FixedTestSource final : public GraphicsFrameContextSource
{
public:
    explicit FixedTestSource(std::size_t cap) : m_storage(cap, 0xEEU), m_alloc(std::make_shared<Alloc>(m_storage.data(), cap)) {}
    std::uint8_t* data() noexcept { return m_storage.data(); }
    std::size_t size() const noexcept { return m_storage.size(); }
private:
    class Ref final : public graphics_frame_detail::GraphicsAllocation
    {
    public:
        Ref(std::byte* p, std::size_t n) noexcept
            : GraphicsAllocation(p, n, graphics_frame_detail::GraphicsAllocationOrigin::Managed, 0U,
                                 graphics_frame_detail::GraphicsAllocationState::Writable) {}
        void destroy() noexcept override { delete this; }
    };
    class Alloc final : public graphics_frame_detail::GraphicsFrameAllocator
    {
    public:
        Alloc(std::uint8_t* p, std::size_t n) noexcept : m_p(p), m_n(n) {}
        GraphicsResult<graphics_frame_detail::GraphicsAllocationSlice> allocate(std::size_t b, std::size_t) noexcept override
        {
            if (b > m_n) return GraphicsFrameError::Capacity;
            return graphics_frame_detail::GraphicsAllocationSlice{
                graphics_frame_detail::GraphicsAllocationRef::adoptNew(new Ref(reinterpret_cast<std::byte*>(m_p), m_n)), 0U, b};
        }
        std::uint8_t* m_p;
        std::size_t m_n;
    };
    GraphicsResult<graphics_frame_detail::GraphicsFrameContext> beginFrame(std::size_t b) noexcept override
    {
        return b <= m_storage.size()
            ? GraphicsResult<graphics_frame_detail::GraphicsFrameContext>(graphics_frame_detail::GraphicsFrameContext(m_alloc, m_pool))
            : GraphicsResult<graphics_frame_detail::GraphicsFrameContext>(GraphicsFrameError::Capacity);
    }
    std::shared_ptr<graphics_frame_detail::GraphicsFrameContentPool> contentPool() const noexcept override { return m_pool; }
    std::size_t fixedBufferBytes() const noexcept override { return m_storage.size(); }
    std::vector<std::uint8_t> m_storage;
    std::shared_ptr<Alloc> m_alloc;
    std::shared_ptr<graphics_frame_detail::GraphicsFrameContentPool> m_pool = graphics_frame_detail::GraphicsFrameContentPool::create(4U);
};

/** Proof of the actual normal DMA transaction and fixed source, without hardware or fabricated SDK values. */
void canonicalNormalSources()
{
    using FramegrabberGraphicsFrameAdapter::buildFixedFrame;
    using Format = Framegrabber::PixelFormat;
    const auto sourceOf = [](const GraphicsFrame& frame) -> const GraphicsSampleComponentResource& {
        assert(frame.sourceComponents().size() == 1U && frame.firstSourceComponent()->descriptor.id == "dma-source");
        return *frame.firstSourceComponent();
    };
    const auto vendorIs = [](const GraphicsSampleComponentLayout& layout, const int code) {
        return layout.format && layout.format->authority == GraphicsFormatAuthority::Vendor
            && layout.format->vendorAuthority == "Basler Framegrabber FG_FORMAT"
            && layout.format->code == static_cast<std::uint32_t>(code) && !layout.format->namespaceCode;
    };
    const auto standardIs = [](const GraphicsSampleComponentLayout& layout, const std::uint64_t code) {
        return layout.standardLayoutFormat && layout.standardLayoutFormat->authority == GraphicsFormatAuthority::Pfnc
            && layout.standardLayoutFormat->code == code && !layout.standardLayoutFormat->namespaceCode;
    };
    auto mono = mono8Descriptor(8U, 2, 2, 4);
    mono.reportedTransferBytes = 8U;
    mono.captureFacts.timestampTicks = 0x20000000000001ULL;
    const std::vector<std::uint8_t> padded{1, 2, 0xAB, 0xCD, 3, 4, 0xEF, 0x01};
    const auto copied = build(mono, padded);
    assert(copied.outcome == BuildOutcome::Built && copied.copyAttempts == 1 && copied.frame);
    assert(copied.anomalies.total() == 0U);
    const auto& source = sourceOf(*copied.frame);
    assert(vendorIs(source.payload.layout, FG_GRAY) && standardIs(source.payload.layout, 0x01080001U));
    assert(source.payload.layout.parts[0].source.reportedWidth == 2U);
    assert(source.payload.layout.parts[0].rowStartBit(1U) == 32U);
    assert(source.descriptor.capture.time.ticks == 0x20000000000001ULL);
    assert(source.payload.partBytes[0].data() == copied.originalDestination);
    assert(source.payload.partBytes[0].size() == padded.size()
        && std::equal(padded.begin(), padded.end(), source.payload.partBytes[0].begin()));
    const auto& image = *copied.frame->firstImage();
    assert(image.payload.pixels.data() == copied.originalDestination && image.payload.stride == 4);
    assert(image.descriptor.sampleAliases.size() == 1U && image.descriptor.sampleAliases[0].sourceComponentId == "dma-source");

    auto packed = mono8Descriptor(12U, 4, 2, 6);
    packed.fgFormat = FG_GRAY12;
    packed.bitsPerPixel = 12;
    packed.reportedPixelBits = 12;
    packed.pixelFormat = Format::Mono12;
    FixedTestSource slot(12U);
    for (std::size_t i = 0U; i < 12U; ++i) slot.data()[i] = static_cast<std::uint8_t>(0x30U + i);
    GraphicsFrameBuilder builder(slot);
    assert(buildFixedFrame(builder, packed, slot.data(), slot.size(), 12U) == BuildOutcome::Built);
    const auto fixedFrame = builder.publish();
    assert(fixedFrame);
    const auto& original = sourceOf(fixedFrame.value()).payload;
    assert(vendorIs(original.layout, FG_GRAY12) && standardIs(original.layout, 0x010C0047U));
    assert(original.partBytes[0].data() == slot.data() && original.partBytes[0].size() == 12U);
    assert(fixedFrame.value().firstImage()->payload.pixels.data() == slot.data());
    assert(fixedFrame.value().firstImage()->payload.packing == GraphicsImagePacking::Packed);
    assert(!sourceOf(fixedFrame.value()).descriptor.capture.attributes.find("framegrabber.reportedTransferBytes"));

    auto rgb = mono8Descriptor(30U, 4, 2, 15);
    rgb.fgFormat = FG_RGB10;
    rgb.bitsPerPixel = 30;
    rgb.reportedPixelBits = 30;
    rgb.pixelFormat = Format::RGB10;
    std::vector<std::uint8_t> colors(30U);
    for (std::size_t i = 0U; i < colors.size(); ++i) colors[i] = static_cast<std::uint8_t>(i + 1U);
    const auto packedRgb = build(rgb, colors);
    assert(packedRgb.frame && packedRgb.copyAttempts == 1);
    const auto& rawRgb = sourceOf(*packedRgb.frame).payload;
    assert(vendorIs(rawRgb.layout, FG_RGB10) && standardIs(rawRgb.layout, 0x021E005CU));
    assert(rawRgb.partBytes[0].data() == packedRgb.originalDestination);
    assert(std::equal(colors.begin(), colors.end(), rawRgb.partBytes[0].begin()));
    const auto& displayed = *packedRgb.frame->firstImage();
    assert(displayed.payload.packing == GraphicsImagePacking::Packed);
    assert(displayed.payload.pixels.size() == colors.size()
        && std::equal(colors.begin(), colors.end(), displayed.payload.pixels.begin()));
    // This packed color format has a standard identity but no exact GE alias yet.
    // The existing presentation has distinct storage and explicit source provenance.
    assert(displayed.descriptor.sampleAliases.empty());
    assert(displayed.payload.pixels.data() != packedRgb.originalDestination);
    assert(displayed.descriptor.derivedFromSources.size() == 1U
        && displayed.descriptor.derivedFromSources[0].sourceComponentId == "dma-source");

    rgb.size = rgb.readableBytes = 24U;
    rgb.stride = 12;
    rgb.width = rgb.reportedWidth = 2;
    rgb.bitsPerPixel = 48;
    rgb.reportedPixelBits = 48;
    const auto words = build(rgb, std::vector<std::uint8_t>(24U, 0x02U));
    assert(words.frame && standardIs(sourceOf(*words.frame).payload.layout, 0x02300018U));
    assert(words.frame->firstImage()->payload.packing == GraphicsImagePacking::LowBits);
    assert(words.frame->firstImage()->payload.pixels.data() == words.originalDestination);

    // When the SDK does not supply a depth, keep the original ID and the nominal
    // presentation, but do not assert a standard physical encoding from a guess.
    rgb.reportedPixelBits.reset();
    const auto nominalOnly = build(rgb, std::vector<std::uint8_t>(24U, 0x02U));
    assert(nominalOnly.frame && nominalOnly.frame->firstImage());
    const auto& nominalSource = sourceOf(*nominalOnly.frame);
    assert(vendorIs(nominalSource.payload.layout, FG_RGB10));
    assert(!nominalSource.payload.layout.standardLayoutFormat);
    assert(!nominalSource.descriptor.capture.attributes.find("framegrabber.reportedBitsPerPixel"));
    assert(nominalOnly.frame->firstImage()->descriptor.sampleAliases.empty());
    assert(nominalOnly.frame->firstImage()->descriptor.derivedFromSources.size() == 1U);

    auto raw = mono8Descriptor(4U, 2, 2, 2);
    raw.fgFormat = FG_RAW;
    raw.pixelFormat = Format::Raw;
    const auto opaque = build(raw, {9U, 8U, 7U, 6U});
    assert(opaque.frame && !opaque.frame->hasImage() && opaque.copyAttempts == 1);
    assert(opaque.anomalies.total() == 1U
        && opaque.anomalies.countOf(Anomaly::UnknownFormatRaw) == 1U
        && opaque.anomalies.countOf(Anomaly::UnknownFormatMapped) == 0U);
    const auto& rawOnly = sourceOf(*opaque.frame).payload;
    assert(vendorIs(rawOnly.layout, FG_RAW) && !rawOnly.layout.standardLayoutFormat);
    assert(rawOnly.layout.parts[0].kind == GraphicsSampleStorageKind::Opaque);
    assert(!rawOnly.layout.parts[0].raster && rawOnly.partBytes[0].data() == opaque.originalDestination
        && rawOnly.partBytes[0][3] == 6U);
}

} // namespace

int main(int argc, char** argv)
{
    canonicalNormalSources();
    if (argc == 2 && std::string(argv[1]) == "--canonical") return 0;
    {
        using FramegrabberDetail::exposureIsFixed;
        const std::string both = R"(<Float Name="ExposureTime"/><Enumeration Name="ExposureMode"/><Enumeration Name="ExposureAuto"/>)";
        const std::string neither = R"(<Float Name="ExposureTime"/>)";
        assert(exposureIsFixed("Timed", "Off", both));
        assert(!exposureIsFixed("Timed", "Continuous", both));
        assert(!exposureIsFixed("TriggerWidth", "Off", both));
        // A camera without the features exposes as ExposureTime says.
        assert(exposureIsFixed(std::nullopt, std::nullopt, neither));
        // A read that fails now does not mean that the camera has no automatic exposure.
        for (const std::string& description : {both,
                 std::string("<Float Name='ExposureTime'/><Enumeration Name='ExposureMode'/>"
                             "<Enumeration Name='ExposureAuto'/>"),
                 std::string("<Float Name = \"ExposureTime\"/><Enumeration NameSpace=\"Standard\"\n  Name = "
                             "\"ExposureMode\"/><Enumeration Name\t=\t'ExposureAuto'></Enumeration>")})
        {
            assert(exposureIsFixed("Timed", "Off", description));
            assert(!exposureIsFixed("Timed", "Continuous", description));
            assert(!exposureIsFixed("Timed", std::nullopt, description));
            assert(!exposureIsFixed(std::nullopt, "Off", description));
        }
        // A description that is missing or cannot be searched proves nothing.
        assert(!exposureIsFixed("Timed", std::nullopt, {}));
        assert(!exposureIsFixed("Timed", std::nullopt, std::string("<\0F\0l\0o\0a\0t\0", 12)));
    }

    {
        auto descriptor = mono8Descriptor(4U, 2, 2, 2);
        descriptor.fgFormat = FG_GRAY;
        descriptor.captureFacts.frameId = 123U;
        descriptor.captureFacts.timestampTicks = 999U;
        descriptor.captureFacts.timestampFrequency = 1000U;
        descriptor.captureFacts.imageTag = 7U;
        descriptor.camera.vendor = "Vendor";
        descriptor.camera.model = "Model";
        descriptor.camera.serialNumber = "24012345";
        descriptor.camera.exposureTimeUs = 250.5;

        const Built built = build(descriptor, {1U, 2U, 3U, 4U});
        assert(built.outcome == BuildOutcome::Built);
        assert(built.copyAttempts == 1);
        assert(built.plan.destinationStride == 4U && built.plan.rows == 1U && built.plan.sourceStride == 4U);
        assert(built.frame.has_value() && built.frame->isValid());
        const GraphicsImageResource* const resource = built.frame->firstImage();
        assert(resource != nullptr);
        const GraphicsImage& image = resource->payload;
        assert(image.isValid());
        assert(image.pixelFormat == GraphicsImagePixelFormat::Mono8);
        assert(image.width == 2 && image.height == 2 && image.stride == 2);
        assert(image.bitsPerPixel == 8 && image.sourceFormat == FG_GRAY);
        assert(image.frameSequence == 9U);
        assert(image.pixels.size() == 4U);
        assert(image.data()[0] == 1U && image.data()[1] == 2U && image.data()[2] == 3U && image.data()[3] == 4U);
        assert(resource->descriptor.capture.time.ticks == 999U);
        assert(resource->descriptor.capture.time.ticksPerSecond == 1000U);
        assert(resource->descriptor.capture.time.clock == GraphicsClock::Device);
        assert(resource->descriptor.capture.camera.vendor == "Vendor");
        assert(resource->descriptor.capture.camera.model == "Model");
        assert(resource->descriptor.capture.camera.serialNumber == "24012345");
        const auto* const exposure =
            resource->descriptor.capture.attributes.find(GraphicsAttributeName::ExposureTime);
        assert(exposure != nullptr && exposure->real == 250.5 && exposure->unit == "us");
        assert(built.frame->metadata().frameId == "123" && built.frame->metadata().frameIndex == std::uint64_t{123});
        const auto* const tag = built.frame->metadata().attributes.find("framegrabber.imageTag");
        assert(tag != nullptr && tag->integer == 7);
        const auto* const sequence = built.frame->metadata().attributes.find("framegrabber.captureSequence");
        assert(sequence != nullptr && sequence->integer == 9);
    }

    {
        // A transfer shorter than the planned image is zero-filled, not refused.
        const Built built = build(mono8Descriptor(3U, 2, 2, 2), {1U, 2U, 3U});
        assert(built.outcome == BuildOutcome::Built);
        const GraphicsImage& image = built.frame->firstImage()->payload;
        assert(image.isValid() && image.pixels.size() == 4U);
        assert(image.data()[2] == 3U && image.data()[3] == 0U);
        // No capture facts were sampled: nothing is invented.
        assert(built.frame->metadata().frameId.empty() && !built.frame->metadata().frameIndex);
        assert(built.frame->firstImage()->descriptor.capture.time.clock == GraphicsClock::None);
        assert(built.frame->firstImage()->descriptor.capture.camera.model.empty());
        assert(built.frame->firstImage()->descriptor.capture.attributes.empty());
        assert(built.frame->metadata().attributes.find("framegrabber.imageTag") == nullptr);
    }

    {
        const Built built = build(mono8Descriptor(0U, 2, 2, 2), {});
        assert(built.outcome == BuildOutcome::Unusable);
        assert(!built.failure.empty());
        assert(built.copyAttempts == 0);
    }

    {
        // A zero stride retains the readable bytes without inventing rows.
        const Built built = build(mono8Descriptor(4U, 2, 2, 0), {1U, 2U, 3U, 4U});
        assert(built.outcome == BuildOutcome::Built && !built.frame->hasImage());
        const auto& bytes = built.frame->firstSourceComponent()->payload.partBytes[0];
        assert(bytes.size() == 4U && bytes[3] == 4U);
        assert(built.anomalies.total() == 1U
            && built.anomalies.countOf(Anomaly::InvalidGeometryRaw) == 1U);
    }

    {
        // An unknown reported vendor format remains original raw data, not Mono8.
        auto descriptor = mono8Descriptor(4U, 2, 2, 2);
        descriptor.pixelFormat = Framegrabber::PixelFormat::Unknown;
        descriptor.fgFormat = 0x7FFF;
        const Built built = build(descriptor, {1U, 2U, 3U, 4U});
        assert(built.outcome == BuildOutcome::Built && !built.frame->hasImage());
        const auto& original = built.frame->firstSourceComponent()->payload;
        assert(original.layout.format && original.layout.format->code == 0x7FFFU && !original.layout.standardLayoutFormat);
        assert(built.anomalies.total() == 1U
            && built.anomalies.countOf(Anomaly::UnknownFormatRaw) == 1U
            && built.anomalies.countOf(Anomaly::UnknownFormatMapped) == 0U);
    }

    {
        // An odd YCbCr 4:2:2 width loses its last column.
        FramegrabberDetail::CaptureFrameDescriptor descriptor;
        descriptor.size = descriptor.readableBytes = 4U;
        descriptor.fgFormat = FG_YUV422_8;
        descriptor.width = 3;
        descriptor.height = 1;
        descriptor.stride = 4;
        descriptor.bitsPerPixel = 16;
        descriptor.reportedPixelBits = 16;
        descriptor.pixelFormat = Framegrabber::PixelFormat::YCbCr422_8;
        descriptor.frameSeq = 3U;
        const Built built = build(descriptor, {1U, 2U, 3U, 4U});
        assert(built.outcome == BuildOutcome::Built);
        const GraphicsImage& image = built.frame->firstImage()->payload;
        assert(image.width == 2);
        assert(image.pixelFormat == GraphicsImagePixelFormat::YCbCr422_8);
        assert(built.anomalies.total() == 1U
            && built.anomalies.countOf(Anomaly::OddWidthTrimmed) == 1U);
    }

    {
        // A source stride below the format row size is padded row by row.
        FramegrabberDetail::CaptureFrameDescriptor descriptor;
        descriptor.size = descriptor.readableBytes = 4U;
        descriptor.fgFormat = FG_GRAY16;
        descriptor.width = 2;
        descriptor.height = 2;
        descriptor.stride = 2;
        descriptor.bitsPerPixel = 16;
        descriptor.reportedPixelBits = 16;
        descriptor.pixelFormat = Framegrabber::PixelFormat::Mono16;
        descriptor.frameSeq = 4U;
        const Built built = build(descriptor, {1U, 2U, 3U, 4U});
        assert(built.outcome == BuildOutcome::Built);
        assert(built.plan.sourceStride == 4U && built.plan.destinationStride == 4U && built.plan.rows == 1U);
        const GraphicsImage& image = built.frame->firstImage()->payload;
        assert(image.stride == 4 && image.pixels.size() == 8U);
        assert(built.anomalies.total() == 1U
            && built.anomalies.countOf(Anomaly::StridePadded) == 1U);
        assert(image.data()[0] == 1U && image.data()[1] == 2U && image.data()[2] == 0U && image.data()[3] == 0U);
        assert(image.data()[4] == 3U && image.data()[5] == 4U && image.data()[6] == 0U);
    }

    {
        // Padded DMA rows remain exact in the original and its byte-identical alias.
        const Built built = build(mono8Descriptor(8U, 2, 2, 4), {1U, 2U, 9U, 9U, 5U, 6U, 9U, 9U});
        assert(built.outcome == BuildOutcome::Built);
        assert(built.plan.sourceStride == 8U && built.plan.destinationStride == 8U && built.plan.rows == 1U);
        const GraphicsImage& image = built.frame->firstImage()->payload;
        assert(image.stride == 4 && image.pixels.size() == 8U);
        assert(image.data()[0] == 1U && image.data()[1] == 2U && image.data()[4] == 5U && image.data()[5] == 6U);
    }

    {
        // A copy the gate rejects (the DMA buffer was overwritten) builds no frame.
        const Built built = build(mono8Descriptor(4U, 2, 2, 2), {1U, 2U, 3U, 4U}, true);
        assert(built.outcome == BuildOutcome::CopyDropped);
        assert(built.copyAttempts == 1);
        assert(!built.frame.has_value());
    }

    {
        // Short DMA data keeps only the readable original bytes; the fitted presentation is separate.
        using FramegrabberGraphicsFrameAdapter::buildFixedFrame;

        GraphicsFrameBuilder builder;
        std::uint8_t* const reserved = builder.reserve(16U);
        assert(reserved != nullptr);
        std::memset(reserved, 0xCD, 16U);
        reserved[0] = 0x11U;
        reserved[1] = 0x02U;
        reserved[2] = 0x22U;
        reserved[3] = 0x03U;
        reserved[4] = 0x33U;
        reserved[5] = 0x04U;

        FramegrabberDetail::CaptureFrameDescriptor desc;
        desc.size = 8U;
        desc.width = 2;
        desc.height = 2;
        desc.stride = 4;
        desc.bitsPerPixel = 12;
        desc.reportedPixelBits = 12;
        desc.fgFormat = FG_GRAY16;
        desc.pixelFormat = Framegrabber::PixelFormat::Mono16;
        desc.frameSeq = 42U;
        desc.captureFacts.frameId = 555U;
        desc.captureFacts.timestampTicks = 4242U;
        desc.captureFacts.timestampFrequency = 2000U;
        desc.captureFacts.imageTag = 11U;
        desc.camera.vendor = "Vendor";
        desc.camera.model = "Model";
        desc.camera.serialNumber = "S1";
        desc.camera.exposureTimeUs = 125.25;

        std::string reason;
        const auto outcome = buildFixedFrame(builder, desc, reserved, 16U, 6U, nullptr, &reason);
        assert(outcome == BuildOutcome::Built);
        const auto published = builder.publish();
        assert(published);
        const GraphicsImage& image = published.value().firstImage()->payload;
        assert(image.pixelFormat == GraphicsImagePixelFormat::Mono16);
        assert(image.declaredMonoSourceBits == 12);
        assert(image.pixels.data() != reserved);
        assert(published.value().firstSourceComponent()->payload.partBytes[0].data() == reserved);
        assert(published.value().firstSourceComponent()->payload.partBytes[0].size() == 6U);
        assert(image.pixels[0] == 0x11U && image.pixels[5] == 0x04U);
        assert(image.pixels[6] == 0x00U && image.pixels[7] == 0x00U); // Short-payload tail cleared!
        // The fixed path fills the same image fields and capture metadata as the copied path.
        assert(image.bitsPerPixel == 12 && image.sourceFormat == FG_GRAY16 && image.frameSequence == 42U);
        const auto& capture = published.value().firstImage()->descriptor.capture;
        assert(capture.time.ticks == 4242U && capture.time.ticksPerSecond == 2000U);
        assert(capture.time.clock == GraphicsClock::Device);
        assert(capture.camera.vendor == "Vendor" && capture.camera.model == "Model");
        assert(capture.camera.serialNumber == "S1");
        const auto* const fixedExposure = capture.attributes.find(GraphicsAttributeName::ExposureTime);
        assert(fixedExposure != nullptr && fixedExposure->real == 125.25 && fixedExposure->unit == "us");
        assert(published.value().metadata().frameId == "555");
        assert(published.value().metadata().frameIndex == std::uint64_t{555});
        const auto* const fixedTag = published.value().metadata().attributes.find("framegrabber.imageTag");
        assert(fixedTag != nullptr && fixedTag->integer == 11);
        const auto* const fixedSequence =
            published.value().metadata().attributes.find("framegrabber.captureSequence");
        assert(fixedSequence != nullptr && fixedSequence->integer == 42);

        // The incomplete packed transfer keeps its received bytes; only its derived image is padded.
        FixedTestSource packedSource(64U);
        for (std::size_t i = 0U; i < 9U; ++i) packedSource.data()[i] = static_cast<std::uint8_t>(0x30U + i);
        FramegrabberDetail::CaptureFrameDescriptor packedDesc;
        packedDesc.size = 10U;
        packedDesc.width = 4;
        packedDesc.height = 2;
        packedDesc.stride = 5;
        packedDesc.bitsPerPixel = 10;
        packedDesc.reportedPixelBits = 10;
        packedDesc.fgFormat = FG_GRAY10;
        packedDesc.pixelFormat = Framegrabber::PixelFormat::Mono10;
        packedDesc.frameSeq = 43U;
        GraphicsFrameBuilder packedBuilder(packedSource);
        const auto packedOutcome = buildFixedFrame(
            packedBuilder, packedDesc, packedSource.data(), packedSource.size(), 9U, nullptr, &reason);
        assert(packedOutcome == BuildOutcome::Built);
        const auto packedFrame = packedBuilder.publish();
        assert(packedFrame);
        const GraphicsImage& packedImg = packedFrame.value().firstImage()->payload;
        assert(packedImg.pixelFormat == GraphicsImagePixelFormat::Mono10);
        assert(packedImg.packing == GraphicsImagePacking::Packed && packedImg.stride == 5);
        assert(packedImg.pixels.data() != packedSource.data());
        assert(packedFrame.value().firstSourceComponent()->payload.partBytes[0].data() == packedSource.data());
        assert(packedFrame.value().firstSourceComponent()->payload.partBytes[0].size() == 9U);
        assert(packedImg.pixels[0] == 0x30U && packedImg.pixels[8] == 0x38U && packedImg.pixels[9] == 0U);

        // A row without room for its last pixel moves to ordinary frame memory.
        FixedTestSource fittedSource(64U);
        for (std::size_t i = 0U; i < 8U; ++i) fittedSource.data()[i] = static_cast<std::uint8_t>(0x40U + i);
        packedDesc.size = 8U;
        packedDesc.stride = 4;
        GraphicsFrameBuilder fittedBuilder(fittedSource);
        assert(buildFixedFrame(fittedBuilder, packedDesc, fittedSource.data(), fittedSource.size(), 8U, nullptr, &reason)
               == BuildOutcome::Built);
        const auto fittedFrame = fittedBuilder.publish();
        assert(fittedFrame);
        const GraphicsImage& fittedImg = fittedFrame.value().firstImage()->payload;
        assert(fittedImg.pixels.data() != fittedSource.data() && fittedImg.stride == 5);
        assert(fittedImg.pixels[3] == 0x43U && fittedImg.pixels[4] == 0U && fittedImg.pixels[5] == 0x44U);
    }
}
