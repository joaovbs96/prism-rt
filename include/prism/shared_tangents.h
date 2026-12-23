#pragma once

// prism:geometry:sharedTangents (docs/hydra_settings.md): whether mesh conversion merges corners
// before it derives tangents (the default is Auto). Off: per-corner tangents (every corner keeps its
// own triangle's). On: every mesh merges. Auto leaves the choice to PrismRT, which merges every mesh.

#include <string_view>

namespace prism {

enum class SharedTangents { Off, Auto, On };

// "off", "auto", "on" (also true/false and 1/0); false when the text is none of them.
inline bool ParseSharedTangents(std::string_view text, SharedTangents* out)
{
    if (text == "off" || text == "false" || text == "0") *out = SharedTangents::Off;
    else if (text == "auto") *out = SharedTangents::Auto;
    else if (text == "on" || text == "true" || text == "1") *out = SharedTangents::On;
    else return false;
    return true;
}

inline const char* SharedTangentsName(SharedTangents mode)
{
    return mode == SharedTangents::On ? "on" : mode == SharedTangents::Auto ? "auto" : "off";
}

} // namespace prism
