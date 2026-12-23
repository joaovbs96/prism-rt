// Motion blur on the CPU device through the public API (docs/motion_blur.md),
// against analytic results:
// - a moving emissive quad w pixels wide that moves D pixels during the
//   shutter blurs over D + w pixels and keeps its energy;
// - a moving emissive sphere: a pixel's value is the fraction of the shutter
//   the sphere covers it;
// - a rotating bar keeps its energy (rotations interpolate by quaternion,
//   they do not shrink);
// - a deforming quad's energy is its mean area over the shutter;
// - a deforming polygon keeps the triangles it has at the frame's time;
// - camera motion equals the inverse motion of the world;
// - velocities render as the equivalent two-sample points;
// - a moving emitter sampled at each path's time converges to BSDF sampling
//   alone, with less noise;
// - with the shutter closed (default, zero length) a scene with motion
//   samples renders bit-identically to its frame-time instant.
// Links the core and prism_io only.
//   prism_motion_render_test <output directory>
#include <prism/io.h>
#include <prism/renderer.h>
#include <prism/session.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

std::filesystem::path g_output;

prism::Matrix4d Translate(double x, double y, double z)
{
    prism::Matrix4d m;
    m[3][0] = x;
    m[3][1] = y;
    m[3][2] = z;
    return m;
}
prism::Matrix4d RotateZ(double degrees)
{
    const double a = degrees * 3.14159265358979323846 / 180.0;
    prism::Matrix4d m;
    m[0][0] = std::cos(a);
    m[0][1] = std::sin(a);
    m[1][0] = -std::sin(a);
    m[1][1] = std::cos(a);
    return m;
}

prism::RendererOptions Options()
{
    prism::RendererOptions result = prism::RendererOptions::FromEnvironment();
    result.color = {};
    result.color.workingSpace = "lin_rec709";
    result.devices.disableVulkan = true;
    return result;
}

using Points = std::shared_ptr<const std::vector<float>>;
Points Make(std::vector<float> values) { return std::make_shared<const std::vector<float>>(std::move(values)); }

// An axis-aligned rectangle [x0, x1] x [y0, y1] at z = 0, facing +z.
Points Rect(double x0, double x1, double y0, double y1)
{
    return Make({float(x0), float(y0), 0, float(x1), float(y0), 0, float(x1), float(y1), 0, float(x0), float(y1), 0});
}

struct Fixture {
    prism::Renderer renderer;
    prism::Scene scene;
    prism::MaterialId white;
    explicit Fixture(prism::RendererOptions const& options = Options())
        : renderer(options), scene(renderer.createScene())
    {
        prism::MaterialDesc emissive;
        emissive.kind = prism::MaterialDesc::Kind::Emissive;
        emissive.color = prism::Color3(1.0f);
        white = scene.addMaterial(emissive);
    }
    prism::MeshId Quad(prism::Sampled<prism::BufferView> points, prism::BufferView velocities = {})
    {
        static const std::vector<int32_t> counts{4}, indices{0, 1, 2, 3};
        return Faces(std::move(points), counts, indices, velocities);
    }
    prism::MeshId Faces(prism::Sampled<prism::BufferView> points, std::vector<int32_t> const& counts,
                        std::vector<int32_t> const& indices, prism::BufferView velocities = {})
    {
        prism::MeshDesc mesh;
        mesh.points = std::move(points);
        mesh.faceVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
        mesh.faceVertexIndices = prism::BufferView::Of(indices, 1, prism::DataType::Int32);
        mesh.velocities = velocities;
        return scene.addMesh(mesh);
    }
    void Place(prism::PrototypeId prototype,
               prism::Sampled<prism::Matrix4d> transform = prism::Constant(prism::Matrix4d()),
               std::optional<prism::MaterialId> material = std::nullopt)
    {
        prism::InstanceDesc instance;
        instance.prototype = prototype;
        instance.transform = std::move(transform);
        instance.materials = {material ? *material : white};
        scene.addInstance(instance);
    }
};

prism::BufferView View(Points const& points) { return prism::BufferView::Of(points, 3, prism::DataType::Float32); }

// An orthographic camera over [-1, 1]^2 at z = 5 (the aperture is in tenths
// of a scene unit), or a perspective one.
prism::CameraDesc Camera(bool orthographic = true)
{
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(Translate(0, 0, 5));
    camera.projection = orthographic ? prism::CameraDesc::Projection::Orthographic
                                     : prism::CameraDesc::Projection::Perspective;
    camera.horizontalAperture = 20.0f;
    camera.verticalAperture = 20.0f;
    camera.focalLength = 50.0f;
    camera.nearClip = 0.1f;
    camera.farClip = 100.0f;
    return camera;
}

struct Image {
    unsigned width = 0, height = 0;
    std::vector<float> rgb;
    float at(unsigned x, unsigned y, int c = 0) const { return rgb[(size_t(y) * width + x) * 3 + size_t(c)]; }
    double sum() const
    {
        double total = 0.0;
        for (size_t i = 0; i < rgb.size(); i += 3) total += rgb[i];
        return total;
    }
};

Image Render(Fixture& f, prism::CameraDesc const& camera, prism::Shutter shutter, int samples, unsigned size,
             std::string const& name, uint32_t seed = 0, prism::DevicePreference device = prism::DevicePreference::Cpu)
{
    f.scene.commit();
    prism::SessionOptions options;
    options.device = device;
    options.allowFallback = false;
    options.width = options.height = size;
    options.cameraDesc = camera;
    options.settings.samples = samples;
    options.settings.adaptiveThreshold = 0.0f;
    options.settings.maxDepth = 2;
    options.settings.shutter = shutter;
    options.settings.seed = seed;
    prism::Session session = f.renderer.createSession(f.scene, options);
    const prism::RenderResult result = session.render();
    prism::Image const& color = result.aov(prism::Aov::Color);
    Image image;
    image.width = color.width();
    image.height = color.height();
    // The RGB of the RGBA colour (alpha is the coverage).
    for (size_t p = 0; p < color.pixelCount(); ++p)
        image.rgb.insert(image.rgb.end(), color.floats() + p * color.channels(), color.floats() + p * color.channels() + 3);
    if (!g_output.empty() && !name.empty()) {
        std::filesystem::create_directories(g_output);
        prism::io::Write((g_output / (name + ".exr")).string(), result, f.renderer);
    }
    return image;
}

double Rmse(Image const& a, Image const& b)
{
    double sum = 0.0, reference = 0.0;
    for (size_t i = 0; i < a.rgb.size(); ++i) {
        const double d = double(a.rgb[i]) - double(b.rgb[i]);
        sum += d * d;
        reference += double(b.rgb[i]) * double(b.rgb[i]);
    }
    return reference > 0.0 ? std::sqrt(sum / reference) : std::sqrt(sum);
}

constexpr unsigned kSize = 64;           // pixels over 2 scene units
constexpr double kPixel = 2.0 / kSize;   // scene units per pixel

// A quad 8 pixels wide and 16 high moving 16 pixels right over the shutter.
void MovingQuad()
{
    const double w = 8 * kPixel, h = 16 * kPixel, d = 16 * kPixel;
    double staticSum = 0.0;
    {
        Fixture f;
        f.Place(f.Quad(prism::Constant(View(Rect(-w / 2, w / 2, -h / 2, h / 2)))));
        staticSum = Render(f, Camera(), {}, 64, kSize, "quad_static").sum();
    }
    Fixture f;
    f.Place(f.Quad(prism::Constant(View(Rect(-w / 2, w / 2, -h / 2, h / 2)))),
            {{0.0, Translate(-d / 2, 0, 0)}, {1.0, Translate(d / 2, 0, 0)}});
    const Image image = Render(f, Camera(), {0.0, 1.0}, 1024, kSize, "quad_moving");
    // The row through the middle: covered columns and the plateau.
    const unsigned row = kSize / 2;
    unsigned covered = 0;
    for (unsigned x = 0; x < kSize; ++x) covered += image.at(x, row) > 0.01f;
    check(covered >= 23 && covered <= 25, "the moving quad blurs over D + w = 24 pixels (got " + std::to_string(covered) + ")");
    // Its centre is covered for w / D of the shutter.
    const float plateau = image.at(kSize / 2, row);
    check(std::abs(plateau - 0.5f) < 0.05f, "the blur's plateau is w / D = 0.5 (got " + std::to_string(plateau) + ")");
    const double ratio = image.sum() / staticSum;
    check(std::abs(ratio - 1.0) < 0.01, "the moving quad keeps its energy (ratio " + std::to_string(ratio) + ")");
    std::cout << "moving quad: blur width " << covered << " px (D + w = 24), plateau " << plateau
              << " (w/D = 0.5), energy ratio " << ratio << '\n';
}

// A unit-radius emissive sphere of radius 0.5 crossing the image.
void MovingSphere()
{
    Fixture f;
    static const std::vector<float> center{0, 0, 0}, radius{0.5f};
    prism::SpheresDesc spheres;
    spheres.centers = prism::Constant(prism::BufferView::Of(center, 3, prism::DataType::Float32));
    spheres.radii = prism::BufferView::Of(radius, 1, prism::DataType::Float32);
    // Its centre moves from x = -1.5 to x = 0.5 over the shutter.
    f.Place(f.scene.addSpheres(spheres), {{0.0, Translate(-1.5, 0, 0)}, {1.0, Translate(0.5, 0, 0)}});
    const Image image = Render(f, Camera(), {0.0, 1.0}, 2048, kSize, "sphere_moving");
    // The pixel at x ~ 0 is covered while |c(t)| < 0.5: t in [0.5, 1]; the
    // one at x ~ 0.25 while c(t) in [-0.25, 0.75]: t in [0.625, 1].
    auto column = [](double x) { return unsigned((x + 1.0) / kPixel); };
    const float centre = image.at(column(0.0), kSize / 2), quarter = image.at(column(0.25), kSize / 2);
    const double centreX = -1.0 + (column(0.0) + 0.5) * kPixel, quarterX = -1.0 + (column(0.25) + 0.5) * kPixel;
    const double expectedCentre = (0.5 - (centreX - 0.5 + 1.5) / 2.0) + 0.5, expectedQuarter = 1.0 - (quarterX - 0.5 + 1.5) / 2.0;
    check(std::abs(centre - expectedCentre) < 0.03, "a pixel's value is the covered fraction of the shutter (" +
          std::to_string(centre) + " vs " + std::to_string(expectedCentre) + ")");
    check(std::abs(quarter - expectedQuarter) < 0.03, "a pixel's value is the covered fraction of the shutter (" +
          std::to_string(quarter) + " vs " + std::to_string(expectedQuarter) + ")");
    std::cout << "moving sphere: pixel " << centre << " (covered " << expectedCentre << "), pixel " << quarter
              << " (covered " << expectedQuarter << ")\n";
}

// A bar 1.6 x 0.1 turning half a turn: its energy stays the static bar's.
void RotatingBar()
{
    double staticSum = 0.0;
    {
        Fixture f;
        f.Place(f.Quad(prism::Constant(View(Rect(-0.8, 0.8, -0.05, 0.05)))));
        staticSum = Render(f, Camera(), {}, 64, kSize, "bar_static").sum();
    }
    Fixture f;
    f.Place(f.Quad(prism::Constant(View(Rect(-0.8, 0.8, -0.05, 0.05)))),
            {{0.0, RotateZ(0)}, {1.0, RotateZ(90)}, {2.0, RotateZ(180)}});
    const Image image = Render(f, Camera(), {0.0, 2.0}, 512, kSize, "bar_rotating");
    const double ratio = image.sum() / staticSum;
    check(std::abs(ratio - 1.0) < 0.02, "a rotating bar keeps its energy (ratio " + std::to_string(ratio) + ")");
    std::cout << "rotating bar: energy ratio " << ratio << '\n';
}

// A quad that widens from 0.4 to 1.2 over the shutter: its mean area.
void DeformingQuad()
{
    Fixture f;
    f.Place(f.Quad({{0.0, View(Rect(-0.2, 0.2, -0.25, 0.25))}, {1.0, View(Rect(-0.6, 0.6, -0.25, 0.25))}}));
    const Image image = Render(f, Camera(), {0.0, 1.0}, 512, kSize, "quad_deforming");
    const double area = image.sum() * kPixel * kPixel, expected = 0.8 * 0.5;
    check(std::abs(area / expected - 1.0) < 0.01, "a deforming quad's energy is its mean area (" + std::to_string(area) +
          " vs " + std::to_string(expected) + ")");
    std::cout << "deforming quad: area " << area << " (mean " << expected << ")\n";
}

// A quad that is concave at the frame's time and convex at the other step, against its two triangles
// at the frame's time given as faces: a step cut the other way would swap vertices.
void DeformingConcaveQuad()
{
    const Points concave = Make({-.6f, -.5f, 0, 0, .1f, 0, .6f, -.5f, 0, 0, .7f, 0});
    const Points convex = Make({-.6f, -.5f, 0, 0, -.9f, 0, .6f, -.5f, 0, 0, .7f, 0});
    const prism::Sampled<prism::BufferView> points{{0.0, View(concave)}, {1.0, View(convex)}};
    static const std::vector<int32_t> counts{3, 3}, indices{1, 2, 3, 3, 0, 1};
    Fixture quad, triangles;
    quad.Place(quad.Quad(points));
    triangles.Place(triangles.Faces(points, counts, indices));
    const Image image = Render(quad, Camera(), {0.0, 1.0}, 64, kSize, "quad_concave");
    const double difference = Rmse(image, Render(triangles, Camera(), {0.0, 1.0}, 64, kSize, "quad_concave_triangles"));
    check(image.sum() > 0.0 && difference < 1e-6, "a deforming concave quad keeps its triangles (RMSE " +
          std::to_string(difference) + ")");
    std::cout << "deforming concave quad: RMSE to its triangles " << difference << '\n';
}

// Camera moving right vs the world moving left: the same image.
void CameraMotion()
{
    auto scene = [](Fixture& f, bool worldMoves) {
        prism::Sampled<prism::Matrix4d> world = prism::Constant(prism::Matrix4d());
        if (worldMoves) world = {{-0.5, Translate(0.3, 0, 0)}, {0.5, Translate(-0.3, 0, 0)}};
        f.Place(f.Quad(prism::Constant(View(Rect(-0.6, -0.2, -0.3, 0.3)))), world);
        f.Place(f.Quad(prism::Constant(View(Rect(0.1, 0.3, -0.6, 0.0)))), world);
    };
    Fixture a, b;
    scene(a, false);
    scene(b, true);
    prism::CameraDesc moving = Camera(false);
    moving.cameraToWorld = {{-0.5, Translate(-0.3, 0, 5)}, {0.5, Translate(0.3, 0, 5)}};
    const Image cameraMoves = Render(a, moving, {-0.5, 0.5}, 256, kSize, "camera_moving");
    const Image worldMoves = Render(b, Camera(false), {-0.5, 0.5}, 256, kSize, "world_moving");
    const double rmse = Rmse(cameraMoves, worldMoves);
    check(rmse < 0.01, "camera motion equals the inverse world motion (normalized RMSE " + std::to_string(rmse) + ")");
    const Image still = Render(a, Camera(false), {-0.5, 0.5}, 256, kSize, "camera_still");
    check(Rmse(cameraMoves, still) > 0.1, "the moving camera blurs (against the still camera: " +
          std::to_string(Rmse(cameraMoves, still)) + ")");
    // And the camera's shutter overrides the settings'.
    prism::CameraDesc own = moving;
    own.shutter = prism::Shutter{-0.5, 0.5};
    const Image overridden = Render(a, own, {}, 256, kSize, "");
    check(Rmse(overridden, cameraMoves) == 0.0, "CameraDesc::shutter overrides RenderSettings::shutter");
    std::cout << "camera vs world motion: normalized RMSE " << rmse << '\n';
}

// Velocities against the equivalent point samples at the shutter's ends.
void Velocities()
{
    const double tcps = 24.0, vx = 12.0;  // half a scene unit per time code... per second: 0.5 / time code
    std::vector<float> velocity;
    for (int i = 0; i < 4; ++i) velocity.insert(velocity.end(), {float(vx), 0.0f, 0.0f});
    Fixture a, b;
    a.Place(a.Quad(prism::Constant(View(Rect(-0.3, 0.3, -0.3, 0.3))),
                   prism::BufferView::Of(Make(velocity), 3, prism::DataType::Float32)));
    const double offset = vx * 0.5 / tcps;
    b.Place(b.Quad({{-0.5, View(Rect(-0.3 - offset, 0.3 - offset, -0.3, 0.3))},
                    {0.5, View(Rect(-0.3 + offset, 0.3 + offset, -0.3, 0.3))}}));
    const Image moved = Render(a, Camera(), {-0.5, 0.5}, 256, kSize, "velocity_moving");
    const Image sampled = Render(b, Camera(), {-0.5, 0.5}, 256, kSize, "velocity_samples");
    const double rmse = Rmse(moved, sampled);
    check(rmse < 1e-3, "velocities render as the equivalent point samples (normalized RMSE " + std::to_string(rmse) + ")");
    Fixture c;
    c.Place(c.Quad(prism::Constant(View(Rect(-0.3, 0.3, -0.3, 0.3)))));
    const Image still = Render(c, Camera(), {-0.5, 0.5}, 256, kSize, "");
    check(Rmse(moved, still) > 0.1, "velocities blur (against the still quad: " + std::to_string(Rmse(moved, still)) + ")");
    std::cout << "velocities vs samples: normalized RMSE " << rmse << '\n';
}

// A moving emissive quad lighting a floor (docs/motion_blur.md): next-event estimation samples it where it is at each path's
// time. At a high sample count the floor's light agrees with BSDF sampling
// alone (PRISM_MOTION_LIGHTS=bsdf: moving emitters out of the light table),
// and at an equal count it is less noisy.
void MovingEmitterLighting()
{
    auto render = [](bool bsdf, int samples, uint32_t seed, std::string const& name) {
#ifdef _WIN32
        _putenv_s("PRISM_MOTION_LIGHTS", bsdf ? "bsdf" : "");
#else
        if (bsdf) setenv("PRISM_MOTION_LIGHTS", "bsdf", 1);
        else unsetenv("PRISM_MOTION_LIGHTS");
#endif
        Fixture f;
        prism::MaterialDesc diffuse;
        diffuse.kind = prism::MaterialDesc::Kind::Diffuse;
        diffuse.color = prism::Color3(0.8f);
        const prism::MaterialId floor = f.scene.addMaterial(diffuse);
        f.Place(f.Quad(prism::Constant(View(Rect(-1.2, 1.2, -1.2, 1.2)))), prism::Constant(prism::Matrix4d()), floor);
        // Facing down (-z) at z = 0.4, sliding from x = -0.5 to 0.5.
        static const Points emitter = Make({-0.15f, -0.15f, 0, -0.15f, 0.15f, 0, 0.15f, 0.15f, 0, 0.15f, -0.15f, 0});
        f.Place(f.Quad(prism::Constant(View(emitter))), {{0.0, Translate(-0.5, 0, 0.4)}, {1.0, Translate(0.5, 0, 0.4)}});
        return Render(f, Camera(), {0.0, 1.0}, samples, 32, name, seed);
    };
    const Image nee = render(false, 2048, 0, "emitter_nee");
    const Image bsdf = render(true, 8192, 0, "emitter_bsdf");
    const double meanRatio = nee.sum() / bsdf.sum();
    const double rmse = Rmse(nee, bsdf);
    check(std::abs(meanRatio - 1.0) < 0.01, "the moving emitter's light converges to the BSDF-only estimate (mean ratio " +
          std::to_string(meanRatio) + ")");
    check(rmse < 0.05, "the moving emitter's light matches the BSDF-only image (normalized RMSE " + std::to_string(rmse) + ")");
    // Noise at 16 samples: two seeds of each.
    const double neeNoise = Rmse(render(false, 16, 1, ""), render(false, 16, 2, ""));
    const double bsdfNoise = Rmse(render(true, 16, 1, ""), render(true, 16, 2, ""));
    check(neeNoise < 0.75 * bsdfNoise, "sampling the moving emitter lowers the noise (normalized RMSE between seeds " +
          std::to_string(neeNoise) + " with, " + std::to_string(bsdfNoise) + " without)");
#ifdef _WIN32
    _putenv_s("PRISM_MOTION_LIGHTS", "");
#else
    unsetenv("PRISM_MOTION_LIGHTS");
#endif
    std::cout << "moving emitter: mean ratio to BSDF-only " << meanRatio << ", normalized RMSE " << rmse
              << "; noise at 16 spp " << neeNoise << " (NEE) vs " << bsdfNoise << " (BSDF only)\n";
}

// Motion off: the frame time's instant, bit for bit.
void MotionOff()
{
    auto build = [](Fixture& f, bool samples) {
        prism::Sampled<prism::Matrix4d> world = prism::Constant(Translate(0.1, 0, 0));
        prism::Sampled<prism::BufferView> points = prism::Constant(View(Rect(-0.3, 0.3, -0.3, 0.3)));
        if (samples) {
            world = {{-1.0, Translate(-0.5, 0, 0)}, {0.0, Translate(0.1, 0, 0)}, {1.0, Translate(0.7, 0, 0)}};
            points = {{-1.0, View(Rect(-0.1, 0.1, -0.3, 0.3))}, {0.0, View(Rect(-0.3, 0.3, -0.3, 0.3))}};
        }
        f.Place(f.Quad(points), world);
        static const std::vector<float> center{0, 0.6f, 0}, radius{0.2f};
        prism::SpheresDesc spheres;
        spheres.centers = prism::Constant(prism::BufferView::Of(center, 3, prism::DataType::Float32));
        spheres.radii = prism::BufferView::Of(radius, 1, prism::DataType::Float32);
        prism::Sampled<prism::Matrix4d> sphere = prism::Constant(prism::Matrix4d());
        if (samples) sphere = {{0.0, prism::Matrix4d()}, {1.0, Translate(0.5, 0, 0)}};
        f.Place(f.scene.addSpheres(spheres), sphere);
    };
    Fixture reference;
    build(reference, false);
    const Image instant = Render(reference, Camera(false), {}, 16, 32, "");
    for (prism::Shutter shutter : {prism::Shutter{}, prism::Shutter{0.5, 0.5}}) {
        Fixture f;
        build(f, true);
        prism::CameraDesc camera = Camera(false);
        camera.cameraToWorld = {{0.0, Translate(0, 0, 5)}, {1.0, Translate(1, 0, 5)}};
        const Image image = Render(f, camera, shutter, 16, 32, "");
        check(std::memcmp(image.rgb.data(), instant.rgb.data(), image.rgb.size() * sizeof(float)) == 0,
              "a closed shutter renders the frame time's instant bit for bit");
    }
}

// A GPU device (prism_motion_restore_vulkan_test, prism_motion_restore_metal_test):
// one device renders a scene with motion blur off, on, then off again; the
// last is the first bit for bit (the blurring renders' instants and
// structures are undone).
int GpuRestore(prism::DevicePreference device, std::string const& name)
{
    prism::RendererOptions options = Options();
    options.devices.disableVulkan = device != prism::DevicePreference::Vulkan;
    Fixture f(options);
    prism::MaterialDesc diffuse;
    diffuse.kind = prism::MaterialDesc::Kind::Diffuse;
    diffuse.color = prism::Color3(0.8f);
    const prism::MaterialId floor = f.scene.addMaterial(diffuse);
    f.Place(f.Quad(prism::Constant(View(Rect(-1.2, 1.2, -1.2, 1.2)))), prism::Constant(prism::Matrix4d()), floor);
    static const Points emitter = Make({-0.15f, -0.15f, 0, -0.15f, 0.15f, 0, 0.15f, 0.15f, 0, 0.15f, -0.15f, 0});
    static const Points wider = Make({-0.3f, -0.15f, 0, -0.3f, 0.15f, 0, 0.3f, 0.15f, 0, 0.3f, -0.15f, 0});
    // A sliding, turning emitter whose points stretch (an instance update,
    // a vertex update and refit, a moving light).
    f.Place(f.Quad({{0.0, View(emitter)}, {1.0, View(wider)}}),
            {{0.0, Translate(-0.5, 0, 0.4)}, {1.0, RotateZ(40) * Translate(0.5, 0, 0.4)}});
    const Image before = Render(f, Camera(), {}, 8, 32, "", 0, device);
    const Image blurred = Render(f, Camera(), {0.0, 1.0}, 8, 32, "", 0, device);
    const Image after = Render(f, Camera(), {}, 8, 32, "", 0, device);
    check(std::memcmp(before.rgb.data(), after.rgb.data(), before.rgb.size() * sizeof(float)) == 0,
          name + ": motion blur off after a blurring render is the image before it, bit for bit");
    check(Rmse(blurred, before) > 0.05,
          name + " blurs (against the instant: " + std::to_string(Rmse(blurred, before)) + ")");
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << name << ": blur off, on, off: the instant restored bit for bit\n";
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc > 1 && std::string(argv[1]) == "--vulkan-restore") return GpuRestore(prism::DevicePreference::Vulkan, "Vulkan");
    if (argc > 1 && std::string(argv[1]) == "--metal-restore") return GpuRestore(prism::DevicePreference::Metal, "Metal");
    if (argc > 1) g_output = argv[1];
    {
        prism::Renderer renderer(Options());
        check(renderer.capabilities().motionBlur, "the renderer blurs (the CPU device)");
        bool cpu = false;
        for (prism::DeviceInfo const& device : renderer.devices())
            if (device.kind == prism::DeviceKind::Cpu) cpu = device.motionBlur;
        check(cpu, "the CPU device reports motion blur");
    }
    MovingQuad();
    MovingSphere();
    RotatingBar();
    DeformingQuad();
    DeformingConcaveQuad();
    CameraMotion();
    Velocities();
    MovingEmitterLighting();
    MotionOff();
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "motion blur renders: all checks passed\n";
    return 0;
}
