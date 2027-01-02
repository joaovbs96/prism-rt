// Volume renders with analytic values, through the public scene on a chosen
// device (dense grids made here, fixed samples, adaptive sampling off), so
// that every device that renders volumes is checked against the same values:
//   - a slab whose density grows linearly across it and along the view
//     (trilinear lookups reproduce it exactly), absorbing with chromatic
//     extinction in front of a white environment: each pixel-centre ray's
//     transmittance is exp(-sigma_t h sum(values)) along its column;
//   - two overlapping scattering volumes of albedo 1, different chromatic
//     extinctions and anisotropies, around a camera inside both, in a white
//     environment: the furnace is 1, with next-event estimation and without.
//     The chromaticity is moderate: the spectral MIS weights are per segment,
//     so for dense, strongly chromatic volumes their spread grows with the
//     number of events and the mean converges slowly.
//   prism_volume_oracle_test [--device cpu|vulkan|metal] [--write <prefix>]
#include <prism/io.h>
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include "../scoped_cache_dir.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace {

int failures = 0;
std::string writePrefix;
prism::DevicePreference device = prism::DevicePreference::Cpu;

void Check(bool ok, std::string const& what)
{
    if (!ok) {
        std::fprintf(stderr, "FAILED: %s\n", what.c_str());
        ++failures;
    }
}

prism::RendererOptions Options()
{
    prism::RendererOptions options = prism::RendererOptions::FromEnvironment();
    options.color = {};
    options.color.workingSpace = "lin_rec709";
    return options;
}

prism::Matrix4d Translated(double x, double y, double z, double scale = 1.0)
{
    prism::Matrix4d m;
    m[0][0] = m[1][1] = m[2][2] = scale;
    m[3][0] = x;
    m[3][1] = y;
    m[3][2] = z;
    return m;
}

prism::EnvironmentDesc WhiteEnvironment()
{
    prism::EnvironmentDesc environment;
    environment.kind = prism::EnvironmentDesc::Kind::Constant;
    environment.color = prism::Color3(1.0f);
    return environment;
}

prism::VolumeFieldDesc Field(std::array<int, 3> dims, double spacing, std::vector<float> values)
{
    auto shared = std::make_shared<const std::vector<float>>(std::move(values));
    prism::VolumeFieldDesc field;
    field.dims = dims;
    field.values = prism::BufferView::Of(shared, 1, prism::DataType::Float32);
    field.indexToObject = Translated(0, 0, 0, spacing);
    return field;
}

// A smooth blob of dims voxels: 1 at the centre, 0 at the faces.
std::vector<float> Blob(std::array<int, 3> dims)
{
    std::vector<float> values;
    for (int z = 0; z < dims[2]; ++z)
        for (int y = 0; y < dims[1]; ++y)
            for (int x = 0; x < dims[0]; ++x) {
                const double u = 2.0 * x / (dims[0] - 1) - 1.0, v = 2.0 * y / (dims[1] - 1) - 1.0,
                             w = 2.0 * z / (dims[2] - 1) - 1.0;
                const double r2 = u * u + v * v + w * w;
                values.push_back(r2 < 1.0 ? float((1.0 - r2) * (1.0 - r2)) : 0.0f);
            }
    return values;
}

// The volume with one instance at `transform`.
prism::InstanceId Place(prism::Scene& scene, prism::VolumeDesc const& volume,
                        prism::Matrix4d const& transform = prism::Matrix4d())
{
    prism::InstanceDesc instance;
    instance.prototype = scene.addVolume(volume);
    instance.transform = prism::Constant(transform);
    return scene.addInstance(instance);
}

struct Render {
    std::vector<float> rgb;
    unsigned width = 0, height = 0;
    float at(unsigned x, unsigned y, int c) const { return rgb[(size_t(y) * width + x) * 3 + size_t(c)]; }
    double mean(int c) const
    {
        double sum = 0;
        for (size_t p = 0; p < rgb.size() / 3; ++p) sum += rgb[p * 3 + size_t(c)];
        return sum / double(rgb.size() / 3);
    }
};

Render RenderScene(prism::Renderer const& renderer, prism::Scene& scene, prism::CameraId camera, unsigned width,
                   unsigned height, int samples, bool nee, bool centers, std::string const& name)
{
    prism::SessionOptions session;
    session.device = device;
    session.allowFallback = false;
    session.width = width;
    session.height = height;
    session.camera = camera;
    session.aovs = {prism::Aov::Color};
    session.settings.samples = samples;
    session.settings.adaptiveThreshold = 0.0f;
    session.settings.environmentMis = nee;
    session.settings.maxDepth = 64;
    if (centers) session.settings.pixelSampling = prism::PixelSampling::Center;
    prism::Session s = renderer.createSession(scene, session);
    const prism::RenderResult result = s.render();
    if (!writePrefix.empty()) prism::io::Write(writePrefix + name + ".exr", result, renderer);
    prism::Image const& color = result.aov(prism::Aov::Color);
    Render out;
    out.width = width;
    out.height = height;
    for (size_t p = 0; p < size_t(width) * height; ++p)
        out.rgb.insert(out.rgb.end(), color.floats() + p * color.channels(), color.floats() + p * color.channels() + 3);
    return out;
}

void GradientSlab(prism::Renderer const& renderer)
{
    // 16 x 4 x 16 voxels 0.1 apart: value rho0 (i + 1) / 16 * (k + 1) / 16.
    const std::array<int, 3> dims{16, 4, 16};
    const double h = 0.1, rho0 = 2.0;
    std::vector<float> values;
    for (int k = 0; k < dims[2]; ++k)
        for (int j = 0; j < dims[1]; ++j)
            for (int i = 0; i < dims[0]; ++i)
                values.push_back(float(rho0 * (i + 1) / dims[0] * (k + 1) / dims[2]));
    prism::Scene scene = renderer.createScene({});
    prism::VolumeDesc volume;
    volume.fields = {Field(dims, h, std::move(values))};
    const float extinction[3] = {1.0f, 2.0f, 0.5f};
    volume.extinction = prism::Color3(extinction[0], extinction[1], extinction[2]);
    volume.albedo = prism::Color3(0.0f);
    Place(scene, volume);
    scene.addEnvironment(WhiteEnvironment());
    // An orthographic camera along -z whose 14 x 2 pixel centres sit on the
    // voxel columns i = 1..14, j = 1..2.
    prism::CameraDesc camera;
    camera.projection = prism::CameraDesc::Projection::Orthographic;
    camera.horizontalAperture = 14;
    camera.verticalAperture = 2;
    camera.cameraToWorld = prism::Constant(Translated(0.75, 0.15, 5.0));
    const prism::CameraId id = scene.addCamera(camera);
    scene.commit();
    const int samples = 65536;
    const Render r = RenderScene(renderer, scene, id, 14, 2, samples, true, true, "gradient_slab");
    // Along a column the piecewise linear density (with its ramps to 0 one
    // voxel past each end) integrates to h times the sum of its values.
    double worst = 0.0;
    for (unsigned y = 0; y < 2; ++y)
        for (unsigned x = 0; x < 14; ++x) {
            const double column = h * rho0 * double(x + 2) / dims[0] * double(dims[2] + 1) / 2.0;
            for (int c = 0; c < 3; ++c) {
                const double expected = std::exp(-extinction[c] * column);
                // Five standard deviations of a pass or fail per sample, and rounding.
                const double bound = 5.0 * std::sqrt(expected * (1.0 - expected) / samples) + 1e-4;
                const double error = std::abs(r.at(x, y, c) - expected) / bound;
                worst = std::max(worst, error);
            }
        }
    std::printf("gradient slab: worst pixel error %.3f of its bound; columns %.4f .. %.4f (green)\n", worst,
                r.at(0, 0, 1), r.at(13, 0, 1));
    Check(worst <= 1.0, "each pixel of the gradient slab is its column's transmittance");
}

void OverlapFurnace(prism::Renderer const& renderer)
{
    prism::Scene scene = renderer.createScene({});
    const std::array<int, 3> dims{24, 24, 24};
    prism::VolumeDesc first;
    first.fields = {Field(dims, 0.1, Blob(dims))};
    first.extinction = prism::Color3(1.0f, 1.5f, 2.0f);
    first.albedo = prism::Color3(1.0f);
    first.anisotropy = 0.5f;
    Place(scene, first, Translated(-1.0, 0.5, 2.0, 1.5));
    prism::VolumeDesc second;
    second.fields = {Field(dims, 0.1, Blob(dims))};
    second.extinction = prism::Color3(2.0f, 1.2f, 0.8f);
    second.albedo = prism::Color3(1.0f);
    second.anisotropy = -0.3f;
    Place(scene, second, Translated(-0.4, 0.9, 2.3, 1.3));
    scene.addEnvironment(WhiteEnvironment());
    // Inside both blobs.
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(Translated(0.9, 2.3, 3.8));
    camera.focalLength = 10;
    const prism::CameraId id = scene.addCamera(camera);
    scene.commit();
    for (bool nee : {true, false}) {
        const Render r = RenderScene(renderer, scene, id, 16, 16, 8192, nee, false,
                                     nee ? "overlap_furnace_nee" : "overlap_furnace_phase");
        for (int c = 0; c < 3; ++c) {
            std::printf("overlap furnace (%s) channel %d: %.5f\n", nee ? "nee" : "phase sampling", c, r.mean(c));
            Check(std::abs(r.mean(c) - 1.0) < 0.01, std::string("the overlap furnace is 1 (") +
                                                        (nee ? "nee" : "phase sampling") + "), channel " +
                                                        std::to_string(c));
        }
    }
}

} // namespace

int main(int argc, char** argv)
{
    ScopedCacheDir cache("volume-oracle");
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string option = argv[i], value = argv[i + 1];
        if (option == "--write") writePrefix = value;
        else if (option == "--device" && value == "cpu") device = prism::DevicePreference::Cpu;
        else if (option == "--device" && value == "vulkan") device = prism::DevicePreference::Vulkan;
        else if (option == "--device" && value == "metal") device = prism::DevicePreference::Metal;
        else {
            std::fprintf(stderr, "usage: prism_volume_oracle_test [--device cpu|vulkan|metal] [--write <prefix>]\n");
            return 2;
        }
    }
    prism::Renderer renderer(Options());
    if (!renderer.capabilities().volumes) {
        std::printf("this build has no volume grids\n");
        return 77;
    }
    GradientSlab(renderer);
    OverlapFurnace(renderer);
    if (failures) return 1;
    std::printf("volume oracles: ok\n");
    return 0;
}
