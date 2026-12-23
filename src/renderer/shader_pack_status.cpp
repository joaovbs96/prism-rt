#include "shader_pack_status.h"

#ifdef PRISM_HAS_VULKAN
#include "device/gpu/shader_pack.h"
#include "device/vulkan/packed_shaders.h"
#endif

namespace prism {

std::string ShaderPackStatus()
{
#ifdef PRISM_HAS_VULKAN
    using namespace device;
    // prism::vulkan exists too where the Vulkan loader is opened at runtime.
    namespace vulkan = device::vulkan;
    const vulkan::RaygenVariant v = vulkan::PackedRaygens().front();
    std::string source, error;
    if (!vulkan::RaygenSource(v.reorder, vulkan::kReorderByProgramMinPrograms, v.varyingEmitters, &source, &error,
                              v.lightAovs, v.nestedDielectrics, v.kernelFeatures))
        return "not used: " + error;
    return gpu::ShaderPackStatus(gpu::ShaderPackFile(), source, {vulkan::kMaterialCallProfile, ""});
#else
    return {};
#endif
}

} // namespace prism
