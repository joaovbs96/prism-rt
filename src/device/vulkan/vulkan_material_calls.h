#pragma once

// The Vulkan device's material path: a ray tracing pipeline
// (VK_KHR_ray_tracing_pipeline) whose raygen shader runs the shared
// integrator and whose callable shaders are the MDL programs, one each,
// compiled separately. The raygen shader calls a program through CallShader
// with a MaterialCall payload (shaders/gpu/material/material_call.hlsl) instead of
// inlining every program; with shader execution reordering
// (VK_NV_ray_tracing_invocation_reorder) threads are regrouped by program
// first. Intersection stays in inline ray queries, as in the compute kernel.
//
// With VK_KHR_pipeline_library every shader is its own pipeline library,
// compiled once per device and kept: the raygen shader the loading scene is
// predicted to use compiles in the background while its materials load, a
// scene compiles only the callables no earlier scene had, and its pipeline
// links them.

#include "core/exit_guard.h"
#include "core/internal_export.h"
#include "device/gpu/kernel_features.h"
#include "device/gpu/resource_limits.h"
#include "core/progress.h"
#include "material/program/layout_rules.h"
#include "material/program/material_program.h"
#include "renderer/logger.h"

#include "vulkan_api.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace prism::material {
struct MdlShaderCode;
struct MdlProgramCode;
}
namespace prism::device::gpu {
using prism::material::MdlProgramCode;
using prism::material::MdlShaderCode;
}

namespace prism::device::vulkan {

using prism::material::CallableFallback;
using prism::material::CallableMode;
using prism::material::ChooseLayout;
using prism::material::ParseCallableMode;
using prism::material::ProgramForm;
using prism::material::SpeculateCallables;

// The device's cancel; the exit of a host counts as set (core/exit_guard.h).
class CancelFlag {
public:
    void store(bool value) { m_set.store(value); }
    bool load() const { return m_set.load() || exit_guard::HostExiting(); }
    // Without the exit, which CompileHlsl asks for itself.
    std::atomic<bool> const* flag() const { return &m_set; }

private:
    std::atomic<bool> m_set{false};
};

// What the physical device offers for the callable path.
struct RayTracingSupport {
    bool pipeline = false;          // VK_KHR_ray_tracing_pipeline
    bool library = false;           // VK_KHR_pipeline_library
    bool reorder = false;           // VK_NV_ray_tracing_invocation_reorder (reorders, not just accepts hints)
    // The device reorders in hardware (its reordering hint is "reorder", not
    // "none"; not every ray tracing GPU does): the layout rule's
    // view of the device (ReordersCallables).
    bool reorderHardware = false;
    bool executableStatistics = false; // VK_KHR_pipeline_executable_properties
    VkPhysicalDeviceRayTracingPipelinePropertiesKHR properties{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR};
};

// The part of a program a callable compiles (see SplitProgram below).
// MaterialCallPart::Whole is the program's whole material code.
enum class MaterialCallPart : uint32_t { Whole, Sample, Evaluate };

// When scenes use the callable path (PRISM_VULKAN_CALLABLES, CallableMode in
// material/program/layout_rules.h): by default (`auto`) above the kernel size threshold or
// after the compute kernel was found too large; 1 always (where ray tracing
// pipelines exist); 0 never; `prefer` (opt-in) callables for small sets too.
CallableMode CallableModeSetting();
// Whether the layout rule treats the device as reordering callables in
// hardware: `hardware` (RayTracingSupport::reorderHardware), unless
// PRISM_VULKAN_HARDWARE_REORDER=0 or 1 says otherwise (tests and diagnostics:
// the rule of the other kind of device).
bool ReordersCallables(bool hardware);
// Assembled compute kernels above this size use callables in Auto mode
// (PRISM_VULKAN_CALLABLE_THRESHOLD_KIB; default 320 KiB of assembled kernel for
// a reference kernel without materials, moved by the growth of `kernelBaseBytes`,
// the kernel's size without materials, KernelBaseBytes). Smaller kernels have
// little material code: the compute kernel compiles about as fast as the
// raygen shader and runs faster; for larger ones, callables are faster or equal.
size_t CallableThresholdBytes(size_t kernelBaseBytes);
// The driver compiles SPIR-V in this process, and its memory grows with the
// square of the module's size (megabytes of SPIR-V need hundreds of megabytes,
// tens of megabytes several gigabytes and minutes). When it runs out, the
// process ends ("LLVM ERROR: out of memory"): many large transmissive
// callables compiled on many threads at once did that. So
// every module is checked before pipeline creation, and concurrent compiles
// (the driver's, and DXC's processes, which count against the same job
// memory limit) share a memory budget.
//
// The largest SPIR-V module handed to the driver (PRISM_VULKAN_MAX_SPIRV_MIB;
// 0: no limit). Larger shaders, and those whose estimated compile needs more
// than half the memory the process may commit, fail before pipeline creation
// instead, and the scene renders on the CPU device.
constexpr size_t kDefaultMaxDriverSpirvMib = 24;
size_t MaxDriverSpirvBytes();
// Empty when `bytes` of SPIR-V may go to the driver; otherwise the reason, naming `shader`.
PRISM_INTERNAL_API std::string DriverSpirvLimitError(size_t bytes, std::string_view shader);
// The estimated memory of the driver's compile of `spirvBytes` of SPIR-V.
PRISM_INTERNAL_API uint64_t DriverCompileBytes(size_t spirvBytes);
// The estimated peak memory of DXC compiling a material callable of `hlslBytes`.
// DXC's memory follows the code it legalizes: a program's sample part takes
// a little over half of the whole's, its evaluate part less than half.
PRISM_INTERNAL_API uint64_t DxcCompileBytes(size_t hlslBytes, MaterialCallPart part = MaterialCallPart::Whole);
// The same for a kernel (raygen) source, from its size and features.
PRISM_INTERNAL_API uint64_t DxcKernelBytes(std::string_view source);
// The memory concurrent compiles may take together
// (PRISM_VULKAN_DRIVER_MEMORY_MIB; default a quarter of what the process may
// commit: the physical memory, or its job's memory limit when lower).
PRISM_INTERNAL_API uint64_t DriverMemoryBudget();
// Test hook: PRISM_TEST_VULKAN_DRIVER_DELAY_MS stretches every driver
// pipeline compile (the compute kernel, each pipeline library) by that long,
// as one the device cannot interrupt (background teardown tests).
void SimulatedDriverDelay();
// Holds `bytes` of that budget for one compile: waits while the compiles
// running hold too much of it. A compile larger than the whole budget runs
// alone.
class PRISM_INTERNAL_API CompileMemorySlot {
public:
    explicit CompileMemorySlot(uint64_t bytes);
    ~CompileMemorySlot();
    CompileMemorySlot(CompileMemorySlot const&) = delete;
    CompileMemorySlot& operator=(CompileMemorySlot const&) = delete;

private:
    uint64_t m_bytes = 0;
};
// Shader execution reordering before the material call (PRISM_VULKAN_REORDER, where supported).
// "program" (or 1): threads regroup by material program; "compact": a constant hint, so the
// reorder only refills warps whose paths have ended; "off" (or 0): none. "auto" (the default)
// picks per material set: by program with at least kReorderByProgramMinPrograms programs, compact
// below: grouping pays with many programs and costs more than it saves with few. The compute
// kernel (megakernel) never reorders.
enum class ReorderMode { Off, Program, Compact, Auto };
PRISM_INTERNAL_API ReorderMode ReorderModeSetting(); // Auto when unset
inline constexpr uint32_t kReorderByProgramMinPrograms = 5;
// The mode of a callable pipeline of `programs` programs: `setting` with Auto resolved; Off
// without reordering support (VK_NV_ray_tracing_invocation_reorder).
PRISM_INTERNAL_API ReorderMode ResolveReorderMode(bool supported, uint32_t programs,
                                                  ReorderMode setting = ReorderModeSetting());
PRISM_INTERNAL_API const char* ReorderModeName(ReorderMode mode); // off, program, compact, auto
// The coherence hint bits of a raygen shader that reorders by program: at
// least kMinReorderHintBits, more only beyond 64 programs, so the raygen of
// every material set of 5 to 64 programs is one shader that can compile
// before the scene's program count is known (the raygen prediction). The
// hint values are the programs either way; images do not depend on the bits.
inline constexpr uint32_t kMinReorderHintBits = 6;
PRISM_INTERNAL_API uint32_t ReorderHintBits(uint32_t programs);
// Whether to build pipelines from per-shader libraries (PRISM_VULKAN_PIPELINE_LIBRARIES=0: one
// monolithic pipeline per material set, compiled whole).
bool PipelineLibrariesSetting();
// The define of PRISM_VULKAN_SHADER_SALT (empty when unset): unique shaders for cold-compile measurements.
std::string ShaderSaltDefine();
// prism:geometry:honorDoubleSided back faces culled by the traversal hardware (gpu/instance_split.h)
// instead of the shader; PRISM_VULKAN_HARDWARE_CULLING=0 keeps them in the shader.
bool HardwareCullingSetting();
// A CPU implementation was chosen as the Vulkan device: culling moves to the shader
// (HardwareCullingSetting).
void NoteSoftwareDevice();
// Persistent image dispatches (kernel.hlsl renderThreads): fewer threads take pixels from a counter
// until none are left, so lanes whose paths end early start another pixel. The same images; off by
// default: the counter loop raises the register count of large kernels, which then run slower, and
// gains little on small ones. PRISM_VULKAN_PERSISTENT_THREADS=1 turns them on in both layouts.
enum class Persistent { Never, Always };
// The value of PRISM_VULKAN_PERSISTENT_THREADS (null or empty: unset).
PRISM_INTERNAL_API Persistent ParsePersistentThreads(const char* value);
PRISM_INTERNAL_API Persistent PersistentThreadsSetting();
// The define for the compute kernel and the raygen shader.
PRISM_INTERNAL_API std::string PersistentThreadsDefine();
// Sample batches in the callables layout (PRISM_VULKAN_CALLABLE_SAMPLE_BATCHES=1; off by default):
// one trace launch takes several consecutive samples of each pixel, as the compute kernel does.
bool CallableSampleBatchesSetting();
// The kernel define of hardware culling for a kernel with `kernelFeatures` (empty when off).
std::string HardwareCullingDefine(uint32_t kernelFeatures);
// Whether to print the driver's per-shader statistics (PRISM_VULKAN_PIPELINE_STATS=1).
bool PipelineStatisticsSetting();
// How long one wait for a GPU submission may take before the device counts
// as hung (PRISM_GPU_TIMEOUT_SECONDS, default 60 s), and the error for it.
PRISM_INTERNAL_API uint64_t FenceTimeoutNanoseconds();
PRISM_INTERNAL_API std::string FenceTimeoutError();
// The error of work asked of a lost device (VK_ERROR_DEVICE_LOST), and what a
// lost device most likely means and what to do about it (logged once).
PRISM_INTERNAL_API std::string DeviceLostError();
PRISM_INTERNAL_API std::string DeviceLostAdvice();

// Shader cache files (SPIR-V, pipeline cache data). They are written whole
// (a flushed temporary file renamed over the old one) with a trailer of their
// size and digest; a file whose trailer does not match (torn by a crash, or
// of an older format) reads as empty and is compiled again. `extra` is a
// value stored with the data.
void WriteCacheFile(std::filesystem::path const& path, void const* data, size_t size, uint64_t extra = 0);
std::vector<char> ReadCacheFile(std::filesystem::path const& path, uint64_t* extra = nullptr);
// Word-aligned bytes that start with the SPIR-V magic number.
bool PlausibleSpirv(std::vector<char> const& bytes);
// Pipeline cache data whose header (VkPipelineCacheHeaderVersionOne) names
// this device and its pipeline cache UUID.
bool PipelineCacheDataMatches(std::vector<char> const& data, VkPhysicalDeviceProperties const& properties);

// The HLSL of the raygen shader: the kernel without MDL code
// (PRISM_CALL_MATERIALS). It depends on the scene only through its
// arguments: `reorder` (a resolved mode, ResolveReorderMode: not Auto; by
// program, the hint bits cover `programs`, ReorderHintBits), varying
// emitters (PRISM_VARYING_EMITTERS), light AOVs, nested dielectrics (without
// them PRISM_NESTED_DIELECTRICS 0, MdlShaderCode::nestedDielectrics) and the
// kernel features compiled in (MdlShaderCode::kernelFeatures).
PRISM_INTERNAL_API bool RaygenSource(ReorderMode reorder, uint32_t programs, bool varyingEmitters,
                                     std::string* source, std::string* error, bool lightAovs = false,
                                     bool nestedDielectrics = false, uint32_t kernelFeatures = gpu::kAllKernelFeatures);
// A program is one callable (Whole: the BSDF sample, evaluations and medium,
// the cutout and emission queries) or, when its code is large, two: Sample
// (the BSDF sample and medium, the cutout and emission queries) and Evaluate
// (the BSDF evaluations). The driver compiles each part of a large program
// in much less memory than the whole (it grows with the square of the SPIR-V
// size), so more compiles fit the memory budget at once; a split program costs a second
// MDL init per evaluation at render time, so small programs stay whole.
// Program p has callable slots 2p (whole or sample) and 2p + 1 (whole again,
// or evaluate).
// Programs whose generated code exceeds this are split
// (PRISM_VULKAN_SPLIT_PROGRAM_KIB, default 1536; 0 splits every program).
size_t SplitProgramThresholdBytes();
PRISM_INTERNAL_API bool SplitProgram(size_t codeBytes);
// The part a callable source of MaterialCallSources or ProgramCallableSource compiles.
PRISM_INTERNAL_API MaterialCallPart CallablePart(std::string const& source);
// For each callable slot of `sources` (MaterialCallSources), the index of its source.
PRISM_INTERNAL_API std::vector<uint32_t> CallableSlots(std::vector<std::string> const& sources);
// The HLSL of the callable pipeline: the raygen shader, then each program of
// `code` as one callable or two parts (that program's dispatch and, with
// `trim`, only the functions of the link unit it reaches), each compiled
// alone with the kMaterialCallProfile library profile. forms, when given:
// each source's form.
// programs, when given: each source's program index (the raygen shader's is ~0u).
PRISM_INTERNAL_API bool MaterialCallSources(gpu::MdlShaderCode const& code, ReorderMode reorder, std::vector<std::string>* sources,
                         std::string* error, bool trim = true, std::vector<ProgramForm>* forms = nullptr,
                         std::vector<uint32_t>* programs = nullptr);
// One part of the callables of one program translated alone (MdlProgramCode):
// the same source in every scene, so it can compile before the scene is complete.
// fusedLights: its payload carries a second light sample, as the raygen
// shader's does with kFeatureFusedLights; referenceTextures: it carries the
// reference texture filter (kFeatureReferenceTextures).
PRISM_INTERNAL_API bool ProgramCallableSource(gpu::MdlProgramCode const& program, MaterialCallPart part,
                                              bool fusedLights, std::string* source, std::string* error,
                                              bool referenceTextures = false);
// The parts a program's code of `codeBytes` compiles to (Whole, or Sample and Evaluate).
std::vector<MaterialCallPart> ProgramParts(size_t codeBytes);
extern PRISM_INTERNAL_API const char* const kMaterialCallProfile; // lib_6_6

// Prints the statistics of every executable of `pipeline` (created with
// VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR).
void PrintPipelineStatistics(VkDevice device, VkPipeline pipeline, std::string const& label);

// One compiled shader of the callable path: SPIR-V (from the cache or DXC)
// and, with libraries, its pipeline library.
struct ShaderBuild {
    std::vector<uint32_t> spirv;
    VkPipeline library = VK_NULL_HANDLE;
    std::string error;
    bool dxcCompiled = false;       // DXC ran (otherwise the SPIR-V cache had it)
    double dxcSeconds = 0.0;
    uint64_t dxcPeakBytes = 0;
    double driverSeconds = 0.0;     // the library's vkCreateRayTracingPipelinesKHR
    bool driverCacheHit = false;    // its pipeline cache file existed
    double readySeconds = 0.0;      // seconds after the request that it was ready
    bool reused = false;            // compiled (or compiling) for an earlier request, such as a prefetch
    // The library's stack size (vkGetRayTracingShaderGroupStackSizeKHR), the
    // largest the driver reported for this SPIR-V, also when it was compiled
    // for an earlier run (kept with its pipeline cache file).
    uint64_t stackSize = 0;
    // Cancelled (the device goes, or an abandoned prediction): no result, and
    // not remembered; a request waiting for it compiles anew.
    bool abandoned = false;
};

// The shaders of the callable path compiled on one device, by source, shared
// by every scene the device renders. Thread safe: concurrent requests for one
// source wait for a single compile.
class MaterialCallShaders {
public:
    MaterialCallShaders(VkDevice device, VkPhysicalDeviceProperties const& properties,
                        RayTracingSupport const& support, VkPipelineLayout layout, std::string pipelineCacheTag);
    ~MaterialCallShaders(); // waits for background compiles
    MaterialCallShaders(MaterialCallShaders const&) = delete;
    MaterialCallShaders& operator=(MaterialCallShaders const&) = delete;

    // Whether shaders become pipeline libraries (supported and not disabled).
    bool libraries() const { return m_libraries; }
    // The renderer's progress model and logger for the compile threads.
    void setReporting(prism::Progress* progress, prism::Logger const* logger)
    {
        m_progress = progress;
        m_logger = logger;
    }
    // Starts compiling `sources`, the raygen shaders the scene being loaded
    // is predicted to use (the raygen prediction; two
    // while a trait is undecided), each on a background thread. A new
    // prediction supersedes the earlier ones: those of other shaders stop
    // where they have not reached the driver yet (DXC is stopped, the driver
    // compile skipped; one already in the driver finishes and stays
    // available). Nothing once predictions are closed.
    void predictRaygen(std::vector<std::string> sources);
    // The scene's raygen shader is `source`: predictions of other sources
    // stop as above, and none starts later on this device. Whether the
    // latest prediction included `source`.
    bool settleRaygen(std::string const& source);
    // The scene renders with the compute kernel: no raygen shader is needed,
    // so every prediction stops as above and none starts later on this
    // device (a later scene with callables compiles its raygen shader when it
    // needs it).
    void abandonPredictions();
    // Predictions started, and those that stopped before the driver (statistics).
    uint32_t predictions() const { return m_predictionCount.load(); }
    uint32_t abandonedPredictions() const { return m_predictionsAbandoned.load(); }
    // The shader of `source` (SPIR-V and, with libraries, its library); compiles it once.
    // With libraries the request runs on a thread of this set, and cancel()
    // ends the wait for it at once (an abandoned build): a driver compile
    // already running cannot be interrupted and finishes there.
    // orm: how the source compiles (MdlProgramCode::form; the raygen shader is HLSL).
    std::shared_ptr<const ShaderBuild> shader(std::string const& source, bool raygen,
                                              ProgramForm form = ProgramForm::HlslSource);
    // Compiles the callable of `source` on a background compile thread
    // (at most CompileThreads() at once, DXC limited as for scenes), for a
    // later shader() of the same source. Only with libraries.
    void prefetch(std::string source, ProgramForm form);
    // Starts compiling the raygen shader of `source` on a thread of its own
    // and returns without waiting: a later shader() of the same source takes
    // it. The future is ready once the shader is (invalid without libraries,
    // where there is nothing to keep). Unlike a prediction, it neither ends
    // the predictions nor is cancelled by them.
    std::shared_future<std::shared_ptr<const ShaderBuild>> warmRaygen(std::string source, bool lightAovs = false);
    // Callables prefetched, and those of them finished (statistics).
    uint32_t prefetched() const { return m_prefetched.load(); }
    uint32_t prefetchedDone() const { return m_prefetchedDone.load(); }
    // The device goes away (VulkanDevice::CancelPreparation): queued compiles
    // are dropped, running DXC processes stopped, and every later compile
    // fails at once; a driver compile already running finishes.
    void cancel();
    bool cancelled() const { return m_cancel.load(); }

private:
    // `cancel`: m_cancel, or a prediction's own flag.
    std::shared_ptr<const ShaderBuild> request(std::string const& source, bool raygen, ProgramForm form,
                                               std::atomic<bool> const* cancel);
    std::shared_ptr<ShaderBuild> compile(std::string const& source, bool raygen, ProgramForm form,
                                         std::atomic<bool> const* cancel);
    void prefetchWorker();

    VkDevice m_device = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties m_properties{};
    RayTracingSupport m_support;
    VkPipelineLayout m_layout = VK_NULL_HANDLE;
    std::string m_cacheTag;
    bool m_libraries = false;
    PFN_vkCreateRayTracingPipelinesKHR m_createPipelines = nullptr;
    PFN_vkGetRayTracingShaderGroupStackSizeKHR m_groupStackSize = nullptr;
    prism::Progress* m_progress = nullptr;
    prism::Logger const* m_logger = nullptr;
    std::mutex m_mutex;
    std::unordered_map<std::string, std::shared_future<std::shared_ptr<const ShaderBuild>>> m_shaders;
    // Raygen predictions (predictRaygen), each with its own cancel flag (set
    // by a later prediction, settleRaygen, abandonPredictions and cancel()).
    struct Prediction {
        std::string key; // the source's shader key
        std::shared_ptr<std::atomic<bool>> cancel;
        std::future<void> job;
    };
    std::mutex m_predictionMutex;
    std::vector<Prediction> m_predictions;
    std::vector<std::string> m_latestPrediction; // the keys of the latest predictRaygen
    bool m_predictionsClosed = false;
    std::atomic<uint32_t> m_predictionCount{0}, m_predictionsAbandoned{0};
    // shader()'s requests (with libraries), waited for by the destructor.
    std::mutex m_requestMutex;
    std::vector<std::shared_future<std::shared_ptr<const ShaderBuild>>> m_requests;
    // Background compiles (prefetch).
    std::mutex m_queueMutex;
    std::condition_variable m_queueReady;
    std::deque<std::pair<std::string, ProgramForm>> m_queue;
    std::vector<std::thread> m_workers;
    bool m_stopping = false;
    CancelFlag m_cancel;
    uint32_t m_busy = 0;
    std::atomic<uint32_t> m_prefetched{0}, m_prefetchedDone{0};
};

// Costs of building one pipeline, for PRISM_GPU_VERBOSE.
struct CallableBuildReport {
    uint32_t programs = 0;
    uint32_t compiled = 0;          // callables DXC compiled (others came from the cache)
    uint32_t librariesCompiled = 0; // callable libraries the driver compiled for this pipeline
    uint32_t librariesCached = 0;   // ... of them from a pipeline cache file
    uint32_t reused = 0;            // callables an earlier request (another scene, a prefetch) compiled
    double reusedWaitSeconds = 0.0; // longest wait for one of them
    bool libraries = false;         // linked from pipeline libraries
    double shadersSeconds = 0.0;    // all shader work (DXC and, with libraries, driver), in parallel
    double dxcMaxSeconds = 0.0;     // slowest single compile
    uint64_t dxcPeakBytes = 0;      // largest single DXC process
    double driverMaxSeconds = 0.0;  // slowest library compile
    double driverSumSeconds = 0.0;  // all library compiles
    bool raygenCompiled = false;    // DXC compiled the raygen shader for this pipeline
    double raygenSeconds = 0.0;     // its DXC
    double raygenDriverSeconds = 0.0; // its library
    double raygenWaitSeconds = 0.0; // waited for it after the callables were ready
    uint64_t raygenPeakBytes = 0;
    bool raygenPredicted = false;   // the latest raygen prediction was this raygen shader
    uint32_t raygenPredictions = 0; // predictions started on the device until then
    double pipelineSeconds = 0.0;   // vkCreateRayTracingPipelinesKHR: whole pipeline, or the link
    uint32_t pipelineThreads = 1;   // threads that joined its deferred compile
    int64_t pipelineCommitBytes = 0; // process commit growth at its peak during pipeline creation (Windows)
    bool pipelineCacheHit = false;  // the pipeline cache file existed
};

class MaterialCallPipeline {
public:
    MaterialCallPipeline(VkDevice device, VkPhysicalDevice physical, RayTracingSupport const& support,
                         std::string pipelineCacheTag);
    ~MaterialCallPipeline();
    MaterialCallPipeline(MaterialCallPipeline const&) = delete;
    MaterialCallPipeline& operator=(MaterialCallPipeline const&) = delete;

    // Compiles (or takes from `shaders`) the raygen shader and one callable
    // per program of `code`, and creates the pipeline, linked from libraries
    // where `shaders` makes them, and its shader binding table.
    bool build(gpu::MdlShaderCode const& code, VkPipelineLayout layout, ReorderMode reorder, MaterialCallShaders& shaders,
               std::string* error);
    // Records the launch of width x height raygen invocations (descriptor set bound by the caller;
    // vulkan::TraceGrid): the raygen shader numbers them row by row.
    void trace(VkCommandBuffer commands, uint32_t width, uint32_t height) const;
    VkPipeline pipeline() const { return m_pipeline; }
    CallableBuildReport const& report() const { return m_report; }
    // Counts the shader binding table's memory in the device's allocations.
    void countAllocations(gpu::AllocationCount* count) { m_allocations = count; }

private:
    bool createBindingTable(uint32_t groups, std::string* error);
    VkResult createPipeline(VkRayTracingPipelineCreateInfoKHR const& info, VkPipelineCache cache, bool allowParallel);
    bool createMonolithic(std::vector<std::shared_ptr<const ShaderBuild>> const& shaders, VkPipelineLayout layout,
                          std::string* error);
    bool link(std::vector<std::shared_ptr<const ShaderBuild>> const& shaders, VkPipelineLayout layout,
              std::string* error);

    VkDevice m_device = VK_NULL_HANDLE;
    VkPhysicalDevice m_physical = VK_NULL_HANDLE;
    RayTracingSupport m_support;
    std::string m_cacheTag;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkBuffer m_table = VK_NULL_HANDLE;
    VkDeviceMemory m_tableMemory = VK_NULL_HANDLE;
    gpu::AllocationCount* m_allocations = nullptr;
    VkStridedDeviceAddressRegionKHR m_raygen{};
    VkStridedDeviceAddressRegionKHR m_callables{};
    std::vector<uint32_t> m_slots;  // the group (shader) of each callable slot (CallableSlots)
    uint32_t m_stackSize = 0;       // set at each launch of a linked pipeline (dynamic state)
    bool m_dynamicStack = false;
    CallableBuildReport m_report;
    PFN_vkCreateRayTracingPipelinesKHR m_createPipelines = nullptr;
    PFN_vkGetRayTracingShaderGroupHandlesKHR m_groupHandles = nullptr;
    PFN_vkCmdTraceRaysKHR m_traceRays = nullptr;
    PFN_vkCmdSetRayTracingPipelineStackSizeKHR m_setStackSize = nullptr;
    PFN_vkGetRayTracingShaderGroupStackSizeKHR m_groupStackSize = nullptr;
    PFN_vkCreateDeferredOperationKHR m_createDeferred = nullptr;
    PFN_vkDestroyDeferredOperationKHR m_destroyDeferred = nullptr;
    PFN_vkGetDeferredOperationMaxConcurrencyKHR m_deferredConcurrency = nullptr;
    PFN_vkGetDeferredOperationResultKHR m_deferredResult = nullptr;
    PFN_vkDeferredOperationJoinKHR m_joinDeferred = nullptr;
};

} // namespace prism::device::vulkan
