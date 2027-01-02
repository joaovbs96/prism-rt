#pragma once

// Curves as the devices trace them, shared by every front end: de-indexed and
// wrapped, linear ones as rounded cones, cubic ones as Bezier segments
// (cubic_curves.h), with the widths and primvars at the ends of both.

#include "core/internal_export.h"
#include <prism/scene.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace prism::curves {

struct CubicCurves;  // cubic_curves.h

// The four weights of a cubic segment's control points at t in [0, 1], and
// their derivatives (USD's basis matrices; bezier, bspline, catmullRom).
PRISM_INTERNAL_API void CubicWeights(CurvesDesc::Basis basis, double t, double weights[4], double derivatives[4]);

// One curve's segments after its wrap: segment s reads points[s * step + j],
// j < 4 (2 if linear). Pinned bspline/catmullRom ends add USD's phantom point
// 2 P[0] - P[1], listed as kPhantomFirst and kPhantomLast.
struct CurveLayout {
    static constexpr int64_t kPhantomFirst = -1, kPhantomLast = -2;
    std::vector<int64_t> points;
    uint32_t segments = 0;
    uint32_t step = 1;           // control points between segment starts
    uint32_t pointsPerSegment = 4;
    uint32_t varyingCount = 0;   // varying values of the curve (USD's table)
};
// False: `count` control points are not a valid curve of this kind.
PRISM_INTERNAL_API bool LayoutCurve(CurvesDesc::Type type, CurvesDesc::Basis basis, CurvesDesc::Wrap wrap,
                                    uint32_t count, CurveLayout* layout);

// Curves in prototype space. Linear ones: vertices with a radius, and pieces
// between consecutive vertices of one curve.
struct ConvertedCurves {
    std::vector<float> vertices;      // x, y, z, radius per vertex
    std::vector<uint32_t> pieces;     // the first vertex of each piece (the second follows it)
    std::vector<uint32_t> pieceCurve; // the curve of each piece
    std::vector<float> tangents;      // per vertex: the unit direction along the curve
    std::vector<float> frames;        // per vertex: a unit vector normal to it (rotation minimising)
    std::vector<float> curveU;        // per vertex: the curve parameter, 0 to 1
    // Set: cubic curves, without vertices and pieces.
    std::shared_ptr<CubicCurves const> cubic;
    std::vector<float> curveLengths;  // per curve
    // Primvars per vertex (cubic curves: as CubicCurves::halves says), `stride`
    // floats each, each primvar at its offset.
    struct Primvar {
        std::string name;
        int components = 0;
        int offset = 0;
    };
    std::vector<Primvar> primvars;
    int primvarStride = 0;
    std::vector<float> primvarValues;
    size_t curves = 0;          // curves converted
    size_t droppedCurves = 0;   // with an invalid vertex count, index or point, no width or no length
    bool defaultWidths = false; // no widths: every curve is the default width
    bool normalsIgnored = false;
    std::vector<std::string> warnings;  // dropped curves and primvars, invalid widths
};

// Throws prism::Error(InvalidArgument) for a description that is not
// consistent (counts and points of different sizes, widths of the wrong size).
// `checkOnly`: only these checks and those of the curves up to the first one
// that can be drawn, which `curves` counts; nothing converted.
PRISM_INTERNAL_API ConvertedCurves Convert(CurvesDesc const& desc, double defaultWidth, bool checkOnly = false,
                                           CurveAcceleration acceleration = CurveAcceleration::Balanced);

// Why nothing of the description can be drawn: it is not consistent, or every
// curve has an invalid vertex count, an invalid point or index, no width or no
// length (the first curve's reason). Empty if a curve can be drawn.
PRISM_INTERNAL_API std::string RefusalReason(CurvesDesc const& desc);

} // namespace prism::curves
