// The transparent background (RenderSettings::transparentGlass): alpha
// of glass against exact values, what stays opaque behind and beside it, and
// under a white dome the image laid over white against the ordinary render.
//   prism_transparent_background_test [--device vulkan|metal]
// Exit code 77: there is no such device.
#include <prism/backdrop.h>
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include "scene/scene_manager.h"
#include "scene/volume_grid.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <string>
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
std::string dielectric(std::string const& name, float roughness, char const* mode = "RT", char const* ior = "1.5")
{
    const std::string r = std::to_string(roughness);
    return "<dielectric_bsdf name=\"" + name + "\" type=\"BSDF\"><input name=\"ior\" type=\"float\" value=\"" + ior + "\"/>"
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
    bool transparent = true; // the background is, also behind glass
    bool domeVisible = false;
    float adaptive = 0.0f;
    bool denoise = false;
    bool cpu = false;
};

struct Pixel { double rgb = 0.0, alpha = 0.0, layers = 0.0; };

struct Picture {
    std::vector<float> rgba;
    std::vector<Color3> layers; // diffuse + specular + emission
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
                ++count;
            }
        return {sum.rgb / double(count), sum.alpha / double(count), sum.layers / double(count)};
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
    options.cameraDesc = camera;
    options.aovs = {prism::Aov::Color, prism::Aov::Diffuse, prism::Aov::Specular, prism::Aov::Emission};
    if (view.denoise) options.aovs.push_back(prism::Aov::Denoised);
    options.settings.samples = view.samples;
    options.settings.adaptiveThreshold = view.adaptive;
    options.settings.transparentGlass = view.transparent;
    options.settings.domeCameraVisibility = view.domeVisible;
    options.settings.pixelSampling = prism::PixelSampling::Center;
    prism::Session session = renderer.createSession(stage.scene, options);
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

// The setting acts where the camera sees no dome, and nowhere else.
void condition(prism::Renderer const& renderer)
{
    Stage stage(renderer);
    stage.box(-1.5f, -1.5f, 1.5f, 1.5f, 1.0f, 2.0f, stage.document(surface(dielectric("b", 0.0f))));
    stage.dome(1.0f);
    View view;
    view.samples = 16;
    view.domeVisible = true;
    const Picture on = render(renderer, stage, view);
    view.transparent = false;
    check(on.rgba == render(renderer, stage, view).rgba, "nothing changes where the camera sees the dome");
    view.domeVisible = false;
    const Picture opaque = render(renderer, stage, view);
    check(opaque.mean(-1, -1, 1, 1).alpha == 1.0 && opaque.mean(-4, -4, 4, -2).alpha == 0.0,
          "without the setting only the hidden dome is transparent");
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
        view.transparent = false;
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
        {"tinted glass", openPbr(input("transmission_color", "color3", "0.9, 0.2, 0.1")), Ball, 0.3, 0.95},
        {"absorbing glass", openPbr(input("transmission_color", "color3", "0.9, 0.2, 0.1") +
                                    input("transmission_depth", "float", "1.5")), Ball, 0.3, 0.95},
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
        view.transparent = false;
        view.domeVisible = true;
        const Pixel full = render(renderer, stage, view).mean(-1, -1, 1, 1);
        checkNear(clear.rgb + 1.0 - clear.alpha, c.lossless ? 1.0 : full.rgb, 0.004, std::string(c.name) + " over white");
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
    view.transparent = gpu;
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
    view.transparent = false;
    check(on.rgba == render(renderer, stage, view).rgba, "the setting changes nothing with a studio backdrop");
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
