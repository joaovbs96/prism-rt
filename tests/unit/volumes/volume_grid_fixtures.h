#pragma once

// Float grids and sample points shared by the volume grid sampling tests:
// two fog-volume spheres in one buffer, as a device holds several grids, the
// second at a 32-byte aligned offset with a rotated index-to-world map.

#include <nanovdb/tools/CreatePrimitives.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace volume_grid_fixtures {

struct Grids {
    std::vector<uint32_t> words; // both grids, as 32-bit words
    uint32_t offsets[2] = {0, 0}; // byte offsets of the grids
    nanovdb::GridHandle<nanovdb::HostBuffer> handles[2];
    const nanovdb::NanoGrid<float>* grid(int i) const { return handles[i].grid<float>(); }
};

// Grid 0: scale and translation only. Grid 1: rotated about an oblique axis.
inline Grids MakeGrids()
{
    Grids grids;
    grids.handles[0] = nanovdb::tools::createFogVolumeSphere<float>(1.0, nanovdb::Vec3d(0.3, -0.2, 0.1), 0.05, 3.0,
                                                                    nanovdb::Vec3d(0.01, 0.02, -0.03));
    grids.handles[1] = nanovdb::tools::createFogVolumeSphere<float>(12.0, nanovdb::Vec3d(0.0), 1.0, 3.0);
    {
        // A rotation of 0.6 rad about (1, 2, 3)/|..|, scaled by 0.1, then translated.
        const double c = std::cos(0.6), s = std::sin(0.6), n = std::sqrt(14.0);
        const double x = 1.0 / n, y = 2.0 / n, z = 3.0 / n, t = 1.0 - c, scale = 0.1;
        const double r[3][3] = {{t * x * x + c, t * x * y - s * z, t * x * z + s * y},
                                {t * x * y + s * z, t * y * y + c, t * y * z - s * x},
                                {t * x * z - s * y, t * y * z + s * x, t * z * z + c}};
        double mat[3][3], inv[3][3];
        // Row-vector convention (world = index * mat + translation): the transpose is the inverse rotation.
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) {
                mat[i][j] = scale * r[j][i];
                inv[i][j] = r[i][j] / scale;
            }
        grids.handles[1].grid<float>()->data()->mMap.set(mat, inv, nanovdb::Vec3d(-0.4, 0.25, 0.7));
    }
    const uint64_t size0 = grids.handles[0].gridSize(), size1 = grids.handles[1].gridSize();
    const uint64_t offset1 = (size0 + 64 + 31) / 32 * 32; // a gap between the grids
    grids.offsets[1] = uint32_t(offset1);
    grids.words.assign(size_t((offset1 + size1 + 3) / 4), 0u);
    std::memcpy(grids.words.data(), grids.handles[0].data(), size_t(size0));
    std::memcpy(reinterpret_cast<char*>(grids.words.data()) + offset1, grids.handles[1].data(), size_t(size1));
    return grids;
}

// World-space points in and around a grid's bounding box (deterministic):
// random positions, every voxel centre near the sphere's surface along a
// line, and one point far outside the tree.
inline std::vector<float> MakePoints(const nanovdb::NanoGrid<float>& grid, uint32_t count)
{
    const auto box = grid.indexBBox();
    std::vector<float> points;
    uint32_t state = 12345u;
    auto next = [&] {
        state = 1664525u * state + 1013904223u;
        return float(state >> 8) / 16777216.0f;
    };
    for (uint32_t i = 0; i < count; ++i) {
        nanovdb::Vec3d index;
        for (int a = 0; a < 3; ++a) {
            const double lo = box.min()[a] - 4.0, hi = box.max()[a] + 5.0;
            index[a] = lo + (hi - lo) * next();
        }
        const auto world = grid.indexToWorld(index);
        points.insert(points.end(), {float(world[0]), float(world[1]), float(world[2]), 0.0f});
    }
    for (int i = box.min()[0] - 2; i <= box.max()[0] + 2; ++i) {
        const auto world = grid.indexToWorld(nanovdb::Vec3d(i, 0.5 * (box.min()[1] + box.max()[1]), 0.0));
        points.insert(points.end(), {float(world[0]), float(world[1]), float(world[2]), 0.0f});
    }
    const auto far = grid.indexToWorld(nanovdb::Vec3d(1.0e5, -3.0e4, 2.0e4));
    points.insert(points.end(), {float(far[0]), float(far[1]), float(far[2]), 0.0f});
    return points;
}

} // namespace volume_grid_fixtures
