#pragma once

/**
 * @file FramegrabberCameraXml.h
 * @brief Declarations read from one camera's GenICam feature XML.
 *
 * The plugin reads the feature tree the vendor SDK returns as XML text.
 * Parsing keeps only what declarations need: category paths, display text,
 * access mode, visibility, the pIsImplemented/pIsLocked/pIsAvailable gates
 * and enumeration entries.
 */

#include <string>
#include <vector>

namespace FramegrabberCameraXml
{

/** One flattened camera feature declaration copied from the SDK feature XML. */
struct Declaration
{
    std::string name;
    std::string tag;
    std::string displayName;
    std::string description;
    std::string unit;
    std::string accessMode;
    /** GenICam visibility text as declared in the XML (for example "Guru"); empty for the default. */
    std::string visibility;
    std::string implementedFeature;
    std::string lockedFeature;
    std::string availableFeature;
    std::vector<std::string> categoryPath;
    std::vector<std::string> enumEntries;
};

/**
 * @brief Parses GenICam feature XML into declarations in tree order.
 * @return The declarations reachable from the Root category (or from every
 *         top-level category when there is none); empty for empty or invalid XML.
 */
[[nodiscard]] std::vector<Declaration> parseDeclarations(const std::string& xml);

} // namespace FramegrabberCameraXml
