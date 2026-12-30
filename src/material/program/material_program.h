#pragma once

// What a GPU device consumes of a material: an immutable program (its code,
// traits, resources and argument layout) and a per-material binding. Free of
// MDL, MaterialX and graphics API headers, so devices and planners share it.

#include "core/internal_export.h"
#include "material/program/argument_layout.h"

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace prism::material {

// The program backends a device compiles (DeviceMaterialCaps::backends).
enum class Backend : uint8_t { Mdl };
// How the device compiles the program: HLSL text through DXC. HlslPrograms
// (a compute kernel's code only, never a program's): HLSL of programs
// translated alone, each keeping its own resources through the material's
// tables (PRISM_MDL_PROGRAM_TABLES).
enum class ProgramForm : uint8_t { HlslSource = 0, HlslPrograms = 2 };

using MaterialId = uint32_t;

// Value-free identity: equal keys are interchangeable programs (template
// instances share one).
struct ProgramKey {
    std::array<uint64_t, 2> digest{};
    auto operator<=>(ProgramKey const&) const = default;
};
// The key of a program identified by a digest text (equal texts, equal keys).
PRISM_INTERNAL_API ProgramKey ProgramKeyOf(std::string_view text);

// What layout choice, kernel features and raygen prediction need, known
// before the program's code exists.
struct ProgramTraits {
    bool medium = false, mediumScattering = false, images = false;
    bool varyingEmission = false, backfaceEmission = false, cutout = false;
    bool mayEnterInterior = false, reflectionOnly = false;
    uint32_t textureSpaces = 1;           // texture coordinate sets read (1 .. kMaxTextureSpaces)
    uint64_t kernelFeatures = 0;          // kernel_features.h bits the program needs
    size_t kernelBytesEstimate = 0;       // its contribution to a compute kernel
};

// A width x height x depth table of `components` floats (BSDF data).
struct BsdfTable {
    std::shared_ptr<const std::vector<float>> values;
    size_t width = 0, height = 0, depth = 0, components = 0;
};

// Local index spaces (texture i is slot i + 1, read-only data and string ids
// start at zero); a device places them per program set.
struct ProgramResources {
    struct Texture {
        bool image = true;                    // a 2D image by database name, else `table`
        std::string name;
        std::shared_ptr<const BsdfTable> table;
    };
    std::vector<Texture> textures;
    std::vector<std::byte> roData;
    std::vector<std::string> stringConstants; // [0] unused
};

struct HlslPayload {
    std::string code;
    size_t targetCodeBytes = 0;               // the target code alone, at the start of `code`
};

struct MaterialProgram {
    ProgramKey key;
    Backend backend = Backend::Mdl;
    ProgramForm form = ProgramForm::HlslSource;
    ProgramTraits traits;
    HlslPayload payload;
    ProgramResources resources;
    std::shared_ptr<const ArgumentLayout> arguments;  // null: the class has no arguments
    std::string classKey;                     // the MDL class (templates group by it)
    bool fromDisk = false;
};

// What the producer offers for one material. The MDL program is made on demand.
struct MaterialCandidates {
    MaterialId material = 0;
    std::function<std::shared_ptr<const MaterialProgram>()> mdl;
};

// The data one material's program reads; its layout is the program's `arguments`.
struct MaterialBinding {
    std::shared_ptr<const std::vector<std::byte>> argumentBlock;
    std::optional<float> constantCutout;
};

} // namespace prism::material
