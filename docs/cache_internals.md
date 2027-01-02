# Cache internals

How PrismRT stores, locks and removes cache files. For use, see [Caches](caches.md).

| File in `src/cache/` | Contents |
|---|---|
| `policy.h` | Pools, settings and defaults |
| `store.h` | Stores, locks and session manifests |
| `usage_index.h` | Last use of each file |
| `trim_engine.h` | Trims |
| `disk_guard.h` | Free-space floor and session cap |
| `cache.h` | Root folders, disabled caches, clearing |

## Settings

| Setting | Environment | CLI | Hydra render setting | C++ (`Limits`) | Python (`Renderer`) |
|---|---|---|---|---|---|
| Scene pool budget | `PRISM_DISK_CACHE_GB` | `--cache-budget-gb` | `prism:device:cacheBudgetGB` | `diskCacheGiB` | `cache_budget_gb` |
| Installation pool budget | `PRISM_SHADER_CACHE_GB` | `--shader-cache-budget-gb` | `prism:device:shaderCacheBudgetGB` | `shaderCacheGiB` | `shader_cache_budget_gb` |
| Session write cap | `PRISM_SESSION_CACHE_GB` | `--session-cache-gb` | `prism:device:sessionCacheGB` | `sessionCacheGiB` | `session_cache_gb` |
| Scene pool maximum age | `PRISM_CACHE_MAX_AGE_DAYS` | `--cache-max-age-days` | `prism:device:cacheMaxAgeDays` | `cacheMaxAgeDays` | `cache_max_age_days` |
| Installation pool maximum age | `PRISM_SHADER_CACHE_MAX_AGE_DAYS` | `--shader-cache-max-age-days` | `prism:device:shaderCacheMaxAgeDays` | `shaderCacheMaxAgeDays` | `shader_cache_max_age_days` |
| Recent-use grace | `PRISM_CACHE_RECENT_USE_HOURS` | `--cache-recent-use-hours` | `prism:device:cacheRecentUseHours` | `cacheRecentUseHours` | `cache_recent_use_hours` |
| Free-space floor | `PRISM_CACHE_MIN_FREE_GB` | `--cache-min-free-gb` | `prism:device:cacheMinFreeGB` | `cacheMinFreeGiB` | `cache_min_free_gb` |
| Caches on or off | `PRISM_CACHE` | `--no-cache` | `prism:device:cacheEnabled` | `RendererOptions::cacheEnabled` | `cache` |
| Cache root | `PRISM_CACHE_DIR` | `--cache-dir` | none | `RendererOptions::cacheDirectory` | `cache_directory` |

- [Caches](caches.md#settings) has the defaults. `cache::kPolicySettings` holds the names.
- In `Limits`, 0 means the default for budgets, cap and floor. For ages and grace, -1 means the default and 0 turns the limit off.
- Of these settings, a RenderSettings prim can set only `prism:device:cacheEnabled`.

## Pools

| Pool | Files |
|---|---|
| Scene | `<key>.tx.exr`, `<key>.gpu`, `materials/`, `fingerprints/` |
| Installation | `vulkan/`, `metal/`, `report/`, `gpu-programs/`, `gpu-structure/`, `gpu-link-units/`, `generated-mdl/` |
| Housekeeping, not counted | `.lock`, `.trim.lock`, `.sessions/`, `usage.idx`, `*.tmp` |

A budget counts only the files that no live session lists. Trims never remove unknown files.

In `materials/`, a texture whose alpha is the opacity of its material has a second name, `<digest>.cutout.<extension>`. It is a hard link where the file system has them, so its size counts once. Trims keep or remove both names together.

## Stores

A store is one `v2` folder. By default there are two, in the [platform folder](caches.md#location): `cache/v2` (the cache root) and `v2` (the shader root, the platform folder itself). With an explicit cache directory, there is one.

```
v2/
  .lock                     shared while a session lists entries, exclusive while a trim deletes
  .trim.lock                held by the one active trimmer
  .sessions/<id>.manifest   one per process
  usage.idx                 last use of each entry
  <entries>
```

The version number is `cache::format::kCacheLayout`. Trims remove the files of older layouts only in the platform's default folders, and only when no older process runs. In a folder the user chose, they print a warning instead.

## Locks and sessions

- Windows uses `LockFileEx` on one byte far past the end of the file. POSIX uses `flock`. The operating system releases the locks when a process ends.
- A trim holds `.lock` for at most 100 ms at a time and leaves it free for 50 ms.
- A load that waits 5 s for the lock continues without it and warns.
- On network file systems, automatic trims and floor evictions are off.

Nothing touches a cache folder before the process first uses a cache: importing the Python package, loading the library or the Hydra plugin, `PrismRT --version`, `--help` and `--list-devices`, and constructing a renderer, scene or session make no folder or file, take no lock and trim nothing. The first use is the first entry a process lists in a store (a read or write of a texture, material, shader or GPU program) or an explicit cache command (`--clear-cache`, `--cache-trim`, `ClearCache`, `TrimCache`). The first use also removes temporary folders left by crashed runs that had the cache off.

Automatic trims, and with them the removal of older layouts, run only after it.

Each process writes one manifest per store and keeps it locked until `ReleaseCache()` (internally `cache::ReleaseSessions()`) or exit. A manifest that can be locked belongs to a dead session: the next trim moves its entries into the usage index. If a live manifest cannot be read, nothing in its store is removed.

```
prism-cache-manifest 1
pid <process id>
started <Unix seconds>
U <relative path>         used by this session
S <relative path>         written for this session only
D <driver tag>            this session uses the pipeline caches of this driver
```

A device notes its driver tag when it is created; the tag is written with the first entry the process lists in that store.

Code must list an entry with `cache::Use` before it opens or writes it. `cache::TemporaryPath` names a temporary file `<name>.<session id>.<n>.tmp`: it stays while its session runs. Some writers use `<name>.<process id>.<n>.tmp`, which stays while that process runs. A trim takes a number in that place for a process id, so no other number may stand there. Other `.tmp` files stay for a day. Files in use under any other name, such as the source and the output of a shader compile, are listed like entries.

## Usage index

```
prism-usage-index 1
run <Unix seconds>               last trim
full-trim <Unix seconds>         last full trim
driver <tag> <Unix seconds>      last use of this driver
absent <start> <end>             a period without trims
<Unix seconds> <relative path>   last use of an entry
```

The last use of an entry is the later of its modification time and its index time. Without an index, modification times are used.

After 14 days without a trim, the next trim removes no files by age. Absent periods do not count toward the age of an entry.

## Trims

A trim has three steps:

1. Scan the files, the index and the manifests without a lock.
2. Delete in batches under `.lock`. Before each batch, read the new manifest lines and check the modification times again.
3. Merge dead manifests into the index and write it.

It removes unlocked files in this order:

1. Temporary files and session-only entries of dead sessions.
2. Files older than the maximum age of their pool.
3. Pipeline caches of drivers not used for 7 days.
4. While a pool is over its budget: GPU texture copies, then the least recently used files outside the grace period.

| Trigger | Details |
|---|---|
| Start | After the first scene load that used a cache, at most once per 60 s |
| While adding | After new writes of 1/8 of the budget, at least 256 MiB |
| Free-space floor | Before a write |
| Last renderer closed | In the background |
| `ReleaseCache` | One trim of at most 2 s; after it returns, no trim starts |
| Manual | `--cache-trim`, `TrimCache`, `trim_cache()` |

Background trims run for at most 60 s. No trim starts after `ReleaseCache` or during process exit. usdview has no exit hook, so the next PrismRT process cleans up after it.

## Disk floor and session cap

Every writer calls `cache::BeginListedWrite`, which returns `Persistent`, `SessionScoped`, `Skip` or `Fail`. It then writes a temporary file, renames it and reports the size with `WriteTicket::Written`.

| Writer | Class | On `Skip` or `Fail` |
|---|---|---|
| Prepared textures | Required | Served from memory |
| Material sources, UDIM tiles, converted documents, generated MDL | Required | The load reports the material |
| GPU texture copies | Optional | Made again on the next GPU use |
| SPIR-V and pipeline caches | Optional | Kept in memory |
| GPU programs, structural keys, link units | Optional | Computed again |

- **Floor.** A write that would cross the floor first removes old unlocked files. If that is not enough, optional writes stop until free space is 1 GiB above the floor. Required writes fail below 1 GiB of free space.
- **Session cap.** It counts writes to the scene pool. Above the cap, GPU copies are skipped and other scene files are removed when the session ends.

## GPU texture copies

A `<key>.gpu` file holds the mip chain of a texture at the precision of its source, ready for upload (`src/texture/gpu_file.h`). sRGB colour maps with 8 bits per channel keep their codes, which the GPU decodes before it filters.

- The payload is compressed with zstd in frames of 256 KiB, so a range of mip levels can be read alone.
- A damaged file or an old version is written again.
- CPU renders do not write copies. The first GPU use makes the copy from the `.tx.exr`, or from the source if the `.tx.exr` lacks the needed attributes.
- `PRISM_GPU_COPY_FROM_SOURCE=1` always uses the source, for comparisons.

## Format versions

`src/cache/cache_formats.h` has a version number for each cache. The code that defines keys and layouts is between `PRISM_CACHE_FORMAT(<id>) begin` and `end` comments. `prism_cache_format_test` fails when that code changes.

When it fails:

1. If old entries would be wrong for the new code, raise the version in `cache_formats.h`.
2. Run `python tools/update_cache_manifest.py`. Use `--unchanged-format` if the old entries stay valid.

A new cache key needs a marked region and a line in `CONSTANTS` in that script. Caches of generated code also include the identity of the MDL SDK library in their keys.

`python tools/check_cache_upgrade.py` renders small scenes with an earlier release and a new build that share a cache folder, in both orders, and compares them with renders on new folders. Run it before a release, with the package of the last one.

## Tests

| Test | Covers |
|---|---|
| `prism_cache_policy_test` | Pools, defaults, setting names |
| `prism_cache_test` | Trims, locks, manifests, index |
| `prism_cache_format_test` | Format versions |
| `prism_cache_location_test` | Folders |
| `prism_cache_disk_guard_test` | Floor and cap |
| `prism_cache_compile_eviction_test` | Trims for the floor during a shader compile, from the same and another process |
| `prism_cache_cli_test` | CLI options, identical images with the cache on and off |
| `prism_cache_first_use_test` | Nothing before the first use; concurrent first uses open one manifest |
| `prism_cache_lazy_init_test` | Import, plugin load, `--version`, `--help`, `--list-devices` and a renderer leave the default folder untouched; the first render removes the older layout |
| `prism_texture_gpu_copies_test`, `prism_texture_writer_test` | `.gpu` files |

Unit tests use their own cache folder (`tests/unit/scoped_cache_dir.h`). Render tests share `build/test-cache`. The `prism_clean_test_caches` target empties it.
