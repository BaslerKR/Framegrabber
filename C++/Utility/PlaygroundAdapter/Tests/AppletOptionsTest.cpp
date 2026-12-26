#include "FramegrabberAppletOptions.h"
#include "FramegrabberAppletCatalog.h"

#include <algorithm>
#include <cassert>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace
{

using AppletInfo = FramegrabberSystem::AppletInfo;

AppletInfo applet(std::string name, std::string path, std::string file = {})
{
    AppletInfo entry;
    entry.name = std::move(name);
    entry.path = std::move(path);
    entry.file = !file.empty() ? std::move(file)
                                : std::filesystem::path(entry.path).filename().string();
    return entry;
}

bool offers(const std::vector<std::string>& options, const std::string& option)
{
    return std::find(options.begin(), options.end(), option) != options.end();
}

std::size_t occurrences(const std::vector<std::string>& options, const std::string& option)
{
    return static_cast<std::size_t>(std::count(options.begin(), options.end(), option));
}

/**
 * Every generated choice must resolve through the actual catalog lookup to one catalog
 * path, and every catalog path must be reached by exactly one choice.
 */
void assertRoundTrips(const std::vector<AppletInfo>& catalog,
                      const std::vector<std::string>& options)
{
    std::map<std::string, std::size_t> reachesByPath;
    for (const std::string& option : options)
    {
        const std::string resolved =
            FramegrabberDetail::resolveAppletFromCatalog(catalog, option);
        assert(!resolved.empty());
        bool cataloged = false;
        for (const AppletInfo& entry : catalog)
        {
            if (entry.path == resolved) cataloged = true;
        }
        assert(cataloged);
        ++reachesByPath[resolved];
    }
    for (const AppletInfo& entry : catalog)
    {
        if (!entry.path.empty()) assert(reachesByPath[entry.path] == 1U);
    }
}

} // namespace

int main()
{
    {
        // More unique applets than any prompt-sized prefix: every one is offered, and the
        // case-insensitive lookup resolves each name (in any case) to its own applet.
        std::vector<AppletInfo> catalog;
        for (int index = 0; index < 100; ++index)
        {
            catalog.push_back(applet("Applet" + std::to_string(index),
                                     "/sdk/dll/Applet" + std::to_string(index) + ".hap"));
        }
        // A duplicated name is not offered; each exact path is, so both stay loadable.
        catalog.push_back(applet("Dup", "/sdk/dll/a/Dup.hap"));
        catalog.push_back(applet("Dup", "/sdk/dll/b/Dup.hap"));
        // No path: no catalog reference resolves to a loadable applet, so nothing is offered.
        catalog.push_back(applet("", "", "OnlyFile.hap"));
        catalog.push_back(applet("NoPath", "", "NoPath.hap"));
        // The same path twice offers once, and an entry with nothing to offer is dropped.
        catalog.push_back(applet("", "/sdk/dll/Same.hap"));
        catalog.push_back(applet("", "/sdk/dll/Same.hap"));
        catalog.push_back(applet("", ""));

        const std::vector<std::string> options = FramegrabberAppletOptions::appletOptions(catalog);

        assert(options.size() == 103U);
        assert(options[0] == "Applet0");
        assert(options[64] == "Applet64");
        assert(options[99] == "Applet99");
        assert(!offers(options, "Dup"));
        assert(offers(options, "/sdk/dll/a/Dup.hap"));
        assert(offers(options, "/sdk/dll/b/Dup.hap"));
        assert(!offers(options, "OnlyFile.hap"));
        assert(!offers(options, "NoPath"));
        assert(occurrences(options, "/sdk/dll/Same.hap") == 1U);
        assert(occurrences(options, "") == 0U);
        assert(FramegrabberDetail::resolveAppletFromCatalog(catalog, "applet0")
               == "/sdk/dll/Applet0.hap");
        assert(FramegrabberDetail::resolveAppletFromCatalog(catalog, "DUP").empty());
        assertRoundTrips(catalog, options);
    }

    {
        // Names that differ only in case are one alias to the lookup, so neither name is
        // offered; each applet is offered by its exact path.
        const std::vector<AppletInfo> catalog = {
            applet("Scan", "/sdk/a/Scan.hap"),
            applet("scan", "/sdk/b/scan.hap"),
        };
        assert(FramegrabberDetail::resolveAppletFromCatalog(catalog, "SCAN").empty());
        const std::vector<std::string> options = FramegrabberAppletOptions::appletOptions(catalog);
        assert(!offers(options, "Scan"));
        assert(!offers(options, "scan"));
        assert(offers(options, "/sdk/a/Scan.hap"));
        assert(offers(options, "/sdk/b/scan.hap"));
        assertRoundTrips(catalog, options);
    }

    {
        // A name that another applet's file stem (or file) already answers to is ambiguous
        // to the lookup, so its owner is offered by path while the other keeps its name.
        const std::vector<AppletInfo> catalog = {
            applet("Gamma", "/sdk/a/Alpha.hap"),
            applet("Beta", "/sdk/b/Gamma.hap"),
            applet("Delta.hap", "/sdk/c/Other.hap"),
            applet("Epsilon", "/sdk/d/Delta.hap"),
        };
        assert(FramegrabberDetail::resolveAppletFromCatalog(catalog, "gamma").empty());
        const std::vector<std::string> options = FramegrabberAppletOptions::appletOptions(catalog);
        assert(!offers(options, "Gamma"));
        assert(offers(options, "/sdk/a/Alpha.hap"));
        assert(offers(options, "Beta"));
        assert(!offers(options, "Delta.hap"));
        assert(offers(options, "/sdk/c/Other.hap"));
        assert(offers(options, "Epsilon"));
        assertRoundTrips(catalog, options);
    }

    {
        // Aliases that all belong to one entry (its name, file and stem agreeing) still
        // resolve to that entry alone, so the name stays offered.
        const std::vector<AppletInfo> catalog = {
            applet("Solo", "/sdk/e/Solo.hap"),
            applet("Mono.hap", "/sdk/f/Mono.hap"),
        };
        const std::vector<std::string> options = FramegrabberAppletOptions::appletOptions(catalog);
        assert(offers(options, "Solo"));
        assert(offers(options, "Mono.hap"));
        assertRoundTrips(catalog, options);
    }

    {
        // Conflicts beyond the 64th entry resolve to paths too; nothing is truncated.
        std::vector<AppletInfo> catalog;
        for (int index = 0; index < 70; ++index)
        {
            catalog.push_back(applet("Applet" + std::to_string(index),
                                     "/sdk/dll/Applet" + std::to_string(index) + ".hap"));
        }
        catalog.push_back(applet("Scan", "/sdk/a/Scan.hap"));
        catalog.push_back(applet("scan", "/sdk/b/scan.hap"));
        const std::vector<std::string> options = FramegrabberAppletOptions::appletOptions(catalog);
        assert(options.size() == 72U);
        assert(offers(options, "/sdk/a/Scan.hap"));
        assert(offers(options, "/sdk/b/scan.hap"));
        assertRoundTrips(catalog, options);
    }

    assert(FramegrabberAppletOptions::appletOptions({}).empty());
}
