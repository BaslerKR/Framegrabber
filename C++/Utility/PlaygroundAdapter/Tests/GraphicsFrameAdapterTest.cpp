#include "FramegrabberGraphicsFrameAdapter.h"
#include "FramegrabberImageLayout.h"

#include <cassert>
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
    FramegrabberDetail::CaptureCopyPlan lastPlan;

private:
    std::vector<std::uint8_t> _source;
    bool _rejectOverwrite = false;
};

using BuildOutcome = FramegrabberGraphicsFrameAdapter::FrameBuildOutcome;

struct Built
{
    BuildOutcome outcome = BuildOutcome::CopyDropped;
    std::optional<GraphicsFrame> frame;
    std::string failure;
    int copyAttempts = 0;
    FramegrabberDetail::CaptureCopyPlan plan{};
    std::size_t anomalies = 0;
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
    result.plan = gate.lastPlan;
    result.anomalies = gate.anomalies.count + gate.anomalies.overflow;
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
    descriptor.width = width;
    descriptor.height = height;
    descriptor.stride = stride;
    descriptor.bitsPerPixel = 8;
    descriptor.pixelFormat = Framegrabber::PixelFormat::Mono8;
    descriptor.frameSeq = 9U;
    return descriptor;
}

} // namespace

int main()
{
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
        descriptor.fgFormat = 77;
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
        assert(built.plan.destinationStride == 2U && built.plan.rows == 2U && built.plan.sourceStride == 2U);
        assert(built.frame.has_value() && built.frame->isValid());
        const GraphicsImageResource* const resource = built.frame->firstImage();
        assert(resource != nullptr);
        const GraphicsImage& image = resource->payload;
        assert(image.isValid());
        assert(image.pixelFormat == GraphicsImagePixelFormat::Mono8);
        assert(image.width == 2 && image.height == 2 && image.stride == 2);
        assert(image.bitsPerPixel == 8 && image.sourceFormat == 77);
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
        // A zero stride falls back to the raw bytes as Mono8 rows.
        const Built built = build(mono8Descriptor(4U, 2, 2, 0), {1U, 2U, 3U, 4U});
        assert(built.outcome == BuildOutcome::Built);
        const GraphicsImage& image = built.frame->firstImage()->payload;
        assert(image.pixelFormat == GraphicsImagePixelFormat::Mono8);
        assert(image.width == 4 && image.height == 1);
        assert(image.data()[3] == 4U);
    }

    {
        // An unknown SDK format maps to the nearest layout by bit depth.
        auto descriptor = mono8Descriptor(4U, 2, 2, 2);
        descriptor.pixelFormat = Framegrabber::PixelFormat::Unknown;
        const Built built = build(std::move(descriptor), {1U, 2U, 3U, 4U});
        assert(built.outcome == BuildOutcome::Built);
        const GraphicsImage& image = built.frame->firstImage()->payload;
        assert(image.pixelFormat == GraphicsImagePixelFormat::Mono8);
        assert(image.width == 2 && image.height == 2);
    }

    {
        // An odd YCbCr 4:2:2 width loses its last column.
        FramegrabberDetail::CaptureFrameDescriptor descriptor;
        descriptor.size = 4U;
        descriptor.width = 3;
        descriptor.height = 1;
        descriptor.stride = 4;
        descriptor.bitsPerPixel = 16;
        descriptor.pixelFormat = Framegrabber::PixelFormat::YCbCr422_8;
        descriptor.frameSeq = 3U;
        const Built built = build(descriptor, {1U, 2U, 3U, 4U});
        assert(built.outcome == BuildOutcome::Built);
        const GraphicsImage& image = built.frame->firstImage()->payload;
        assert(image.width == 2);
        assert(image.pixelFormat == GraphicsImagePixelFormat::YCbCr422_8);
    }

    {
        // A source stride below the format row size is padded row by row.
        FramegrabberDetail::CaptureFrameDescriptor descriptor;
        descriptor.size = 4U;
        descriptor.width = 2;
        descriptor.height = 2;
        descriptor.stride = 2;
        descriptor.bitsPerPixel = 16;
        descriptor.pixelFormat = Framegrabber::PixelFormat::Mono16;
        descriptor.frameSeq = 4U;
        const Built built = build(descriptor, {1U, 2U, 3U, 4U});
        assert(built.outcome == BuildOutcome::Built);
        assert(built.plan.sourceStride == 2U && built.plan.destinationStride == 4U);
        const GraphicsImage& image = built.frame->firstImage()->payload;
        assert(image.stride == 4 && image.pixels.size() == 8U);
        assert(image.data()[0] == 1U && image.data()[1] == 2U && image.data()[2] == 0U && image.data()[3] == 0U);
        assert(image.data()[4] == 3U && image.data()[5] == 4U && image.data()[6] == 0U);
    }

    {
        // Padded DMA rows become tightly packed rows of the minimum row size.
        const Built built = build(mono8Descriptor(8U, 2, 2, 4), {1U, 2U, 9U, 9U, 5U, 6U, 9U, 9U});
        assert(built.outcome == BuildOutcome::Built);
        assert(built.plan.sourceStride == 4U && built.plan.destinationStride == 2U);
        const GraphicsImage& image = built.frame->firstImage()->payload;
        assert(image.stride == 2 && image.pixels.size() == 4U);
        assert(image.data()[0] == 1U && image.data()[1] == 2U && image.data()[2] == 5U && image.data()[3] == 6U);
    }

    {
        // A copy the gate rejects (the DMA buffer was overwritten) builds no frame.
        const Built built = build(mono8Descriptor(4U, 2, 2, 2), {1U, 2U, 3U, 4U}, true);
        assert(built.outcome == BuildOutcome::CopyDropped);
        assert(built.copyAttempts == 1);
        assert(!built.frame.has_value());
    }

    {
        // Fixed-buffer eligibility and zero-copy placement, including 12-bit samples in 16-bit words and short-payload tail clearing.
        using FramegrabberGraphicsFrameAdapter::buildFixedFrame;
        using FramegrabberGraphicsFrameAdapter::supportsDirectFixedBuffer;

        assert(supportsDirectFixedBuffer(Framegrabber::PixelFormat::Mono8, 64, 64));
        assert(supportsDirectFixedBuffer(Framegrabber::PixelFormat::Mono16, 64, 64));
        assert(supportsDirectFixedBuffer(Framegrabber::PixelFormat::RGB24, 64, 64));
        assert(supportsDirectFixedBuffer(Framegrabber::PixelFormat::YCbCr422_8, 64, 64));
        assert(!supportsDirectFixedBuffer(Framegrabber::PixelFormat::YCbCr422_8, 63, 64));
        // Every format with pixels is shown as the board writes it.
        for (int value = 0; value <= static_cast<int>(Framegrabber::PixelFormat::Jpeg); ++value)
        {
            const auto format = static_cast<Framegrabber::PixelFormat>(value);
            const bool pixels = format != Framegrabber::PixelFormat::Unknown
                && format != Framegrabber::PixelFormat::Raw && format != Framegrabber::PixelFormat::Jpeg;
            assert(supportsDirectFixedBuffer(format, 64, 64) == pixels);
        }
        assert(!supportsDirectFixedBuffer(Framegrabber::PixelFormat::Unknown, 64, 64));
        assert(!supportsDirectFixedBuffer(Framegrabber::PixelFormat::Raw, 64, 64));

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
        desc.fgFormat = 16;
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
        assert(image.pixels.data() == reserved); // Zero-copy: exact buffer pointer.
        assert(image.pixels[0] == 0x11U && image.pixels[5] == 0x04U);
        assert(image.pixels[6] == 0x00U && image.pixels[7] == 0x00U); // Short-payload tail cleared!
        // The fixed path fills the same image fields and capture metadata as the copied path.
        assert(image.bitsPerPixel == 12 && image.sourceFormat == 16 && image.frameSequence == 42U);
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

        // Samples of 10 bits stay in the buffer as well; bytes that the board did not write are cleared.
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
        FixedTestSource packedSource(64U);
        for (std::size_t i = 0U; i < 9U; ++i) packedSource.data()[i] = static_cast<std::uint8_t>(0x30U + i);
        FramegrabberDetail::CaptureFrameDescriptor packedDesc;
        packedDesc.size = 10U;
        packedDesc.width = 4;
        packedDesc.height = 2;
        packedDesc.stride = 5;
        packedDesc.bitsPerPixel = 10;
        packedDesc.fgFormat = 10;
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
        assert(packedImg.pixels.data() == packedSource.data());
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
