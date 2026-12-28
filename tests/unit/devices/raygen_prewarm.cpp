// The notes the Vulkan raygen prediction works from (see varying_emitter_signal.h). A scene of textured
// (varying) emitters raises the varying-emitter note while its materials load,
// so the device can compile the raygen shader variant with
// PRISM_VARYING_EMITTERS meanwhile; a scene without them does not. The USD
// loader notes the scene's outlook before its materials compile, and its
// scene-level kernel features are those the GPU scene gets on commit; so do
// a glTF scene's (whose commit notes them) together with the render settings
// noted (culled back faces, texture streaming). CPU only, no device.
//   prism_raygen_prewarm_test <textured_emitter.usda> <scene without varying emitters.usda>
//                             [light scenes (.usda) or glTF scenes with lights (.gltf)...]
//                             [--sampling <scenes of dispersion, smooth glass and two or three lights (.usda)...>]
//                             [--dome-emitters <scene of a dome and emitting triangles (.usda)>]
#include "device/gpu/gpu_scene.h"
#include "device/gpu/program_set_code.h"
#include "device/gpu/kernel_features.h"
#include "material/mdl/mdl_material.h"
#include "scene/scene_internal.h"
#include "scene/varying_emitter_signal.h"
#include "../scene_api_test_util.h"

#include <prism/gltf.h>

#include <atomic>
#include <cstdlib>
#include <string_view>
#include <format>
#include <iostream>
#include <vector>

namespace {
int failures = 0;
// The renderer, whose note of varying emission (RendererContext::varyingEmitters)
// its materials raise.
std::unique_ptr<prism::Renderer> gRenderer;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

// The kernel features a front end's outlook decides (the others come from
// the materials: cutouts, media, texture feedback).
using namespace prism::device::gpu;
constexpr uint32_t kSceneFeatures = kFeatureSpheres | kFeatureCulling | kFeatureLightLinking | kFeatureLightLobes |
    kFeatureAnalyticLights | kFeatureShapedLights | kFeatureTexturedLights | kFeatureMultipleDomes | kFeatureMotion;

// Loads `path`; returns the varying-emission notes it raised, the materials
// of varying emission it holds, and the scene-level kernel features of its
// GPU scene and of the outlook its loader noted.
void Load(const char* path, uint64_t* notes, size_t* varying, size_t* materials, uint32_t* features = nullptr,
          uint32_t* predicted = nullptr)
{
    using namespace prism;
    using namespace prism::device;
    auto const& signal = gRenderer->context()->varyingEmitters();
    const uint64_t before = signal->Notes();
    prism::Scene api = gRenderer->createScene();
    SceneManager& scene = prism::test::LoadUsd(api, path);
    gpu::GpuSceneData data = gpu::BuildGpuScene(scene);
    *materials = data.mdlMaterials.size();
    *varying = 0;
    for (auto const* material : data.mdlMaterials) *varying += material->variesEmission() ? 1 : 0;
    *notes = signal->Notes() - before;
    if (features) *features = gpu::SceneKernelFeatures(data, gpu::MdlShaderCode{}, false) & kSceneFeatures;
    if (predicted) {
        const auto outlook = signal->Current();
        check(outlook.scene.has_value(), std::string(path) + ": the loader noted the scene's outlook");
        *predicted = gpu::PredictedKernelFeatures(outlook.scene, false, false, false, false) & kSceneFeatures;
    }
}
// Some glTF scene's single-sided geometry was culled (the culling prediction ran).
bool gCulledSeen = false;

// A glTF scene (its materials compile in the scene's commit, which notes the
// outlook of its lights and environments) with doubleSided honoured or not:
// the notes, render settings included, predict the scene-level kernel
// features and the culling the committed scene gets.
void CheckGltf(const char* path, bool honorDoubleSided)
{
    using namespace prism;
    using namespace prism::device;
    auto const& signal = gRenderer->context()->varyingEmitters();
    signal->NoteSettings({honorDoubleSided, true});
    prism::Scene api = gRenderer->createScene();
    prism::gltf::Load(api, path);
    api.commit();
    SceneManager& scene = detail::SceneAccess::committed(api);
    scene.honorDoubleSided = honorDoubleSided; // as a session with that setting
    const gpu::GpuSceneData data = gpu::BuildGpuScene(scene);
    const uint32_t features = gpu::SceneKernelFeatures(data, gpu::MdlShaderCode{}, false) & kSceneFeatures;
    const auto notes = signal->Current();
    check(notes.scene.has_value(), std::string(path) + ": the commit noted the scene's outlook");
    const uint32_t predicted = gpu::PredictedKernelFeatures(notes, false, false, false, false) & kSceneFeatures;
    std::cout << std::format("{} (honorDoubleSided {}): scene-level features absent {}, predicted absent {}\n", path,
                             honorDoubleSided, AbsentKernelFeatures(features | ~kSceneFeatures),
                             AbsentKernelFeatures(predicted | ~kSceneFeatures));
    if (!honorDoubleSided)
        check((features & kFeatureCulling) == 0u, std::string(path) + ": nothing is culled without honoured doubleSided");
    gCulledSeen = gCulledSeen || (features & kFeatureCulling) != 0u;
    check(features == predicted, std::string(path) + ": the notes predict the scene-level kernel features");
    // Texture streaming switched off by the render setting: no feedback predicted.
    signal->NoteSettings({honorDoubleSided, false});
    check((gpu::PredictedKernelFeatures(signal->Current(), false, false, true, true) & kFeatureTextureFeedback) == 0u,
          "no texture feedback is predicted with texture streaming off");
    signal->NoteSettings({honorDoubleSided, true});
    check((gpu::PredictedKernelFeatures(signal->Current(), false, true, true, true) & kFeatureTextureFeedback) != 0u,
          "texture feedback is predicted for streamed images");
}

// A dome beside emitting materials: their triangles join the light table, so
// the dome gets a table of its own (prism:paths:separateDome), which selects
// the sampling settings' code and fused light samples. The material notes
// (emitters) predict both; a dome alone predicts neither.
void CheckEmittersBesideDome(const char* path)
{
    using namespace prism;
    using namespace prism::device;
    constexpr uint32_t kDomeTable = kFeatureSamplingOptions | kFeatureFusedLights;
    SceneOutlook dome;
    dome.domes = 1;
    check((gpu::PredictedKernelFeatures(dome, false, false, false, false) & kDomeTable) == 0u,
          "a dome alone predicts no dome table of its own");
    check((gpu::PredictedKernelFeatures(dome, false, false, false, false, true, false, true) & kDomeTable) ==
              kDomeTable,
          "a dome beside emitting materials predicts its own table (sampling options, fused lights)");
    // A renderer of its own: the notes outlive scenes.
    Renderer renderer(prism::test::TestRendererOptions());
    auto const& signal = renderer.context()->varyingEmitters();
    prism::Scene api = renderer.createScene();
    SceneManager& scene = prism::test::LoadUsd(api, path);
    const gpu::GpuSceneData data = gpu::BuildGpuScene(scene);
    const uint32_t features = gpu::SceneKernelFeatures(data, gpu::MdlShaderCode{}, false) & kDomeTable;
    const uint32_t predicted = gpu::PredictedKernelFeatures(signal->Current(), false, false, false, false) & kDomeTable;
    std::cout << std::format("{}: dome table features absent {}, predicted absent {}\n", path,
                             AbsentKernelFeatures(features | ~kDomeTable),
                             AbsentKernelFeatures(predicted | ~kDomeTable));
    check(features == kDomeTable, std::string(path) + ": the dome beside emitting triangles has its own table");
    check(signal->Current().emitters, std::string(path) + ": the emitting material was noted");
    check(predicted == features, std::string(path) + ": the notes predict the dome's own table");
}

// Dispersion, manifold next-event estimation and fused light samples: the
// notes predict what the committed scene gets. Returns those it gets.
uint32_t CheckSampling(const char* path)
{
    using namespace prism;
    using namespace prism::device;
    constexpr uint32_t kSampling = kFeatureDispersion | kFeatureMnee | kFeatureFusedLights;
    // A renderer of its own: the notes outlive scenes.
    Renderer renderer(prism::test::TestRendererOptions());
    auto const& signal = renderer.context()->varyingEmitters();
    prism::Scene api = renderer.createScene();
    SceneManager& scene = prism::test::LoadUsd(api, path);
    const gpu::GpuSceneData data = gpu::BuildGpuScene(scene);
    uint32_t features = gpu::SceneKernelFeatures(data, gpu::MdlShaderCode{}, false) & kSampling;
    for (auto const* material : data.mdlMaterials)
        if (material->dispersive()) features |= kFeatureDispersion;
    const uint32_t predicted = gpu::PredictedKernelFeatures(signal->Current(), false, false, false, false) & kSampling;
    std::cout << std::format("{}: sampling features absent {}, predicted absent {}\n", path,
                             AbsentKernelFeatures(features | ~kSampling), AbsentKernelFeatures(predicted | ~kSampling));
    check(predicted == features, std::string(path) + ": the notes predict its sampling features");
    if ((features & kFeatureMnee) != 0u) {
        signal->NoteSettings({false, true, /*mnee=*/false});
        check((gpu::PredictedKernelFeatures(signal->Current(), false, false, false, false) & kFeatureMnee) == 0u,
              "no manifold estimation is predicted with the setting off");
        signal->NoteSettings({false, true});
        prism::SceneOutlook outlook = *signal->Current().scene;
        outlook.volumes = true;
        signal->NoteScene(outlook);
        check((gpu::PredictedKernelFeatures(signal->Current(), false, false, false, false) & kFeatureMnee) == 0u,
              "no manifold estimation is predicted in a scene with volumes");
    }
    return features;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::cerr << "usage: prism_raygen_prewarm_test <textured emitter scene> <scene without them> "
                     "[light scenes...] [--sampling <scenes...>] [--dome-emitters <scene of a dome and emitting triangles>]\n";
        return 2;
    }
    // --dome-emitters <scene> (last): a dome beside emitting triangles.
    const char* domeEmitters = nullptr;
    if (argc >= 5 && std::string_view(argv[argc - 2]) == "--dome-emitters") {
        domeEmitters = argv[argc - 1];
        argc -= 2;
    }
    std::vector<const char*> sampling;
    for (int i = 3; i < argc; ++i)
        if (std::string_view(argv[i]) == "--sampling") {
            sampling.assign(argv + i + 1, argv + argc);
            argc = i;
        }
    gRenderer = std::make_unique<prism::Renderer>(prism::test::TestRendererOptions());
    auto const& gSignal = gRenderer->context()->varyingEmitters();

    // A subscriber hears each note (and the outlook and material notes), from
    // several compile threads at once.
    std::atomic<int> heard{0};
    const int token = gSignal->Subscribe([&] { ++heard; });

    uint64_t notes = 0;
    size_t varying = 0, materials = 0;
    Load(argv[1], &notes, &varying, &materials);
    std::cout << std::format("{}: {} materials, {} varying, {} notes\n", argv[1], materials, varying, notes);
    check(varying > 0, "the textured emitter scene has materials of varying emission");
    check(notes >= varying, "each material of varying emission is noted (the raygen variant is predicted)");
    check(heard > 0 && uint64_t(heard) >= notes, "subscribers hear the notes");

    Load(argv[2], &notes, &varying, &materials);
    std::cout << std::format("{}: {} materials, {} varying, {} notes\n", argv[2], materials, varying, notes);
    check(materials > 0, "the control scene has MDL materials");
    check(varying == 0, "the control scene has no material of varying emission");
    check(notes == 0, "no varying-emission note without varying emitters");

    // The outlook the loader notes gives the scene-level kernel features of
    // the committed scene (lights, lobes, shaping, textured lights, linking,
    // domes, spheres).
    for (int i = 2; i < argc; ++i) {
        if (std::string_view(argv[i]).ends_with(".gltf")) {
            CheckGltf(argv[i], false);
            CheckGltf(argv[i], true);
            continue;
        }
        uint32_t features = 0, predicted = 0;
        Load(argv[i], &notes, &varying, &materials, &features, &predicted);
        std::cout << std::format("{}: scene-level features absent {}, predicted absent {}\n", argv[i],
                                 AbsentKernelFeatures(features | ~kSceneFeatures),
                                 AbsentKernelFeatures(predicted | ~kSceneFeatures));
        check(features == predicted, std::string(argv[i]) + ": the outlook predicts the scene-level kernel features");
    }

    bool gltf = false;
    for (int i = 2; i < argc; ++i) gltf = gltf || std::string_view(argv[i]).ends_with(".gltf");
    if (gltf) check(gCulledSeen, "some glTF scene has single-sided geometry culled with doubleSided honoured");

    gSignal->Unsubscribe(token);
    gRenderer.reset();
    if (domeEmitters) CheckEmittersBesideDome(domeEmitters);
    uint32_t seen = 0;
    for (const char* path : sampling) seen |= CheckSampling(path);
    if (!sampling.empty())
        check(seen == (kFeatureDispersion | kFeatureMnee | kFeatureFusedLights), "the scenes have every sampling feature");
    if (failures) return 1;
    std::cout << "raygen prediction notes: all checks passed\n";
    return 0;
}
