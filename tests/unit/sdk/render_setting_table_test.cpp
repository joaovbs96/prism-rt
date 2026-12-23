// The render settings table (src/renderer/render_setting_table.h): every key is
// prism:<group>:<name> with a known group (the two keys Hydra and UsdRender
// define aside), keys are unique, and the entries are grouped in the order of
// the group list. An unknown prism: attribute has a message; the settings
// themselves and other namespaces have none. The everyday list is a short
// subset and the choices are well formed.

#include "renderer/render_setting_table.h"

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <set>
#include <string>
#include <string_view>

namespace {
int failures = 0;
void Check(bool condition, std::string const& message)
{
    if (condition) return;
    std::fprintf(stderr, "FAIL: %s\n", message.c_str());
    ++failures;
}
} // namespace

int main()
{
    using namespace prism::settings;
    std::set<std::string> seen;
    size_t previousGroup = 0;
    size_t groupCount[std::size(kGroups)] = {};
    for (Entry const& entry : kTable) {
        const std::string key = entry.key;
        Check(entry.group < std::size(kGroups), key + ": group index out of range");
        if (entry.group >= std::size(kGroups)) continue;
        Check(seen.insert(key).second, key + ": listed twice");
        Check(entry.group >= previousGroup, key + ": not in group order");
        previousGroup = entry.group;
        ++groupCount[entry.group];
        if (key == key::domeCameraVisibility || key == key::renderingColorSpace) {
            Check(key.find(':') == std::string::npos, key + ": Hydra's keys have no namespace");
        } else {
            const std::string prefix = std::string("prism:") + kGroups[entry.group].name + ":";
            Check(key.rfind(prefix, 0) == 0 && key.size() > prefix.size() &&
                      key.find(':', prefix.size()) == std::string::npos,
                  key + ": not " + prefix + "<name>");
        }
        Check(std::string_view(entry.label).size() > 0, key + ": no label");
        Check(Label(entry).rfind(std::string(kGroups[entry.group].title) + ": ", 0) == 0,
              key + ": label lacks its group's title");
    }
    for (size_t g = 0; g < std::size(kGroups); ++g)
        Check(groupCount[g] > 0, std::string(kGroups[g].name) + ": no settings");

    // The everyday settings (the descriptors hosts show in their own, often
    // unscrolled, settings UIs) are a short subset of the table; the rest stay
    // reachable through the full list. Choices are comma-separated names.
    size_t everyday = 0;
    for (Entry const& entry : kTable) {
        if (entry.list == List::everyday) ++everyday;
        if (!entry.choices) continue;
        const std::string choices = entry.choices;
        std::set<std::string> names;
        size_t begin = 0;
        while (begin <= choices.size()) {
            const size_t comma = std::min(choices.find(',', begin), choices.size());
            const std::string name = choices.substr(begin, comma - begin);
            Check(!name.empty() && name.find(' ') == std::string::npos,
                  std::string(entry.key) + ": malformed choices '" + choices + "'");
            Check(names.insert(name).second, std::string(entry.key) + ": choice listed twice");
            begin = comma + 1;
        }
        Check(names.size() >= 2, std::string(entry.key) + ": fewer than two choices");
    }
    Check(everyday >= 10 && everyday <= 32, "everyday list size " + std::to_string(everyday) + " not in 10..32");
    Check(everyday < kTableSize, "every setting is everyday");
    for (const char* name : {key::samples, key::deviceType, key::denoiseEnabled, key::materialxRepairs, key::colorView})
        Check(Find(name) && Find(name)->list == List::everyday, std::string(name) + ": not everyday");

    // Keys the code names that are not in the table: set by hosts, never listed.
    Check(!Find(key::usdviewSelection) && !Find(key::aovColorSpace) && !Find(key::settingDescriptors) &&
          !Find(key::imageRevision), "runtime keys are not listed");
    Check(UnknownSettingMessage(key::settingDescriptors).empty(), "the descriptor query is reported as unknown");
    Check(UnknownSettingMessage(key::imageRevision).empty(), "the image revision is reported as unknown");
    Check(std::string_view(key::usdviewSelection).rfind("prism:selection:", 0) == 0, "usdviewSelection: wrong namespace");
    Check(std::string_view(key::aovColorSpace).rfind("prism:color:", 0) == 0, "aovColorSpace: wrong namespace");

    for (Entry const& entry : kTable)
        Check(UnknownSettingMessage(entry.key).empty(), std::string(entry.key) + ": reported as unknown");
    Check(UnknownSettingMessage(key::usdviewSelection).empty(), "a host key is reported as unknown");
    Check(UnknownSettingMessage("renderingColorSpace").empty(), "other namespaces are not reported");
    Check(UnknownSettingMessage("output:exrMultiPart").empty(), "other namespaces are not reported");
    for (const char* old : {"prism:maxDepth", "prism:colorManagement:workingSpace", "prism:cache:enabled",
                            "prism:sampling:maxDepth", "prism:device:device", "prism:sampling:timeLimit",
                            "prism:nonsense"}) {
        const std::string message = UnknownSettingMessage(old);
        Check(message.find(old) != std::string::npos && message.find("unknown render setting") == 0,
              std::string(old) + ": not reported by name");
    }
    if (failures == 0) std::puts("render setting table: ok");
    return failures == 0 ? 0 : 1;
}
