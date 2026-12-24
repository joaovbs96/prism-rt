#pragma once

// Rules of the Vulkan kernels that neither DXC nor spirv-val checks.
// NVIDIA's driver renders correctly without them, so only a look at the
// modules finds a violation.

#include "core/internal_export.h"

#include <cstddef>
#include <string>

namespace prism::device::gpu {

// What breaks a rule in a SPIR-V module (`bytes` bytes of 32-bit words), or
// an empty string:
// - every image instruction's operand (the sampled image of a sample, the
//   image of a fetch) is decorated NonUniform: the kernels index their
//   textures by material, which differs within a subgroup;
// - no OpIsNan or OpIsInf without the execution mode
//   SignedZeroInfNanPreserve: a driver may drop them
//   (shaders/integrator/finite.h);
// - no test of the bits for infinity on the result of arithmetic that may see
//   an infinite constant: a driver may assume that it sees none, and the
//   result is then undefined;
// - no 64-bit floats: some devices lack them.
PRISM_INTERNAL_API std::string SpirvRuleViolation(const void* spirv, size_t bytes);

} // namespace prism::device::gpu
