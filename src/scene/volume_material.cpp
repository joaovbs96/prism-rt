#include "scene/volume_material.h"

#include "material/volume_shader.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

namespace prism::volume {

namespace {

constexpr uint32_t kIntervals = 4096u;
// The largest spread of an anisotropy that counts as constant.
constexpr float kAnisotropySpread = 1e-3f;

using Node = std::array<float, 6>;

float Largest(Node const& n) { return std::max({n[0] + n[3], n[1] + n[4], n[2] + n[5]}); }

// The largest field value a lookup in the grid returns.
float FieldMaximum(Grid const& grid)
{
    return grid.majorant.empty() ? 0.0f : *std::max_element(grid.majorant.begin(), grid.majorant.end());
}

// The coefficients `at` (a field value) over the grid: proportional to the
// field where they are, else a table. False: they are 0 everywhere.
bool Tabulate(Placed& placed, std::shared_ptr<const Grid> const& grid, bool constant, float unit,
              std::function<Node(float)> const& at)
{
    placed.grid = grid;
    const float maximum = FieldMaximum(*grid);
    const uint32_t intervals = constant || !(maximum > 0.0f) ? 1u : kIntervals;
    const float scale = maximum > 0.0f ? float(intervals) / maximum : 1.0f;
    auto table = std::make_shared<CoefficientTable>();
    table->intervals = intervals;
    table->scale = scale;
    std::vector<float> bound;  // the largest extinction up to each node
    float largest = 0.0f;
    for (uint32_t i = 0; i <= intervals; ++i) {
        Node node = at(float(i) / scale);
        for (float& c : node) c *= unit;
        largest = std::max(largest, Largest(node));
        bound.push_back(largest);
        table->values.insert(table->values.end(), node.begin(), node.end());
    }
    if (!(largest > 0.0f)) return false;
    if (!constant && maximum > 0.0f) {
        Node slope = at(1.0f);
        for (float& c : slope) c *= unit;
        bool proportional = true;
        for (uint32_t i = 0; proportional && i <= intervals; ++i)
            for (size_t c = 0; c < 6; ++c)
                if (std::abs(table->values[i * 6 + c] - slope[c] * (float(i) / scale)) > 1e-6f * largest)
                    proportional = false;
        if (proportional) {
            placed.sigmaA = {slope[0], slope[1], slope[2]};
            placed.sigmaS = {slope[3], slope[4], slope[5]};
            return true;
        }
    }
    // Above the interpolation's rounding.
    constexpr float kPad = 1.0f + 4e-6f;
    table->majorant.reserve(grid->majorant.size());
    for (const float field : grid->majorant) {
        const uint32_t node =
            field > 0.0f ? std::min(uint32_t(std::min(field * scale * kPad, float(intervals))) + 1u, intervals) : 0u;
        table->majorant.push_back(bound[node] * kPad);
    }
    placed.table = std::move(table);
    return true;
}

} // namespace

MaterialVolumes ApplyMaterial(material::VolumeShader const& shader, MaterialFields const& fields, float unit)
{
    MaterialVolumes result;
    result.notes = shader.notes();
    // The grid a part of the material reads, and whether it varies with it.
    auto gridOf = [&](std::string const& field, char const* part, bool& constant) {
        constant = field.empty();
        if (constant) return fields.domain;
        std::shared_ptr<const Grid> grid = fields.find(field);
        if (grid) return grid;
        constant = true;
        result.notes.push_back(std::string("its ") + part + " reads field '" + field +
                               "', which the volume does not have; the material's fallback value is used");
        return fields.domain;
    };
    if (!shader.extinctionProblem().empty()) {
        result.notes.push_back(shader.extinctionProblem() + "; the default volume renders");
        return result;
    }

    bool constant = false;
    std::shared_ptr<const Grid> grid = gridOf(shader.extinctionField(), "extinction", constant);
    if (grid && grid->activeVoxels > 0) {
        const bool missing = constant;
        float low = std::numeric_limits<float>::max(), high = std::numeric_limits<float>::lowest();
        Placed placed;
        const bool present = Tabulate(placed, grid, constant, unit, [&](float value) {
            const material::VolumeShader::Coefficients c = shader.extinction(missing ? nullptr : &value);
            if (std::max({c.sigmaS[0], c.sigmaS[1], c.sigmaS[2]}) > 0.0f) {
                low = std::min(low, c.g);
                high = std::max(high, c.g);
            }
            return Node{c.sigmaA[0], c.sigmaA[1], c.sigmaA[2], c.sigmaS[0], c.sigmaS[1], c.sigmaS[2]};
        });
        if (high - low > kAnisotropySpread) {
            result.notes.push_back("its anisotropy changes with field '" + shader.extinctionField() +
                                   "'; the default volume renders");
            return result;
        }
        placed.g = low <= high ? low : 0.0f;
        if (present) result.placed.push_back(std::move(placed));
    }
    result.supported = true;

    if (!shader.emissionProblem().empty()) {
        result.notes.push_back(shader.emissionProblem() + "; it does not emit");
        return result;
    }
    const float zero = 0.0f;
    grid = gridOf(shader.emissionField(), "emission", constant);
    if (grid && grid->activeVoxels > 0) {
        const bool missing = constant;
        Placed placed;
        placed.emission = true;
        const bool present = Tabulate(placed, grid, constant, unit, [&](float value) {
            const std::array<float, 3> e = shader.emission(missing ? nullptr : &value);
            return Node{e[0], e[1], e[2], 0.0f, 0.0f, 0.0f};
        });
        if (present) {
            const std::array<float, 3> outside = shader.emission(&zero);
            if (!missing && std::max({outside[0], outside[1], outside[2]}) > 0.0f)
                result.notes.push_back("it emits where field '" + shader.emissionField() +
                                       "' is 0, so the field's whole box glows (scale the emission by the field)");
            result.placed.push_back(std::move(placed));
        }
    }
    return result;
}

} // namespace prism::volume
