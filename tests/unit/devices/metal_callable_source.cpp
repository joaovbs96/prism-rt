// The Metal material callables of a textured scene compile the reference
// texture filter only with its kernel feature: without it, a callable's DXIL
// does not depend on that filter's code (here: its `precise` qualifiers),
// as the raygen kernel's and Vulkan's callables do not.
//   prism_metal_callable_source_test <textured scene.usda>
#include "device/gpu/gpu_scene.h"
#include "device/gpu/hlsl_compiler.h"
#include "device/gpu/kernel_features.h"
#include "device/gpu/metal_material_callable.h"
#include "device/gpu/program_set_code.h"
#include "../scene_api_test_util.h"
#include "scene/scene_manager.h"

#include <format>
#include <iostream>
#include <regex>

namespace {
int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}
} // namespace

int main(int argc, char** argv)
{
    using namespace prism::device::gpu;
    if (argc < 2) {
        std::cerr << "usage: prism_metal_callable_source_test <scene.usda>\n";
        return 2;
    }
    const prism::Renderer renderer(prism::test::TestRendererOptions());
    prism::Scene api = renderer.createScene();
    SceneManager& scene = prism::test::LoadUsd(api, argv[1]);
    GpuSceneData data = BuildGpuScene(scene);
    check(!data.mdlMaterials.empty(), "the scene has MDL materials");
    const MdlShaderCode code = GenerateProgramShaderCode(data.mdlMaterials);
    check(code.success && code.perProgram && !code.programs.empty(), "program code: " + code.error);
    const std::regex precise(R"(\bprecise\s+)");
    // The DXIL of a program's callable with the kernel's `features`, and of
    // the same source with every `precise` removed.
    auto compile = [&](size_t p, uint64_t features, std::vector<char>* dxil, std::vector<char>* imprecise) {
        std::string source, error;
        const bool ok = MetalMaterialCallableSource(*code.programs[p], features, &source, &error) &&
                        CompileHlsl(source, HlslTarget::Dxil, ShaderCacheDirectory("test"), dxil, &error,
                                    HlslStage{"lib_6_6", ""}) &&
                        CompileHlsl(std::regex_replace(source, precise, ""), HlslTarget::Dxil,
                                    ShaderCacheDirectory("test"), imprecise, &error, HlslStage{"lib_6_6", ""});
        check(ok && dxil->size() > 1000, std::format("program {}'s callable compiles: {}", p, error));
        return ok;
    };
    bool sensitive = false;
    for (size_t p = 0; p < code.programs.size(); ++p) {
        std::vector<char> dxil, imprecise;
        if (compile(p, 0u, &dxil, &imprecise))
            check(dxil == imprecise,
                  std::format("program {}'s callable without the reference filter does not depend on its code", p));
        if (compile(p, kFeatureReferenceTextures, &dxil, &imprecise)) sensitive = sensitive || dxil != imprecise;
    }
    // Otherwise the scene reaches no filtered lookup and proves nothing.
    check(sensitive, "some callable with the reference filter depends on its `precise` code");
    if (failures) return 1;
    std::cout << "Metal callable source: all checks passed\n";
    return 0;
}
