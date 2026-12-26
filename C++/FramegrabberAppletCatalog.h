#pragma once

/**
 * @file FramegrabberAppletCatalog.h
 * @brief The case-insensitive catalog lookup shared by applet resolution and option lists.
 *
 * `Framegrabber::findCatalogApplet` resolves a reference against a cached catalog, and the
 * plugin builds its applet choices from the same catalog. Both must agree on what a
 * reference matches, or a generated choice can fail to resolve (or resolve to another
 * applet). The rules live here once: a reference matches an entry when its lowercased form
 * equals the lowercased path, name, file or file stem of the entry, and it resolves only
 * when every matching entry names the same path.
 */

#include "FramegrabberSystem.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace FramegrabberDetail
{

/** Lowercases ASCII letters; every other byte is kept, as the catalog lookup has always done. */
[[nodiscard]] inline std::string lowercaseCatalogText(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](const unsigned char character)
    {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

/** True when @p applet matches the already lowercased @p normalizedReference. */
[[nodiscard]] inline bool appletMatchesCatalogReference(
    const FramegrabberSystem::AppletInfo& applet, const std::string& normalizedReference)
{
    const std::filesystem::path file(applet.file);
    return lowercaseCatalogText(applet.path) == normalizedReference
        || lowercaseCatalogText(applet.name) == normalizedReference
        || lowercaseCatalogText(file.string()) == normalizedReference
        || lowercaseCatalogText(file.stem().string()) == normalizedReference;
}

/**
 * @brief Resolves @p reference against @p catalog to the one path it names.
 * @return The matching applet path, or empty when nothing matches or the matches disagree
 *         on the path (duplicate names must be loaded by full path, as documented for Fg_Init).
 */
[[nodiscard]] inline std::string resolveAppletFromCatalog(
    const std::vector<FramegrabberSystem::AppletInfo>& catalog, const std::string& reference)
{
    if (reference.empty()) return {};
    const std::string normalizedReference = lowercaseCatalogText(reference);
    std::optional<std::string> resolvedPath;
    for (const auto& applet : catalog)
    {
        if (!appletMatchesCatalogReference(applet, normalizedReference)) continue;
        if (!resolvedPath)
        {
            resolvedPath = applet.path;
        }
        else if (*resolvedPath != applet.path)
        {
            return {};
        }
    }
    return resolvedPath.value_or(std::string{});
}

} // namespace FramegrabberDetail
