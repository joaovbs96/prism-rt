#pragma once

// The object space of a placement: the transforms MDL's state::transform_*()
// use for state::coordinate_object (MaterialX position, normal, tangent and
// viewdirection nodes with space "object"). A placement's object space is the
// local space of its prim (a mesh or a sphere prim), also where the geometry
// was flattened into world space.

#include "prism/math/matrix4d.h"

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

// What a hit knows of its placement's object space: the static transform
// (null: world space), or for a placement that moves in a blurring render its
// motion and the ray's Embree time. Resolved only by materials that read it
// (ResolveObjectSpace, material/mdl/mdl_material.h).
struct ObjectSpace {
    ObjectTransform const* fixed = nullptr;
    motion::MovingPlacement const* moving = nullptr;
    float time = 0.0f;
};

} // namespace prism
