# pbrt and Mitsuba scenes

PrismRT opens pbrt-v4 (`.pbrt`) and Mitsuba 3 (`.xml`) scenes like USD files. The release packages and the Python wheel include the two OpenUSD plugins that read them.

```
PrismRT --scene scene.pbrt --camera /Scene/Cameras/Camera --output out.png
PrismRT --scene scene.xml --camera "/Scene/Cameras/<sensor id>" --output out.png
```

```python
prism.usd.load(scene, "scene.pbrt")
```

In usdview, open the file directly: `.\usdview.bat scene.pbrt` on Windows, `./usdview.sh scene.pbrt` on Linux and macOS.

- Cameras are under `/Scene/Cameras`. A Mitsuba camera has the `id` of its sensor, or `type_n` without one.
- The render settings are at `/Scene/Render/Settings`.
- `usdcat --flatten scene.pbrt` shows the converted stage. Its layer metadata lists what was dropped, with line numbers.

<div class="grid" markdown>

<figure markdown="span">
  ![A blue scooter in a Paris street, from a pbrt-v4 scene](images/guides/plugin_pbrt.jpg){ loading=lazy }
  <figcaption markdown="span">A pbrt-v4 scene.
    <span data-k="Device">Vulkan, 256 samples per pixel, denoised</span>
    <span data-k="Author">Amazon Lumberyard</span>
    <span data-k="Licence">[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)</span>
    <span data-k="Source">"Bistro", via [NVIDIA ORCA](https://developer.nvidia.com/orca/amazon-lumberyard-bistro) and [pbrt-v4-scenes](https://github.com/mmp/pbrt-v4-scenes)</span>
  </figcaption>
</figure>

<figure markdown="span">
  ![A black retro spaceship on a dark floor, from a Mitsuba 3 scene](images/guides/plugin_mitsuba.jpg){ loading=lazy }
  <figcaption markdown="span">A Mitsuba 3 scene.
    <span data-k="Device">Vulkan, 256 samples per pixel, denoised</span>
    <span data-k="Author">thecali</span>
    <span data-k="Licence">CC0</span>
    <span data-k="Source">"4060.b Spaceship" ([source](https://blendswap.com/blends/view/75686)), via [Benedikt Bitterli's rendering resources](https://benedikt-bitterli.me/resources/)</span>
  </figcaption>
</figure>

</div>

## What is supported

The plugins are separate projects. Their documentation lists what they convert and what they drop:

| Format | Plugin | Limitations |
| --- | --- | --- |
| pbrt-v4 | [usd-pbrt](https://github.com/joaovbs96/usd-pbrt/blob/main/docs/conversion.md) | [List](https://github.com/joaovbs96/usd-pbrt/blob/main/docs/limitations.md) |
| Mitsuba 3 | [usd-mitsuba](https://github.com/joaovbs96/usd-mitsuba/blob/main/docs/conversion.md) | [List](https://github.com/joaovbs96/usd-mitsuba/blob/main/docs/limitations.md) |

In PrismRT also note:

- **Curves render on the CPU and Vulkan devices.** The plugins convert them to USD curves, which PrismRT renders as round tubes; the Metal device skips them.
- Images do not match the original renderer exactly. Materials become OpenPBR, colours become RGB, and sampler and filter settings are not used.
- usd-mitsuba claims the `.xml` extension. An `.xml` file that is not a Mitsuba scene fails with an error.

## Building the plugins

A source build does not include the plugins. Build them against PrismRT's OpenUSD:

```
python3 tools/build_scene_plugins.py --root <dependencies folder> --fetch
```

- `--fetch` gets the commits pinned in `tools/deps.json`. To use your own checkouts, pass `--pbrt-source` and `--mitsuba-source`. They must be at the pinned commits, unless you add `--allow-other-commit`.
- `--only` builds one of them.
- The dependencies come from `PRISM_OPENUSD_ROOT`, `PRISM_OPENSUBDIV_ROOT`, `PRISM_MATERIALX_ROOT`, `PRISM_TBB_ROOT` and `PRISM_IMAGE_DEPS_PREFIX`, or the matching options.
- On Windows, `tools/build_scene_plugins.ps1 -PbrtSource <folder> -MitsubaSource <folder> -WorkDir <folder>` does the same from checkouts.

Each plugin gets its own folder under `--root`, such as `<dependencies folder>/usd-pbrt-1.0.0-<commit>`. Then set these variables before you configure: in `prism_local_env.ps1` on Windows, or export them in the shell on Linux and macOS:

| Variable | Names |
| --- | --- |
| `PRISM_USD_PBRT_ROOT` | The usd-pbrt folder |
| `PRISM_USD_MITSUBA_ROOT` | The usd-mitsuba folder |

`prism_env.ps1` and `prism_env.sh` then load the plugins. CMake uses the variables to register the plugin tests. Building a wheel or package with USD requires both plugins.
