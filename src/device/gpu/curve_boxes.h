#pragma once

// The boxes of curves traced as cubic segments (GpuPrototype.attributes.z), for
// the devices' acceleration structures.

#include "gpu_scene.h"
#include "scene/cubic_curves.h"

#include <bit>

namespace prism::device::gpu {

inline bool HasCubicBoxes(GpuPrototype const& proto)
{
    return proto.info.x == kProtoCurves && proto.attributes.z != kAttributeAbsent;
}

// The bounds (low, high) of piece `piece`.
inline std::array<float, 6> CubicBox(GpuSceneData const& data, GpuPrototype const& proto, uint32_t piece)
{
    const uint32_t boxes = proto.attributes.z & kCubicBoxes;
    const size_t controls = size_t(proto.info.z) + proto.info.w + 2 * size_t(proto.attributes.w);
    const uint32_t first = std::bit_cast<uint32_t>(data.spheres[size_t(proto.info.z) + piece].w);
    return prism::curves::CubicBounds(&data.spheres[controls + first].x, piece % boxes, boxes);
}

} // namespace prism::device::gpu
