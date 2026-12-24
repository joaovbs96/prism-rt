// A NanoVDB grid built in memory from an OpenVDB grid reads back the voxel values,
// and its trilinear sampler agrees with OpenVDB's box sampler between voxels. The
// field is linear in x and y, so trilinear filtering reproduces it exactly.

#include <nanovdb/tools/CreateNanoGrid.h>
#include <nanovdb/math/SampleFromVoxels.h>
#include <openvdb/openvdb.h>
#include <openvdb/tools/Interpolation.h>

#include <cmath>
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

float Field(int x, int y, int z) { return 0.25f * float(x) + 0.5f * float(y) - 0.125f * float(z); }

} // namespace

int main()
{
    openvdb::initialize();
    auto source = openvdb::FloatGrid::create(0.0f);
    auto sourceAccessor = source->getAccessor();
    for (int z = -8; z < 8; ++z)
        for (int y = -8; y < 8; ++y)
            for (int x = -8; x < 8; ++x) sourceAccessor.setValue(openvdb::Coord(x, y, z), Field(x, y, z));

    auto handle = nanovdb::tools::createNanoGrid(*source);
    const nanovdb::NanoGrid<float>* grid = handle.grid<float>();
    Check(grid != nullptr, "the handle holds a float grid");
    if (!grid) return 1;
    Check(grid->activeVoxelCount() == 16u * 16u * 16u, "active voxel count");

    auto accessor = grid->getAccessor();
    Check(accessor.getValue(nanovdb::Coord(3, -2, 5)) == Field(3, -2, 5), "voxel value");
    Check(accessor.getValue(nanovdb::Coord(100, 0, 0)) == 0.0f, "background outside the active region");

    auto sampler = nanovdb::math::createSampler<1>(accessor);
    // The sampler keeps a pointer to the accessor.
    const openvdb::FloatGrid::ConstAccessor referenceAccessor = source->getConstAccessor();
    openvdb::tools::GridSampler<openvdb::FloatGrid::ConstAccessor, openvdb::tools::BoxSampler> reference(
        referenceAccessor, source->transform());
    const double points[][3] = {{0.5, 0.5, 0.5}, {-3.25, 2.75, 1.5}, {4.9, -6.1, 0.1}, {1.0, 1.0, 1.0}};
    for (const auto& p : points) {
        const float nano = sampler(nanovdb::Vec3d(p[0], p[1], p[2]));
        const float vdb = reference.isSample(openvdb::Vec3d(p[0], p[1], p[2]));
        Check(std::abs(nano - vdb) < 1.0e-5f, "NanoVDB and OpenVDB trilinear samples agree");
    }
    Check(std::abs(sampler(nanovdb::Vec3d(0.5, 0.5, 0.5)) - (0.125f + 0.25f - 0.0625f)) < 1.0e-5f,
          "sample at a voxel-cell centre");

    if (failures) return 1;
    std::cout << "nanovdb sampling: ok\n";
    return 0;
}
