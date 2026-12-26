#include "FramegrabberAppletOptions.h"

#include <algorithm>
#include <cassert>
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
    entry.file = file.empty() ? entry.path : std::move(file);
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

} // namespace

int main()
{
    std::vector<AppletInfo> catalog;
    // More unique applets than any prompt-sized prefix: every one must be offered.
    for (int index = 0; index < 100; ++index)
    {
        catalog.push_back(applet("Applet" + std::to_string(index),
                                 "/sdk/dll/Applet" + std::to_string(index) + ".hap"));
    }
    // A duplicated name is not offered; each exact path is, so both stay loadable.
    catalog.push_back(applet("Dup", "/sdk/dll/a/Dup.hap"));
    catalog.push_back(applet("Dup", "/sdk/dll/b/Dup.hap"));
    // No name and no path: the file is the only reference left.
    catalog.push_back(applet("", "", "OnlyFile.hap"));
    // The same path twice offers once, and an entry with nothing to offer is dropped.
    catalog.push_back(applet("", "/sdk/dll/Same.hap"));
    catalog.push_back(applet("", "/sdk/dll/Same.hap"));
    catalog.push_back(applet("", ""));

    const std::vector<std::string> options = FramegrabberAppletOptions::appletOptions(catalog);

    assert(options.size() == 104U);
    assert(options[0] == "Applet0");
    assert(options[64] == "Applet64");
    assert(options[99] == "Applet99");
    assert(!offers(options, "Dup"));
    assert(offers(options, "/sdk/dll/a/Dup.hap"));
    assert(offers(options, "/sdk/dll/b/Dup.hap"));
    assert(offers(options, "OnlyFile.hap"));
    assert(occurrences(options, "/sdk/dll/Same.hap") == 1U);
    assert(occurrences(options, "") == 0U);

    assert(FramegrabberAppletOptions::appletOptions({}).empty());
}
