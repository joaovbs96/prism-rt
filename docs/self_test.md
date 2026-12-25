# Self-test

The self-test checks PrismRT on your machine and writes a report that you can attach to a GitHub issue. Other AMD GPUs, AMD on Linux and Intel GPUs are not tested yet ([tested systems](site/get-started/install.md#tested-systems)); results are welcome, also when everything passes.

Nothing is sent: the test writes one file, and you decide what to do with it.

## Run it

```sh
PrismRT --self-test [report file]
python -m prismrt.self_test [report file]
```

In a package, use `prism_render.bat --self-test` or `./prism_render.sh --self-test`. Without a file name the report is `prismrt-self-test-<date>-<time>.txt` in the current folder (in the temporary folder if the current one cannot be written). A file that is not a self-test report is never replaced.

The exit code is 0 when no test failed, and 1 when a test failed or did not come back, or no report could be written.

## What it does

Small scenes made in code, 128 x 96 at 48 samples: diffuse, a textured MaterialX material, glass, curves, 400 instances, motion blur, a dome light and one edit of a rendered scene, plus one denoised render where the build has a denoiser.

- The CPU renders every scene twice, with two random seeds. The difference between the two is that scene's noise floor.
- Each GPU device (`vulkan`, `metal`) renders every scene with the first seed. A test passes when the GPU image is within a quarter of the noise floor of the CPU image and their mean brightness agrees within 1%. It is a warning when the difference stays within the noise floor and 2%, and a failure beyond that. Motion blur is compared with a CPU render that takes one shutter instant per pass, as the GPU does.
- The GPU's denoised image is compared with the CPU's denoised image in the same way, against the diffuse scene's noise floor.
- Each GPU device filters one preview image, as an application does while the camera moves, and the result is compared with the CPU's filter. Metal leaves this filter to the CPU, so the test is skipped there.
- A scene the GPU device hands to the CPU, or a shader that does not compile, is a failure. A denoiser or a preview filter that runs on the CPU for a GPU device is a warning, unless the build has no GPU denoiser: then the CPU is expected to denoise, and the report says so.
- The run uses a temporary cache folder, so every shader is compiled again, except those that a package or wheel carries compiled, and the report says whether the normal cache folder is writable.

A warning on `textured_materialx` alone is likely not a fault: GPUs filter textures each in their own way.

A step that does not come back within 10 minutes ends the process, with that step marked "did not finish" in the report. After 30 minutes no further test starts, and the result is "incomplete".

A failed test does not stop the others. If a GPU is lost or hangs, nothing more is sent to a GPU. The report is written before and after every test, so a crash still leaves a report, with the test in progress marked "did not finish".

The graphics cards the system lists decide what the result means. When no card is listed, or none has what the device needs, the GPU tests do not run and the result line says so ("no graphics card tested", with the reason). When a listed card has what is needed and the device cannot be created, the test fails. A driver that the Vulkan loader does not find looks like a missing card: check the result line.

PrismRT renders on one GPU, the first discrete one. To test another one, select its driver with the Vulkan loader's `VK_LOADER_DRIVERS_SELECT` variable, for example `*igvk*` (Intel on Windows), `*amd*` (AMD on Windows), `*radeon*` or `*intel*` (Linux, Mesa). The report lists every GPU either way.

`PRISM_DEVICE=cpu` runs the CPU tests only, for example when the GPU freezes the machine. `PRISM_DISABLE_VULKAN=1` or `PRISM_DISABLE_METAL=1` leave one GPU device out.

## What it does not cover

Loading scene files, the Hydra delegate and usdview, writing images, scenes with many materials (which use the callable and ray tracing pipeline paths of the GPU devices), and more than one GPU at a time. A program or a Python module that cannot start, for example because a library is missing, writes no report: attach the console output instead.

## What the report holds

One text file: a readable summary, then the same content as JSON.

- PrismRT's version, commit and build, and the libraries it was built with.
- The operating system, the CPU and its threads, and the memory size.
- For each Vulkan GPU: name, vendor, driver and driver version, API version, memory, and the extensions, limits and features PrismRT uses. For Metal, the device name.
- The names (not the values) of the `PRISM_*`, `VK_*` and `OCIO` environment variables that are set.
- Each test's result, numbers, error messages and the renderer's warnings.

The user, host and domain names of the machine are removed from every text. From a line with a path or an e-mail address, the rest of the line is removed too (the file name of a PrismRT source file is kept: it says where a shader failed). Read the file before you share it.

## Share it

Open a [new bug report](https://github.com/joaovbs96/prism-rt/issues/new?template=bug_report.yml) and drag the file into the **Self-test report** field.
