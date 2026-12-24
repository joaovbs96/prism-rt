// The generated HLSL of both program layouts tests the bits of an angle before
// libbsdf's hair code wraps it in a loop a NaN may never leave, and so does DXC's
// SPIR-V (no device): prism_hair_program_loops_test <scene.usda with hair BSDFs>
#include "device/gpu/gpu_scene.h"
#include "device/gpu/hlsl_compiler.h"
#include "device/gpu/program_set_code.h"
#include "device/gpu/shader_sources.h"
#include "device/gpu/spirv_rules.h"
#include "../scene_api_test_util.h"
#ifdef PRISM_HAS_VULKAN
#include "device/vulkan/vulkan_material_calls.h"
#endif

#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace prism::device::gpu;

namespace {

int failures = 0;

void check(bool condition, std::string const& message)
{
    if (condition) return;
    std::cerr << "FAILED: " << message << '\n';
    ++failures;
}

// Every loop of the code that adds or subtracts 2 pi lies in a block that runs only for a finite angle.
void checkWraps(std::string const& code, std::string const& what)
{
    std::istringstream lines(code);
    std::vector<bool> tested; // per open brace: the block is one the test guards, or lies in one
    size_t loops = 0, untested = 0;
    bool loopStarts = false;
    for (std::string line; std::getline(lines, line);) {
        if (loopStarts && line.find("6.283185482f") != std::string::npos) {
            ++loops;
            untested += !tested.back();
        }
        loopStarts = line.find("do {") != std::string::npos;
        const bool guard = line.find("if (prism_mdl_isfinite(") != std::string::npos;
        for (char c : line) {
            if (c == '{') tested.push_back(guard || (!tested.empty() && tested.back()));
            else if (c == '}' && !tested.empty()) tested.pop_back();
        }
    }
    check(loops > 0, what + ": no loop wraps an angle (has the generated code changed?)");
    check(untested == 0, what + ": " + std::to_string(untested) + " of " + std::to_string(loops) +
                             " loops wrap an angle that may be NaN (does the backend still replace math::isfinite?)");
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    const prism::Renderer renderer(prism::test::TestRendererOptions());
    prism::Scene api = renderer.createScene();
    const GpuSceneData data = BuildGpuScene(prism::test::LoadUsd(api, argv[1]));

    const MdlShaderCode unit = GenerateMdlShaderCode(data.mdlMaterials);
    check(unit.success, "link unit: " + unit.error);
    checkWraps(unit.code, "link unit");
    std::string error;
    const auto kernel = CachedProgramKernelCode(data.mdlMaterials, &error);
    check(kernel && kernel->success, "programs translated alone: " + error);
    if (kernel) checkWraps(kernel->code, "programs translated alone");

#ifdef PRISM_HAS_VULKAN
    namespace vk = prism::device::vulkan;
    std::vector<std::string> sources;
    check(vk::MaterialCallSources(unit, vk::ReorderMode::Off, &sources, &error), "callable sources: " + error);
    size_t loops = 0;
    for (size_t i = 1; i < sources.size(); ++i) { // after the raygen shader
        if (sources[i].find("6.283185482f") == std::string::npos) continue;
        const std::string what = "callable " + std::to_string(i - 1);
        std::vector<char> spirv;
        if (!CompileHlsl(sources[i], HlslTarget::Spirv, ShaderCacheDirectory("test"), &spirv, &error,
                         HlslStage{vk::kMaterialCallProfile, ""})) {
            check(false, what + " compiles to SPIR-V: " + error);
            continue;
        }
        loops += CountSpirvFloatLoops(spirv.data(), spirv.size()).loops;
        const std::string violation = SpirvRuleViolation(spirv.data(), spirv.size());
        check(violation.empty(), what + ": " + violation);
    }
    check(loops > 0, "no loop of the SPIR-V wraps an angle");
#endif
    if (failures) return 1;
    std::cout << "hair program loops: ok\n";
    return 0;
}
