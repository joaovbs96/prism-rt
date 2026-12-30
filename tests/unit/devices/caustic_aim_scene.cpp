// Where the caustic pass's light paths are aimed at, in the scene data of the
// GPU devices: the list of CausticTargets at GpuSceneData::causticAimOffset of
// the light table, which GpuFrame::mnee.w names, and the kernel feature that
// reads it (kFeatureCausticAim). A scene whose smooth surfaces are too wide to
// aim at, and one without the pass, get neither, so its kernel keeps its text.
// No GPU device is opened.
//   prism_caustic_aim_scene_test <scene with targets> <scene without>
#include "device/caustic_scene.h"
#include "device/gpu/gpu_scene.h"
#include "device/gpu/kernel_features.h"
#include "device/light_table.h"
#include "scene/scene_manager.h"
#include "../scene_api_test_util.h"

#include <bit>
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
        std::cerr << "usage: prism_caustic_aim_scene_test <scene with targets> <scene without>\n";
        return 2;
    }
    check(KernelFeatureDefines(kAllKernelFeatures | kFeatureCausticAim) == kDefine, "the feature is one define");
    check((kAllKernelFeatures & kFeatureCausticAim) == 0u, "the full kernel aims no light paths");
    const prism::Renderer renderer(prism::test::TestRendererOptions());
    const MdlShaderCode code;
    {
        prism::Scene api = renderer.createScene();
        SceneManager& scene = prism::test::LoadUsd(api, argv[1]);
        scene.causticPassMode = prism::CausticPassMode::On;
        const GpuSceneData data = BuildGpuScene(scene, true);
        check(data.causticPass, "the pass runs");
        const std::vector<float4> list = CausticTargets(scene, prism::device::BuildLightTable(scene));
        const size_t offset = data.causticAimOffset;
        check(!list.empty() && offset != 0u && offset + list.size() == data.lightAlias.size(),
              "the list ends the light table");
        if (failures) return 1;
        check(std::bit_cast<uint32_t>(list[0].x) > 0u && std::bit_cast<uint32_t>(list[0].y) > 0u,
              "targets, and pairs with cells");
        check(std::memcmp(list.data(), data.lightAlias.data() + offset, list.size() * sizeof(float4)) == 0,
              "the list the CPU device reads");
        const uint64_t features = SceneKernelFeatures(data, code, false);
        check((features & kFeatureCausticAim) != 0u, "the kernel aims");
        const std::string with = KernelFeatureDefines(features), without = KernelFeatureDefines(features & ~kFeatureCausticAim);
        const size_t at = with.find(kDefine);
        check(at != std::string::npos && with.substr(0, at) + with.substr(at + kDefine.size()) == without,
              "the feature adds its define alone");
        const GpuSceneData spheres = BuildGpuScene(scene, true, nullptr, /*causticCells=*/false);
        check(spheres.causticAimOffset == offset && spheres.lightAlias.size() < data.lightAlias.size() &&
                  std::bit_cast<uint32_t>(spheres.lightAlias[offset].y) == 0u &&
                  SceneKernelFeatures(spheres, code, false) == features,
              "without cells: the same features");
        scene.causticPassMode = prism::CausticPassMode::Off;
        const GpuSceneData off = BuildGpuScene(scene, true);
        check(off.causticAimOffset == 0u && (SceneKernelFeatures(off, code, false) & kFeatureCausticAim) == 0u,
              "without the pass: nothing");
    }
    {
        prism::Scene api = renderer.createScene();
        SceneManager& scene = prism::test::LoadUsd(api, argv[2]);
        scene.causticPassMode = prism::CausticPassMode::On;
        const GpuSceneData data = BuildGpuScene(scene, true);
        const uint64_t features = SceneKernelFeatures(data, code, false);
        check(data.causticPass && data.causticAimOffset == 0u && (features & kFeatureCausticPass) != 0u &&
                  (features & kFeatureCausticAim) == 0u &&
                  KernelFeatureDefines(features).find("CAUSTIC_AIM") == std::string::npos,
              "surfaces too wide to aim at: the pass with its kernel as before");
    }
    if (failures) return 1;
    std::cout << "caustic aim scene data: all checks passed\n";
    return 0;
}
