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
    /** Absent when the camera did not report it or when it may not be the same for every frame. */
    std::optional<double> exposureTimeUs;
    /** Camera feature writes before the exposure was read. */
    std::uint64_t cameraWritesWhenRead = 0;
};

/**
 * @brief Whether ExposureTime is the exposure of every frame: the camera times it by itself and
 * does not change it on its own.
 *
 * A camera without one of the two features does not do what the feature would allow. A feature
 * that the camera has but did not tell leaves the answer open, which is a no. A camera lacks a
 * feature for certain only when its description names it nowhere, however the description is
 * written; the description has to name ExposureTime, or it is not one that can be searched.
 *
 * @param mode ExposureMode, absent when it could not be read.
 * @param automatic ExposureAuto, absent when it could not be read.
 * @param featureXml The GenICam description of the camera; empty when it is not known.
 */
[[nodiscard]] inline bool exposureIsFixed(const std::optional<std::string>& mode,
                                          const std::optional<std::string>& automatic,
                                          const std::string& featureXml)
{
    const auto isOrLacks = [&featureXml](const std::optional<std::string>& value, const char* fixed,
                                         const char* feature)
    {
        if (value) return *value == fixed;
        return featureXml.find("ExposureTime") != std::string::npos
            && featureXml.find(feature) == std::string::npos;
    };
    return isOrLacks(mode, "Timed", "ExposureMode") && isOrLacks(automatic, "Off", "ExposureAuto");
}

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
