#pragma once

// Material outputs as AOVs (MaterialDesc::outputs, SessionOptions::materialAovs).
// This header is the seam between how an
// output's value is produced and everything that uses it: the session's
// pixel loop, Scene::materialOutputs, the result, EXR writing and Python only
// see MaterialOutputs. There is one implementation, MDLMaterial's host
// output programs (native CPU code evaluated at the pixel-centre hit); an
// in-integrator, GPU or antialiased evaluation can replace it behind this
// interface without changing the public API.

#include <prism/material.h>
#include <prism/scene.h>

#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct RayHit;

namespace prism {

// The defaults of material outputs, each defined here only (there are no
// public switches):
namespace material_outputs {
// 1. Outputs are declared per material (MaterialDesc::outputs): structural.
// 2. A pixel that misses, or whose material does not declare the name.
inline constexpr float kMissValue = 0.0f;
// 3. Texture lookups get zero derivatives (level-0 bilinear at the
//    pixel-centre hit): the evaluation drops any ray footprint.
inline constexpr bool kZeroDerivatives = true;
// 4. Introspection is exposed: Scene::materialOutputs (structural).
// 5. An output that failed to compile or evaluate: NaN, with a Warning
//    diagnostic (an Error, and a failed commit, under SceneOptions::strict).
inline constexpr float kFailedValue = std::numeric_limits<float>::quiet_NaN();
inline constexpr DiagnosticLevel kFailureLevel = DiagnosticLevel::Warning;
inline constexpr DiagnosticLevel kStrictFailureLevel = DiagnosticLevel::Error;
// 6. The EXR channel of a one-value output: <name>.Y.
inline constexpr std::string_view kSingleChannel = "Y";

// The EXR channel suffixes of an output of `type` with `channels` values
// (types that disagree: empty type, vector names).
std::vector<std::string> ChannelSuffixes(std::string const& type, unsigned channels);
} // namespace material_outputs

// Evaluates declared output k of a material at a hit.
class MaterialOutputs {
public:
    virtual ~MaterialOutputs() = default;
    // The declared outputs in declaration order (Scene::materialOutputs).
    virtual std::vector<MaterialOutputInfo> const& infos() const = 0;
    // Why output k is not valid (empty when it is).
    virtual std::string const& failure(size_t k) const = 0;
    // Writes infos()[k].channels values of output k at `hit` (a primary hit,
    // as SceneManager::castRayCulled returns it). Thread-safe. False, with
    // the values kFailedValue, when the output is invalid or its evaluation
    // failed.
    virtual bool evaluate(size_t k, RayHit const& hit, float* values) const = 0;
};

// The outputs of a material none of which could be compiled.
class FailedMaterialOutputs final : public MaterialOutputs {
public:
    FailedMaterialOutputs(std::vector<MaterialOutputDesc> const& outputs, std::string failure)
        : m_failure(std::move(failure))
    {
        for (MaterialOutputDesc const& output : outputs)
            m_infos.push_back({output.name, output.source.empty() ? output.name : output.source});
    }
    std::vector<MaterialOutputInfo> const& infos() const override { return m_infos; }
    std::string const& failure(size_t) const override { return m_failure; }
    bool evaluate(size_t, RayHit const&, float*) const override { return false; } // of no channels

private:
    std::vector<MaterialOutputInfo> m_infos;
    std::string m_failure;
};

inline std::vector<std::string> material_outputs::ChannelSuffixes(std::string const& type, unsigned channels)
{
    if (channels == 1) return {std::string(kSingleChannel)};
    static const char* const color[] = {"R", "G", "B"};
    static const char* const vector[] = {"X", "Y", "Z"};
    std::vector<std::string> names;
    for (unsigned c = 0; c < channels && c < 3; ++c) names.push_back(type == "color3" ? color[c] : vector[c]);
    return names;
}

} // namespace prism
