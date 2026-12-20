#pragma once

// Every PRISM_* name the sources mention, with its class (docs/environment.md).
// prism_environment_classes_test fails when a name in src/, include/ or
// python/ is missing here.
//   A  the default of a setting, in every front end: flag > RenderSettings >
//      variable > built-in default
//   B  a renderer option: the variable is its default; a keyword overrides it
//   C  a deep override that changes images and has no setting: unsupported,
//      outside the compatibility contract, warned about once when set
//   D  diagnostics, profiling, tuning and test hooks: not contract
//   N  not an environment variable (a feature or shader token)

#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string_view>

namespace prism::environment {

enum class Class : char { SettingDefault = 'A', RendererOption = 'B', Override = 'C', Diagnostic = 'D', NotVariable = 'N' };

struct Variable {
    std::string_view name;
    Class kind;
};

inline constexpr Class A = Class::SettingDefault;
inline constexpr Class B = Class::RendererOption;
inline constexpr Class C = Class::Override;
inline constexpr Class D = Class::Diagnostic;
inline constexpr Class N = Class::NotVariable;

inline constexpr Variable kVariables[] = {
    // A: setting defaults
    {"PRISM_BACKDROP", A}, {"PRISM_BVH_QUALITY", A}, {"PRISM_CAUSTIC_PASS", A}, {"PRISM_DEVICE", A},
    {"PRISM_DISPLACEMENT_LEVEL", A}, {"PRISM_DISPLACEMENT_MAX_FACES", A},
    {"PRISM_GPU_TEXTURE_BUDGET_MIB", A}, {"PRISM_GPU_TEXTURE_FILTER", A},
    {"PRISM_GPU_TEXTURE_PRECISION", A}, {"PRISM_GPU_TEXTURE_STREAMING", A},
    {"PRISM_LAYER_SPLIT", A}, {"PRISM_MATERIALX_REPAIRS", A}, {"PRISM_MDL_COMPILE_MODE", A},
    {"PRISM_MEDIA_UNITS", A}, {"PRISM_MNEE", A}, {"PRISM_PIXEL_CENTERS", A},
    {"PRISM_SHARED_TANGENTS", A}, {"PRISM_SSS_FALLBACK", A}, {"PRISM_SUBDIVISION_BUDGET_FACES", A},
    {"PRISM_SUBDIVISION_LEVEL", A}, {"PRISM_SUBDIVISION_MAX_FACES", A}, {"PRISM_UNTAGGED_COLORS", A},

    // B: renderer options
    {"PRISM_CACHE", B}, {"PRISM_CACHE_DIR", B}, {"PRISM_CACHE_MAX_AGE_DAYS", B},
    {"PRISM_CACHE_MIN_FREE_GB", B}, {"PRISM_CACHE_RECENT_USE_HOURS", B}, {"PRISM_DISABLE_GENERATION_CACHE", B},
    {"PRISM_DISABLE_METAL", B}, {"PRISM_DISABLE_VULKAN", B}, {"PRISM_DISK_CACHE_GB", B},
    {"PRISM_DLL_PATH", B}, {"PRISM_DXC", B}, {"PRISM_HYDRA_NATIVE_TASKS", B}, {"PRISM_HYDRA_SETTINGS", B}, {"PRISM_MATERIALX_LIBRARY_PATH", B},
    {"PRISM_MATERIALX_MDL", B}, {"PRISM_MATERIAL_CACHE_MB", B}, {"PRISM_MATERIAL_PREWARM", B},
    {"PRISM_MATERIAL_THREADS", B}, {"PRISM_MDL_RESOURCE_MODE", B}, {"PRISM_MDL_SDK_LIBRARY", B},
    {"PRISM_MDL_SDK_ROOT", B}, {"PRISM_METAL_SHADER_PATH", B}, {"PRISM_PREPARATION_MB", B},
    {"PRISM_SESSION_CACHE_GB", B}, {"PRISM_SHADER_CACHE_GB", B}, {"PRISM_SHADER_CACHE_MAX_AGE_DAYS", B},
    {"PRISM_TEXTURE_BACKGROUND_WRITES", B}, {"PRISM_TEXTURE_CACHE_MB", B}, {"PRISM_TEXTURE_COMPRESSION", B},
    {"PRISM_TEXTURE_OPEN_FILES", B}, {"PRISM_TEXTURE_PREPARE", B}, {"PRISM_TEXTURE_PREPARE_MB", B},
    {"PRISM_TEXTURE_SAMPLER", B}, {"PRISM_TEXTURE_THREADS", B}, {"PRISM_TEXTURE_WRITER_THREADS", B},
    {"PRISM_THREADS", B}, {"PRISM_WORKING_SPACE", B},

    // C: deep overrides that change images (unsupported; warned about once)
    {"PRISM_COLOR_PASS_THROUGH", C}, {"PRISM_DF_TABLE_FILTER", C}, {"PRISM_ENVIRONMENT_LOOKUP", C},
    {"PRISM_GPU_MEDIUM_GUIDING", C}, {"PRISM_GPU_SAMPLE_BATCH", C}, {"PRISM_MATERIALX_PRUNE", C},
    {"PRISM_MAX_VARYING_EMITTER_TRIANGLES", C}, {"PRISM_MDL_FOLD", C}, {"PRISM_MOTION_LIGHTS", C},
    {"PRISM_MOTION_TIME", C},

    // D: diagnostics, profiling, tuning and test hooks
    {"PRISM_CACHE_VERBOSE", D}, {"PRISM_CAUSTIC_DEBUG", D}, {"PRISM_CLI_EARLY_DEVICE", D},
    {"PRISM_DUMP_CAMERA_RAYS", D}, {"PRISM_DXC_JOBS", D}, {"PRISM_DXC_MEMORY_MIB", D},
    {"PRISM_DXC_SPIRV_OPT", D}, {"PRISM_GPU_AS_SCRATCH_MIB", D},
    {"PRISM_GPU_BACKGROUND_TEARDOWN", D}, {"PRISM_GPU_BATCH_TARGET_MS", D},
    {"PRISM_GPU_COPY_FROM_SOURCE", D}, {"PRISM_GPU_COST_PROFILE", D}, {"PRISM_GPU_DEBUG", D},
    {"PRISM_GPU_DENOISER", D}, {"PRISM_GPU_DUMP_PROGRAMS", D}, {"PRISM_GPU_FAIL_DISPATCH_AT", D},
    {"PRISM_GPU_FREE_MEMORY_MIB", D},
    {"PRISM_GPU_GUIDES_ONLY", D}, {"PRISM_GPU_KERNEL_FEATURES", D}, {"PRISM_GPU_MAX_BUFFER_BYTES", D},
    {"PRISM_GPU_MERGE_PROGRAMS", D}, {"PRISM_GPU_OMIT_MEDIUM_GUIDING", D},
    {"PRISM_GPU_PASS_CHUNKS_IN_FLIGHT", D}, {"PRISM_GPU_PREPARATION_PREVIEW", D},
    {"PRISM_GPU_PREPARATION_PREVIEW_DELAY_MS", D}, {"PRISM_GPU_PREPARATION_PREVIEW_MAX_MIB", D},
    {"PRISM_GPU_PREPARATION_PREVIEW_THREADS", D}, {"PRISM_GPU_PROGRAM_REPORT", D},
    {"PRISM_GPU_SCENE_BUFFERS", D}, {"PRISM_GPU_SIMULATE_DENOISE_FAILURE", D},
    {"PRISM_GPU_SIMULATE_DEVICE_LOST", D},
    {"PRISM_GPU_SIMULATE_TIMEOUT", D}, {"PRISM_GPU_STRICT", D}, {"PRISM_GPU_STREAMING_BATCH_MIB", D},
    {"PRISM_GPU_STREAMING_FEEDBACK", D}, {"PRISM_GPU_STREAMING_FEEDBACK_STRIDE", D},
    {"PRISM_GPU_STREAMING_LOD_MARGIN", D}, {"PRISM_GPU_STREAMING_RESTART_SAMPLES", D},
    {"PRISM_GPU_STREAMING_SETTLE_MIN_ROUNDS", D}, {"PRISM_GPU_STREAMING_SETTLE_ROUNDS", D},
    {"PRISM_GPU_STREAMING_SETTLE_SECONDS", D}, {"PRISM_GPU_STREAMING_TAIL", D},
    {"PRISM_GPU_STREAMING_THRESHOLD", D}, {"PRISM_GPU_TEARDOWN_EXIT_SECONDS", D},
    {"PRISM_GPU_TEXTURE_BLIT_MIPS", D}, {"PRISM_GPU_TEXTURE_COPIES", D}, {"PRISM_GPU_TIMEOUT_SECONDS", D},
    {"PRISM_GPU_VERBOSE", D}, {"PRISM_LOAD_PROFILE", D}, {"PRISM_MATERIAL_COMPILE_ORDER", D},
    {"PRISM_MATERIAL_CONVERSION", D}, {"PRISM_MATERIAL_PREVIEW_SCENE", D}, {"PRISM_MATERIAL_TEMPLATE_DEBUG", D},
    {"PRISM_MDL_DAG_STATS", D}, {"PRISM_MDL_HLSL_OPTIONS", D}, {"PRISM_MDL_OBSERVE_BESIDE_JIT", D},
    {"PRISM_MDL_VERBOSE", D}, {"PRISM_METAL_BINARY_ARCHIVE", D}, {"PRISM_METAL_CALLABLES", D},
    {"PRISM_METAL_FP_CONTRACT", D}, {"PRISM_METAL_IR_CONVERTER", D}, {"PRISM_METAL_KERNEL_FROM_PROGRAMS", D},
    {"PRISM_METAL_LEGACY_MATH_OPTIONS", D}, {"PRISM_METAL_MATH_MODE", D}, {"PRISM_METAL_SHADER_SALT", D},
    {"PRISM_MNEE_DEBUG", D},
    {"PRISM_PROFILE", D}, {"PRISM_PROFILE_BUFFERS", D}, {"PRISM_RENDER_PROFILE", D},
    {"PRISM_SHADER_DIR", D}, {"PRISM_SKIP_PATH_CHECK", D}, {"PRISM_SKIP_RUNTIME_CHECK", D},
    // Temporary preview comparison switches and timing logs.
    {"PRISM_TMP_FILTER_MS", D}, {"PRISM_TMP_PREVIEW_CAP", D}, {"PRISM_TMP_PREVIEW_COST_FILTER", D},
    {"PRISM_TMP_PREVIEW_FIREFLY", D}, {"PRISM_TMP_PREVIEW_GPU_FILTER_DUMP", D},
    {"PRISM_TMP_PREVIEW_GUIDES", D}, {"PRISM_TMP_PREVIEW_LIGHT_UPSCALE", D}, {"PRISM_TMP_PREVIEW_LOG", D},
    {"PRISM_TMP_PREVIEW_PLACEMENT", D}, {"PRISM_TMP_PREVIEW_PLANE", D},
    {"PRISM_TMP_PREVIEW_SHADOW_SAMPLES", D}, {"PRISM_TMP_PREVIEW_UPSAMPLE", D},
    {"PRISM_TMP_PREVIEW_UPSCALE", D}, {"PRISM_TMP_UPSCALE_TIMING", D},
    {"PRISM_TANGENT_FRAME_LOG", D}, {"PRISM_TEST_BROKEN_SHADER", D}, {"PRISM_TEST_COAT_ALBEDO_SCALE", D}, {"PRISM_TEST_DENOISE_RESOLVE", D},
    {"PRISM_TEST_GPU_PREPARATION_DELAY_MS", D}, {"PRISM_TEST_GPU_PREVIEW_MAX_SAMPLES", D},
    {"PRISM_TEST_GPU_TEARDOWN_DELAY_MS", D}, {"PRISM_TEST_PREVIEW_DELAY_MS", D},
    {"PRISM_TEST_RENDER_FAILURE", D}, {"PRISM_TEST_SNAPSHOT_FAILURE", D},
    {"PRISM_TEST_SPECULAR_ALBEDO_ALPHA_VARIANT", D},
    {"PRISM_TEST_SPECULAR_ALBEDO_SCALE", D}, {"PRISM_TEST_SPECULAR_ANISOTROPY_SCALE", D},
    {"PRISM_TEST_TEXTURE_WRITE_FAIL_AFTER", D}, {"PRISM_TEST_VULKAN_CREATE_DELAY_MS", D},
    {"PRISM_TEST_VULKAN_DRIVER_DELAY_MS", D}, {"PRISM_VERBOSE_LIGHTS", D}, {"PRISM_VK_OIDN_WEIGHTS", D},
    {"PRISM_VULKAN_CALLABLES", D}, {"PRISM_VULKAN_CALLABLE_SAMPLE_BATCHES", D},
    {"PRISM_VULKAN_CALLABLE_THRESHOLD_KIB", D}, {"PRISM_VULKAN_CHECK_ESTIMATE", D},
    {"PRISM_VULKAN_COMPILE_THREADS", D}, {"PRISM_VULKAN_DRIVER_MEMORY_MIB", D}, {"PRISM_VULKAN_EARLY_IMAGES", D},
    {"PRISM_VULKAN_HARDWARE_CULLING", D}, {"PRISM_VULKAN_HARDWARE_REORDER", D},
    {"PRISM_VULKAN_KERNEL_FROM_PROGRAMS", D}, {"PRISM_VULKAN_MAX_ALLOCATIONS", D},
    {"PRISM_VULKAN_MAX_GROUP_COUNT_X", D}, {"PRISM_VULKAN_MAX_IMAGES", D}, {"PRISM_VULKAN_MAX_SPIRV_MIB", D},
    {"PRISM_VULKAN_PARALLEL_PIPELINE", D}, {"PRISM_VULKAN_PERSISTENT_THREADS", D},
    {"PRISM_VULKAN_PIPELINE_CACHE", D}, {"PRISM_VULKAN_PIPELINE_LIBRARIES", D}, {"PRISM_VULKAN_PIPELINE_STATS", D},
    {"PRISM_VULKAN_PREDICT_RAYGEN", D}, {"PRISM_VULKAN_PROGRAM_LAYOUT", D}, {"PRISM_VULKAN_RAY_PAYLOAD_BYTES", D},
    {"PRISM_VULKAN_REORDER", D}, {"PRISM_VULKAN_RETRY_LARGE", D}, {"PRISM_VULKAN_SALT_RAYGEN", D},
    {"PRISM_VULKAN_SHADER_SALT", D}, {"PRISM_VULKAN_SPLIT_CUTOUTS", D}, {"PRISM_VULKAN_SPLIT_PROGRAM_KIB", D},
    {"PRISM_VULKAN_TRIM_CALLABLES", D},

    // N: kernel feature and shader tokens, not variables
    {"PRISM_COST", N}, {"PRISM_COST_CLOCK_TOKEN", N}, {"PRISM_FEATURE_ANALYTIC_LIGHTS", N},
    {"PRISM_FEATURE_CAUSTIC_PASS", N}, {"PRISM_FEATURE_CULLING", N}, {"PRISM_FEATURE_CUTOUTS", N},
    {"PRISM_FEATURE_DISPERSION", N}, {"PRISM_FEATURE_FUSED_LIGHTS", N}, {"PRISM_FEATURE_LIGHT_LINKING", N},
    {"PRISM_FEATURE_LIGHT_LOBES", N}, {"PRISM_FEATURE_MATCHED_BOUNDARY", N}, {"PRISM_FEATURE_MEDIA", N},
    {"PRISM_FEATURE_MEDIUM_GUIDING", N}, {"PRISM_FEATURE_MEDIUM_SCATTERING", N}, {"PRISM_FEATURE_MNEE", N},
    {"PRISM_FEATURE_MOTION", N}, {"PRISM_FEATURE_MULTIPLE_DOMES", N}, {"PRISM_FEATURE_PHASE_LOBES", N},
    {"PRISM_FEATURE_REFERENCE_TEXTURES", N}, {"PRISM_FEATURE_SAMPLING_OPTIONS", N},
    {"PRISM_FEATURE_SHAPED_LIGHTS", N}, {"PRISM_FEATURE_SPHERES", N}, {"PRISM_FEATURE_TEXTURED_LIGHTS", N},
    {"PRISM_FEATURE_TEXTURE_FEEDBACK", N}, {"PRISM_FEATURE_THIN_WALLS", N},
};

// Warns once per process on stderr for every class C variable that is set,
// whichever front end started the process. Called where the front ends read
// their environment defaults.
inline void WarnUnsupportedOverrides()
{
    static std::once_flag once;
    std::call_once(once, [] {
        for (Variable const& variable : kVariables) {
            if (variable.kind != Class::Override) continue;
            // string_view of a literal: null-terminated.
            const char* value = std::getenv(variable.name.data());
            if (value && *value)
                std::fprintf(stderr,
                             "PrismRT: %s is an unsupported override that changes images; it is outside the "
                             "compatibility contract (docs/environment.md)\n",
                             variable.name.data());
        }
    });
}

} // namespace prism::environment
