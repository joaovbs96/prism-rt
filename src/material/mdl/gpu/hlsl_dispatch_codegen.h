#pragma once

// HLSL the GPU producers generate around the MDL SDK's target code: backend
// options, the prism_mdl_* dispatch functions and the scene data helpers,
// and the structural key that merges programs equal up to names.

#include "material/mdl/gpu/program_traits.h"

#include <array>
#include <string>
#include <vector>

namespace prism::material::mdl_gpu {

// `textureSpaces`: the texture coordinate sets the class reads
// (num_texture_spaces). With 1, the backend reads set 0 alone and indexes no
// set array by a runtime value.
// `setsNormals`: a program sets a normal (mdl::SetsNormals), which mdl_adapt_normal adapts.
// `hair`: a program has a hair BSDF, whose loops prism_mdl_isfinite guards.
void ConfigureHlslBackend(mi::neuraylib::IMdl_backend* backend, int textureSpaces, bool setsNormals, bool hair);

// The backend options set over ConfigureHlslBackend's (PRISM_MDL_HLSL_OPTIONS,
// "name=value;..."), empty without any: they change the generated code, so
// the keys of stored translations carry them.
std::string const& HlslBackendOptionOverrides();

// Scene data ids (string constants of the link unit) naming the texture
// coordinates and the camera position, and the path's wavelength of
// dispersive code (mdl_runtime.hlsl).
std::string GenerateSceneData(mi::neuraylib::ITarget_code const* code);

// The prism_mdl_* dispatch functions (hlsl_dispatch_codegen.cpp).
std::string GenerateDispatch(std::vector<std::array<bool, kEntryPointCount>> const& present,
                             std::vector<ProgramTraits> const& traits, std::vector<bool> const& emitters,
                             bool single = false, std::vector<bool> const& thinWalls = {});

// The code of one program translated alone, as a key: equal keys, programs
// that can share one program in a link unit (hlsl_dispatch_codegen.cpp).
std::string StructuralKey(mi::neuraylib::IMdl_backend* backend, mi::neuraylib::ITransaction* transaction,
                          mi::neuraylib::IMdl_execution_context* context,
                          mi::neuraylib::ICompiled_material const* compiled, ProgramTraits const& traits);

} // namespace prism::material::mdl_gpu
