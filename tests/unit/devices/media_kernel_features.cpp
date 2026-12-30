// The media kernel features (kernel_features.h): a scene with a scattering
// medium keeps the scattering random walk, one whose media only absorb
// leaves it out, one without media leaves out both; medium guiding runs by
// default (the shared setting) and stays compiled in unless it is turned off
// (PRISM_GPU_MEDIUM_GUIDING=0) and PRISM_GPU_OMIT_MEDIUM_GUIDING=1 asks to
// leave it out. Both material layouts
// (one link unit, programs alone) agree. A transmissive material whose volume
// coefficients the backend folds to black (OpenPBR glass without a
// transmission colour or scatter) has no medium. No GPU device is opened.
//   prism_media_kernel_features_test <scattering> <absorbing> <no media> [<colourless glass>]
// (USD or glTF files)
#include <prism/gltf.h>
#include <prism/settings.h>

#include "device/gpu/program_set_code.h"
#include "device/gpu/gpu_scene.h"
#include "device/gpu/kernel_features.h"
#include "material/program/gpu_program_code.h"
#include "../scene_api_test_util.h"
#include "scene/scene_manager.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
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
    constexpr uint64_t kMediaBits = kFeatureMedia | kFeatureMediumScattering | kFeatureMediumGuiding;

    // Each feature needs the one before it; the other bits stay set.
    check(MediaKernelFeatures(false, false, false) == (kAllKernelFeatures & ~kMediaBits), "no media");
    check(MediaKernelFeatures(false, true, true) == (kAllKernelFeatures & ~kMediaBits), "no media, flags ignored");
    check(MediaKernelFeatures(true, false, true) ==
              (kAllKernelFeatures & ~(kFeatureMediumScattering | kFeatureMediumGuiding)),
          "absorbing media");
    check(MediaKernelFeatures(true, true, false) == (kAllKernelFeatures & ~kFeatureMediumGuiding),
          "scattering media without guiding");
    check(MediaKernelFeatures(true, true, true) == kAllKernelFeatures, "scattering media with guiding");
    check(KernelFeatureDefines(kAllKernelFeatures & ~kFeatureMediumGuiding) ==
              "#define PRISM_FEATURE_MEDIUM_GUIDING 0\n",
          "the guiding define");
    check(AbsentKernelFeatures(kAllKernelFeatures & ~(kFeatureMediumScattering | kFeatureMediumGuiding)) ==
              "medium_scattering,medium_guiding",
          "the feature names");

    // Generated volume functions: a black constant body is no coefficient.
    {
        using prism::material::GeneratedFunctionNonZero;
        const std::string_view zero = "float3 f_volume_absorption(in Shading_state_material state);\n"
                                      "float3 g(in Shading_state_material state) { return f_volume_absorption(state); }\n"
                                      "float3 f_volume_absorption(in Shading_state_material state)\n{\n"
                                      "    return float3(0.0f, 0.0f, 0.0f);\n}\n";
        const std::string_view value = "float3 f_volume_absorption(in Shading_state_material state)\n{\n"
                                       "    return state.text_results[1].xyz;\n}\n";
        check(!GeneratedFunctionNonZero(zero, "f_volume_absorption("), "a black body");
        check(GeneratedFunctionNonZero(value, "f_volume_absorption("), "a varying body");
        check(!GeneratedFunctionNonZero(value, "f_volume_scattering("), "an absent function");
        check(GeneratedFunctionNonZero("float3 f_volume_absorption(in Shading_state_material state);\n",
                                       "f_volume_absorption("),
              "a declaration alone");
    }

    if (argc < 4) {
        std::cerr << "usage: prism_media_kernel_features_test <scattering> <absorbing> <no media> "
                     "[<colourless glass>]\n";
        return 2;
    }
    auto set = [](const char* name) {
        const char* value = std::getenv(name);
        return value && std::string_view(value) == "1";
    };
    const char* off = std::getenv("PRISM_GPU_MEDIUM_GUIDING");
    const bool enabled = !(off && std::string_view(off) == "0");
    const bool guiding = !set("PRISM_GPU_OMIT_MEDIUM_GUIDING") || enabled;
    check(GpuMediumGuidingEnabled() == enabled, "PRISM_GPU_MEDIUM_GUIDING");
    check(KeepMediumGuiding() == guiding, "the guiding code is kept");
    // The GPU frames follow the shared setting, on by default like the CPU's.
    check(prism::NeeSettings{}.mediumGuiding, "medium guiding is on by default");
    check(GpuMediumGuiding(prism::NeeSettings{}.mediumGuiding) == enabled, "the GPU default runs medium guiding");
    check(!GpuMediumGuiding(false), "the setting turns GPU medium guiding off");
    struct Case {
        const char* path;
        bool media, scattering;
    };
    std::vector<Case> cases = {{argv[1], true, true}, {argv[2], true, false}, {argv[3], false, false}};
    if (argc > 4) cases.push_back({argv[4], false, false});
    const prism::Renderer renderer(prism::test::TestRendererOptions());
    for (Case const& c : cases) {
        prism::Scene api = renderer.createScene();
        const std::string path = c.path;
        const bool gltf = path.ends_with(".gltf") || path.ends_with(".glb");
        if (gltf) {
            prism::gltf::Load(api, path);
            api.commit();
        }
        SceneManager& scene =
            gltf ? prism::detail::SceneAccess::committed(api) : prism::test::LoadUsd(api, path);
        const GpuSceneData data = BuildGpuScene(scene);
        check(!data.mdlMaterials.empty(), std::string(c.path) + ": the scene has MDL materials");
        const MdlShaderCode linked = GenerateMdlShaderCode(data.mdlMaterials);
        const MdlShaderCode alone = GenerateProgramShaderCode(data.mdlMaterials);
        for (MdlShaderCode const* code : {&linked, &alone}) {
            const std::string what = std::string(c.path) + (code == &linked ? " (link unit)" : " (programs)");
            check(code->success, what + ": " + code->error);
            check(code->media == c.media, what + ": media");
            check(code->mediumScattering == c.scattering, what + ": scattering");
            const uint64_t features = SceneKernelFeatures(data, *code, false);
            check(((features & kFeatureMedia) != 0u) == c.media, what + ": media feature");
            check(((features & kFeatureMediumScattering) != 0u) == c.scattering, what + ": scattering feature");
            check(((features & kFeatureMediumGuiding) != 0u) == (c.scattering && guiding),
                  what + ": guiding feature");
            check((PredictedKernelFeatures(std::nullopt, code->media, false, false, false, code->mediumScattering) &
                   kMediaBits) == (features & kMediaBits),
                  what + ": the prediction");
        }
        bool programScattering = false;
        for (auto const& program : alone.programs) programScattering |= ProgramUsesScattering(*program);
        check(programScattering == c.scattering, std::string(c.path) + ": the programs' scattering");
    }
    if (failures) return 1;
    std::cout << "media kernel features: ok (guiding code " << (guiding ? "kept" : "omitted") << ")\n";
    return 0;
}
