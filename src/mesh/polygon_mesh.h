#pragma once

// The polygon conversion of meshes that neither refine nor displace, for the
// public scene's commit (src/scene/commit.cpp): faces cut as Hydra's, a vertex
// per point unless a primvar varies per face or face corner (then one per
// corner), positions and normals transformed by `world` (identity:
// prototype space). Normals follow Hydra's conversion: generated ones face
// along the authored winding (leftHanded flips them, authored normals too),
// and a mirroring transform keeps them on the side of the surface they named
// in the mesh's own space (the winding is reversed to match; placed
// prototypes keep their winding and normals as they are).
//
// It was the standalone USD loader's conversion (usd_stage_mesh.h, with Gf/Vt
// types); this std-only version repeats Gf's arithmetic in the same order
// (GfVec3f's division through a double reciprocal, prism::Matrix4d for
// GfMatrix4d), so its meshes are bit-identical to the earlier ones.

#include "mesh_conversion.h"
#include "prism/math/matrix4d.h"

#include <vector>

namespace prism::mesh {

// Fills `out`; `coarseFaces` receives the mesh's coarse face per triangle.
// False when no triangle is left.
//
// `mergeCorners` (prism:geometry:sharedTangents, SharesTangents): the corners of a mesh with
// face-varying data merge by position, normal, UV, primvars and the handedness of
// their UVs, as ConvertMesh merges them (MergeVertices), and the tangents, which the
// scene derives afterwards over the merged vertices, are shared between the faces
// there. A mesh indexed by point has one vertex per point, two between mirrored UVs. Off (the
// default) leaves every mesh as it was.
//
// `cutPoints`: the points faces are cut on, for a deforming mesh's steps to keep its static
// triangles (same point count); null: the source's own.
// `mergePoints` (with `mergeCorners`, for materials that read the tangents): equal points merge
// too, so that faces with points of their own share tangents. A deforming mesh keeps its points.
PRISM_INTERNAL_API bool BuildPolygonMesh(MeshSource const& source, Matrix4d const& world, Mesh& out, std::vector<int>& coarseFaces,
                      bool mergeCorners = false, PrimvarView const* cutPoints = nullptr,
                      bool mergePoints = false);

} // namespace prism::mesh
