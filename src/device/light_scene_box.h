#pragma once

#include "integrator/cpp/hlsl_math.h"

namespace prism::device {

// The box that holds everything the scene places (SceneManager::sceneBounds),
// with a margin: its centre, half extents and half diagonal. All 0 when the
// bounds are empty or not finite. A light path of a distant light starts on it
// (causticSunStart), so what it leaves out would cast no shadow there.
struct LightSceneBox {
    float3 centre = float3(0.0f, 0.0f, 0.0f);
    float3 half = float3(0.0f, 0.0f, 0.0f);
    float radius = 0.0f;
};

inline bool operator==(LightSceneBox const& a, LightSceneBox const& b)
{
    return a.centre.x == b.centre.x && a.centre.y == b.centre.y && a.centre.z == b.centre.z && a.half.x == b.half.x &&
           a.half.y == b.half.y && a.half.z == b.half.z && a.radius == b.radius;
}

} // namespace prism::device
