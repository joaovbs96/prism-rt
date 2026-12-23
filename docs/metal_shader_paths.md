# Metal shader paths

The Metal device runs the same integrator and MDL material code as the other devices. It can compile that code for the GPU in two ways, called *shader paths*. Both render the same scenes with the same features, and give the same image up to rounding.

| Path | Steps |
| --- | --- |
| SPIRV-Cross | HLSL → DXC → SPIR-V → [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) → MSL → Metal's shader compiler |
| Converter | HLSL → DXC → DXIL → Apple's [Metal shader converter](https://developer.apple.com/metal/shader-converter/) → Metal library (metallib) |

![SPIRV-Cross path: HLSL from the kernel and the MDL materials goes to DXC, which writes SPIR-V; SPIRV-Cross, linked into PrismRT, translates it to MSL; Metal's shader compiler, part of macOS, compiles the pipeline, which a binary archive keeps.](diagrams/metal_shader_path_spirv_cross.svg)

![Converter path: HLSL from the kernel and the MDL materials goes to DXC, which writes DXIL; Apple's Metal shader converter, loaded at run time, converts it to a metallib; Metal, part of macOS, loads it and builds the pipeline.](diagrams/metal_shader_path_converter.svg)

Both paths start the same way: the kernel's HLSL, which ships with PrismRT, and the HLSL of the scene's MDL materials, generated when the materials load. Every later step runs when a new set of materials is rendered for the first time; the result is cached. Orange marks Apple's software.

## Packages, wheels and CI

The release packages, the wheels and the CI builds have the SPIRV-Cross path only:

- They are built without the converter's headers, so they contain no converter code.
- Nothing of the converter is downloaded, installed or shipped. Apple's converter cannot be redistributed.
- SPIRV-Cross (Apache-2.0) is linked into `libprism`. DXC ships with them.

These builds need no extra software for Metal.

## Build with the converter path

The converter path is a source-build option.

1. Install Apple's [Metal shader converter](https://developer.apple.com/metal/shader-converter/).
2. Configure PrismRT with `PRISM_METAL_SHADER_CONVERTER=ON` and `PRISM_METAL_SHADER_CONVERTER_DIR` set to the converter's folder, the one with `include` and `lib`. There is no default folder: CMake looks only there, and stops if the headers are missing. The configure log names the shader paths of the build, for example `Metal shader paths: Metal shader converter and SPIRV-Cross`.
3. At run time the Metal device loads `libmetalirconverter.dylib`. It is not linked, so PrismRT still starts on a Mac without it. `PRISM_METAL_IR_CONVERTER` names the library when it is not in `/usr/local/lib`.

| CMake option | Effect |
| --- | --- |
| `PRISM_METAL_SHADER_CONVERTER` | Build the converter path. Off by default: an OFF build contains none of the converter's code and looks for none of its files |
| `PRISM_METAL_SHADER_CONVERTER_DIR` | The converter's folder. Required when the option is on |
| `PRISM_METAL_SPIRV_CROSS` | Build the SPIRV-Cross path. On when SPIRV-Cross is found (`PRISM_SPIRV_CROSS_ROOT`, else the Vulkan SDK) |

The Metal device needs at least one of the two paths, and DXC for both. See [Building](building.md).

## Which path renders

`PRISM_METAL_SHADER_PATH` chooses the path when the build has both:

| Build | `PRISM_METAL_SHADER_PATH` unset | `converter` | `spirv-cross` |
| --- | --- | --- | --- |
| SPIRV-Cross only (packages, wheels) | SPIRV-Cross | SPIRV-Cross, with a note | SPIRV-Cross |
| Both paths | Converter if its library loads, else SPIRV-Cross | Converter. If its library does not load, no Metal device | SPIRV-Cross |
| Converter only | Converter. If its library does not load, no Metal device | Converter | Converter, with a note |

The note is one line on stderr. In a build without the converter, `PRISM_METAL_SHADER_PATH=converter` prints `this build has no Metal shader converter support; using the SPIRV-Cross path`. Such a build ignores `PRISM_METAL_IR_CONVERTER`. When the Metal device is not available, PrismRT renders on the CPU and prints the reason.

## Differences between the paths

The paths differ in how the GPU code reaches its resources, how it calls materials and how it is cached.

| | SPIRV-Cross | Converter |
| --- | --- | --- |
| Kernel source | `shaders/gpu/metal_spirv` | `shaders/gpu/metal` |
| Resource binding | One argument buffer: an array of 8-byte entries. Buffers hold their GPU address; textures, samplers and the acceleration structure hold their resource ID | The converter's descriptor heaps: a resource heap of descriptor table entries for buffers, textures and the acceleration structure, and a sampler heap |
| Acceleration structure | Bound directly | Reached through the converter's acceleration structure header |
| Ray tracing | Inline ray queries in a compute kernel | Inline ray queries in a compute kernel; with callables, a ray generation kernel of the converter's ray tracing pipeline |
| Callables (scenes with many MDL programs) | The compute kernel calls each program as a visible function through a function table in the argument buffer | Each program is a callable shader, compiled to a binary function and linked into the ray generation pipeline; called through the callable shader table |
| Shader cache | MSL, keyed by the source and by SPIRV-Cross's version and options | metallib, keyed by the source |
| Compiled pipelines | Kept in Metal binary archives per GPU, macOS version, math mode and Metal validation setting (`PRISM_METAL_BINARY_ARCHIVE=0` turns them off) | Kept by Metal's own shader cache |
| Floating point | `PRISM_METAL_MATH_MODE=safe` by default, as strict as the converter's code. `relaxed` and `fast` change the image. `PRISM_METAL_FP_CONTRACT=on` allows fused multiply-add | As DXC's DXIL; the math mode and contraction settings do not apply |

Both paths compile each material set once and cache the result. See [Caches](caches.md). After a change of DXC or its flags, run `PrismRT --clear-cache shaders`.

### Known limitations

- **SPIRV-Cross path.** Metal compiles the kernel from MSL text at run time. The first render on a new GPU or macOS version compiles it again; the binary archive keeps it for later runs. The material function table takes the argument buffer entry of texture streaming, which Metal does not use.
- **Converter path.** It needs Apple's converter library on every Mac at run time, and its headers at build time. It is not in the release packages or wheels.
- **Both.** The Metal device needs Metal ray tracing (Apple silicon; in hardware from M3). Renders on Metal can differ between runs where triangles coincide exactly, as noted in [Render devices](devices.md).
