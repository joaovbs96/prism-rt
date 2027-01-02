#pragma once

// The object space of a placement: the transforms MDL's state::transform_*()
// use for state::coordinate_object (MaterialX position, normal, tangent and
// viewdirection nodes with space "object"). A placement's object space is the
// local space of its prim (a mesh or a sphere prim), also where the geometry
// was flattened into world space.

#include "prism/math/matrix4d.h"

#include <array>
#include <cstddef>

namespace prism {

namespace motion { struct MovingPlacement; }

// The matrices as MDL's generated code reads them (Shading_state_material's
// world_to_object and object_to_world): row-major, for column vectors,
// p' = M (p, 1); the last row is (0, 0, 0, 1). MDL transforms normals by the
// inverse transpose itself (state::transform_normal), from these two.
struct ObjectTransform {
    alignas(16) float toWorld[4][4];
    alignas(16) float toObject[4][4];
};

// `world`: the object-to-world transform in the row-vector convention
// (Matrix4d, translation in row 3).
inline ObjectTransform ObjectTransformOf(Matrix4d const& world)
{
    ObjectTransform t;
    const Matrix4d inverse = world.inverse();
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
            t.toWorld[r][c] = float(world[size_t(c)][r]);
            t.toObject[r][c] = float(inverse[size_t(c)][r]);
        }
    return t;
}

// What devices shade a placement with. With the two origins, the matrices
// are also its object space (ObjectTransformOf).
struct PlacementTransform {
    std::array<float, 9> normal{};
    std::array<float, 9> tangent{};
    // The transformed triangles wind opposite to the prototype's: code that
    // builds world-space triangles swaps two vertices. Shading is unaffected.
    bool flipOrientation = false;
    bool mirrored = false;
    // The placement has an object space (its world is not the identity).
    bool object = false;
    std::array<float, 3> toWorldOrigin{};
    std::array<float, 3> toObjectOrigin{};
};

// Normals go by the inverse transpose, tangents by the matrix itself.
// flipWithMirror: mirroring reverses the winding of triangles, not spheres.
inline PlacementTransform PlacementTransformOf(Matrix4d const& world, bool flipWithMirror)
{
    PlacementTransform placement;
    const Matrix4d inverse = world.inverse();
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            placement.normal[size_t(r * 3 + c)] = float(inverse[size_t(c)][r]);
            placement.tangent[size_t(r * 3 + c)] = float(world[size_t(r)][c]);
        }
        placement.toWorldOrigin[size_t(r)] = float(world[3][r]);
        placement.toObjectOrigin[size_t(r)] = float(inverse[3][r]);
    }
    placement.object = !(world == Matrix4d());
    placement.mirrored = world.determinant() < 0.0;
    placement.flipOrientation = flipWithMirror && placement.mirrored;
    return placement;
}

// The object space of a placement as ObjectTransformOf makes it from its
// world. The last rows are (0, 0, 0, 1), which MDL implies and never reads.
inline ObjectTransform ObjectTransformOf(PlacementTransform const& placement)
{
    ObjectTransform t{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            t.toWorld[r][c] = placement.tangent[size_t(c * 3 + r)];
            t.toObject[r][c] = placement.normal[size_t(r * 3 + c)];
        }
        t.toWorld[r][3] = placement.toWorldOrigin[size_t(r)];
        t.toObject[r][3] = placement.toObjectOrigin[size_t(r)];
    }
    t.toWorld[3][3] = t.toObject[3][3] = 1.0f;
    return t;
}

// What a hit knows of its placement's object space: the static transform
// (null: world space), or for a placement that moves in a blurring render its
// motion and the ray's Embree time. Resolved only by materials that read it
// (ResolveObjectSpace, material/mdl/mdl_material.h).
struct ObjectSpace {
    PlacementTransform const* fixed = nullptr;
    motion::MovingPlacement const* moving = nullptr;
    float time = 0.0f;
};

} // namespace prism
