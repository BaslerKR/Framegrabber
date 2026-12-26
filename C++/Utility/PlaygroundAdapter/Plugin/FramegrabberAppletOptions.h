#pragma once

/**
 * @file FramegrabberAppletOptions.h
 * @brief The applet choices the plugin offers for one board's catalog.
 *
 * The catalog itself ends at the SDK applet iterator's count (see
 * `FramegrabberSystem::getLoadableApplets`), so this list has no count limit of its own.
 * Every choice must also resolve back to its applet through the catalog lookup in
 * `FramegrabberAppletCatalog.h`, which matches case-insensitively on path, name, file and
 * file stem: a name is offered only when it resolves to exactly this applet, and every
 * other applet is offered by its exact path.
 */

#include "FramegrabberAppletCatalog.h"
#include "FramegrabberSystem.h"

#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace FramegrabberAppletOptions
{

/**
 * @brief Maps every catalog entry to the option that resolves to it, in catalog order.
 *
 * An alias index over the lowercased path, name, file and file stem of every entry records
 * the one path each alias resolves to (several aliases of one entry count once). An entry
 * offers its name when that name's alias is unambiguous, else its exact path; entries
 * without a path cannot be loaded by a catalog reference and are skipped, as are empty and
 * exactly duplicated options. Building the index is linear in the catalog size.
 */
[[nodiscard]] inline std::vector<std::string> appletOptions(
    const std::vector<FramegrabberSystem::AppletInfo>& catalog)
{
    struct AliasOwner
    {
        std::string path;
        bool ambiguous = false;
    };
    std::unordered_map<std::string, AliasOwner> aliasOwners;
    aliasOwners.reserve(catalog.size() * 2U);
    for (const auto& applet : catalog)
    {
        const std::filesystem::path file(applet.file);
        const std::string aliases[] = {
            FramegrabberDetail::lowercaseCatalogText(applet.path),
            FramegrabberDetail::lowercaseCatalogText(applet.name),
            FramegrabberDetail::lowercaseCatalogText(file.string()),
            FramegrabberDetail::lowercaseCatalogText(file.stem().string()),
        };
        std::vector<std::string> distinctAliases;
        for (const std::string& alias : aliases)
        {
            if (alias.empty()) continue;
            bool seen = false;
            for (const std::string& distinct : distinctAliases)
            {
                if (distinct == alias)
                {
                    seen = true;
                    break;
                }
            }
            if (!seen) distinctAliases.push_back(alias);
        }
        for (const std::string& alias : distinctAliases)
        {
            const auto inserted = aliasOwners.try_emplace(alias, AliasOwner{applet.path, false});
            if (!inserted.second && inserted.first->second.path != applet.path)
                inserted.first->second.ambiguous = true;
        }
    }

    std::vector<std::string> options;
    options.reserve(catalog.size());
    std::unordered_set<std::string> offered;
    offered.reserve(catalog.size());
    for (const auto& applet : catalog)
    {
        if (applet.path.empty()) continue;
        std::string option = applet.path;
        if (!applet.name.empty())
        {
            const auto owner = aliasOwners.find(FramegrabberDetail::lowercaseCatalogText(applet.name));
            if (owner != aliasOwners.end() && !owner->second.ambiguous)
                option = applet.name;
        }
        if (offered.insert(option).second)
            options.push_back(std::move(option));
    }
    return options;
}

} // namespace FramegrabberAppletOptions
