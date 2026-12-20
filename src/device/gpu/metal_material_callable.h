#pragma once

// The HLSL sources of the Metal device: the compute kernel, the raygen kernel
// of the converter's callables, the function kernel of the SPIRV-Cross path,
// and each program's callable or function. Shared with the build's shader
// check (tools/shader_check), which compiles the same sources without a Mac.
// The Metal device prepends its shader salt (`salt`, its PRISM_SHADER_SALT
// define or empty) and names the entries.

#include "core/internal_export.h"

#include "material/program/material_program.h"

#include <cstdint>
#include <string>

namespace prism::material {
struct MdlProgramCode;
}

namespace prism::device::gpu {

// `features` are the kernel's (KernelFeatureDefines): a callable compiles the
// fused lights and the reference texture filter only when they are present,
// as the raygen kernel does, so its code without them does not depend on
// theirs.
PRISM_INTERNAL_API bool MetalMaterialCallableSource(prism::material::MdlProgramCode const& program, uint32_t features,
                                                    std::string* source, std::string* error);

// The compute kernel around `mdlCode` (MdlShaderCode::code, rewritten to
// 32-bit floats here): shaders/gpu/metal for the shader converter (DXIL),
// shaders/gpu/metal_spirv for the SPIRV-Cross path (SPIR-V).
PRISM_INTERNAL_API bool MetalKernelSource(std::string const& mdlCode, prism::material::ProgramForm form,
                                          uint32_t features, bool lightAovs, bool spirvCross, std::string const& salt,
                                          std::string* source, std::string* error);

// The kernel without MDL code that calls the materials: the raygen kernel of
// the converter's callables (DXIL library), or with `functions` the compute
// kernel of the SPIRV-Cross path's material functions (SPIR-V).
PRISM_INTERNAL_API bool MetalCallingKernelSource(bool functions, bool nestedDielectrics, bool varyingEmitters,
                                                 bool lightAovs, uint32_t features, std::string const& salt,
                                                 std::string* source, std::string* error);

// One program's material function of the SPIRV-Cross path
// (shaders/gpu/metal_spirv/material_function.hlsl).
PRISM_INTERNAL_API bool MetalMaterialFunctionSource(prism::material::MdlProgramCode const& program, uint32_t features,
                                                    std::string const& salt, std::string* source, std::string* error);

} // namespace prism::device::gpu
