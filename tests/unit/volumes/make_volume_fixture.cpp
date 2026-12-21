// Writes the OpenVDB file of the volume scene fixtures: "density" (a smooth
// blob with a denser core, voxel size 0.1) and "temperature" (a field the
// renderer ignores).
//   make_volume_fixture <output.vdb>

#include <openvdb/openvdb.h>

#include <cmath>
#include <iostream>

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::cerr << "usage: make_volume_fixture <output.vdb>\n";
        return 2;
    }
    openvdb::initialize();
    const auto transform = openvdb::math::Transform::createLinearTransform(0.1);
    auto density = openvdb::FloatGrid::create(0.0f);
    density->setName("density");
    density->setTransform(transform);
    auto temperature = openvdb::FloatGrid::create(0.0f);
    temperature->setName("temperature");
    temperature->setTransform(transform);
    auto densityAccessor = density->getAccessor();
    auto temperatureAccessor = temperature->getAccessor();
    for (int k = -12; k <= 12; ++k)
        for (int j = -12; j <= 12; ++j)
            for (int i = -12; i <= 12; ++i) {
                const float r = 0.1f * std::sqrt(float(i * i + j * j + k * k));
                if (r >= 1.1f) continue;
                const float falloff = std::exp(-3.0f * r * r);
                densityAccessor.setValue(openvdb::Coord(i, j, k), 3.0f * falloff + (i > 0 ? 0.5f : 0.0f) * falloff);
                temperatureAccessor.setValue(openvdb::Coord(i, j, k), 300.0f * falloff);
            }
    try {
        openvdb::io::File file(argv[1]);
        file.write(openvdb::GridCPtrVec{temperature, density});
        file.close();
    } catch (openvdb::Exception const& e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
    return 0;
}
