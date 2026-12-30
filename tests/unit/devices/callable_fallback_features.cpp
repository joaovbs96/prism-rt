// The callables a compute kernel falls back to (CallableFallbackCode: above
// the size threshold, too large for DXC or for the driver) keep the kernel's
// features and light AOV variant, so their raygen shader compiles out what the
// scene cannot reach, as the kernel would: manifold next-event estimation is
// left out for a scene without smooth glass and kept for one with glass and a
// small light. The kernel is the one from programs translated alone, whose
// per-program layout (MdlShaderCode::programSet) is shared and carries every
// feature. No GPU device is opened.
//   prism_callable_fallback_features_test <scene without glass> <scene with glass> (USD files)
#include "device/gpu/gpu_scene.h"
#include "device/gpu/kernel_features.h"
#include "device/gpu/program_set_code.h"
#include "material/program/gpu_program_code.h"
#include "../scene_api_test_util.h"
#include "scene/scene_manager.h"
#ifdef PRISM_HAS_VULKAN
#include "device/vulkan/vulkan_material_calls.h"
#endif

#include <iostream>
#include <memory>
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
} // namespace

int main(int argc, char** argv)
{
    using namespace prism::device::gpu;
    if (argc < 3) {
        std::cerr << "usage: prism_callable_fallback_features_test <scene without glass> <scene with glass>\n";
        return 2;
    }
    const prism::Renderer renderer(prism::test::TestRendererOptions());
    for (const bool glass : {false, true}) {
        const std::string path = argv[glass ? 2 : 1];
        prism::Scene api = renderer.createScene();
        SceneManager& scene = prism::test::LoadUsd(api, path);
        GpuSceneData data = BuildGpuScene(scene);
        check(!data.mdlMaterials.empty(), path + ": the scene has MDL materials");
        check(data.mnee == glass, path + ": manifold next-event estimation runs");
        std::string why;
        const auto kernel = CachedProgramKernelCode(data.mdlMaterials, &why);
        check(kernel && kernel->programSet, path + ": kernel code from programs translated alone: " + why);
        if (!kernel || !kernel->programSet) continue;
        check(kernel->programSet->kernelFeatures == kAllKernelFeatures,
              path + ": the shared program set carries every feature");
        ApplyMdlShaderCode(data, *kernel);
        const uint64_t features = SceneKernelFeatures(data, *kernel, false);
        check(((features & kFeatureMnee) != 0u) == glass, path + ": the scene's MNEE kernel feature");
        for (const bool aovs : {false, true}) {
            const std::string what = path + (aovs ? " (light AOVs)" : "");
            // The kernel as the device compiles it: the scene's features, and
            // its light AOV variant.
            auto variant = std::make_shared<MdlShaderCode>(*kernel);
            variant->kernelFeatures = features;
            variant->lightAovs = aovs;
            const std::shared_ptr<const MdlShaderCode> callables = CallableFallbackCode(variant);
            check(callables && callables->perProgram, what + ": the callables take the per-program layout");
            if (!callables) continue;
            check(callables->kernelFeatures == features, what + ": the callables keep the kernel's features");
            check(callables->lightAovs == aovs, what + ": the callables keep the light AOV variant");
            check(callables->code == kernel->programSet->code && callables->programs == kernel->programSet->programs,
                  what + ": the callables' programs are the program set's");
#ifdef PRISM_HAS_VULKAN
            std::vector<std::string> sources;
            std::string error;
            check(prism::device::vulkan::MaterialCallSources(*callables, prism::device::vulkan::ReorderMode::Compact,
                                                             &sources, &error) &&
                      !sources.empty(),
                  what + ": callable sources: " + error);
            if (!sources.empty()) {
                const bool mneeOut = sources[0].find("#define PRISM_FEATURE_MNEE 0\n") != std::string::npos;
                check(mneeOut == !glass, what + ": the raygen shader compiles MNEE " + (glass ? "in" : "out"));
            }
#endif
        }
    }
    // Code without a program set is its own fallback.
    auto linked = std::make_shared<MdlShaderCode>();
    linked->kernelFeatures = kAllKernelFeatures & ~kFeatureMnee;
    check(CallableFallbackCode(linked) == linked, "a link unit falls back to itself");
    if (failures) return 1;
    std::cout << "callable fallback features: ok\n";
    return 0;
}
