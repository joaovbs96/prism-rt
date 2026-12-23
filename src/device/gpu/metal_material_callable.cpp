#include "metal_material_callable.h"

#include "hlsl_fp32_rewrite.h"
#include "kernel_features.h"
#include "shader_sources.h"
#include "material/program/gpu_program_code.h"
#include "material/program/texcoord_sets.h"

#include <algorithm>
#include <format>

namespace prism::device::gpu {

bool MetalMaterialCallableSource(prism::material::MdlProgramCode const& program, uint32_t features,
                                 std::string* source, std::string* error)
{
    std::string fp32;
    if (!RewriteHlslToFp32(program.code, &fp32, error)) return false;
    std::string body;
    if (!AssembleShader("gpu/metal/material_callable.hlsl", {"gpu/metal"}, fp32, &body, error)) return false;
    const std::string fusedLights = (features & kFeatureFusedLights) != 0u ? "#define PRISM_FUSED_LIGHTS 1\n" : "";
    // Without the reference filter, the hardware sampler's lookups are the
    // code they were before that filter existed (shaders/gpu/accessors.hlsl).
    const std::string referenceTextures =
        (features & kFeatureReferenceTextures) != 0u ? "" : "#define PRISM_FEATURE_REFERENCE_TEXTURES 0\n";
    *source = "#define PRISM_MDL_PROGRAM_TABLES 1\n#define PRISM_MATERIAL_CALL_WHOLE 1\n" + fusedLights +
              referenceTextures +
              std::format("#define PRISM_FEATURE_TEXTURE_SPACES {}\n",
                          std::clamp<uint32_t>(program.textureSpaces, 1u,
                                               uint32_t(prism::material::kMaxTextureSpaces))) +
              body;
    return true;
}

bool MetalKernelSource(std::string const& mdlCode, prism::material::ProgramForm form, uint32_t features,
                       bool lightAovs, bool spirvCross, std::string const& salt, std::string* source,
                       std::string* error)
{
    std::string fp32;
    if (!RewriteHlslToFp32(mdlCode, &fp32, error)) return false;
    std::string body;
    if (!AssembleShader("gpu/kernel.hlsl", {spirvCross ? "gpu/metal_spirv" : "gpu/metal"}, fp32, &body, error,
                        /*costProfile=*/false, (features & kFeatureVolumes) != 0u))
        return false;
    body = KernelFeatureDefines(features) + body;
    // Programs translated alone keep their own resource tables in the kernel.
    if (form != prism::material::ProgramForm::HlslSource) body = "#define PRISM_MDL_PROGRAM_TABLES 1\n" + body;
    if (lightAovs) body = "#define PRISM_LIGHT_AOVS 1\n" + body;
    *source = salt + body;
    return true;
}

bool MetalCallingKernelSource(bool functions, bool nestedDielectrics, bool varyingEmitters, bool lightAovs,
                              uint32_t features, std::string const& salt, std::string* source, std::string* error)
{
    std::string body;
    if (!AssembleShader("gpu/kernel.hlsl", {functions ? "gpu/metal_spirv" : "gpu/metal"}, std::string(), &body,
                        error, /*costProfile=*/false, (features & kFeatureVolumes) != 0u))
        return false;
    std::string defines = salt + "#define PRISM_CALL_MATERIALS 1\n";
    if (functions) defines += "#define PRISM_MATERIAL_FUNCTIONS 1\n";
    if (!nestedDielectrics) defines += "#define PRISM_NESTED_DIELECTRICS 0\n";
    if (varyingEmitters) defines += "#define PRISM_VARYING_EMITTERS 1\n";
    if (lightAovs) defines += "#define PRISM_LIGHT_AOVS 1\n";
    *source = defines + KernelFeatureDefines(features) + body;
    return true;
}

bool MetalMaterialFunctionSource(prism::material::MdlProgramCode const& program, uint32_t features,
                                 std::string const& salt, std::string* source, std::string* error)
{
    std::string fp32;
    if (!RewriteHlslToFp32(program.code, &fp32, error)) return false;
    std::string body;
    if (!AssembleShader("gpu/metal_spirv/material_function.hlsl", {"gpu/metal_spirv"}, fp32, &body, error))
        return false;
    const std::string fusedLights = (features & kFeatureFusedLights) != 0u ? "#define PRISM_FUSED_LIGHTS 1\n" : "";
    *source = salt + "#define PRISM_MDL_PROGRAM_TABLES 1\n#define PRISM_MATERIAL_CALL_WHOLE 1\n" + fusedLights +
              std::format("#define PRISM_FEATURE_TEXTURE_SPACES {}\n",
                          std::clamp<uint32_t>(program.textureSpaces, 1u,
                                               uint32_t(prism::material::kMaxTextureSpaces))) +
              body;
    return true;
}

} // namespace prism::device::gpu
