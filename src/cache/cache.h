#pragma once

// The persistent caches as a whole (docs/caches.md): where they live, whether
// they are on, how big they may grow, and how they are cleared. Each cache
// keeps its own keys and file formats (texture_keys.cpp, the material
// service, the GPU programs, the Vulkan shaders); this module owns what they
// share:
//
//  - the root, or the per-process temporary root when the caches are off
//    (Enabled, Root, ShaderRoot, TemporaryRoot);
//  - this process's sessions in the stores, opened on first use (Start,
//    MarkUsed, Touch; store.h) and the process-id checks the older layout
//    needs (OwnerAlive);
//  - one least-recently-used budget over the prepared textures, the published
//    material sources and converted documents, and the shader and GPU program
//    caches (Trim);
//  - clearing by kind (Clear).
//
// File layout below a store (<root>/v2, store.h; Root() and ShaderRoot()):
//   <key>.tx.exr, <key>.gpu           prepared textures (kind "textures")
//   fingerprints/                     digest records (textures and materials)
//   materials/                        published sources, converted documents
//   generated-mdl/                    generated MDL templates
//   gpu-programs/, gpu-structure/,
//   gpu-link-units/                   translated GPU programs and link units (kind "shaders")
//   <shader store>/vulkan, metal, ... SPIR-V, pipeline caches ("shaders")
//   .lock, .sessions/<id>.manifest    the store's lock and its sessions
//
// Older builds wrote the same entries directly below the root, with
// <key>.pin.<pid>.<n> pins and .sessions/<pid> registrations; that older
// layout is removed once no older build uses it (store.h LegacyEntries).
// Pools: policy.h; trims: trim_engine.h; free-space floor and session cap:
// disk_guard.h; docs/cache_internals.md.

#include "core/internal_export.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace prism::cache {

enum class Kind { Textures, Materials, Shaders, All };

PRISM_INTERNAL_API bool ParseKind(std::string_view text, Kind* kind);
PRISM_INTERNAL_API const char* KindName(Kind kind);

// ---- Where ----------------------------------------------------------------

// Whether the persistent caches are on (Runtime::CacheEnabled).
PRISM_INTERNAL_API bool Enabled();
// PRISM_CACHE: false for off (also 0, false, no); invalid values warn and
// leave the caches on. The default of RendererOptions::cacheEnabled and of
// the Hydra render setting prism:device:cacheEnabled.
PRISM_INTERNAL_API bool EnabledByEnvironment();
// The platform's cache locations, from an environment lookup (a variable's
// value in UTF-8, null when unset) and the temporary directory (asked only when the
// environment names no per-user folder), so that tests need not change the
// process environment. The per-user folder <base>/PrismRT is
// %LOCALAPPDATA%\PrismRT on Windows, ~/Library/Caches/PrismRT on macOS and
// $XDG_CACHE_HOME/PrismRT (an absolute XDG_CACHE_HOME; else
// ~/.cache/PrismRT) on Linux and other systems.
using EnvironmentLookup = std::function<const char*(const char*)>;
using TemporaryDirectory = std::function<std::filesystem::path()>;
// The default cache root: <base>/PrismRT/cache, else the temporary
// directory's PrismRT/cache (DefaultCacheDirectory).
PRISM_INTERNAL_API std::filesystem::path PlatformCacheDirectory(EnvironmentLookup const& lookup,
                                                                TemporaryDirectory const& temporary);
// The default shader root, beside the cache root: <base>/PrismRT, else the
// temporary directory's PrismRT (on Windows first $HOME/.cache/PrismRT when
// HOME is set).
PRISM_INTERNAL_API std::filesystem::path PlatformShaderDirectory(EnvironmentLookup const& lookup,
                                                                 TemporaryDirectory const& temporary);

// The runtime's cache root (PRISM_CACHE_DIR, else the platform's).
PRISM_INTERNAL_API std::filesystem::path PersistentRoot();
// The directory holding the per-device shader directories ("vulkan",
// "metal") when the caches are on: PersistentRoot() when a cache directory
// was given explicitly, else the platform's shader location.
PRISM_INTERNAL_API std::filesystem::path PersistentShaderRoot();
// A folder private to this process, deleted at exit and (if a crash left it)
// by the next start of any PrismRT process. Created on first use.
PRISM_INTERNAL_API std::filesystem::path TemporaryRoot();
// What the caches use right now: the store of PersistentRoot() (StoreOf)
// when they are on, else TemporaryRoot(). Code asks at each use, so a run
// that turns them off keeps nothing in the persistent folders.
PRISM_INTERNAL_API std::filesystem::path Root();
// The shader cache root now: the store of PersistentShaderRoot() on, else
// TemporaryRoot().
PRISM_INTERNAL_API std::filesystem::path ShaderRoot();
// Removes the temporary folders of processes that no longer exist.
PRISM_INTERNAL_API void SweepTemporaryRoots();
// Removes this process's temporary folder now (it is also removed at exit).
PRISM_INTERNAL_API void RemoveTemporaryRoot();
// Something to run before the temporary folder is removed: closing the files
// a service holds open in it.
PRISM_INTERNAL_API void AddReleaseHook(std::function<void()> hook);
// A folder under `base` private to this process (session-<pid>-<start>), for
// the artifacts of sources that do not outlive it, such as textures a
// resolver serves from memory: they would never be read again from a
// persistent cache. Created on first use, removed at exit (after the release
// hooks); the folders of processes that no longer exist are removed when the
// first one under the same base is made.
PRISM_INTERNAL_API std::filesystem::path SessionDirectory(std::filesystem::path const& base);
// Whether `path` lies in a session folder of this process.
PRISM_INTERNAL_API bool InSessionDirectory(std::filesystem::path const& path);

// ---- Processes ------------------------------------------------------------

PRISM_INTERNAL_API uint64_t CurrentProcessId();
// The start time of process `pid` in 100 ns ticks since the Unix epoch;
// nothing when the process does not exist or its time cannot be read.
PRISM_INTERNAL_API std::optional<int64_t> ProcessStartTicks(uint64_t pid, bool* exists = nullptr);
// Whether process `pid` still exists and could have written a file last
// modified at `fileTime`: a process cannot have written a file that is older
// than the process itself, which is what a reused process id looks like.
PRISM_INTERNAL_API bool OwnerAlive(uint64_t pid, std::filesystem::file_time_type fileTime);
// The process id in a pin file name (<key>.pin.<pid>.<n>); false for other names.
PRISM_INTERNAL_API bool PinOwner(std::string const& filename, uint64_t* pid, std::string* key = nullptr);
// Whether the process that wrote this pin is alive.
PRISM_INTERNAL_API bool PinIsLive(std::filesystem::path const& pin);

// ---- First use ------------------------------------------------------------
//
// Nothing touches a cache folder before the process first uses a cache:
// loading the library, importing the Python package, loading the Hydra
// plugin, PrismRT --version, --help and --list-devices, and constructing a
// renderer, scene or session make no folder or file, take no lock, trim
// nothing and leave the older layout in place. The first use is the first
// session a store opens (store.h: Use, TemporaryPath, OpenSession; a read or
// write of a texture, material, shader or GPU program lists its file first)
// or an explicit cache command on the runtime's cache (ClearCache, TrimCache).
// Only from then on do the automatic trims run (trim_engine.h), which also
// remove the older layout.

// Marks the first use: removes the temporary folders of processes that no
// longer exist (once per process), lets the automatic trims run and starts
// the start trim a scene load asked for before. Thread-safe; cheap after the
// first call.
PRISM_INTERNAL_API void Start();
// Whether Start() has run in this process.
PRISM_INTERNAL_API bool Started();

// Records that this process uses a published material source or converted
// document (a file below Root()/materials) so that no trim removes it while
// the session lives: lists it in the session's manifest (store.h Use).
// Their modification times stay as published: the fingerprint records vouch
// for a file by its stamp.
PRISM_INTERNAL_API void MarkUsed(std::filesystem::path const& path);

// Lists a cache file in the session's manifest (store.h Use) and sets its
// modification time to now: its last use (shader caches and GPU programs,
// which are read whole into memory).
PRISM_INTERNAL_API void Touch(std::filesystem::path const& path);

// ---- Clearing -------------------------------------------------------------

struct ClearResult {
    bool refused = false;
    std::string reason;          // why, when refused
    uint64_t filesRemoved = 0;
    uint64_t bytesRemoved = 0;
    uint64_t skippedInUse = 0;   // files this process itself still uses
};

// Removes the files of `kind` from `root` (empty: PersistentRoot()). Refused
// while another live process holds pins or a session in that root.
PRISM_INTERNAL_API ClearResult Clear(Kind kind, std::filesystem::path root = {});

// The texture file names (prepared, GPU copy, legacy) a pin on `key` protects.
PRISM_INTERNAL_API void AddPinnedNames(std::unordered_set<std::string>& names, std::string const& key);
// Whether `name` is a prepared texture file (.tx.exr, .gpu, legacy .tx).
PRISM_INTERNAL_API bool IsPreparedTextureFile(std::filesystem::path const& path);
// A temporary file a preparation writes before renaming it into place
// (<key>.<pid>.<serial>.tmp.exr, <key>.gpu.<pid>.<serial>.tmp) whose process
// has exited: a crash or a kill left it behind.
PRISM_INTERNAL_API bool AbandonedTemporary(std::string const& filename);
// The directories of the GPU program and shader caches below `root` and
// `shaderRoot` (empty: none), each once.
PRISM_INTERNAL_API void ShaderDirectories(std::filesystem::path const& root, std::filesystem::path const& shaderRoot,
                                          std::vector<std::filesystem::path>* directories);

} // namespace prism::cache
