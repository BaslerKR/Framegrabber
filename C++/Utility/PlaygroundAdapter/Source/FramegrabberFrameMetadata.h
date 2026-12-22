#pragma once

/**
 * @file FramegrabberFrameMetadata.h
 * @brief Framegrabber capture-time metadata fields and package-scoped frame field dictionary.
 */

#include "DeviceRuntime/Contract/DeviceFrameFieldDictionary.h"
#include "DeviceRuntime/Contract/DeviceFrameMetadata.h"
#include "FramegrabberCaptureFacts.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

/** @brief Revision of the immutable Framegrabber package-scoped field dictionary. */
inline constexpr std::uint32_t framegrabberFrameFieldDictionaryRevision = 2U;
/** @brief Verified Playground plugin package id scoping the Framegrabber vendor fields. */
inline constexpr std::string_view framegrabberFrameFieldPackageId = "framegrabber";
/** @brief Vendor field id for the raw SDK DMA image tag of the published frame. */
inline constexpr std::uint16_t framegrabberFrameFieldImageTag =
    deviceFrameFieldVendorIdFirst;
/** @brief Vendor field id for the high-resolution timestamp frequency in Hz. */
inline constexpr std::uint16_t framegrabberFrameFieldTimestampFrequency =
    deviceFrameFieldVendorIdFirst + 1U;
/** @brief Vendor field id for the existing per-capture sequence assigned by the adapter. */
inline constexpr std::uint16_t framegrabberFrameFieldCaptureSequence =
    deviceFrameFieldVendorIdFirst + 2U;
inline constexpr std::string_view framegrabberFrameFieldImageTagName =
    "framegrabber.imageTag";
inline constexpr std::string_view framegrabberFrameFieldTimestampFrequencyName =
    "framegrabber.timestampFrequency";
inline constexpr std::string_view framegrabberFrameFieldCaptureSequenceName =
    "framegrabber.captureSequence";

/**
 * @brief Returns the immutable Framegrabber frame field dictionary.
 * @details Standard revision-1 fields keep their fixed semantics. The package-scoped
 *          vendor fields keep the raw DMA image tag, the timestamp frequency and the
 *          existing capture sequence distinct from the standard frame identity and
 *          timestamp ticks.
 */
inline DeviceFrameFieldDictionary framegrabberFrameFieldDictionary()
{
    static const DeviceFrameFieldDictionary dictionary = [] {
        DeviceFrameFieldDictionaryBuilder builder(
            framegrabberFrameFieldDictionaryRevision,
            std::string(framegrabberFrameFieldPackageId));
        DeviceFrameFieldDescriptor frameId;
        frameId.id = deviceFrameFieldCaptureFrameId;
        frameId.type = DeviceFrameFieldType::UInt64;
        frameId.name = std::string(deviceFrameFieldCaptureFrameName);
        if (!builder.addField(std::move(frameId))) return DeviceFrameFieldDictionary{};
        DeviceFrameFieldDescriptor timestamp;
        timestamp.id = deviceFrameFieldCaptureTimestampTicks;
        timestamp.type = DeviceFrameFieldType::UInt64;
        timestamp.name = std::string(deviceFrameFieldCaptureTimestampTicksName);
        timestamp.unit = "tick";
        if (!builder.addField(std::move(timestamp))) return DeviceFrameFieldDictionary{};
        DeviceFrameFieldDescriptor imageTag;
        imageTag.id = framegrabberFrameFieldImageTag;
        imageTag.type = DeviceFrameFieldType::UInt64;
        imageTag.name = std::string(framegrabberFrameFieldImageTagName);
        if (!builder.addField(std::move(imageTag))) return DeviceFrameFieldDictionary{};
        DeviceFrameFieldDescriptor timestampFrequency;
        timestampFrequency.id = framegrabberFrameFieldTimestampFrequency;
        timestampFrequency.type = DeviceFrameFieldType::UInt64;
        timestampFrequency.name = std::string(framegrabberFrameFieldTimestampFrequencyName);
        timestampFrequency.unit = "Hz";
        if (!builder.addField(std::move(timestampFrequency))) {
            return DeviceFrameFieldDictionary{};
        }
        DeviceFrameFieldDescriptor captureSequence;
        captureSequence.id = framegrabberFrameFieldCaptureSequence;
        captureSequence.type = DeviceFrameFieldType::UInt64;
        captureSequence.name = std::string(framegrabberFrameFieldCaptureSequenceName);
        if (!builder.addField(std::move(captureSequence))) {
            return DeviceFrameFieldDictionary{};
        }
        DeviceFrameFieldDictionary result;
        if (!builder.build(&result)) return DeviceFrameFieldDictionary{};
        return result;
    }();
    return dictionary;
}

/**
 * @brief Builds one checked immutable metadata block from same-transfer capture facts.
 * @details Absent optional facts are omitted and a present zero is encoded as zero. The
 *          existing capture sequence is always recorded, including zero. The dictionary
 *          must be the matching snapshot returned by framegrabberFrameFieldDictionary();
 *          output stays unchanged on failure.
 */
inline bool framegrabberBuildFrameMetadata(
    const FramegrabberDetail::CaptureFrameFacts& facts,
    const std::uint64_t captureSequence,
    const DeviceFrameFieldDictionary& dictionary,
    DeviceFrameMetadata* metadata,
    std::string* error = nullptr)
{
    if (!metadata) {
        if (error) *error = "A metadata output is required.";
        return false;
    }
    if (dictionary.revision() == 0U) {
        if (error) *error = "The Framegrabber frame field dictionary is unavailable.";
        return false;
    }
    DeviceFrameMetadataBuilder builder(dictionary);
    bool added = true;
    if (facts.frameId) {
        added = builder.addUInt64(deviceFrameFieldCaptureFrameId, *facts.frameId, false, error);
    }
    if (added && facts.timestampTicks) {
        added = builder.addUInt64(
            deviceFrameFieldCaptureTimestampTicks, *facts.timestampTicks, false, error);
    }
    if (added && facts.imageTag) {
        added = builder.addUInt64(framegrabberFrameFieldImageTag, *facts.imageTag, false, error);
    }
    if (added && facts.timestampFrequency) {
        added = builder.addUInt64(
            framegrabberFrameFieldTimestampFrequency, *facts.timestampFrequency, false, error);
    }
    if (added) {
        added = builder.addUInt64(
            framegrabberFrameFieldCaptureSequence, captureSequence, false, error);
    }
    DeviceFrameMetadata built;
    if (!added || !builder.build(&built, error)) return false;
    *metadata = std::move(built);
    return true;
}
