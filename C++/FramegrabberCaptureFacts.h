#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace FramegrabberDetail
{
/**
 * @brief Facts about the camera of one DMA, read once before its capture starts.
 *
 * The identity cannot change during a capture. The exposure can, when someone writes a camera
 * feature; Framegrabber then leaves it out of the following frames.
 */
struct CaptureCameraFacts
{
    std::string vendor;
    std::string model;
    std::string serialNumber;
    /** Absent when the camera did not report it or does not control the exposure by itself. */
    std::optional<double> exposureTimeUs;
    /** Camera feature writes before the exposure was read. */
    std::uint64_t cameraWritesWhenRead = 0;
};

/**
 * @brief Same-transfer capture facts sampled from one DMA image buffer.
 *
 * An optional fact is absent when the SDK did not return it for that transfer; a present
 * zero is a valid value rather than missing. The DMA source index and capture sequence
 * stay on the surrounding capture descriptor and are not duplicated here.
 */
struct CaptureFrameFacts
{
    std::optional<std::uint64_t> frameId;
    std::optional<std::uint64_t> timestampTicks;
    std::optional<std::uint64_t> imageTag;
    /** Read once before the capture starts; it is a constant of the board. */
    std::optional<std::uint64_t> timestampFrequency;
};
} // namespace FramegrabberDetail
