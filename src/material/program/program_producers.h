#pragma once

// What devices ask the material producers about a scene's materials. Devices
// see materials as Material pointers and their programs as the plain types of
// gpu_program_code.h; the definitions live with the producers
// (material/mdl/gpu/, material/gpu_programs.cpp), which
// may use the MDL SDK.

#include "core/internal_export.h"
#include "material/program/gpu_program_code.h"
#include "material/program/planner.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Material;

namespace prism::material {

// Whether a material is shaded by a compiled program (MDL), and whether that
// program is usable.
enum class ProgramMaterial : uint8_t { None, Invalid, Valid };
PRISM_INTERNAL_API ProgramMaterial ProgramMaterialOf(Material const* material);
// A program material's constant cutout opacity, if it has one.
PRISM_INTERNAL_API std::optional<float> ProgramConstantCutout(Material const* material);
// A valid program material's binding (immutable: equal bindings give equal
// code and data), null otherwise. Holding it keeps its address unique.
PRISM_INTERNAL_API std::shared_ptr<const void> ProgramBindingOf(Material const* material);
// Runs `hook` before the MDL SDK unloads: caches that hold bindings empty there.
PRISM_INTERNAL_API void AddProgramShutdownHook(std::function<void()> hook);

// The code of each material's program alone (null for materials without a
// usable program), translating the programs no early translation produced, in
// parallel.
PRISM_INTERNAL_API std::vector<std::shared_ptr<const MdlProgramCode>> ProgramCodes(
    std::vector<Material const*> const& materials);

// The link unit of the materials: every distinct program translated together,
// with a dispatch on the program index.
PRISM_INTERNAL_API MdlShaderCode GenerateMdlShaderCode(std::vector<Material const*> const& materials);

// Inputs of the per-program layout a device assembles: what a material's
// program record needs, its program's prepared images and its argument block.
struct ProgramSetMaterial {
    std::string error;            // not empty: the material has no usable program
    void const* owner = nullptr;  // the producer context; one per material set
    std::optional<float> constantCutout;
    bool reflectionOnly = false;
    bool refractionOnly = false;  // the program's BSDF transmits by refraction alone (kMaterialRefractionOnly)
    bool setsNormals = false;     // the program's BSDFs take a normal of their own (kMaterialSetsNormals)
    bool dispersive = false;      // Material::dispersive
    bool thinWall = false;        // Material::thinTransmissive
    bool mayMatchIndex = false;   // Material::mayMatchIndex
    float smoothGlassIor = 0.0f;  // Material::smoothGlassIor
    bool diffuseEmission = false; // Material::diffuseEmission
    bool smoothLobes = false;     // Material::smoothLobes
    float smoothRefractionIor = 0.0f; // Material::smoothRefractionIor
    float smoothRefractionDispersion = 0.0f; // Material::smoothRefractionDispersion
    bool variesEmission = false;
    bool mayEnterInterior = false;
};
PRISM_INTERNAL_API ProgramSetMaterial ProgramSetMaterialOf(Material const* material);

// A prepared texture and its identity: equal keys are one texture (an empty
// key, no texture).
struct ProgramTextureRef {
    std::vector<const void*> key;
    MdlTexture texture;
};
struct ProgramImage {
    bool resolved = false;
    ProgramTextureRef ref;
    std::string error;
};
// The images (MdlProgramCode::Texture::image) of each program, by database
// name, in texture order; other textures are left unresolved. False when a
// program read from disk names an image this process lacks: its class is
// translated anew by the next ProgramCodes.
PRISM_INTERNAL_API bool ResolveProgramImages(void const* owner,
                                             std::vector<std::shared_ptr<const MdlProgramCode>> const& programs,
                                             std::vector<std::vector<ProgramImage>>* images);

// One resource index of an argument block, in block order: `usable` for a
// texture the material's runtime prepared (`ref`; repeats of an index carry
// the same ref).
struct ArgumentResource {
    uint32_t offset = 0;
    uint32_t index = 0;
    bool usable = false;
    ProgramTextureRef ref;
};
struct ProgramArguments {
    std::vector<char> bytes;      // empty: no argument block
    std::vector<ArgumentResource> resources;
};
PRISM_INTERNAL_API ProgramArguments ProgramArgumentsOf(Material const* material);

} // namespace prism::material
