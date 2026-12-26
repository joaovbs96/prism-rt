// Glass before a transparent background: its alpha and colour against exact
// values, what stays opaque behind and beside it, and under a white dome the
// image laid over white against the ordinary render.
//   prism_transparent_background_test [--device vulkan|metal]
// Exit code 77: there is no such device.
#include <prism/backdrop.h>
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include "scene/scene_manager.h"
#include "scene/volume_grid.h"
#include "session/session_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <random>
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
void checkNear(double value, double want, double tolerance, std::string const& what)
{
    check(std::abs(value - want) <= tolerance,
          what + ": " + std::to_string(value) + ", not " + std::to_string(want));
}

prism::RendererOptions rendererOptions()
{
    prism::RendererOptions result = prism::RendererOptions::FromEnvironment();
    result.color = {};
    result.color.workingSpace = "lin_rec709";
    return result;
}

// A MaterialX surface of one BSDF node `b`.
std::string surface(std::string const& nodes)
{
    return "<?xml version=\"1.0\"?><materialx version=\"1.39\">" + nodes +
        "<surface name=\"s\" type=\"surfaceshader\"><input name=\"bsdf\" type=\"BSDF\" nodename=\"b\"/></surface>"
        "<surfacematerial name=\"m\" type=\"material\"><input name=\"surfaceshader\" type=\"surfaceshader\" "
        "nodename=\"s\"/></surfacematerial></materialx>";
}
std::string dielectric(std::string const& name, float roughness, char const* mode = "RT", char const* ior = "1.5",
                       char const* tint = "1, 1, 1")
{
    const std::string r = std::to_string(roughness);
    return "<dielectric_bsdf name=\"" + name + "\" type=\"BSDF\"><input name=\"ior\" type=\"float\" value=\"" + ior + "\"/>"
        "<input name=\"tint\" type=\"color3\" value=\"" + tint + "\"/>"
        "<input name=\"roughness\" type=\"vector2\" value=\"" + r + ", " + r + "\"/>"
        "<input name=\"scatter_mode\" type=\"string\" value=\"" + mode + "\"/></dielectric_bsdf>";
}
std::string openPbr(std::string const& inputs, std::string const& transmission = "1", std::string const& nodes = {})
{
    return "<?xml version=\"1.0\"?><materialx version=\"1.39\">" + nodes + "<open_pbr_surface name=\"s\" type=\"surfaceshader\">"
        "<input name=\"transmission_weight\" type=\"float\" value=\"" + transmission + "\"/>" + inputs +
        "</open_pbr_surface><surfacematerial name=\"m\" type=\"material\"><input name=\"surfaceshader\" "
        "type=\"surfaceshader\" nodename=\"s\"/></surfacematerial></materialx>";
}
std::string input(char const* name, char const* type, char const* value)
{
    return std::string("<input name=\"") + name + "\" type=\"" + type + "\" value=\"" + value + "\"/>";
}

constexpr unsigned kSize = 64;

// Seen from above: an orthographic camera at height 10 over [-4, 4]^2, x to
// the right and z down the image.
struct Stage {
    prism::Scene scene;
    explicit Stage(prism::Renderer const& renderer) : scene(renderer.createScene(options())) {}
    static prism::SceneOptions options()
    {
        prism::SceneOptions result;
        result.defaultDome = false;
        return result;
    }
    static prism::BufferView floats(std::vector<float> values, uint32_t components)
    {
        return prism::BufferView::Of(std::make_shared<const std::vector<float>>(std::move(values)), components,
                                     prism::DataType::Float32);
    }
    static prism::BufferView ints(std::vector<int32_t> values)
    {
        return prism::BufferView::Of(std::make_shared<const std::vector<int32_t>>(std::move(values)), 1,
                                     prism::DataType::Int32);
    }

    prism::MaterialId diffuse(Color3 color, float opacity = 1.0f)
    {
        prism::MaterialDesc material;
        material.color = color;
        material.opacity = opacity;
        return scene.addMaterial(material);
    }
    prism::MaterialId document(std::string const& text)
    {
        prism::MaterialDesc material;
        material.kind = prism::MaterialDesc::Kind::MaterialXString;
        material.document = text;
        return scene.addMaterial(material);
    }
    void add(prism::MeshId mesh, prism::MaterialId material, bool catcher = false)
    {
        prism::InstanceDesc instance;
        instance.prototype = mesh;
        instance.materials = {material};
        instance.shadowCatcher = catcher;
        scene.addInstance(instance);
    }
    // A horizontal rectangle at height y.
    void rectangle(float x0, float z0, float x1, float z1, float y, prism::MaterialId material, bool catcher = false)
    {
        prism::MeshDesc mesh;
        mesh.points = prism::Constant(floats({x0, y, z0, x0, y, z1, x1, y, z1, x1, y, z0}, 3));
        mesh.faceVertexIndices = ints({0, 1, 2, 0, 2, 3});
        add(scene.addMesh(mesh), material, catcher);
    }
    // Rises towards -x at 60 degrees, its smooth normals at `elevation` degrees.
    void slope(double elevation, prism::MaterialId material)
    {
        const double e = elevation * 3.14159265358979 / 180.0, top = 3.0 * std::sqrt(3.0);
        const float x = float(std::cos(e)), y = float(std::sin(e)), h = float(top);
        prism::MeshDesc mesh;
        mesh.points = prism::Constant(floats({-1.5f, h, -1.5f, -1.5f, h, 1.5f, 1.5f, 0, 1.5f, 1.5f, 0, -1.5f}, 3));
        mesh.normals = floats({x, y, 0, x, y, 0, x, y, 0, x, y, 0}, 3);
        mesh.faceVertexIndices = ints({0, 1, 2, 0, 2, 3});
        add(scene.addMesh(mesh), material);
    }
    // A closed box with its faces outwards.
    void box(float x0, float z0, float x1, float z1, float y0, float y1, prism::MaterialId material)
    {
        prism::MeshDesc mesh;
        mesh.points = prism::Constant(floats({x0, y0, z0, x1, y0, z0, x1, y0, z1, x0, y0, z1,
                                              x0, y1, z0, x1, y1, z0, x1, y1, z1, x0, y1, z1}, 3));
        mesh.faceVertexIndices = ints({0, 1, 2, 0, 2, 3, 4, 7, 6, 4, 6, 5, 0, 4, 5, 0, 5, 1,
                                       1, 5, 6, 1, 6, 2, 2, 6, 7, 2, 7, 3, 3, 7, 4, 3, 4, 0});
        add(scene.addMesh(mesh), material);
    }
    void sphere(float x, float y, float z, float radius, prism::MaterialId material)
    {
        prism::SpheresDesc spheres;
        spheres.centers = prism::Constant(floats({x, y, z}, 3));
        spheres.radii = floats({radius}, 1);
        prism::InstanceDesc instance;
        instance.prototype = scene.addSpheres(spheres);
        instance.materials = {material};
        scene.addInstance(instance);
    }
    // An absorbing box over [-1, 1]^2, 0.5 thick and centred at height y.
    void fog(double y, float extinction, float albedo)
    {
        prism::VolumeFieldDesc density;
        density.dims = {10, 5, 10};
        density.values = floats(std::vector<float>(500, 1.0f), 1);
        density.indexToObject[0][0] = density.indexToObject[2][2] = 0.2;
        density.indexToObject[1][1] = 0.1;
        density.indexToObject[3][0] = density.indexToObject[3][2] = -0.9;
        density.indexToObject[3][1] = y - 0.2;
        prism::VolumeDesc volume;
        volume.fields = {density};
        volume.extinction = Color3(extinction);
        volume.albedo = Color3(albedo);
        prism::InstanceDesc instance;
        instance.prototype = scene.addVolume(volume);
        scene.addInstance(instance);
    }
    void dome(float radiance)
    {
        prism::EnvironmentDesc environment;
        environment.kind = prism::EnvironmentDesc::Kind::Constant;
        environment.color = Color3(radiance);
        scene.addEnvironment(environment);
    }
};

struct View {
    int samples = 256;
    bool alpha = true; // the output has one
    bool domeVisible = false;
    float adaptive = 0.0f;
    bool denoise = false;
    bool cpu = false;
    bool progressive = false;
    bool pause = false; // while the finished samples are denoised
    float exposureScale = 1.0f;
};

struct Pixel {
    double rgb = 0.0, alpha = 0.0, layers = 0.0;
    std::array<double, 3> color{}, layer{}; // per channel
};

struct Picture {
    std::vector<float> rgba;
    std::vector<Color3> layers; // diffuse + specular + emission
    bool paused = false;        // View::pause came in time
    // The means over the pixels in a rectangle of world x and z; rgb is the luminance.
    Pixel mean(double x0, double z0, double x1, double z1) const
    {
        Pixel sum;
        size_t count = 0;
        const auto luminance = [](double r, double g, double b) { return 0.2126390 * r + 0.7151687 * g + 0.0721923 * b; };
        for (unsigned y = 0; y < kSize; ++y)
            for (unsigned x = 0; x < kSize; ++x) {
                const double wx = -4.0 + 8.0 * (x + 0.5) / kSize, wz = -4.0 + 8.0 * (y + 0.5) / kSize;
                if (wx < x0 || wx > x1 || wz < z0 || wz > z1) continue;
                const size_t p = size_t(y) * kSize + x;
                sum.rgb += luminance(rgba[4 * p], rgba[4 * p + 1], rgba[4 * p + 2]);
                sum.alpha += rgba[4 * p + 3];
                sum.layers += luminance(layers[p][0], layers[p][1], layers[p][2]);
                for (int c = 0; c < 3; ++c) {
                    sum.color[c] += rgba[4 * p + c];
                    sum.layer[c] += layers[p][c];
                }
                ++count;
            }
        for (double* value : {&sum.rgb, &sum.alpha, &sum.layers, &sum.color[0], &sum.color[1], &sum.color[2],
                              &sum.layer[0], &sum.layer[1], &sum.layer[2]})
            *value /= double(count);
        return sum;
    }
};

Picture render(prism::Renderer const& renderer, Stage& stage, View const& view = {})
{
    stage.scene.commit();
    prism::SessionOptions options;
    options.device = view.cpu ? prism::DevicePreference::Cpu : device;
    options.allowFallback = options.device == prism::DevicePreference::Cpu;
    options.width = options.height = kSize;
    prism::CameraDesc camera;
    camera.projection = prism::CameraDesc::Projection::Orthographic;
    camera.horizontalAperture = camera.verticalAperture = 80.0f;
    prism::Matrix4d m; // looks down: right +x, up -z
    m[0][0] = 1; m[0][1] = 0; m[0][2] = 0;
    m[1][0] = 0; m[1][1] = 0; m[1][2] = -1;
    m[2][0] = 0; m[2][1] = 1; m[2][2] = 0;
    m[3][1] = 10;
    camera.cameraToWorld = prism::Constant(m);
    camera.exposureScale = view.exposureScale;
    options.cameraDesc = camera;
    options.aovs = {prism::Aov::Color, prism::Aov::Diffuse, prism::Aov::Specular, prism::Aov::Emission};
    if (view.denoise) options.aovs.push_back(prism::Aov::Denoised);
    options.settings.samples = view.samples;
    options.settings.adaptiveThreshold = view.adaptive;
    options.settings.domeCameraVisibility = view.domeVisible;
    options.settings.pixelSampling = prism::PixelSampling::Center;
    options.progressive.refinementDelayMs = 0;
    prism::Session session = renderer.createSession(stage.scene, options);
    prism::detail::SessionAccess::setOutputAlpha(session, view.alpha);
    prism::RenderResult result;
    bool paused = false;
    if (view.progressive) {
        session.start();
        if (view.pause) {
            const auto rendering = [&] {
                const auto status = session.status();
                return status.state == prism::SessionState::Running && status.samples < uint64_t(view.samples);
            };
            while (rendering()) std::this_thread::yield();
            session.pause();
            paused = session.wait().state == prism::SessionState::Paused;
            session.resume();
        }
        session.wait();
    } else {
        result = session.render();
    }
    const auto aovOf = [&](prism::Aov aov) { return view.progressive ? session.aov(aov) : result.aov(aov); };
    Picture picture;
    picture.paused = paused;
    const prism::Image color = aovOf(view.denoise ? prism::Aov::Denoised : prism::Aov::Color);
    picture.rgba.assign(color.floats(), color.floats() + color.pixelCount() * 4);
    picture.layers.assign(color.pixelCount(), Color3(0.0f));
    for (prism::Aov aov : {prism::Aov::Diffuse, prism::Aov::Specular, prism::Aov::Emission}) {
        const prism::Image image = aovOf(aov);
        for (size_t i = 0; i < image.pixelCount(); ++i) {
            float const* p = image.floats() + i * image.channels();
            picture.layers[i] += Color3(p[0], p[1], p[2]);
        }
    }
    return picture;
}

// Straight down on a surface of IOR 1.5.
constexpr double kFresnel = 0.04;
constexpr double kThrough = (1.0 - kFresnel) * (1.0 - kFresnel); // both faces of a slab

// A slab seen head-on lets 0.96^2 through; light reflected inside it is light.
void slab(prism::Renderer const& renderer)
{
    Stage stage(renderer);
    stage.box(-1.5f, -1.5f, 1.5f, 1.5f, 1.0f, 2.0f, stage.document(surface(dielectric("b", 0.0f))));
    stage.dome(1.0f);
    const Picture picture = render(renderer, stage);
    const Pixel glass = picture.mean(-1, -1, 1, 1), beside = picture.mean(-4, -4, 4, -2);
    checkNear(glass.alpha, 1.0 - kThrough, 0.003, "the alpha of a slab");
    checkNear(glass.rgb, 1.0 - kThrough, 0.003, "a slab shows the white dome in its reflections only");
    checkNear(glass.layers, glass.rgb, 1e-4, "the light AOVs of a slab add up to its colour");
    check(beside.alpha == 0.0 && beside.rgb == 0.0, "the background is empty");
}

// Glass is see-through where the camera sees no dome and the output has an
// alpha, and nowhere else.
void condition(prism::Renderer const& renderer)
{
    Stage stage(renderer);
    stage.box(-1.5f, -1.5f, 1.5f, 1.5f, 1.0f, 2.0f, stage.document(surface(dielectric("b", 0.0f))));
    stage.dome(1.0f);
    View view;
    view.samples = 16;
    view.domeVisible = true;
    const Picture visible = render(renderer, stage, view);
    view.alpha = false;
    check(visible.rgba == render(renderer, stage, view).rgba, "nothing changes where the camera sees the dome");
    view.domeVisible = false;
    const Picture ordinary = render(renderer, stage, view);
    const Pixel glass = ordinary.mean(-1, -1, 1, 1);
    check(glass.alpha == 1.0 && ordinary.mean(-4, -4, 4, -2).alpha == 0.0,
          "without an alpha in the output only the hidden dome is transparent");
    check(glass.color == visible.mean(-1, -1, 1, 1).color, "without an alpha in the output glass shows the dome");

    Stage cards(renderer);
    cards.rectangle(-3, -1, -1, 1, 0.0f, cards.diffuse(Color3(0.5f), 0.5f));
    cards.rectangle(1, -1, 3, 1, 0.0f, cards.diffuse(Color3(0.5f)));
    cards.dome(1.0f);
    const Picture without = render(renderer, cards, view);
    view.alpha = true;
    check(without.rgba == render(renderer, cards, view).rgba, "nothing changes without glass");
    checkNear(without.mean(-2.8, -0.8, -1.2, 0.8).alpha, 0.5, 0.05, "a half transparent card");
}

// Coloured glass: the channel that lets the least through is the alpha, and a
// neutral light gives the others their colour: under a white dome its own,
// so the image over white is the ordinary render in every channel.
void tint(prism::Renderer const& renderer)
{
    const double through[3] = {kThrough * 0.64, kThrough * 0.16, kThrough * 0.04}; // both faces
    const std::string glass = surface(dielectric("b", 0.0f, "RT", "1.5", "0.8, 0.4, 0.2"));
    Stage stage(renderer);
    stage.box(-1.5f, -1.5f, 1.5f, 1.5f, 1.0f, 2.0f, stage.document(glass));
    stage.dome(1.0f);
    View view;
    view.samples = 1024;
    const Pixel clear = render(renderer, stage, view).mean(-1, -1, 1, 1);
    checkNear(clear.alpha, 1.0 - through[2], 0.002, "the alpha of coloured glass");
    view.progressive = true;
    const Pixel passes = render(renderer, stage, view).mean(-1, -1, 1, 1);
    checkNear(passes.alpha, clear.alpha, 0.002, "the alpha of coloured glass, progressive");
    view.progressive = false;
    view.domeVisible = true;
    const Pixel full = render(renderer, stage, view).mean(-1, -1, 1, 1);
    for (int c = 0; c < 3; ++c) {
        const std::string channel = ", channel " + std::to_string(c);
        checkNear(clear.color[c] + 1.0 - clear.alpha, full.color[c], 0.003, "coloured glass over white" + channel);
        checkNear(clear.layer[c], clear.color[c], 1e-4, "the light AOVs of coloured glass add up" + channel);
        checkNear(passes.color[c], clear.color[c], 0.003, "coloured glass, progressive" + channel);
        checkNear(passes.layer[c], passes.color[c], 1e-4, "its light AOVs add up, progressive" + channel);
    }
#if PRISM_HAS_OIDN
    View few;
    few.samples = 16;
    few.denoise = true;
    for (const bool progressive : {false, true}) {
        few.progressive = progressive;
        const Pixel denoised = render(renderer, stage, few).mean(-1, -1, 1, 1);
        checkNear(denoised.alpha, clear.alpha, 0.015, "the denoised alpha of coloured glass");
        for (int c = 0; c < 3; ++c)
            checkNear(denoised.color[c], clear.color[c], 0.02,
                      "denoised coloured glass, channel " + std::to_string(c));
    }
    // Stopped after the last sample, the denoise starts again without another pass.
    few.pause = true;
    Picture resumed;
    for (int attempt = 0; attempt < 20 && !resumed.paused; ++attempt) resumed = render(renderer, stage, few);
    check(resumed.paused, "a pause while the finished samples are denoised");
    const Pixel again = resumed.mean(-1, -1, 1, 1);
    for (int c = 0; c < 3; ++c)
        checkNear(again.color[c], clear.color[c], 0.02,
                  "coloured glass denoised after a pause, channel " + std::to_string(c));
#endif
    View black;
    black.samples = 4;
    black.exposureScale = 0.0f;
    const Picture none = render(renderer, stage, black);
    check(std::ranges::all_of(none.layers, [](Color3 const& c) { return c.x() == 0.0f && c.y() == 0.0f && c.z() == 0.0f; }),
          "the light AOVs of coloured glass are black at exposure 0");

    // Without a dome the lamps give the colour, as they light a white card in
    // the glass's place; a near one as if half the glass's size away.
    const std::string lamps[] = {"a far lamp", "a near lamp", "an emissive object"};
    for (std::string const& name : lamps) {
        Stage dark(renderer);
        dark.box(-1.5f, -1.5f, 1.5f, 1.5f, 1.0f, 2.0f, dark.document(glass));
        const bool near = name == lamps[1];
        double light = 10.0 * 4.0 / (3.14159265358979 * (near ? 4.75 : 25.0));
        if (name == lamps[2]) {
            prism::MaterialDesc emissive;
            emissive.kind = prism::MaterialDesc::Kind::Emissive;
            emissive.color = Color3(1000.0f);
            dark.rectangle(3.0f, 0.2f, 3.4f, -0.2f, 11.5f, dark.scene.addMaterial(emissive)); // faces down
            const double distance2 = 3.2 * 3.2 + 100.0;
            light = 1000.0 * 0.16 * 10.0 / std::sqrt(distance2) / (3.14159265358979 * distance2);
        } else {
            prism::LightDesc lamp;
            lamp.shape = prism::LightDesc::Shape::Rect;
            lamp.width = lamp.height = 2.0f;
            lamp.intensity = 10.0f;
            prism::Matrix4d m;
            m[3][0] = near ? 0.0 : 5.0;
            m[3][1] = 1.5;
            m[3][2] = near ? 1.6 : 0.0;
            lamp.transform = prism::Constant(m);
            dark.scene.addLight(lamp);
        }
        View lit;
        lit.samples = 1024;
        const Pixel pixel = render(renderer, dark, lit).mean(-1, -1, 1, 1);
        for (int c = 0; c < 3; ++c)
            checkNear(pixel.color[c], light * (through[c] - through[2]), 0.01 * light,
                      name + "'s light in coloured glass, channel " + std::to_string(c));
    }
}

// A lamp's cone, focus or IES profile takes nothing from what it gives a white
// card on its axis, and nothing from the colour of glass in the card's place.
void shapedLamps(prism::Renderer const& renderer)
{
    const auto profile = std::filesystem::temp_directory_path() /
                         ("prism_transparent_background_" + std::to_string(std::random_device{}()) + ".ies");
    std::ofstream(profile) << "IESNA:LM-63-2002\nTILT=NONE\n1 -1 1 3 1 1 2 0 0 0\n1 1 0\n0 45 90\n0\n2 2 0\n";
    struct Case { std::string name; float cone, focus; bool ies; };
    const Case cases[] = {{"no shaping", 180.0f, 0.0f, false}, {"a cone of 60 degrees", 60.0f, 0.0f, false},
                          {"a cone of 20 degrees", 20.0f, 0.0f, false}, {"a cone of 10 degrees", 10.0f, 0.0f, false},
                          {"a focus", 180.0f, 4.0f, false}, {"an IES profile", 180.0f, 0.0f, true}};
    for (Case const& c : cases) {
        prism::LightDesc lamp; // shines down from height 9.5
        lamp.shape = prism::LightDesc::Shape::Disk;
        lamp.radius = 0.5f;
        lamp.intensity = 50.0f;
        lamp.shaping.active = c.cone < 180.0f || c.focus > 0.0f || c.ies;
        lamp.shaping.coneAngle = c.cone;
        lamp.shaping.focus = c.focus;
        if (c.ies) lamp.shaping.iesFile = profile.string();
        prism::Matrix4d m; // its -z to -y
        m[1][1] = 0; m[1][2] = -1;
        m[2][1] = 1; m[2][2] = 0;
        m[3][1] = 9.5;
        lamp.transform = prism::Constant(m);
        View view;
        view.samples = 1024;
        Stage white(renderer), stage(renderer);
        white.rectangle(-1.5f, -1.5f, 1.5f, 1.5f, 1.5f, white.diffuse(Color3(1.0f)));
        white.scene.addLight(lamp);
        const double card = render(renderer, white, view).mean(-0.5, -0.5, 0.5, 0.5).rgb;
        stage.box(-1.5f, -1.5f, 1.5f, 1.5f, 1.0f, 2.0f,
                  stage.document(surface(dielectric("b", 0.0f, "RT", "1.5", "0.8, 0.4, 0.2"))));
        stage.scene.addLight(lamp);
        // Beside the lamp's mirror image. Reflections are grey.
        const Pixel glass = render(renderer, stage, view).mean(0.8, -1.2, 1.3, 1.2);
        const double light = (glass.color[0] - glass.color[2]) / (kThrough * (0.64 - 0.04));
        checkNear(light / card, 1.0, 0.04, "the light in coloured glass under a lamp with " + c.name);
    }
    std::filesystem::remove(profile);
}

// Half opaque red is red with an alpha of about 0.5, and the rest is gloss.
void previewSurface(prism::Renderer const& renderer)
{
    const auto red = [](char const* opacity) {
        return "<?xml version=\"1.0\"?><materialx version=\"1.39\"><UsdPreviewSurface name=\"s\" type=\"surfaceshader\">" +
            input("diffuseColor", "color3", "0.8, 0.1, 0.05") + input("roughness", "float", "0.6") +
            input("opacity", "float", opacity) + "</UsdPreviewSurface><surfacematerial name=\"m\" type=\"material\">"
            "<input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"s\"/></surfacematerial></materialx>";
    };
    Stage stage(renderer);
    stage.rectangle(-3, -1, -1, 1, 0.0f, stage.document(red("0.5")));
    stage.rectangle(1, -1, 3, 1, 0.0f, stage.document(red("1")));
    stage.dome(1.0f);
    View view;
    view.samples = 1024;
    const Picture picture = render(renderer, stage, view);
    const Pixel half = picture.mean(-2.8, -0.8, -1.2, 0.8), whole = picture.mean(1.2, -0.8, 2.8, 0.8);
    checkNear(half.alpha, 0.52, 0.02, "the alpha of a half opaque preview surface");
    check(whole.alpha == 1.0, "an opaque preview surface is opaque");
    for (int c = 0; c < 3; ++c)
        checkNear(half.color[c] / half.alpha, whole.color[c], 0.05,
                  "a half opaque preview surface keeps its colour, channel " + std::to_string(c));
}

// What lies behind the slab: a card with holes, an opaque object, lamps.
void behind(prism::Renderer const& renderer)
{
    const auto glass = surface(dielectric("b", 0.0f));
    Stage stage(renderer);
    stage.box(-3.5f, -1.0f, 3.5f, 1.0f, 1.0f, 2.0f, stage.document(glass));
    stage.rectangle(-3.5f, -1, -2.5f, 1, 0.0f, stage.diffuse(Color3(0.0f), 0.5f));
    stage.rectangle(-1.5f, -1, -0.5f, 1, 0.0f, stage.diffuse(Color3(0.0f)));
    prism::MaterialDesc emissive;
    emissive.kind = prism::MaterialDesc::Kind::Emissive;
    emissive.color = Color3(2.0f);
    stage.rectangle(0.5f, -1, 1.5f, 1, 0.0f, stage.scene.addMaterial(emissive));
    prism::LightDesc lamp;
    lamp.shape = prism::LightDesc::Shape::Rect;
    lamp.width = 1.0f;
    lamp.height = 2.0f;
    lamp.intensity = 2.0f;
    lamp.cameraVisible = true;
    prism::Matrix4d up; // its -Z axis towards +y
    up[1][1] = 0; up[1][2] = 1; up[2][1] = -1; up[2][2] = 0;
    up[3][0] = 3.0;
    lamp.transform = prism::Constant(up);
    stage.scene.addLight(lamp);
    View view;
    view.samples = 1024;
    view.domeVisible = true; // there is none
    const Picture picture = render(renderer, stage, view);
    checkNear(picture.mean(-3.3, -0.8, -2.7, 0.8).alpha, 1.0 - 0.5 * kThrough, 0.01, "half a card behind glass");
    checkNear(picture.mean(-1.3, -0.8, -0.7, 0.8).alpha, 1.0, 0.0, "an opaque object behind glass");
    checkNear(picture.mean(-0.3, -0.8, 0.3, 0.8).alpha, 1.0 - kThrough, 0.006, "nothing behind glass");
    const Pixel emitter = picture.mean(0.7, -0.8, 1.3, 0.8), light = picture.mean(2.7, -0.8, 3.3, 0.8);
    checkNear(emitter.alpha, 1.0, 0.0, "an emissive object behind glass");
    // The light meets the slab's reflections of itself too.
    check(emitter.rgb > 2.0 * kThrough - 0.02 && emitter.rgb < 2.0, "an emissive object shines through glass");
    checkNear(light.alpha, 1.0, 0.0, "a visible light behind glass");
    check(light.rgb > 2.0 * kThrough - 0.02 && light.rgb < 2.0, "a visible light shines through glass");
}

// A catcher under a high slab: its shadow in the alpha, seen through glass.
void catcher(prism::Renderer const& renderer)
{
    Stage stage(renderer);
    stage.rectangle(-6, -6, 6, 6, 0, stage.diffuse(Color3(0.8f, 0.2f, 0.1f)), true);
    stage.box(-1.5f, -1.5f, 1.5f, 1.5f, 5.0f, 6.0f, stage.document(surface(dielectric("b", 0.0f))));
    stage.rectangle(-1.2f, -0.6f, -0.2f, 0.6f, 1.0f, stage.diffuse(Color3(0.0f)));
    prism::LightDesc sun; // towards +x and down, at 45 degrees
    sun.shape = prism::LightDesc::Shape::Distant;
    sun.angle = 0.0f;
    const double s = std::sqrt(0.5);
    prism::Matrix4d m; // local -Z is (s, -s, 0)
    m[0][0] = 0; m[0][1] = 0; m[0][2] = 1;
    m[1][0] = s; m[1][1] = s; m[1][2] = 0;
    m[2][0] = -s; m[2][1] = s; m[2][2] = 0;
    sun.transform = prism::Constant(m);
    stage.scene.addLight(sun);
    const Picture picture = render(renderer, stage);
    checkNear(picture.mean(0.0, -0.4, 0.6, 0.4).alpha, 1.0, 0.0, "a full shadow behind glass");
    checkNear(picture.mean(-1.0, -0.4, -0.4, 0.4).alpha, 1.0, 0.0, "the object behind glass");
    checkNear(picture.mean(1.0, -1.2, 1.3, 1.2).alpha, 1.0 - kThrough, 0.01, "an unshadowed catcher behind glass");
    checkNear(picture.mean(2.0, -3.8, 3.8, -2.0).alpha, 0.0, 0.0, "an unshadowed catcher");
    check(picture.mean(1.0, -1.2, 1.3, 1.2).rgb < 0.02, "a catcher behind glass has no colour of its own");
}

// Smooth normals 20 degrees nearer the horizon than the sheet's own: glossy
// reflections pass below the sheet, and yet nothing shows through it.
void grazing(prism::Renderer const& renderer)
{
    const std::string metal = input("base_metalness", "float", "1") + input("specular_roughness", "float", "0.3");
    const std::string normal = "<input name=\"geometry_normal\" type=\"vector3\" nodename=\"n\"/>";
    const std::string map =
        "<normalmap name=\"n\" type=\"vector3\">" + input("in", "vector3", "0.54, 0.5, 1") + "</normalmap>";
    const std::pair<char const*, std::string> materials[] = {
        {"smooth metal", openPbr(input("base_metalness", "float", "1") + input("specular_roughness", "float", "0"), "0")},
        {"rough metal", openPbr(metal, "0")},
        {"plastic", openPbr(input("specular_roughness", "float", "0.3"), "0")},
        {"metal with a normal map", openPbr(metal + normal, "0", map)}};
    for (auto const& [name, text] : materials) {
        Stage stage(renderer);
        stage.slope(10.0, stage.document(text));
        stage.dome(1.0f);
        View view;
        const Pixel on = render(renderer, stage, view).mean(-1.4, -1.4, 1.4, 1.4);
        view.alpha = false;
        const Pixel off = render(renderer, stage, view).mean(-1.4, -1.4, 1.4, 1.4);
        checkNear(on.alpha, 1.0, 0.0, std::string(name) + " at a grazing angle");
        checkNear(on.rgb, off.rgb, 0.002, std::string(name) + " at a grazing angle keeps its light");
    }
}

// Glass whose smooth normals are not the sheet's: only its reflection, at 45
// degrees to the smooth normal, is light.
void smoothGlass(prism::Renderer const& renderer)
{
    Stage stage(renderer);
    stage.slope(45.0, stage.document(surface(dielectric("b", 0.0f))));
    stage.dome(1.0f);
    const double i = std::sqrt(0.5), t = std::sqrt(1.0 - 0.5 / 2.25);
    const double s = (i - 1.5 * t) / (i + 1.5 * t), p = (1.5 * i - t) / (1.5 * i + t);
    View view;
    view.samples = 1024;
    checkNear(render(renderer, stage, view).mean(-1.4, -1.4, 1.4, 1.4).alpha, 0.5 * (s * s + p * p), 0.002,
              "the alpha of smooth-shaded glass");
}

enum Shape { Ball, Sheet, BallInBall, BallInFog };
struct Glass {
    char const* name;
    std::string glass;
    Shape shape;
    double least, most;
    std::string inner;
    bool lossless = false;
};
std::vector<Glass> glasses()
{
    const std::string smooth = surface(dielectric("b", 0.0f)), rough = surface(dielectric("b", 0.4f));
    return {
        {"smooth glass", smooth, Ball, 0.05, 0.3},
        {"rough glass", rough, Ball, 0.05, 0.6},
        {"glass with a liquid", smooth, BallInBall, 0.05, 0.4, surface(dielectric("b", 0.0f, "RT", "1.33"))},
        {"glass in rough glass", rough, BallInBall, 0.05, 0.7, openPbr(input("specular_ior", "float", "1.8"))},
        {"rough glass in a fog", rough, BallInFog, 0.3, 0.95},
        {"tinted glass", openPbr(input("transmission_color", "color3", "0.9, 0.2, 0.1")), Ball, 0.3, 0.995},
        {"absorbing glass", openPbr(input("transmission_color", "color3", "0.9, 0.2, 0.1") +
                                    input("transmission_depth", "float", "1.5")), Ball, 0.3, 0.995},
        {"dispersive glass", openPbr(input("transmission_dispersion_scale", "float", "1")), Ball, 0.05, 0.3},
        {"a rough thin wall", openPbr(input("geometry_thin_walled", "boolean", "true") +
                                      input("specular_roughness", "float", "0.3")), Sheet, 0.04, 0.2, {}, true},
        {"half diffuse, half glass", openPbr(input("specular_roughness", "float", "0.2"), "0.5"), Ball, 0.75, 0.85},
        {"a sheet that scatters and one that does not",
         surface("<translucent_bsdf name=\"t\" type=\"BSDF\"><input name=\"color\" type=\"color3\" value=\"1, 1, 1\"/>"
                 "</translucent_bsdf>" + dielectric("d", 0.3f, "T") +
                 "<mix name=\"b\" type=\"BSDF\"><input name=\"fg\" type=\"BSDF\" nodename=\"t\"/>"
                 "<input name=\"bg\" type=\"BSDF\" nodename=\"d\"/><input name=\"mix\" type=\"float\" value=\"0.5\"/></mix>"),
         Sheet, 0.45, 0.8},
        {"diffuse transmission",
         surface("<translucent_bsdf name=\"b\" type=\"BSDF\"><input name=\"color\" type=\"color3\" value=\"1, 1, 1\"/>"
                 "</translucent_bsdf>"), Sheet, 1.0, 1.0},
    };
}
// `scale` times a sheet or a ball of 1.5 at (x, z).
void place(Stage& stage, Glass const& c, float x = 0.0f, float z = 0.0f, float scale = 1.0f)
{
    const float r = 1.5f * scale;
    const prism::MaterialId material = stage.document(c.glass);
    if (c.shape == Sheet) stage.rectangle(x - r, z - r, x + r, z + r, 0.0f, material);
    else stage.sphere(x, 0, z, r, material);
    if (c.shape == BallInBall) stage.sphere(x + 0.2f * scale, 0, z, scale, stage.document(c.inner));
}

// Under a white dome the image over white is the ordinary render, whatever
// the glass: no light is lost and none is counted twice. `lossless`: over
// white it is the dome itself (the ordinary render of a single rough sheet
// comes out slightly darker).
void overWhite(prism::Renderer const& renderer)
{
    for (Glass const& c : glasses()) {
        if (c.shape == BallInFog && !prism::volume::Supported()) continue;
        Stage stage(renderer);
        place(stage, c);
        if (c.shape == BallInFog) stage.fog(3.0, 1.0f, 0.6f);
        stage.dome(1.0f);
        View view;
        view.samples = 1024;
        const Pixel clear = render(renderer, stage, view).mean(-1, -1, 1, 1);
        view.domeVisible = true;
        const Pixel full = render(renderer, stage, view).mean(-1, -1, 1, 1);
        for (int k = 0; k < 3; ++k)
            checkNear(clear.color[k] + 1.0 - clear.alpha, c.lossless ? 1.0 : full.color[k], 0.006,
                      std::string(c.name) + " over white, channel " + std::to_string(k));
        checkNear(clear.layers, clear.rgb, 1e-3, std::string(c.name) + ": the light AOVs add up to the colour");
        check(clear.alpha >= c.least && clear.alpha <= c.most,
              std::string(c.name) + " has alpha " + std::to_string(clear.alpha));
        check(full.alpha == 1.0, "the visible dome is opaque");
    }
}

// All kinds of glass in one image, which one kernel renders: over white
// against the ordinary render, a GPU device's against the CPU's.
void together(prism::Renderer const& renderer)
{
    Stage stage(renderer);
    const std::vector<Glass> all = glasses();
    const auto x = [](size_t i) { return float(i % 4) * 2.0f - 3.0f; };
    const auto z = [](size_t i) { return float(i / 4) * 2.4f - 2.4f; };
    for (size_t i = 0; i < all.size(); ++i) place(stage, all[i], x(i), z(i), 0.5f);
    stage.dome(1.0f);
    View view;
    view.samples = 2048;
    const Picture picture = render(renderer, stage, view);
    const bool gpu = device != prism::DevicePreference::Cpu;
    view.cpu = true;
    view.domeVisible = !gpu;
    const Picture other = render(renderer, stage, view);
    for (size_t i = 0; i < all.size(); ++i) {
        const Pixel a = picture.mean(x(i) - 0.5, z(i) - 0.5, x(i) + 0.5, z(i) + 0.5);
        const Pixel b = other.mean(x(i) - 0.5, z(i) - 0.5, x(i) + 0.5, z(i) + 0.5);
        if (gpu) {
            checkNear(a.alpha, b.alpha, 0.008, std::string(all[i].name) + ": the alpha against the CPU's");
            checkNear(a.rgb, b.rgb, 0.008, std::string(all[i].name) + ": the colour against the CPU's");
        } else if (!all[i].lossless) {
            checkNear(a.rgb + 1.0 - a.alpha, b.rgb, 0.008, std::string(all[i].name) + " among others over white");
        }
    }
}

// An absorbing fog, alone and before glass; a scattering one is light.
void fog(prism::Renderer const& renderer)
{
    if (!prism::volume::Supported()) return;
    const double through = std::exp(-1.0 * 0.5);
    for (const bool glass : {false, true}) {
        Stage stage(renderer);
        stage.fog(3.0, 1.0f, 0.0f);
        if (glass) stage.box(-1.5f, -1.5f, 1.5f, 1.5f, 1.0f, 2.0f, stage.document(surface(dielectric("b", 0.0f))));
        stage.dome(1.0f);
        View view;
        view.samples = 1024;
        checkNear(render(renderer, stage, view).mean(-0.7, -0.7, 0.7, 0.7).alpha,
                  1.0 - through * (glass ? kThrough : 1.0), 0.005, glass ? "fog before glass" : "fog");
    }
    Stage stage(renderer);
    stage.fog(3.0, 1.0f, 1.0f);
    stage.dome(1.0f);
    View view;
    view.samples = 1024;
    const Pixel cloud = render(renderer, stage, view).mean(-0.7, -0.7, 0.7, 0.7);
    checkNear(cloud.alpha, 1.0 - through, 0.005, "a white cloud");
    checkNear(cloud.rgb, 1.0 - through, 0.005, "a white cloud's light");
}

// Adaptive sampling and the denoiser see the noise in the alpha.
void noise(prism::Renderer const& renderer)
{
    Stage stage(renderer);
    stage.sphere(0, 0, 0, 1.5f, stage.document(surface(dielectric("b", 0.2f))));
    stage.dome(1.0f);
    const Pixel raw = render(renderer, stage).mean(-1, -1, 1, 1);
    View view;
    view.samples = 1024;
    view.adaptive = 0.02f;
    const Pixel adaptive = render(renderer, stage, view).mean(-1, -1, 1, 1);
    checkNear(adaptive.alpha, raw.alpha, 0.004, "the alpha with adaptive sampling");
#if PRISM_HAS_OIDN
    View few;
    few.samples = 16;
    few.denoise = true;
    const Pixel denoised = render(renderer, stage, few).mean(-1, -1, 1, 1);
    checkNear(denoised.alpha, raw.alpha, 0.015, "the denoised alpha");
    checkNear(denoised.rgb, raw.rgb, 0.015, "the denoised colour");
#endif
}

// The studio backdrop is a background of its own.
void backdrop(prism::Renderer const& renderer)
{
    Stage stage(renderer);
    stage.sphere(0, 0, 0, 1.0f, stage.document(surface(dielectric("b", 0.0f))));
    prism::AddBackdrop(stage.scene, prism::BackdropOptions{});
    View view;
    view.samples = 4;
    const Picture on = render(renderer, stage, view);
    check(on.mean(-0.9, -0.9, 0.9, 0.9).alpha == 1.0, "a studio backdrop stays opaque behind glass");
    view.alpha = false;
    check(on.rgba == render(renderer, stage, view).rgba, "a studio backdrop is the background");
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
        }
        slab(renderer);
        tint(renderer);
        shapedLamps(renderer);
        previewSurface(renderer);
        behind(renderer);
        catcher(renderer);
        grazing(renderer);
        smoothGlass(renderer);
        if (device == prism::DevicePreference::Cpu) {
            condition(renderer);
            overWhite(renderer);
            backdrop(renderer);
        }
        together(renderer);
        fog(renderer);
        noise(renderer);
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        ++failures;
    }
    if (failures) return 1;
    std::cout << "transparent background OK\n";
    return 0;
}
