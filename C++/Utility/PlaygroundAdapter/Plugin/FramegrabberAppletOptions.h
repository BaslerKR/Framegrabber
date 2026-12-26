#pragma once

/**
 * @file FramegrabberAppletOptions.h
 * @brief The applet choices the plugin offers for one board's catalog.
 *
 * The catalog itself ends at the SDK applet iterator's count (see
 * `FramegrabberSystem::getLoadableApplets`), so this list has no count limit of its own:
 * every catalog entry contributes one option, a unique applet name or else its exact path.
 */

#include "FramegrabberSystem.h"

#include <map>
#include <string>
#include <unordered_set>
#include <vector>

namespace FramegrabberAppletOptions
{

/**
 * @brief Maps every catalog entry to the option that loads it, in catalog order.
 *
 * A name offered by exactly one entry is used as-is; a duplicated name falls back to the
 * exact catalog path so every option still loads a distinct applet. Entries without a name
 * use their path, else their file. Empty results and exact duplicates are dropped.
 */
[[nodiscard]] inline std::vector<std::string> appletOptions(
    const std::vector<FramegrabberSystem::AppletInfo>& catalog)
{
    std::map<std::string, std::size_t> nameCounts;
    for (const auto& applet : catalog)
    {
        if (!applet.name.empty()) ++nameCounts[applet.name];
    }

    std::vector<std::string> options;
    options.reserve(catalog.size());
    std::unordered_set<std::string> offered;
    offered.reserve(catalog.size());
    for (const auto& applet : catalog)
    {
        std::string option;
        if (!applet.name.empty() && nameCounts[applet.name] == 1U)
            option = applet.name;
        else
            option = applet.path.empty() ? applet.file : applet.path;
        if (!option.empty() && offered.insert(option).second)
            options.push_back(std::move(option));
    }
    return options;
}

} // namespace FramegrabberAppletOptions
