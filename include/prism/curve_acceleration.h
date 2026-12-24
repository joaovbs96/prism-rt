#pragma once

// prism:geometry:curveAcceleration (docs/hydra_settings.md): the acceleration structure
// of cubic curves, memory against speed. The shape is the same. Each device
// divides the curves in its own way: on the CPU, fast is the same as balanced.

#include <string_view>

namespace prism {

enum class CurveAcceleration { Compact, Balanced, Fast };

// "compact", "balanced" or "fast"; false when the text is none of them.
inline bool ParseCurveAcceleration(std::string_view text, CurveAcceleration* out)
{
    if (text == "compact") *out = CurveAcceleration::Compact;
    else if (text == "balanced") *out = CurveAcceleration::Balanced;
    else if (text == "fast") *out = CurveAcceleration::Fast;
    else return false;
    return true;
}

inline const char* CurveAccelerationName(CurveAcceleration acceleration)
{
    switch (acceleration) {
    case CurveAcceleration::Compact: return "compact";
    case CurveAcceleration::Fast: return "fast";
    default: return "balanced";
    }
}

} // namespace prism
