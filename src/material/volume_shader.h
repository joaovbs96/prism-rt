#pragma once

// A MaterialX volume material (volumematerial over volume) compiled through
// MDL and evaluated on the host as a function of one volume field:
// absorption, scattering, anisotropy and emission. The scene bakes it into
// the coefficients or tables the integrator reads (scene/volume_material.h).

#include "core/internal_export.h"

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace prism { struct MaterialSettings; }
namespace mdl { class Context; }

namespace prism::material {

class PRISM_INTERNAL_API VolumeShader {
public:
    struct Coefficients {
        // Per metre in auto media units, per scene unit otherwise.
        std::array<float, 3> sigmaA{}, sigmaS{};
        float g = 0.0f;
    };

    // Whether `document` (MaterialX XML text) selects a volume material: the
    // material `name`, or its first one.
    static bool IsVolumeMaterial(std::string const& document, std::string const& name);
    // Whether the document at `path` does (false when it cannot be read).
    static bool IsVolumeMaterialFile(std::string const& path, std::string const& name);

    // Compiles the volume material `name` (empty: the first) of the document
    // at `path`. Throws std::runtime_error when it does not compile.
    static std::shared_ptr<const VolumeShader> Compile(std::string const& path, std::string const& name,
                                                       mdl::Context& context, std::string const& librariesPath,
                                                       std::string const& mdlPath, MaterialSettings const& settings,
                                                       std::string const& label);
    ~VolumeShader();

    // The field the extinction (absorption, scattering, anisotropy) and the
    // emission read; empty: none, they are constant.
    std::string const& extinctionField() const { return m_extinctionField; }
    std::string const& emissionField() const { return m_emissionField; }
    // Why a part cannot be rendered (empty: it can).
    std::string const& extinctionProblem() const { return m_extinctionProblem; }
    std::string const& emissionProblem() const { return m_emissionProblem; }
    // What renders otherwise than authored, one line each.
    std::vector<std::string> const& notes() const { return m_notes; }

    // The coefficients where the field has `value` (null: the volume has no
    // such field, the material's fallback applies). Negative and non-finite
    // results are 0.
    Coefficients extinction(float const* value) const;
    // The emitted radiance per distance (per metre as the coefficients).
    std::array<float, 3> emission(float const* value) const;

private:
    struct Impl;
    VolumeShader();
    std::unique_ptr<Impl> m_impl;
    std::string m_extinctionField, m_emissionField, m_extinctionProblem, m_emissionProblem;
    std::vector<std::string> m_notes;
};

} // namespace prism::material
