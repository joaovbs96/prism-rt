#pragma once

// The renderer's options (docs/sdk.md): what
// was read from process-wide environment variables at each use is one struct
// that hosts fill, by default from the environment (FromEnvironment), and
// hand to a prism::Renderer. Nothing below the front ends reads these
// environment variables. Standard library types only. File names in
// std::string are UTF-8 on every platform, here and in the other headers.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "defaults.h"
#include "export.h"

namespace prism {

// Colour management (docs/color_management.md).
struct ColorOptions {
    std::string config;       // OCIO config file or URI; empty: the built-in studio config ($OCIO in FromEnvironment)
    // empty: the renderingColorSpace's, else linear Rec.709 (defaults::kWorkingSpace;
    // the config's scene_linear role if it has none). "acescg" renders in ACEScg.
    std::string workingSpace;
    std::string display;      // empty: the config's default display
    std::string view;         // empty: Un-tone-mapped with the built-in config, else the display's default view
    // UsdRenderSettings.renderingColorSpace (lin_rec709_scene, lin_ap1_scene,
    // data, ...): the working space when workingSpace is empty.
    std::string renderingColorSpace;
    // The scene-linear space of the EXR images prism::io::Write and the CLI
    // write (prism:color:outputSpace, --output-space): the colour and the
    // light AOVs are converted from the working space to it and the file is
    // tagged with it. Empty or "working": the working space. An 8-bit image
    // is display-encoded from the working space, whatever this is. The
    // Hydra delegate keeps its own prism:color:outputSpace and leaves this
    // empty.
    std::string outputSpace;
    bool operator==(ColorOptions const&) const = default;
};

struct MaterialOptions {
    std::string materialxLibraries;   // PRISM_MATERIALX_LIBRARY_PATH
    std::string materialxMdlPath;     // PRISM_MATERIALX_MDL (empty: <libraries>/mdl)
    // Subsurface scattering renders its diffuse lobe (PRISM_SSS_FALLBACK;
    // the front ends' prism:materials:sssFallback overrides it).
    bool sssFallback = defaults::kSssFallback;
    // The MaterialX document repairs materials compile with
    // (PRISM_MATERIALX_REPAIRS; the front ends' prism:materials:materialxRepairs
    // overrides it): "all" (the default), "none" (documents as MaterialX's MDL
    // generator alone compiles them), or a list of repairs to disable and
    // enable ("-thin-walled", "none,+connection-types");
    // docs/materialx_compatibility.md names them.
    std::string materialxRepairs = defaults::kMaterialxRepairs;
    // What colours authored without a colour space are read as
    // (PRISM_UNTAGGED_COLORS; the front ends' prism:materials:untaggedColors
    // overrides it; docs/color_management.md): "lin_rec709" (the default, as
    // the USD and MaterialX specifications define them) or "working" (values
    // in the working space, as earlier releases read them). A tag always wins.
    std::string untaggedColors = defaults::kUntaggedColors;
    // How the lengths and coefficients of media (subsurface radius,
    // transmission depth, volume coefficients, glTF attenuation distance) are
    // read (PRISM_MEDIA_UNITS; the front ends' prism:materials:mediaUnits
    // overrides it; docs/site/media_units.md): "scene" (the default: every value in
    // scene units, as authored) or "auto" (each value in its specification's
    // unit, converted to scene units with the scene's metres per unit,
    // SceneOptions::metersPerUnit).
    std::string mediaUnits = defaults::kMediaUnits;
    // Prefetch compile policy (PRISM_MDL_COMPILE_MODE): Auto folds every
    // class parameter that no material of a batch needs to rebind (the glTF
    // and OBJ loaders' materials compile as with Shared); Class
    // keeps all but strings runtime arguments; Shared compiles the materials
    // of one MDL class into one program: what all of them agree on is folded
    // (and the closure branches it disables pruned), the rest stays runtime
    // arguments. Every mode renders the same material.
    enum class CompileMode { Auto, Class, Shared };
    CompileMode compileMode = CompileMode::Auto;
    // Scene-independent material initialization started ahead of the first
    // material (PRISM_MATERIAL_PREWARM=0 disables it).
    bool prewarm = true;
    // A batch's textures are prepared ahead of its compiles
    // (PRISM_TEXTURE_PREPARE=serial leaves them to the compiles).
    bool parallelTexturePreparation = true;
    // Generated MDL templates are reused from memory and disk
    // (PRISM_DISABLE_GENERATION_CACHE disables it; for measurement).
    bool generationCache = true;
    // How compiled materials read their textures (PRISM_MDL_RESOURCE_MODE):
    // auto, custom (PrismRT's texture runtime) or builtin (the MDL SDK's).
    std::string mdlResourceMode = "auto";
};

// Resource limits; 0 is the built-in default.
struct PRISM_API Limits {
    // CPU threads the process uses for rendering and loading (render passes,
    // mesh and material work, Embree): PRISM_THREADS. 0 is all the hardware
    // threads. Process-wide while this renderer lives: a tbb::global_control,
    // so with several renderers the smallest limit applies.
    unsigned threads = 0;
    unsigned materialThreads = 0;     // PRISM_MATERIAL_THREADS (1-64)
    unsigned textureThreads = 0;      // PRISM_TEXTURE_THREADS (1-64)
    // Unused compiled materials kept in memory: PRISM_MATERIAL_CACHE_MB
    // (default 512). Process-wide: the largest any renderer asks for.
    uint64_t materialCacheMiB = 0;
    // Material compiles and template binds admitted at once:
    // PRISM_PREPARATION_MB (default 2048). Process-wide: the largest.
    uint64_t preparationMiB = 0;
    // Texture preparations admitted at once: PRISM_TEXTURE_PREPARE_MB
    // (default an eighth of memory in [2, 16] GiB). Process-wide: the first
    // renderer's.
    uint64_t texturePrepareMiB = 0;
    // The persistent caches' disk budget in GiB: PRISM_DISK_CACHE_GB
    // (default min(16 GiB, 5% of the volume), at least 4 GiB). Process-wide:
    // the first renderer's.
    double diskCacheGiB = 0.0;
    // The installation pool's budget in GiB (shaders, pipeline caches, GPU
    // programs, generated MDL): PRISM_SHADER_CACHE_GB; 0 is the default,
    // defaults::kShaderCacheBudget*. Process-wide: the first renderer's.
    double shaderCacheGiB = 0.0;
    // Bytes in GiB this process may write into the scene pool before further
    // entries are kept only until it exits: PRISM_SESSION_CACHE_GB; 0 is no
    // cap (the default). Process-wide: the first renderer's.
    double sessionCacheGiB = 0.0;
    // Days after which unused cache files are removed, scene and
    // installation pool: PRISM_CACHE_MAX_AGE_DAYS,
    // PRISM_SHADER_CACHE_MAX_AGE_DAYS. -1 is the default
    // (defaults::kCacheMaxAgeDays, kShaderCacheMaxAgeDays); 0 is no age limit.
    int cacheMaxAgeDays = -1;
    int shaderCacheMaxAgeDays = -1;
    // Hours during which a used file is spared by budget eviction:
    // PRISM_CACHE_RECENT_USE_HOURS. -1 is the default
    // (defaults::kCacheRecentUseHours); 0 is no grace.
    int cacheRecentUseHours = -1;
    // Free space in GiB the caches leave on their volume:
    // PRISM_CACHE_MIN_FREE_GB; 0 is the default (defaults::kCacheMinFree*).
    // Process-wide: the first renderer's.
    double cacheMinFreeGiB = 0.0;
    // OIIO's texture tile cache: PRISM_TEXTURE_CACHE_MB (default a
    // sixteenth of memory in [512, 4096] MiB).
    uint64_t textureCacheMiB = 0;
    // Files OIIO keeps open: PRISM_TEXTURE_OPEN_FILES (default the stdio
    // limit less 512, in [100, 7680]).
    unsigned textureOpenFiles = 0;
    // Threads writing prepared textures in the background:
    // PRISM_TEXTURE_WRITER_THREADS (default the hardware threads).
    unsigned textureWriterThreads = 0;

    // Material compile workers: materialThreads, else half the hardware
    // threads, at most 8.
    unsigned MaterialWorkers() const;
    // Textures a material batch prepares concurrently: textureThreads, else
    // as MaterialWorkers.
    unsigned TexturePreparationThreads() const;
};

struct TextureOptions {
    // Compression of prepared textures: PRISM_TEXTURE_COMPRESSION
    // (empty: zip:1).
    std::string compression;
    // Prepared .tx.exr files are written after their GPU-ready copies are
    // published (PRISM_TEXTURE_BACKGROUND_WRITES=0 writes them first).
    bool backgroundWrites = true;
    // Texture lookups through Prism's port of OpenImageIO's filter, which
    // reads the prepared textures' tiles itself, instead of OpenImageIO's
    // texture system (default); PRISM_TEXTURE_SAMPLER=oiio selects
    // OpenImageIO's texture system. Both give the same values; the port has
    // no tile cache budget yet.
    bool nativeSampler = true;
};

struct DeviceOptions {
    bool disableVulkan = false;       // PRISM_DISABLE_VULKAN (tests)
    bool disableMetal = false;        // PRISM_DISABLE_METAL
    // The GPU texture budget a device assumes before a scene sets one (its
    // early texture uploads): PRISM_GPU_TEXTURE_BUDGET_MIB; 0 is automatic.
    int initialTextureBudgetMiB = defaults::kGpuTextureBudgetMiB;
    // The GPU texture precision (8 or 16 bits) of those early uploads:
    // PRISM_GPU_TEXTURE_PRECISION.
    int initialTexturePrecision = defaults::kGpuTexturePrecision;
};

enum class LogLevel { Debug, Info, Warning, Error };

// Called for each message the renderer's level and categories let through,
// possibly on several threads at once.
using LogSink = std::function<void(LogLevel level, std::string_view category, std::string_view message)>;

struct PRISM_API RendererOptions {
    // Colour management. An empty config is $OCIO in FromEnvironment and the
    // built-in studio config otherwise.
    ColorOptions color;
    MaterialOptions materials;
    Limits limits;
    TextureOptions textures;
    DeviceOptions devices;
    // Diagnostics: the sink (empty: standard error), the level, and the
    // categories whose debug output is on (PRISM_MDL_VERBOSE: "mdl",
    // PRISM_GPU_VERBOSE: "gpu", PRISM_VERBOSE_LIGHTS: "lights").
    LogSink log;
    LogLevel logLevel = LogLevel::Warning;
    std::vector<std::string> debugCategories;
    // The root of the persistent caches (PRISM_CACHE_DIR); empty: the
    // platform's cache directory (DefaultCacheDirectory). Process-wide: the
    // first renderer's.
    std::filesystem::path cacheDirectory;
    // The persistent caches (docs/caches.md) are used: PRISM_CACHE=off turns
    // them off in FromEnvironment, and the CLI's --no-cache and the Hydra
    // render setting prism:device:cacheEnabled override it. Off, nothing is read
    // from or written to the cache folders: the files this renderer needs go
    // to a folder private to the process, removed when it exits. Process-wide:
    // the caches are on only while every renderer of the process asks for
    // them.
    bool cacheEnabled = true;

    // cacheDirectory, or the platform's cache directory when it is empty.
    std::filesystem::path CacheRoot() const;

    // The front ends' defaults: every field from its environment variable
    // (OCIO, PRISM_*), the built-in default where it is unset. Invalid values
    // are reported on std::cerr and take the default.
    static RendererOptions FromEnvironment();
};

// The platform's per-user cache directory for PrismRT:
// %LOCALAPPDATA%/PrismRT/cache on Windows, ~/Library/Caches/PrismRT/cache on
// macOS, $XDG_CACHE_HOME/PrismRT/cache (~/.cache/PrismRT/cache when
// XDG_CACHE_HOME is unset or not absolute) on Linux; the temporary
// directory's PrismRT/cache when the environment names no such folder.
PRISM_API std::filesystem::path DefaultCacheDirectory();

// What ClearCache removed.
struct PRISM_API CacheClearResult {
    // Not set by ClearCache, which removes what no live process uses
    // (skippedLocked below) instead of refusing: always false and empty.
    bool refused = false;
    std::string reason;
    uint64_t filesRemoved = 0;
    uint64_t bytesRemoved = 0;
    uint64_t skippedInUse = 0;  // prepared textures this process still uses
    // Files other running PrismRT processes use, left in place, and those
    // processes' ids.
    uint64_t skippedLocked = 0;
    std::vector<uint64_t> lockingProcesses;
};

// What TrimCache removed (docs/caches.md, "Cleaning").
struct PRISM_API CacheTrimResult {
    uint64_t filesRemoved = 0;
    uint64_t bytesRemoved = 0;
    uint64_t bytesBefore = 0;   // both pools, unlocked and locked
    uint64_t bytesAfter = 0;
    uint64_t lockedBytes = 0;   // used by running processes: kept, not counted
    bool skipped = false;       // another process was trimming the same cache
};

// Trims the persistent caches now, as the automatic clean-ups do: files
// unused for longer than the maximum age, pipeline caches of drivers no
// longer seen, then the least recently used files of each pool that no
// running PrismRT process uses, until the pool is within its budget.
// `cacheDirectory` empty: the process's cache root and its shader root.
PRISM_API CacheTrimResult TrimCache(std::filesystem::path const& cacheDirectory = {});

// Ends this process's use of the persistent caches: stamps the files it used
// as used now, releases its locks on them (they become removable by any
// PrismRT process) and trims, for at most a short time (the next start
// finishes). For hosts that want a clean release before they exit; without
// it the operating system releases the locks at exit and the next start of a
// PrismRT process trims. Later cache use takes new locks. Never call it from
// a static destructor or DllMain.
PRISM_API void ReleaseCache();

// One pool of the persistent caches as CacheInfo reports it.
struct PRISM_API CachePoolInfo {
    std::string name;           // "scene" or "installation"
    uint64_t bytes = 0;         // all files of the pool
    uint64_t files = 0;
    uint64_t lockedBytes = 0;   // used by running processes
    uint64_t budgetBytes = 0;
    int maxAgeDays = 0;
    int64_t oldestUseSeconds = 0; // Unix time of the least recent use; 0: empty
};

// A running PrismRT process that uses the caches.
struct PRISM_API CacheSessionInfo {
    uint64_t processId = 0;
    int64_t startedSeconds = 0;   // Unix time the process began using the cache
    std::filesystem::path store;  // the versioned cache folder it locks
};

struct PRISM_API CacheInfo {
    std::filesystem::path cacheRoot;   // scene pool (and the installation pool's GPU programs)
    std::filesystem::path shaderRoot;  // shader caches
    std::vector<CachePoolInfo> pools;
    std::vector<CacheSessionInfo> sessions;
    uint64_t freeBytes = 0;            // free space on the cache root's volume
    uint64_t minFreeBytes = 0;         // the floor
    uint64_t legacyBytes = 0;          // files of an older cache layout, removed once unused
};

// The state of the persistent caches (PrismRT --cache-info). Reads only.
PRISM_API CacheInfo GetCacheInfo(std::filesystem::path const& cacheDirectory = {});

// Removes cached files of `kind` ("textures", "materials", "shaders"; empty
// or "all": everything) from `cacheDirectory` (empty: the process's cache
// root). Keeps the files other live PrismRT processes use (skippedLocked,
// lockingProcesses) and the textures this process itself still uses (skippedInUse).
// Throws Error(InvalidArgument) for another kind. Docs: docs/caches.md.
PRISM_API CacheClearResult ClearCache(std::string_view kind = {}, std::filesystem::path const& cacheDirectory = {});

// Windows' 260-character path limit: an empty string when the installation
// (Windows package, Python wheel) can open all its files, otherwise one message
// saying the install path is too long and how to fix it (move the folder, or
// enable LongPathsEnabled). Reads a small file written by the packaging scripts;
// empty for build trees, other platforms, and PRISM_SKIP_PATH_CHECK=1.
// `includeAll` also counts files only usdview needs (the package's Python).
PRISM_API std::string CheckInstallPathLength(bool includeAll = false);
} // namespace prism
