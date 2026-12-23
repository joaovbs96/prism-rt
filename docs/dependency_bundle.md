# Updating the dependency bundle

The libraries PrismRT links (OpenUSD, MaterialX, oneTBB, the image libraries, Embree, OIDN, OpenVDB, the
MDL SDK and the tools) can come from prebuilt stacks of the `prism-rt-deps` repository, included as the submodule
`external/prism-rt-deps`. Its `pins.json` is the list of those versions; `tools/deps.json` keeps
PrismRT's own pins (minimum versions, nanobind, the Vulkan SDK, scene plugins, test data). A stack is
one release `stack-<N>` of that repository; PrismRT pins one by the submodule commit and by
`tools/deps.lock.json`.

## Using the stack

```
git submodule update --init --recursive
python tools/fetch_deps.py --profile full            # prints the prefix
cmake -C <prefix>/prism-deps.cmake -B build -DPRISM_BUILD_HYDRA=ON
```

or set `PRISM_DEPS_PREFIX` to the prefix and use a `bundle-<os>` preset. `tools/fetch_deps.py`
downloads the release manifest, checks it against the lock (stack, commit, manifest SHA-256) and
against the submodule's commit, verifies the SHA-256 of every archive (and its attestation when `gh`
is installed and the CI asks for it), and extracts into `PRISM_DEPS_DIR` or the platform cache
folder. Profiles: `full` (main tree, usdview package, Hydra), `wheel` (the wheels, the Linux CLI
package), `usd-plugins`. The checks that need the network are skipped when the prefix is already
extracted for the same manifest. `cmake/PrismLocalDependencies.cmake` still overrides everything for
developers with their own stacks.

The `full` profile has the CPython that OpenUSD's bindings were built with: in `<prefix>/python` on
Windows, in the prefix itself elsewhere. On Windows `prism-deps.cmake` selects it; with a preset, pass it
as `-DPython3_ROOT_DIR` to build with it instead of an installed Python 3.12.

## Packages, wheels and CI

`tools/bundle_env.py <prefix>` prints the `PRISM_*` dependency roots of an extracted bundle, for a build that takes its
dependencies from `cmake/PrismLocalDependencies.cmake.example`. All roots are the one prefix; the folders below it
come from the bundle's description (`share/prism-rt-deps`).

The package and wheel scripts recognise a build on a bundle by its `PRISM_DEPS_PREFIX`. They copy named
files only, so the result has the same files as with separate prefixes. They take each licence from
`share/licenses/<name>` in the bundle. A missing licence stops them, and so does one file that is taken for two
components.

`windows.yml`, `macos.yml` and `linux.yml` take the full profile for the build and the package, and the wheel
profile for the wheels. The input `bundle` selects this. With `false`, the workflow builds the
dependencies itself. To go back for every run, change the input's default. The input `deps-run` takes the bundles from
a CI run of the deps repository instead of its release, to test a stack before its release.

The bundle does not have vk_oidn, nanobind, the Vulkan SDK (Windows, macOS), the pip packages of the private Python or
the USD plugins. The workflows still fetch or build them.

## Bump the stack

1. In the deps repository, edit `pins.json`, merge, and have a `stack-<N>` release published (see its
   `docs/bumping.md`).
2. Move the submodule and regenerate the lock:

   ```
   git -C external/prism-rt-deps fetch origin tag stack-<N>
   git -C external/prism-rt-deps checkout stack-<N>
   python tools/fetch_deps.py --profile full --update-lock
   git add external/prism-rt-deps tools/deps.lock.json
   ```

3. Fix what depends on versions in PrismRT: `minimums` in `tools/deps.json` (hard and tested), the
   mirrored library sections of `tools/deps.json` (until the old build scripts are removed,
   `python tools/check_deps.py` lists every difference), the version table in
   `docs/site/supported-versions.md` and the other docs it lists. After a MaterialX or MDL SDK update,
   look at the `prism_repair_probe_*` tests: a failure means a
   [repair](materialx_compatibility_details.md#regression-checks) is perhaps no longer needed. Set
   `materialx.library_digest` and `materialx.library_digest_version` to what
   `prism_repair_probe_library_pin` prints.
4. Add a `CHANGELOG.md` entry (dependencies section) naming the stack tag.

## Tests before the pull request

- `python tools/fetch_deps.py --profile full` and `--profile wheel` succeed.
- The CI test selection (`ctest -LE gpu`, CPU tests) and `prism_deps_consistency_test` pass; the test fails on a stale lock, a version that differs from `pins.json`, or a documentation
  line with another version.
- The image comparison of a fixed render set against the previous stack with `prism_compare_images`:
  `--exact` where nothing should change, against a noise floor where a dependency changes pixels.
- When OpenUSD or Python changed: the wheel and package checks (`check_no_versioned_python`, the
  package scripts).

## Testing an unreleased stack

Check out the candidate commit in the submodule and run
`python tools/fetch_deps.py --profile full --run <deps CI run id>` (needs `gh` and a token that can
read the run's artifacts), or the `Dependency stack` workflow with `run-id`; or build the groups
locally (`python external/prism-rt-deps/build.py build ...`) and configure with
`-DPRISM_DEPS_PREFIX=<dir>`. Do not merge such a branch: `prism_deps_consistency_test` needs the lock
to name a published release.

## Source archives

GitHub's automatic source archives omit submodules. Use `git clone --recursive` or the
`prismrt-<version>-source.tar.gz` of a release.
