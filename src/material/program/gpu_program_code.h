#pragma once

// GPU code of scene materials as plain data: a program translated alone
// (MdlProgramCode) and the code and data of a scene's material set
// (MdlShaderCode). Producers fill it, devices consume it; free of MDL SDK
// and graphics API headers. Every distinct compiled MDL class of a set is
// one program; materials keep the argument blocks of their native (CPU)
// programs, whose layout the HLSL backend shares, so only resource indices
// are rewritten into the set's texture index space.

#include "core/internal_export.h"
#include "material/program/material_program.h"
#include "texture/texture_service.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace prism::material {

// The error of a material record (MdlMaterialRecord, ProgramSetMaterial)
// whose MDL material failed itself: invalid on every device, the CPU's
// too, unlike the other record errors, which only the GPU devices have.
inline constexpr char kInvalidMdlMaterialError[] = "invalid MDL material";

// One entry of the GPU texture index space used by generated MDL code.
// Index 0 is the invalid texture.
struct MdlTexture {
    enum class Kind { Invalid, Image, BsdfData };
    Kind kind = Kind::Invalid;
    // Image: UDIM tile (u, v) -> prepared image; one (0, 0) tile when untiled.
    bool tiled = false;
    std::vector<std::pair<std::pair<int, int>,
                          std::shared_ptr<const prism::TextureResource>>> tiles;
    // BsdfData: a width x height x depth table of `components` floats.
    std::shared_ptr<const void> owner;
    const float* values = nullptr;
    size_t width = 0, height = 0, depth = 0, components = 0;
};

// Per-material placement in the shared buffers.
struct MdlMaterialRecord {
    bool valid = false;
    uint32_t program = 0;          // dispatch index
    uint32_t argBlockOffset = 0;   // bytes into argumentBlocks
    // Per-program layout only (zero otherwise): the program's read-only data
    // (bytes into roData), and the 32-bit words of roData where the
    // material's texture table and its program's string table start.
    uint32_t roDataOffset = 0;
    uint32_t textureTable = 0;
    uint32_t stringTable = 0;
    std::optional<float> constantCutout;
    bool reflectionOnly = false;
    bool refractionOnly = false;   // kMaterialRefractionOnly
    bool setsNormals = false;      // kMaterialSetsNormals
    bool dispersive = false;       // Material::dispersive: the program reads the path's wavelength
    bool thinWall = false;         // Material::thinTransmissive (kMaterialThinWall)
    bool mayMatchIndex = false;    // Material::mayMatchIndex (kMaterialMayMatchIndex)
    float smoothGlassIor = 0.0f;   // Material::smoothGlassIor (kMaterialSmoothGlass)
    bool diffuseEmission = false;  // Material::diffuseEmission (kMaterialDiffuseEmission)
    bool smoothLobes = false;      // Material::smoothLobes (kMaterialSmoothLobes)
    float smoothRefractionIor = 0.0f; // Material::smoothRefractionIor
    float smoothRefractionDispersion = 0.0f; // Material::smoothRefractionDispersion
    std::string error;
};

// One MDL program translated alone with the HLSL backend: code that does not
// depend on the other programs of a scene, so its callable shader can compile
// as soon as the program's class is compiled. Its resources are local (texture
// indices, read-only data offsets and string ids start at its own zero); a
// scene places them with per-material tables (MdlShaderCode::perProgram).
struct MdlProgramCode {
    bool success = false;
    std::string error;
    // The target code (entry functions prism_p_<entry>), the prism_mdl_*
    // dispatch reaching only them and the scene data functions of its string
    // ids: what the program's callable shader inserts for its MDL code.
    std::string code;
    size_t targetCodeBytes = 0;    // the target code alone, at the start of `code`
    std::string digest;            // equal digests: interchangeable programs
    std::vector<char> roData;
    std::vector<std::string> stringConstants; // [0] unused
    // The textures of the target code, in its index order (index i + 1).
    struct Texture {
        bool image = true;         // a 2D image (database name) or a BSDF data table
        std::string name;
        std::shared_ptr<const std::vector<float>> values;
        size_t width = 0, height = 0, depth = 0, components = 0;
    };
    std::vector<Texture> textures;
    double translateSeconds = 0.0;
    bool fromDisk = false;          // read from the persistent cache (gpu-programs)
    std::string classKey;           // the class it was translated from (mdl::CompiledProgram::class_key)
    // Its scattering coefficient is not the constant zero (a medium it
    // bounds may scatter).
    bool mediumScattering = true;
    // The texture coordinate sets the program reads (1 .. kMaxTextureSpaces):
    // an MDL class's (TextureSpacesOfClassKey; its num_texture_spaces). Its
    // callable fills sets 1 .. textureSpaces - 1.
    uint32_t textureSpaces = 1;
    // How a device compiles code: HLSL through DXC.
    prism::material::ProgramForm form = prism::material::ProgramForm::HlslSource;
};

struct MdlShaderCode {
    bool success = false;
    std::string error;
    // The per-program layout (GenerateProgramShaderCode): every program has
    // its own code (`programs`), and materials reach their resources through
    // tables in roData; `code`, `targetCode` and `programDispatch` are empty.
    bool perProgram = false;
    std::vector<std::shared_ptr<const MdlProgramCode>> programs;
    // Some material's emission varies (MDLMaterial::variesEmission): light
    // samples evaluate it, so the kernel or raygen shader is compiled with
    // PRISM_VARYING_EMITTERS (`code` starts with that define).
    bool varyingEmitters = false;
    // Some material may bound an interior (MDLMaterial::mayEnterInterior):
    // the kernel or raygen shader keeps the nested-dielectric stack; without
    // one it is compiled with PRISM_NESTED_DIELECTRICS 0 (`code` starts with
    // that define), the single medium of before.
    bool nestedDielectrics = false;
    // Some program has a volume coefficient (absorption or scattering), so
    // paths may travel in a medium: the kernel or raygen shader keeps the
    // random walk (kernel feature PRISM_FEATURE_MEDIA). Without one every
    // medium the materials return is empty.
    bool media = false;
    // Some program's scattering coefficient is not the constant zero: random
    // walks may scatter (kernel feature PRISM_FEATURE_MEDIUM_SCATTERING).
    // Without one, media only absorb.
    bool mediumScattering = false;
    // Some program's volume has a phase function of two lobes (kernel feature
    // PRISM_FEATURE_PHASE_LOBES; GeneratesPhaseLobes).
    bool phaseLobes = false;
    // The most texture coordinate sets a program reads (kernel feature
    // PRISM_FEATURE_TEXTURE_SPACES).
    uint32_t textureSpaces = 1;
    // The kernel features (kernel_features.h) the device compiles the
    // kernel or raygen shader with: a device's variant of the scene's code,
    // as lightAovs. kAllKernelFeatures leaves the source as it was.
    static constexpr uint64_t kAllFeatures = 0xffffffffull & ~(7ull << 26); // kAllKernelFeatures: all but volumes and cubic curves
    uint64_t kernelFeatures = kAllFeatures;
    // The kernel or raygen shader also gathers the light AOVs
    // (PRISM_LIGHT_AOVS, defined before the integrator): a device's variant
    // of the scene's code, built when a render asks for them.
    bool lightAovs = false;
    // Generated target code followed by the prism_mdl_* dispatch functions.
    std::string code;
    // The same code for one program at a time (callable shaders): the target
    // code without dispatch (targetCode), then programDispatch[p], whose
    // prism_mdl_* functions only reach program p, then sceneData. A compiler
    // that emits only reachable functions translates just that program.
    std::string targetCode;
    std::vector<std::string> programDispatch;
    std::string sceneData;
    std::vector<char> roData;
    std::vector<char> argumentBlocks;
    std::vector<MdlTexture> textures;
    std::vector<MdlMaterialRecord> materials; // parallel to the input
    uint32_t programCount = 0;
    int textureResults = 0;
    // String constants of the link unit (scene data names are their indices).
    std::vector<std::string> stringConstants;
    double translateSeconds = 0.0;
    // How the compute kernel of code compiles: HLSL through DXC; HlslPrograms
    // for the programs translated alone in one kernel (CachedProgramKernelCode).
    prism::material::ProgramForm form = prism::material::ProgramForm::HlslSource;
    // A kernel of programs translated alone: their per-program layout, which
    // the callables a kernel falls back to are built from.
    std::shared_ptr<const MdlShaderCode> programSet;
};

// Whether a program translated alone has a volume coefficient (a scene of it
// has MdlShaderCode::media), and whether it samples images (2D textures).
PRISM_INTERNAL_API bool ProgramUsesMedium(MdlProgramCode const& program);
// Whether generated code has the function `name` ("name(") with a body other
// than `return float3(0.0f, 0.0f, 0.0f);` (also true when it is declared or
// called without its definition, false when absent).
PRISM_INTERNAL_API bool GeneratedFunctionNonZero(std::string_view code, std::string_view name);
// Whether generated code has a phase function of two lobes (MdlShaderCode::phaseLobes).
PRISM_INTERNAL_API bool GeneratesPhaseLobes(std::string_view code);
// Whether it has a medium that may scatter (MdlShaderCode::mediumScattering).
PRISM_INTERNAL_API bool ProgramUsesScattering(MdlProgramCode const& program);
PRISM_INTERNAL_API bool ProgramUsesImages(MdlProgramCode const& program);

// Number of texture results cached by generated init functions. It only
// trades registers for recomputation; results do not depend on it.
constexpr int kGpuTextureResults = 16;

} // namespace prism::material
