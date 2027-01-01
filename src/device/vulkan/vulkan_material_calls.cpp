#include "vulkan_material_calls.h"
#include "link_unit_trimmer.h"
#include "vulkan_material_calls_internal.h"
#include "vulkan_cost_profile.h"
#include "shared_compiles.h"

#include "device/gpu/acceleration_budget.h"
#include "device/gpu/gpu_device.h"
#include "device/gpu/program_set_code.h"
#include "device/gpu/hlsl_compiler.h"
#include "device/gpu/kernel_features.h"
#include "device/gpu/shader_pack.h"
#include "device/gpu/shader_sources.h"
#include "device/gpu/shader_failure.h"
#include "material/program/program_producers.h"
#include "material/program/texcoord_sets.h"
#include "core/exit_guard.h"
#include "core/load_profile.h"
#include "core/progress.h"
#include "core/numeric_locale.h"
#include "core/utf8_path.h"

#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <unistd.h>
#endif

namespace prism::device::vulkan {

const char* const kMaterialCallProfile = "lib_6_6";

namespace detail {

const char* Setting(const char* name)
{
    const char* value = std::getenv(name);
    return value && *value ? value : nullptr;
}

} // namespace detail

using namespace detail;

namespace {

using Clock = std::chrono::steady_clock;

double SecondsSince(Clock::time_point start)
{
    return std::chrono::duration<double>(Clock::now() - start).count();
}

uint32_t AlignUp(uint32_t value, uint32_t alignment) { return (value + alignment - 1) / alignment * alignment; }

const gpu::HlslStage kLibraryStage{kMaterialCallProfile, ""};

// The driver compiles the pipeline's shaders on several threads through a
// deferred operation (PRISM_VULKAN_PARALLEL_PIPELINE=0: on one thread).
bool ParallelPipelineSetting()
{
    const char* value = Setting("PRISM_VULKAN_PARALLEL_PIPELINE");
    return !value || std::strcmp(value, "0") != 0;
}


// The interface every library and the linked pipeline share. No shader uses
// ray payloads or hit attributes (the raygen shader traces with ray queries
// and calls the materials with callable data, which the interface does not
// size); the payload size is set to the callable data's (MaterialCall, 212
// bytes) anyway, as a conservative bound.
constexpr uint32_t kMaterialCallBytes = 212;
const VkRayTracingPipelineInterfaceCreateInfoKHR kLibraryInterface = [] {
    VkRayTracingPipelineInterfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_INTERFACE_CREATE_INFO_KHR,
                                                    nullptr, kMaterialCallBytes, 0};
    if (const char* value = std::getenv("PRISM_VULKAN_RAY_PAYLOAD_BYTES"); value && *value)
        info.maxPipelineRayPayloadSize = uint32_t(std::strtoul(value, nullptr, 10));
    return info;
}();

std::string SpirvDigest(std::vector<uint32_t> const& spirv)
{
    return gpu::SourceDigest(std::string(reinterpret_cast<const char*>(spirv.data()), spirv.size() * 4));
}


// Whether callables hold only their program's functions (PRISM_VULKAN_TRIM_CALLABLES=0: the whole link unit).
bool TrimCallablesSetting()
{
    const char* value = Setting("PRISM_VULKAN_TRIM_CALLABLES");
    return !value || std::strcmp(value, "0") != 0;
}

// The program a callable source names (ProgramCallableSource), for logs.
std::string ProgramTag(std::string const& source)
{
    constexpr std::string_view tag = "// MDL program ";
    if (source.compare(0, tag.size(), tag) != 0) return {};
    return ", program " + source.substr(tag.size(), source.find('\n') - tag.size());
}

void ReplaceAll(std::string& text, std::string const& from, std::string const& to)
{
    for (size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size()))
        text.replace(at, from.size(), to);
}

constexpr std::string_view kWholeDefine = "#define PRISM_MATERIAL_CALL_WHOLE 1\n";
constexpr std::string_view kEvaluateDefine = "#define PRISM_MATERIAL_CALL_EVALUATE 1\n";

std::string PartDefine(MaterialCallPart part)
{
    switch (part) {
    case MaterialCallPart::Whole: return std::string(kWholeDefine);
    case MaterialCallPart::Evaluate: return std::string(kEvaluateDefine);
    default: return std::string();
    }
}

// The second light sample's payload words (kFeatureFusedLights).
std::string FusedLightsDefine(bool fused)
{
    return fused ? "#define PRISM_FUSED_LIGHTS 1\n" : "";
}

// Callables carry the reference texture filter only for scenes that use it
// (kFeatureReferenceTextures), as the raygen shader does.
std::string ReferenceTexturesDefine(bool reference)
{
    return reference ? "" : "#define PRISM_FEATURE_REFERENCE_TEXTURES 0\n";
}

// The sampler takes no finest level (kFeatureMinLevel), as in the raygen shader.
std::string MinLevelDefine()
{
    return "#define PRISM_FEATURE_MIN_LEVEL 0\n";
}

// A callable builds the state of its own program: it fills the texture
// coordinate sets that program reads.
std::string TextureSpacesDefine(uint32_t spaces)
{
    return std::format("#define PRISM_FEATURE_TEXTURE_SPACES {}\n",
                       std::clamp<uint32_t>(spaces, 1u, uint32_t(prism::material::kMaxTextureSpaces)));
}

const char* PartName(MaterialCallPart part)
{
    switch (part) {
    case MaterialCallPart::Whole: return "whole";
    case MaterialCallPart::Evaluate: return "evaluate";
    default: return "sample";
    }
}

} // namespace

bool RaygenSource(ReorderMode reorder, uint32_t programs, bool varyingEmitters, std::string* source,
                  std::string* error, bool lightAovs, bool nestedDielectrics, uint32_t kernelFeatures)
{
    // Measurement: PRISM_VULKAN_SALT_RAYGEN=0 keeps the salt to the callables
    // (a cached raygen shader, the material shaders compiled cold).
    static const bool saltRaygen = [] {
        const char* value = std::getenv("PRISM_VULKAN_SALT_RAYGEN");
        return !value || std::string_view(value) != "0";
    }();
    std::string defines = "#define PRISM_CALL_MATERIALS 1\n" + (saltRaygen ? ShaderSaltDefine() : std::string());
    if (!nestedDielectrics) defines += "#define PRISM_NESTED_DIELECTRICS 0\n";
    if (varyingEmitters) defines += "#define PRISM_VARYING_EMITTERS 1\n";
    if (lightAovs) defines += "#define PRISM_LIGHT_AOVS 1\n";
    if (reorder == ReorderMode::Compact) {
        defines += "#define PRISM_REORDER_MATERIALS 1\n#define PRISM_REORDER_COMPACT 1\n";
    } else if (reorder == ReorderMode::Program) {
        defines += std::format("#define PRISM_REORDER_MATERIALS 1\n#define PRISM_REORDER_HINT_BITS {}u\n",
                               ReorderHintBits(programs));
    }
    defines += gpu::KernelFeatureDefines(kernelFeatures) + HardwareCullingDefine(kernelFeatures) + PersistentThreadsDefine();
    if (CallableSampleBatchesSetting()) defines += "#define PRISM_SAMPLE_BATCHES 1\n";
    // The cost profile (vulkan_cost_profile.h) is the raygen shader's: the callables
    // never contain it, and their time is seen from here.
    if (!gpu::AssembleShader("gpu/kernel.hlsl", {"gpu/vulkan"}, std::string(), source, error,
                             CostProfileActive(), (kernelFeatures & gpu::kFeatureVolumes) != 0u))
        return false;
    *source = defines + *source;
    return true;
}

size_t SplitProgramThresholdBytes()
{
    if (const char* value = Setting("PRISM_VULKAN_SPLIT_PROGRAM_KIB"))
        return size_t(std::max(0ll, std::atoll(value))) << 10;
    return size_t(1536) << 10;
}

bool SplitProgram(size_t codeBytes)
{
    return codeBytes > SplitProgramThresholdBytes();
}

std::vector<MaterialCallPart> ProgramParts(size_t codeBytes)
{
    if (SplitProgram(codeBytes)) return {MaterialCallPart::Sample, MaterialCallPart::Evaluate};
    return {MaterialCallPart::Whole};
}

MaterialCallPart CallablePart(std::string const& source)
{
    // The part's define comes within the first lines (the program tag, the salt, the tables define).
    const std::string_view head = std::string_view(source).substr(0, 512);
    if (head.find(kWholeDefine) != std::string_view::npos) return MaterialCallPart::Whole;
    if (head.find(kEvaluateDefine) != std::string_view::npos) return MaterialCallPart::Evaluate;
    return MaterialCallPart::Sample;
}

std::vector<uint32_t> CallableSlots(std::vector<std::string> const& sources)
{
    std::vector<uint32_t> slots;
    for (uint32_t i = 1; i < sources.size(); ++i) {
        const MaterialCallPart part = CallablePart(sources[i]);
        if (part == MaterialCallPart::Whole) slots.insert(slots.end(), {i, i});
        else if (part == MaterialCallPart::Sample) slots.push_back(i);
        else slots.push_back(i); // the evaluate part follows its sample part
    }
    return slots;
}

bool ProgramCallableSource(gpu::MdlProgramCode const& program, MaterialCallPart part, bool fusedLights,
                           std::string* source, std::string* error, bool referenceTextures)
{
    if (!gpu::AssembleShader("gpu/vulkan/material_callable.hlsl", {"gpu/vulkan"}, program.code, source, error))
        return false;
    *source = std::format("// MDL program {} {}\n", program.digest.substr(0, 12), PartName(part)) +
        ShaderSaltDefine() + "#define PRISM_MDL_PROGRAM_TABLES 1\n" + PartDefine(part) +
        FusedLightsDefine(fusedLights) + ReferenceTexturesDefine(referenceTextures) + MinLevelDefine() +
        TextureSpacesDefine(program.textureSpaces) + *source;
    if (const char* dir = Utf8Getenv("PRISM_GPU_DUMP_PROGRAMS"); dir && *dir)
        std::ofstream(Utf8Path(dir) /
                          std::format("program_{}_{}.hlsl", program.digest.substr(0, 12), PartName(part)),
                      std::ios::binary)
            << *source;
    return true;
}

bool MaterialCallSources(gpu::MdlShaderCode const& code, ReorderMode reorder, std::vector<std::string>* sources,
                         std::string* error, bool trim, std::vector<ProgramForm>* forms,
                         std::vector<uint32_t>* programOf)
{
    const bool fusedLights = (code.kernelFeatures & gpu::kFeatureFusedLights) != 0u;
    const bool referenceTextures = (code.kernelFeatures & gpu::kFeatureReferenceTextures) != 0u;
    sources->assign(1, std::string());
    if (forms) forms->assign(1, ProgramForm::HlslSource);
    if (programOf) programOf->assign(1, ~0u);
    if (code.perProgram) {
        const uint32_t programs = uint32_t(code.programs.size());
        if (!RaygenSource(reorder, programs, code.varyingEmitters, &(*sources)[0], error, code.lightAovs,
                          code.nestedDielectrics, code.kernelFeatures))
            return false;
        for (uint32_t p = 0; p < programs; ++p)
            for (MaterialCallPart part : ProgramParts(code.programs[p]->code.size())) {
                sources->emplace_back();
                if (forms) forms->push_back(code.programs[p]->form);
                if (programOf) programOf->push_back(p);
                if (!ProgramCallableSource(*code.programs[p], part, fusedLights, &sources->back(), error,
                                           referenceTextures))
                    return false;
            }
        return true;
    }
    const uint32_t programs = uint32_t(code.programDispatch.size());
    if (!RaygenSource(reorder, programs, code.varyingEmitters, &(*sources)[0], error, code.lightAovs,
                          code.nestedDielectrics, code.kernelFeatures))
        return false;
    const std::string salt = ShaderSaltDefine();
    // The trimmed code also decides the split, untrimmed sources included
    // (they replace trimmed ones that fail, slot for slot).
    std::optional<LinkUnitTrimmer> trimmer;
    trimmer.emplace(code.targetCode);
    const bool trimmed = trim && TrimCallablesSetting() && trimmer->valid();
    for (uint32_t p = 0; p < programs; ++p) {
        std::string mdl;
        size_t programBytes = 0;
        if (trimmer->valid()) {
            // Only this program's functions remain, and only it reaches this
            // callable: without its index in the source (function names and
            // dispatch cases), the program compiles to the same callable in
            // any material set.
            std::string dispatch = code.programDispatch[p];
            ReplaceAll(dispatch, "switch (program)", "switch (0u)");
            ReplaceAll(dispatch, std::format("case {}u:", p), "case 0u:");
            mdl = trimmer->trim(code.programDispatch[p] + code.sceneData) + dispatch + code.sceneData;
            ReplaceAll(mdl, std::format("prism_p{}_", p), "prism_p_");
            ReplaceAll(mdl, std::format("Prism material dispatch: program {} ", p), "Prism material dispatch ");
            programBytes = mdl.size();
        }
        if (!trimmed) mdl = code.targetCode + code.programDispatch[p] + code.sceneData;
        std::string assembled;
        if (!gpu::AssembleShader("gpu/vulkan/material_callable.hlsl", {"gpu/vulkan"}, mdl, &assembled, error))
            return false;
        for (MaterialCallPart part : ProgramParts(programBytes)) {
            sources->push_back(salt + PartDefine(part) + FusedLightsDefine(fusedLights) +
                               ReferenceTexturesDefine(referenceTextures) + TextureSpacesDefine(code.textureSpaces) +
                               assembled);
            if (forms) forms->push_back(ProgramForm::HlslSource);
            if (programOf) programOf->push_back(p);
            if (const char* dir = Utf8Getenv("PRISM_GPU_DUMP_PROGRAMS"); dir && *dir)
                std::ofstream(Utf8Path(dir) / std::format("callable{}_{}.hlsl", p, PartName(part)),
                              std::ios::binary)
                    << sources->back();
        }
    }
    return true;
}
// Windows resets a GPU that does not respond for 2 s (TDR, then the device
// is lost); the timeout covers drivers or systems without that reset, where a
// hung kernel would otherwise leave the process waiting forever.
static double FenceTimeoutSeconds()
{
    static const double seconds = [] {
        const char* value = Setting("PRISM_GPU_TIMEOUT_SECONDS");
        prism::ScopedCNumericLocale numericLocale;
        const double parsed = value ? std::strtod(value, nullptr) : 0.0;
        return parsed > 0.0 ? std::min(parsed, 1e6) : 60.0;
    }();
    return seconds;
}

uint64_t FenceTimeoutNanoseconds()
{
    return uint64_t(FenceTimeoutSeconds() * 1e9);
}

std::string FenceTimeoutError()
{
    return std::format("the GPU did not finish a submission within {:g} s (PRISM_GPU_TIMEOUT_SECONDS); "
                       "the device is not used again",
                       FenceTimeoutSeconds());
}

std::string DeviceLostError()
{
    return "the Vulkan device was lost earlier (device lost) and is not used again";
}

std::string DeviceLostAdvice()
{
    return "the GPU device was lost (VK_ERROR_DEVICE_LOST). The likely causes: the GPU ran out of memory (the "
           "driver paged the scene out and could not keep a submission resident), or a submission ran past the "
           "driver's timeout (on Windows a TDR: look for nvlddmkm or Display events in Event Viewer > Windows "
           "Logs > System). The device is not used again: scenes render on the CPU, or fail if the Vulkan device "
           "was requested. To keep the GPU, lower the texture budget (--gpu-texture-budget-mib), close other "
           "programs that use the GPU, or render with --device cpu";
}

// PRISM_VULKAN_SHADER_SALT=<n> changes every module's code, so DXC and the
// driver (which keeps its own cache) compile anew: cold measurements.
std::string ShaderSaltDefine()
{
    const char* value = Setting("PRISM_VULKAN_SHADER_SALT");
    // The libbsdf flags that a backend option of PRISM_MDL_HLSL_OPTIONS asks the renderer for.
    const char* options = std::getenv("PRISM_MDL_HLSL_OPTIONS");
    const std::string flags = options && std::string_view(options).find("libbsdf_flags_in_bsdf_data=on") != std::string_view::npos
        ? "#define PRISM_MDL_BSDF_FLAGS 1\n" : "";
    return flags + (value ? std::format("#define PRISM_SHADER_SALT {}u\n", std::strtoul(value, nullptr, 10) | 0x80000000u)
                          : std::string());
}

namespace {
std::atomic<bool> gSoftwareDevice{false};
}

void NoteSoftwareDevice() { gSoftwareDevice = true; }

bool HardwareCullingSetting()
{
    // On by default (images bit-identical to the shader's culling on every
    // tested scene); PRISM_VULKAN_HARDWARE_CULLING=0 culls in the shader, =1
    // in hardware on every device.
    static const int setting = [] {
        const char* value = Setting("PRISM_VULKAN_HARDWARE_CULLING");
        return value && *value == '0' ? 0 : value && *value == '1' ? 1 : -1;
    }();
    // Facing is determined in the geometry's own space, so a mirroring instance transform does not
    // change it (Vulkan specification, "Ray Face Culling" and VkGeometryInstanceFlagBitsKHR): the
    // split instances flip it with VK_GEOMETRY_INSTANCE_TRIANGLE_FLIP_FACING_BIT_KHR. Lavapipe's
    // culling did not match the shader's on such scenes, so by default a CPU implementation culls
    // in the shader.
    if (setting >= 0) return setting == 1;
    return !gSoftwareDevice.load();
}

Persistent ParsePersistentThreads(const char* value)
{
    return value && *value && *value != '0' ? Persistent::Always : Persistent::Never;
}

Persistent PersistentThreadsSetting()
{
    static const Persistent setting = ParsePersistentThreads(Setting("PRISM_VULKAN_PERSISTENT_THREADS"));
    return setting;
}

bool CallableSampleBatchesSetting()
{
    static const bool enabled = [] {
        const char* value = Setting("PRISM_VULKAN_CALLABLE_SAMPLE_BATCHES");
        return value && *value == '1';
    }();
    return enabled;
}

std::string PersistentThreadsDefine()
{
    return PersistentThreadsSetting() == Persistent::Always ? "#define PRISM_PERSISTENT_THREADS 1\n" : std::string();
}

std::string HardwareCullingDefine(uint32_t kernelFeatures)
{
    return HardwareCullingSetting() && (kernelFeatures & gpu::kFeatureCulling) != 0u
        ? "#define PRISM_HARDWARE_CULLING 1\n" : std::string();
}

CallableMode CallableModeSetting()
{
    return ParseCallableMode(Setting("PRISM_VULKAN_CALLABLES"));
}

bool ReordersCallables(bool hardware)
{
    const char* value = Setting("PRISM_VULKAN_HARDWARE_REORDER");
    if (!value || !*value) return hardware;
    return std::string_view(value) != "0";
}

size_t CallableThresholdBytes(size_t kernelBaseBytes)
{
    if (const char* value = Setting("PRISM_VULKAN_CALLABLE_THRESHOLD_KIB"))
        return size_t(std::max(0ll, std::atoll(value))) << 10;
    // The default, 320 KiB, holds for a kernel of kMeasuredBaseBytes without
    // MDL code; a larger integrator (comments included) moves the threshold
    // by its growth, so a material set keeps the path its material code takes.
    constexpr size_t kMeasuredBaseBytes = 241476;
    const size_t growth = kernelBaseBytes > kMeasuredBaseBytes ? kernelBaseBytes - kMeasuredBaseBytes : 0;
    return (size_t(320) << 10) + growth;
}

ReorderMode ReorderModeSetting()
{
    const char* value = Setting("PRISM_VULKAN_REORDER");
    if (!value) return ReorderMode::Auto;
    const std::string_view mode = value;
    if (mode == "0" || mode == "off") return ReorderMode::Off;
    if (mode == "1" || mode == "program") return ReorderMode::Program;
    if (mode == "compact") return ReorderMode::Compact;
    if (mode != "auto") {
        static std::once_flag warned;
        std::call_once(warned, [&] {
            std::cerr << "PrismRT Vulkan: unknown PRISM_VULKAN_REORDER=" << mode
                      << " (off, program, compact or auto); using auto\n";
        });
    }
    return ReorderMode::Auto;
}

ReorderMode ResolveReorderMode(bool supported, uint32_t programs, ReorderMode setting)
{
    if (!supported) return ReorderMode::Off;
    if (setting != ReorderMode::Auto) return setting;
    return programs >= kReorderByProgramMinPrograms ? ReorderMode::Program : ReorderMode::Compact;
}

uint32_t ReorderHintBits(uint32_t programs)
{
    uint32_t bits = kMinReorderHintBits;
    while ((1u << bits) < programs && bits < 16) ++bits;
    return bits;
}

const char* ReorderModeName(ReorderMode mode)
{
    switch (mode) {
    case ReorderMode::Off: return "off";
    case ReorderMode::Program: return "program";
    case ReorderMode::Compact: return "compact";
    case ReorderMode::Auto: return "auto";
    }
    return "auto";
}

bool PipelineLibrariesSetting()
{
    const char* value = Setting("PRISM_VULKAN_PIPELINE_LIBRARIES");
    return !value || std::strcmp(value, "0") != 0;
}

bool PipelineStatisticsSetting()
{
    const char* value = Setting("PRISM_VULKAN_PIPELINE_STATS");
    return value && std::strcmp(value, "0") != 0;
}

void PrintPipelineStatistics(VkDevice device, VkPipeline pipeline, std::string const& label)
{
    auto properties = reinterpret_cast<PFN_vkGetPipelineExecutablePropertiesKHR>(
        vkGetDeviceProcAddr(device, "vkGetPipelineExecutablePropertiesKHR"));
    auto statistics = reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(
        vkGetDeviceProcAddr(device, "vkGetPipelineExecutableStatisticsKHR"));
    if (!properties || !statistics) return;
    VkPipelineInfoKHR info{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
    info.pipeline = pipeline;
    uint32_t count = 0;
    const VkResult listed = properties(device, &info, &count, nullptr);
    if (listed != VK_SUCCESS || count == 0) {
        std::cerr << std::format("PrismRT Vulkan: {}: the driver reports no executables (VkResult {})\n", label,
                                 int(listed));
        return;
    }
    std::vector<VkPipelineExecutablePropertiesKHR> executables(
        count, VkPipelineExecutablePropertiesKHR{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR});
    properties(device, &info, &count, executables.data());
    for (uint32_t e = 0; e < count; ++e) {
        VkPipelineExecutableInfoKHR executable{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
        executable.pipeline = pipeline;
        executable.executableIndex = e;
        uint32_t statCount = 0;
        statistics(device, &executable, &statCount, nullptr);
        std::vector<VkPipelineExecutableStatisticKHR> stats(
            statCount, VkPipelineExecutableStatisticKHR{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
        statistics(device, &executable, &statCount, stats.data());
        std::string line = std::format("PrismRT Vulkan: {} executable {} '{}' (subgroup {}):", label, e,
                                       executables[e].name, executables[e].subgroupSize);
        for (auto const& s : stats) {
            line += std::format(" {}=", s.name);
            switch (s.format) {
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR: line += s.value.b32 ? "true" : "false"; break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR: line += std::to_string(s.value.i64); break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:
                line += std::to_string(s.value.u64);
                // NVIDIA's driver sets bit 36 of its local memory size: the
                // low word is the size in bytes, printed beside the value.
                if (s.value.u64 >> 32) line += std::format(" (low 32 bits {})", uint32_t(s.value.u64));
                break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR: line += std::format("{:.3f}", s.value.f64); break;
            default: line += "?"; break;
            }
        }
        std::cerr << line << '\n';
    }
}

MaterialCallShaders::MaterialCallShaders(VkDevice device, VkPhysicalDeviceProperties const& properties,
                                         RayTracingSupport const& support, VkPipelineLayout layout,
                                         std::string pipelineCacheTag)
    : m_device(device), m_properties(properties), m_support(support), m_layout(layout),
      m_cacheTag(std::move(pipelineCacheTag))
{
    m_createPipelines = reinterpret_cast<PFN_vkCreateRayTracingPipelinesKHR>(
        vkGetDeviceProcAddr(device, "vkCreateRayTracingPipelinesKHR"));
    m_groupStackSize = reinterpret_cast<PFN_vkGetRayTracingShaderGroupStackSizeKHR>(
        vkGetDeviceProcAddr(device, "vkGetRayTracingShaderGroupStackSizeKHR"));
    // Statistics are captured on whole pipelines only.
    m_libraries = support.pipeline && support.library && m_createPipelines && PipelineLibrariesSetting() &&
        !(support.executableStatistics && PipelineStatisticsSetting());
}

MaterialCallShaders::~MaterialCallShaders()
{
    {
        // Queued compiles are dropped; running ones finish.
        std::lock_guard lock(m_queueMutex);
        m_stopping = true;
        m_queue.clear();
    }
    m_queueReady.notify_all();
    for (auto& worker : m_workers) worker.join();
    {
        // Requests whose waiters were cancelled run to their end.
        std::lock_guard lock(m_requestMutex);
        for (auto& request : m_requests) request.wait();
    }
    {
        std::lock_guard lock(m_predictionMutex);
        for (auto& prediction : m_predictions)
            if (prediction.job.valid()) prediction.job.wait();
    }
    std::lock_guard lock(m_mutex);
    for (auto& [key, future] : m_shaders) {
        auto const& built = future.get();
        if (built && built->library) vkDestroyPipeline(m_device, built->library, nullptr);
    }
}

void MaterialCallShaders::cancel()
{
    m_cancel.store(true);
    {
        std::lock_guard lock(m_predictionMutex);
        for (auto& prediction : m_predictions) prediction.cancel->store(true);
    }
    {
        std::lock_guard lock(m_queueMutex);
        m_stopping = true;
        m_queue.clear();
    }
    m_queueReady.notify_all();
}

void MaterialCallShaders::abandonPredictions()
{
    std::lock_guard lock(m_predictionMutex);
    m_predictionsClosed = true;
    for (auto& prediction : m_predictions) prediction.cancel->store(true);
}

bool MaterialCallShaders::settleRaygen(std::string const& source)
{
    const std::string key = gpu::SourceDigest(source + gpu::HlslCompilerSignature(gpu::HlslTarget::Spirv,
                                                                                  kLibraryStage));
    std::lock_guard lock(m_predictionMutex);
    m_predictionsClosed = true;
    for (auto& prediction : m_predictions)
        if (prediction.key != key) prediction.cancel->store(true);
    return std::find(m_latestPrediction.begin(), m_latestPrediction.end(), key) != m_latestPrediction.end();
}

void MaterialCallShaders::predictRaygen(std::vector<std::string> sources)
{
    if (!m_libraries) return;
    std::vector<std::string> keys;
    for (auto const& source : sources)
        keys.push_back(gpu::SourceDigest(source + gpu::HlslCompilerSignature(gpu::HlslTarget::Spirv, kLibraryStage)));
    std::lock_guard lock(m_predictionMutex);
    if (m_predictionsClosed || m_cancel.load() || keys == m_latestPrediction) return;
    // Earlier predictions of other shaders are superseded.
    auto predicted = [&](std::string const& key) {
        return std::find(keys.begin(), keys.end(), key) != keys.end();
    };
    for (auto& prediction : m_predictions)
        if (!predicted(prediction.key)) prediction.cancel->store(true);
    m_latestPrediction = keys;
    for (size_t i = 0; i < sources.size(); ++i) {
        const bool running = std::any_of(m_predictions.begin(), m_predictions.end(), [&](Prediction const& p) {
            return p.key == keys[i] && !p.cancel->load();
        });
        if (running) continue;
        auto cancel = std::make_shared<std::atomic<bool>>(false);
        const uint32_t index = ++m_predictionCount;
        if (prism::load_profile::Enabled())
            prism::load_profile::Mark("vulkan.raygen_prediction",
                                      std::format("start={} key={}", index, keys[i].substr(0, 12)));
        auto job = std::async(std::launch::async, [this, source = std::move(sources[i]), cancel, index,
                                                   work = exit_guard::Work(exit_guard::Hosted())]() mutable {
            const exit_guard::Work running = std::move(work);
            prism::progress::Bind progressBinding(m_progress);
            prism::logging::Bind logBinding(m_logger ? m_logger : &prism::logging::Default());
#ifdef _WIN32
            // The raygen shader is usually the last shader a first scene waits
            // for: ahead of the scene loading that runs meanwhile (DXC inherits it).
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#endif
            if (request(source, true, ProgramForm::HlslSource, cancel.get())->abandoned && !m_cancel.load()) {
                ++m_predictionsAbandoned;
                if (prism::load_profile::Enabled())
                    prism::load_profile::Mark("vulkan.raygen_prediction", std::format("abandoned={}", index));
            }
        });
        m_predictions.push_back({keys[i], std::move(cancel), std::move(job)});
    }
}

void MaterialCallShaders::prefetch(std::string source, ProgramForm form)
{
    if (!m_libraries) return;
    {
        const std::string key = gpu::SourceDigest(source + gpu::HlslCompilerSignature(gpu::HlslTarget::Spirv,
                                                                                      kLibraryStage));
        std::lock_guard lock(m_mutex);
        if (m_shaders.contains(key)) return;
    }
    {
        std::lock_guard lock(m_queueMutex);
        if (m_stopping) return;
        m_queue.emplace_back(std::move(source), form);
        if (m_workers.size() < CompileThreads() && m_workers.size() < m_queue.size() + m_busy)
            m_workers.emplace_back([this] { prefetchWorker(); });
    }
    ++m_prefetched;
    m_queueReady.notify_one();
}

std::shared_future<std::shared_ptr<const ShaderBuild>> MaterialCallShaders::warmRaygen(std::string source,
                                                                                       bool lightAovs)
{
    if (!m_libraries) return {};
    std::lock_guard lock(m_requestMutex);
    if (m_cancel.load()) return {};
    std::erase_if(m_requests, [](auto const& request) {
        return request.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    });
    // No progress binding: the compile runs while the device renders, and
    // its line stays on the render, unless passes wait for it (the light
    // AOVs). The destructor waits for it.
    auto result = std::async(std::launch::async, [this, source = std::move(source), lightAovs,
                                                  log = &prism::logging::Current(),
                                                  work = exit_guard::Work(exit_guard::Hosted())]() mutable {
        const exit_guard::Work running = std::move(work);
        prism::logging::Bind logBinding(log);
        prism::progress::Scope phase(lightAovs ? m_progress : nullptr, Phase::Kernel);
        if (lightAovs && m_progress) m_progress->SetDetail(Phase::Kernel, "light AOV shader");
        return request(source, true, ProgramForm::HlslSource, m_cancel.flag());
    }).share();
    m_requests.push_back(result);
    return result;
}

void MaterialCallShaders::prefetchWorker()
{
    prism::progress::Bind progressBinding(m_progress);
    prism::logging::Bind logBinding(m_logger ? m_logger : &prism::logging::Default());
    for (;;) {
        std::string source;
        ProgramForm form = ProgramForm::HlslSource;
        {
            std::unique_lock lock(m_queueMutex);
            m_queueReady.wait(lock, [&] { return m_stopping || !m_queue.empty(); });
            if (m_stopping) return;
            source = std::move(m_queue.front().first);
            form = m_queue.front().second;
            m_queue.pop_front();
            ++m_busy;
        }
        // The exit of a host waits for a compile, and none begins after it (core/exit_guard.h).
        const exit_guard::Work work(exit_guard::Hosted());
        if (exit_guard::HostExiting()) return;
        {
            // A compile for a scene that is still loading: reported with the
            // kernel phase, which the material phase outranks meanwhile.
            progress::Scope kernel(Phase::Kernel);
            progress::Detail(Phase::Kernel, std::format("material callables ahead of the scene: {} of {}",
                                                        m_prefetchedDone.load() + 1, m_prefetched.load()));
            (void)shader(source, false, form);
        }
        ++m_prefetchedDone;
        std::lock_guard lock(m_queueMutex);
        --m_busy;
    }
}

std::shared_ptr<const ShaderBuild> MaterialCallShaders::shader(std::string const& source, bool raygen,
                                                               ProgramForm form)
{
    // Without libraries nothing reaches the driver here, and DXC stops when cancelled.
    if (!m_libraries) return request(source, raygen, form, m_cancel.flag());
    auto cancelled = [] {
        auto built = std::make_shared<ShaderBuild>();
        built->error = "preparation cancelled";
        built->abandoned = true;
        return built;
    };
    std::shared_future<std::shared_ptr<const ShaderBuild>> result;
    {
        std::lock_guard lock(m_requestMutex);
        if (m_cancel.load()) return cancelled();
        std::erase_if(m_requests, [](auto const& request) {
            return request.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        });
        result = std::async(std::launch::async, [this, source, raygen, form, model = prism::Progress::Current(),
                                                 log = &prism::logging::Current(),
                                                 work = exit_guard::Work(exit_guard::Hosted())]() mutable {
            // The exit of a host waits for a request nobody waits for too (core/exit_guard.h).
            const exit_guard::Work running = std::move(work);
            prism::progress::Bind progressBinding(model);
            prism::logging::Bind logBinding(log);
            return request(source, raygen, form, m_cancel.flag());
        }).share();
        m_requests.push_back(result);
    }
    while (result.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready)
        if (m_cancel.load()) return cancelled();
    return result.get();
}

std::shared_ptr<const ShaderBuild> MaterialCallShaders::request(std::string const& source, bool raygen,
                                                                ProgramForm form, std::atomic<bool> const* cancel)
{
    const std::string key = gpu::SourceDigest(source + gpu::HlslCompilerSignature(gpu::HlslTarget::Spirv,
                                                                                  kLibraryStage));
    const auto start = Clock::now();
    // Without libraries the SPIR-V cache is enough: nothing is kept.
    if (!m_libraries) return compile(source, raygen, form, cancel);
    for (;;) {
        std::promise<std::shared_ptr<const ShaderBuild>> promise;
        std::shared_future<std::shared_ptr<const ShaderBuild>> earlier;
        {
            std::lock_guard lock(m_mutex);
            if (auto found = m_shaders.find(key); found != m_shaders.end()) earlier = found->second;
            else m_shaders.emplace(key, promise.get_future().share());
        }
        if (earlier.valid()) {
            // Compiled (or compiling) for an earlier request: no work for this one.
            auto const& built = earlier.get();
            // An abandoned prediction (its entry is gone): this request compiles.
            if (built->abandoned && !cancel->load()) continue;
            auto reused = std::make_shared<ShaderBuild>();
            reused->library = built->library;
            reused->stackSize = built->stackSize;
            reused->error = built->error;
            reused->readySeconds = SecondsSince(start);
            reused->reused = true;
            reused->abandoned = built->abandoned;
            if (!built->error.empty() && !built->abandoned) {
                // A failed compile is tried again by the next request.
                std::lock_guard lock(m_mutex);
                m_shaders.erase(key);
            }
            return reused;
        }
        auto built = compile(source, raygen, form, cancel);
        built->readySeconds = SecondsSince(start);
        if (built->abandoned) {
            // Not remembered: before the waiters see it, so they compile anew.
            std::lock_guard lock(m_mutex);
            m_shaders.erase(key);
        }
        promise.set_value(built);
        return built;
    }
}

std::shared_ptr<ShaderBuild> MaterialCallShaders::compile(std::string const& source, bool raygen,
                                                          ProgramForm form, std::atomic<bool> const* cancel)
{
    auto built = std::make_shared<ShaderBuild>();
    const auto directory = gpu::ShaderCacheDirectory("vulkan");
    (void)form; // every program form compiles as HLSL
    const auto cached = directory /
        (gpu::SourceDigest(source + gpu::HlslCompilerSignature(gpu::HlslTarget::Spirv, kLibraryStage)) + ".spv");
    std::vector<char> bytes;
    // The pack first: it needs no compile and no cache file.
    if (!raygen || !gpu::PackedShader(source, gpu::HlslTarget::Spirv, kLibraryStage, &bytes) || !PlausibleSpirv(bytes))
        bytes = ReadCacheFile(cached);
    if (!PlausibleSpirv(bytes)) {
        if (cancel->load()) {
            built->error = "cancelled";
            built->abandoned = true;
            return built;
        }
        // Another device of this process may be compiling the same source
        // (SharedCompiles): its result serves this one too.
        struct Spirv {
            bool ok = false;
            std::vector<char> bytes;
            std::string reason;
            gpu::HlslCompileStats stats;
        };
        static SharedCompiles<Spirv> spirvCompiles;
        bool shared = false;
        const auto waitStart = Clock::now();
        std::optional<Spirv> spirv = spirvCompiles.run(
            Utf8(cached),
            [&] {
                Spirv result;
                {
                    // DXC's process counts against the same memory as the driver's
                    // compiles: the budget first, then a DXC job.
                    CompileMemorySlot memory(raygen ? DxcKernelBytes(source)
                                                    : DxcCompileBytes(source.size(), CallablePart(source)));
                    Dxc().acquire();
                    result.ok = gpu::CompileHlsl(source, gpu::HlslTarget::Spirv, directory, &result.bytes,
                                                 &result.reason, kLibraryStage, &result.stats, cancel);
                    Dxc().release();
                }
                if (result.ok && PlausibleSpirv(result.bytes))
                    WriteCacheFile(cached, result.bytes.data(), result.bytes.size());
                return result;
            },
            // A compile cancelled by its own device says nothing about this one's.
            [](Spirv const& result) { return result.ok || !gpu::HlslCancelled(result.reason); }, cancel, &shared);
        if (!spirv) {
            built->error = "cancelled";
            built->abandoned = true;
            return built;
        }
        bytes = std::move(spirv->bytes);
        if (shared) {
            if (gpu::GpuVerbose())
                std::cerr << std::format("PrismRT Vulkan: DXC {} shared, waited {:.1f} s for another device's "
                                         "compile, {} KB SPIR-V{}\n",
                                         raygen ? "raygen" : "callable", SecondsSince(waitStart),
                                         bytes.size() >> 10, ProgramTag(source));
        } else {
            built->dxcCompiled = true;
            built->dxcSeconds = spirv->stats.seconds;
            built->dxcPeakBytes = spirv->stats.peakBytes;
            if (gpu::GpuVerbose())
                std::cerr << std::format("PrismRT Vulkan: DXC {} {:.1f} s, peak {} MiB, {} KB SPIR-V{}\n",
                                         raygen ? "raygen" : "callable", spirv->stats.seconds,
                                         spirv->stats.peakBytes >> 20, bytes.size() >> 10, ProgramTag(source));
        }
        if (!spirv->ok || !PlausibleSpirv(bytes)) {
            built->error =
                (raygen ? std::string("raygen shader: ") : std::string("material callable: ")) + spirv->reason;
            built->abandoned = !spirv->ok && gpu::HlslCancelled(spirv->reason);
            return built;
        }
    }
    built->spirv.resize(bytes.size() / 4);
    std::memcpy(built->spirv.data(), bytes.data(), bytes.size());
    // Never hand the driver a module its compiler may not survive.
    if (std::string limit = DriverSpirvLimitError(bytes.size(), raygen ? "raygen shader" : "material callable");
        !limit.empty()) {
        built->error = limit + ProgramTag(source);
        return built;
    }
    if (!m_libraries) return built;
    // Nobody waits for the library of a cancelled device (or an abandoned prediction).
    if (cancel->load() || exit_guard::HostExiting()) {
        built->error = "cancelled";
        built->abandoned = true;
        return built;
    }

    // The library: one stage, one general group.
    VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    moduleInfo.codeSize = bytes.size();
    moduleInfo.pCode = built->spirv.data();
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(m_device, &moduleInfo, nullptr, &module) != VK_SUCCESS) {
        built->error = "cannot create a ray tracing shader module";
        return built;
    }
    VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stage.stage = raygen ? VK_SHADER_STAGE_RAYGEN_BIT_KHR : VK_SHADER_STAGE_CALLABLE_BIT_KHR;
    stage.module = module;
    stage.pName = raygen ? "raygen" : "material";
    VkRayTracingShaderGroupCreateInfoKHR group{VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR};
    group.type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
    group.generalShader = 0;
    group.closestHitShader = VK_SHADER_UNUSED_KHR;
    group.anyHitShader = VK_SHADER_UNUSED_KHR;
    group.intersectionShader = VK_SHADER_UNUSED_KHR;
    VkRayTracingPipelineCreateInfoKHR info{VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR};
    info.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
    info.stageCount = 1;
    info.pStages = &stage;
    info.groupCount = 1;
    info.pGroups = &group;
    info.maxPipelineRayRecursionDepth = 1;
    info.pLibraryInterface = &kLibraryInterface;
    info.layout = m_layout;
    const auto cacheFile = directory / (SpirvDigest(built->spirv) + "-lib-" + m_cacheTag + ".vkpc");
    size_t loaded = 0;
    uint64_t recordedStack = 0;
    VkPipelineCache cache = LoadPipelineCache(m_device, m_properties, cacheFile, &loaded, &recordedStack);
    built->driverCacheHit = loaded > 0;
    std::optional<CommitSampler> commit;
    VkResult result;
    {
        // A pipeline cache hit compiles nothing: no share of the budget.
        std::optional<CompileMemorySlot> slot;
        if (!built->driverCacheHit) slot.emplace(DriverCompileBytes(bytes.size()));
        if (gpu::GpuVerbose()) commit.emplace();
        const auto start = Clock::now();
        SimulatedDriverDelay();
        result = m_createPipelines(m_device, VK_NULL_HANDLE, cache, 1, &info, nullptr, &built->library);
        built->driverSeconds = SecondsSince(start);
    }
    const int64_t commitBytes = commit ? commit->stop() : 0;
    vkDestroyShaderModule(m_device, module, nullptr);
    if (result == VK_SUCCESS) {
        // This device's entry point (a function-local static held the first
        // VkDevice's for every later device of the process).
        const uint64_t reported = m_groupStackSize
            ? m_groupStackSize(m_device, built->library, 0, VK_SHADER_GROUP_SHADER_GENERAL_KHR) : 0;
        built->stackSize = std::max(reported, recordedStack);
        if (gpu::GpuVerbose() && reported < recordedStack)
            std::cerr << std::format("PrismRT Vulkan: {} library reports a {} B stack, {} B when it was compiled\n",
                                     raygen ? "raygen" : "callable", reported, recordedStack);
    }
    // The stack size is stored with the cache data, also when only it changed.
    StorePipelineCache(m_device, cache, cacheFile, built->stackSize != recordedStack ? 0 : loaded,
                       result == VK_SUCCESS, built->stackSize);
    if (gpu::GpuVerbose())
        std::cerr << std::format("PrismRT Vulkan: library {} {:.2f} s{}, stack {} B, {} KB SPIR-V, commit +{} MiB{}\n",
                                 raygen ? "raygen" : "callable", built->driverSeconds,
                                 built->driverCacheHit ? " (pipeline cache)" : "", built->stackSize,
                                 bytes.size() >> 10, commitBytes >> 20, ProgramTag(source));
    if (result != VK_SUCCESS) {
        built->library = VK_NULL_HANDLE;
        built->error = std::format("cannot create a {} pipeline library (VkResult {})",
                                   raygen ? "raygen" : "callable", int(result));
    }
    return built;
}

MaterialCallPipeline::MaterialCallPipeline(VkDevice device, VkPhysicalDevice physical,
                                           RayTracingSupport const& support, std::string pipelineCacheTag)
    : m_device(device), m_physical(physical), m_support(support), m_cacheTag(std::move(pipelineCacheTag))
{
    m_createPipelines = reinterpret_cast<PFN_vkCreateRayTracingPipelinesKHR>(
        vkGetDeviceProcAddr(device, "vkCreateRayTracingPipelinesKHR"));
    m_groupHandles = reinterpret_cast<PFN_vkGetRayTracingShaderGroupHandlesKHR>(
        vkGetDeviceProcAddr(device, "vkGetRayTracingShaderGroupHandlesKHR"));
    m_traceRays = reinterpret_cast<PFN_vkCmdTraceRaysKHR>(vkGetDeviceProcAddr(device, "vkCmdTraceRaysKHR"));
    m_setStackSize = reinterpret_cast<PFN_vkCmdSetRayTracingPipelineStackSizeKHR>(
        vkGetDeviceProcAddr(device, "vkCmdSetRayTracingPipelineStackSizeKHR"));
    m_groupStackSize = reinterpret_cast<PFN_vkGetRayTracingShaderGroupStackSizeKHR>(
        vkGetDeviceProcAddr(device, "vkGetRayTracingShaderGroupStackSizeKHR"));
    m_createDeferred = reinterpret_cast<PFN_vkCreateDeferredOperationKHR>(
        vkGetDeviceProcAddr(device, "vkCreateDeferredOperationKHR"));
    m_destroyDeferred = reinterpret_cast<PFN_vkDestroyDeferredOperationKHR>(
        vkGetDeviceProcAddr(device, "vkDestroyDeferredOperationKHR"));
    m_deferredConcurrency = reinterpret_cast<PFN_vkGetDeferredOperationMaxConcurrencyKHR>(
        vkGetDeviceProcAddr(device, "vkGetDeferredOperationMaxConcurrencyKHR"));
    m_deferredResult = reinterpret_cast<PFN_vkGetDeferredOperationResultKHR>(
        vkGetDeviceProcAddr(device, "vkGetDeferredOperationResultKHR"));
    m_joinDeferred = reinterpret_cast<PFN_vkDeferredOperationJoinKHR>(
        vkGetDeviceProcAddr(device, "vkDeferredOperationJoinKHR"));
}

VkResult MaterialCallPipeline::createPipeline(VkRayTracingPipelineCreateInfoKHR const& info, VkPipelineCache cache,
                                              bool allowParallel)
{
    VkDeferredOperationKHR deferred = VK_NULL_HANDLE;
    const bool parallel = allowParallel && ParallelPipelineSetting() && m_createDeferred && m_destroyDeferred &&
        m_deferredConcurrency && m_deferredResult && m_joinDeferred &&
        m_createDeferred(m_device, nullptr, &deferred) == VK_SUCCESS;
    VkResult result = m_createPipelines(m_device, parallel ? deferred : VK_NULL_HANDLE, cache, 1, &info, nullptr,
                                        &m_pipeline);
    if (!parallel) return result;
    if (result == VK_OPERATION_DEFERRED_KHR) {
        // Every joining thread compiles shaders until the driver has none left.
        const uint32_t workers = std::clamp(m_deferredConcurrency(m_device, deferred), 1u,
                                            std::max(1u, std::thread::hardware_concurrency()));
        m_report.pipelineThreads = workers;
        tbb::parallel_for(0u, workers, [&](uint32_t) {
            while (m_joinDeferred(m_device, deferred) == VK_THREAD_IDLE_KHR) std::this_thread::yield();
        });
        result = m_deferredResult(m_device, deferred);
    } else if (result == VK_OPERATION_NOT_DEFERRED_KHR) {
        result = VK_SUCCESS;
    }
    m_destroyDeferred(m_device, deferred, nullptr);
    return result;
}

MaterialCallPipeline::~MaterialCallPipeline()
{
    if (m_pipeline) vkDestroyPipeline(m_device, m_pipeline, nullptr);
    if (m_table) vkDestroyBuffer(m_device, m_table, nullptr);
    if (m_tableMemory) {
        vkFreeMemory(m_device, m_tableMemory, nullptr);
        if (m_allocations) m_allocations->release();
    }
}

bool MaterialCallPipeline::build(gpu::MdlShaderCode const& code, VkPipelineLayout layout, ReorderMode reorder,
                                 MaterialCallShaders& shaderSet, std::string* error)
{
    if (!m_createPipelines || !m_groupHandles || !m_traceRays) {
        if (error) *error = "ray tracing pipeline functions unavailable";
        return false;
    }
    std::vector<std::string> sources;
    std::vector<ProgramForm> forms;
    std::vector<uint32_t> programOf;
    if (!MaterialCallSources(code, reorder, &sources, error, true, &forms, &programOf)) return false;
    // The raygen prediction ends: whether it compiled this raygen shader early.
    m_report.raygenPredictions = shaderSet.predictions();
    m_report.raygenPredicted = shaderSet.settleRaygen(sources[0]);
    const uint32_t callables = uint32_t(sources.size() - 1);
    m_slots = CallableSlots(sources);
    m_report.programs = uint32_t(m_slots.size() / 2);
    m_report.libraries = shaderSet.libraries();
    progress::Detail(Phase::Kernel, std::format("compiling {} material callables", callables));
    if (gpu::GpuVerbose())
        std::cerr << std::format("PrismRT Vulkan: preparing {} material callables for {} programs ({} DXC jobs, {} "
                                 "compile threads, {})\n", callables, m_report.programs, DxcJobs(), CompileThreads(),
                                 shaderSet.libraries() ? "pipeline libraries" : "one pipeline");
    // The raygen shader (usually compiling since the materials loaded, when
    // the prediction was right) compiles alongside the callables.
    std::vector<std::shared_ptr<const ShaderBuild>> shaders(sources.size());
    std::atomic<size_t> done{0};
    const auto start = Clock::now();
    Clock::time_point raygenReady = start, callablesReady = start;
    std::mutex readyMutex;
    tbb::task_arena arena{int(CompileThreads())};
    arena.execute([&] {
        tbb::parallel_for(size_t(0), sources.size(), size_t(1), [&](size_t i) {
            shaders[i] = shaderSet.shader(sources[i], i == 0, forms[i]);
            std::lock_guard lock(readyMutex);
            (i == 0 ? raygenReady : callablesReady) = Clock::now();
            if (i > 0) progress::Detail(Phase::Kernel, std::format("material callable {} of {}", ++done, callables));
        });
    });
    // The device goes away: its shaders finish (or not) without this pipeline.
    if (shaderSet.cancelled()) {
        if (error) *error = "preparation cancelled";
        return false;
    }
    // A trimmed callable that does not compile (a reference the trimming
    // missed) compiles again with the whole link unit.
    std::vector<std::string> full;
    for (size_t i = 1; i < sources.size() && !code.perProgram; ++i) {
        if (shaders[i]->error.empty()) continue;
        if (full.empty() && !MaterialCallSources(code, reorder, &full, error, false)) return false;
        if (full[i] == sources[i]) continue;
        gpu::ReportShaderFailure(std::format("PrismRT Vulkan: material callable {} failed and compiles with the whole "
                                             "link unit instead: {}",
                                             i - 1, shaders[i]->error),
                                 gpu::ShaderFailureEffect::Recovered);
        shaders[i] = shaderSet.shader(full[i], false);
    }
    m_report.raygenWaitSeconds = std::max(0.0, std::chrono::duration<double>(raygenReady - callablesReady).count());
    m_report.shadersSeconds = SecondsSince(start);
    for (size_t i = 0; i < shaders.size(); ++i) {
        ShaderBuild const& s = *shaders[i];
        if (!s.error.empty()) {
            if (error) *error = s.error;
            return false;
        }
        if (i == 0) {
            m_report.raygenCompiled = s.dxcCompiled;
            m_report.raygenSeconds = s.dxcSeconds;
            m_report.raygenPeakBytes = s.dxcPeakBytes;
            m_report.raygenDriverSeconds = s.driverSeconds;
            continue;
        }
        if (s.dxcCompiled) ++m_report.compiled;
        if (s.reused) {
            ++m_report.reused;
            m_report.reusedWaitSeconds = std::max(m_report.reusedWaitSeconds, s.readySeconds);
        }
        m_report.dxcMaxSeconds = std::max(m_report.dxcMaxSeconds, s.dxcSeconds);
        m_report.dxcPeakBytes = std::max(m_report.dxcPeakBytes, s.dxcPeakBytes);
        if (s.driverSeconds > 0.0) {
            ++m_report.librariesCompiled;
            if (s.driverCacheHit) ++m_report.librariesCached;
        }
        m_report.driverMaxSeconds = std::max(m_report.driverMaxSeconds, s.driverSeconds);
        m_report.driverSumSeconds += s.driverSeconds;
    }
    progress::Detail(Phase::Kernel, "creating the Vulkan ray tracing pipeline");
    // The link (or the whole pipeline's compile) cannot be interrupted.
    if (shaderSet.cancelled()) {
        if (error) *error = "preparation cancelled";
        return false;
    }
    const bool created = shaderSet.libraries() ? link(shaders, layout, error) : createMonolithic(shaders, layout, error);
    if (created && gpu::GpuVerbose()) {
        auto stackSize = reinterpret_cast<PFN_vkGetRayTracingShaderGroupStackSizeKHR>(
            vkGetDeviceProcAddr(m_device, "vkGetRayTracingShaderGroupStackSizeKHR"));
        if (stackSize) {
            VkDeviceSize callableMax = 0;
            for (uint32_t g = 1; g < shaders.size(); ++g)
                callableMax = std::max(callableMax,
                                       stackSize(m_device, m_pipeline, g, VK_SHADER_GROUP_SHADER_GENERAL_KHR));
            std::cerr << std::format("PrismRT Vulkan: stack raygen {} B, largest callable {} B\n",
                                     stackSize(m_device, m_pipeline, 0, VK_SHADER_GROUP_SHADER_GENERAL_KHR),
                                     callableMax);
        }
    }
    return created && createBindingTable(uint32_t(shaders.size()), error);
}

bool MaterialCallPipeline::link(std::vector<std::shared_ptr<const ShaderBuild>> const& shaders,
                                VkPipelineLayout layout, std::string* error)
{
    // Groups of the linked pipeline follow the libraries: raygen, then the programs in order.
    std::vector<VkPipeline> libraries;
    for (auto const& s : shaders) libraries.push_back(s->library);
    VkPipelineLibraryCreateInfoKHR libraryInfo{VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR};
    libraryInfo.libraryCount = uint32_t(libraries.size());
    libraryInfo.pLibraries = libraries.data();
    // The stack size is set at each launch from the libraries' sizes (the
    // default formula of the spec for a raygen shader calling callables, with
    // no hit shaders: raygen + 2 x the largest callable), the largest each
    // library ever reported, rather than left to the linked pipeline's default.
    const bool dynamicStack = m_setStackSize && m_groupStackSize;
    const VkDynamicState stackState = VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR;
    VkPipelineDynamicStateCreateInfo dynamicState{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamicState.dynamicStateCount = 1;
    dynamicState.pDynamicStates = &stackState;
    VkRayTracingPipelineCreateInfoKHR info{VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR};
    info.maxPipelineRayRecursionDepth = 1;
    info.pLibraryInfo = &libraryInfo;
    info.pLibraryInterface = &kLibraryInterface;
    info.pDynamicState = dynamicStack ? &dynamicState : nullptr;
    info.layout = layout;
    const auto start = Clock::now();
    const VkResult result = m_createPipelines(m_device, VK_NULL_HANDLE, VK_NULL_HANDLE, 1, &info, nullptr,
                                              &m_pipeline);
    m_report.pipelineSeconds = SecondsSince(start);
    if (result != VK_SUCCESS) {
        m_pipeline = VK_NULL_HANDLE;
        if (error) *error = std::format("cannot link the ray tracing pipeline (VkResult {})", int(result));
        return false;
    }
    if (dynamicStack) {
        uint64_t raygen = std::max(shaders[0]->stackSize,
                                   m_groupStackSize(m_device, m_pipeline, 0, VK_SHADER_GROUP_SHADER_GENERAL_KHR));
        uint64_t callable = 0;
        for (uint32_t g = 1; g < shaders.size(); ++g)
            callable = std::max({callable, shaders[g]->stackSize,
                                 m_groupStackSize(m_device, m_pipeline, g, VK_SHADER_GROUP_SHADER_GENERAL_KHR)});
        m_stackSize = uint32_t(std::min<uint64_t>(raygen + 2 * callable, UINT32_MAX));
        m_dynamicStack = true;
    }
    return true;
}

bool MaterialCallPipeline::createMonolithic(std::vector<std::shared_ptr<const ShaderBuild>> const& shaders,
                                            VkPipelineLayout layout, std::string* error)
{
    std::vector<VkShaderModule> shaderModules(shaders.size(), VK_NULL_HANDLE);
    std::vector<VkPipelineShaderStageCreateInfo> stages(shaders.size());
    std::vector<VkRayTracingShaderGroupCreateInfoKHR> groups(shaders.size());
    std::string digests;
    bool created = true;
    for (size_t i = 0; i < shaders.size(); ++i) {
        auto const& spirv = shaders[i]->spirv;
        VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        moduleInfo.codeSize = spirv.size() * 4;
        moduleInfo.pCode = spirv.data();
        created = created && vkCreateShaderModule(m_device, &moduleInfo, nullptr, &shaderModules[i]) == VK_SUCCESS;
        digests += SpirvDigest(spirv);
        stages[i] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[i].stage = i == 0 ? VK_SHADER_STAGE_RAYGEN_BIT_KHR : VK_SHADER_STAGE_CALLABLE_BIT_KHR;
        stages[i].module = shaderModules[i];
        stages[i].pName = i == 0 ? "raygen" : "material";
        groups[i] = {VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR};
        groups[i].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
        groups[i].generalShader = uint32_t(i);
        groups[i].closestHitShader = VK_SHADER_UNUSED_KHR;
        groups[i].anyHitShader = VK_SHADER_UNUSED_KHR;
        groups[i].intersectionShader = VK_SHADER_UNUSED_KHR;
    }
    auto destroyModules = [&] {
        for (VkShaderModule m : shaderModules)
            if (m) vkDestroyShaderModule(m_device, m, nullptr);
    };
    if (!created) {
        destroyModules();
        if (error) *error = "cannot create the ray tracing shader modules";
        return false;
    }
    const bool statistics = m_support.executableStatistics && PipelineStatisticsSetting();
    VkRayTracingPipelineCreateInfoKHR info{VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR};
    info.flags = statistics ? VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR : 0;
    info.stageCount = uint32_t(stages.size());
    info.pStages = stages.data();
    info.groupCount = uint32_t(groups.size());
    info.pGroups = groups.data();
    // Intersection uses ray queries; the raygen shader never calls TraceRay.
    info.maxPipelineRayRecursionDepth = 1;
    info.layout = layout;

    // The driver translates every shader here; keep its result for later runs.
    const auto cacheFile = gpu::ShaderCacheDirectory("vulkan") /
        (gpu::SourceDigest(digests + (statistics ? "|stats" : "")) + "-" + m_cacheTag + ".vkpc");
    size_t loaded = 0;
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(m_physical, &properties);
    VkPipelineCache cache = LoadPipelineCache(m_device, properties, cacheFile, &loaded);
    m_report.pipelineCacheHit = loaded > 0;
    // The driver compiles the shaders on the threads that join the deferred
    // operation: on one thread when their compiles together would exceed the
    // compile memory budget (CompileMemorySlot), holding the largest one's share.
    uint64_t together = 0;
    size_t largest = 0;
    for (auto const& s : shaders) {
        together += DriverCompileBytes(s->spirv.size() * 4);
        largest = std::max(largest, s->spirv.size() * 4);
    }
    const bool parallel = m_report.pipelineCacheHit || together <= DriverMemoryBudget();
    std::optional<CompileMemorySlot> slot;
    if (!m_report.pipelineCacheHit) slot.emplace(DriverCompileBytes(largest));
    const auto start = Clock::now();
    CommitSampler commit;
    const VkResult result = createPipeline(info, cache, parallel);
    slot.reset();
    m_report.pipelineCommitBytes = commit.stop();
    m_report.pipelineSeconds = SecondsSince(start);
    destroyModules();
    StorePipelineCache(m_device, cache, cacheFile, loaded, result == VK_SUCCESS);
    if (result != VK_SUCCESS) {
        m_pipeline = VK_NULL_HANDLE;
        if (error) *error = std::format("cannot create the ray tracing pipeline (VkResult {})", int(result));
        return false;
    }
    if (statistics) PrintPipelineStatistics(m_device, m_pipeline, "callable pipeline");
    return true;
}

bool MaterialCallPipeline::createBindingTable(uint32_t groups, std::string* error)
{
    auto const& p = m_support.properties;
    const uint32_t handleSize = p.shaderGroupHandleSize;
    const uint32_t stride = AlignUp(handleSize, p.shaderGroupHandleAlignment);
    const uint32_t callableOffset = AlignUp(stride, p.shaderGroupBaseAlignment);
    // Callable slot c runs group m_slots[c]: a whole program fills both its slots.
    const uint32_t callables = uint32_t(m_slots.size());
    const VkDeviceSize bytes = VkDeviceSize(callableOffset) + VkDeviceSize(std::max(callables, 1u)) * stride +
        p.shaderGroupBaseAlignment; // room to align the base address
    std::vector<uint8_t> handles(size_t(groups) * handleSize);
    if (m_groupHandles(m_device, m_pipeline, 0, groups, handles.size(), handles.data()) != VK_SUCCESS) {
        if (error) *error = "cannot read the shader group handles";
        return false;
    }
    VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bufferInfo.size = bytes;
    bufferInfo.usage = VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (vkCreateBuffer(m_device, &bufferInfo, nullptr, &m_table) != VK_SUCCESS) {
        if (error) *error = "cannot create the shader binding table";
        return false;
    }
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(m_device, m_table, &requirements);
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(m_physical, &memory);
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = ~0u;
    for (uint32_t i = 0; i < memory.memoryTypeCount && type == ~0u; ++i)
        if ((requirements.memoryTypeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & wanted) == wanted)
            type = i;
    VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.pNext = &flags;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = type;
    if (m_allocations && !m_allocations->acquire()) {
        if (error) *error = m_allocations->limitError();
        return false;
    }
    if (type == ~0u || gpu::SimulateAllocationFailure() ||
        vkAllocateMemory(m_device, &allocation, nullptr, &m_tableMemory) != VK_SUCCESS) {
        m_tableMemory = VK_NULL_HANDLE;
        if (m_allocations) m_allocations->release();
        if (error) *error = gpu::AllocationError("cannot allocate the shader binding table", allocation.allocationSize);
        return false;
    }
    vkBindBufferMemory(m_device, m_table, m_tableMemory, 0);
    VkBufferDeviceAddressInfo addressInfo{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    addressInfo.buffer = m_table;
    const VkDeviceAddress address = vkGetBufferDeviceAddress(m_device, &addressInfo);
    const VkDeviceAddress base = (address + p.shaderGroupBaseAlignment - 1) /
        p.shaderGroupBaseAlignment * p.shaderGroupBaseAlignment;
    void* mapped = nullptr;
    vkMapMemory(m_device, m_tableMemory, 0, VK_WHOLE_SIZE, 0, &mapped);
    auto* table = static_cast<uint8_t*>(mapped) + (base - address);
    std::memcpy(table, handles.data(), handleSize);
    for (uint32_t c = 0; c < callables; ++c)
        std::memcpy(table + callableOffset + c * stride, handles.data() + size_t(m_slots[c]) * handleSize,
                    handleSize);
    vkUnmapMemory(m_device, m_tableMemory);
    m_raygen = {base, stride, stride};
    m_callables = callables ? VkStridedDeviceAddressRegionKHR{base + callableOffset, stride,
                                                              VkDeviceSize(callables) * stride}
                            : VkStridedDeviceAddressRegionKHR{};
    return true;
}

void MaterialCallPipeline::trace(VkCommandBuffer commands, uint32_t width, uint32_t height) const
{
    const VkStridedDeviceAddressRegionKHR none{};
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, m_pipeline);
    if (m_dynamicStack) m_setStackSize(commands, m_stackSize);
    m_traceRays(commands, &m_raygen, &none, &none, &m_callables, width, height, 1);
}

} // namespace prism::device::vulkan
