#pragma once

// Volume grids: density grids read with OpenVDB (.vdb files) or made from
// dense arrays, held as NanoVDB float grids (the bytes the integrator reads
// through PNanoVDB, shaders/integrator/volume_grid.h) with a majorant grid
// for delta and ratio tracking (shaders/integrator/volumes.h), and the
// committed scene's placed volumes (VolumeSet).

#include "core/internal_export.h"

#include <prism/math/matrix4d.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace prism::volume {

// Whether this build reads volume grids (PRISM_ENABLE_OPENVDB).
PRISM_INTERNAL_API bool Supported();

// One density grid.
struct Grid {
    // The NanoVDB float grid, as 32-bit words. Its background is 0: values
    // outside the active voxels read as no density.
    std::vector<uint32_t> words;
    // Index space to the grid's own space (row vectors, as Matrix4d).
    Matrix4d indexToObject;
    // The index-space box outside which every trilinear lookup is 0: the
    // active voxels' bounds grown by one voxel.
    std::array<float, 3> boxMin{}, boxMax{};
    // The majorant grid over the box: cells per axis (x fastest), their size
    // (index units) and per cell the largest density a trilinear lookup in
    // it returns (negative values read as 0).
    std::array<uint32_t, 3> cells{1u, 1u, 1u};
    std::array<float, 3> cellSize{1.0f, 1.0f, 1.0f};
    std::vector<float> majorant;
    uint64_t activeVoxels = 0;
    // Active values that were NaN or infinite (read as 0).
    uint64_t nonFiniteValues = 0;
};

// The warning for a grid with non-finite values (`file`: its file, if any).
PRISM_INTERNAL_API std::string NonFiniteNote(Grid const& grid, std::string const& file);

// The density grid of an OpenVDB file as a float grid: by name, else the
// `index`th grid (-1: the first float, double or half grid that is not a
// level set). A grid in use is shared while its file stays the same. Files
// that cannot be read, level sets and other value types throw
// std::runtime_error naming the file and grid.
PRISM_INTERNAL_API std::shared_ptr<const Grid> LoadGrid(std::string const& path, std::string const& name, int index);

// A dense grid: dims[0] * dims[1] * dims[2] values, x fastest; voxel (i, j, k)
// is index (i, j, k). Zero voxels stay inactive.
PRISM_INTERNAL_API std::shared_ptr<const Grid> DenseGrid(std::array<int, 3> const& dims, float const* values,
                                                         Matrix4d const& indexToObject);

// The coefficients of a volume whose material is not proportional to its
// field: absorption and scattering (6 floats per node) at field values
// uniform from 0, interpolated linearly, and per majorant cell of the grid
// the largest extinction in it. For emission, the absorption columns hold
// the radiance per distance.
struct CoefficientTable {
    uint32_t intervals = 1;
    float scale = 1.0f;  // intervals per unit field value
    std::vector<float> values;
    std::vector<float> majorant;
};

// A volume of the committed scene: its field's grid, placed in the world, with
// its coefficients per unit field value (per scene unit) or their table.
struct Placed {
    std::shared_ptr<const Grid> grid;
    // World to index space: index = (p, 1) * worldToIndex (row vectors).
    Matrix4d worldToIndex;
    std::array<float, 3> sigmaA{}, sigmaS{};
    float g = 0.0f;
    std::shared_ptr<const CoefficientTable> table;  // null: proportional
    // Emission only: the radiance per distance, in sigmaA.
    bool emission = false;
};

struct VolumeSet {
    std::vector<Placed> volumes;
    // Free-flight and transmittance walks that reached their step limit
    // (kVolumeMaxSteps; the path ended there).
    mutable std::atomic<uint64_t> stepCaps{0};
    // Density lookups above their cell's majorant (a biased walk; 0 unless
    // the majorant grid is wrong).
    mutable std::atomic<uint64_t> majorantMisses{0};
    // Paths ended at the media's event cap by a scattering event in a
    // volume (kMaxVolumeEvents).
    mutable std::atomic<uint64_t> eventCaps{0};
};

inline bool HasVolumes(std::shared_ptr<const VolumeSet> const& set) { return set && !set->volumes.empty(); }

// The placed volume of a grid under the default volume: extinction (per
// unit density, per scene unit; `unit` converts media units), single-scattering
// albedo and Henyey-Greenstein anisotropy.
PRISM_INTERNAL_API Placed PlaceDefault(std::shared_ptr<const Grid> grid, Matrix4d const& objectToWorld,
                                       std::array<float, 3> const& extinction, std::array<float, 3> const& albedo,
                                       float anisotropy, float unit);

// World to index space of a grid placed by objectToWorld.
PRISM_INTERNAL_API Matrix4d WorldToIndex(Grid const& grid, Matrix4d const& objectToWorld);

} // namespace prism::volume
