# Versioning and compatibility

PrismRT uses [semantic versioning](https://semver.org/). A patch release fixes bugs, a minor release adds features, and only a major release can break the items below. `PrismRT --version`, `prismrt.__version__` and `prism::Version()` return the version.

## Stable within 1.x

- Command-line options and the [exit status](cli.md#exit-status), including the failed-material status and the [strict-mode defaults](../hydra_settings.md#strict-mode) of every front end.
- The names and defaults of the `prism:*` [render settings](../hydra_settings.md).
- The public names, arguments and return types of the [Python package](../python.md).
- The C++ headers in `include/prism/`, at source level: compile your program again for each release. Names in `prism::detail`, the `Impl` types, and the `RendererContext` constructor and `Renderer::context()` are for PrismRT's own front ends and are not covered by this promise.

Scene interpretation and image results may change in minor versions to fix parity between the front ends or conformance with OpenUSD and UsdImaging. A new setting that improves every image may also be on by default in a minor version; [the upgrade guide](upgrading.md#images-that-change) then names it and the value that restores the earlier images. The API, the command-line options, the setting keys and their defaults do not change. Minor versions can also add or retire [MaterialX repairs](../materialx_compatibility.md), for example once MaterialX fixes the problem a repair works around; the setting and its `all` default stay, and `none` keeps MaterialX's own behaviour.

A deprecated feature stays until the next major release, and for at least one minor release before it is removed. The documentation and the [changelog](changelog.md) name it.

The environment variables are classified in [Environment variables](../environment.md). Class A (setting defaults) and B (renderer options) are covered by the settings promise; class C (unsupported overrides) and D (diagnostics) are not.

### Exceptions in 1.1

1.1 breaks the promise above in three places:

- `InstanceDesc::prototype` can name curves (and volumes), so its type changed in C++ and Python. [The upgrade guide](upgrading.md#c-sdk) shows what to change.
- Two setting defaults changed: `prism:preview:refinementDelayMs` is 30 instead of 100, and `prism:denoise:enabled` is false in batch Hydra hosts. Set 100, or true, to get the 1.0 behaviour.
- One new setting has an effect by default: `prism:denoise:memoryBudgetMiB` limits the denoiser's working memory to 1024 MiB. Set 0 to get the 1.0 behaviour ([Denoising](../denoising.md#memory)).

## Not stable

- Exact pixels. Images can change within noise. See [reproducible renders](faq.md#how-do-i-get-reproducible-renders).
- The binary interface of the C++ libraries.
- Cache files. A new version ignores old entries and writes them again.
- Log messages, the text of `--help`, and everything in `src/`.
- The [self-test](../self_test.md)'s tests, limits and report format.

## OpenUSD

The packages and wheels contain OpenUSD 26.11.1. The oldest supported version is 26.08. [Supported versions](supported-versions.md) lists the other dependencies. The Hydra delegate and `prismrt.usd` work only with the OpenUSD build they were compiled with. For a host with another build, [build PrismRT](../building.md) with it.
