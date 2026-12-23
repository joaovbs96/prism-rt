## What this changes

<!-- One topic per pull request. -->

## How it was tested

<!-- Which tests, devices and scenes. -->

## Checklist

Tick what applies. [CONTRIBUTING.md](../CONTRIBUTING.md) has the rules.

- [ ] Small commits, without line-ending or formatting changes.
- [ ] A scene feature changes both loaders (`src/hydra/`, and `src/usd/` with `src/mesh/`) and adds a parity test.
- [ ] The CPU and the GPU give the same image, within noise (`prism_compare_images`).
- [ ] If images must not change, they are identical to the previous build (`prism_compare_images --exact`).
- [ ] Tests set `--adaptive-threshold 0`, `--spp` and the seed (CTest sets the `box` pixel filter for them).
- [ ] No `.mtlx` or USD asset is changed to work around a problem.
- [ ] The code uses `Float2`/`Float3`/`Float4` and `tbb::parallel_for`, not glm, Eigen, `std::thread` or OpenMP.
- [ ] A change to code shared with Metal is named above.
- [ ] The documentation in `docs/` is up to date.
- [ ] `ctest --test-dir build -C RelWithDebInfo -j 1` passes (or `-LE gpu`, if you say so above).

By contributing, you agree that your contributions are licensed under the [Apache License, Version 2.0](../LICENSE).
