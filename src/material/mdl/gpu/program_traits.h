#pragma once

// What the HLSL translation of a compiled MDL class generates: the entry
// points, the class traits that drop constant ones, and the helpers over
// argument blocks the GPU producers share.

#include "material/mdl/backend_compiler.h"

#include <mi/mdl_sdk.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace prism::material::mdl_gpu {

// Entry points generated for every program, as in the native backend.
struct EntryPoint { const char* path; const char* name; };
inline constexpr EntryPoint kEntryPoints[] = {
    {"init", "init"},
    {"surface.scattering", "bsdf"},
    {"surface.emission.emission", "edf"},
    {"surface.emission.intensity", "emission_intensity"},
    {"geometry.cutout_opacity", "cutout"},
    {"thin_walled", "thin_walled"},
    {"backface.scattering", "backface_bsdf"},
    {"backface.emission.emission", "backface_edf"},
    {"backface.emission.intensity", "backface_emission_intensity"},
    {"volume.absorption_coefficient", "volume_absorption"},
    {"volume.scattering_coefficient", "volume_scattering"},
    {"volume.scattering.directional_bias", "volume_anisotropy"},
    {"ior", "ior"},
    // The second component of the phase function and the weights of both
    // (mdl::PhaseFunction gives the paths).
    {"volume.scattering", "phase_second"},
    {"volume.scattering", "phase_weight00"},
    {"volume.scattering", "phase_weight01"},
    {"volume.scattering", "phase_weight10"},
    {"volume.scattering", "phase_weight11"},
    // The hair BSDF (curve hits), when it is not the empty hair_bsdf().
    {"hair", "hair"},
};
inline constexpr size_t kEntryPointCount = std::size(kEntryPoints);
enum EntryIndex {
    E_INIT, E_BSDF, E_EDF, E_INTENSITY, E_CUTOUT, E_THIN_WALLED,
    E_BACK_BSDF, E_BACK_EDF, E_BACK_INTENSITY,
    E_VOLUME_ABSORPTION, E_VOLUME_SCATTERING, E_VOLUME_ANISOTROPY, E_IOR,
    E_PHASE_SECOND, E_PHASE_WEIGHT00, E_PHASE_WEIGHT01, E_PHASE_WEIGHT10, E_PHASE_WEIGHT11,
    E_HAIR
};

// Why a GPU program cannot read a texture of `shape` named `name`. The GPU
// devices read 2D textures (and the SDK's BSDF data tables) only: a material
// with a texture_3d (volume coefficients from a 3D grid, say), a
// texture_cube or a texture_ptex fails to translate. The prefix marks a
// capability failure of the class (mdl::detail::IsProgramCapabilityFailure).
inline std::string UnsupportedTextureShape(mi::neuraylib::ITarget_code::Texture_shape shape, const char* name)
{
    using T = mi::neuraylib::ITarget_code;
    const char* type = shape == T::Texture_shape_3d     ? "texture_3d"
                     : shape == T::Texture_shape_cube   ? "texture_cube"
                     : shape == T::Texture_shape_ptex   ? "texture_ptex"
                                                        : "texture";
    std::string message = "unsupported texture shape " + std::to_string(int(shape)) + ": the material reads a " +
                          type;
    if (name && *name) message += std::string(" (") + name + ")";
    message += ", and the GPU devices read 2D textures only";
    if (shape == T::Texture_shape_3d) message += " (3D textures, such as volume coefficients from a grid, are not supported)";
    return message;
}

// What a compiled class can be specialized on: entry points whose
// expression is constant need no generated code at all.
struct ProgramTraits {
    bool cutoutConstant = false;     // materials carry the constant opacity
    int thinWalled = -1;             // -1: varying, else the constant value
    bool emissionZero = false;
    bool backfaceEmissionZero = false;
    bool volumeZero = false;          // no medium behind the surface
    bool scatteringZero = false;      // the medium only absorbs
    std::string anisotropyPath;       // the phase function's anisotropy (mdl::DirectionalBiasPath; empty: none)
    mdl::PhaseFunction phase;         // the components and weights of the phase function
    // backface.scattering is surface.scattering (a thin wall with the same
    // shader on both sides, DocumentLoader's thin-walled repair): its
    // backface uses the surface's function instead of a second copy.
    bool backfaceScatteringIsSurface = false;
    bool hair = false;                // a hair BSDF other than hair_bsdf()
};

ProgramTraits TraitsOf(mi::neuraylib::ICompiled_material const* material);
// Entry points a program needs, given its traits.
bool NeedsEntry(ProgramTraits const& t, size_t entry);
// The material path an entry point compiles.
const char* EntryPath(ProgramTraits const& t, size_t entry);
std::string ProgramFunction(uint32_t program, EntryIndex entry);
// The entry functions of a program translated alone (MdlProgramCode).
std::string SingleProgramFunction(EntryIndex entry);

// The error messages of an execution context, joined.
std::string MessagesOf(mi::neuraylib::IMdl_execution_context* context);

// Applies `remap` to every resource index stored in an argument block.
template <class Remap>
void RemapResources(mi::neuraylib::ITarget_value_layout const* layout,
                    mi::neuraylib::Target_value_layout_state state,
                    char* block, size_t size, Remap const& remap)
{
    mi::neuraylib::IValue::Kind kind;
    mi::Size elementSize = 0;
    const mi::Size offset = layout->get_layout(kind, elementSize, state);
    using K = mi::neuraylib::IValue;
    if (kind == K::VK_TEXTURE || kind == K::VK_LIGHT_PROFILE ||
        kind == K::VK_BSDF_MEASUREMENT) {
        if (offset + sizeof(uint32_t) > size) return;
        uint32_t index = 0;
        std::memcpy(&index, block + offset, sizeof(index));
        index = remap(kind, index);
        std::memcpy(block + offset, &index, sizeof(index));
        return;
    }
    const mi::Size count = layout->get_num_elements(state);
    for (mi::Size i = 0; i < count; ++i)
        RemapResources(layout, layout->get_nested_state(i, state), block, size, remap);
}

// Calls visit(kind, offset) for every resource index stored in an argument
// block, in the order RemapResources visits them.
template <class Visit>
void ForEachResource(mi::neuraylib::ITarget_value_layout const* layout,
                     mi::neuraylib::Target_value_layout_state state, size_t size, Visit const& visit)
{
    mi::neuraylib::IValue::Kind kind;
    mi::Size elementSize = 0;
    const mi::Size offset = layout->get_layout(kind, elementSize, state);
    using K = mi::neuraylib::IValue;
    if (kind == K::VK_TEXTURE || kind == K::VK_LIGHT_PROFILE ||
        kind == K::VK_BSDF_MEASUREMENT) {
        if (offset + sizeof(uint32_t) > size) return;
        visit(kind, size_t(offset));
        return;
    }
    const mi::Size count = layout->get_num_elements(state);
    for (mi::Size i = 0; i < count; ++i)
        ForEachResource(layout, layout->get_nested_state(i, state), size, visit);
}

} // namespace prism::material::mdl_gpu
