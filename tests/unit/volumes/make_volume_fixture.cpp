// Writes the OpenVDB file of the volume scene fixtures: "density" (a smooth
// blob with a denser core, voxel size 0.1), "density_thin" (0.3 times it) and
// "temperature" (a field the renderer ignores); with --box, "density" alone: 128 voxels per axis of
// density 1.5, 1/64 apart and centred on the origin, so that the trilinear
// ramps at its faces centre on the box [-1, 1]^3; with --box-inside, 255
// voxels per axis, 1/128 apart, whose ramps end on that box, so that no
// density lies outside it, and as much density along each axis. Eight empty
// voxels around them keep the box's faces off the edge of the grid, where
// rounding decides whether a segment meets the grid.
//   make_volume_fixture <output.vdb> [--box|--box-inside]

#include <openvdb/openvdb.h>

#include <cmath>
#include <iostream>
#include <string>

int main(int argc, char** argv)
{
    const bool inside = argc == 3 && std::string(argv[2]) == "--box-inside";
    const bool box = inside || (argc == 3 && std::string(argv[2]) == "--box");
    if (argc != 2 && !box) {
        std::cerr << "usage: make_volume_fixture <output.vdb> [--box|--box-inside]\n";
        return 2;
    }
    openvdb::initialize();
    if (box) {
        const int voxels = inside ? 255 : 128;
        const double spacing = inside ? 1.0 / 128.0 : 1.0 / 64.0;
        auto density = openvdb::FloatGrid::create(0.0f);
        density->setName("density");
        density->setGridClass(openvdb::GRID_FOG_VOLUME);
        auto transform = openvdb::math::Transform::createLinearTransform(spacing);
        transform->postTranslate(openvdb::Vec3d(-0.5 * (voxels - 1) * spacing));
        density->setTransform(transform);
        if (inside) density->fill(openvdb::CoordBBox(openvdb::Coord(-8), openvdb::Coord(voxels + 7)), 0.0f, true);
        density->fill(openvdb::CoordBBox(openvdb::Coord(0), openvdb::Coord(voxels - 1)),
                      float(1.5 * 2.0 / (voxels * spacing)), true);
        try {
            openvdb::io::File file(argv[1]);
            file.write(openvdb::GridCPtrVec{density});
            file.close();
        } catch (openvdb::Exception const& e) {
            std::cerr << e.what() << "\n";
            return 1;
        }
        return 0;
    }
    const auto transform = openvdb::math::Transform::createLinearTransform(0.1);
    auto density = openvdb::FloatGrid::create(0.0f);
    density->setName("density");
    density->setTransform(transform);
    auto temperature = openvdb::FloatGrid::create(0.0f);
    temperature->setName("temperature");
    temperature->setTransform(transform);
    auto thin = openvdb::FloatGrid::create(0.0f);
    thin->setName("density_thin");
    thin->setTransform(transform);
    auto densityAccessor = density->getAccessor();
    auto thinAccessor = thin->getAccessor();
    auto temperatureAccessor = temperature->getAccessor();
    for (int k = -12; k <= 12; ++k)
        for (int j = -12; j <= 12; ++j)
            for (int i = -12; i <= 12; ++i) {
                const float r = 0.1f * std::sqrt(float(i * i + j * j + k * k));
                if (r >= 1.1f) continue;
                const float falloff = std::exp(-3.0f * r * r);
                const float value = 3.0f * falloff + (i > 0 ? 0.5f : 0.0f) * falloff;
                densityAccessor.setValue(openvdb::Coord(i, j, k), value);
                thinAccessor.setValue(openvdb::Coord(i, j, k), 0.3f * value);
                temperatureAccessor.setValue(openvdb::Coord(i, j, k), 300.0f * falloff);
            }
    try {
        openvdb::io::File file(argv[1]);
        file.write(openvdb::GridCPtrVec{temperature, density, thin});
        file.close();
    } catch (openvdb::Exception const& e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
    return 0;
}
