#pragma once

// The shader pack of an install (src/device/gpu/shader_pack.h), for the package checks.

#include "core/internal_export.h"

#include <string>

namespace prism {

// device::gpu::ShaderPackStatus of the pack this process uses; empty in a build without the Vulkan
// device. Opens no device.
PRISM_INTERNAL_API std::string ShaderPackStatus();

} // namespace prism
