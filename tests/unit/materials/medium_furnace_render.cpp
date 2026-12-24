// Random walks in homogeneous media under a constant dome of radiance 1. A
// sphere of a medium that absorbs nothing shows 1 in every channel, whatever
// the channels' densities; a coloured medium shows in each channel what the
// grey medium of that channel's coefficients shows; and no pixel holds the
// light of many in one rare walk. Index-matched and refracting boundaries,
// media compiled from MDL. On the GPU devices a preview and passes traced in
// parts hold the values of single dispatches, and a view that turns from the
// empty dome to a dense medium starts with a small part.
//   prism_medium_furnace_render_test <cpu|vulkan|metal> [width: only that turn]
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include "material/material_environment.h"
#include "material/materialx/mdl_generator.h"
#include "material/materialx/shared_mdl_context.h"
#include "material/mdl/backend_compiler.h"
#include "material/mdl/context.h"
#include "material/mdl/material_compiler.h"
#include "material/mdl/mdl_material.h"
#include "scene/scene_internal.h"
#include "../../hydra/cerr_capture.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

int failures = 0;

void Check(bool ok, std::string const& what)
{
    if (ok) return;
    std::printf("FAILED: %s\n", what.c_str());
    ++failures;
}

std::shared_ptr<MDLMaterial> Medium(mdl::Context& context, std::string const& mdlPath, bool refracting,
                                    Color3 const& scattering, Color3 const& absorption)
{
    static int count = 0;
    auto color = [](Color3 const& c) {
        return "color(" + std::to_string(c[0]) + ", " + std::to_string(c[1]) + ", " + std::to_string(c[2]) + ")";
    };
    GeneratedMDL generated;
    generated.module_name = "::prism_medium_furnace_" + std::to_string(count++);
    generated.mdl_source = "mdl 1.8;\nimport ::df::*;\nexport material probe() = material(\n"
        "    surface: material_surface(scattering: df::specular_bsdf(mode: df::" +
        std::string(refracting ? "scatter_reflect_transmit" : "scatter_transmit") + ")),\n"
        "    ior: color(" + (refracting ? "1.5" : "1.0") + "),\n"
        "    volume: material_volume(scattering: df::anisotropic_vdf(0.0),\n"
        "        absorption_coefficient: " + color(absorption) + ", scattering_coefficient: " + color(scattering) + "));\n";
    generated.success = true;
    mdl::MaterialCompiler compiler(context, mdlPath);
    auto compiled = compiler.compile(generated);
    if (!compiled.compiled_material) throw std::runtime_error(generated.module_name + " does not compile");
    mdl::BackendCompiler backend(context);
    auto target = backend.generate_target_code(compiled);
    // The class is stored for the GPU devices: released and committed, as a material's compile does.
    compiled.release();
    auto material = std::make_shared<MDLMaterial>(std::move(target));
    if (!material->is_valid()) throw std::runtime_error(generated.module_name + " has no native code");
    return material;
}

// From `z` on the axis: every camera ray meets the sphere, within 0.6 of its
// centre, or behind it (z < -1) none.
prism::CameraDesc View(double z, float focalLength = 100)
{
    prism::CameraDesc camera;
    prism::Matrix4d cameraToWorld;
    cameraToWorld[3][2] = z;
    camera.cameraToWorld = prism::Constant(cameraToWorld);
    camera.focalLength = focalLength;
    camera.horizontalAperture = camera.verticalAperture = 20;
    return camera;
}

// A sphere of `material` under the dome, and the options that render it on `device`.
// `shell`: inside a closed opaque sphere, with a distant light beside the dome.
prism::Scene Furnace(prism::Renderer const& renderer, std::shared_ptr<MDLMaterial> const& material,
                     prism::DevicePreference device, prism::SessionOptions& options, bool shell = false)
{
    prism::Scene scene = renderer.createScene();
    const std::vector<float> centers = {0, 0, 0}, radii = {1}, shellRadii = {10};
    prism::SpheresDesc spheres;
    spheres.centers = prism::Constant(prism::BufferView::Of(centers, 3, prism::DataType::Float32));
    spheres.radii = prism::BufferView::Of(radii, 1, prism::DataType::Float32);
    prism::InstanceDesc instance;
    instance.prototype = scene.addSpheres(spheres);
    instance.materials = {prism::detail::SceneAccess::addCompiledMaterial(scene, material, "medium")};
    scene.addInstance(instance);
    if (shell) {
        spheres.radii = prism::BufferView::Of(shellRadii, 1, prism::DataType::Float32);
        prism::InstanceDesc around;
        around.prototype = scene.addSpheres(spheres);
        scene.addInstance(around);
        prism::LightDesc light;
        light.shape = prism::LightDesc::Shape::Distant;
        light.angle = 0;
        scene.addLight(light);
    }
    prism::EnvironmentDesc environment;
    environment.kind = prism::EnvironmentDesc::Kind::Constant;
    environment.color = Color3(1, 1, 1);
    scene.addEnvironment(environment);
    options.device = device;
    options.camera = scene.addCamera(View(4));
    options.settings.adaptiveThreshold = 0.0f;
    scene.commit();
    return scene;
}

prism::Session OpenSession(prism::Renderer const& renderer, prism::Scene const& scene, prism::SessionOptions const& options)
{
    prism::Session session = renderer.createSession(scene, options);
    const prism::DeviceKind expected = options.device == prism::DevicePreference::Cpu   ? prism::DeviceKind::Cpu
                                     : options.device == prism::DevicePreference::Metal ? prism::DeviceKind::Metal
                                                                                        : prism::DeviceKind::Vulkan;
    if (session.device().kind != expected) throw std::runtime_error("no such device: " + session.deviceNote());
    return session;
}

// The image's mean, its standard error (from two seeds) and its largest value, per channel.
struct Light {
    double mean[3] = {}, error[3] = {}, largest = 0.0;
};

Light Render(prism::Renderer const& renderer, std::shared_ptr<MDLMaterial> const& material,
             prism::DevicePreference device, int samples, bool shell = false)
{
    prism::SessionOptions options;
    const prism::Scene scene = Furnace(renderer, material, device, options, shell);
    options.width = options.height = 64;
    options.aovs = {prism::Aov::Color};
    options.settings.samples = samples;
    std::vector<float> images[2];
    for (int seed = 0; seed < 2; ++seed) {
        options.settings.seed = seed + 1;
        prism::Session session = OpenSession(renderer, scene, options);
        const prism::RenderResult result = session.render();
        prism::Image const& image = result.aov(prism::Aov::Color);
        images[seed].assign(image.floats(), image.floats() + size_t(image.width()) * image.height() * image.channels());
    }
    Light light;
    const size_t channels = images[0].size() / (64 * 64), pixels = 64 * 64;
    for (size_t c = 0; c < 3; ++c) {
        double squares = 0.0;
        for (size_t p = 0; p < pixels; ++p) {
            const double a = images[0][p * channels + c], b = images[1][p * channels + c];
            light.mean[c] += 0.5 * (a + b) / pixels;
            squares += 0.25 * (a - b) * (a - b);
            light.largest = std::max(light.largest, std::max(a, b));
        }
        light.error[c] = std::sqrt(squares) / pixels;
    }
    return light;
}

void SetTarget(const char* milliseconds)
{
#ifdef _WIN32
    _putenv_s("PRISM_GPU_BATCH_TARGET_MS", milliseconds);
#else
    setenv("PRISM_GPU_BATCH_TARGET_MS", milliseconds, 1);
#endif
}

// The colour, normals and albedo of a session's preview at full size, then of
// its two passes, with the GPU time that dispatches aim at
// (PRISM_GPU_BATCH_TARGET_MS); `dispatches` is the number of each.
std::vector<float> Progressive(prism::Renderer const& renderer, std::shared_ptr<MDLMaterial> const& material,
                               prism::DevicePreference device, const char* targetMs, std::vector<int>& dispatches)
{
    SetTarget(targetMs);
    prism::SessionOptions options;
    const prism::Scene scene = Furnace(renderer, material, device, options);
    options.width = options.height = 128;
    options.aovs = {prism::Aov::Color, prism::Aov::Normal, prism::Aov::Albedo};
    options.progressive.adaptivePreview = false;
    options.progressive.gpuPreparationPreview = false;
    options.progressive.refinementDelayMs = 2000; // the preview stays that long
    options.settings.samples = 2;
    prism::Session session = OpenSession(renderer, scene, options);
    session.prepare();
    prism_test::ScopedCerrCapture capture;
    session.start();
    std::vector<prism::Image> images(options.aovs.size());
    const auto published = [&] {
        for (size_t i = 0; i < images.size(); ++i)
            if ((images[i] = session.aov(options.aovs[i])).empty()) return false;
        return true;
    };
    std::vector<float> values;
    const auto keep = [&] {
        for (prism::Image const& image : images)
            if (!image.empty())
                values.insert(values.end(), image.floats(),
                              image.floats() + size_t(image.width()) * image.height() * image.channels());
    };
    using Clock = std::chrono::steady_clock;
    const auto end = Clock::now() + std::chrono::seconds(120);
    while (!published() && Clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    Check(session.status().samples == 0, "the preview was replaced before it was read");
    keep();
    session.wait();
    published();
    keep();
    const std::string log = capture.End();
    for (size_t at = log.find(" dispatches,"); at != std::string::npos; at = log.find(" dispatches,", at + 1))
        dispatches.push_back(std::atoi(log.c_str() + log.rfind(' ', at - 1)));
    return values;
}

// A session looks away from the sphere until its previews have the full size,
// then at it: the cheapest paths, then the dearest.
void Turn(prism::Renderer const& renderer, std::shared_ptr<MDLMaterial> const& material, prism::DevicePreference device,
          unsigned width)
{
    SetTarget("");
    prism::SessionOptions options;
    const prism::Scene scene = Furnace(renderer, material, device, options);
    options.width = options.height = width;
    options.aovs = {prism::Aov::Color};
    options.progressive.gpuPreparationPreview = false;
    options.progressive.previewTargetMs = 1000;
    options.settings.samples = 1;
    prism::Session session = OpenSession(renderer, scene, options);
    session.prepare();
    std::string preview;
    int dispatches = 0;
    // Runs the preview and the pass of a view; `preview` is the preview's size.
    const auto show = [&](const char* view, prism::CameraDesc const& camera) {
        prism_test::ScopedCerrCapture capture;
        session.setCamera(camera);
        session.start();
        session.wait();
        const std::string log = capture.End();
        std::cerr << view << ":\n" << log;
        const size_t at = log.find("GPU preview: "), end = log.find(',', at), parts = log.find(" dispatches,", at);
        preview = at == std::string::npos ? "" : log.substr(at + 13, end - at - 13);
        dispatches = at == std::string::npos ? 0 : std::atoi(log.c_str() + log.rfind(' ', parts - 1));
    };
    show("dome", View(-4));
    const std::string full = std::to_string(width) + "x" + std::to_string(width);
    for (int turn = 1; turn < 16 && preview != full; ++turn) show("dome", View(-4, 100.0f + float(turn)));
    show("medium", View(4));
    Check(preview == full && dispatches > 1, "the first view of the medium is not traced in parts");
}

} // namespace

int main(int argc, char** argv)
{
    const char* libraries = std::getenv("PRISM_MATERIALX_LIBRARY_PATH");
    const char* mdlPath = std::getenv("PRISM_MATERIALX_MDL");
    if (!libraries || !*libraries || !mdlPath || !*mdlPath) return 77;
    const std::string name = argc > 1 ? argv[1] : "cpu";
    const prism::DevicePreference device = name == "metal"    ? prism::DevicePreference::Metal
                                           : name == "vulkan" ? prism::DevicePreference::Vulkan
                                                              : prism::DevicePreference::Cpu;
    try {
        prism::RendererOptions options = prism::RendererOptions::FromEnvironment();
        options.color = {};
        options.debugCategories.push_back("gpu"); // the number of dispatches (Progressive)
        const prism::Renderer renderer(options);
        mdl::Context& context = prism::materials::SharedMdlContext();
        if (!context.is_valid()) throw std::runtime_error("no MDL");
        struct Case {
            const char* name;
            bool white, refracting;
            Color3 scattering, absorption;
            int samples;
            double tolerance; // beside the noise: the light the longest walks lose
        };
        const Color3 none(0.0f);
        const auto dense = [&] { return Medium(context, mdlPath, false, {200, 200, 200}, none); };
        if (argc > 2) {
            Turn(renderer, dense(), device, unsigned(std::atoi(argv[2])));
            return failures ? 1 : 0;
        }
        const Case cases[] = {
            {"white", true, false, {10, 25, 50}, none, 16, 0.002},
            {"white, refracting", true, true, {10, 25, 50}, none, 16, 0.002},
            {"white, 400 mean free paths", true, false, {200, 200, 200}, none, 8, 0.012},
            {"white, thin", true, false, {0.05f, 0.1f, 0.3f}, none, 32, 0.002},
            {"coloured", false, false, {9.906f, 26.45f, 40}, {0.094f, 2.55f, 10}, 32, 0.002},
            {"coloured, refracting", false, true, {9.906f, 26.45f, 40}, {0.094f, 2.55f, 10}, 32, 0.002},
            {"red absorbs, green scatters", false, false, {0, 10, 30}, {3, 0, 10}, 32, 0.002},
        };
        for (Case const& c : cases) {
            const Light light = Render(renderer, Medium(context, mdlPath, c.refracting, c.scattering, c.absorption), device,
                                       c.samples);
            double expected[3] = {1, 1, 1}, error[3] = {};
            for (int i = 0; i < 3 && !c.white; ++i) {
                const Light grey = Render(renderer, Medium(context, mdlPath, c.refracting, Color3(c.scattering[i]),
                                                           Color3(c.absorption[i])), device, c.samples);
                expected[i] = grey.mean[i];
                error[i] = grey.error[i];
            }
            std::printf("%-28s", c.name);
            for (int i = 0; i < 3; ++i) std::printf(" %.4f +- %.4f (%.4f)", light.mean[i], light.error[i], expected[i]);
            std::printf(" largest pixel %.3f\n", light.largest);
            for (int i = 0; i < 3; ++i) {
                const std::string channel = std::string(c.name) + ", channel " + std::to_string(i);
                Check(light.error[i] < 0.01, channel + ": noisy");
                Check(std::abs(light.mean[i] - expected[i]) < 5.0 * std::hypot(light.error[i], error[i]) + c.tolerance,
                      channel + ": wrong mean");
            }
            Check(light.largest < 8.0, std::string(c.name) + ": a pixel holds a rare bright walk");
        }
        // A shadow ray from the medium that misses the shell shows the dome or the distant light.
        const Light shell = Render(renderer, Medium(context, mdlPath, false, {10, 25, 50}, none), device, 16, true);
        std::printf("in a closed shell: largest pixel %.3f\n", shell.largest);
        Check(shell.largest == 0.0, "light reaches a medium in a closed shell");
        if (device != prism::DevicePreference::Cpu) {
            const auto medium = Medium(context, mdlPath, true, {9.906f, 26.45f, 40}, {0.094f, 2.55f, 10});
            std::vector<int> parts, one;
            const std::vector<float> inParts = Progressive(renderer, medium, device, "0.001", parts);
            const std::vector<float> whole = Progressive(renderer, medium, device, "10000", one);
            std::printf("preview and passes: %zu values\n", whole.size());
            Check(parts.size() == 3 && *std::min_element(parts.begin(), parts.end()) >= 8 &&
                      one == std::vector<int>{1, 1, 1},
                  "the preview and the passes are not traced in parts");
            Check(whole.size() == size_t(128) * 128 * 20 && inParts.size() == whole.size() &&
                      std::memcmp(inParts.data(), whole.data(), whole.size() * sizeof(float)) == 0,
                  "a preview or a pass traced in parts differs");
            Turn(renderer, dense(), device, 512);
        }
    } catch (std::exception const& e) {
        std::fprintf(stderr, "FAILED: %s\n", e.what());
        return 1;
    }
    return failures ? 1 : 0;
}
