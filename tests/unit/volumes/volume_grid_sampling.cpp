// The shared volume grid lookup (shaders/integrator/volume_grid.h, PNanoVDB),
// compiled as the CPU backend compiles the integrator, against NanoVDB's C++
// trilinear sampler on two fog-volume spheres. With a scale-and-translation
// map the values are bit-identical. With a rotated map PNanoVDB sums the
// world-to-index products in another order than NanoVDB's C++ map, so the
// index coordinates may differ in the last bit: the values agree within a
// tolerance, and bit for bit when the C++ sampler gets PNanoVDB's index.

#include "integrator/cpp/hlsl_math.h"
#include "integrator/volume_grid.h"
#include "volume_grid_fixtures.h"

#include <nanovdb/math/SampleFromVoxels.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>

namespace {

int failures = 0;

void Check(bool ok, const char* what)
{
    if (!ok) {
        std::cerr << "FAILED: " << what << "\n";
        ++failures;
    }
}

uint32_t Bits(float v)
{
    uint32_t b;
    std::memcpy(&b, &v, 4);
    return b;
}

} // namespace

int main()
{
    auto grids = volume_grid_fixtures::MakeGrids();
    pnanovdb_buf_t buf = pnanovdb_make_buf(grids.words.data(), grids.words.size());

    for (int g = 0; g < 2; ++g) {
        const nanovdb::NanoGrid<float>& grid = *grids.grid(g);
        Check(grid.isValid(), "the grid is valid");
        pnanovdb_grid_handle_t handle;
        handle.address = pnanovdb_address_offset(pnanovdb_address_null(), grids.offsets[g]);
        Check(pnanovdb_grid_get_magic(buf, handle) == PNANOVDB_MAGIC_GRID, "PNanoVDB reads the grid's magic");
        Check(pnanovdb_grid_get_grid_type(buf, handle) == PNANOVDB_GRID_TYPE_FLOAT, "a float grid");

        const auto points = volume_grid_fixtures::MakePoints(grid, 100000);
        const auto accessor = grid.getAccessor(); // the sampler keeps a reference
        auto sampler = nanovdb::math::createSampler<1>(accessor);
        size_t exact = 0, inside = 0, mismatchesSameIndex = 0;
        float maxError = 0.0f;
        for (size_t i = 0; i + 3 < points.size(); i += 4) {
            const float3 p(points[i], points[i + 1], points[i + 2]);
            const float shared = volumeGridSampleTrilinear(buf, grids.offsets[g], p);
            const float reference = sampler(grid.worldToIndexF(nanovdb::Vec3f(p.x, p.y, p.z)));
            exact += Bits(shared) == Bits(reference);
            inside += reference > 0.0f;
            maxError = std::max(maxError, std::abs(shared - reference));

            pnanovdb_vec3_t world;
            world.x = p.x;
            world.y = p.y;
            world.z = p.z;
            const pnanovdb_vec3_t index = pnanovdb_grid_world_to_indexf(buf, handle, &world);
            mismatchesSameIndex += Bits(shared) != Bits(sampler(nanovdb::Vec3f(index.x, index.y, index.z)));
        }
        const size_t count = points.size() / 4;
        std::cout << "grid " << g << ": " << count << " points, " << inside << " with density, " << exact
                  << " bit-identical, max |difference| " << maxError << "\n";
        Check(inside > count / 20, "enough points with density");
        Check(mismatchesSameIndex == 0, "bit-identical to NanoVDB's sampler at the same index coordinates");
        if (g == 0)
            Check(exact == count, "bit-identical to NanoVDB's sampler with a scale-and-translation map");
        else
            Check(maxError < 1.0e-5f, "within 1e-5 of NanoVDB's sampler with a rotated map");
        const float3 far(points[points.size() - 4], points[points.size() - 3], points[points.size() - 2]);
        Check(volumeGridSampleTrilinear(buf, grids.offsets[g], far) == grid.tree().background(),
              "the background far outside the tree");
    }

    if (failures) return 1;
    std::cout << "volume grid sampling: ok\n";
    return 0;
}
