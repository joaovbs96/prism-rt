#pragma once

// The cache policy's model (docs/cache_internals.md): the pools a cache file
// belongs to, the settings that bound them and their names in every front
// end, and the defaults resolved for a volume. Pure functions: no file is
// read or written here except to ask a volume's size.
//
// Pools. Every file below a cache store (store.h) is classified by its path
// relative to the store:
//
//   pool           files                                          budget       age
//   scene          <key>.tx.exr, <key>.gpu (GPU copy), legacy      PRISM_DISK_  30 d
//                  <key>.tx, materials/**, fingerprints/**         CACHE_GB
//   installation   vulkan/**, metal/**, report/** (SPIR-V,         PRISM_SHADER 60 d
//                  pipeline caches .vkpc, kernel sets, stitch       _CACHE_GB
//                  shells), gpu-programs/**, gpu-structure/**,
//                  gpu-link-units/**, generated-mdl/**
//   housekeeping   .lock, .trim.lock, .sessions/**, usage.idx,     not counted  temporaries of dead
//                  *.tmp                                                        sessions at once,
//                                                                               others after a day
//   unknown        anything else                                   never removed
//
// The pools never evict each other. A budget counts only files no live
// session lists (store.h); the trim (trim_engine.h) removes, in this order:
// expired files, pipeline caches of drivers unseen for kDriverTagUnseenDays,
// then while over budget GPU copies, then the least recently used, skipping
// files used within the recent-use grace.

#include "core/internal_export.h"

#include "prism/defaults.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace prism {
struct Limits;
}

namespace prism::cache {

enum class Pool { Scene, Installation };
inline constexpr size_t kPoolCount = 2;
PRISM_INTERNAL_API const char* PoolName(Pool pool); // "scene", "installation"

enum class EntryClass {
    Unknown,        // never removed by a trim
    Housekeeping,   // locks, manifests, the usage index: not counted
    Temporary,      // *.tmp: removed when its session is dead or after a day
    Entry,          // cache content of a pool
};

// In the name of a published texture's second file, for materials that cut
// their surface out by its alpha (material/materialx/cutout_textures.h):
// "<sha1>.cutout.png" beside "<sha1>.png", a hard link where there are any.
inline constexpr std::string_view kCutoutMark = ".cutout";
// Whether a published file (its name or path) has that mark.
PRISM_INTERNAL_API bool IsCutoutFile(std::string_view file);
// The marked name of a published texture ("<sha1>.png", "<sha1>.<UDIM>.png",
// with or without folders); empty for other files and marked ones.
PRISM_INTERNAL_API std::string CutoutFileName(std::string_view name);

struct EntryInfo {
    EntryClass cls = EntryClass::Unknown;
    Pool pool = Pool::Scene;
    bool gpuCopy = false;        // <key>.gpu: evicted first when over budget
    bool pipelineCache = false;  // *.vkpc: removed when its driver tag is stale
    bool fingerprint = false;    // fingerprints/**: aged by its own mtime only
    bool cutout = false;         // materials/**: a second name (kCutoutMark)
};

// Classifies `relative`, a path relative to a store's folder (generic or
// native separators). Pure.
PRISM_INTERNAL_API EntryInfo Classify(std::filesystem::path const& relative);

// What an entry of `bytes` adds to its pool: nothing for a second name whose
// content is counted with the first (a hard link).
PRISM_INTERNAL_API uint64_t CountedBytes(EntryInfo const& info, std::filesystem::path const& file, uint64_t bytes);

// The driver tag in a pipeline cache file name: the Vulkan device's
// <pipeline cache UUID (32 hex)>-<vendor>-<device>-<driver version> before
// ".vkpc" (and an optional "-stats"); empty for other names.
PRISM_INTERNAL_API std::string PipelineCacheTag(std::string_view filename);

// ---- Settings -------------------------------------------------------------

// The policy's settings after defaults and the volume are applied.
struct PRISM_INTERNAL_API PolicySettings {
    std::array<uint64_t, kPoolCount> budgetBytes{};  // per Pool
    std::array<int, kPoolCount> maxAgeDays{};         // 0: no age limit
    int recentUseHours = defaults::kCacheRecentUseHours;
    uint64_t sessionCapBytes = 0;                     // 0: no cap
    uint64_t minFreeBytes = 0;                        // the floor
    uint64_t hardMinFreeBytes = 0;                    // required writes fail below
    int driverTagUnseenDays = defaults::kDriverTagUnseenDays;
};

// Resolves `limits` (0 or -1: the default, see Limits) for a volume of
// `volumeBytes` total size (0: unknown, the caps apply).
PRISM_INTERNAL_API PolicySettings ResolvePolicy(Limits const& limits, uint64_t volumeBytes);

// The total size of the volume holding `path` (the nearest existing
// ancestor); 0 when it cannot be read.
PRISM_INTERNAL_API uint64_t VolumeTotalBytes(std::filesystem::path const& path);

// The settings and their names in every front end; docs/cache_internals.md
// has the same table. All are machine-wide: the precedence is command-line
// flag > the host's render setting (usdview's settings, an
// HdRenderSettingsMap the host sets, the SDK, Python) > environment variable
// > default. Values authored in a scene's RenderSettings prim are ignored
// (with a verbose note) so that a downloaded scene cannot trim the machine's
// cache.
struct SettingName {
    const char* env;         // environment variable
    const char* cli;         // PrismRT flag (takes a value)
    const char* hydra;       // render setting key
    const char* sdk;         // Limits field
    const char* python;      // prismrt.Renderer keyword and Limits attribute
};

inline constexpr SettingName kSceneBudgetSetting{
    "PRISM_DISK_CACHE_GB", "--cache-budget-gb", "prism:device:cacheBudgetGB", "diskCacheGiB", "cache_budget_gb"};
inline constexpr SettingName kInstallationBudgetSetting{
    "PRISM_SHADER_CACHE_GB", "--shader-cache-budget-gb", "prism:device:shaderCacheBudgetGB", "shaderCacheGiB",
    "shader_cache_budget_gb"};
inline constexpr SettingName kSessionCapSetting{
    "PRISM_SESSION_CACHE_GB", "--session-cache-gb", "prism:device:sessionCacheGB", "sessionCacheGiB",
    "session_cache_gb"};
inline constexpr SettingName kSceneMaxAgeSetting{
    "PRISM_CACHE_MAX_AGE_DAYS", "--cache-max-age-days", "prism:device:cacheMaxAgeDays", "cacheMaxAgeDays",
    "cache_max_age_days"};
inline constexpr SettingName kInstallationMaxAgeSetting{
    "PRISM_SHADER_CACHE_MAX_AGE_DAYS", "--shader-cache-max-age-days", "prism:device:shaderCacheMaxAgeDays",
    "shaderCacheMaxAgeDays", "shader_cache_max_age_days"};
inline constexpr SettingName kRecentUseSetting{
    "PRISM_CACHE_RECENT_USE_HOURS", "--cache-recent-use-hours", "prism:device:cacheRecentUseHours",
    "cacheRecentUseHours", "cache_recent_use_hours"};
inline constexpr SettingName kMinFreeSetting{
    "PRISM_CACHE_MIN_FREE_GB", "--cache-min-free-gb", "prism:device:cacheMinFreeGB", "cacheMinFreeGiB",
    "cache_min_free_gb"};

inline constexpr std::array<SettingName const*, 7> kPolicySettings{
    &kSceneBudgetSetting, &kInstallationBudgetSetting, &kSessionCapSetting, &kSceneMaxAgeSetting,
    &kInstallationMaxAgeSetting, &kRecentUseSetting, &kMinFreeSetting};

} // namespace prism::cache
