#pragma once

// Assembly of a GPU kernel from the shader sources (core/shader_text.h).

#include "core/internal_export.h"
#include "core/shader_text.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace prism::device::gpu {

using prism::shaders::EmbeddedShader;
using prism::shaders::EmbeddedShaders;
using prism::shaders::LoadShaderSource;

// Expands `#include "..."` starting at `top` (each file once) and inserts
// mdlCode at the line `//@PRISM_MDL_CODE@`. The `#define` lines mdlCode
// starts with (MdlShaderCode::code's PRISM_NESTED_DIELECTRICS,
// PRISM_VARYING_EMITTERS) go to the top of the source instead: the headers
// included before the marker (the integrator's) read them too. Includes
// resolve next to the including file, then in searchDirectories (e.g.
// "gpu/metal"), then relative to shaders/.
// Lines containing kCostProfileMarker belong to the GPU cost profile
// (shaders/gpu/vulkan/cost_profile.hlsl) and are kept only with
// `costProfile`: any other kernel is the source as it is without them.
// Lines containing kVolumeGridMarker (the include of the volume code and,
// through it, of NanoVDB's, and the Metal resources' volume buffer) are kept
// only with `volumes`.
PRISM_INTERNAL_API bool AssembleShader(std::string_view top, std::vector<std::string> const& searchDirectories,
                    std::string const& mdlCode, std::string* source, std::string* error,
                    bool costProfile = false, bool volumes = false);

inline constexpr std::string_view kCostProfileMarker = "PRISM_COST";
inline constexpr std::string_view kVolumeGridMarker = "PRISM_VOLUME_GRID";

} // namespace prism::device::gpu
