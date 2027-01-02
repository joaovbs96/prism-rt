# Contribute and test

How to report bugs, change the code and run the tests. [CONTRIBUTING.md](../../CONTRIBUTING.md) has the rules for pull requests.

## Report a bug

Open a [GitHub issue](https://github.com/joaovbs96/prism-rt/issues) with:

- the command, the device (`cpu`, `vulkan` or `metal`) and the log;
- your platform, GPU, driver, and PrismRT version;
- a small scene, if you can share one.

For a wrong material, attach the `.mtlx` file or the USD material, and run with `PRISM_MDL_VERBOSE=1`.

## Change the code

[Build PrismRT](../building.md) first. Then follow these rules:

- **Change both scene loaders.** USD scenes load through Hydra (`src/hydra/`) and through the command line and SDK (`src/usd/`). Add a parity fixture for a new scene feature ([Hydra internals](../hydra_internals.md#cli-and-hydra-parity)).
- **Keep the devices equal.** All devices run `shaders/integrator/path_tracer.h`. The CPU and the GPU must give the same image, within noise.
- **Compare images exactly** when a change must not alter them: `prism_compare_images --exact` against the previous build.
- **Do not change assets.** Repairs for MaterialX files happen in memory, in the loader.

## Tests

```
ctest --test-dir build -C RelWithDebInfo -j 1
```

| Option | Effect |
| --- | --- |
| `-LE gpu` | Skips the tests that can use a GPU |
| `-L contract` | Runs only the [compatibility checks](#compatibility-checks) |
| `-R <name>` | Runs the tests whose name matches |

Run one GPU test at a time. A test that renders must set `--adaptive-threshold 0`, the number of samples and the seed.

### The tests CI runs

CI runs its CPU tests through one script, and a local run of the same script picks the same tests:

```
python tools/run_ci_tests.py --build-dir build --tier full --jobs 1
```

- Configure the build folder with the `ci-windows`, `ci-macos` or `ci-linux` preset: the script checks the options and optional components that change which tests exist (the Vulkan device, OIDN, KTX2, OpenVDB, the Python package, the Hydra delegate, no embedded build paths, the pbrt-v4 and Mitsuba 3 scene plugins named by `PRISM_USD_PBRT_ROOT` and `PRISM_USD_MITSUBA_ROOT`, the shader pack on Windows and Linux, readelf on Linux) and stops on a difference. `--allow-config-drift` runs anyway; CI never passes it.
- It prints the number of tests and a SHA-256 of their sorted names. When the line matches a CI run's, the run had the same tests.
- Fewer tests than the system's `MINIMUM_TESTS` in the script are an error: a test whose source file or CMake line is gone is not registered, and CTest does not report it. Raise the number as tests are added, to a little under the count the script prints.
- Some tests skip where something they need is missing, and a skip does not fail CTest. The script fails when a test was skipped that `ALLOWED_SKIPS` does not name for the system; the list holds the reason of each, and the script prints it. Add a test there only where it cannot run. `prism_python_wheel_install` skips without the scene plugin folders, or without patchelf on Linux: on Linux the script fails when it did not run (`REQUIRED_TESTS`). CI's Windows and macOS builds always skip it, because their OpenUSD has Python; there CI runs the same script on the wheels it ships.
- `--list-only` prints that line and runs nothing. The durations of the tests go to `ci-test-durations.json` in the build folder (`--durations` names another file).
- `--retry-failed`, which CI passes and a local run does not by default, runs the failed tests once more (`ctest --rerun-failed`). A test that passes on that retry does not fail the run, but it is flaky: it is listed in `flaky.txt` in the build folder (`--flaky` names another file), and CI shows it as a warning and in the job summary. A failed test that is skipped or missing on the retry still fails the run, and so does any failure of a test about concurrent use (`CONCURRENCY_TESTS` in the script), because a failure that comes and goes is the bug such a test looks for. Fix a flaky test rather than leaving it to the retry.
- `--jobs N` is safe: tests that may run at the same time write different files. Each test names its own output; tests that share a warm cache folder of their own hold a lock named after it (`cache:<folder>`), and the build tree's shared `test-cache` is made for concurrent use. `prism_test_isolation_test` (`tools/check_test_isolation.py`) fails when two tests that are neither locked nor ordered by a fixture write the same output or cache folder. `--schedule-random` runs the tests in a random order, to find tests that depend on others.
- Tests whose result depends on timing (a sleep standing in for synchronisation, a limit on elapsed time) are made deterministic, or run alone (`RUN_SERIAL`) when they measure time.

To look for flaky tests, run the full tier's tests three times each; one failure fails the test:

```
ctest --test-dir build -C RelWithDebInfo -j 1 --timeout 1800 --repeat until-fail:3 -LE "gpu|ci_duplicate" -E "_vulkan|_metal"
```

### Tests by area

| Area | `-R` | What the tests check |
| --- | --- | --- |
| [pbrt and Mitsuba scenes](../scene_plugins.md) | `scene_plugin` | The command line and Hydra give the same image, and a render repeats exactly |
| [Denoising](../denoising.md) | `prism_denoise` | Each denoiser against a reference with many samples, and the CPU denoiser against the GPU ones |
| [Colour management](../color_management.md) | `prism_color` | Matrices, views, texture and light colours in both working spaces |
| [glTF](../gltf.md) | `prism_gltf` | Geometry, materials, lights, cameras, variants and KTX2 textures, on each device |
| [OBJ](../obj.md) | `prism_obj` | The conversion of MTL statements, and the rendered result |
| [Material preview](../material_preview.md) | `material_preview` | The preview against the same material in a USD scene and against a stored image |
| [In-memory textures](../in_memory_textures.md) | `prism_memtex` | Memory textures against the same textures in files |

The scripts `make_fixtures.py` in `tests/gltf` and `tests/obj` write the test scenes of those formats. The folder `tests/` is also a small CMake project that tests the MaterialX loader with MaterialX as its only dependency.

## Compatibility checks

The command line, the render settings, the Python package and the C++ headers stay [compatible within 1.x](versioning.md). The `contract` tests compare them with the files in `tests/contract/`. They take a few seconds and need no GPU:

```
ctest --test-dir build -C RelWithDebInfo -L contract
```

| File or test | What it records |
| --- | --- |
| `cli.json` | Options, their choices and defaults |
| `settings.json` | `prism:*` settings, their types and defaults, and their effect on the command line |
| `python_api.json` | Public names, parameters, return types, enum members and properties. Needs `PRISM_BUILD_PYTHON` |
| `cpp_api.json` | Declarations in `include/prism/`. `api_usage.cpp` is generated from it and compiles against the headers |
| `prism_contract_cli_exit` | [Exit status](cli.md#exit-status) |
| `setting_coverage.json` | Where each setting lives: CLI flag, `prism:` key, C++ field, Python attribute, or why a front end has none. `prism_contract_coverage` fails when a key, field, attribute or flag is not listed; [Settings by front end](../settings_reference.md) is generated from it with `python tools/contract/check_coverage.py --write-docs` |

A test fails if an entry is removed, renamed or changed. New entries are allowed. To add them to the files:

```
python tools/contract/update_baseline.py --build build
```

Commit the changed files with your change. For a new C++ template, also extend `tests/contract/api_usage_templates.cpp`.

The script refuses to remove or change an entry, because that needs a major version. Deprecate the feature first. In the major release, run the script with `--allow-break KEY...` to allow breaking only those entries, or `--allow-break` alone for all.
