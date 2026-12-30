// The Vulkan device's raygen prediction and callable speculation
// (vulkan_speculation.h), and the materials report of a scene
// (ReportVulkanPrograms, vulkan_device.h).

#include "vulkan_speculation.h"
#include "vulkan_device.h"
#include "vulkan_device_impl.h"

#include "device/gpu/program_set_cache.h"
#include "device/gpu/hlsl_compiler.h"
#include "core/load_profile.h"
#include "scene/scene_manager.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <iostream>
#include <string_view>

namespace prism::device {

using prism::material::kEstimateMargin;

RaygenPrediction PredictRaygen(prism::VaryingEmitterSignal::Outlook const& notes, uint32_t programs, bool media,
                               bool scattering, bool images, bool reorderSupported)
{
    RaygenPrediction prediction;
    prediction.reorder = vulkan::ResolveReorderMode(reorderSupported, programs);
    prediction.programs = programs;
    prediction.varyingEmitters = notes.varyingEmitters > 0;
    prediction.nestedDielectrics = notes.interiors;
    // Scenes stream their textures unless a render setting says otherwise.
    prediction.kernelFeatures =
        gpu::PredictedKernelFeatures(notes, media, images, StreamingExpected(), scattering) |
        gpu::ForcedKernelFeatures();
    return prediction;
}

std::string DescribePrediction(RaygenPrediction const& p)
{
    return std::format("reorder={} programs={} emitters={} nested={} absent={}", vulkan::ReorderModeName(p.reorder),
                       p.programs, p.varyingEmitters ? 1 : 0, p.nestedDielectrics ? 1 : 0,
                       gpu::AbsentKernelFeatures(p.kernelFeatures));
}

void ReportVulkanPrograms(SceneManager& scene, std::ostream& out,
                          prism::VaryingEmitterSignal const* varyingEmitters)
{
    using namespace std::chrono;
    const GpuSceneData data = gpu::BuildGpuScene(scene, /*causticPass=*/true, nullptr, /*causticCells=*/false);
    size_t varying = 0;
    for (auto const* m : data.mdlMaterials) varying += m->variesEmission() ? 1 : 0;
    out << std::format("materials {} varying_emitters {}\n", data.mdlMaterials.size(), varying);
    if (data.mdlMaterials.empty()) return;
    const auto programCodes = gpu::ProgramCodes(data.mdlMaterials);
    const size_t estimate = KernelBaseBytes() + gpu::EstimatedLinkUnitBytes(programCodes);
    // The layout rule of a device that reorders callables in hardware (unless
    // PRISM_VULKAN_HARDWARE_REORDER=0).
    prism::material::LayoutShape shape;
    shape.reorders = vulkan::ReordersCallables(true);
    {
        std::unordered_set<std::string_view> seen;
        for (auto const& program : programCodes)
            if (program && program->success && seen.insert(program->digest).second) {
                ++shape.programs;
                if (gpu::ProgramUsesImages(*program)) ++shape.imagePrograms;
            }
    }
    const size_t threshold = vulkan::CallableThresholdBytes(KernelBaseBytes());
    const bool perProgram =
        !prism::material::CallablesBySize(shape, estimate, double(threshold) * kEstimateMargin, threshold, "").empty();
    out << std::format("estimate_kb {} programs {} image_programs {} reorders {} layout {} driver_budget_mib {}\n",
                       estimate >> 10, shape.programs, shape.imagePrograms, shape.reorders ? 1 : 0,
                       perProgram ? "programs" : "link_unit", vulkan::DriverMemoryBudget() >> 20);
    auto const shared = perProgram ? gpu::CachedProgramShaderCode(data.mdlMaterials)
                                   : gpu::CachedMdlShaderCode(data.mdlMaterials);
    auto const& code = *shared;
    out << std::format("programs {} varying_define {} success {}\n", code.programCount, code.varyingEmitters,
                       code.success);
    // The kernel features of the scene's kernel or raygen shader (as
    // prepareMaterials decides them).
    GpuSceneData applied = data;
    gpu::ApplyMdlShaderCode(applied, code);
    const uint64_t features = gpu::SceneKernelFeatures(
        applied, code, StreamingEnabled() && scene.textureStreaming && !applied.images.empty()) |
        gpu::ForcedKernelFeatures();
    // The reorder mode of a device with VK_NV_ray_tracing_invocation_reorder.
    const vulkan::ReorderMode reorder = vulkan::ResolveReorderMode(true, code.programCount);
    RaygenPrediction actual;
    actual.reorder = reorder;
    actual.programs = code.programCount;
    actual.varyingEmitters = code.varyingEmitters;
    actual.nestedDielectrics = code.nestedDielectrics;
    actual.kernelFeatures = features;
    // The raygen prediction once every note and program is in (the variant a
    // device compiles last while the scene loads), and whether it is the
    // scene's raygen shader: the same source (the hint bits do not depend on
    // the count up to 64 programs).
    bool media = code.media, images = false;
    for (auto const& program : code.programs) images |= gpu::ProgramUsesImages(*program);
    for (auto const& texture : code.textures) images |= texture.kind == gpu::MdlTexture::Kind::Image;
    const RaygenPrediction predicted =
        PredictRaygen(varyingEmitters ? varyingEmitters->Current() : prism::VaryingEmitterSignal::Outlook{},
                      code.programCount, media, code.mediumScattering, images, true);
    std::string actualSource, predictedSource, sourceError;
    const bool covers =
        vulkan::RaygenSource(actual.reorder, actual.programs, actual.varyingEmitters, &actualSource, &sourceError,
                             false, actual.nestedDielectrics, actual.kernelFeatures) &&
        vulkan::RaygenSource(predicted.reorder, predicted.programs, predicted.varyingEmitters, &predictedSource,
                             &sourceError, false, predicted.nestedDielectrics, predicted.kernelFeatures) &&
        actualSource == predictedSource;
    out << std::format("kernel_features_absent {}\n", gpu::AbsentKernelFeatures(features));
    out << std::format("reorder {}\n", vulkan::ReorderModeName(reorder));
    out << std::format("raygen_scene {}\nraygen_prediction {}\nraygen_prediction_covers_scene {}\n",
                       DescribePrediction(actual), DescribePrediction(predicted), covers ? 1 : 0);
    const auto cache = gpu::ShaderCacheDirectory("report");
    auto compile = [&](std::string const& label, std::string const& source, gpu::HlslStage const& stage) {
        std::vector<char> binary;
        std::string error;
        const auto start = steady_clock::now();
        const bool ok = gpu::CompileHlsl(source, gpu::HlslTarget::Spirv, cache, &binary, &error, stage);
        const std::string limit = ok ? vulkan::DriverSpirvLimitError(binary.size(), label) : std::string();
        out << std::format("{} hlsl_kb {} spirv_kb {} dxc_s {:.1f} driver_est_mib {}{}{}\n", label,
                           source.size() >> 10, binary.size() >> 10,
                           duration<double>(steady_clock::now() - start).count(),
                           vulkan::DriverCompileBytes(binary.size()) >> 20, ok ? "" : " FAILED " + error.substr(0, 200),
                           limit.empty() ? "" : " REFUSED " + limit);
    };
    if (!code.perProgram) {
        std::string source;
        if (AssembleVulkanKernel(code.code, &source, nullptr, false, gpu::kAllKernelFeatures, false, code.form)) {
            const bool callables =
                !prism::material::CallablesBySize(shape, source.size(), double(threshold), threshold, "").empty();
            out << std::format("link_unit_kernel_kb {} -> {}\n", source.size() >> 10,
                               callables ? "callables" : "megakernel");
            if (!callables) {
                compile("megakernel", source, {});
                return;
            }
        }
    }
    std::vector<std::string> sources;
    std::string error;
    if (!vulkan::MaterialCallSources(code, reorder, &sources, &error)) {
        out << "callable sources failed: " << error << '\n';
        return;
    }
    const std::vector<uint32_t> slots = vulkan::CallableSlots(sources);
    for (size_t i = 0; i < sources.size(); ++i) {
        // Per-program callables name their program's digest (ProgramCallableSource).
        std::string label = "raygen";
        if (i > 0) {
            const size_t slot = std::find(slots.begin(), slots.end(), uint32_t(i)) - slots.begin();
            const auto part = vulkan::CallablePart(sources[i]);
            label = std::format("callable{}_{}", slot / 2,
                                part == vulkan::MaterialCallPart::Whole      ? "whole"
                                : part == vulkan::MaterialCallPart::Evaluate ? "evaluate"
                                                                             : "sample");
            constexpr std::string_view tag = "// MDL program ";
            if (sources[i].starts_with(tag)) label += " program " + sources[i].substr(tag.size(), 12);
        }
        compile(label, sources[i], gpu::HlslStage{vulkan::kMaterialCallProfile, ""});
    }
}

void CallableSpeculation::predict()
{
    static const bool enabled = [] {
        const char* value = std::getenv("PRISM_VULKAN_PREDICT_RAYGEN");
        return !value || std::string_view(value) != "0";
    }();
    if (!enabled || !shaders || !predicting || !active || policy.callables == vulkan::CallableMode::Never) return;
    // Programs compiled before this device existed were not translated
    // early: the renderer's count of compiled programs covers them.
    const auto outlook = notes ? notes->Current() : prism::VaryingEmitterSignal::Outlook{};
    const RaygenPrediction prediction =
        PredictRaygen(outlook, std::max(uint32_t(digests.size()), outlook.programs), programMedia,
                      programScattering, programImages, reorderSupported);
    // The same source as the last one (the hint bits cover up to 64 programs at once).
    if (predicted && prediction.reorder == predicted->reorder &&
        vulkan::ReorderHintBits(prediction.programs) == vulkan::ReorderHintBits(predicted->programs) &&
        prediction.varyingEmitters == predicted->varyingEmitters &&
        prediction.nestedDielectrics == predicted->nestedDielectrics &&
        prediction.kernelFeatures == predicted->kernelFeatures) {
        predicted = prediction;
        return;
    }
    predicted = prediction;
    // Until a material that may bound an interior is noted (they are
    // noted only once made, often the last of a scene's materials: glass,
    // subsurface), the variant with nested dielectrics compiles too.
    std::vector<RaygenPrediction> variants{prediction};
    if (!prediction.nestedDielectrics) {
        variants.push_back(prediction);
        variants.back().nestedDielectrics = true;
    }
    std::vector<std::string> sources;
    for (auto const& variant : variants) {
        std::string source, error;
        if (!vulkan::RaygenSource(variant.reorder, variant.programs, variant.varyingEmitters, &source, &error,
                                  false, variant.nestedDielectrics, variant.kernelFeatures))
            return;
        sources.push_back(std::move(source));
    }
    const std::string described =
        DescribePrediction(prediction) + (variants.size() > 1 ? " (and nested=1)" : "");
    if (prism::load_profile::Enabled()) prism::load_profile::Mark("vulkan.raygen_predict", described);
    if (gpu::GpuVerbose()) std::cerr << "PrismRT Vulkan: raygen prediction: " << described << '\n';
    shaders->predictRaygen(std::move(sources));
}

void CallableSpeculation::startCallables(std::vector<std::shared_ptr<const gpu::MdlProgramCode>> const& start)
{
    // The scene's own features are not known yet: a wrong guess compiles the
    // callables again.
    const bool fusedLights =
        (gpu::PredictedKernelFeatures(notes ? notes->Current() : prism::VaryingEmitterSignal::Outlook{}, programMedia,
                                      programImages, StreamingExpected(), programScattering) &
         gpu::kFeatureFusedLights) != 0u;
    for (auto const& program : start) {
        started.push_back(prism::material::ProgramKeyOf(program->digest));
        for (auto part : vulkan::ProgramParts(program->code.size())) {
            std::string source, error;
            if (vulkan::ProgramCallableSource(*program, part, fusedLights, &source, &error))
                shaders->prefetch(std::move(source), program->form);
        }
    }
}

void CallableSpeculation::program(std::shared_ptr<const gpu::MdlProgramCode> const& code)
{
    std::vector<std::shared_ptr<const gpu::MdlProgramCode>> start;
    {
        std::lock_guard lock(mutex);
        if (!shaders || policy.callables == vulkan::CallableMode::Never) return;
        if (digests.insert(code->digest).second) {
            programMedia = programMedia || gpu::ProgramUsesMedium(*code);
            programScattering = programScattering || gpu::ProgramUsesScattering(*code);
            programImages = programImages || gpu::ProgramUsesImages(*code);
            if (gpu::ProgramUsesImages(*code)) ++imagePrograms;
        }
        // The planner's early rule (PlanEarly): what has come so far.
        prism::material::EarlySet early;
        early.programs = uint32_t(digests.size());
        early.imagePrograms = uint32_t(imagePrograms);
        if (active) {
            start.push_back(code);
        } else {
            pending.push_back(code);
            estimate.add(*code);
            const size_t kernel = KernelBaseBytes() + estimate.bytes();
            early.kernelEstimateBytes = kernel;
            if (prism::material::PlanEarly(early, caps, policy).callables) {
                active = true;
                start.swap(pending);
                if (prism::load_profile::Enabled())
                    prism::load_profile::Mark("vulkan.speculate",
                        std::format("programs={} kernel_estimate_kb={}", start.size(), kernel >> 10));
            }
        }
        startCallables(start);
        predict();
    }
}

void CallableSpeculation::notesChanged()
{
    std::lock_guard lock(mutex);
    predict();
}

prism::material::SpeculatedSet CallableSpeculation::reset()
{
    std::lock_guard lock(mutex);
    prism::material::SpeculatedSet bet;
    bet.layout = active ? prism::material::Layout::Callables : prism::material::Layout::Kernel;
    bet.programs = std::move(started);
    started.clear();
    if (predicting && predicted) bet.kernelFeatures = predicted->kernelFeatures;
    estimate = gpu::LinkUnitEstimate();
    pending.clear();
    active = false;
    predicting = false;
    return bet;
}

} // namespace prism::device
