#pragma once

// Uniform subdivision-surface refinement (OpenSubdiv Far) of a polygon mesh,
// with USD's subdivision tags. The result is a polygon mesh of the limit
// surface: limit positions and normals per vertex, face-varying texture
// coordinates per corner, and the coarse face of every refined face.

#include "core/internal_export.h"
#include <cstddef>
#include <memory>
#include <span>
#include <vector>

namespace prism::subdivision {

// A refinement kept to evaluate the same topology at other points (a
// deforming mesh's motion steps): the refined topology and the stencils from
// the authored points to the last level's (EvaluateLimit).
class Refinement;

enum class Scheme { CatmullClark, Loop, Bilinear };
enum class BoundaryInterpolation { None, EdgeOnly, EdgeAndCorner };
enum class FaceVaryingInterpolation { None, CornersOnly, CornersPlus1, CornersPlus2, Boundaries, All };

// A face-varying primvar: `components` floats per face-vertex corner.
struct FaceVaryingData {
    std::span<const float> values;
    int components = 0;
};

struct Input {
    Scheme scheme = Scheme::CatmullClark;
    std::span<const int> faceVertexCounts;
    std::span<const int> faceVertexIndices;
    std::span<const float> points;          // xyz per point
    std::span<const int> holes;             // coarse face indices
    std::span<const int> creaseIndices;
    std::span<const int> creaseLengths;
    std::span<const float> creaseSharpnesses; // per crease, or per crease edge
    std::span<const int> cornerIndices;
    std::span<const float> cornerSharpnesses;
    BoundaryInterpolation boundary = BoundaryInterpolation::EdgeAndCorner;
    FaceVaryingInterpolation faceVarying = FaceVaryingInterpolation::CornersPlus1;
    bool smoothTriangles = false;           // triangleSubdivisionRule "smooth"
    // Texture coordinates (xy) per face-vertex corner, or per point when
    // uvPerPoint; empty for none. Equal values of corners sharing a point are
    // shared in the refinement.
    std::span<const float> uvs;
    bool uvPerPoint = false;
    // Further face-varying primvars, refined as the uvs are, each with its own seams.
    std::span<const FaceVaryingData> faceVaryingData;
    // Other per-point data (named primvars), pointDataStride floats per point.
    std::span<const float> pointData;
    int pointDataStride = 0;
    int level = 2;
    // Keep the refinement (Output::refinement) for EvaluateLimit.
    bool keepRefinement = false;
    // Edges to follow (Output::edgePoints), each by the corner of faceVertexIndices it starts at.
    std::span<const int> edges;
};

struct Output {
    std::vector<int> faceVertexCounts;
    std::vector<int> faceVertexIndices;
    std::vector<float> points;   // xyz, limit positions
    std::vector<float> normals;  // xyz per point, limit normals (right-handed winding)
    std::vector<float> uvs;      // xy per corner of faceVertexIndices
    std::vector<std::vector<float>> faceVaryingData; // per Input::faceVaryingData, per corner
    std::vector<float> pointData; // pointDataStride floats per refined point (limit values)
    std::vector<int> coarseFaces; // per refined face
    // Per Input::edges: the refined points along it from its corner, (1 << level) + 1 each.
    std::vector<int> edgePoints;
    bool valid = false;
    std::shared_ptr<const Refinement> refinement;  // with Input::keepRefinement
};

// Whether the topology of `input` (counts, indices, holes, creases, corners)
// is one OpenSubdiv can refine for a mesh of `pointCount` points: every face
// has at least three corners, the counts sum to the number of indices, and all
// point and hole indices are in range. `input.points` is not read.
PRISM_INTERNAL_API bool ValidTopology(Input const& input, size_t pointCount);

// Output::valid is false for invalid topology (ValidTopology).
PRISM_INTERNAL_API Output Refine(Input const& input);

// The limit positions and normals (Output::points, normals) of a kept
// refinement at other authored points (xyz per point, as many as it was
// refined from), through its stencils: the refinement is not repeated.
// False when the point count differs.
PRISM_INTERNAL_API bool EvaluateLimit(Refinement const& refinement, std::span<const float> points,
                                      std::vector<float>& limitPoints, std::vector<float>& limitNormals);

// Faces after `level` uniform refinements of a mesh with these face sizes
// (quads: 4^level per quad, n-gons split into n quads first).
PRISM_INTERNAL_API size_t RefinedFaceCount(std::span<const int> faceVertexCounts, Scheme scheme, int level);

} // namespace prism::subdivision
