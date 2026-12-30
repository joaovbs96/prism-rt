// The Vulkan device's state (VulkanDevice::Impl) and the helpers its sources
// share: setup and scene preparation (vulkan_device.cpp), material programs
// and pipelines (vulkan_program_pipeline.cpp), the speculation while
// materials compile (vulkan_speculation.cpp), textures, texture streaming,
// buffers, acceleration structures and dispatch (vulkan_textures.cpp,
// vulkan_streaming.cpp, vulkan_buffers.cpp, ...).
#pragma once

#include "device/keyed_workers.h"
#include "vulkan_card_clock.h"
#include "vulkan_card_preview.h"
#include "vulkan_device.h"
#include "vulkan_dispatch_grid.h"
#include "vulkan_material_calls.h"
#include "vulkan_preview_filter.h"
#if PRISM_HAS_VK_OIDN
#include "vulkan_denoiser.h"
#endif

#include "device/gpu/acceleration_budget.h"
#include "device/gpu/link_unit.h"
#include "device/gpu/program_set_cache.h"
#include "device/gpu/gpu_motion.h"
#include "device/gpu/gpu_volumes.h"
#include "device/gpu/instance_split.h"
#include "device/gpu/kernel_features.h"
#include "device/gpu/resource_limits.h"
#include "device/gpu/texture_budget.h"
#include "device/gpu/texture_streaming.h"
#include "core/progress.h"
#include "texture/texture_service.h"
#include "texture/gpu_file.h"
#include "scene/varying_emitter_signal.h"
#include "material/program/planner.h"
#include "material/program/program_events.h"

#include "vulkan_api.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace prism::device {

using prism::device::gpu::GpuSceneData;

using Clock = std::chrono::steady_clock;
// Descriptor bindings after the slots: the samplers, the volume buffer
// (shaders/shared/gpu_volumes.h), the cost profile (kCostProfileSlot, 34) and
// the image array, which has a variable
// descriptor count and so must be the set's highest binding
// (shaders/gpu/vulkan/resources.hlsl declares the same numbers).
constexpr uint32_t kSamplerBinding = kSlotImageBase;
constexpr uint32_t kVolumeSlot = kSlotImageBase + 1;
constexpr uint32_t kImageBinding = kSlotImageBase + 3;
// Device memory allocations kept for users of the device the device does not
// count (vk_oidn's own, the driver's).
constexpr uint32_t kReservedAllocations = 256;

// How an image's texels are stored on the GPU.
enum class Storage { Unorm8, Unorm16, Float16, Float32 };

// An uninitialized byte buffer (a std::vector would clear it first).
struct Bytes {
    std::unique_ptr<uint8_t[]> data;
    size_t size = 0;
    Bytes() = default;
    explicit Bytes(size_t n) : data(new uint8_t[n]), size(n) {}
    void swap(Bytes& other) noexcept
    {
        std::swap(data, other.data);
        std::swap(size, other.size);
    }
};

struct GpuCopy {
    std::filesystem::path path;
    gpu_texture::Header header{};
    Storage storage = Storage::Float32;
    bool valid = false;
};

// Texel data of one image, converted for upload. Same storage policy as
// the Metal device (see UploadImage there), except that a GPU copy keeps
// 16-bit integer texels as UNORM16 and reduced 8-bit images 8-bit.
struct PreparedImage {
    Bytes staging;
    int width = 0, height = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t levels = 1;
    // Where each level starts in `staging`; empty: level 0 alone, and blits
    // make the others (recordImage).
    std::vector<VkDeviceSize> levelOffsets;
    bool fromCopy = false;
};

// Texel storage and GPU copies (vulkan_textures.cpp).
VkFormat StorageFormat(Storage s, int stored);
bool SameStorage(gpu_texture::Component c, Storage s);
bool GpuCopiesEnabled();
size_t ConvertedBytes(gpu_texture::Header const& h, Storage storage, uint32_t first, uint32_t count);

// Texels of levels [first, first + count) of a GPU copy read from its file
// (`raw`, contiguous), in `storage` with `stored` components: RGB padded to
// RGBA, other precisions converted through float as prepareImageFromCopy
// does. `offsets` receives each level's offset in `out` (out.size bytes).
void ConvertLevels(gpu_texture::Header const& h, Storage storage, uint32_t first, uint32_t count, uint8_t const* raw,
                   uint8_t* out, std::vector<VkDeviceSize>* offsets);

inline double SecondsSince(Clock::time_point start)
{
    return std::chrono::duration<double>(Clock::now() - start).count();
}

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceSize size = 0;
    VkDeviceAddress address = 0;
    bool deviceLocal = false; // a read-only scene slot in device-local memory
};

struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkDeviceSize bytes = 0;
};

struct AccelerationStructure {
    VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
    Buffer storage;
    VkDeviceAddress address = 0;
};

// Texture streaming settings (vulkan_streaming.cpp).
uint32_t StreamingTailSize();
uint32_t StreamingFeedbackStride();
uint32_t StreamingLodMargin();
double StreamingThreshold();
uint64_t StreamingBatchBytes();

// Defined in vulkan_acceleration.cpp and vulkan_device.cpp.
bool SplitCutouts();
const char* ResultText(VkResult result);
// The device can stream textures, and scenes are expected to (the environment
// default) before one arrives (vulkan_device.cpp).
bool StreamingEnabled();
bool StreamingExpected();

// The compute kernel's base size (AssembleVulkanKernel, vulkan_device.h), and
// the planner's view of the device and settings (vulkan_program_pipeline.cpp).
size_t KernelBaseBytes();
prism::material::DeviceMaterialCaps PlannerCaps(bool callables, bool reorders);
prism::material::PlannerPolicy PlannerPolicySetting(bool callables);

// Defined in vulkan_speculation.h; VulkanDevice::Create makes the device's one.
struct CallableSpeculation;

struct VulkanDevice::Impl {
    // CancelPreparation: the device is about to go; preparation fails fast.
    vulkan::CancelFlag cancelled;
    // A wait for a submission timed out (waitFence): the GPU may still run
    // it, so nothing is submitted again and nothing it may use is freed (the
    // destructor leaks the device instead of waiting for it).
    std::atomic<bool> hung{false};
    // A submission or a wait reported VK_ERROR_DEVICE_LOST (noteResult): the
    // device runs nothing again, so a later scene is not converted and built
    // only to fail; scenes render on the CPU (RendersOnCpu). Unlike after a
    // timeout, the device's objects are still freed.
    std::atomic<bool> lost{false};
    // Marks the device lost (logging why once) when `result` is
    // VK_ERROR_DEVICE_LOST; returns `result`.
    VkResult noteResult(VkResult result);
    void markLost();
    // The device runs no more work (hung or lost): true with the error.
    bool unusable(std::string* error) const;
    // Background teardown (device_teardown.h): the owner of progressModel
    // and logger (DeviceResources::owner), held until the destruction ends;
    // detach() is the part ~VulkanDevice runs itself; memoryReleased is
    // called by ~Impl once the device memory is freed.
    std::shared_ptr<const void> owner;
    void detach();
    std::function<void()> memoryReleased;
    // Driver compiles the device cannot interrupt (the compute kernel's
    // pipeline) run on their own threads: a cancelled preparation stops
    // waiting for one, which then destroys its result itself. ~Impl joins them.
    struct DriverCompile {
        std::mutex mutex;
        std::condition_variable changed;
        bool done = false, abandoned = false, moduleFailed = false;
        VkResult result = VK_ERROR_UNKNOWN;
        VkPipeline pipeline = VK_NULL_HANDLE;
    };
    std::mutex driverMutex;
    std::vector<std::pair<std::shared_ptr<DriverCompile>, std::thread>> driverCompiles;
    // Waits for `fence`, at most vulkan::FenceTimeoutNanoseconds() (once hung,
    // it only polls). `kernel`: a render kernel's submission, the one
    // PRISM_GPU_SIMULATE_TIMEOUT=<n> (test hook) reports as timed out once.
    VkResult waitFence(VkFence fence, bool kernel = false);
    // The error of a failed submission or wait.
    static std::string submissionError(VkResult result);
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memoryProperties{};
    VkPhysicalDeviceAccelerationStructurePropertiesKHR accelerationProperties{};
    float timestampPeriod = 1.0f;
    vulkan::DispatchLimits dispatchLimits; // of the chosen device (vulkan_dispatch_grid.h)
    // A CPU implementation (VK_PHYSICAL_DEVICE_TYPE_CPU, e.g. lavapipe): back-face
    // culling in the shader (see vulkan::HardwareCullingSetting).
    bool softwareDevice = false;
    bool takesSoftwareDevice = true; // DeviceResources::softwareVulkan
    std::string name;

    PFN_vkCreateAccelerationStructureKHR createAccelerationStructure = nullptr;
    PFN_vkDestroyAccelerationStructureKHR destroyAccelerationStructure = nullptr;
    PFN_vkGetAccelerationStructureBuildSizesKHR getBuildSizes = nullptr;
    PFN_vkCmdBuildAccelerationStructuresKHR cmdBuild = nullptr;
    PFN_vkGetAccelerationStructureDeviceAddressKHR getStructureAddress = nullptr;

    std::atomic<bool> dirty{true};
    SceneManager const* boundScene = nullptr;
    // The SceneManager::state the device holds (0: none to update): a scene
    // whose moves are from it moves the instances only (moveInstances).
    uint64_t boundState = 0;
    // A scene that failed to prepare fails again until it changes.
    SceneManager const* failedScene = nullptr;
    std::string failedError;
    // The failure was the scene's shaders or pipeline (compilePipeline), not
    // its buffers, images or acceleration structures.
    bool failedShaders = false;
    std::unique_ptr<GpuSceneData> data;
    uint32_t mdlTextureCount = 1;

    Buffer buffers[kSlotCount];
    // The host's copies of the render slots kept in device-local memory
    // (DeviceRenderSlot; empty for one in host memory), host-cached:
    // renderBuffer returns them, syncRenderBuffer copies to and from them.
    Buffer hostViews[kSlotCount];
    // Device-local slots waiting for their staging copy (flushUploads).
    struct PendingUpload {
        int slot = 0;
        Buffer staging;
    };
    std::vector<PendingUpload> pendingUploads;
    std::vector<VkImageView> imageViews;
    struct CachedImage {
        std::weak_ptr<const prism::TextureResource> resource;
        Image image;
        bool floatPrecision = false;
        int shift = 0;   // resolution halvings (texture budget)
        // Streamed: the image holds levels streamedLevel and coarser (-1: whole).
        int streamedLevel = -1;
        Storage storage = Storage::Float32;
        int precision = 8; // the prism:materials:gpuTexturePrecision it was uploaded at
    };
    std::unordered_map<const prism::TextureResource*, CachedImage> imageCache;
    size_t reportedReducedImages = 0;
    std::vector<AccelerationStructure> bottomLevel;
    // Per bottom-level structure: the prototype key it was built for, and
    // whether a blurring render refits it (its geometry then moves, so it is
    // not kept for another scene).
    std::vector<gpu::PrototypeKey> bottomKeys;
    std::vector<bool> bottomRefits;
    // The last build's bottom-level structures kept and built.
    uint32_t keptStructures = 0, builtStructures = 0;
    // Their sums over the scene builds (AccelerationStats), read from other threads.
    std::atomic<uint64_t> totalKeptStructures{0}, totalBuiltStructures{0};
    // The bottom-level structure of each prototype (~0u: none).
    std::vector<uint32_t> structureOfPrototype;
    // The top-level entries of the instances (gpu/instance_split.h): split
    // by opacity (PRISM_VULKAN_SPLIT_CUTOUTS) and by back-face culling
    // (PRISM_VULKAN_HARDWARE_CULLING); the structures of the parts and the
    // parts they were built for.
    gpu::InstanceSplit instanceSplit;
    std::vector<AccelerationStructure> partLevel;
    std::vector<gpu::InstanceSplit::Part> builtParts;
    // Plans the entries for the instance records of `d` (a blurring render
    // keeps its deforming prototypes whole, their structures refit, and
    // culls in the shader).
    void planInstanceSplit(GpuSceneData const& d, bool motionMode);
    // The geometry buffers and `bottomLevel` hold `data`'s geometry, so an
    // edit that keeps it (gpu::SameGeometry) rebuilds only the top level.
    bool geometryCurrent = false;
    AccelerationStructure topLevel;
    // An edit that changes only lights (a dome rotation or intensity) keeps
    // the buffers and the top level whose content it does not change. Each
    // scene buffer's bytes as uploaded (the slots compared by content, except
    // the instances), and the environment tables and material code uploaded
    // (immutable, compared by identity). Valid while no other writer (a
    // blurring render's instants) changed the buffers or the top level.
    std::array<std::vector<uint8_t>, kSlotCount> uploadedBytes;
    std::shared_ptr<const GpuSceneData::EnvironmentTables> uploadedEnvironmentTables;
    std::shared_ptr<const gpu::MdlShaderCode> uploadedMaterialCode;
    bool buffersMirrored = false, topLevelMirrored = false;
    // The last build kept its top level; the scene buffers it uploaded and
    // kept (lighting: the lights, the domes and their tables), and whether it
    // uploaded the geometry.
    bool keptTopLevel = false;
    std::atomic<uint64_t> totalTopLevelBuilt{0}, totalTopLevelKept{0}, totalGeometryUploads{0},
        totalBufferUploads{0}, totalLightingUploads{0}, totalBuffersKept{0}, totalEnvironmentTableUploads{0},
        totalScenePreparations{0}, totalInstanceMoves{0};
    VkSampler samplers[kSamplerCount] = {};
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
    // The image array: declared with `imageCapacity` descriptors (the
    // device's limits, gpu::ImageCapacity), each set allocated with the
    // scene's count (variable descriptor count) from a pool of
    // `poolImages`, made again larger when a scene needs more
    // (writeDescriptors). With update-after-bind the larger limits apply.
    uint32_t imageCapacity = 0;
    uint32_t imageLimit = 0; // imageCapacity, or a lower PRISM_VULKAN_MAX_IMAGES
    bool imagesUpdateAfterBind = false;
    uint32_t poolImages = 0;
    bool createDescriptorPool(uint32_t images);
    // Fails, with the counts, when the scene has more images than the image
    // array holds; `complete`: the MDL materials' images are in.
    bool checkImageLimit(bool complete, std::string* error) const;
    // Device memory allocations (maxMemoryAllocationCount): every
    // vkAllocateMemory and vkFreeMemory of the device goes through these,
    // which refuse an allocation over the limit (allocations.limitError()).
    gpu::AllocationCount allocations;
    VkResult allocateMemory(VkMemoryAllocateInfo const& info, VkDeviceMemory* memory);
    void freeMemory(VkDeviceMemory memory);
    // `reason`, a scene's failure, with the allocation that failed since
    // allocations.setFailed(0), if one did (gpu::AllocationError).
    std::string allocationFailure(std::string const& reason) const;
    // Fails, with the counts, when the scene alone needs more allocations
    // than the device allows (before anything of it is uploaded).
    bool checkSceneAllocations(GpuSceneData const& d, std::string* error) const;
    // Frees what the device holds for a scene it failed to prepare (its
    // host copy, scene buffers, images and acceleration structures), so the
    // CPU device that renders it instead does not run beside a second copy;
    // pipelines and render buffers stay.
    void releaseScene();
    VkPipeline pipeline = VK_NULL_HANDLE;
    // The compute pipelines by the digest of their SPIR-V (pipelinesMutex: a
    // kernel compiling in the background adds its own).
    std::mutex pipelinesMutex;
    std::unordered_map<std::string, VkPipeline> pipelines;
    // Identifies this driver's pipeline-cache data (see PipelineCacheTag).
    std::string pipelineCacheTag;
    VkPhysicalDeviceProperties deviceProperties{};
    // The largest render buffer: the smaller of maxStorageBufferRange (the
    // buffers are bound whole) and maxMemoryAllocationSize.
    uint64_t maxBufferBytes = 0;
    // Ray tracing pipelines with material callables, by generated MDL code
    // and reordering; `callables` is the one in use (null: `pipeline` is the
    // compute kernel).
    vulkan::RayTracingSupport rayTracing;
    std::unordered_map<std::string, std::unique_ptr<vulkan::MaterialCallPipeline>> callablePipelines;
    // The compiled shaders (pipeline libraries) of every callable pipeline.
    std::unique_ptr<vulkan::MaterialCallShaders> callableShaders;
    vulkan::MaterialCallPipeline const* callables = nullptr;
    // The generated MDL code `pipeline` was built from: `pipelineBase`, the
    // material set's code, with the scene's kernel features (a copy with
    // MdlShaderCode::kernelFeatures set, or pipelineBase itself with every
    // feature). Scenes of the same code and features keep the pipeline.
    std::shared_ptr<const gpu::MdlShaderCode> pipelineCode;
    std::shared_ptr<const gpu::MdlShaderCode> pipelineBase;
    // The light AOV variant of `pipeline` (prepareLightAovs), built for
    // `aovBase` (the pipelineCode it varies); frames with kFrameLightAovs run it.
    VkPipeline aovPipeline = VK_NULL_HANDLE;
    vulkan::MaterialCallPipeline const* aovCallables = nullptr;
    std::shared_ptr<const gpu::MdlShaderCode> aovBase;
    // Frames will ask for the light AOVs (ExpectLightAovs, or a frame did):
    // compilePipeline then compiles the variant's SPIR-V on a thread of its
    // own while it compiles the kernel, and prepareLightAovs joins the one of
    // its kernel (the variant is then in the SPIR-V cache). Finished ones are
    // joined when the next starts, the rest when the device goes.
    std::atomic<bool> expectLightAovs{false};
    KeyedWorkers<std::shared_ptr<const gpu::MdlShaderCode>> aovSpirv;
    // The kernel compilePipeline is compiling (kernelCompilingMutex): a hint
    // that comes during its compile starts the variant at once.
    std::mutex kernelCompilingMutex;
    std::shared_ptr<const gpu::MdlShaderCode> kernelCompiling;
    void startAovSpirv(std::shared_ptr<const gpu::MdlShaderCode> const& base);
    // The callable layout: the code of the scene's callable pipeline without
    // the light AOVs (`callableBase`, null for the compute kernel), and the
    // variant's raygen shader compiling in the background for `aovWarmBase`
    // (warmLightAovs), both under kernelCompilingMutex. The variant's
    // callables are the scene's, so the raygen shader is its only new
    // shader: prepareLightAovs then links it at once.
    std::shared_ptr<const gpu::MdlShaderCode> callableBase, aovWarmBase;
    std::shared_future<std::shared_ptr<const vulkan::ShaderBuild>> aovWarm;
    // Starts compiling the raygen shader of `code`'s callables, as MaterialCallShaders::warmRaygen.
    std::shared_future<std::shared_ptr<const vulkan::ShaderBuild>> warmRaygen(gpu::MdlShaderCode const& code,
                                                                              bool lightAovs);
    void warmLightAovs(std::shared_ptr<const gpu::MdlShaderCode> const& base);
    bool lightAovsPending();
    void joinAovSpirv(std::shared_ptr<const gpu::MdlShaderCode> const* base);
    // Interim callables (interimAllowed, AllowInterimLayout): they render a scene whose kernel is not
    // cached while a worker compiles it. The kernel replaces them before the next pass
    // (takeBackgroundKernel), which continues the accumulation: both trace the same paths.
    struct KernelJob {
        std::shared_ptr<const gpu::MdlShaderCode> code;
        bool lightAovs = false;           // the light AOV variant too
        std::atomic<bool> cancel{false};  // CancelPreparation, or an edit made the kernel useless
        std::atomic<bool> done{false};    // the fields below are written
        bool ok = false;
        std::atomic<bool> tooLarge{false}; // for the driver's compile budget: not a failure
        bool reported = false;            // its failure (render thread)
        std::string error;
        VkPipeline kernel = VK_NULL_HANDLE, aovKernel = VK_NULL_HANDLE; // owned by `pipelines`
    };
    std::atomic<bool> interimAllowed{false};
    std::atomic<bool> interim{false};     // `callables` stand in for kernelCode's kernel
    std::shared_ptr<const gpu::MdlShaderCode> kernelCode;
    std::mutex kernelJobMutex;            // guards kernelJob for CancelPreparation
    std::shared_ptr<KernelJob> kernelJob;
    KeyedWorkers<std::shared_ptr<KernelJob>> kernelWorkers;
    void startKernelJob(std::shared_ptr<const gpu::MdlShaderCode> const& code);
    void cancelKernelJob();
    // Waits for the running job when it compiles `code`; false once cancelled.
    bool waitKernelJob(gpu::MdlShaderCode const& code);
    // Compiles the raygen shader of `code`'s callables beside the job; false when the kernel is ready first.
    bool raygenBeforeKernel(gpu::MdlShaderCode const& code);
    void takeBackgroundKernel();
    // The kernel's SPIR-V and driver pipeline are in the caches.
    bool kernelCached(gpu::MdlShaderCode const& code, bool lightAovs);
    // The compute pipeline of `spirv`, from `pipelines` or the driver.
    // `cancel`: ends the wait, as `cancelled` does.
    bool createKernelPipeline(std::vector<uint32_t> spirv, std::atomic<bool> const* cancel, VkPipeline* result,
                              std::string* error);
    std::filesystem::path kernelPipelineCacheFile(std::string const& key) const;
    // The material set's plan (prepareMaterials); its layout reason is why the
    // scene's materials use the per-program layout (callables), for the log.
    prism::material::ProgramSetPlan programPlan;
    // The size rule's view of the planned set (prepareMaterials), for the exact rule (compilePipeline).
    prism::material::LayoutShape layoutShape;
    // What the callable speculation bet on for that set, and the sets whose
    // pipeline did not match it (load profile mark plan.speculation_miss).
    prism::material::SpeculatedSet speculated;
    uint32_t speculationMisses = 0;
    mutable std::mutex planCountsMutex;
    prism::material::PlanCounts planCounts;
    // The program keys of `keyedCode` (a link unit's key hashes its code once).
    std::shared_ptr<const gpu::MdlShaderCode> keyedCode;
    std::vector<prism::material::ProgramKey> keyedPrograms;
    // Query pairs: 0 for dispatch, then kChunkQueryPairs for pass chunks.
    VkQueryPool timestamps = VK_NULL_HANDLE;
    // Null unless the frame timeline is recorded.
    std::shared_ptr<vulkan::CardClock> cardClock;
    // Pass chunks queued without waiting (submitChunk, waitChunk), in
    // submission order on the one queue: each has its own command buffer,
    // fence and timestamp pair. Chunks write disjoint pixels; the frame and
    // pixel list they read are updated in their command buffers.
    struct Chunk {
        VkCommandBuffer commands = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        uint32_t query = 0;
        int readback = -1; // texture feedback readback (-1: none)
        int64_t submitted = 0; // frame_timeline::Now(), with a card clock
        bool done = false, ok = true;
        double seconds = 0.0;
        std::string error;
    };
    static constexpr uint32_t kChunkQueryPairs = 4;
    std::deque<Chunk> chunks;
    std::vector<VkFence> spareFences;
    uint32_t chunkQueries = 0;
    // The pass's pixel list (host-visible), copied into kSlotPixels per chunk.
    Buffer passList;
    // Early programs (the renderer's ProgramEvents) and the callables they
    // start (CallableSpeculation).
    std::shared_ptr<CallableSpeculation> speculation;
    // The planner's view of this device, filled at initialize.
    prism::material::DeviceMaterialCaps materialCaps;
    std::shared_ptr<prism::material::ProgramEvents> programEvents;
    int programListener = 0;
    int emitterListener = 0;

    // Submissions to `queue` and waits for the device to be idle: the early
    // image uploads below submit from their own thread.
    std::mutex queueMutex;
    // Early image uploads: textures are uploaded at full resolution from
    // their GPU copies as they are prepared (TextureService prepared
    // observers), while the scene still loads, until their estimated memory
    // reaches the texture budget. uploadImages takes those its scene uses,
    // with the storage and resolution it chose, and frees the others.
    struct EarlyImage {
        Image image;
        Storage storage = Storage::Float32;
    };
    std::mutex earlyMutex;
    std::condition_variable earlyChanged;
    std::unordered_map<std::string, EarlyImage> earlyImages;      // by GPU copy path
    std::unordered_set<std::string> earlySeen, residentPaths;   // requested; in imageCache
    std::deque<std::shared_ptr<const prism::TextureResource>> earlyQueue;
    std::thread earlyWorker;
    bool earlyStop = false, earlyPaused = false, earlyBusy = false;
    uint64_t earlyBytes = 0, earlyBudget = 0;
    // DeviceOptions::initialTextureBudgetMiB: the budget of the early uploads.
    int initialTextureBudgetMiB = 0;
    // DeviceOptions::initialTexturePrecision: the GPU texture precision of the early uploads.
    int initialTexturePrecision = 8;
    // The renderer's texture service (DeviceResources::textures): early
    // uploads observe it, scenes' images are read through it.
    std::shared_ptr<prism::TextureService> textures;
    // The renderer's progress model and logger, bound on the device's own
    // threads, and its note of varying emission (DeviceOptions).
    prism::Progress* progressModel = nullptr;
    prism::Logger const* logger = &prism::logging::Default();
    std::shared_ptr<prism::VaryingEmitterSignal> varyingEmitters;
    std::vector<gpu::ImageFootprint> earlyFootprints; // every image offered since the last scene
    uint32_t earlyUploaded = 0, earlySkipped = 0;
    double earlySeconds = 0.0;
    VkCommandPool earlyPool = VK_NULL_HANDLE;
    VkFence earlyFence = VK_NULL_HANDLE;
    bool unorm16Filterable = false;
    int textureObserver = 0;
    void earlyPrepared(std::shared_ptr<const prism::TextureResource> const& resource);
    void earlyLoop();
    bool earlyUpload(prism::TextureResource const& resource);
    // Stops the early uploads (waits for the one in progress) for uploadImages.
    void pauseEarly();
    void resumeEarly();

    // Texture streaming (texture_streaming.h). Each streamed image holds a
    // contiguous range of its mip levels, [finest, coarsest]: its VkImage is
    // allocated at the finest resident level's size, and sampling with
    // normalized coordinates clamps the level of detail to it by itself.
    // Changing the range creates a new image from the GPU copy's levels on
    // the streaming thread (its own command pool and fence; submissions
    // share the queue under queueMutex), and the render thread swaps the
    // descriptor and the GpuImage record before a dispatch, when no
    // submission of it is pending (dispatches wait for their fence), so no
    // descriptor is updated while in use. Feedback: every dispatch records
    // the finest level each image is asked for in a device buffer, copies it
    // to a free host buffer of a small ring and resets it in the same
    // submission; the streaming thread reads the copies (a dispatch without
    // a free buffer leaves the feedback to accumulate).
    struct StreamSource {
        size_t image = 0; // index in the scene's images
        GpuCopy copy;
        const prism::TextureResource* resource = nullptr;
    };
    struct StreamReady {
        size_t index = 0; // planner index
        Image image;
        uint32_t finest = 0;
    };
    struct Streaming {
        bool active = false; // the bound scene streams (render thread)
        std::mutex mutex;
        std::condition_variable changed;
        gpu::StreamingPlanner planner;
        std::vector<StreamSource> sources;
        std::vector<uint32_t> inFlight; // target being created (kNoRequest: none)
        std::vector<StreamReady> ready;
        std::vector<uint32_t> lastPlan;
        uint32_t lastPending = 0;
        static constexpr int kReadbacks = 3;
        Buffer readback[kReadbacks];
        int readbackState[kReadbacks] = {}; // 0 free, 1 copy submitted, 2 filled
        uint64_t readbackAccumulation[kReadbacks] = {};
        uint32_t feedbackImages = 0;
        uint64_t accumulation = 0;
        uint64_t phase = 0;
        bool replan = false, busy = false, paused = true, stop = false;
        bool hold = false, frozen = false, restartPending = false, upgraded = false, settleChanged = false;
        int holdSample = 0; // the pass a hold applies to (its sample index)
        bool fullFeedback = false, keepFeedback = false, afterPreview = false, resetFeedback = false;
        bool continues = false; // the next dispatch continues the last one, which kept its feedback
        uint32_t restarts = 0;
        int sample = 0; // of the current pass
        uint64_t roundsSinceFiner = 0;
        std::thread worker;
        VkCommandPool pool = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        // Statistics.
        std::atomic<uint64_t> uploads{0}, uploadedBytes{0}, feedbackRounds{0}, restartsTotal{0}, imageBytes{0};
        bool reportedBelow = false;
    } streaming;
    bool streamScene = false; // the scene being prepared asks for streaming
    int sceneTextureBudgetMiB = 0; // its prism:materials:gpuTextureBudgetMiB (0: automatic)
    int sceneTexturePrecision = 8; // its prism:materials:gpuTexturePrecision (8 or 16)
    bool memoryBudget = false; // VK_EXT_memory_budget
    // The cost profile (vulkan_cost_profile.h): asked for and supported. Its
    // per-pixel sums (device-local) are bound at kCostProfileSlot; image
    // renders clear them first (beginCostProfile) and write them out after.
    bool costProfile = false;
    Buffer costBuffer;
    // Volumes (vulkan_volumes.cpp): the buffer of the scene's grids and
    // records (device-local only), its layout, the host's copy of its
    // counters after each submission, and the thread ranges of the dispatches.
    Buffer volumeBuffer, volumeCounters;
    gpu::VolumeLayout volumeLayout;
    gpu::VolumeRanges volumeRanges;
    GpuFrame volumeView{}; // the view volumeRanges was measured with
    // The threads [first, end) of a dispatch that one submission runs.
    struct ThreadRange {
        uint32_t first = 0, end = 0;
    };
    // The scene has volumes and its kernels the code for them.
    bool rendersVolumes() const { return volumeBuffer.buffer && data && data->volumes; }
    // Uploads the scene's volumes (nothing when their grids are held already,
    // but the records); `others`: device memory the rest of the scene needs.
    bool uploadVolumes(uint64_t others, std::string* error);
    bool copyToVolumes(uint64_t offset, const uint32_t* words, uint64_t count, std::string* error);
    void releaseVolumes();
    bool dispatchVolumes(GpuFrame const& work, uint32_t threads, double* gpuSeconds, std::string* error,
                         std::function<bool()> const& stop);
    bool bindCostBuffer(VkDeviceSize bytes, std::string* error);
    bool beginCostProfile(uint32_t pixels, std::string* error);
    bool endCostProfile(unsigned width, unsigned height, std::string* error);
    // Device-local memory this process uses (VK_EXT_memory_budget; 0 without it).
    uint64_t deviceLocalUsage() const;
    void streamLoop();
    // Reads, converts and uploads levels [finest, ...) of each job into new
    // images (one submission on `pool`, waited with `fence`); false on failure.
    struct StreamJob {
        GpuCopy const* copy = nullptr;
        uint32_t finest = 0;
    };
    bool createStreamedImages(std::vector<StreamJob> const& jobs, VkCommandPool pool, VkFence fence,
                              std::vector<Image>* images, uint64_t* bytes, std::string* error);
    void pauseStreaming();
    void resumeStreaming();
    // Swaps in finished images (render thread, between submissions).
    void applyStreaming(bool newAccumulation);
    bool createFeedbackBuffers(uint32_t images, std::string* error);
    void beginWork(uint32_t mode, int sample);
    bool accumulationOutdated();
    bool settleResidency();
    TextureStreamingStats streamingStats();

    ~Impl();
    bool initialize(std::string* reason);
    uint32_t memoryType(uint32_t bits, VkMemoryPropertyFlags flags) const;
    // `type`: a specific memory type instead of the first matching one.
    bool createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, Buffer* buffer, bool hostVisible = true,
                      bool hostCached = false, uint32_t type = ~0u);
    void destroyBuffer(Buffer& buffer);
    // Where upload() puts the read-only scene slots: host-visible system
    // memory, device-local memory the host maps (ReBAR) and writes directly,
    // or device-local memory filled from staging copies (flushUploads).
    enum class Placement { Host, Mapped, Staged };
    Placement placement = Placement::Host;
    uint32_t localHeap = 0;     // the largest device-local heap
    uint32_t rebarType = ~0u;   // a DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT type on it
    Placement choosePlacement(uint64_t bufferBytes, uint64_t structureBytes);
    // Uploads a slot: host-visible for the slots the host touches per pass,
    // otherwise as `placement` says.
    // `tail`: `tailSize` more bytes after the `size` bytes of `bytes`.
    bool upload(int slot, const void* bytes, size_t size, const void* tail = nullptr, size_t tailSize = 0);
    bool flushUploads(std::string* error);
    void destroyStructure(AccelerationStructure& structure);
    VkCommandBuffer beginCommands();
    // `kernel`: a render kernel run (waitFence).
    bool submit(VkCommandBuffer commands, std::string* error, bool kernel = false);
    bool ensureScene(SceneManager& scene, std::string* error);
    // ensureScene's preparation; exceptions from it (out of host memory
    // included) are failures of ensureScene.
    bool prepareScene(SceneManager& scene, std::string* error);
    // ensureScene's update of the scene it holds when only some instances
    // moved (SceneManager::moves): their records and the top level. False
    // when it does not apply or failed; prepareScene then converts the scene.
    bool moveInstances(SceneManager& scene);
    // Generates the scene's MDL shader code and uploads its data; `compile`
    // tells whether its pipeline still has to be built (compilePipeline).
    // `keep`: the material buffers uploaded last are still bound (an
    // unchanged material code keeps them).
    bool prepareMaterials(std::shared_ptr<const gpu::MdlShaderCode>* code, bool* compile, std::string* error,
                          bool keep = false);
    // Builds the pipeline of `code`; runs while the scene uploads.
    bool compilePipeline(std::shared_ptr<const gpu::MdlShaderCode> const& shared, std::string* error);
    // The set's pipeline is built: the sealed plan against the speculation (load profile).
    void notePlanOutcome();
    // Copies the current plan's counts for MaterialPlan (newSet: a set was just planned).
    void publishPlanCounts(bool newSet);
    // The material set's KernelSetMarker (empty: none), set by prepareMaterials.
    std::filesystem::path kernelSetMarker;
    // Writes it once the set's compute kernel is ready.
    static void noteKernelBuilt(std::filesystem::path const& marker)
    {
        if (marker.empty()) return;
        std::error_code ignored;
        if (!std::filesystem::exists(marker, ignored)) {
            std::filesystem::create_directories(marker.parent_path(), ignored);
            std::ofstream(marker) << "compute kernel built\n";
        }
    }
    bool prepareLightAovs(std::string* error);
    bool buildCallablePipeline(std::shared_ptr<const gpu::MdlShaderCode> const& code, std::string const& reason,
                               std::string* error);
    bool uploadImages(std::string* error);
    // Sets the size and mip levels of `out` (format set).
    void finishImage(PreparedImage& out, int width, int height) const;
    // The texels of `copy`, reduced `shift` times, in its storage.
    bool prepareImageFromCopy(GpuCopy const& copy, int shift, PreparedImage& out, uint64_t* readNanoseconds,
                              uint64_t* convertNanoseconds) const;
    // Creates the image of `prepared`, recording its upload and mipmaps.
    bool recordImage(VkCommandBuffer commands, PreparedImage const& prepared, Buffer const& staging, Image* image);
    void destroyImage(Image& image);
    // With `keepBottomLevel`, only the top level is rebuilt. With
    // `motionMode` (a blurring render, motion.overlay set) the deforming
    // prototypes' structures and the top level allow updates (refits per
    // pass) and keep what their updates need (motion).
    // `sameInstances`: the top level's instances are those it was built from.
    bool buildAccelerationStructures(bool keepBottomLevel, std::string* error, bool motionMode = false,
                                     bool sameInstances = false);
    // One structure build: its geometry, build inputs and sizes.
    struct StructureBuild {
        VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        VkAccelerationStructureBuildRangeInfoKHR range{};
        VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        VkDeviceSize scratchOffset = 0;
    };
    // The bottom level of prototype `p` (its spheres' boxes at `boxes`), of a
    // split instance's part (its indices at `partIndices`, ending on the
    // inactive vertex `inactive`), and the top level of `entries` instances
    // (at `instances`). The sizes do not depend on the addresses (0 for an
    // estimate).
    StructureBuild prototypeBuild(GpuSceneData const& d, size_t p, bool refits, VkDeviceAddress boxes);
    StructureBuild partBuild(GpuSceneData const& d, gpu::InstanceSplit::Part const& part, uint32_t inactive,
                             VkDeviceAddress partIndices);
    StructureBuild topBuild(uint32_t entries, bool motionMode, VkDeviceAddress instances);
    // Of scratch offsets and bases.
    VkDeviceSize scratchAlignment() const;
    // The device-local memory buildAccelerationStructures(keepBottomLevel)
    // allocates for `d` and the planned instance split; structures it keeps
    // are not counted (choosePlacement's estimate).
    gpu::AccelerationMemory accelerationMemory(GpuSceneData const& d, bool keepBottomLevel);
    // Device memory of the images held, the early uploads included.
    uint64_t residentTextures();
    // The free device-local memory (gpu::FreeDeviceMemory) and the heap's
    // budget; false without VK_EXT_memory_budget.
    bool freeDeviceMemory(uint64_t* bytes, uint64_t* heapBudget = nullptr);

    // Motion blur (docs/motion_blur.md):
    // a blurring render binds the motion overlay's light data in place of
    // the static scene's, and before each pass writes the instant's entries
    // (instances, deformed vertices, moving lights; GpuMotion::at) and refits
    // the deforming bottom levels and the top level (rebuilt every
    // kTopLevelRebuild updates). Motion blur off binds the static scene again.
    struct Motion {
        std::unique_ptr<gpu::GpuMotion> overlay;
        bool bound = false;          // the slots and structures hold the overlay
        double time = 0.0;           // the instant they hold
        bool placed = false;         // `time` is valid
        uint32_t updates = 0;        // top-level updates since its last build
        Buffer instances;            // the top level's instances (host-visible)
        Buffer boxes;                // AABBs of deforming sphere prototypes (host-visible)
        std::unordered_map<uint32_t, size_t> boxOffsets;  // by prototype: first box in `boxes`
        Buffer scratch;              // update scratch
        Buffer staging;              // entries copied into device-local slots
        struct Refit {
            uint32_t structure = 0;
            VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
            uint32_t primitives = 0;
            VkDeviceSize scratchOffset = 0;
        };
        std::vector<Refit> refits;
        VkAccelerationStructureGeometryKHR top{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        uint32_t topCount = 0;
        VkDeviceSize topScratchOffset = 0;
    } motion;
    static constexpr uint32_t kTopLevelRebuild = 16;
    bool setInstant(SceneManager& scene, std::shared_ptr<const prism::motion::Layer> const& layer, double time,
                    std::string* error);
    // Writes `bytes` at `offset` of a scene slot: directly when it is mapped,
    // otherwise through `motion.staging` (`copies`, recorded by setInstant).
    void writeEntries(int slot, VkDeviceSize offset, const void* bytes, size_t size,
                      std::vector<std::pair<int, VkBufferCopy>>& copies, std::vector<uint8_t>& staged);
    void releaseMotion();
    bool writeDescriptors(std::string* error);
    bool setCausticAim(std::vector<float4> const& targets, std::string* error); // VulkanDevice::SetCausticAim
    void* renderBuffer(int slot, size_t bytes);
    // Whether render buffers of `bytes` more fit in device-local memory: as
    // for the scene buffers (choosePlacement), the rest of the texture
    // budget must still fit after them.
    bool renderBufferFits(uint64_t bytes);
    // Whether `enough` holds, if need be once the previews kept on the card that nothing uses
    // gave their memory back.
    bool makeRoom(std::function<bool()> const& enough);
    // Copies `regions` (the same offsets on both sides) of a device-local
    // render slot to its host view or back, or zeroes them on the device
    // (srcOffset, size), after the work submitted before; waits for the copy.
    // A slot in host memory needs no copy (Clear zeroes it in place).
    enum class Sync { Download, Upload, Clear };
    bool syncRenderBuffer(int slot, std::vector<VkBufferCopy> const& regions, Sync sync, std::string* error);
    // `stop`: polled between the submissions of a dispatch that has several; true ends it (false is returned).
    bool dispatch(GpuFrame const& frame, uint32_t threads, double* gpuSeconds, std::string* error,
                  std::function<bool()> const& stop);
    // The scene renders with the compute kernel (not callables).
    bool kernelLayout() const { return pipeline != VK_NULL_HANDLE && !callables; }
    // Records and submits a kernel run: waiting for it (chunk null), or
    // queued as chunk, which then reads the pass list from entry `offset`.
    // `range`: only those threads (scenes with volumes).
    bool run(GpuFrame const& frame, uint32_t threads, Chunk* chunk, size_t offset, double* gpuSeconds,
             std::string* error, ThreadRange const* range = nullptr);
    bool beginChunks(size_t entries, std::string* error);
    bool submitChunk(GpuFrame const& frame, uint32_t threads, size_t offset, std::string* error);
    bool waitChunk(double* gpuSeconds, std::string* error);
    // Waits for chunk and releases its command buffer and fence.
    void finishChunk(Chunk& chunk);
    // Finishes every queued chunk (their results stay for waitChunk); false
    // when one failed.
    bool drainChunks(std::string* error);

    // The filtered preview's filter (vulkan_preview_filter.h): its
    // feature (64-bit integers) is enabled with the device when the GPU has
    // it (previewFilterUnavailable empty); created at its first use.
    std::string previewFilterUnavailable;
    std::mutex previewFilterMutex;
    bool previewFilterTried = false;
    std::unique_ptr<vulkan::VulkanPreviewFilter> previewFilter;
    vulkan::VulkanPreviewFilter* gpuPreviewFilter();

    // Previews that stay on the card (vulkan_card_preview.h): the device was created with
    // their extensions; made at the first one. m_renderMutex held.
    bool sharesMemory = false;
    std::string cardPreviewUnavailable;
    std::shared_ptr<vulkan::VulkanCardPreview> cardPreview;
    Buffer cardOutput; // the traced colour, bound in place of kSlotOutput's buffer
    bool beginCardPreview(PreviewRequest const& request, std::string* error);
    bool finishCardPreview(PreviewRequest const& request, std::string* error);
    bool trimCardPreviews(std::chrono::milliseconds unused, bool* freed = nullptr);
    // Binds `buffer` to a slot of the kernels. Nothing in flight uses the set.
    void bindSlot(int slot, Buffer const& buffer);

#if PRISM_HAS_VK_OIDN
    // The denoiser (vk_oidn): its features are enabled with the device when
    // the GPU has them (denoiseUnavailable empty); it is created at its
    // first use, which logs once which denoiser the device uses.
    std::vector<const char*> enabledExtensions;
    std::string denoiseUnavailable;
    std::mutex denoiserMutex;
    bool denoiserTried = false;
    std::shared_ptr<vulkan::VulkanDenoiser> denoiser;
    std::shared_ptr<vulkan::VulkanDenoiser> gpuDenoiser();
#endif
};

} // namespace prism::device
