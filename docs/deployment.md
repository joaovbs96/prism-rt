# Packages and dependencies

How to make the packages of PrismRT and PrismRT Viewer, change a dependency version, and build with older dependencies. To use a release, see [Install](site/get-started/install.md). The wheels are on [Build the Python package](python_build.md).

| Package | Command |
| --- | --- |
| Windows | `.\tools\package_windows.ps1 -OutputDir <folder>` |
| macOS | `python3 tools/package_macos.py --build-dir build-mac --out <folder> --site-packages <folder>` |
| Linux | `python3 tools/package_linux.py --build-dir build-linux --out <folder>` |
| Linux, for glibc 2.28 and later | `tools/build_wheels_manylinux.sh --package --pbrt-source ... <folder>` ([below](#manylinux-container)) |
| [PrismRT Viewer](#prismrt-viewer), on each system | `python3 tools/package_viewer.py --package <folder of the PrismRT package>` |

Each script makes one archive from a finished build, named `prismrt-<version>-<os>-<arch>`: `prismrt-<version>-windows-x86_64.zip`, `prismrt-<version>-linux-x86_64.tar.gz` and `prismrt-<version>-macos-arm64.tar.gz`. The archive's top-level folder is `prismrt-<version>` on every platform, which keeps Windows paths short. The viewer's packages have `prismrt-viewer` in place of `prismrt`: an archive for Linux, a zip and a setup program (`prismrt-viewer-<version>-windows-x86_64-setup.exe`) for Windows, and a disk image (`prismrt-viewer-<version>-macos-arm64.dmg`) for macOS. `<version>` is the version of `CMakeLists.txt` for a release build, and `<version>-dev-g<commit>` for any other (`tools/ci/package_version.py`). A local build is a release build when the tag `v<version>` points at the commit. In CI, the workflow passes the version (`-PackageVersion`, `--package-version`, or `--ref` for `tools/build_wheels_manylinux.sh`): builds of `main` and of the tag `v<version>` are release builds, because a release publishes the packages of `main`'s run.

## Redistributing PrismRT

- PrismRT has the Apache 2.0 licence. Keep the `licenses` folder, `THIRD_PARTY_NOTICES.md` and `README.txt` of the package.
- Qt and PySide6, in the PrismRT package, have the LGPL 3.0 licence. Their files are unmodified and can be replaced.
- Apple's Metal shader converter cannot be redistributed. The release packages are built without it and render on Metal with SPIRV-Cross. See [Metal shader paths](metal_shader_paths.md).
- The macOS programs have an ad hoc signature and are not notarized. The Windows programs and the setup program are not signed.
- The packages can be moved to another folder. On Windows, the path must be [short](#path-length).
- Set `PRISM_CACHE=off` if a deployment must not write to the user's [cache](caches.md).

## Installing a build

```
cmake --install <build folder> --config RelWithDebInfo --prefix <prefix>
```

| Installed files | Location |
| --- | --- |
| Programs, `prism_env`, `prism-runtime.json` | `bin` |
| Hydra delegate | `lib/usd/plugins/prism`. Add its `resources` folder to `PXR_PLUGINPATH_NAME` |
| PrismRT's usdview plugin (`prismUsdview`) | `usdview_plugins`, beside the delegate |
| Houdini's render setting dialogs | `houdini_plugins`, beside the delegate |
| C++ headers and CMake package | `include/prism`, `lib/cmake/Prism` ([C++ SDK](sdk.md)) |

- An install does not contain OpenUSD or the other libraries. `prism_env` in its `bin` folder reads `prism-runtime.json`, which records the dependency folders of the build: run it before the programs.
- On Windows, the folders of those libraries must be on `PATH` and in `PXR_USD_WINDOWS_DLL_PATH`.
- `PRISM_INSTALL_ASSETS=ON` also installs the environment and texture folders and the other materials, each in a folder of its own.
- The sample scenes and materials are installed in `bin/assets/scenes` and `bin/assets/materials`, each in a folder of its own with its licence, when `tools/fetch_samples.py` has fetched them. Without them, only the three `.usda` files of `assets/scenes` with their skies and the car paint of `assets/materials` are installed there.
- Configure packages with `-DPRISM_EMBED_BUILD_PATHS=OFF`, so that the library does not contain the path of your DXC. `prism_binary_build_paths_test` looks for build paths in the binaries.

`tools/validate_install.ps1` builds in a clean folder, runs the tests, installs, moves the install and runs it again. `-SkipUsdview`, `-BuildDirectory <folder>` and `-Resume` shorten a run.

## Windows package

```powershell
.\tools\package_windows.ps1 -OutputDir <folder>
```

- The script finds the dependencies through the `PRISM_*` variables, `prism_local_env.ps1` and `build\prism-runtime.json`. Parameters such as `-UsdRoot` and `-MdlSdkRoot` replace them. For a build on the [dependency bundle](dependency_bundle.md#packages-wheels-and-ci), it finds them in the bundle.
- `-Commit` sets the revision in the file name. `-SkipPip` and `-SkipZip` save time while you test.
- The build must use the Python version of `tools/deps.json`.
- The package contains a private Python with PySide6, PyOpenGL, numpy, PyOpenColorIO and `prismrt`, and DXC for the GPU kernels.
- The launchers run `python\prism_python.exe` (`tools/package/prism_python.cpp`), which is `python.exe` with PrismRT's manifest. The manifest makes UTF-8 the code page of the process, so that the package and the scenes can be in folders with accents and other scripts in their names. The launchers fail in a folder with `^`, `%` or `;` in its path.

To check a package, extract it to a folder with a space in its name. Run `list_devices.bat` with a minimal `PATH`, then [check the pictures](#check-the-pictures-of-a-package).

### glTF and OBJ plugins

PrismRT can be built, tested and packaged with OpenUSD file format plugins for `.gltf`, `.glb` and `.obj` files. `usd_fileformats` in `tools/deps.json` has their source, and its `ship` says whether the packages and the wheels contain them. It is `false`.

```powershell
python tools\build_usd_fileformats.py --root <dependency folder>
```

- The command is the same on Linux and macOS.
- The script downloads the source and the libraries that it needs. `--source <checkout>` uses your own checkout at that commit.
- The dependencies come from the same variables as for the [scene plugins](scene_plugins.md#building-the-plugins).
- The last line of the output is the value of `PRISM_USD_FILEFORMATS_ROOT`. CMake then adds the tests of the plugins, and the wheel and package scripts take the plugins from there if `ship` is `true`.

### Path length

Windows limits paths to 260 characters unless long paths are on. [Install](site/get-started/install.md#keep-the-path-short) has the limits for users.

- `PrismRT.exe`, `import prismrt` and the Hydra delegate read `bin\prism_paths.txt` at start. If the install path is too long, they stop with a message. `PRISM_SKIP_PATH_CHECK=1` turns this off.
- The package scripts write that file. Build folders and plain installs do not have it.
- `PrismRT.exe` and `prism_hydra_render.exe` have a `longPathAware` manifest (`cmake/PrismLongPaths.cmake`).

## macOS package

```sh
python3 tools/package_macos.py --build-dir build-mac --out <folder> \
    --site-packages <folder with PySide6, PyOpenGL, numpy, opencolorio>
```

- `--python` selects the private Python. It must be relocatable, such as python-build-standalone.
- `--commit` sets the revision in the file name. `--skip-archive` writes only the folder.
- The script makes all libraries relative to the package, strips and signs them, and renders the Cornell box. It stops if a library loads a file from outside the package or the system.

To check a package, run `list_devices.sh` with `env -i HOME=$HOME PATH=/usr/bin:/bin`, then [check the pictures](#check-the-pictures-of-a-package).

## Linux package

```sh
python3 tools/package_linux.py --build-dir build-linux --out <folder>
```

- Run it with the Python of the build, which must have a shared `libpython`, PySide6, PyOpenGL and numpy. Add `opencolorio` to fill usdview's OCIO menu.
- It needs `patchelf`, `readelf` and `strip`.
- `--python`, `--commit` and `--skip-archive` work as on macOS.
- The C and C++ runtimes, the Vulkan loader and the graphics libraries that Qt loads come from the system.
- The image libraries that Qt or Tk may also load from the system (libpng, zlib, libjpeg, FreeType and others) have names of their own (`libpng16-prism.so.16`), so the package never uses, or replaces, the system's copy. The other libraries keep their names, because programs built with the SDK link them.
- A package can be moved to another folder. An install (`cmake --install`) cannot: install it again with the new `--prefix`.

To check a package, run `list_devices.sh`, then [check the pictures](#check-the-pictures-of-a-package). An empty environment (`env -i`) has no display on Linux, so do not start the window programs in one.

### Manylinux container

```sh
tools/build_wheels_manylinux.sh --package --pbrt-source <usd-pbrt> --mitsuba-source <usd-mitsuba> \
    --core-source <usd-scene-import-core> <folder>
```

This builds the package in a container, for glibc 2.28 and later, with its own Python, OpenUSD with usdview and the Hydra delegate. The private Python has no `ssl`, `sqlite3`, `readline`, `curses` or `dbm` modules, and the OCIO menu of its usdview is empty.

A container of its own builds [PrismRT Viewer](#prismrt-viewer) from its two repositories (`tools/ci/manylinux/build_viewer.sh`), and the viewer's package goes beside the other one. `--viewer-source <checkout> --viewer-host-source <checkout>` uses your own checkouts, and `--skip-viewer` makes only the PrismRT package.

The build then tests the package's command line in a clean image without OpenGL, X11 or a Vulkan loader (`tools/ci/package_no_gpu_test.sh`): the Cornell box renders the same pixels twice on the CPU fallback, `--device vulkan` fails with the loader's message, a program built against the public headers and `lib/` renders through the API, a program built with `find_package(Prism)` renders, and the command line still works after the package is moved to another folder. Every library must resolve; outside the command line's path, only the graphics and windowing libraries may be missing. `prism_viewer.sh --version` must work there too. The script also runs outside the container, on a package archive (`--viewer <archive>` adds the viewer's).

## PrismRT Viewer

The viewer is a preview and has the version of PrismRT. Its package has only what the viewer needs, for people who want to look at a file: no usdview, no Qt, no `prismrt` module and no C++ SDK. [Its page](viewer.md#get-it) says how to use it.

1. Build PrismRT's package, as above. `--skip-archive` (`-SkipZip` on Windows) is enough.
2. Build the viewer:

    ```sh
    python3 tools/build_viewer.py --prism-build <build folder> --root <dependency folder>
    ```

3. Make its package. The last line of step 2 is `PRISM_VIEWER_ROOT=<prefix>`:

    ```sh
    python3 tools/package_viewer.py --package <folder of the PrismRT package> --viewer-root <prefix>
    ```

The commands are the same on every system (`python` on Windows).

- The sources are in two repositories: [prism-rt-viewer](https://github.com/joaovbs96/prism-rt-viewer) and its Hydra host, [hydra-viewport-ipc](https://github.com/joaovbs96/hydra-viewport-ipc). `tools/deps.json` (`viewer`) has their commits and the Rust version. `build_viewer.py` downloads both. `--viewer-source <checkout>` and `--host-source <checkout>` use your own checkouts at these commits.
- The build needs Rust (`rustup` selects the version) and uses the dependencies of the PrismRT build. On Linux, it also needs the development files of OpenGL and EGL.
- `build_viewer.py` stops if a crate has a licence that is not on the viewer's list, or no licence text.
- `PRISM_VIEWER_ROOT` can name the prefix in place of `--viewer-root`. `--out` selects another folder for the package.
- `RULES` in `package_viewer.py` lists the files that the viewer's package takes from PrismRT's. The script stops at a file that no rule names, and it adds the licences that go with the files.
- Before it writes the archive, the script checks the folder: every library is found inside it, every library has its licence, every sample opens without a warning, and the stage of the material preview renders with its materials, on the CPU and without a window. On macOS, it also checks the signature of the app.

**Windows.** The script makes the zip and the setup program from the same folder. It needs [Inno Setup](https://jrsoftware.org/isinfo.php) 6.7 or later; `--skip-archive` makes only the folder. `tools/package/viewer/setup.iss` is its script. The setup program installs for one user, without an administrator, and removes an installed version with that version's own uninstaller first. Never change its `Id`: Windows knows the installed viewer by it. `tools/ci/test_viewer_setup.ps1` installs, updates and removes the viewer without a window. Run it only on a PC that has no viewer installed.

**macOS.** `tools/disk_image.py` makes the disk image with `hdiutil`. It writes the look of the window (`.DS_Store`: size, background, places of the icons) itself, so it opens no Finder window.

**Pictures.** The icon, the background of the disk image and the pictures of the setup program are in `tools/package/viewer/artwork`. The tall picture of the setup program is cut from `docs/images/samples/YarnSpiral/Wide.jpg` (`tools/docs/fetch_images.py`). After a change of that render, of the logo (`assets/logo/PrismRT_logo.svg`) or of the website's colours, make them again on a Mac and look at them:

```sh
swift tools/package/viewer/artwork/make_artwork.swift
```

To check a package, extract or install it to a folder with a space in its name and run the same checks there. `<folder>` is `prismrt-viewer-<version>` or the folder of the installed viewer, and on macOS the folder with the app:

```sh
python3 tools/package_viewer.py --check <folder>
```

These checks open no window. [Check the pictures](#check-the-pictures-of-a-package) too.

## Check the pictures of a package

```sh
python3 tools/check_package_pictures.py <PrismRT package> --viewer <PrismRT Viewer package> --gpu --out <new folder>
```

usdview can start and end with exit code 0 and still show a black viewport. This script starts `prism_render`, usdview and PrismRT Viewer as a user does, in a clean environment, and checks the picture that each one shows. It needs a desktop and Python 3 (version 3.9 or later). Both packages are extracted folders; on macOS, the viewer's is the one with the app.

- It opens the bundled Cornell box in usdview with Storm, and in usdview and the viewer with PrismRT on the CPU. `--gpu` adds the graphics card.
- A picture fails if it is empty or does not look like the one of `prism_render`: right way up, green wall on the left, red wall on the right, lamp at the top. All pictures of usdview with PrismRT must also be equally bright.
- A program also fails if it uses another renderer or device than the one asked for, or if its output has a known bad line, such as `HgiGL minimum OpenGL requirements not met`.
- usdview also runs with an `OCIO` config of the user, and on Linux with the user's `QT_QPA_PLATFORM`.
- On Linux, the script starts display servers of its own and runs the programs in an X11 session, in a Wayland session with XWayland, and in a Wayland session without it. Install `xvfb` and `weston` with `xwayland`, or KWin. `--session desktop` uses the desktop that is there.
- The exit code is 0 if no program failed, 1 if one failed, and 2 if one could not run. `--allow-not-run <name>` permits a named one, for example `desktop/*` on a machine without a graphics driver: usdview must then still start and end, and the viewer must say what is missing. Without `--viewer`, the viewer's checks do not run: permit that with `--allow-not-run '*/prism_viewer-*'`.
- `no picture` in the summary is not a pass: usdview shows nothing for a reason outside the package, which the summary names. The reasons are a session without X11, if the launcher says so, the user's own `QT_QPA_PLATFORM=wayland`, and for Storm a Mac without a graphics card.

Look at the pictures in the output folder too. Before a release, run the script with `--gpu` on a real desktop of each system. The CI runners have no graphics card: the Linux one draws with Mesa's software OpenGL and the macOS one with Apple's, where Storm shows nothing. The Windows one has no graphics driver: its run checks the picture of `prism_render`, and only the start of usdview and the viewer.

## Dependency versions

Two files list the versions:

- `pins.json` in the submodule `external/prism-rt-deps`: the libraries of the [prebuilt bundle](dependency_bundle.md).
- `tools/deps.json`: the same libraries, for the scripts that build them here, and PrismRT's own pins, such as the minimum versions, nanobind, the Vulkan SDK and the viewer.

`tools/check_deps.py` fails if a library has different versions in the two files. These tools read `tools/deps.json`:

| Tool | Use |
| --- | --- |
| The scripts in `tools/` and `tools/ci/` | Download and build the dependencies |
| `cmake/PrismDeps.cmake` | Checks the versions that CMake finds |
| `tools/check_deps.py` (`prism_deps_consistency_test`) | Checks the file and the versions in the documentation |

### How to upgrade a dependency

1. For a library that `pins.json` lists, first [move to a new bundle](dependency_bundle.md#bump-the-stack).
2. Change the version and tag in `tools/deps.json`. For an image library, also change its `sha512`; for the Vulkan SDK, its three `sha256` values.
3. Run `python tools/check_deps.py` and correct the documentation lines that it lists.
4. Build the dependency again, into a new folder. After a new OpenColorIO, also build OpenUSD (`tools/build_deps_local.ps1 -UsdOnly` on Windows, `tools/ci/build_usd_stack_linux.sh` or `tools/ci/build_usd_stack_macos.sh`).
5. Change `cmake/PrismLocalDependencies.cmake` and `prism_local_env.ps1` to the new folders.
6. Configure, build and run all the tests.
7. After a MaterialX or MDL SDK update, look at the `prism_repair_probe_*` tests. A failure means that a [repair](materialx_compatibility_details.md#regression-checks) is perhaps no longer needed. Set `materialx.library_digest` in `tools/deps.json` to the value that `prism_repair_probe_library_pin` prints.

To build the CI caches again without a version change, raise `stack_revision` in `tools/deps.json`.

### Local dependency stack

```powershell
.\tools\build_deps_local.ps1 -TbbRoot <oneTBB> -WorkDir <work> -OcioRoot <image libraries>
```

This builds OpenSubdiv, MaterialX and OpenUSD with the script that CI uses.

| Parameter | Effect |
| --- | --- |
| `-DownloadTbb` | Downloads oneTBB instead of using `-TbbRoot` |
| `-UsdOnly` | Builds only OpenUSD |
| `-Oidn`, `-VkOidn`, `-VkOidnOnly` | Also builds or downloads the denoisers |
| `-PythonRoot` | Builds for another Python |
| `-InstallPip` | Installs the pinned Python modules |
| `-StripPdb` | Removes the `.pdb` files |
| `-Jobs` | Number of compilers, default 6 |

OpenUSD links the OpenColorIO of the image libraries, so that usdview and PrismRT load one copy. The script checks this.

On macOS, `build_usd_stack_macos.sh` also accepts a static OpenColorIO. It then hides its symbols inside `libusd_hdx`.

### Image libraries

The image libraries are OpenImageIO, OpenColorIO, libktx and the libraries they use. The scripts build them into one folder, `image-deps-oiio<version>-ocio<version>`.

- Each archive is checked against its SHA-512. Libraries of the system are ignored.
- The libraries are built without GIF and JPEG 2000, and without lzma, zstd and WebP compression for TIFF.
- libjpeg-turbo needs NASM to use SIMD on x86: on `PATH`, or with `-Nasm` on Windows.

### CI

The workflows run on GitHub's hosted runners, which have no GPU. `ci.yml` runs on every push to `main` and on request; the others are called by it or started by hand.

| Workflow | Does |
| --- | --- |
| `windows.yml`, `macos.yml` | Fetch the [dependency bundles](dependency_bundle.md#packages-wheels-and-ci) (or build and cache the dependencies in separate jobs, with the input `bundle` off), then build PrismRT, run the CPU tests (`tools/run_ci_tests.py --tier full`), and make and test the two packages and the four split wheels |
| `linux.yml` | Runs `tools/build_wheels_manylinux.sh --bundle` (or without it and in parts, with the input `bundle` off). The image layers are the cache, kept in a registry with `--cache-from` and `--cache-to`. Makes the wheels and the two packages, and runs the CPU tests in the packages' build (`tools/run_ci_tests.py --tier full`) |
| `ci.yml` | Runs the three platform workflows with the full test suite on every push to `main` (never cancelled by a later push) and on request. The packages and wheels of a `main` run are kept for 90 days, those of other runs for 14. The platform workflows attest the build provenance of every package and wheel |
| `pypi-release.yml` | Runs on a `vX.Y.Z` tag. Builds nothing: takes the packages and wheels of the `ci.yml` run of the tag's commit on `main` (see below), checks the twelve wheels (`tools/ci/check_dists.py`, `twine check`), attaches the packages, the wheels and their checksums to a draft release, and, when asked, uploads the wheels to PyPI with trusted publishing (see below) |

The packages need the sample scenes and materials of the [prism-rt-samples](https://github.com/joaovbs96/prism-rt-samples) repository, at the commit in `external/samples.lock`. The workflows fetch them with `tools/fetch_samples.py`; do the same before you configure a build for a package. The package scripts stop when the scenes are missing or at another commit. To change a sample, commit it to that repository and update the commit in the lock file. `assets/scenes` keeps copies of CornellBox, InOneWeekend and QuadTest for the tests and examples, and `assets/materials` one of the car paint: change them too, or `prism_kept_samples_test` fails.

The dependency caches of a run on the default branch serve the other branches and tags. The macOS cache keys come from `tools/ci/cache_key.py`, the Windows ones from `tools/ci/export_deps.ps1`. The Windows workflow also keeps the compiled shaders of the [shader pack](building.md#shader-pack) between runs, but not for runs on `main` or on a tag, whose files a release publishes: these compile every shader.

#### Releasing

1. Merge to `main` and wait for its `ci.yml` run to pass. A rerun of failed jobs (`gh run rerun <id> --failed`) keeps the artifacts of the jobs that passed.
2. Optional rehearsal: run `pypi-release.yml` on `main` with `check-sha` set to the commit. It finds the run, verifies the provenance of every file and runs the wheel checks, and publishes nothing.
3. Tag the commit `vX.Y.Z` (the version of `CMakeLists.txt`) and run `pypi-release.yml` on the tag with `github-release` only. It attaches the files to a draft release.
4. Compare the files of the draft with the ones you tested, add the notes and publish the release.
5. Run `pypi-release.yml` on the tag again, with `github-release` and `publish-pypi`. It checks that the release is published with the same files and then uploads the wheels to PyPI at once: nothing waits for an approval. If the release is missing, still a draft or has other files, the run stops before the upload. PyPI never lets you replace a file.

If the upload to PyPI fails half way, rerun only the failed job (`gh run rerun <id> --failed`): it uploads the same wheels again, and PyPI accepts a file that it already has when every byte is the same. If a file on PyPI is wrong, or PyPI refuses one because it has other contents under that name, this version cannot be completed: yank what is there on PyPI and release a new version. The companion wheels go first and `prismrt` last, so until then `pip install prismrt` installs the old version.

The release looks for a successful `ci.yml` run for the push of exactly the tag's commit to `main`, whose six artifacts (`package-windows`, `package-linux`, `package-macos` and `wheels-windows`, `wheels-linux`, `wheels-macos`) have not expired. It stops at once, before any upload, when there is none: the commit is not on `main` (a squash or rebase after the CI run gives a commit that never ran), the run failed or was never made, or its artifacts are older than 90 days. The summary of its first job names the flaky tests of that run (those that failed and passed on the retry): look at them before you publish.

Before publishing, `tools/ci/verify_attestations.sh` runs `gh attestation verify` on every file: it must be attested by the platform workflow that built it (`windows.yml`, `linux.yml` or `macos.yml`; a reusable workflow signs as itself, not as `ci.yml`), on that commit and on `main`.

`tools/ci/release_assets.py` makes the release's eleven assets. The seven packages, three of PrismRT and four of PrismRT Viewer, are attached as `main`'s run built them, already named by the version. The four wheels of each platform go into one zip, `prismrt-<version>-python-<os>-<arch>.zip` (`windows-x86_64`, `linux-x86_64`, `macos-arm64`), whose top-level folder is `prismrt-<version>`; the wheels keep their own names, as on PyPI. `prismrt-<version>-SHA256SUMS.txt` lists the SHA-256 of every other asset (`sha256sum -c`). The checks make the same assets, so a rehearsal catches a misnamed package. A published release is never changed: a later run on its tag goes on only when the published checksum file is the same (`tools/ci/attach_release.sh`).

Two other inputs cover the cases without a usable `main` run. `rebuild` builds everything on the tag and runs no tests. `from-run` publishes the files of an earlier `rebuild` run on the same tag (kept for 14 days). `check-sha`, `rebuild` and `from-run` exclude each other.


## Older dependency stacks (best effort)

A host application can force older libraries on PrismRT. Configure with `-DPRISM_STRICT_DEPENDENCY_VERSIONS=OFF`: versions that differ from `tools/deps.json` then warn instead of failing, and a dependency with a `relaxed` minimum there (OpenEXR 3.1, classic TBB 2020.3) is accepted below its hard one. The other hard minimums stay fatal. This option is ON by default on Windows and OFF elsewhere. CI builds and tests only the versions that `tools/deps.json` pins; the rows below are known results with older versions (see also [Minimum versions](building.md#minimum-versions)).

| Dependency | Version | Checked |
|---|---|---|
| OpenImageIO | 2.5.x | Compiles, and the CPU tests pass on Linux except `prism_color_output_space_cli_tag`: its EXR reader reports the colour space of a linear file as `Linear` instead of the name in the file | <!-- deps: historical -->
| OpenColorIO | 2.2.x | Compiles, `tests/ocio22` runs, and the CPU tests pass on Linux except those that expect the pinned config: its ACES 2.0 view, its `Gamma 2.2 Rec.709 - Display` or its names ([below](#older-opencolorio)) | <!-- deps: historical -->
| MaterialX | 1.39.3, 1.39.4 | Loader tests and albedo tests pass | <!-- deps: historical -->
| Open Image Denoise | 2.3.x | Compiles | <!-- deps: historical -->
| oneTBB | Classic TBB 2020.3 through `cmake/compat/classic-tbb` | Builds on Linux with GCC 14 without the Python bindings, and the CPU tests pass with the exceptions of the other rows and of `prism_repair_probe_library_pin`, which accepts only the pinned MaterialX. `relaxed` in `tools/deps.json` is 2020.3, so it needs the same flag. The installed CMake package records the TBB root. OpenUSD must be built against the same TBB: its API has TBB types in function signatures (`UsdShadeMaterialBindingAPI::ComputeBoundMaterial`), so the executables do not link against an OpenUSD built with oneTBB, whose config also asks for oneTBB | <!-- deps: historical -->
| OpenEXR | 3.1.x | Compiles, and the CPU tests pass on Linux with GCC 14, OpenEXR 3.1 and an OpenImageIO built against it; the tile counts of prepared textures are computed instead of read with `exr_get_tile_counts` (3.2). `prism_exr_dwa_older_openexr_test` runs only against OpenEXR older than 3.2. OpenImageIO must be built against the same OpenEXR: the OpenEXRCore functions carry no version in their names, so with two OpenEXR versions in one process the calls of one go to the other, and writing EXR files fails | <!-- deps: historical -->

Keep system copies of OpenUSD and MaterialX out of the directories that hold the other dependencies, or behind PrismRT's own on the library path. An installed `prism_env.sh` and the CMake package put every dependency directory on the path, so another version in one of them can be loaded or linked instead.

### Older OpenColorIO

With version 2.2, PrismRT uses the newest built-in studio config, which has no ACES 2.0 view. USD's colour space names that this config lacks resolve through the older name of the same space: `lin_ap1_scene` through `lin_ap1`, `srgb_rec709_scene` through `srgb_tx`. Four have none there: `lin_adobergb_scene`, `lin_ciexyzd65_scene`, `srgb_p3d65_scene` and `g22_adobergb_scene`. A light or display colour tagged with one is read as untagged, with a warning.

To run the test on Windows:

```
cmake -S tests/ocio22 -B build/ocio22 -DOCIO_ROOT=<its install> -DOCIO_EXT_LIB_DIR=<its build>/ext/dist/lib \
    -DOCIO_ZLIB_IMPORT_SHIM=ON -DTBB_DIR=<oneTBB>/lib/cmake/tbb
cmake --build build/ocio22 --config Release
```

Build OpenColorIO as a static library with `YAML_CPP_STATIC_DEFINE`. `OCIO_ZLIB_IMPORT_SHIM` provides the zlib DLL symbols that its minizip-ng expects.

### MaterialX

Tested with MaterialX 1.39.5 and 1.39.6. Versions 1.39.3 and 1.39.4 load with the two repairs for older versions. Configure fails below 1.39.3. Other versions print a warning at the first load: the repairs might not match. [Older MaterialX](materialx_compatibility.md#older-materialx-1393-and-1394) lists the differences. <!-- deps: historical -->

To test a version, build MaterialX with `MATERIALX_BUILD_GEN_MDL=ON`. Then configure PrismRT with `MaterialX_DIR`, `PRISM_MATERIALX_LIBRARY_PATH` and `PRISM_MATERIALX_MDL` set to that version. Build and run `prism_material_albedo_test`, `prism_dielectric_albedo_test` and `prism_eon_albedo_test`. Other targets link OpenUSD, which needs its own MaterialX version.
