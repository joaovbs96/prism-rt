# In-memory textures

PrismRT reads USD textures through OpenUSD's asset resolver. With a resolver plugin such as memtex, an application can render images from memory without writing files. memtex is a separate project; PrismRT, its packages and its wheels do not include it.

1. Install memtex and load its plugins with `PXR_PLUGINPATH_NAME`.
2. Publish an image under a name.
3. Use `memtex:/<name>` as the texture path in the stage.
4. Render in the same process.

[The Python page](python.md#textures-from-numpy-arrays-memtex) has an example.

| Works with | |
| --- | --- |
| Renderers | Hydra hosts, the C++ SDK and Python, in the process that publishes the image. Python needs `prismrt` from a source build or a release package, not the wheel, because it passes a `Usd.Stage`. The `PrismRT` command cannot see it |
| Images | Encoded files (PNG, EXR, `.tx`, ...) and raw pixels |
| Uses | Material textures, UDIM tiles, dome lights and rect lights |

Raw pixels need an OpenUSD built with imaging, and a PrismRT built with `PRISM_USD_HIO=ON` (the default). `sourceColorSpace = "auto"` follows the colour space the image was published with.

Textures in `.usdz` packages are also read through the resolver and need no plugin.

OpenImageIO reads every image of a format it knows, by the file's extension and content. If it cannot read such a file, the texture is [unreadable](hydra_settings.md#strict-mode). OpenUSD's own image readers (Hio) read only the rest: raw pixels, and AVIF images where OpenUSD has its AVIF reader, which the wheels do not include. An image plugin of your own therefore needs an extension that OpenImageIO does not use.

## Updating an image

Publish the new image under the same name.

- A new load of the stage reads the new version.
- An open Hydra session finds it between frames and reloads only the materials and lights that use it.
- A host can also request it: author the versioned path `memtex:/<name>?v=<n>`, or call [`ReloadResource`](hydra_internals.md#textures).

## Cache

In-memory textures are not kept in the [cache](caches.md). PrismRT writes their prepared copies to a temporary folder owned by the process, which is removed when the process exits.
