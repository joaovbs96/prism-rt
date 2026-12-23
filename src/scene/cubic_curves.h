#pragma once

// Cubic curve segments traced as curves (shaders/integrator/round_cubic.h)
// instead of refined into straight pieces: Bezier control points with a
// radius, and a fixed number of boxes per segment with the shading data at
// their ends.

#include "core/internal_export.h"
#include "scene/curve_conversion.h"

#include <embree4/rtcore.h>

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace prism::curves {

// The bounds (low, high) of the spheres of part `part` of `parts` equal ones of
// a segment, from its four control points (x, y, z, radius each).
PRISM_INTERNAL_API std::array<float, 6> CubicBounds(float const* controls, uint32_t part, uint32_t parts);

struct CubicCurves {
    std::vector<float> controls;     // x, y, z, radius per point; joined segments share one
    std::vector<uint32_t> segments;  // the first control point of each segment
    // x, y, z, radius per box end: the capsule between two holds the box's part
    // of the curve (roundCubicNear).
    std::vector<float> guards;
    uint32_t boxes = 8;              // per segment, each with an equal part of the parameter
    uint32_t capsules = 1;           // roundCubicIntersect's steps per box
    uint32_t solves = 8;
    bool embree = false;             // Embree's own round Bezier curves (one box per segment)

    // Whether another segment of the curve joins segment `s` at its start, its end.
    bool joinedBefore(size_t s) const { return s > 0 && segments[s - 1] + 3 == segments[s]; }
    bool joinedAfter(size_t s) const { return s + 1 < segments.size() && segments[s] + 3 == segments[s + 1]; }
    // The joining segment's direction there; null where the curve is smooth.
    PRISM_INTERNAL_API std::array<float, 3> directionBefore(size_t segment) const;
    PRISM_INTERNAL_API std::array<float, 3> directionAfter(size_t segment) const;
    // The first of a box's two guards: each curve has one more than boxes.
    size_t guard(size_t box) const { return box + segments[box / boxes] - 3 * (box / boxes); }
    // The axis and radius at u, and their derivative.
    PRISM_INTERNAL_API std::array<float, 4> point(size_t segment, float u) const;
    PRISM_INTERNAL_API std::array<float, 4> derivative(size_t segment, float u) const;
    // The bounds of box `box` (segment * boxes + part).
    std::array<float, 6> bounds(size_t box) const
    {
        return CubicBounds(&controls[4 * size_t(segments[box / boxes])], uint32_t(box % boxes), boxes);
    }

    // The Embree geometry, uncommitted; hits carry the box and the parameter
    // within it. The curves must outlive it.
    PRISM_INTERNAL_API RTCGeometry embreeGeometry(RTCDevice device) const;
};

// The occlusion callback of embreeGeometry's user geometry, for queries with an
// argument filter: Embree leaves calling it to the callback.
PRISM_INTERNAL_API void OccludedByCubic(RTCOccludedFunctionNArguments const* args, RTCFilterFunctionN filter);

// The cubic segments of `desc` where PRISM_EXACT_CURVES asks for them, else
// null: "embree", or "capsules", with optional ",boxes,capsules,solves".
// `refined` (Refine's result for `desc`) then has one piece per box.
PRISM_INTERNAL_API std::shared_ptr<CubicCurves const> ExactCurves(CurvesDesc const& desc, double defaultWidth,
                                                                  RefinedCurves& refined);
PRISM_INTERNAL_API std::shared_ptr<CubicCurves const> MakeCubicCurves(CurvesDesc const& desc, double defaultWidth,
                                                                      RefinedCurves& refined, CubicCurves settings);

} // namespace prism::curves
