# Caches

PrismRT stores prepared textures, compiled materials and shaders on disk. The first render of a scene fills the cache, and later renders start faster. The cache does not change the image.

| Task | Command line | Python |
|---|---|---|
| Show the sizes, the limits and the processes that use the cache | `PrismRT --cache-info` | `prismrt.cache_info()` |
| Clean up now | `PrismRT --cache-trim` | `prismrt.trim_cache()` |
| Remove all cached files that are not in use | `PrismRT --clear-cache [textures\|materials\|shaders\|all]` | `prismrt.clear_cache(kind=None)` |

These commands do not render. They keep the files that a running PrismRT uses, and `--clear-cache` lists those processes.

## Location

| Platform | Folder |
|---|---|
| Windows | `%LOCALAPPDATA%\PrismRT` |
| Linux | `$XDG_CACHE_HOME/PrismRT`, or `~/.cache/PrismRT` |
| macOS | `~/Library/Caches/PrismRT` |

`PRISM_CACHE_DIR`, `--cache-dir` or `cache_directory` (Python) selects another folder. PrismRT then writes and removes files only in the `v2` subfolder of that folder. In the platform folder, the stores are `cache/v2` and `v2`. Without a platform folder, PrismRT uses the temporary directory.

## Contents

| Pool | Contents |
|---|---|
| Scene | Prepared textures, GPU copies of textures, material files |
| Installation | Generated MDL, shaders, GPU programs and pipeline caches. They depend on the GPU, the driver and the PrismRT version |

Each pool has its own limits.

## Settings

| Setting | Environment | CLI | Default |
|---|---|---|---|
| Scene pool budget (GiB) | `PRISM_DISK_CACHE_GB` | `--cache-budget-gb` | 5% of the volume, from 4 to 16 |
| Installation pool budget (GiB) | `PRISM_SHADER_CACHE_GB` | `--shader-cache-budget-gb` | 2.5% of the volume, from 2 to 8 |
| Scene pool maximum age (days) | `PRISM_CACHE_MAX_AGE_DAYS` | `--cache-max-age-days` | 30 (0: no limit) |
| Installation pool maximum age (days) | `PRISM_SHADER_CACHE_MAX_AGE_DAYS` | `--shader-cache-max-age-days` | 60 (0: no limit) |
| Recent-use grace (hours) | `PRISM_CACHE_RECENT_USE_HOURS` | `--cache-recent-use-hours` | 24 (0: none) |
| Minimum free disk space (GiB) | `PRISM_CACHE_MIN_FREE_GB` | `--cache-min-free-gb` | 10% of the volume, from 2 to 10 (0: the default) |
| Session write cap (GiB) | `PRISM_SESSION_CACHE_GB` | `--session-cache-gb` | 0 (off) |
| Cache on or off | `PRISM_CACHE` | `--no-cache` | on |
| Cache folder | `PRISM_CACHE_DIR` | `--cache-dir` | the platform folder |

The volume is the one that holds the cache folder. All sizes are in GiB: the `GB` and `gb` in the names mean GiB. [Cache internals](cache_internals.md#settings) has the names in Hydra, C++ and Python.

- Command-line flags and host settings take precedence over environment variables.
- A scene file cannot change the limits.
- The limits apply to the whole process. With several renderers, the first one sets them.

## Cleaning

PrismRT cleans the cache in the background after the first scene load that uses it, while a scene loads and when the last renderer closes. A process that never reads or writes a cache file (an import of the Python package, `PrismRT --version`, a renderer made and dropped) leaves the cache folder untouched. The cleanup removes expired files first. Above the budget, it removes the GPU copies of textures, then the files that were not used for the longest time.

- It never removes a file that a running PrismRT uses. Several processes can share the cache.
- The grace period protects recently used files from the budget, not from the free-space limit.
- When disk space is low, PrismRT removes old files, then stops writing optional files and prints a warning. The render continues.
- Materials need the cache folder. If it cannot be written, or less than 1 GiB is free, the scene's materials are lost: a warning names the folder, and the command line exits with status 1. Select another folder with `--cache-dir` or `PRISM_CACHE_DIR`, or [turn the cache off](#turn-the-cache-off).
- With a session write cap, files written above the cap are removed when the run ends. Use it for very large scenes that you render once.

## Turn the cache off

Use `--no-cache`, `PRISM_CACHE=off`, `prism:device:cacheEnabled = false` or `Renderer(cache=False)`. PrismRT then uses a temporary folder and removes it at the end.

With several renderers in one process, the cache is on only if all of them use it.

## Questions

**Why is the cache larger than the budget?** Files in use and files used in the last 24 hours stay. Close the programs, wait or reduce the grace period, and run `PrismRT --cache-trim`.

**Why is the first render slow after an update?** A new graphics driver or PrismRT version needs new shaders.

**Can the cache be on a network share?** Use a local disk for each machine instead. File locks are not reliable on network shares, so PrismRT does not clean them automatically. The manual commands work.

**What should a render farm use?** Use `--no-cache`, or one `PRISM_CACHE_DIR` per job. Set `PRISM_SESSION_CACHE_GB` on machines with small disks.
