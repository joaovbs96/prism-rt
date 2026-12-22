# Self-test

The self-test checks PrismRT on your machine and writes a report that you can attach to a GitHub issue. The Vulkan device has been tested on NVIDIA GPUs; results for AMD and Intel are welcome, also when everything passes.

Nothing is sent: the test writes one file, and you decide what to do with it.

## Run it

```sh
PrismRT --self-test [report file]
python -m prismrt.self_test [report file]
```

In a package, use `prism_render.bat --self-test` or `./prism_render.sh --self-test`. Without a file name the report is `prismrt-self-test.txt` in the current folder (in the temporary folder if the current one cannot be written).

The exit code is 0 when no test failed, 1 when a test failed or did not come back, and 2 when no report could be written.

## What it does

Small scenes made in code, 128 x 96 at 48 samples: diffuse, a textured MaterialX material, glass, curves, 400 instances, motion blur, a dome light and one edit of a rendered scene, plus one denoised render where the build has a denoiser.

- The CPU renders every scene twice, with two random seeds. The difference between the two is that scene's noise floor.
- Each GPU device (`vulkan`, `metal`) renders every scene with the first seed. A test passes when the GPU image is within a quarter of the noise floor of the CPU image and their mean brightness agrees within 1%. It is a warning when the difference stays within the noise floor and 2%, and a failure beyond that.
- A scene the GPU device hands to the CPU, or a shader that does not compile, is a failure.

A failed test does not stop the others. If the GPU device is lost or hangs, its remaining tests are skipped. The report is written before and after every test, so a crash still leaves a report, with the test in progress marked "did not finish".

PrismRT renders on one GPU, the first discrete one. To test another one, select its driver with the Vulkan loader's `VK_LOADER_DRIVERS_SELECT` variable, for example `*igvk*` (Intel on Windows) or `*amd*`. The report lists every GPU either way.

`PRISM_DISABLE_VULKAN=1` or `PRISM_DISABLE_METAL=1` leave a GPU device out.

## What the report holds

One text file: a readable summary, then the same content as JSON.

- PrismRT's version, commit and build, and the libraries it was built with.
- The operating system, the CPU and its threads, and the memory size.
- For each Vulkan GPU: name, vendor, driver and driver version, API version, memory, and the extensions, limits and features PrismRT uses. For Metal, the device name.
- The names (not the values) of the `PRISM_*`, `VK_*` and `OCIO` environment variables that are set.
- Each test's result, numbers, error messages and the renderer's warnings.

Folder paths, e-mail addresses, and the user, host and domain names of the machine are removed from every text. Read the file before you share it.

## Share it

Open a [new bug report](https://github.com/joaovbs96/prism-rt/issues/new?template=bug_report.yml) and drag the file into the **Self-test report** field.
