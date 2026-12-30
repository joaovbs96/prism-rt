// The Vulkan device's material programs and pipelines: the compute kernel
// (assembly, compile, the too-large and kernel-set markers), the planner's
// view of the device, the material set's plan (prepareMaterials), and the
// compute or callable pipeline (compilePipeline, buildCallablePipeline).

#include "vulkan_device.h"
#include "vulkan_device_impl.h"
#include "vulkan_material_calls.h"
#include "vulkan_speculation.h"
#include "vulkan_cost_profile.h"

#include "device/gpu/link_unit.h"
#include "device/gpu/program_set_cache.h"
#include "device/gpu/kernel_features.h"
#include "device/gpu/hlsl_compiler.h"
#include "device/gpu/shader_sources.h"
#include "device/gpu/shader_failure.h"
#include "core/exit_guard.h"
#include "core/progress.h"
#include "core/load_profile.h"
#include "core/utf8_path.h"
#include "material/program/program_producers.h"
#include "material/program/planner.h"

#include "vulkan_api.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace prism::device {

// kernelFeatures: the kernel features compiled in (kernel_features.h). The
// size thresholds compare kernels with every feature, the source as it was
// before features, so a material set takes the same path whatever its scene.
// costProfile: the cost profile variant (vulkan_cost_profile.h); the size
// decisions use the kernel without it. form: MdlShaderCode::form of mdlCode.
bool AssembleVulkanKernel(std::string const& mdlCode, std::string* source, std::string* error, bool lightAovs,
                          uint64_t kernelFeatures, bool costProfile, prism::material::ProgramForm form)
{
    if (!gpu::AssembleShader("gpu/kernel.hlsl", {"gpu/vulkan"}, mdlCode, source, error, costProfile,
                             (kernelFeatures & gpu::kFeatureVolumes) != 0u))
        return false;
    // Programs translated alone keep their own resource tables in the kernel
    // (per-program layout).
    const bool tables = form != prism::material::ProgramForm::HlslSource;
    *source = vulkan::ShaderSaltDefine() + (tables ? "#define PRISM_MDL_PROGRAM_TABLES 1\n" : "") +
        (lightAovs ? "#define PRISM_LIGHT_AOVS 1\n" : "") +
        gpu::KernelFeatureDefines(kernelFeatures) + vulkan::HardwareCullingDefine(kernelFeatures) +
        vulkan::PersistentThreadsDefine() + "#define PRISM_SAMPLE_BATCHES 1\n" + *source;
    return true;
}

// The marker of a compute kernel DXC could not compile within its memory limit.
static std::filesystem::path TooLargeMarker(std::string const& source)
{
    return gpu::ShaderCacheDirectory("vulkan") /
        (gpu::SourceDigest(source + gpu::HlslCompilerSignature(gpu::HlslTarget::Spirv)) + ".too-large");
}

// The cached SPIR-V of a compute kernel's source.
static std::filesystem::path KernelSpirvFile(std::string const& source)
{
    return gpu::ShaderCacheDirectory("vulkan") / (gpu::SourceDigest(source) + ".spv");
}

// PRISM_VULKAN_BACKGROUND_KERNEL=0 (diagnostics): every scene waits for its kernel.
static bool BackgroundKernelSetting()
{
    static const bool enabled = [] {
        const char* value = std::getenv("PRISM_VULKAN_BACKGROUND_KERNEL");
        return !(value && std::string_view(value) == "0");
    }();
    return enabled;
}

bool CompileVulkanKernel(std::string const& mdlCode, std::vector<uint32_t>* spirv, std::string* error,
                         uint32_t programCount, bool lightAovs, std::atomic<bool> const* cancel,
                         uint64_t kernelFeatures, prism::material::ProgramForm form)
{
    std::string source;
    if (!AssembleVulkanKernel(mdlCode, &source, error, lightAovs, kernelFeatures, vulkan::CostProfileActive(), form))
        return false;
    const auto cacheDirectory = gpu::ShaderCacheDirectory("vulkan");
    const auto cached = KernelSpirvFile(source);
    std::vector<char> bytes = vulkan::ReadCacheFile(cached);
    if (!vulkan::PlausibleSpirv(bytes)) {
        // A kernel that failed to compile fails again: do not retry it every frame.
        static std::mutex failedMutex;
        static std::unordered_map<std::string, std::string> failed;
        const std::string key = Utf8(cached);
        {
            std::lock_guard lock(failedMutex);
            if (auto found = failed.find(key); found != failed.end()) {
                if (error) *error = found->second;
                return false;
            }
        }
        // A kernel too large for DXC stays too large for the same compiler:
        // a marker in the cache skips the minutes-long attempt next time.
        const auto tooLarge = TooLargeMarker(source);
        const char* retry = std::getenv("PRISM_VULKAN_RETRY_LARGE");
        if (std::ifstream marker{tooLarge}; marker && !(retry && *retry && *retry != '0')) {
            std::string reason;
            std::getline(marker, reason);
            if (error)
                *error = reason + " (remembered from an earlier run; PRISM_VULKAN_RETRY_LARGE=1 tries again)";
            std::lock_guard lock(failedMutex);
            failed[key] = error ? *error : reason;
            return false;
        }
        std::cerr << std::format("PrismRT Vulkan: compiling the GPU kernel{} ({} MDL programs, {} KB of HLSL{}); this "
                                 "happens once per material set\n", lightAovs ? " with light AOVs" : "",
                                 programCount, source.size() >> 10,
                                 kernelFeatures == gpu::kAllKernelFeatures
                                     ? std::string()
                                     : ", without " + gpu::AbsentKernelFeatures(kernelFeatures));
        progress::Detail(Phase::Kernel, std::format("DXC to SPIR-V, {} MDL programs, {} KB HLSL",
                                                    programCount, source.size() >> 10));
        std::string reason;
        const bool compiled = gpu::CompileHlsl(source, gpu::HlslTarget::Spirv, cacheDirectory, &bytes, &reason, {},
                                               nullptr, cancel);
        if (!compiled) {
            // A cancelled compile says nothing about the kernel: not remembered.
            if (gpu::HlslCancelled(reason)) {
                if (error) *error = reason;
                return false;
            }
            if (gpu::HlslTooLarge(reason)) std::ofstream(tooLarge) << reason << '\n';
            if (error) *error = reason;
            std::lock_guard lock(failedMutex);
            failed[key] = reason;
            return false;
        }
        std::error_code ignored;
        std::filesystem::remove(tooLarge, ignored);
        if (!vulkan::PlausibleSpirv(bytes)) {
            if (error) *error = "DXC produced no valid SPIR-V";
            return false;
        }
        vulkan::WriteCacheFile(cached, bytes.data(), bytes.size());
    }
    spirv->resize(bytes.size() / 4);
    std::memcpy(spirv->data(), bytes.data(), bytes.size());
    return true;
}

// The compute kernel without MDL code, in bytes (the part of a kernel's size
// that does not depend on the materials).
size_t KernelBaseBytes()
{
    static const size_t bytes = [] {
        std::string source;
        return AssembleVulkanKernel(std::string(), &source, nullptr) ? source.size() : size_t(0);
    }();
    return bytes;
}

// The marker of a material set whose compute kernel was built, by its
// programs, the kernel without materials and the compiler
// (PRISM_VULKAN_CALLABLES=prefer: such a set takes the kernel again, whose
// compiled code is in the caches unless its kernel features differ). A hint
// only, like the too-large marker: a stale one costs a compile, not an error.
static std::filesystem::path KernelSetMarker(std::vector<std::shared_ptr<const gpu::MdlProgramCode>> const& programs)
{
    static const std::string base = [] {
        std::string source;
        return AssembleVulkanKernel(std::string(), &source, nullptr) ? gpu::SourceDigest(source) : std::string();
    }();
    std::vector<std::string> digests;
    for (auto const& program : programs)
        if (program && program->success) digests.push_back(program->digest);
    if (digests.empty() || base.empty()) return {};
    std::sort(digests.begin(), digests.end());
    digests.erase(std::unique(digests.begin(), digests.end()), digests.end());
    std::string key = "prism-kernel-set 1|" + base + "|" + gpu::HlslCompilerSignature(gpu::HlslTarget::Spirv);
    for (auto const& digest : digests) key += "|" + digest;
    return gpu::ShaderCacheDirectory("vulkan") / (gpu::SourceDigest(key) + ".kernel-set");
}

prism::material::DeviceMaterialCaps VulkanDevice::ExpectedMaterialCaps()
{
    prism::material::DeviceMaterialCaps caps;
    caps.device = "vulkan";
    return caps;
}

// What the planner (material/program/planner.h) knows of this device and the settings.
prism::material::DeviceMaterialCaps PlannerCaps(bool callables, bool reorders)
{
    prism::material::DeviceMaterialCaps caps = VulkanDevice::ExpectedMaterialCaps();
    caps.callables = callables;
    caps.reordersCallables = reorders;
    caps.kernelThresholdBytes = vulkan::CallableThresholdBytes(KernelBaseBytes());
    return caps;
}

prism::material::PlannerPolicy PlannerPolicySetting(bool callables)
{
    prism::material::PlannerPolicy policy;
    policy.callables = callables ? vulkan::CallableModeSetting() : vulkan::CallableMode::Never;
    return policy;
}

bool VulkanDevice::Impl::prepareMaterials(std::shared_ptr<const gpu::MdlShaderCode>* result, bool* compile,
                                          std::string* error, bool keep)
{
    auto const start = Clock::now();
    progress::Scope kernelPhase(Phase::Kernel);
    progress::Detail(Phase::Kernel, "generating MDL shader code");
    speculated = speculation->reset();
    // Material sets that certainly use callables take the per-program layout,
    // whose callables compiled ahead (CallableSpeculation); the others the
    // link unit, which decides between the compute kernel and callables
    // exactly (compilePipeline).
    // The decisions: prism::material::PlanProgramSet (material/program/planner.h).
    const auto& caps = materialCaps;
    const auto policy = PlannerPolicySetting(rayTracing.pipeline);
    using prism::material::Layout;
    const size_t materialCount = data->mdlMaterials.size();
    prism::material::ProgramSetFacts facts;
    kernelSetMarker.clear();
    const char* layoutSetting = std::getenv("PRISM_VULKAN_PROGRAM_LAYOUT");
    // PRISM_VULKAN_PROGRAM_LAYOUT=0 (diagnostics): the link unit for every material set.
    facts.layoutRule = !(layoutSetting && std::string_view(layoutSetting) == "0");
    if (facts.layoutRule && vulkan::CallableFallback(policy.callables) && materialCount > 0) {
        const auto programs = gpu::ProgramCodes(data->mdlMaterials);
        facts.kernelEstimateBytes = KernelBaseBytes() + gpu::EstimatedLinkUnitBytes(programs);
        // The distinct programs (as the link unit merges them) and those that sample images.
        std::unordered_set<std::string_view> digests;
        for (auto const& program : programs)
            if (program && program->success && digests.insert(program->digest).second) {
                ++facts.programs;
                if (gpu::ProgramUsesImages(*program)) ++facts.imagePrograms;
            }
        kernelSetMarker = KernelSetMarker(programs);
        if (policy.callables == vulkan::CallableMode::Prefer && !kernelSetMarker.empty()) {
            std::error_code ignored;
            facts.kernelBuiltBefore = std::filesystem::exists(kernelSetMarker, ignored);
        }
    }
    const size_t estimate = facts.kernelEstimateBytes;
    layoutShape = prism::material::ShapeOf(caps, facts.programs, facts.imagePrograms);
    const std::string previousReason = programPlan.layoutReason;
    programPlan = prism::material::PlanProgramSet(materialCount, caps, policy, facts);
    // The MDL compute kernel: from the programs translated alone (the layout
    // rule's estimate translated them on the worker pool) instead of
    // translating the set again as one link unit;
    // PRISM_VULKAN_KERNEL_FROM_PROGRAMS=0 (diagnostics): the link unit.
    std::shared_ptr<const gpu::MdlShaderCode> programKernel;
    if (programPlan.layout == Layout::Kernel && facts.layoutRule) {
        const char* fromPrograms = std::getenv("PRISM_VULKAN_KERNEL_FROM_PROGRAMS");
        if (!(fromPrograms && std::string_view(fromPrograms) == "0")) {
            std::string why;
            programKernel = gpu::CachedProgramKernelCode(data->mdlMaterials, &why);
            if (!programKernel && gpu::GpuVerbose())
                std::cerr << "PrismRT Vulkan: the kernel's MDL code as one link unit (" << why << ")\n";
        }
    }
    const auto shared = programKernel ? programKernel
                      : programPlan.layout == Layout::Kernel
                          ? gpu::CachedMdlShaderCode(data->mdlMaterials)
                          : gpu::CachedProgramShaderCode(data->mdlMaterials);
    if (const char* check = std::getenv("PRISM_VULKAN_CHECK_ESTIMATE"); check && *check == '1' && estimate) {
        // Diagnostics: the estimate against the link unit's kernel.
        auto linkUnit = gpu::CachedMdlShaderCode(data->mdlMaterials);
        std::string source;
        if (AssembleVulkanKernel(linkUnit->code, &source, nullptr, false, gpu::kAllKernelFeatures, false,
                                 linkUnit->form))
            std::cerr << std::format("PrismRT Vulkan: kernel estimate {} KB, link unit kernel {} KB ({} programs)\n",
                                     estimate >> 10, source.size() >> 10, linkUnit->programCount);
    }
    gpu::MdlShaderCode const& code = *shared;
    // Materials whose GPU code failed render as invalid here, not on the CPU.
    gpu::ReportMaterialCodeFailures("PrismRT Vulkan: ", code, logger, progressModel);
    gpu::ApplyMdlShaderCode(*data, code);
    mdlTextureCount = uint32_t(data->mdlTextures.size());
    // The material code is immutable: the same code keeps its buffers (an
    // edit of lights only).
    const bool keepBuffers = keep && shared == uploadedMaterialCode && buffers[kSlotArgumentBlocks].buffer &&
        buffers[kSlotRoData].buffer;
    if (keepBuffers) {
        totalBuffersKept += 2;
    } else {
        uploadedMaterialCode.reset();
        if (!upload(kSlotArgumentBlocks, code.argumentBlocks.data(), code.argumentBlocks.size()) ||
            !upload(kSlotRoData, code.roData.data(), code.roData.size())) {
            if (error) *error = "cannot allocate the materials' buffers";
            return false;
        }
        uploadedMaterialCode = shared;
        totalBufferUploads += 2;
    }
    prism::load_profile::Mark("vulkan.mdl_code",
        std::format("mdl_code_s={:.3f} translate_s={:.3f} programs={} layout={} kernel_estimate_kb={} "
                    "image_programs={} reorders={}",
                    SecondsSince(start), code.translateSeconds, code.programCount,
                    code.perProgram ? "programs" : "link_unit", estimate >> 10, facts.imagePrograms,
                    caps.reordersCallables ? 1 : 0));
    // The kernel features the scene may use (kernel_features.h): the others
    // are compiled out of the kernel or raygen shader. An edit that turns
    // one on (an analytic light added, a material given a cutout) builds
    // the pipeline again.
    const uint64_t features = gpu::SceneKernelFeatures(*data, code, streamScene && !data->images.empty()) |
        gpu::ForcedKernelFeatures();
    if (keyedCode != shared) {
        keyedCode = shared;
        keyedPrograms.clear();
        for (auto const& program : code.programs) keyedPrograms.push_back(prism::material::ProgramKeyOf(program->digest));
        // The link unit has no programs of its own: one key for its code.
        if (code.programs.empty() && code.success) keyedPrograms.push_back(prism::material::ProgramKeyOf(code.code));
    }
    prism::material::SealProgramSet(programPlan, keyedPrograms, features);
    // The same generated code and features (an edit that kept the materials
    // and the features) keep their pipeline.
    *compile = !(shared == pipelineBase && pipelineCode && pipelineCode->kernelFeatures == features &&
                 pipeline != VK_NULL_HANDLE && (!interim || interimAllowed));
    // Callables kept in place of the planned kernel stay the layout.
    if (!*compile && callables && programPlan.layout == Layout::Kernel)
        prism::material::MoveToCallables(programPlan, previousReason);
    publishPlanCounts(true);
    if (*compile) {
        pipeline = VK_NULL_HANDLE;
        pipelineCode = nullptr;
        callables = nullptr;
        interim = false;
        pipelineBase = shared;
        if (gpu::GpuVerbose())
            std::cerr << "PrismRT Vulkan: kernel features: without " << gpu::AbsentKernelFeatures(features) << '\n';
        if (features == gpu::kAllKernelFeatures) {
            *result = shared;
        } else {
            auto variant = std::make_shared<gpu::MdlShaderCode>(*shared);
            variant->kernelFeatures = features;
            *result = variant;
        }
    } else {
        *result = pipelineCode;
    }
    return true;
}

void VulkanDevice::Impl::publishPlanCounts(bool newSet)
{
    std::lock_guard lock(planCountsMutex);
    const uint64_t sets = planCounts.sets + (newSet ? 1 : 0);
    planCounts = prism::material::CountsOf(programPlan);
    planCounts.sets = sets;
    planCounts.speculationMisses = speculationMisses;
}

void VulkanDevice::Impl::notePlanOutcome()
{
    // Interim callables are not the planned layout: there is nothing to compare.
    if (interim) return;
    const std::string miss = prism::material::SpeculationMiss(speculated, programPlan);
    if (!miss.empty()) ++speculationMisses;
    publishPlanCounts(false);
    if (!prism::load_profile::Enabled()) return;
    auto const& key = programPlan.key.digest;
    prism::load_profile::Mark("plan.set",
        std::format("key={:016x}{:016x} layout={} programs={} kernel_features={:#x} speculated={}", key[0], key[1],
                    prism::material::LayoutName(programPlan.layout), programPlan.programs.size(),
                    programPlan.kernelFeatures, prism::material::LayoutName(speculated.layout)));
    if (!miss.empty())
        prism::load_profile::Mark("plan.speculation_miss", std::format("count={} part={}", speculationMisses, miss));
}

bool VulkanDevice::Impl::compilePipeline(std::shared_ptr<const gpu::MdlShaderCode> const& shared,
                                         std::string* error)
{
    auto const start = Clock::now();
    progress::Scope kernelPhase(Phase::Kernel);
    gpu::MdlShaderCode const& code = *shared;
    auto const generated = start;
    if (cancelled.load()) {
        if (error) *error = "preparation cancelled";
        return false;
    }
    if (!code.lightAovs) {
        // The callable pipeline sets it again (buildCallablePipeline).
        std::lock_guard lock(kernelCompilingMutex);
        callableBase.reset();
    }
    if (code.perProgram) {
        if (!code.lightAovs) cancelKernelJob();
        return buildCallablePipeline(shared, programPlan.layoutReason, error);
    }
    // Callables a kernel of programs translated alone falls back to: its
    // per-program layout, with the kernel's features (CallableFallbackCode).
    const std::shared_ptr<const gpu::MdlShaderCode> callableCode = gpu::CallableFallbackCode(shared);
    // All but the smallest material sets use the callable pipeline: above the
    // size threshold (vulkan_material_calls.h), when DXC was found unable to
    // compile the kernel, or when it fails now for lack of memory.
    const vulkan::CallableMode callableMode = rayTracing.pipeline ? vulkan::CallableModeSetting()
                                                                  : vulkan::CallableMode::Never;
    {
        // The exact rule: prism::material::KernelTakesCallables (layout_rules.h).
        std::string source;
        const bool assemble = vulkan::CallableFallback(callableMode);
        const size_t kernelBytes =
            assemble && AssembleVulkanKernel(code.code, &source, nullptr, code.lightAovs) ? source.size() : 0;
        const size_t threshold = vulkan::CallableThresholdBytes(KernelBaseBytes());
        std::string reason = prism::material::KernelTakesCallables(
            callableMode, kernelBytes, threshold, [&] {
                const char* retry = std::getenv("PRISM_VULKAN_RETRY_LARGE");
                const bool retryLarge = retry && *retry && *retry != '0';
                return !retryLarge && std::filesystem::exists(TooLargeMarker(source));
            }, layoutShape);
        if (reason.empty())
            if (std::string kept = prism::material::KernelKeptBySize(layoutShape, kernelBytes, threshold);
                !kept.empty()) {
                std::cerr << std::format("PrismRT Vulkan: {} KB kernel above the {} KB threshold kept ({})\n",
                                         kernelBytes >> 10, threshold >> 10, kept);
                prism::load_profile::Mark("plan.kernel_kept", std::format("kernel_kb={} reason={}",
                                                                           kernelBytes >> 10, kept));
            }
        if (!reason.empty()) {
            if (!code.lightAovs) cancelKernelJob();
            prism::material::MoveToCallables(programPlan, reason);
            publishPlanCounts(false);
            return buildCallablePipeline(callableCode, reason, error);
        }
    }
    if (!code.lightAovs) {
        const bool aovs = expectLightAovs.load();
        if (interimAllowed && BackgroundKernelSetting() && callableMode == vulkan::CallableMode::Auto &&
            code.programCount > 0 && !(kernelCached(code, false) && (!aovs || kernelCached(code, true)))) {
            startKernelJob(shared);
            constexpr const char* why = "the compute kernel compiles in the background";
            std::string failure;
            const bool callablesFirst = raygenBeforeKernel(*callableCode);
            if (callablesFirst && buildCallablePipeline(callableCode, why, &failure)) {
                kernelCode = shared;
                interim = true;
                prism::material::MoveToCallables(programPlan, why);
                publishPlanCounts(false);
                return true;
            }
            if (callablesFirst && !cancelled.load())
                gpu::ReportShaderFailure("PrismRT Vulkan: " + failure + "; waiting for the compute kernel",
                                         gpu::ShaderFailureEffect::Recovered, logger, progressModel);
        }
        // A kernel already compiling in the background is not compiled twice.
        if (!waitKernelJob(code)) {
            if (error) *error = "preparation cancelled";
            return false;
        }
    }
    // The compute kernel: raygen predictions are not needed and would only
    // compete with its compile (and hold up the device's destruction).
    if (callableShaders) callableShaders->abandonPredictions();
    // Frames will ask for the light AOVs: their variant's SPIR-V compiles on
    // its own thread alongside this kernel's (DXC runs on one core per compile).
    if (!code.lightAovs) {
        {
            std::lock_guard lock(kernelCompilingMutex);
            kernelCompiling = shared;
        }
        if (expectLightAovs.load() && !cancelled.load()) startAovSpirv(shared);
    }
    std::vector<uint32_t> spirv;
    progress::Detail(Phase::Kernel, "SPIR-V kernel");
    const bool kernelCompiled = CompileVulkanKernel(code.code, &spirv, error, code.programCount, code.lightAovs,
                                                    cancelled.flag(), code.kernelFeatures, code.form);
    if (!code.lightAovs) {
        std::lock_guard lock(kernelCompilingMutex);
        kernelCompiling.reset();
    }
    if (!kernelCompiled) {
        if (vulkan::CallableFallback(callableMode) && error && gpu::HlslTooLarge(*error)) {
            prism::material::MoveToCallables(programPlan, "the kernel is too large for DXC");
            publishPlanCounts(false);
            return buildCallablePipeline(callableCode, programPlan.layoutReason, error);
        }
        return false;
    }
    if (std::string limit = vulkan::DriverSpirvLimitError(spirv.size() * 4, "compute kernel"); !limit.empty()) {
        if (vulkan::CallableFallback(callableMode)) {
            prism::material::MoveToCallables(programPlan, limit);
            publishPlanCounts(false);
            return buildCallablePipeline(callableCode, limit, error);
        }
        if (error) *error = limit;
        return false;
    }
    auto const compiled = Clock::now();
    if (!createKernelPipeline(std::move(spirv), nullptr, &pipeline, error)) {
        pipeline = VK_NULL_HANDLE;
        return false;
    }
    pipelineCode = shared;
    noteKernelBuilt(kernelSetMarker);
    prism::load_profile::Mark("vulkan.pipeline",
        std::format("callables=0 spirv_s={:.3f} pipeline_s={:.3f} programs={}",
                    std::chrono::duration<double>(compiled - generated).count(), SecondsSince(compiled),
                    code.programCount));
    if (gpu::GpuVerbose())
        std::cerr << std::format("PrismRT Vulkan: shader setup {:.1f} s (SPIR-V {:.1f} s, pipeline {:.1f} s)\n",
                                 SecondsSince(start), std::chrono::duration<double>(compiled - generated).count(),
                                 SecondsSince(compiled));
    return true;
}

std::filesystem::path VulkanDevice::Impl::kernelPipelineCacheFile(std::string const& key) const
{
    // A pipeline created with statistics keeps its own cache file: a driver
    // may report no statistics for a pipeline it takes from a cache made without them.
    const bool statistics = rayTracing.executableStatistics && vulkan::PipelineStatisticsSetting();
    return gpu::ShaderCacheDirectory("vulkan") / (key + "-" + pipelineCacheTag + (statistics ? "-stats" : "") + ".vkpc");
}

bool VulkanDevice::Impl::createKernelPipeline(std::vector<uint32_t> spirv, std::atomic<bool> const* cancel,
                                              VkPipeline* out, std::string* error)
{
    auto stopped = [&] { return cancelled.load() || (cancel && cancel->load()); };
    const std::string key = gpu::SourceDigest(std::string(reinterpret_cast<const char*>(spirv.data()), spirv.size() * 4));
    {
        std::lock_guard lock(pipelinesMutex);
        if (auto found = pipelines.find(key); found != pipelines.end()) {
            *out = found->second;
            return true;
        }
    }
    // The driver's compile below cannot be interrupted: not started once cancelled.
    if (stopped()) {
        if (error) *error = "preparation cancelled";
        return false;
    }
    progress::Detail(Phase::Kernel, "creating the Vulkan pipeline");
    const bool statistics = rayTracing.executableStatistics && vulkan::PipelineStatisticsSetting();
    // The driver compiles the SPIR-V to GPU code, which takes seconds for a
    // large kernel: its result is kept next to the SPIR-V for later runs.
    const auto pipelineCacheFile = kernelPipelineCacheFile(key);
    // Every driver call of the compile runs on its own thread (DriverCompile;
    // a driver may also hold the shader module or pipeline cache creation
    // while it compiles another pipeline, such as a raygen prediction): a cancel
    // stops the wait below, not the compile, which then still stores its
    // pipeline cache data (written whole) and destroys its pipeline.
    auto job = std::make_shared<DriverCompile>();
    {
        std::lock_guard lock(driverMutex);
        std::erase_if(driverCompiles, [](auto& entry) {
            bool done;
            {
                std::lock_guard jobLock(entry.first->mutex);
                done = entry.first->done;
            }
            if (done) entry.second.join();
            return done;
        });
        driverCompiles.emplace_back(job, std::thread([job, device = device, layout = pipelineLayout, statistics,
                                                      properties = deviceProperties, pipelineCacheFile,
                                                      spirv = std::move(spirv),
                                                      work = exit_guard::Work(exit_guard::Hosted())]() mutable {
            // The exit of a host waits for an abandoned compile too (core/exit_guard.h).
            const exit_guard::Work running = std::move(work);
            VkPipeline created = VK_NULL_HANDLE;
            VkResult result = VK_ERROR_INITIALIZATION_FAILED;
            VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            moduleInfo.codeSize = spirv.size() * 4;
            moduleInfo.pCode = spirv.data();
            VkShaderModule module = VK_NULL_HANDLE;
            const bool moduleCreated = vkCreateShaderModule(device, &moduleInfo, nullptr, &module) == VK_SUCCESS;
            std::vector<char> cacheData;
            VkPipelineCache pipelineCache = VK_NULL_HANDLE;
            if (moduleCreated) {
                cacheData = vulkan::ReadCacheFile(pipelineCacheFile);
                if (!vulkan::PipelineCacheDataMatches(cacheData, properties)) cacheData.clear();
                VkPipelineCacheCreateInfo cacheInfo{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
                cacheInfo.initialDataSize = cacheData.size();
                cacheInfo.pInitialData = cacheData.empty() ? nullptr : cacheData.data();
                if (vkCreatePipelineCache(device, &cacheInfo, nullptr, &pipelineCache) != VK_SUCCESS) {
                    // Data the driver rejects outright: start empty.
                    cacheInfo.initialDataSize = 0;
                    cacheInfo.pInitialData = nullptr;
                    if (vkCreatePipelineCache(device, &cacheInfo, nullptr, &pipelineCache) != VK_SUCCESS)
                        pipelineCache = VK_NULL_HANDLE;
                }
                VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
                if (statistics) info.flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
                info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
                info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
                info.stage.module = module;
                info.stage.pName = "main";
                info.layout = layout;
                std::optional<vulkan::CompileMemorySlot> slot;
                if (cacheData.empty()) slot.emplace(vulkan::DriverCompileBytes(spirv.size() * 4));
                // PRISM_LOAD_PROFILE: the driver's part ("abandoned" once a cancel stopped waiting).
                prism::load_profile::Scope profile("vulkan.kernel_driver");
                vulkan::SimulatedDriverDelay();
                result = vkCreateComputePipelines(device, pipelineCache, 1, &info, nullptr, &created);
                std::lock_guard lock(job->mutex);
                if (job->abandoned) profile.detail("abandoned");
            }
            if (module) vkDestroyShaderModule(device, module, nullptr);
            if (pipelineCache) {
                size_t size = 0;
                if (result == VK_SUCCESS && vkGetPipelineCacheData(device, pipelineCache, &size, nullptr) == VK_SUCCESS &&
                    size > 0 && size != cacheData.size()) {
                    std::vector<char> data(size);
                    if (vkGetPipelineCacheData(device, pipelineCache, &size, data.data()) == VK_SUCCESS)
                        vulkan::WriteCacheFile(pipelineCacheFile, data.data(), size);
                }
                vkDestroyPipelineCache(device, pipelineCache, nullptr);
            }
            std::lock_guard lock(job->mutex);
            job->done = true;
            job->moduleFailed = !moduleCreated;
            if (job->abandoned) {
                if (created) vkDestroyPipeline(device, created, nullptr);
            } else {
                job->result = result;
                job->pipeline = created;
            }
            job->changed.notify_all();
        }));
    }
    VkResult result;
    VkPipeline pipeline = VK_NULL_HANDLE;
    {
        std::unique_lock lock(job->mutex);
        while (!job->done) {
            if (stopped()) {
                job->abandoned = true;
                prism::load_profile::Mark("vulkan.kernel_abandoned");
                if (error) *error = "preparation cancelled";
                return false;
            }
            job->changed.wait_for(lock, std::chrono::milliseconds(5));
        }
        result = job->result;
        pipeline = job->pipeline;
        if (job->moduleFailed) {
            if (error) *error = "cannot create the shader module";
            return false;
        }
    }
    if (result != VK_SUCCESS) {
        if (error) *error = std::string("cannot create the compute pipeline: ") + ResultText(result);
        return false;
    }
    if (statistics) vulkan::PrintPipelineStatistics(device, pipeline, "compute kernel");
    std::lock_guard lock(pipelinesMutex);
    pipelines[key] = pipeline;
    *out = pipeline;
    return true;
}

bool VulkanDevice::Impl::kernelCached(gpu::MdlShaderCode const& code, bool lightAovs)
{
    std::string source;
    if (!AssembleVulkanKernel(code.code, &source, nullptr, lightAovs, code.kernelFeatures, vulkan::CostProfileActive(),
                              code.form))
        return false;
    const std::vector<char> spirv = vulkan::ReadCacheFile(KernelSpirvFile(source));
    if (!vulkan::PlausibleSpirv(spirv)) return false;
    const std::string key = gpu::SourceDigest(std::string(spirv.data(), spirv.size()));
    {
        std::lock_guard lock(pipelinesMutex);
        if (pipelines.contains(key)) return true;
    }
    return vulkan::PipelineCacheDataMatches(vulkan::ReadCacheFile(kernelPipelineCacheFile(key)), deviceProperties);
}

// The same kernel: value edits make new code objects with the same source.
static bool SameKernel(gpu::MdlShaderCode const& a, gpu::MdlShaderCode const& b)
{
    return &a == &b || (a.kernelFeatures == b.kernelFeatures && a.form == b.form && a.code == b.code);
}

void VulkanDevice::Impl::startKernelJob(std::shared_ptr<const gpu::MdlShaderCode> const& code)
{
    const bool aovs = expectLightAovs.load();
    // Finished jobs too: a kernel that failed is not compiled again for the same materials.
    if (kernelJob && !kernelJob->cancel.load() && SameKernel(*kernelJob->code, *code) &&
        (kernelJob->lightAovs || !aovs || !kernelJob->done.load() || !kernelJob->ok))
        return;
    cancelKernelJob();
    auto job = std::make_shared<KernelJob>();
    job->code = code;
    job->lightAovs = aovs;
    {
        std::lock_guard lock(kernelJobMutex);
        kernelJob = job;
        if (cancelled.load()) job->cancel.store(true);
    }
    // No progress binding: the device renders meanwhile, and its line stays on the render.
    kernelWorkers.Start(job, [this, job, marker = kernelSetMarker, log = &prism::logging::Current()] {
        prism::logging::Bind logBinding(log);
        prism::load_profile::Scope profile("vulkan.background_kernel");
        try {
            gpu::MdlShaderCode const& kernel = *job->code;
            auto spirv = [&](bool variant, std::vector<uint32_t>* words, std::string* error) {
                if (!CompileVulkanKernel(kernel.code, words, error, kernel.programCount, variant, &job->cancel,
                                         kernel.kernelFeatures, kernel.form))
                    return false;
                const std::string limit = vulkan::DriverSpirvLimitError(words->size() * 4, "compute kernel");
                if (!limit.empty()) {
                    *error = limit;
                    job->tooLarge.store(true);
                }
                return limit.empty();
            };
            // DXC runs on one core per compile: the light AOV variant's beside the kernel's.
            std::vector<uint32_t> words, aovWords;
            std::string aovError;
            std::future<bool> variant;
            if (job->lightAovs)
                variant = std::async(std::launch::async, [&] {
                    prism::logging::Bind bind(log);
                    return spirv(true, &aovWords, &aovError);
                });
            job->ok = spirv(false, &words, &job->error) &&
                createKernelPipeline(std::move(words), &job->cancel, &job->kernel, &job->error);
            if (variant.valid() && !variant.get() && job->ok) {
                job->ok = false;
                job->error = aovError;
            }
            if (job->ok && job->lightAovs)
                job->ok = createKernelPipeline(std::move(aovWords), &job->cancel, &job->aovKernel, &job->error);
            if (job->ok) noteKernelBuilt(marker);
        } catch (std::exception const& e) {
            job->ok = false;
            job->error = e.what();
        }
        profile.detail(job->cancel.load() ? "cancelled" : job->ok ? "ready" : "failed");
        job->done.store(true);
    });
}

void VulkanDevice::Impl::cancelKernelJob()
{
    std::lock_guard lock(kernelJobMutex);
    if (kernelJob) kernelJob->cancel.store(true);
    kernelJob.reset();
}

bool VulkanDevice::Impl::waitKernelJob(gpu::MdlShaderCode const& code)
{
    if (kernelJob && !SameKernel(*kernelJob->code, code)) cancelKernelJob();
    // Its pipeline, or its failure, is then found as after any earlier compile.
    while (kernelJob && !kernelJob->done.load()) {
        if (cancelled.load()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return !cancelled.load();
}

bool VulkanDevice::Impl::raygenBeforeKernel(gpu::MdlShaderCode const& code)
{
    // Cached for most scenes; otherwise it takes about as long as the kernel, and still
    // finishes for later scenes.
    const auto raygen = warmRaygen(code, false);
    while (raygen.valid() && raygen.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready) {
        if (cancelled.load()) break;
        if (kernelJob->done.load() && kernelJob->ok) return false;
    }
    return true;
}

void VulkanDevice::Impl::takeBackgroundKernel()
{
    if (!interim || !kernelJob || !kernelJob->done.load() || dirty.load() || unusable(nullptr)) return;
    auto const job = kernelJob;
    if (job->cancel.load()) return;
    if (!job->ok) {
        // The callables stay, for as long as the front end allows them.
        if (std::exchange(job->reported, true)) return;
        const bool tooLarge = job->tooLarge.load() || gpu::HlslTooLarge(job->error);
        prism::material::MoveToCallables(programPlan, tooLarge ? job->error : "the compute kernel failed to compile");
        if (tooLarge)
            std::cerr << "PrismRT Vulkan: " << job->error << "; the scene keeps its callable shaders\n";
        else
            gpu::ReportShaderFailure("PrismRT Vulkan: " + job->error + "; the scene keeps its callable shaders",
                                     gpu::ShaderFailureEffect::Recovered, logger, progressModel);
        return;
    }
    if (expectLightAovs.load() && !job->aovKernel) {
        // Asked for since the job started: the kernel waits for its variant.
        startKernelJob(kernelCode);
        return;
    }
    interim = false;
    pipeline = job->kernel;
    callables = nullptr;
    pipelineCode = kernelCode;
    aovPipeline = job->aovKernel;
    aovCallables = nullptr;
    aovBase = job->aovKernel ? pipelineCode : nullptr;
    {
        std::lock_guard lock(kernelCompilingMutex);
        callableBase.reset();
    }
    programPlan.layout = prism::material::Layout::Kernel;
    programPlan.layoutReason.clear();
    prism::material::SealProgramSet(programPlan, programPlan.programs, pipelineCode->kernelFeatures);
    publishPlanCounts(false);
    prism::load_profile::Mark("vulkan.kernel_swap");
    if (gpu::GpuVerbose()) std::cerr << "PrismRT Vulkan: the compute kernel replaces the interim callable shaders\n";
}

bool VulkanDevice::Impl::buildCallablePipeline(std::shared_ptr<const gpu::MdlShaderCode> const& shared,
                                               std::string const& reason, std::string* error)
{
    gpu::MdlShaderCode const& code = *shared;
    auto const start = Clock::now();
    const vulkan::ReorderMode reorder = vulkan::ResolveReorderMode(rayTracing.reorder, code.programCount);
    std::string identity = code.code;
    if (code.perProgram)
        for (auto const& program : code.programs) identity += "|" + program->digest;
    const std::string key = gpu::SourceDigest(identity) + (code.perProgram ? "|programs" : "") +
        (reorder != vulkan::ReorderMode::Off ? std::string("|reorder-") + vulkan::ReorderModeName(reorder) : "") +
        (code.varyingEmitters ? "|emitters" : "") + (code.lightAovs ? "|aovs" : "") +
        (code.nestedDielectrics ? "|nested" : "") +
        (code.kernelFeatures != gpu::kAllKernelFeatures ? "|features" + gpu::KernelFeatureText(code.kernelFeatures) : "");
    std::cerr << std::format("PrismRT Vulkan: {} MDL programs as callable shaders ({}){}{}{}\n", code.programCount,
                             reason,
                             reorder == vulkan::ReorderMode::Off       ? ""
                             : reorder == vulkan::ReorderMode::Compact ? ", warps compacted"
                                                                       : ", reordered by program",
                             code.lightAovs ? ", with light AOVs" : "",
                             code.kernelFeatures == gpu::kAllKernelFeatures
                                 ? std::string()
                                 : ", raygen without " + gpu::AbsentKernelFeatures(code.kernelFeatures));
    auto found = callablePipelines.find(key);
    if (found == callablePipelines.end()) {
        auto built = std::make_unique<vulkan::MaterialCallPipeline>(device, physical, rayTracing, pipelineCacheTag);
        built->countAllocations(&allocations);
        if (!built->build(code, pipelineLayout, reorder, *callableShaders, error)) {
            if (error) *error = "callable material pipeline: " + *error;
            return false;
        }
        found = callablePipelines.emplace(key, std::move(built)).first;
        auto const& r = found->second->report();
        prism::load_profile::Mark("vulkan.pipeline",
            std::format("callables=1 libraries={} programs={} dxc_compiled={} shaders_s={:.3f} dxc_max_s={:.3f} "
                        "driver_max_s={:.3f} driver_sum_s={:.3f} libraries_compiled={} libraries_cached={} "
                        "raygen_dxc={} raygen_dxc_s={:.3f} raygen_driver_s={:.3f} raygen_wait_s={:.3f} "
                        "pipeline_s={:.3f} total_s={:.3f} layout={} reused={} reused_wait_s={:.3f} "
                        "raygen_predicted={} raygen_predictions={}",
                        r.libraries ? 1 : 0, r.programs, r.compiled, r.shadersSeconds, r.dxcMaxSeconds,
                        r.driverMaxSeconds, r.driverSumSeconds, r.librariesCompiled, r.librariesCached,
                        r.raygenCompiled ? 1 : 0, r.raygenSeconds, r.raygenDriverSeconds, r.raygenWaitSeconds,
                        r.pipelineSeconds, SecondsSince(start), code.perProgram ? "programs" : "link_unit",
                        r.reused, r.reusedWaitSeconds, r.raygenPredicted ? 1 : 0, r.raygenPredictions));
        if (gpu::GpuVerbose())
            std::cerr << std::format(
                "PrismRT Vulkan: callable pipeline {:.2f} s: {} programs, {} DXC compiles (slowest {:.1f} s, peak {} "
                "MiB), shaders {:.2f} s; raygen {}{}, waited {:.2f} s; {} {:.3f} s{}\n",
                SecondsSince(start), r.programs, r.compiled, r.dxcMaxSeconds, r.dxcPeakBytes >> 20, r.shadersSeconds,
                r.raygenCompiled ? std::format("DXC {:.1f} s", r.raygenSeconds) : std::string("ready"),
                r.raygenPredictions == 0 ? ", not predicted"
                : r.raygenPredicted      ? std::format(", predicted ({} predictions)", r.raygenPredictions)
                                         : std::format(", mispredicted ({} predictions)", r.raygenPredictions),
                r.raygenWaitSeconds,
                r.libraries ? std::format("{} libraries compiled ({} from pipeline caches, slowest {:.2f} s, sum "
                                          "{:.2f} s), link", r.librariesCompiled, r.librariesCached,
                                          r.driverMaxSeconds, r.driverSumSeconds)
                            : std::string("driver pipeline"),
                r.pipelineSeconds,
                r.libraries ? std::string()
                            : std::format(" ({}, {} threads, +{} MiB commit)",
                                          r.pipelineCacheHit ? "pipeline cache hit" : "no pipeline cache",
                                          r.pipelineThreads, r.pipelineCommitBytes >> 20));
    }
    callables = found->second.get();
    pipeline = callables->pipeline();
    pipelineCode = shared;
    if (!code.lightAovs) {
        {
            std::lock_guard lock(kernelCompilingMutex);
            callableBase = shared;
        }
        // Frames will ask for the light AOVs: their variant's raygen shader
        // compiles in the background, so that the frame that first needs the
        // variant does not compile it inside its render call (a viewport
        // could not stop it there), and the device renders meanwhile.
        if (expectLightAovs.load() && !cancelled.load()) warmLightAovs(shared);
    }
    return true;
}

} // namespace prism::device
