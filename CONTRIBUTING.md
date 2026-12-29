# Contributing to PrismRT

Bug reports, test scenes, documentation fixes and code are welcome. Report security problems privately, as [SECURITY.md](SECURITY.md) describes.

## Reporting bugs

Open a [GitHub issue](https://github.com/joaovbs96/prism-rt/issues) with:

- the command, or the Hydra host and its render settings;
- the device (`cpu`, `vulkan` or `metal`), your platform, GPU and driver;
- the output of `PrismRT --version`, or the commit;
- the log, and a small scene if you can share one.

For a GPU problem, also attach the report of the [self-test](docs/self_test.md) (`PrismRT --self-test`).

For a wrong material, attach the `.mtlx` file or the USD material, and run with `PRISM_MDL_VERBOSE=1`.

## Building and testing

Follow [docs/building.md](docs/building.md). Then run the tests:

```
ctest --test-dir build -C RelWithDebInfo -j 1
```

`-LE gpu` skips the tests that can use a GPU. [Development](docs/site/development.md) describes the tests of each area and the compatibility checks.

CI builds on Windows, Linux and macOS and runs the CPU tests on pushes to `main`. Pull requests are built after review, so say which tests you ran, on which platform and device.

For documentation changes, build the site. It fails on broken links:

```
pip install -r tools/site/requirements.txt
python tools/docs/fetch_images.py
python tools/fetch_samples.py
mkdocs build --strict
```

`mkdocs serve` shows a live preview at http://127.0.0.1:8000.

The site's full-size images (the gallery, the guides, the examples and their animations) are in the [prism-rt-images](https://github.com/joaovbs96/prism-rt-images) repository. `docs/images.lock` pins one commit of it, and `tools/docs/fetch_images.py` (Python and git only) checks that commit out into `docs/images/`, which git ignores. `tools/fetch_samples.py` does the same for the larger sample scenes, which the site offers as downloads: it checks out the commit in `external/samples.lock` into `external/samples/`. `mkdocs build` and `mkdocs serve` run both scripts first, so the explicit calls above are optional; with the pinned commit already there they do nothing and need no network, and they stop with an error when their folder holds another commit with local changes or files that are not a checkout. To change an image, commit it to the images repository and update the commit in `docs/images.lock`.

The example READMEs show small JPGs (at most 1280 pixels wide) next to the scripts. After a change to the full-size renders, `python tools/docs/make_example_jpgs.py` writes them again from `docs/images/examples/python/` (it needs Pillow and NumPy). The README header, `docs/readme/`, the diagrams of the pages, `docs/diagrams/`, and the animated WebPs of the examples stay in this repository.

## Making changes

- **Change both scene loaders.** USD scenes load through Hydra (`src/hydra/`) and through the command line and SDK (`src/usd/`). A new scene feature changes both and adds a parity test (`prism_add_parity_fixture` in `cmake/PrismParity.cmake`).
- **Keep the devices equal.** All devices run `shaders/integrator/path_tracer.h`. The CPU and the GPU must give the same image, within noise (`prism_compare_images`).
- **Compare images exactly** when a change must not alter them: `prism_compare_images --exact` against the previous build.
- **Fix the samples in tests.** Use `--adaptive-threshold 0`, and set `--spp` and the seed. CTest renders with the `box` pixel filter; pass `--pixel-filter box` when you run such a comparison yourself.
- **Do not change assets.** Repairs for MaterialX files happen in memory, in `DocumentLoader` ([docs/materialx_compatibility.md](docs/materialx_compatibility.md)).
- **Use the types of the project.** Use `Float2`, `Float3` and `Float4`, not glm or Eigen. Use `tbb::parallel_for` to render in parallel.
- **Follow the [source layers](docs/building.md#source-layers).** `tools/check_layers.py` checks each `#include`.
- **Name changes to shared Metal code** (`shaders/`, `src/device/gpu/`, `src/hydra/`, `src/material/`) in the pull request, so that they are tested on macOS.
- **Update the documentation** in `docs/` when the behaviour changes.

## Commits and pull requests

- Make small commits. Start the subject with a verb: "Keep render settings a host sets before its render index exists".
- Keep one topic per pull request. Explain your design decisions and how you tested the change.
- Do not include line-ending or formatting changes. Check `git diff --stat` before you push.
- By contributing, you agree that your contributions are licensed under the [Apache License, Version 2.0](LICENSE).
