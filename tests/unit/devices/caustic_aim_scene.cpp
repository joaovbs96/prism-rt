// Where the caustic pass's light paths are aimed at, in the scene data of the
// GPU devices: preparing the scene builds no targets, but gives scenes with the
// pass the kernel feature that reads them (kFeatureCausticAim); the light
// records of the data give the list the CPU device gets from its light table;
// SetCausticAim puts it at GpuSceneData::causticAimOffset of the light table and
// takes the number of light paths that the CPU device traces with it. A
// scene whose smooth surfaces are too wide to aim at has an empty list, and one
// without the pass keeps the text of its kernel. A distant light is left out of
// the pass, which these devices do not trace from. No GPU device is opened.
//   prism_caustic_aim_scene_test <scene with targets>... <scene without>
#include "device/caustic_scene.h"
#include "device/gpu/gpu_scene.h"
#include "device/gpu/kernel_features.h"
#include "device/light_table.h"
#include "integrator/caustic.h"
#include "scene/scene_manager.h"
#include "../scene_api_test_util.h"

#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {
int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}
const std::string kDefine = "#define PRISM_FEATURE_CAUSTIC_AIM 1\n";
} // namespace

int main(int argc, char** argv)
{
    using namespace prism::device::gpu;
    if (argc < 3) {
        std::cerr << "usage: prism_caustic_aim_scene_test <scene with targets>... <scene without>\n";
        return 2;
    }
    check(KernelFeatureDefines(kAllKernelFeatures | kFeatureCausticAim) == kDefine, "the feature is one define");
    check((kAllKernelFeatures & kFeatureCausticAim) == 0u, "the full kernel aims no light paths");
    const prism::Renderer renderer(prism::test::TestRendererOptions());
    const MdlShaderCode code;
    for (int argument = 1; argument < argc; ++argument) {
        const bool targets = argument + 1 < argc;
        const std::string what = std::string(argv[argument]) + ": ";
        prism::Scene api = renderer.createScene();
        SceneManager& scene = prism::test::LoadUsd(api, argv[argument]);
        scene.causticPassMode = prism::CausticPassMode::On;
        const uint64_t before = prism::device::CausticTargetBuilds();
        GpuSceneData data = BuildGpuScene(scene, true);
        check(prism::device::CausticTargetBuilds() == before, what + "preparing the scene builds targets");
        check(data.causticPass && data.causticAim && !data.causticAimKnown && data.causticAimOffset == 0u,
              what + "the pass runs, with targets still to build");
        const uint64_t features = SceneKernelFeatures(data, code, false);
        check((features & kFeatureCausticAim) != 0u, what + "the kernel aims");
        const std::string with = KernelFeatureDefines(features), without = KernelFeatureDefines(features & ~kFeatureCausticAim);
        const size_t at = with.find(kDefine);
        check(at != std::string::npos && with.substr(0, at) + with.substr(at + kDefine.size()) == without,
              what + "the feature adds its define alone");
        // From the CPU device's light table, and as GpuRenderDevice asks.
        const std::vector<float4> cpu = prism::device::CausticTargets(scene, prism::device::BuildLightTable(scene).records);
        const auto gpu = prism::device::FrameCausticTargets(scene, data.lights, {});
        check(gpu && gpu->size() == cpu.size() && cpu.empty() != targets &&
                  (cpu.empty() || std::memcmp(cpu.data(), gpu->data(), cpu.size() * sizeof(float4)) == 0),
              what + "the list the CPU device reads");
        const std::vector<float4> tables = data.lightAlias;
        SetCausticAim(data, cpu);
        check(data.causticAimKnown && data.causticAimOffset == (targets ? tables.size() : 0u) &&
                  data.lightAlias.size() == tables.size() + cpu.size() &&
                  std::memcmp(data.lightAlias.data(), tables.data(), tables.size() * sizeof(float4)) == 0 &&
                  (cpu.empty() || std::memcmp(data.lightAlias.data() + tables.size(), cpu.data(), cpu.size() * sizeof(float4)) == 0),
              what + "the list ends the light table");
        const float paths = prism::device::CausticPathsPerSample(prism::device::BuildLightTable(scene).records, cpu);
        check(data.causticPathsPerSample == paths && (paths < 1.0f) == targets,
              what + "as many light paths as the CPU device traces");
        check(SceneKernelFeatures(data, code, false) == features, what + "the list changes no kernel");
        // A distant light beside the lamps, and alone.
        prism::SceneLight sun;
        sun.shape = prism::LightShape::Distant;
        sun.normal = Float3(0.0f, -1.0f, 0.0f);
        sun.oneMinusCosHalfAngle = 0.01f;
        sun.cosHalfAngle = 0.99f;
        sun.radiance = Color3(3.0f);
        const auto lamps = scene.lights;
        scene.lights.push_back(sun);
        GpuSceneData last = data;
        GpuSceneData sunny = BuildGpuScene(scene, true, &last);
        check(!sunny.causticAimKnown && sunny.causticPathsPerSample == 1.0f, what + "a new scene keeps the last one's number of light paths");
        size_t suns = 0, traced = 0;
        for (LightRecord const& light : sunny.lights) {
            if (light.info.x != kLightDistant) continue;
            ++suns;
            traced += causticLightEligible(light) || light.p0.w != 0.0f || light.v.x != 0.0f;
        }
        check(sunny.causticPass && suns == 1u && traced == 0u, what + "a distant light beside the lamps is left out");
        // Nor does it take light paths from the lamps.
        SetCausticAim(sunny, cpu);
        check(sunny.causticPathsPerSample == paths, what + "a distant light that is left out changes the number of light paths");
        const uint64_t pass = kFeatureCausticPass | kFeatureCausticAim;
        check((SceneKernelFeatures(sunny, code, false) & pass) == (features & pass), what + "a distant light keeps the pass's kernel");
        scene.lights = {sun};
        const prism::device::LightTable alone = prism::device::BuildLightTable(scene);
        if (alone.records.size() == 1u) // no emissive meshes
            check(causticLightEligible(alone.records[0]) && !BuildGpuScene(scene, true).causticPass,
                  what + "a distant light alone starts the pass");
        scene.lights = lamps;
        scene.causticPassMode = prism::CausticPassMode::Off;
        const GpuSceneData off = BuildGpuScene(scene, true);
        check(!off.causticAim && (SceneKernelFeatures(off, code, false) & kFeatureCausticAim) == 0u,
              what + "without the pass: nothing");
    }
    if (failures) return 1;
    std::cout << "caustic aim scene data: all checks passed\n";
    return 0;
}
