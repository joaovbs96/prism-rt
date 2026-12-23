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

// The bounds (low, high) of box `box`.
inline std::array<float, 6> CubicBox(GpuSceneData const& data, GpuPrototype const& proto, uint32_t box)
{
    const uint32_t bits = proto.attributes.z & kCubicBoxBits, boxes = 1u << bits;
    const uint32_t segments = proto.info.w >> bits, curves = proto.attributes.w;
    const size_t controls = size_t(proto.info.z) + 2 * size_t(segments) + proto.info.w + 2 * size_t(curves);
    const uint32_t first = std::bit_cast<uint32_t>(data.spheres[size_t(proto.info.z) + (box >> bits)].x);
    return prism::curves::CubicBounds(&data.spheres[controls + first].x, box % boxes, boxes);
}

} // namespace prism::device::gpu
