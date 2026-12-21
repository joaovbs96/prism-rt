# Supported versions

## Versions in the packages

The packages and wheels are built and tested with these versions:

| Dependency | Version |
| --- | --- |
| OpenUSD | 26.11.1 |
| MaterialX | 1.39.6 |
| NVIDIA MDL SDK | 2026.0.2 |
| OpenSubdiv | 3.6.1 |
| oneTBB | 2022.2.0 |
| Embree | 4.4.0 |
| Open Image Denoise | 2.5.1 |
| OpenColorIO | 2.6.0 |
| OpenImageIO | 3.1.14.0 |
| libktx | 4.4.2 |
| OpenEXR | 3.5.2 |
| nanobind | 3.1.0 |
| Vulkan SDK | 1.4.321.0 |
| Python (wheels) | 3.12 or later |

The versions come from `tools/deps.json`. [Build PrismRT](../building.md) lists the oldest version of each dependency that a source build accepts.

## Policy

- A patch release (1.0.x) does not change dependency versions, except for security fixes.
- A minor release (1.x) may move to newer OpenUSD and MaterialX releases, after the full tests pass on Windows, macOS and Linux.
- Source builds may use other versions at or above the minimums in [Build PrismRT](../building.md), but only the versions above are tested. Reports are welcome. OpenEXR 3.2 is the oldest version a source build accepts: the prepared-texture reader uses the core API, and `compression=dwaa` and `dwab` need OpenEXR 3.2 or newer. With `-DPRISM_STRICT_DEPENDENCY_VERSIONS=OFF`, a source build also accepts OpenEXR 3.1 and classic TBB 2020.3 (for host applications that ship them). This is best effort and not tested in CI.

## Newer versions

- OpenUSD 26.11 finds OpenColorIO as a CMake config package: an OpenUSD build with the OpenColorIO plugin needs `OpenColorIO_DIR` (or OpenColorIO on `CMAKE_PREFIX_PATH`). The build scripts pass it.
- MaterialX 1.39.6 fixes several library graphs PrismRT used to repair; the repairs stay for 1.39.3 to 1.39.5 and change nothing with 1.39.6 ([MaterialX compatibility](../materialx_compatibility.md#materialx-1396)).