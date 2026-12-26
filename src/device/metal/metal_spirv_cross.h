#pragma once

// The Metal device's SPIRV-Cross shader path (PRISM_METAL_SHADER_PATH=
// spirv-cross): the kernel's SPIR-V (shaders/gpu/metal_spirv/resources.hlsl)
// translated to MSL. Descriptor set 0 becomes one argument buffer at
// [[buffer(0)]] laid out as an array of 8-byte entries
// (kSlot*, the samplers from kSlotImageBase, the volume buffer at
// SpirvVolumeSlot(), the images from SpirvImageBase()):
// buffers hold their GPU address, the acceleration structure, samplers and
// textures their MTLResourceID.

#include "core/internal_export.h"

#include <cstdint>
#include <string>
#include <vector>

namespace prism::device::metal {

// The argument buffer entry of the volume buffer (after the samplers); only the
// kernels of scenes with volumes read it.
PRISM_INTERNAL_API uint32_t SpirvVolumeSlot();

// The first argument buffer entry of the image array (after the volume buffer).
PRISM_INTERNAL_API uint32_t SpirvImageBase();

// The image array's declared size (SPIR-V's is unsized). Metal's API
// validation checks the argument buffer against the kernel's whole declared
// length, so it holds SpirvImageBase() + SpirvImageArrayBound() entries.
PRISM_INTERNAL_API uint32_t SpirvImageArrayBound();

// Whether this process's Metal devices use this path, not the Metal shader converter.
PRISM_INTERNAL_API bool UsesSpirvCrossPath();

// Translates `spirv` (a compute kernel with entry point main) to MSL 3.1.
PRISM_INTERNAL_API bool SpirvToMsl(std::vector<uint32_t> const& spirv, std::string* msl, std::string* error);

// The same for a kernel with a few buffers only (set 0): no argument buffer,
// each at the buffer index of its binding.
PRISM_INTERNAL_API bool SpirvBuffersToMsl(std::vector<uint32_t> const& spirv, uint32_t buffers, std::string* msl,
                                          std::string* error);

// The SPIRV-Cross version and options, for cache keys.
std::string SpirvToMslSignature();

// The argument buffer entry of the material functions' visible function table
// (kSlotTextureFeedback: Metal has no texture streaming, so the device never
// binds a buffer there; it checks that before writing the table).
PRISM_INTERNAL_API uint32_t MaterialFunctionTableSlot();

// The material-calling kernel's MSL (kernel.hlsl with PRISM_CALL_MATERIALS and
// PRISM_MATERIAL_FUNCTIONS): its prism_material_function stub calls the
// material functions through the visible function table instead.
PRISM_INTERNAL_API bool MaterialFunctionKernelMsl(std::string* msl, std::string* error);

// A material program's MSL (gpu/metal_spirv/material_function.hlsl): the
// compute entry removed and prism_material_entry wrapped in the visible
// function `entry`, of the table's type:
//   [[visible]] void entry(thread MaterialCall&, constant spvDescriptorSetBuffer0&)
PRISM_INTERNAL_API bool MaterialFunctionMsl(std::string const& entry, std::string* msl, std::string* error);

// Empty when every argument the visible function's call of
// prism_material_entry passes (the argument buffer's entries, its private
// locals) is in the address space of its parameter; Metal binds no reference
// across address spaces. Otherwise the first mismatch.
PRISM_INTERNAL_API std::string MaterialEntryAddressSpaceMismatch(std::string const& functionMsl);

// The text of `name`'s struct declaration in `msl` ("struct name\n{...};"), or
// empty: the kernel's and the functions' MaterialCall must be the same.
PRISM_INTERNAL_API std::string MslStruct(std::string const& msl, std::string const& name);

// Empty when a material function's MSL can be called from the kernel's: the
// same MaterialCall, and the same argument buffer layout as far as either
// reads it. Otherwise the first difference.
PRISM_INTERNAL_API std::string MaterialFunctionAbiMismatch(std::string const& kernelMsl,
                                                           std::string const& functionMsl);

} // namespace prism::device::metal
