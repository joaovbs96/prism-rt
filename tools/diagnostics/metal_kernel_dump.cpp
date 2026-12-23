// Diagnostic (builds with SPIRV-Cross): writes the Metal compute
// kernel a scene gets, as the Metal device assembles it, without a GPU:
//   prism_metal_kernel_dump <scene.usda> <output prefix>
// <prefix>.converter.hlsl   the shader converter path's source (gpu/metal)
// <prefix>.spvc.hlsl        the SPIRV-Cross path's source (gpu/metal_spirv)
// <prefix>.spv              its SPIR-V (DXC -O3)
// <prefix>.metal            its MSL from the device's SPIRV-Cross options
// The sources lack the DF table defines CompileHlsl prepends (DfTableDefines).
#include "device/gpu/gpu_scene.h"
#include "device/gpu/hlsl_compiler.h"
#include "device/gpu/hlsl_fp32_rewrite.h"
#include "device/gpu/kernel_features.h"
#include "device/gpu/program_set_code.h"
#include "device/gpu/shader_sources.h"
#include "device/metal/metal_spirv_cross.h"
#include "../../tests/unit/scene_api_test_util.h"

#include <cstring>
#include <fstream>
#include <iostream>

using namespace prism::device::gpu;

namespace {
bool Write(std::string const& path, const void* data, size_t size)
{
    std::ofstream out(path, std::ios::binary);
    out.write(static_cast<const char*>(data), std::streamsize(size));
    return bool(out);
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::cerr << "usage: prism_metal_kernel_dump <scene.usda> <output prefix>\n";
        return 2;
    }
    const std::string prefix = argv[2];
    const prism::Renderer renderer(prism::test::TestRendererOptions());
    prism::Scene api = renderer.createScene();
    SceneManager& scene = prism::test::LoadUsd(api, argv[1]);
    GpuSceneData data = BuildGpuScene(scene, /*causticPass=*/true);
    std::vector<Material const*> materials;
    for (auto const* m : data.mdlMaterials) materials.push_back(m);
    std::string why, error;
    // As the Metal device's KernelShaderCode (compute kernel layout).
    std::shared_ptr<const MdlShaderCode> code = CachedProgramKernelCode(materials, &why);
    if (!code) std::cerr << "no kernel from programs translated alone: " << why << '\n';
    if (!code || !code->success) {
        std::cerr << "MDL code failed\n";
        return 1;
    }
    const uint32_t features = SceneKernelFeatures(data, *code, /*textureFeedback=*/false) | ForcedKernelFeatures();
    std::cerr << "kernel features: without " << AbsentKernelFeatures(features) << ", " << code->programCount
              << " programs\n";
    std::string mdlCode;
    if (!RewriteHlslToFp32(code->code, &mdlCode, &error)) {
        std::cerr << error << '\n';
        return 1;
    }
    auto assemble = [&](const char* folder, std::string* source) {
        if (!AssembleShader("gpu/kernel.hlsl", {folder}, mdlCode, source, &error, /*costProfile=*/false,
                            (features & kFeatureVolumes) != 0u))
            return false;
        *source = KernelFeatureDefines(features) + *source;
        if (code->form != prism::material::ProgramForm::HlslSource)
            *source = "#define PRISM_MDL_PROGRAM_TABLES 1\n" + *source;
        return true;
    };
    std::string converter, spvc;
    if (!assemble("gpu/metal", &converter) || !assemble("gpu/metal_spirv", &spvc)) {
        std::cerr << error << '\n';
        return 1;
    }
    Write(prefix + ".converter.hlsl", converter.data(), converter.size());
    Write(prefix + ".spvc.hlsl", spvc.data(), spvc.size());
    std::vector<char> bytes;
    if (!CompileHlsl(spvc, HlslTarget::SpirvOptimized, ShaderCacheDirectory("metal"), &bytes, &error)) {
        std::cerr << error << '\n';
        return 1;
    }
    Write(prefix + ".spv", bytes.data(), bytes.size());
    std::vector<uint32_t> spirv(bytes.size() / sizeof(uint32_t));
    std::memcpy(spirv.data(), bytes.data(), spirv.size() * sizeof(uint32_t));
    std::string msl;
    if (!prism::device::metal::SpirvToMsl(spirv, &msl, &error)) {
        std::cerr << error << '\n';
        return 1;
    }
    Write(prefix + ".metal", msl.data(), msl.size());
    std::cerr << "wrote " << prefix << ".{converter.hlsl,spvc.hlsl,spv,metal}\n";
    return 0;
}
