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

- Configure the build folder with the `ci-windows`, `ci-macos` or `ci-linux` preset, as the workflows do (they add only the runner's paths on the command line; the wheels are built with `ci-windows-wheel`, `ci-macos-wheel` and `ci-linux-wheel`; `ci-linux` and `ci-linux-wheel` name no generator, as the manylinux image builds with Make, so set `CMAKE_GENERATOR` or pass `-G`): the script checks the options and optional components that change which tests exist (the Vulkan device, OIDN, KTX2, the Python package, the Hydra delegate, no embedded build paths, the pbrt-v4 and Mitsuba 3 scene plugins named by `PRISM_USD_PBRT_ROOT` and `PRISM_USD_MITSUBA_ROOT`, readelf on Linux) and stops on a difference. `--allow-config-drift` runs anyway; CI never passes it.
- It prints the number of tests and a SHA-256 of their sorted names. When the line matches a CI run's, the run had the same tests.
- `--tier smoke` runs a fast cross-section of those tests (the loaders, materials, Hydra, the Python package, the CLI and the SDK, labelled `smoke`), for a quick check before the full run; it fails when its tests' durations add up to more than its budget (8 minutes). The budget is checked only at `--jobs 1`, as CI runs: tests running in parallel slow each other down, so at more jobs the script prints the total and does not fail on it. `--tier slow` runs the longest tests (labelled `slow`), which the full tier keeps. The labels are set in `cmake/PrismTestLabels.cmake`.
- `--list-only` prints that line and runs nothing. The durations of the tests go to `ci-test-durations.json` in the build folder (`--durations` names another file).
- `--retry-failed`, which CI passes and a local run does not by default, runs the failed tests once more (`ctest --rerun-failed`). A test that passes on that retry does not fail the run, but it is flaky: it is listed in `flaky.txt` in the build folder (`--flaky` names another file), and CI shows it as a warning and in the job summary. Fix a flaky test rather than leaving it to the retry.
- `--jobs N` is safe: tests that may run at the same time write different files. Each test names its own output; tests that share a warm cache folder of their own hold a lock named after it (`cache:<folder>`), and the build tree's shared `test-cache` is made for concurrent use. `prism_test_isolation_test` (`tools/check_test_isolation.py`) fails when two tests that are neither locked nor ordered by a fixture write the same output or cache folder. `--schedule-random` runs the tests in a random order, to find tests that depend on others.
- The Python tests run one pytest process per file, or per area for files whose tests share no process-wide state (`prism_python_api`, `prism_python_outputs`, `prism_python_parity`); files that change environment variables, check exit statuses or measure time keep a process of their own. pytest lists every case's result at the end of the test's output and writes them to `python_tests/junit/<test>.xml` in the build folder; the script lists the failed cases, in CI also in the job summary.
- CPU render cases run in batches: one test `prism_batch_<tool>_<family>_<n>` renders up to 40 cases one after the other in one process (`prism_cli_batch`, which runs the same CLI code as `PrismRT`, or `prism_hydra_render --batch`), so the process start is paid once per batch. The images are checked by the same separate tests as before. Each case's output goes to `render_tests/logs/<case>.log`, and its result to `render_tests/junit/<batch>.xml` in the build folder; the script lists the failed cases. A crashed or stopped batch leaves the case that was running named in that file and in the batch's output (`=== case <name>: start`). A failed batch fails its cases' checks too, and `--retry-failed` runs them again. Renders on a GPU, renders that need their own environment, a cold cache or a fresh process, and renders whose output the test reads (`PASS_REGULAR_EXPRESSION`) keep a test of their own. The script prints a second count and SHA-256 line for the cases, with each batch replaced by its cases: it equals the test line of a build configured with `-DPRISM_TEST_BATCH=OFF`.
- Tests whose result depends on timing (a sleep standing in for synchronisation, a limit on elapsed time) are made deterministic, or run alone (`RUN_SERIAL`) when they measure time.

### Run one render case

The batches set up the fixtures of their cases, so `ctest -R` on a check runs its whole batch. `PRISM_TEST_CASES` (a regular expression, searched in the case names) makes every batch run only the matching cases; the others are reported as skipped:

```
$env:PRISM_TEST_CASES = '^prism_parity_lights_(cli|hydra)$'      # PowerShell
export PRISM_TEST_CASES='^prism_parity_lights_(cli|hydra)$'      # bash, zsh
ctest --test-dir build -C RelWithDebInfo -R prism_parity_lights_match --output-on-failure
```

Unset it afterwards: `tools/run_ci_tests.py` refuses to run while it is set. Each case prints the equivalent single command (`=== command: PrismRT ...`), which reproduces it with the product binary alone.

To register one test per case again (for a debugger, or to bisect), configure with `-DPRISM_TEST_BATCH=OFF`; `run_ci_tests.py` then needs `--allow-config-drift`. New render tests use `prism_add_render_case` (`cmake/PrismRenderBatches.cmake`), or `prism_add_parity_fixture`, which does so for both renders.

A nightly run (with `--tier slow`, or one that looks for flaky tests) would run each selected test up to three times and fail on the first failure, with the full tier's selection:

```
ctest --test-dir build -C RelWithDebInfo -j 1 --timeout 1800 --repeat until-fail:3 -LE gpu -E "_vulkan|_metal"
```

There is no scheduled workflow for it yet.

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
