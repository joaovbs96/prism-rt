#pragma once

// primvars:prism:shadowCatcher as both USD front ends read it: a bool,
// constant and inherited, or per instance on a PointInstancer. The gprim's
// value holds, else that of its innermost instancer with one.

#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/sdf/path.h>

#include <cstddef>
#include <optional>
#include <string>

namespace prism::usd {

inline pxr::TfToken const& ShadowCatcherPrimvar()
{
    static const pxr::TfToken name("prism:shadowCatcher");
    return name;
}

// The value for an instance (a single value holds for every one).
inline std::optional<bool> ShadowCatcherValue(pxr::VtValue const& value, size_t instance = 0)
{
    if (value.IsHolding<bool>()) return value.UncheckedGet<bool>();
    if (!value.IsHolding<pxr::VtBoolArray>()) return std::nullopt;
    auto const& values = value.UncheckedGet<pxr::VtBoolArray>();
    if (values.size() == 1) return bool(values.AsConst().front());
    return instance < values.size() ? std::optional(bool(values.AsConst()[instance])) : std::nullopt;
}

// An array without a per-instance interpolation: its first value holds for all.
inline bool OneShadowCatcherValueForAll(pxr::VtValue const& value, pxr::TfToken const& interpolation)
{
    return interpolation == "constant" && value.IsHolding<pxr::VtBoolArray>() &&
        value.UncheckedGet<pxr::VtBoolArray>().size() > 1;
}

inline std::string ShadowCatcherArrayWarning(pxr::SdfPath const& path)
{
    return "primvars:prism:shadowCatcher of <" + path.GetString() + "> has several values but constant "
           "interpolation: the first one holds for everything. A PointInstancer's value per instance needs "
           "interpolation = \"vertex\"";
}

} // namespace prism::usd
