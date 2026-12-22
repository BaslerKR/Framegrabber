#pragma once

#include <cstdint>
#include <optional>

namespace FramegrabberDetail
{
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
    std::optional<std::uint64_t> timestampFrequency;
};
} // namespace FramegrabberDetail
