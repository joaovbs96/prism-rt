// Shadow catchers (InstanceDesc::shadowCatcher): the shadows of a distant
// light and a constant dome against their exact values, and what a catcher
// leaves alone: the background, the objects, the light other objects receive.
//   prism_shadow_catcher_test [--device vulkan|metal]
// --device renders the shadows of every kind of object, and the error at two
// sample counts, on a GPU device. Exit code 77: there is none.
#include <prism/backdrop.h>
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include "scene/scene_internal.h"
#include "scene/scene_manager.h"
#include "scene/volume_grid.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

prism::DevicePreference device = prism::DevicePreference::Cpu;

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

prism::RendererOptions rendererOptions()
{
    prism::RendererOptions result = prism::RendererOptions::FromEnvironment();
    result.color = {};
    result.color.workingSpace = "lin_rec709";
    return result;
}

// A rotation that turns the local -Z axis to `direction`, then a move.
prism::Matrix4d aim(double dx, double dy, double dz, double px = 0, double py = 0, double pz = 0)
{
    const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
    const double z[3] = {-dx / length, -dy / length, -dz / length};
    const double up[3] = {std::abs(z[1]) < 0.9 ? 0.0 : 1.0, std::abs(z[1]) < 0.9 ? 1.0 : 0.0, 0.0};
    double x[3] = {up[1] * z[2] - up[2] * z[1], up[2] * z[0] - up[0] * z[2], up[0] * z[1] - up[1] * z[0]};
    const double width = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
    for (double& v : x) v /= width;
    const double y[3] = {z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0]};
    prism::Matrix4d m;
    for (int k = 0; k < 3; ++k) {
        m[0][k] = x[k];
        m[1][k] = y[k];
        m[2][k] = z[k];
    }
    m[3][0] = px; m[3][1] = py; m[3][2] = pz;
    return m;
}

constexpr unsigned kSize = 64;

// A scene seen from above: an orthographic camera at height 10 over
// [-4, 4]^2, x to the right and z down the image.
struct Stage {
    prism::Scene scene;
    explicit Stage(prism::Renderer const& renderer,
                   prism::CurveAcceleration acceleration = prism::CurveAcceleration::Balanced)
        : scene(renderer.createScene(options(acceleration)))
    {
    }
    static prism::SceneOptions options(prism::CurveAcceleration acceleration)
    {
        prism::SceneOptions result;
        result.defaultDome = false;
        result.curveAcceleration = acceleration;
        return result;
    }

    static prism::BufferView floats(std::vector<float> values, uint32_t components)
    {
        return prism::BufferView::Of(std::make_shared<const std::vector<float>>(std::move(values)), components,
                                     prism::DataType::Float32);
    }

    prism::MaterialId diffuse(Color3 color, float opacity = 1.0f)
    {
        prism::MaterialDesc material;
        material.color = color;
        material.opacity = opacity;
        return scene.addMaterial(material);
    }

    // A horizontal rectangle at height y.
    prism::InstanceDesc rectangle(double x0, double z0, double x1, double z1, double y, bool catcher)
    {
        const float a = float(x0), b = float(x1), c = float(z0), d = float(z1), h = float(y);
        prism::MeshDesc mesh;
        mesh.points = prism::Constant(floats({a, h, c, a, h, d, b, h, d, b, h, c}, 3));
        mesh.faceVertexIndices = prism::BufferView::Of(
            std::make_shared<const std::vector<int32_t>>(std::vector<int32_t>{0, 1, 2, 0, 2, 3}), 1,
            prism::DataType::Int32);
        prism::InstanceDesc instance;
        instance.prototype = scene.addMesh(mesh);
        instance.shadowCatcher = catcher;
        return instance;
    }
    prism::InstanceDesc floor(bool catcher = true) { return rectangle(-6, -6, 6, 6, 0, catcher); }

    prism::InstanceDesc sphere(float x, float y, float z, float radius)
    {
        prism::SpheresDesc spheres;
        spheres.centers = prism::Constant(floats({x, y, z}, 3));
        spheres.radii = floats({radius}, 1);
        prism::InstanceDesc instance;
        instance.prototype = scene.addSpheres(spheres);
        return instance;
    }

    // A curve along z from -1 to 1 at height y.
    prism::InstanceDesc strand(prism::CurvesDesc::Type type, float y, float radius)
    {
        prism::CurvesDesc curves;
        curves.type = type;
        curves.points = prism::Constant(floats({0, y, -1, 0, y, -0.3f, 0, y, 0.3f, 0, y, 1}, 3));
        curves.curveVertexCounts = prism::BufferView::Of(
            std::make_shared<const std::vector<int32_t>>(std::vector<int32_t>{4}), 1, prism::DataType::Int32);
        curves.widths = floats({2.0f * radius}, 1);
        curves.widthsInterpolation = prism::Interpolation::Constant;
        prism::InstanceDesc instance;
        instance.prototype = scene.addCurves(curves);
        return instance;
    }

    // An absorbing box over [-0.5, 0.5]^2, 0.5 thick and centred at height y.
    prism::InstanceDesc fog(double y, float extinction)
    {
        prism::VolumeFieldDesc density;
        density.dims = {10, 5, 10};
        density.values = floats(std::vector<float>(500, 1.0f), 1);
        for (int k = 0; k < 3; ++k) density.indexToObject[k][k] = 0.1;
        density.indexToObject[3][0] = density.indexToObject[3][2] = -0.45;
        density.indexToObject[3][1] = y - 0.2;
        prism::VolumeDesc volume;
        volume.fields = {density};
        volume.extinction = Color3(extinction);
        volume.albedo = Color3(0.0f);
        prism::InstanceDesc instance;
        instance.prototype = scene.addVolume(volume);
        return instance;
    }

    prism::LightDesc distant(double dx, double dy, double dz, float intensity = 1.0f)
    {
        prism::LightDesc light;
        light.shape = prism::LightDesc::Shape::Distant;
        light.angle = 0.0f;
        light.intensity = intensity;
        light.transform = prism::Constant(aim(dx, dy, dz));
        return light;
    }

    void dome(Color3 color)
    {
        prism::EnvironmentDesc environment;
        environment.kind = prism::EnvironmentDesc::Kind::Constant;
        environment.color = color;
        scene.addEnvironment(environment);
    }
};

struct View {
    int samples = 16;
    bool background = false;  // the dome is visible to the camera
    float adaptive = 0.0f;
    bool denoise = false;
    bool center = true;
    unsigned seed = 0;
    unsigned size = kSize;
};

struct Picture {
    std::vector<float> rgba;
    std::vector<Color3> layers;  // diffuse + specular + emission
    float const* at(unsigned x, unsigned y) const { return rgba.data() + 4 * (size_t(y) * kSize + x); }
    float alpha(unsigned x, unsigned y) const { return at(x, y)[3]; }
};

// World x or z of a pixel's centre.
double world(unsigned pixel) { return -4.0 + 8.0 * (pixel + 0.5) / kSize; }

prism::SessionOptions sessionOptions(View const& view)
{
    prism::SessionOptions options;
    options.device = device;
    options.allowFallback = device == prism::DevicePreference::Cpu;
    options.width = options.height = view.size;
    prism::CameraDesc camera;
    camera.projection = prism::CameraDesc::Projection::Orthographic;
    camera.horizontalAperture = camera.verticalAperture = 80.0f;
    prism::Matrix4d m;  // looks down: right +x, up -z
    m[0][0] = 1; m[0][1] = 0; m[0][2] = 0;
    m[1][0] = 0; m[1][1] = 0; m[1][2] = -1;
    m[2][0] = 0; m[2][1] = 1; m[2][2] = 0;
    m[3][1] = 10;
    camera.cameraToWorld = prism::Constant(m);
    options.cameraDesc = camera;
    options.aovs = {prism::Aov::Color, prism::Aov::Diffuse, prism::Aov::Specular, prism::Aov::Emission};
    if (view.denoise) options.aovs.push_back(prism::Aov::Denoised);
    options.settings.samples = view.samples;
    options.settings.seed = view.seed;
    options.settings.adaptiveThreshold = view.adaptive;
    options.settings.domeCameraVisibility = view.background;
    if (view.center) options.settings.pixelSampling = prism::PixelSampling::Center;
    return options;
}

Picture render(prism::Renderer const& renderer, Stage& stage, View const& view)
{
    stage.scene.commit();
    prism::Session session = renderer.createSession(stage.scene, sessionOptions(view));
    const prism::RenderResult result = session.render();
    Picture picture;
    prism::Image const& color = result.aov(view.denoise ? prism::Aov::Denoised : prism::Aov::Color);
    picture.rgba.assign(color.floats(), color.floats() + color.pixelCount() * 4);
    picture.layers.assign(color.pixelCount(), Color3(0.0f));
    for (prism::Aov aov : {prism::Aov::Diffuse, prism::Aov::Specular, prism::Aov::Emission}) {
        prism::Image const& image = result.aov(aov);
        for (size_t i = 0; i < image.pixelCount(); ++i) {
            float const* p = image.floats() + i * image.channels();
            picture.layers[i] += Color3(p[0], p[1], p[2]);
        }
    }
    return picture;
}

// The largest difference of the alphas from `expected(x, z)`; NaN skips a pixel.
double alphaError(Picture const& picture, std::function<double(double, double)> const& expected)
{
    double worst = 0.0;
    for (unsigned y = 0; y < kSize; ++y)
        for (unsigned x = 0; x < kSize; ++x) {
            const double want = expected(world(x), world(y));
            if (!std::isnan(want)) worst = std::max(worst, std::abs(want - picture.alpha(x, y)));
        }
    return worst;
}

bool inside(double x, double z, double x0, double z0, double x1, double z1)
{
    return x > x0 && x < x1 && z > z0 && z < z1;
}

// A distant light at 45 degrees and a rectangle 1 above the catcher: its
// shadow lies 1 to the side, with a sharp edge.
void distantLight(prism::Renderer const& renderer)
{
    auto build = [&](bool object, float opacity) {
        Stage stage(renderer);
        prism::InstanceDesc floor = stage.floor();
        floor.materials = {stage.diffuse(Color3(0.8f, 0.2f, 0.1f), opacity)};
        stage.scene.addInstance(floor);
        if (object) stage.scene.addInstance(stage.rectangle(-1, -1, 1, 1, 1, false));
        stage.scene.addLight(stage.distant(1, -1, 0));
        return stage;
    };
    auto shadow = [](double weight) {
        return [weight](double x, double z) {
            return inside(x, z, -1, -1, 1, 1) ? 1.0 : inside(x, z, 0, -1, 2, 1) ? weight : 0.0;
        };
    };
    Stage lit = build(true, 1.0f);
    const Picture picture = render(renderer, lit, {});
    check(alphaError(picture, shadow(1.0)) == 0.0, "a distant light's shadow is where it belongs, alpha 1");
    bool black = true;
    for (unsigned y = 0; y < kSize; ++y)
        for (unsigned x = 0; x < kSize; ++x)
            if (!inside(world(x), world(y), -1, -1, 1, 1))
                black = black && picture.at(x, y)[0] == 0.0f && picture.at(x, y)[1] == 0.0f && picture.at(x, y)[2] == 0.0f;
    check(black, "a catcher has no colour of its own");

    Stage alone = build(false, 1.0f);
    check(alphaError(render(renderer, alone, {}), [](double, double) { return 0.0; }) == 0.0,
          "a catcher without objects is invisible");

    Stage absent = build(true, 0.0f);
    check(alphaError(render(renderer, absent, {}), shadow(0.0)) == 0.0, "a catcher's cutouts catch no shadow");
    Stage half = build(true, 0.5f);
    View view;
    view.samples = 1024;
    check(alphaError(render(renderer, half, view), shadow(0.5)) < 0.08, "a half-cut catcher catches half of the shadow");
}

// The exact shadow of a sphere of radius r at height h under a constant dome:
// the part of the cosine-weighted hemisphere it covers, r^2 h / d^3.
double sphereShadow(double x, double z, double r, double h)
{
    const double d2 = x * x + z * z + h * h;
    return std::hypot(x, z) < r + 0.05 ? std::nan("") : r * r * h / (d2 * std::sqrt(d2));
}

void domeLight(prism::Renderer const& renderer)
{
    const float r = 0.8f, h = 1.0f;
    const Color3 color(0.4f, 0.6f, 0.9f);
    Stage stage(renderer);
    stage.scene.addInstance(stage.floor());
    stage.scene.addInstance(stage.sphere(0, h, 0, r));
    stage.dome(color);
    View view;
    view.samples = 256;
    const Picture hidden = render(renderer, stage, view);
    double sum = 0.0, squares = 0.0;
    size_t count = 0;
    for (unsigned y = 0; y < kSize; ++y)
        for (unsigned x = 0; x < kSize; ++x) {
            const double want = sphereShadow(world(x), world(y), r, h);
            if (std::isnan(want)) continue;
            const double error = hidden.alpha(x, y) - want;
            sum += error;
            squares += error * error;
            ++count;
        }
    const double mean = sum / double(count), rms = std::sqrt(squares / double(count));
    check(std::abs(mean) < 0.003, "a dome's shadow has the exact mean (off by " + std::to_string(mean) + ")");
    check(rms < 0.02, "a dome's shadow is close to the exact one (rms " + std::to_string(rms) + ")");

    // Over the visible dome the same shadow darkens what lies behind.
    view.background = true;
    const Picture visible = render(renderer, stage, view);
    double worst = 0.0, layers = 0.0;
    for (unsigned y = 0; y < kSize; ++y)
        for (unsigned x = 0; x < kSize; ++x) {
            const Color3 sumOfLayers = visible.layers[size_t(y) * kSize + x];
            for (int c = 0; c < 3; ++c)
                layers = std::max(layers, std::abs(double(sumOfLayers[c]) - visible.at(x, y)[c]));
            if (std::isnan(sphereShadow(world(x), world(y), r, h))) continue;
            // The hidden dome's alpha is clamped, the darkening is not.
            for (int c = 0; c < 3; ++c)
                worst = std::max(worst, std::abs(visible.at(x, y)[c] - (1.0 - hidden.alpha(x, y)) * color[c]));
        }
    check(worst < 0.01, "the shadow over the visible dome is the hidden dome's alpha (" + std::to_string(worst) + ")");
    check(layers < 1e-4, "the light AOVs add up to the colour (" + std::to_string(layers) + ")");

    // Adaptive sampling sees the noise of an alpha without colour.
    view.background = false;
    view.samples = 512;
    view.adaptive = 0.01f;
    const Picture adaptive = render(renderer, stage, view);
    double adaptiveSquares = 0.0;
    for (unsigned y = 0; y < kSize; ++y)
        for (unsigned x = 0; x < kSize; ++x) {
            const double want = sphereShadow(world(x), world(y), r, h);
            if (!std::isnan(want)) adaptiveSquares += (adaptive.alpha(x, y) - want) * (adaptive.alpha(x, y) - want);
        }
    const double adaptiveRms = std::sqrt(adaptiveSquares / double(count));
    check(adaptiveRms < 0.025, "adaptive sampling finishes the shadow (rms " + std::to_string(adaptiveRms) + ")");
}

// Many short renders average to the long one: the ratio is not biased.
void unbiased(prism::Renderer const& renderer)
{
    const float r = 0.8f, h = 1.0f;
    Stage stage(renderer);
    stage.scene.addInstance(stage.floor());
    stage.scene.addInstance(stage.sphere(0, h, 0, r));
    stage.dome(Color3(0.5f));
    stage.scene.addLight(stage.distant(0.6, -1, 0.2, 2.0f));
    prism::LightDesc lamp;
    lamp.shape = prism::LightDesc::Shape::Sphere;
    lamp.radius = 0.3f;
    lamp.intensity = 40.0f;
    lamp.transform = prism::Constant(aim(0, -1, 0, -2.5, 3.0, 1.0));
    stage.scene.addLight(lamp);
    // Alpha is clamped, which lifts the mean of short renders where the shadow
    // is faint: the darkening of a visible dome is not.
    View view;
    view.background = true;
    auto shade = [&](int samples, unsigned seed) {
        view.samples = samples;
        view.seed = seed;
        return render(renderer, stage, view);
    };
    const Picture reference = shade(1024, 1000);
    std::vector<double> mean(size_t(kSize) * kSize, 0.0);
    constexpr int kRenders = 64;
    for (int i = 0; i < kRenders; ++i) {
        const Picture picture = shade(1, unsigned(i));
        for (size_t p = 0; p < mean.size(); ++p) mean[p] += picture.rgba[4 * p] / 0.5 / kRenders;
    }
    double difference = 0.0;
    size_t count = 0;
    for (unsigned y = 0; y < kSize; ++y)
        for (unsigned x = 0; x < kSize; ++x) {
            if (std::hypot(world(x), world(y)) < r + 0.05) continue;
            const size_t p = size_t(y) * kSize + x;
            difference += mean[p] - reference.rgba[4 * p] / 0.5;
            ++count;
        }
    difference /= double(count);
    check(std::abs(difference) < 0.004, "one-sample shadows average to the long render's (off by " +
                                            std::to_string(difference) + ")");
}

// A lamp behind the catcher shows the shadow in the colour, which is not
// clamped.
void addLampBehind(Stage& stage)
{
    prism::LightDesc lamp;
    lamp.shape = prism::LightDesc::Shape::Rect;
    lamp.width = lamp.height = 12.0f;
    lamp.cameraVisible = true;
    lamp.transform = prism::Constant(aim(0, 1, 0, 0, -1, 0));
    stage.scene.addLight(lamp);
}

// A square of `count` by `count` spots that each reach the middle of their cell:
// the centres of 2 by 2 pixels. Every `step`th one is covered between them.
void addSpots(Stage& stage, int count, int step)
{
    const double cell = 8.0 / count, reach = 0.44 * cell, cover = 0.16 * cell;
    for (int j = 0; j < count; ++j)
        for (int i = 0; i < count; ++i) {
            const double x = -4.0 + (i + 0.5) * cell, z = -4.0 + (j + 0.5) * cell;
            prism::LightDesc spot;
            spot.shape = prism::LightDesc::Shape::Sphere;
            spot.radius = 0.005f;
            spot.normalize = true;
            spot.intensity = 1e4f;
            spot.shaping.active = true;
            spot.shaping.coneAngle = float(std::atan(reach) * 180.0 / 3.14159265358979);
            spot.transform = prism::Constant(aim(0, -1, 0, x, 1, z));
            stage.scene.addLight(spot);
            if ((i + j) % step == 0)
                stage.scene.addInstance(stage.rectangle(x - cover, z - cover, x + cover, z + cover, 0.8, false));
        }
}

// Many small lights that each reach a small area, every other one covered.
void manyLights(prism::Renderer const& renderer)
{
    constexpr int kSpots = kSize / 2;
    Stage stage(renderer);
    stage.scene.addInstance(stage.floor());
    addSpots(stage, kSpots, 2);
    addLampBehind(stage);
    View view;
    view.samples = 4;
    const Picture picture = render(renderer, stage, view);
    double covered = 0.0, lit = 0.0;
    size_t count = 0;
    for (unsigned y = 0; y < kSize; ++y)
        for (unsigned x = 0; x < kSize; ++x) {
            const int i = int(x) * kSpots / int(kSize), j = int(y) * kSpots / int(kSize);
            const double shadow = 1.0 - picture.at(x, y)[0];
            if ((i + j) % 2 == 0) {
                covered += shadow;
                ++count;
            } else {
                lit = std::max(lit, std::abs(shadow));
            }
        }
    covered /= double(count);
    check(std::abs(covered - 1.0) < 0.02, "the shadow under many small lights is 1, not " + std::to_string(covered));
    check(lit < 1e-5, "many small lights leave the lit places alone (" + std::to_string(lit) + ")");
}

// The error of the single pixels, not only of their mean, falls with the
// samples: from 16 to 256 of them to about a quarter.
void convergence(prism::Renderer const& renderer)
{
    auto quotient = [&](Stage& stage, unsigned size) {
        double error[2] = {};
        for (int i = 0; i < 2; ++i) {
            View view;
            view.size = size;
            view.samples = i == 0 ? 16 : 256;
            view.seed = 1;
            const Picture one = render(renderer, stage, view);
            view.seed = 2;
            const Picture two = render(renderer, stage, view);
            for (size_t p = 0; p < one.rgba.size(); p += 4)
                error[i] += (one.rgba[p] - two.rgba[p]) * (one.rgba[p] - two.rgba[p]);
        }
        return std::sqrt(error[1] / error[0]);
    };
    // Half shadows of four lights.
    Stage few(renderer);
    few.scene.addInstance(few.floor());
    few.scene.addInstance(few.rectangle(-1.5, -1.5, 1.5, 1.5, 1, false));
    for (int i = 0; i < 4; ++i) {
        prism::LightDesc light;
        light.shape = prism::LightDesc::Shape::Sphere;
        light.radius = 0.5f;
        light.intensity = 10.0f * (i + 1);
        light.transform = prism::Constant(aim(0, -1, 0, i % 2 ? 2.0 : -2.0, 4, i / 2 ? 2.0 : -2.0));
        few.scene.addLight(light);
    }
    addLampBehind(few);
    const double lights = quotient(few, 32);
    check(lights > 0.15 && lights < 0.35,
          "a pixel's error falls with the samples under few lights (to " + std::to_string(lights) + ")");
    // Spots chosen by their power alone (kMaxSpatialLights): not every group of
    // light samples finds the only one that reaches a pixel.
    constexpr int kSpots = 9;
    Stage many(renderer);
    many.scene.addInstance(many.floor());
    addSpots(many, kSpots, 1);
    addLampBehind(many);
    const double spots = quotient(many, 2 * kSpots);
    check(spots > 0.15 && spots < 0.35,
          "a pixel's error falls with the samples under many lights (to " + std::to_string(spots) + ")");
}

// A light that the camera sees before a catcher or a cutout stays, without a
// dome too: its colour, alpha 1.
void visibleLight(prism::Renderer const& renderer)
{
    auto picture = [&](bool catcher, float opacity) {
        Stage stage(renderer);
        prism::InstanceDesc floor = stage.floor(catcher);
        floor.materials = {stage.diffuse(Color3(0.5f), opacity)};
        stage.scene.addInstance(floor);
        prism::LightDesc lamp;
        lamp.shape = prism::LightDesc::Shape::Sphere;
        lamp.radius = 1.0f;
        lamp.intensity = 2.0f;
        lamp.cameraVisible = true;
        lamp.transform = prism::Constant(aim(0, -1, 0, 0, 3, 0));
        stage.scene.addLight(lamp);
        return render(renderer, stage, {});
    };
    auto shows = [](Picture const& image) {
        bool result = true;
        for (unsigned y = 0; y < kSize; ++y)
            for (unsigned x = 0; x < kSize; ++x) {
                const double r = std::hypot(world(x), world(y));
                if (std::abs(r - 1.0) < 0.1) continue;
                const float lamp = r < 1.0 ? 1.0f : 0.0f;
                result = result && std::abs(image.at(x, y)[0] - 2.0f * lamp) < 1e-4f && image.alpha(x, y) == lamp;
            }
        return result;
    };
    check(shows(picture(true, 1.0f)), "a light before a catcher shows");
    check(shows(picture(false, 0.0f)), "a light before a cutout shows");
}

#if PRISM_HAS_OIDN
// The denoiser cleans the shadow in the alpha, keeps the lit places at 0 and
// the objects at 1. The network's own error at the image's edge is left out.
void denoisedAlpha(prism::Renderer const& renderer)
{
    Stage stage(renderer);
    stage.scene.addInstance(stage.floor());
    stage.scene.addInstance(stage.rectangle(-1, -1, 1, 1, 1, false));
    prism::LightDesc sun = stage.distant(1, -1, 0);
    sun.angle = 30.0f;
    stage.scene.addLight(sun);
    View view;
    view.samples = 256;
    const Picture exact = render(renderer, stage, view);
    view.samples = 2;
    const Picture noisy = render(renderer, stage, view);
    view.denoise = true;
    const Picture clean = render(renderer, stage, view);
    double before = 0.0, after = 0.0, lit = 0.0;
    bool covered = true;
    for (unsigned y = 0; y < kSize; ++y)
        for (unsigned x = 0; x < kSize; ++x) {
            const double want = exact.alpha(x, y);
            before += (noisy.alpha(x, y) - want) * (noisy.alpha(x, y) - want);
            after += (clean.alpha(x, y) - want) * (clean.alpha(x, y) - want);
            if (inside(world(x), world(y), -1, -1, 1, 1)) covered = covered && clean.alpha(x, y) == 1.0f;
            else if (x >= 4 && y >= 4 && y < kSize - 4 && world(x) < -2.0) lit = std::max(lit, double(clean.alpha(x, y)));
        }
    check(after < 0.25 * before, "the denoised alpha is closer to the exact shadow (squared error " +
                                     std::to_string(after) + " of " + std::to_string(before) + ")");
    check(covered, "the denoised alpha of an object stays 1");
    check(lit == 0.0, "the denoised alpha of the lit places stays 0, not " + std::to_string(lit));
}

// A cancel, or an exception of the progress callback, while the alpha is
// denoised ends the render as at any other time. One that comes after the end
// leaves the picture, so the test passes on a machine of any speed.
void cancelledDenoise(prism::Renderer const& renderer)
{
    Stage stage(renderer);
    stage.scene.addInstance(stage.floor());
    stage.scene.addInstance(stage.sphere(0, 1, 0, 0.8f));
    stage.dome(Color3(0.5f));
    stage.scene.commit();
    View view;
    view.size = 512;
    view.samples = 1;
    view.denoise = true;
    prism::SessionOptions options = sessionOptions(view);
    options.denoise = prism::DenoiseSettings{};
    options.denoise->prefilter = false;
    prism::Session session = renderer.createSession(stage.scene, options);
    session.render();
    const auto start = std::chrono::steady_clock::now();
    session.render();
    const std::chrono::duration<double> whole = std::chrono::steady_clock::now() - start;
    struct Stopped {};
    // The alpha's turn comes last.
    for (const double part : {0.7, 0.8, 0.9})
        for (const bool throws : {false, true}) {
            const auto wait = whole * part;
            std::thread other;
            if (!throws)
                other = std::thread([&] {
                    std::this_thread::sleep_for(wait);
                    session.cancel();
                });
            std::string ended = "threw something else";
            try {
                session.render([&](prism::ProgressInfo const& info) {
                    if (throws && info.elapsedSeconds >= wait.count()) throw Stopped();
                    return true;
                });
                ended.clear();
            } catch (prism::Error const& error) {
                ended = !throws && error.code() == prism::ErrorCode::Cancelled ? "" : error.what();
            } catch (Stopped const&) {
                ended = throws ? "" : ended;
            } catch (std::exception const& error) {
                ended = error.what();
            }
            if (other.joinable()) other.join();
            check(ended.empty(), "a render cancelled while it denoises: " + ended);
        }
}
#endif

// Catchers do not shadow each other, and the first one the camera meets hides
// the shadows on those behind it.
void severalCatchers(prism::Renderer const& renderer)
{
    // A step of two catchers under a dome and a slanted light: no shadow at all.
    Stage step(renderer);
    step.scene.addInstance(step.floor());
    step.scene.addInstance(step.rectangle(-2, -2, 2, 2, 1, true));
    step.scene.addLight(step.distant(1, -1, 0));
    step.dome(Color3(0.5f));
    check(alphaError(render(renderer, step, {}), [](double, double) { return 0.0; }) == 0.0,
          "a catcher's shadow on another does not show");

    // A table 2 above the floor and an object beside it, 1 above the floor:
    // its shadow on the floor, 1 to the side, reaches under the table.
    Stage table(renderer);
    table.scene.addInstance(table.floor());
    table.scene.addInstance(table.rectangle(-2, -2, 2, 2, 2, true));
    table.scene.addInstance(table.rectangle(-3.5, -0.5, -2.5, 0.5, 1, false));
    table.scene.addLight(table.distant(1, -1, 0));
    check(alphaError(render(renderer, table, {}),
                     [](double x, double z) { return inside(x, z, -3.5, -0.5, -2, 0.5) ? 1.0 : 0.0; }) == 0.0,
          "the first catcher hides the shadow on the one behind it");
}

// Light and shadow links hold for the shadow; a light that does not reach
// the catcher casts none.
void links(prism::Renderer const& renderer)
{
    auto alpha = [&](std::function<void(prism::LightDesc&, prism::InstanceDesc&, prism::InstanceDesc&)> const& link) {
        Stage stage(renderer);
        prism::InstanceDesc floor = stage.floor();
        prism::InstanceDesc object = stage.rectangle(-1, -1, 1, 1, 1, false);
        prism::LightDesc light = stage.distant(1, -1, 0);
        link(light, floor, object);
        stage.scene.addInstance(floor);
        stage.scene.addInstance(object);
        stage.scene.addLight(light);
        const Picture picture = render(renderer, stage, {});
        return picture.alpha(unsigned((1.5 + 4.0) / 8.0 * kSize), kSize / 2);
    };
    check(alpha([](auto&, auto&, auto&) {}) == 1.0f, "the shadow without links");
    check(alpha([](auto& light, auto& floor, auto&) {
              light.shadowLinkCategory = "casters";
              floor.shadowLinkCategories = {"casters"};
          }) == 0.0f,
          "an object outside a light's shadow link casts no shadow");
    check(alpha([](auto& light, auto&, auto& object) {
              light.lightLinkCategory = "lit";
              object.lightLinkCategories = {"lit"};
          }) == 0.0f,
          "a light that is not linked to the catcher casts no shadow on it");
    check(alpha([](auto& light, auto& floor, auto& object) {
              light.lightLinkCategory = "lit";
              light.shadowLinkCategory = "casters";
              floor.lightLinkCategories = {"lit"};
              object.shadowLinkCategories = {"casters"};
          }) == 1.0f,
          "the shadow of a linked light and object");
}

// Objects see an ordinary surface where the camera sees a catcher.
void objects(prism::Renderer const& renderer)
{
    auto picture = [&](bool catcher) {
        Stage stage(renderer);
        prism::InstanceDesc floor = stage.floor(catcher);
        floor.materials = {stage.diffuse(Color3(0.8f, 0.2f, 0.1f))};
        stage.scene.addInstance(floor);
        stage.scene.addInstance(stage.sphere(0, 1, 0, 0.8f));
        stage.dome(Color3(0.5f));
        return render(renderer, stage, {});
    };
    const Picture marked = picture(true), plain = picture(false);
    bool same = true, covered = true;
    for (unsigned y = 0; y < kSize; ++y)
        for (unsigned x = 0; x < kSize; ++x) {
            if (std::hypot(world(x), world(y)) > 0.75) continue;
            for (int c = 0; c < 3; ++c) same = same && marked.at(x, y)[c] == plain.at(x, y)[c];
            covered = covered && marked.alpha(x, y) == 1.0f;
        }
    check(same, "an object on a catcher looks as on an ordinary surface");
    check(covered, "an object on a catcher covers its pixels");
}

// Every kind of object shades a catcher as it should, and as a catcher shades
// none: shadow rays look for the catchers alone, and for the others alone.
void kinds(prism::Renderer const& renderer)
{
    using Type = prism::CurvesDesc::Type;
    using Acceleration = prism::CurveAcceleration;
    constexpr float kRadius = 0.3f;
    struct Kind {
        std::string name;
        std::function<prism::InstanceDesc(Stage&)> make;  // around (0, 1, 0)
        double length = 0.0;                              // along z, from its middle; 0: a sphere
        Acceleration acceleration = Acceleration::Balanced;
    };
    auto strand = [](Type type) { return [type](Stage& stage) { return stage.strand(type, 1.0f, kRadius); }; };
    const std::vector<Kind> all = {
        {"a sphere", [](Stage& stage) { return stage.sphere(0, 1, 0, kRadius); }},
        {"a linear curve", strand(Type::Linear), 1.0},
        {"a compact cubic curve", strand(Type::Cubic), 1.0, Acceleration::Compact},
        {"a balanced cubic curve", strand(Type::Cubic), 1.0, Acceleration::Balanced},
        {"a fast cubic curve", strand(Type::Cubic), 1.0, Acceleration::Fast},
    };
    // The shadow at 45 degrees lies 1 to the side and is sqrt(2) times as
    // wide. NaN at its edge, at a curve's ends and where the camera sees the
    // object.
    auto shadow = [](Kind const& kind, double x, double z) {
        const double along = std::max(std::abs(z) - kind.length, 0.0);
        if (kind.length > 0.0 && std::abs(z) > kind.length - 0.1 && along < kRadius + 0.1) return std::nan("");
        if (std::hypot(x, along) < kRadius + 0.1) return std::nan("");
        const double distance = std::hypot((x - 1.0) / std::sqrt(2.0), along);
        return std::abs(distance - kRadius) < 0.1 ? std::nan("") : distance < kRadius ? 1.0 : 0.0;
    };
    for (Kind const& kind : all)
        for (const bool instanced : {false, true}) {
            const std::string name = kind.name + (instanced ? " in instances" : "");
            auto picture = [&](bool catcher, float opacity, bool above) {
                Stage stage(renderer, kind.acceleration);
                stage.scene.addInstance(stage.floor());
                prism::InstanceDesc object = kind.make(stage);
                object.shadowCatcher = catcher;
                object.materials = {stage.diffuse(Color3(0.5f), opacity)};
                for (const double z : instanced ? std::vector<double>{-2.0, 2.0} : std::vector<double>{0.0}) {
                    prism::Matrix4d moved;
                    moved[3][2] = z;
                    object.transform = prism::Constant(moved);
                    stage.scene.addInstance(object);
                }
                if (above) {
                    prism::InstanceDesc hole = stage.rectangle(-6, -6, 6, 6, 3, true);
                    hole.materials = {stage.diffuse(Color3(0.5f), 0.0f)};
                    stage.scene.addInstance(hole);
                }
                stage.scene.addLight(stage.distant(1, -1, 0));
                return render(renderer, stage, {});
            };
            auto expected = [&](double x, double z) {
                return shadow(kind, x, instanced ? std::abs(z) - 2.0 : z);
            };
            auto none = [&](double x, double z) { return std::isnan(expected(x, z)) ? std::nan("") : 0.0; };
            auto exact = [](double error, std::string const& what) {
                check(error == 0.0, what + " (off by " + std::to_string(error) + ")");
            };
            exact(alphaError(picture(false, 1.0f, false), expected), "the shadow of " + name);
            // The light passes a catcher that is all cutout first.
            exact(alphaError(picture(false, 1.0f, true), expected), "the shadow of " + name + " below another catcher");
            exact(alphaError(picture(true, 1.0f, false), none), name + " as a catcher casts no shadow on another");
            exact(alphaError(picture(true, 0.5f, false), none),
                  name + " as a half-cut catcher casts no shadow on another");
        }

    if (!prism::volume::Supported()) {
        std::cout << "this build has no volumes: their shadow is not checked\n";
        return;
    }
    // A volume takes the share of the light that its thickness absorbs.
    Stage stage(renderer);
    stage.scene.addInstance(stage.floor());
    stage.scene.addInstance(stage.fog(1.0, 2.0f));
    stage.scene.addLight(stage.distant(1, -1, 0));
    View view;
    view.samples = 1024;
    const Picture picture = render(renderer, stage, view);
    double mean = 0.0;
    size_t count = 0;
    for (unsigned y = 0; y < kSize; ++y)
        for (unsigned x = 0; x < kSize; ++x)
            if (inside(world(x), world(y), 0.85, -0.4, 1.15, 0.4)) {
                mean += picture.alpha(x, y);
                ++count;
            }
    mean /= double(count);
    const double want = 1.0 - std::exp(-2.0 * 0.5 * std::sqrt(2.0));
    check(std::abs(mean - want) < 0.01,
          "a volume's shadow is " + std::to_string(want) + ", not " + std::to_string(mean));
    const double beside = alphaError(picture, [](double x, double) { return std::abs(x) > 2.0 ? 0.0 : std::nan(""); });
    check(beside == 0.0, "a volume shades nothing beside its shadow (" + std::to_string(beside) + ")");
}

// The backdrop takes the catchers' place.
void backdrop(prism::Renderer const& renderer)
{
    Stage stage(renderer);
    stage.scene.addInstance(stage.floor());
    stage.scene.addInstance(stage.sphere(0, 1, 0, 0.5f));
    const prism::Bounds bounds = prism::SceneBounds(stage.scene);
    check(bounds.min[0] == -0.5 && bounds.max[0] == 0.5 && bounds.min[1] == 0.5, "catchers are not in the bounds");
    stage.scene.commit();
    SceneManager& manager = prism::detail::SceneAccess::committed(stage.scene);
    check(manager.shadowCatchers, "the committed scene has a catcher");
    const prism::Backdrop added = prism::AddBackdrop(stage.scene, prism::BackdropOptions{});
    stage.scene.commit();
    SceneManager& with = prism::detail::SceneAccess::committed(stage.scene);
    check(!with.shadowCatchers, "a backdrop leaves the catchers out");
    // Down from below the backdrop's floor to the catcher's place.
    const RayHit hit = with.cast_ray(initialize_ray(Float3(1.0f, 0.4f, 0.0f), Float3(0.0f, -1.0f, 0.0f)));
    check(hit.geomid == int(RTC_INVALID_GEOMETRY_ID), "nothing is left of the catcher's surface");
    prism::RemoveBackdrop(stage.scene, added);
    stage.scene.commit();
    check(prism::detail::SceneAccess::committed(stage.scene).shadowCatchers, "the catchers return without the backdrop");
}

} // namespace

int main(int argc, char** argv)
{
    try {
        const prism::Renderer renderer(rendererOptions());
        if (argc == 3 && std::string(argv[1]) == "--device") {
            device = std::string(argv[2]) == "metal" ? prism::DevicePreference::Metal : prism::DevicePreference::Vulkan;
            if (renderer.devices().size() == 1) {
                std::cout << "no GPU device: skipped\n";
                return 77;
            }
            kinds(renderer);
            convergence(renderer);
            if (failures) return 1;
            std::cout << "shadow catcher OK\n";
            return 0;
        }
        distantLight(renderer);
        domeLight(renderer);
        unbiased(renderer);
        manyLights(renderer);
        convergence(renderer);
        visibleLight(renderer);
#if PRISM_HAS_OIDN
        denoisedAlpha(renderer);
        cancelledDenoise(renderer);
#endif
        severalCatchers(renderer);
        links(renderer);
        objects(renderer);
        kinds(renderer);
        backdrop(renderer);
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        ++failures;
    }
    if (failures) return 1;
    std::cout << "shadow catcher OK\n";
    return 0;
}
