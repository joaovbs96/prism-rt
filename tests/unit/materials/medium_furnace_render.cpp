// Random walks in homogeneous media under a constant dome of radiance 1. A
// sphere of a medium that absorbs nothing shows 1 in every channel, whatever
// the channels' densities; a coloured medium shows in each channel what the
// grey medium of that channel's coefficients shows; and no pixel holds the
// light of many in one rare walk. Index-matched and refracting boundaries,
// media compiled from MDL.
//   prism_medium_furnace_render_test <cpu|vulkan|metal>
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

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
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

// The image's mean, its standard error (from two seeds) and its largest value, per channel.
struct Light {
    double mean[3] = {}, error[3] = {}, largest = 0.0;
};

Light Render(prism::Renderer const& renderer, std::shared_ptr<MDLMaterial> const& material,
             prism::DevicePreference device, int samples)
{
    prism::Scene scene = renderer.createScene();
    const std::vector<float> centers = {0, 0, 0}, radii = {1};
    prism::SpheresDesc spheres;
    spheres.centers = prism::Constant(prism::BufferView::Of(centers, 3, prism::DataType::Float32));
    spheres.radii = prism::BufferView::Of(radii, 1, prism::DataType::Float32);
    prism::InstanceDesc instance;
    instance.prototype = scene.addSpheres(spheres);
    instance.materials = {prism::detail::SceneAccess::addCompiledMaterial(scene, material, "medium")};
    scene.addInstance(instance);
    prism::EnvironmentDesc environment;
    environment.kind = prism::EnvironmentDesc::Kind::Constant;
    environment.color = Color3(1, 1, 1);
    scene.addEnvironment(environment);
    // Every camera ray meets the sphere, within 0.6 of its centre.
    prism::CameraDesc camera;
    prism::Matrix4d cameraToWorld;
    cameraToWorld[3][2] = 4;
    camera.cameraToWorld = prism::Constant(cameraToWorld);
    camera.focalLength = 100;
    camera.horizontalAperture = camera.verticalAperture = 20;
    prism::SessionOptions options;
    options.device = device;
    options.width = options.height = 64;
    options.camera = scene.addCamera(camera);
    options.aovs = {prism::Aov::Color};
    options.settings.samples = samples;
    options.settings.adaptiveThreshold = 0.0f;
    scene.commit();
    std::vector<float> images[2];
    for (int seed = 0; seed < 2; ++seed) {
        options.settings.seed = seed + 1;
        prism::Session session = renderer.createSession(scene, options);
        const prism::DeviceKind expected = device == prism::DevicePreference::Cpu   ? prism::DeviceKind::Cpu
                                         : device == prism::DevicePreference::Metal ? prism::DeviceKind::Metal
                                                                                    : prism::DeviceKind::Vulkan;
        if (session.device().kind != expected) throw std::runtime_error("no such device: " + session.deviceNote());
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
    } catch (std::exception const& e) {
        std::fprintf(stderr, "FAILED: %s\n", e.what());
        return 1;
    }
    return failures ? 1 : 0;
}
