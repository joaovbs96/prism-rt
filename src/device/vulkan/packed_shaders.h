#pragma once

// What the Vulkan shader pack holds (device/gpu/shader_pack.h): the shaders
// without material code that common scenes use.

#include "core/internal_export.h"
#include "device/gpu/hlsl_compiler.h"
#include "device/vulkan/vulkan_material_calls.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace prism::device::vulkan {

// A raygen shader's variant (RaygenSource).
struct RaygenVariant {
    ReorderMode reorder = ReorderMode::Off;
    bool varyingEmitters = false, nestedDielectrics = false, lightAovs = false;
    uint64_t kernelFeatures = 0;
};
// The raygen shaders of the pack (kSceneSets in packed_shaders.cpp).
PRISM_INTERNAL_API std::vector<RaygenVariant> PackedRaygens();
// PackedSource::name of one of them.
PRISM_INTERNAL_API std::string PackedRaygenName(RaygenVariant const& variant);

struct PackedSource {
    std::string name, source;
    gpu::HlslStage stage;
    // The raygen shaders that differ only in their reorder mode share a group; any other shader has its own.
    size_t group = 0;
};
// Every shader of the pack, each source once, assembled as the device does.
PRISM_INTERNAL_API bool PackedSources(std::vector<PackedSource>* sources, std::string* error);

} // namespace prism::device::vulkan
