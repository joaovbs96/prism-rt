#pragma once

// Cubic curve segments traced as curves (shaders/integrator/round_cubic.h)
// instead of refined into straight pieces: Bezier control points with a
// radius, and a fixed number of boxes per segment.

#include "core/internal_export.h"
#include <prism/scene.h>

#include <embree4/rtcore.h>

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace prism::curves {

// Four control points: x, y, z, radius each.
using CubicControls = std::array<std::array<double, 4>, 4>;

// The bounds (low, high) of the spheres of part `part` of `parts` equal ones of
// a segment, from its four control points (x, y, z, radius each).
PRISM_INTERNAL_API std::array<float, 6> CubicBounds(float const* controls, uint32_t part, uint32_t parts);

// The curves have a value more than their segments of everything stored per
// segment end or box end: curve c's segments s start at s * n + c.
struct CubicCurves {
    std::vector<float> controls;     // x, y, z, radius per point; joined segments share one
    std::vector<uint32_t> segments;  // the first control point of each segment
    // Per segment end: a unit vector normal to the curve (rotation minimising)
    // and the curve parameter, 0 to 1.
    std::vector<float> ends;
    uint32_t boxes = 8;              // per segment, each with an equal part of the parameter: 4, 8 or 16
    uint32_t capsules = 1;           // roundCubicIntersect's steps per box
    uint32_t solves = 12;
    // The pieces (hits' primitives) of a segment. 1: primvars are linear along it,
    // with values at its ends. 2: quadratic along each half, with the values at its
    // start and of its middle control point, and the last end's.
    uint32_t halves = 1;

    size_t curve(size_t segment) const { return segments[segment] - 3 * segment; }
    // The first of a segment's guards (guards()), ends and primvar values.
    size_t guard(size_t segment) const { return boxes * segment + curve(segment); }
    size_t end(size_t segment) const { return segment + curve(segment); }
    size_t value(size_t segment) const { return (halves == 2 ? 4 : 1) * segment + curve(segment); }
    // Whether another segment of the curve joins segment `s` at its start, its end.
    bool joinedBefore(size_t s) const { return s > 0 && segments[s - 1] + 3 == segments[s]; }
    bool joinedAfter(size_t s) const { return s + 1 < segments.size() && segments[s] + 3 == segments[s + 1]; }
    // The axis and radius at u, and their derivative.
    PRISM_INTERNAL_API std::array<float, 4> point(size_t segment, float u) const;
    PRISM_INTERNAL_API std::array<float, 4> derivative(size_t segment, float u) const;
    // Per box end x, y, z and a radius, (boxes * segments + curves) * 4 floats: the
    // capsule between two holds the box's part of the curve (roundCubicNear).
    PRISM_INTERNAL_API void guards(float* out) const;
    // The radius of box `box`'s capsule, which joins the points at its ends.
    float reach(size_t box) const;
    // The bounds of box `box` (segment * boxes + part).
    std::array<float, 6> bounds(size_t box) const
    {
        return CubicBounds(&controls[4 * size_t(segments[box / boxes])], uint32_t(box % boxes), boxes);
    }

    // Adds a segment, joined to the last one unless it starts a curve.
    void add(CubicControls const& segment, bool first);
};

// The curves' boxes for Embree: each primitive has four that lie near each other,
// of any segments, and tests their capsules at once.
class CubicGroups {
public:
    struct Group {
        float begin[3][4];  // the capsules' ends, x of all four first
        float end[3][4];
        float reach[4];
        uint32_t box[4];
    };

    PRISM_INTERNAL_API explicit CubicGroups(std::shared_ptr<CubicCurves const> curves);
    // Uncommitted; hits carry the piece and the parameter within it. The groups
    // must outlive it.
    PRISM_INTERNAL_API RTCGeometry embreeGeometry(RTCDevice device) const;

    std::shared_ptr<CubicCurves const> curves;
    std::vector<Group> groups;
};

// The Bezier control points of a segment with the control points `points` of `basis`.
CubicControls ToBezier(CurvesDesc::Basis basis, CubicControls const& points);
// The equal parts a Bezier segment is traced in, and part `part` of `parts`.
uint32_t CubicParts(CubicControls const& segment);
CubicControls CubicPart(CubicControls const& segment, uint32_t part, uint32_t parts);
// The axis and radius of a Bezier segment at u, and their derivative.
std::array<double, 4> CubicPoint(CubicControls const& segment, double u);
std::array<double, 4> CubicDerivative(CubicControls const& segment, double u);

// The occlusion callback of CubicGroups' geometry, for queries with an argument
// filter: Embree leaves calling it to the callback.
PRISM_INTERNAL_API void OccludedByCubic(RTCOccludedFunctionNArguments const* args, RTCFilterFunctionN filter);

// Curves for Refine to fill, where PRISM_EXACT_CURVES asks for them
// ("capsules", with optional ",boxes,capsules,solves") and `desc` is cubic, else null.
PRISM_INTERNAL_API std::shared_ptr<CubicCurves> ExactCurves(CurvesDesc const& desc);

} // namespace prism::curves
