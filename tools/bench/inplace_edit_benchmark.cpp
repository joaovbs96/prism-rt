// Edit latency of a large instanced scene through the public Scene API, on
// the CPU device: the commit after one edit and the first image after it
// (which prepares the CPU scene state again). The scene: prototypes of
// two-material grids (one material a cutout, so shadow rays need the
// per-primitive opaque classification) placed many times, and a large
// single-instance terrain grid.
//   prism_inplace_edit_benchmark [instances] [rounds]
// Prints the median seconds per step; run with PRISM_LOAD_PROFILE=1 for the
// phases.
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

prism::Matrix4d Translation(double x, double y, double z)
{
    prism::Matrix4d m;
    m[3][0] = x;
    m[3][1] = y;
    m[3][2] = z;
    return m;
}

// A grid of n x n quads in the xz plane, of the given size; faces alternate
// between material slots 0 and 1 when `slots`.
prism::MeshDesc Grid(int n, float size, float height, bool slots)
{
    auto points = std::make_shared<std::vector<float>>();
    auto counts = std::make_shared<std::vector<int32_t>>();
    auto indices = std::make_shared<std::vector<int32_t>>();
    auto faceSlots = std::make_shared<std::vector<int32_t>>();
    for (int j = 0; j <= n; ++j)
        for (int i = 0; i <= n; ++i) {
            const float u = float(i) / float(n), v = float(j) / float(n);
            points->insert(points->end(),
                           {(u - 0.5f) * size, height * float((i * 7 + j * 3) % 5) / 5.0f, (v - 0.5f) * size});
        }
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            const int a = j * (n + 1) + i;
            counts->push_back(4);
            indices->insert(indices->end(), {a, a + n + 1, a + n + 2, a + 1});
            faceSlots->push_back((i + j) % 2);
        }
    prism::MeshDesc mesh;
    mesh.points = prism::Constant(prism::BufferView::Of(std::shared_ptr<const std::vector<float>>(points), 3,
                                                        prism::DataType::Float32));
    mesh.faceVertexCounts = prism::BufferView::Of(std::shared_ptr<const std::vector<int32_t>>(counts), 1,
                                                  prism::DataType::Int32);
    mesh.faceVertexIndices = prism::BufferView::Of(std::shared_ptr<const std::vector<int32_t>>(indices), 1,
                                                   prism::DataType::Int32);
    if (slots)
        mesh.faceMaterialSlots = prism::BufferView::Of(std::shared_ptr<const std::vector<int32_t>>(faceSlots), 1,
                                                       prism::DataType::Int32);
    return mesh;
}

double Median(std::vector<double> values)
{
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

} // namespace

int main(int argc, char** argv)
{
    const int instances = argc > 1 ? std::atoi(argv[1]) : 100000;
    const int rounds = argc > 2 ? std::atoi(argv[2]) : 5;
    using Clock = std::chrono::steady_clock;
    auto seconds = [](Clock::time_point start) { return std::chrono::duration<double>(Clock::now() - start).count(); };
    try {
        prism::Renderer renderer(prism::RendererOptions::FromEnvironment());
        prism::Scene scene = renderer.createScene();
        prism::MaterialDesc solid, cutout, ground;
        solid.color = prism::Color3(0.6f, 0.5f, 0.3f);
        cutout.color = prism::Color3(0.2f, 0.6f, 0.2f);
        cutout.opacity = 0.5f;
        ground.color = prism::Color3(0.4f);
        const prism::MaterialId solidId = scene.addMaterial(solid), cutoutId = scene.addMaterial(cutout),
                                groundId = scene.addMaterial(ground);
        // Seven prototypes of 48 x 48 quads (4608 triangles each).
        std::vector<prism::MeshId> prototypes;
        for (int k = 0; k < 7; ++k) {
            prism::MeshDesc mesh = Grid(48, 1.0f + 0.1f * float(k), 0.3f, true);
            mesh.instanced = true;
            prototypes.push_back(scene.addMesh(mesh));
        }
        const int side = std::max(1, int(std::sqrt(double(instances))));
        std::vector<prism::InstanceId> placed;
        for (int i = 0; i < instances; ++i) {
            prism::InstanceDesc instance;
            instance.prototype = prototypes[size_t(i % 7)];
            instance.transform = prism::Constant(Translation(2.0 * (i % side) - side, 0.5, 2.0 * (i / side) - side));
            instance.materials = {solidId, cutoutId};
            placed.push_back(scene.addInstance(instance));
        }
        // The terrain: 512 x 512 quads, one instance (converted in world space).
        prism::InstanceDesc terrain;
        terrain.prototype = scene.addMesh(Grid(512, 4.0f * float(side), 1.0f, false));
        terrain.transform = prism::Constant(Translation(0, 0, 0));
        terrain.materials = {groundId};
        const prism::InstanceId terrainId = scene.addInstance(terrain);
        prism::LightDesc sun;
        sun.shape = prism::LightDesc::Shape::Distant;
        sun.intensity = 3.0f;
        scene.addLight(sun);
        prism::CameraDesc camera;
        prism::Matrix4d view = Translation(0, 0.5 * side, 1.2 * side);
        camera.cameraToWorld = prism::Constant(view);
        camera.focalLength = 20;
        const prism::CameraId cameraId = scene.addCamera(camera);

        auto start = Clock::now();
        prism::CommitResult first = scene.commit();
        std::cout << "first commit " << seconds(start) << " s (" << first.instances << " instances)\n";
        prism::SessionOptions options;
        options.device = prism::DevicePreference::Cpu;
        options.width = 64;
        options.height = 64;
        options.camera = cameraId;
        options.settings.samples = 1;
        options.settings.adaptiveThreshold = 0.0f;
        prism::Session session = renderer.createSession(scene, options);
        start = Clock::now();
        (void)session.render();
        std::cout << "first image " << seconds(start) << " s\n";

        std::vector<double> moveCommit, moveImage, terrainCommit, terrainImage;
        for (int r = 0; r < rounds; ++r) {
            const int i = (r * 7919) % instances;
            scene.setTransform(placed[size_t(i)], prism::Constant(Translation(2.0 * (i % side) - side, 0.6 + 0.1 * r,
                                                                              2.0 * (i / side) - side)));
            start = Clock::now();
            scene.commit();
            moveCommit.push_back(seconds(start));
            start = Clock::now();
            (void)session.render();
            moveImage.push_back(seconds(start));

            scene.setTransform(terrainId, prism::Constant(Translation(0, -0.01 * (r + 1), 0)));
            start = Clock::now();
            scene.commit();
            terrainCommit.push_back(seconds(start));
            start = Clock::now();
            (void)session.render();
            terrainImage.push_back(seconds(start));
        }
        std::cout << "move instance: commit " << Median(moveCommit) << " s, image " << Median(moveImage) << " s\n"
                  << "move terrain: commit " << Median(terrainCommit) << " s, image " << Median(terrainImage)
                  << " s\n";
    } catch (std::exception const& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
