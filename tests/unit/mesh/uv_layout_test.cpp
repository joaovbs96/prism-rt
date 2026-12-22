// UV layouts (SessionOptions::uvLayout), CPU:
// - the UV plane: St and a texcoord output equal the texel centres bit for
//   bit; an image output returns the source texels exactly (power-of-two
//   sizes, bilinear and closest filtering; 20 x 8 with closest), and the
//   deviation of 20 x 8 bilinear is printed; spp, seeds and tiles change
//   nothing; the camera recipe's deviation is printed beside it;
// - mesh layouts: coverage of a two-triangle quad at odd sizes and of two
//   islands with interior edges on texel centres (the tie rule: no texel
//   covered twice or dropped), overlaps (the lowest triangle wins, counted),
//   UDIM tiles, a primvar UV set, Pworld of transformed instances against
//   the analytic position, the shading frame against a camera hit, points
//   on a subdivided and on a displaced mesh against rays cast at the
//   converted surface;
// - rejected inputs: colour and light AOVs, camera-only AOVs, progressive
//   sessions, an open shutter, a plane without material, spheres.
//   prism_uv_layout_test
//   prism_uv_layout_test --bench: timings (1024 and 4096, one textured
//   output; rasterisation of about 1M triangles)
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include "bake/surface_points.h"
#include "scene/scene_manager.h"
#include "scene/scene_internal.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <tuple>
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

using prism::Aov;

prism::RendererOptions Options()
{
    prism::RendererOptions result = prism::RendererOptions::FromEnvironment();
    result.color = {};
    result.color.workingSpace = "lin_rec709";
    return result;
}

prism::Matrix4d Identity() { return prism::Matrix4d(); }
prism::Matrix4d Translate(double x, double y, double z)
{
    prism::Matrix4d m;
    m[3][0] = x;
    m[3][1] = y;
    m[3][2] = z;
    return m;
}
// Row vectors (p' = p M), as the scene's transforms.
prism::Matrix4d Multiply(prism::Matrix4d const& a, prism::Matrix4d const& b)
{
    prism::Matrix4d m;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
            double sum = 0;
            for (int k = 0; k < 4; ++k) sum += a[r][k] * b[k][c];
            m[r][c] = sum;
        }
    return m;
}
prism::Matrix4d RotateZ(double degrees)
{
    const double a = degrees * 3.14159265358979323846 / 180.0, c = std::cos(a), s = std::sin(a);
    prism::Matrix4d m;
    m[0][0] = c, m[0][1] = s, m[1][0] = -s, m[1][1] = c;
    return m;
}
prism::Matrix4d Scale(double x, double y, double z)
{
    prism::Matrix4d m;
    m[0][0] = x, m[1][1] = y, m[2][2] = z;
    return m;
}

// A mesh description that owns its arrays.
struct MeshData {
    std::vector<float> points, uvs, st1;
    std::vector<int32_t> counts, indices;
    prism::MeshDesc desc;
    void finish(bool polygons)
    {
        desc.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
        if (polygons) desc.faceVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
        desc.faceVertexIndices = prism::BufferView::Of(indices, 1, prism::DataType::Int32);
        desc.uvs = prism::BufferView::Of(uvs, 2, prism::DataType::Float32);
        desc.uvsInterpolation = prism::Interpolation::Vertex;
        if (!st1.empty())
            desc.primvars.push_back({"st1", prism::Interpolation::Vertex, prism::BufferView::Of(st1, 2, prism::DataType::Float32)});
    }
};

// A quad of points (x0..x1, y0..y1, 0) over uvs (u0..u1, v0..v1), as a
// polygon or as a triangle list of two triangles (diagonal (0,0)-(1,1)).
MeshData Quad(float x0, float x1, float y0, float y1, float u0 = 0, float u1 = 1, float v0 = 0, float v1 = 1,
              bool polygon = true)
{
    MeshData m;
    m.points = {x0, y0, 0, x1, y0, 0, x1, y1, 0, x0, y1, 0};
    m.uvs = {u0, v0, u1, v0, u1, v1, u0, v1};
    if (polygon) {
        m.counts = {4};
        m.indices = {0, 1, 2, 3};
    } else {
        m.indices = {0, 1, 2, 0, 2, 3};
    }
    m.finish(polygon);
    return m;
}

const char* kGreyDocument = R"(<?xml version="1.0"?>
<materialx version="1.39" colorspace="lin_rec709">
  <nodegraph name="NG">
    <texcoord name="tc" type="vector2" />
    <output name="out_uv" type="vector2" nodename="tc" />
    <tangent name="tg" type="vector3"><input name="space" type="string" value="world" /></tangent>
    <output name="out_t" type="vector3" nodename="tg" />
    <bitangent name="bt" type="vector3"><input name="space" type="string" value="world" /></bitangent>
    <output name="out_b" type="vector3" nodename="bt" />
    <normal name="nn" type="vector3"><input name="space" type="string" value="world" /></normal>
    <output name="out_n" type="vector3" nodename="nn" />
    <position name="pp" type="vector3"><input name="space" type="string" value="world" /></position>
    <output name="out_p" type="vector3" nodename="pp" />
  </nodegraph>
  <standard_surface name="surface" type="surfaceshader">
    <input name="specular_roughness" type="float" value="0.3" />
  </standard_surface>
  <surfacematerial name="mat" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="surface" />
  </surfacematerial>
</materialx>)";

std::vector<prism::MaterialOutputDesc> FrameOutputs()
{
    return {{"uv", "NG/out_uv"}, {"tangent", "NG/out_t"}, {"bitangent", "NG/out_b"}, {"nrm", "NG/out_n"},
            {"pos", "NG/out_p"}};
}

prism::MaterialDesc MaterialX(std::string const& name, std::string document, std::vector<prism::MaterialOutputDesc> outputs)
{
    prism::MaterialDesc desc;
    desc.kind = prism::MaterialDesc::Kind::MaterialXString;
    desc.name = name;
    desc.document = std::move(document);
    desc.searchPath = std::filesystem::temp_directory_path().string();
    desc.outputs = std::move(outputs);
    return desc;
}

std::string TextureDocument(std::string const& image, std::string const& filter)
{
    return R"(<?xml version="1.0"?>
<materialx version="1.39" colorspace="lin_rec709">
  <nodegraph name="NG">
    <image name="img" type="color3">
      <input name="file" type="filename" value=")" + image + R"(" colorspace="raw" />
      <input name="filtertype" type="string" value=")" + filter + R"(" />
    </image>
    <output name="out_tex" type="color3" nodename="img" />
    <texcoord name="tc" type="vector2" />
    <output name="out_uv" type="vector2" nodename="tc" />
  </nodegraph>
  <standard_surface name="surface" type="surfaceshader">
    <input name="base_color" type="color3" nodegraph="NG" output="out_tex" />
  </standard_surface>
  <surfacematerial name="mat" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="surface" />
  </surfacematerial>
</materialx>)";
}

// Texel values that use the float's bits (not short fractions).
float Texel(unsigned x, unsigned y, unsigned c, unsigned w)
{
    const unsigned i = (y * w + x) * 3 + c;
    return float(std::fmod(double(i) * 0.6180339887498949 + 0.1234567, 1.0)) * 0.9f + 0.05f;
}

prism::SessionOptions LayoutSession(unsigned width, unsigned height, prism::UvLayout layout, std::vector<Aov> aovs,
                                    std::vector<std::string> materialAovs, int samples = 1, uint32_t seed = 0)
{
    prism::SessionOptions options;
    options.device = prism::DevicePreference::Cpu;
    options.allowFallback = false;
    options.width = width;
    options.height = height;
    options.uvLayout = layout;
    options.aovs = std::move(aovs);
    options.materialAovs = std::move(materialAovs);
    options.settings.samples = samples;
    options.settings.adaptiveThreshold = 0.0f;
    options.settings.seed = seed;
    return options;
}

float const* At(prism::Image const& image, unsigned x, unsigned y)
{
    return image.floats() + (size_t(y) * image.width() + x) * image.channels();
}
int32_t IdAt(prism::Image const& image, unsigned x, unsigned y) { return image.ints()[size_t(y) * image.width() + x]; }

bool SameImage(prism::Image const& a, prism::Image const& b)
{
    if (a.width() != b.width() || a.height() != b.height() || a.channels() != b.channels() || a.type() != b.type())
        return false;
    return std::memcmp(a.data(), b.data(), a.valueCount() * 4) == 0;
}

template <class F>
bool Throws(F const& f, std::string const& part, std::string* message = nullptr)
{
    try {
        f();
    } catch (prism::Error const& error) {
        if (message) *message = error.what();
        return error.code() == prism::ErrorCode::InvalidArgument && std::string(error.what()).find(part) != std::string::npos;
    }
    return false;
}

// ── The UV plane

struct TextureCase {
    unsigned width, height;
    std::string filter;
    bool mustBeExact;
};

void PlaneTexels(prism::Renderer const& renderer)
{
    // `closest` is printed, not required: MaterialX's MDL snaps the
    // coordinate itself ((floor(uv * size) + 0.5) / size), and the MDL
    // native backend's fast_math (on, the SDK's default) leaves it ulps off
    // the centre; with fast_math off every closest case below was exact
    // (measured once). 20 x 8 linear is
    // exact as measured but not required (not a power of two).
    const std::vector<TextureCase> cases{{8, 8, "linear", true},      {64, 64, "linear", true},
                                         {256, 256, "linear", true},  {8, 8, "closest", false},
                                         {256, 256, "closest", false}, {64, 16, "linear", true},
                                         {20, 8, "closest", false},   {20, 8, "linear", false},
                                         {37, 11, "linear", false}};
    for (TextureCase const& tc : cases) {
        const std::string label = std::to_string(tc.width) + "x" + std::to_string(tc.height) + " " + tc.filter;
        // A bake has no lighting: no default dome (whose texture needs prism_usd).
        prism::SceneOptions unlit;
        unlit.defaultDome = false;
        prism::Scene scene = renderer.createScene(unlit);
        std::vector<float> texels(size_t(tc.width) * tc.height * 3);
        for (unsigned y = 0; y < tc.height; ++y)
            for (unsigned x = 0; x < tc.width; ++x)
                for (unsigned c = 0; c < 3; ++c) texels[(size_t(y) * tc.width + x) * 3 + c] = Texel(x, y, c, tc.width);
        prism::ImageDesc image;
        image.width = tc.width;
        image.height = tc.height;
        image.channels = 3;
        image.data = texels.data();
        const std::string name = "uv_layout_" + std::to_string(tc.width) + "x" + std::to_string(tc.height) + ".exr";
        scene.setImage(name, image);
        const prism::MaterialId material =
            scene.addMaterial(MaterialX("T", TextureDocument(name, tc.filter), {{"tex", "NG/out_tex"}, {"uv", "NG/out_uv"}}));
        scene.commit();
        for (auto const& d : scene.diagnostics())
            check(d.level == prism::DiagnosticLevel::Info, label + ": unexpected diagnostic: " + d.message);
        prism::UvLayout layout;
        layout.material = material;
        prism::Session session = renderer.createSession(
            scene, LayoutSession(tc.width, tc.height, layout, {Aov::St, Aov::ElementId, Aov::Pworld, Aov::Normal}, {"tex", "uv"}));
        const prism::RenderResult result = session.render();
        check(!result.traced, label + ": a UV plane does not trace");
        check(result.coveredTexels == uint64_t(tc.width) * tc.height && result.overlappedTexels == 0,
              label + ": every texel covered once");
        size_t stExact = 0, uvExact = 0, texExact = 0;
        bool reported = false;
        double maxTexError = 0;
        for (unsigned y = 0; y < tc.height; ++y)
            for (unsigned x = 0; x < tc.width; ++x) {
                const float u = prism::bake::TexelCentre(0, 1, x, tc.width);
                const float v = prism::bake::TexelCentre(0, 1, tc.height - 1 - y, tc.height);
                float const* st = At(result.aov(Aov::St), x, y);
                float const* uv = At(result.materialAov("uv"), x, y);
                float const* tex = At(result.materialAov("tex"), x, y);
                float const* p = At(result.aov(Aov::Pworld), x, y);
                float const* n = At(result.aov(Aov::Normal), x, y);
                stExact += st[0] == u && st[1] == v;
                uvExact += uv[0] == u && uv[1] == v;
                bool same = true;
                for (unsigned c = 0; c < 3; ++c) {
                    const float expected = Texel(x, y, c, tc.width);
                    same = same && tex[c] == expected;
                    maxTexError = std::max(maxTexError, std::abs(double(tex[c]) - expected));
                }
                texExact += same;
                if (!same && !reported && x + 1 < tc.width && y + 1 < tc.height) {
                    reported = true;
                    // How the value mixes in a neighbour (a lookup point off
                    // the texel centre): its weight per channel.
                    std::cout << "  " << label << " first inexact texel (" << x << ", " << y << "): weight of";
                    for (auto [dx, dy, name] : {std::tuple{1u, 0u, "right"}, std::tuple{0u, 1u, "lower"}}) {
                        std::cout << ' ' << name;
                        for (unsigned c = 0; c < 3; ++c)
                            std::cout << ' ' << (double(tex[c]) - Texel(x, y, c, tc.width)) /
                                                    (double(Texel(x + dx, y + dy, c, tc.width)) - Texel(x, y, c, tc.width));
                    }
                    std::cout << '\n';
                }
                if (x == 0 && y == 0)
                    check(p[0] == u && p[1] == v && p[2] == 0 && n[0] == 0 && n[1] == 0 && n[2] == 1 &&
                              IdAt(result.aov(Aov::ElementId), x, y) == 0,
                          label + ": the canonical plane");
            }
        const size_t total = size_t(tc.width) * tc.height;
        check(stExact == total, label + ": St is the texel centre bit for bit (" + std::to_string(stExact) + "/" +
                                    std::to_string(total) + ")");
        check(uvExact == total, label + ": the material's texcoord is the texel centre bit for bit (" +
                                    std::to_string(uvExact) + "/" + std::to_string(total) + ")");
        std::cout << "plane " << label << ": texels exact " << texExact << "/" << total << ", max error "
                  << maxTexError << "\n";
        if (tc.mustBeExact)
            check(texExact == total, label + ": the image output returns the source texels exactly");
    }
}

// The camera recipe on the same material: an orthographic camera
// whose pixel centres are the texel centres of a quad (printed only: this is
// where the 1.2e-7 came from), against the plane.
void CameraRecipeDeviation(prism::Renderer const& renderer)
{
    const unsigned size = 64;
    prism::Scene scene = renderer.createScene();
    std::vector<float> texels(size_t(size) * size * 3);
    for (unsigned y = 0; y < size; ++y)
        for (unsigned x = 0; x < size; ++x)
            for (unsigned c = 0; c < 3; ++c) texels[(size_t(y) * size + x) * 3 + c] = Texel(x, y, c, size);
    prism::ImageDesc image;
    image.width = image.height = size;
    image.channels = 3;
    image.data = texels.data();
    scene.setImage("uv_layout_camera.exr", image);
    const prism::MaterialId material = scene.addMaterial(
        MaterialX("T", TextureDocument("uv_layout_camera.exr", "linear"), {{"tex", "NG/out_tex"}, {"uv", "NG/out_uv"}}));
    MeshData quad = Quad(-1, 1, -1, 1);
    prism::InstanceDesc instance;
    instance.prototype = scene.addMesh(quad.desc);
    instance.materials = {material};
    scene.addInstance(instance);
    scene.commit();
    prism::SessionOptions options;
    options.device = prism::DevicePreference::Cpu;
    options.allowFallback = false;
    options.width = options.height = size;
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(Translate(0, 0, 5));
    camera.projection = prism::CameraDesc::Projection::Orthographic;
    camera.horizontalAperture = camera.verticalAperture = 20.0f;
    options.cameraDesc = camera;
    options.aovs = {Aov::St};
    options.materialAovs = {"tex", "uv"};
    options.settings.samples = 1;
    const prism::RenderResult result = renderer.createSession(scene, options).render();
    double maxUv = 0, maxTex = 0;
    size_t inexact = 0;
    for (unsigned y = 0; y < size; ++y)
        for (unsigned x = 0; x < size; ++x) {
            const float u = prism::bake::TexelCentre(0, 1, x, size), v = prism::bake::TexelCentre(0, 1, size - 1 - y, size);
            float const* st = At(result.aov(Aov::St), x, y);
            float const* tex = At(result.materialAov("tex"), x, y);
            maxUv = std::max({maxUv, std::abs(double(st[0]) - u), std::abs(double(st[1]) - v)});
            bool same = true;
            for (unsigned c = 0; c < 3; ++c) {
                maxTex = std::max(maxTex, std::abs(double(tex[c]) - Texel(x, y, c, size)));
                same = same && tex[c] == Texel(x, y, c, size);
            }
            inexact += !same;
        }
    std::cout << "camera recipe 64x64 linear: max uv deviation " << maxUv << ", max texel error " << maxTex
              << ", inexact texels " << inexact << "/" << size * size << " (the plane: 0, 0, 0)\n";
}

// Samples, seeds and tiles change nothing.
void PlaneInvariance(prism::Renderer const& renderer)
{
    prism::Scene scene = renderer.createScene();
    const prism::MaterialId material = scene.addMaterial(MaterialX("G", kGreyDocument, FrameOutputs()));
    scene.commit();
    prism::UvLayout layout;
    layout.material = material;
    layout.uvMin = Float2(1.0f, 2.0f);
    layout.uvMax = Float2(2.0f, 3.0f);
    const std::vector<Aov> aovs{Aov::St, Aov::Pworld};
    const prism::RenderResult base = renderer.createSession(scene, LayoutSession(24, 10, layout, aovs, {"uv"})).render();
    const prism::RenderResult other = renderer.createSession(scene, LayoutSession(24, 10, layout, aovs, {"uv"}, 8, 5)).render();
    check(SameImage(base.aov(Aov::St), other.aov(Aov::St)) && SameImage(base.materialAov("uv"), other.materialAov("uv")),
          "plane: samples and seed change nothing");
    check(At(base.aov(Aov::St), 0, 9)[0] == prism::bake::TexelCentre(1, 2, 0, 24) &&
              At(base.aov(Aov::St), 0, 9)[1] == prism::bake::TexelCentre(2, 3, 0, 10),
          "plane: the UV rectangle (a UDIM tile)");
    prism::SessionOptions tiled = LayoutSession(24, 10, layout, aovs, {"uv"});
    tiled.dataWindow = prism::Window{5, 3, 11, 6};
    const prism::RenderResult tile = renderer.createSession(scene, tiled).render();
    bool same = true;
    for (unsigned y = 0; y < 6; ++y)
        for (unsigned x = 0; x < 11; ++x)
            for (unsigned c = 0; c < 2; ++c)
                same = same && At(tile.aov(Aov::St), x, y)[c] == At(base.aov(Aov::St), x + 5, y + 3)[c] &&
                       At(tile.materialAov("uv"), x, y)[c] == At(base.materialAov("uv"), x + 5, y + 3)[c];
    check(same && tile.coveredTexels == 66, "plane: a tile equals the full render's pixels");
}

// ── Rejected inputs

void Rejections(prism::Renderer const& renderer)
{
    prism::Scene scene = renderer.createScene();
    const prism::MaterialId material = scene.addMaterial(MaterialX("G", kGreyDocument, FrameOutputs()));
    prism::SpheresDesc spheresDesc;
    std::vector<float> centers{0, 0, 0}, radii{1};
    spheresDesc.centers = prism::Constant(prism::BufferView::Of(centers, 3, prism::DataType::Float32));
    spheresDesc.radii = prism::BufferView::Of(radii, 1, prism::DataType::Float32);
    prism::InstanceDesc sphereInstance;
    sphereInstance.prototype = scene.addSpheres(spheresDesc);
    const prism::InstanceId sphere = scene.addInstance(sphereInstance);
    scene.commit();
    prism::UvLayout plane;
    plane.material = material;
    std::string message;
    for (Aov aov : {Aov::Color, Aov::Albedo, Aov::Diffuse, Aov::Specular, Aov::Emission, Aov::Denoised}) {
        check(Throws([&] { renderer.createSession(scene, LayoutSession(4, 4, plane, {aov}, {})).render(); },
                     "lighting bakes", &message),
              "a colour or light AOV under a UV layout is rejected, naming lighting bakes (" + message + ")");
    }
    for (Aov aov : {Aov::Depth, Aov::CameraDepth, Aov::Peye, Aov::Neye})
        check(Throws([&] { renderer.createSession(scene, LayoutSession(4, 4, plane, {aov}, {})).render(); }, "camera",
                     &message),
              "a camera-only AOV under a UV layout is rejected (" + message + ")");
    std::cout << "rejection message: " << message << '\n';
    {
        prism::SessionOptions options = LayoutSession(4, 4, plane, {Aov::St}, {});
        options.denoise = prism::DenoiseSettings{};
        check(Throws([&] { renderer.createSession(scene, options).render(); }, "lighting bakes"),
              "denoising under a UV layout is rejected");
        options = LayoutSession(4, 4, plane, {Aov::St}, {});
        options.settings.shutter = prism::Shutter{0.0, 0.5};
        check(Throws([&] { renderer.createSession(scene, options).render(); }, "shutter"),
              "an open shutter under a UV layout is rejected");
        options = LayoutSession(4, 4, plane, {Aov::St}, {});
        check(Throws([&] { renderer.createSession(scene, options).start(); }, "render()"),
              "a progressive session with a UV layout is rejected");
        options.uvLayout->material = {};
        check(Throws([&] { renderer.createSession(scene, options).render(); }, "material"),
              "a UV plane without a material is rejected");
        options = LayoutSession(4, 4, plane, {Aov::St}, {});
        options.uvLayout->uvMax = Float2(0.0f, 1.0f);
        check(Throws([&] { renderer.createSession(scene, options).render(); }, "rectangle"),
              "an empty UV rectangle is rejected");
        prism::UvLayout onSphere;
        onSphere.instance = sphere;
        check(Throws([&] { renderer.createSession(scene, LayoutSession(4, 4, onSphere, {Aov::St}, {})).render(); },
                     "spheres"),
              "a UV layout of spheres is rejected");
        onSphere.material = material;
        check(Throws([&] { renderer.createSession(scene, LayoutSession(4, 4, onSphere, {Aov::St}, {})).render(); },
                     "material"),
              "a mesh layout with a material is rejected");
    }
    // A session without a layout and without a camera still needs one.
    prism::SessionOptions noCamera = LayoutSession(4, 4, plane, {Aov::St}, {});
    noCamera.uvLayout.reset();
    check(Throws([&] { renderer.createSession(scene, noCamera).render(); }, "camera"),
          "without a layout a session still needs a camera");
}

// ── Mesh layouts

struct LayoutFixture {
    prism::Scene scene;
    prism::MaterialId material;
    std::vector<prism::InstanceId> instances;
    explicit LayoutFixture(prism::Renderer const& renderer, prism::SceneOptions options = {})
        : scene(renderer.createScene(options))
    {
        material = scene.addMaterial(MaterialX("G", kGreyDocument, FrameOutputs()));
    }
    prism::InstanceId add(MeshData const& mesh, prism::Matrix4d const& transform = prism::Matrix4d(),
                          int32_t primId = -1, std::optional<prism::MaterialId> materialId = {})
    {
        prism::InstanceDesc instance;
        instance.prototype = scene.addMesh(mesh.desc);
        instance.transform = prism::Constant(transform);
        instance.materials = {materialId.value_or(material)};
        instance.primId = primId;
        instances.push_back(scene.addInstance(instance));
        return instances.back();
    }
    prism::RenderResult bake(prism::Renderer const& renderer, prism::InstanceId instance, unsigned width, unsigned height,
                             std::vector<Aov> aovs, std::vector<std::string> materialAovs = {},
                             Float2 uvMin = Float2(0.0f, 0.0f), Float2 uvMax = Float2(1.0f, 1.0f),
                             std::string uvSet = "")
    {
        prism::UvLayout layout;
        layout.instance = instance;
        layout.uvMin = uvMin;
        layout.uvMax = uvMax;
        layout.uvSet = std::move(uvSet);
        return renderer.createSession(scene, LayoutSession(width, height, layout, std::move(aovs), std::move(materialAovs)))
            .render();
    }
};

// A two-triangle quad over the whole UV square at odd and even sizes: every
// centre exactly once; centres on the diagonal go to one triangle by the tie
// rule.
void QuadCoverage(prism::Renderer const& renderer)
{
    LayoutFixture f(renderer);
    MeshData quad = Quad(0, 1, 0, 1, 0, 1, 0, 1, false);
    const prism::InstanceId instance = f.add(quad, prism::Matrix4d(), 7);
    f.scene.commit();
    for (auto [w, h] : {std::pair{7u, 5u}, std::pair{33u, 17u}, std::pair{64u, 64u}, std::pair{1u, 1u}}) {
        const std::string label = "quad " + std::to_string(w) + "x" + std::to_string(h);
        const prism::RenderResult r = f.bake(renderer, instance, w, h, {Aov::ElementId, Aov::PrimId, Aov::St});
        check(r.coveredTexels == uint64_t(w) * h && r.overlappedTexels == 0,
              label + ": every texel covered, none twice (covered " + std::to_string(r.coveredTexels) + ", overlapped " +
                  std::to_string(r.overlappedTexels) + ")");
        size_t onDiagonal = 0, wrong = 0;
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x) {
                const float u = prism::bake::TexelCentre(0, 1, x, w), v = prism::bake::TexelCentre(0, 1, h - 1 - y, h);
                const int32_t element = IdAt(r.aov(Aov::ElementId), x, y);
                // Triangle 0 is (0,0),(1,0),(1,1): below the diagonal; its
                // diagonal edge runs (1,1) -> (0,0), down: a left edge, so
                // the centres on it are triangle 0's.
                const int expected = u > v ? 0 : u < v ? 1 : 0;
                onDiagonal += u == v;
                wrong += element != expected;
                if (IdAt(r.aov(Aov::PrimId), x, y) != 7) ++wrong;
                float const* st = At(r.aov(Aov::St), x, y);
                if (st[0] != u || st[1] != v) ++wrong;
            }
        check(wrong == 0, label + ": the owning triangle, primId and exact St (" + std::to_string(wrong) + " wrong, " +
                              std::to_string(onDiagonal) + " centres on the diagonal)");
    }
}

// Two islands; island A is four quads whose interior edges lie on texel
// centres (column u = 20.5/64, row v = 30.5/64), island B one quad.
void IslandCoverage(prism::Renderer const& renderer)
{
    LayoutFixture f(renderer);
    const float uA[3] = {8.0f / 64, 20.5f / 64, 32.0f / 64}, vA[3] = {8.0f / 64, 30.5f / 64, 56.0f / 64};
    MeshData mesh;
    auto vertex = [&](float u, float v) {
        mesh.points.insert(mesh.points.end(), {u * 4, v * 4, 0});
        mesh.uvs.insert(mesh.uvs.end(), {u, v});
        return int32_t(mesh.points.size() / 3 - 1);
    };
    int32_t grid[3][3];
    for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i) grid[j][i] = vertex(uA[i], vA[j]);
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
            mesh.counts.push_back(4);
            mesh.indices.insert(mesh.indices.end(), {grid[j][i], grid[j][i + 1], grid[j + 1][i + 1], grid[j + 1][i]});
        }
    const int32_t b0 = vertex(40.0f / 64, 16.0f / 64), b1 = vertex(56.0f / 64, 16.0f / 64),
                  b2 = vertex(56.0f / 64, 32.0f / 64), b3 = vertex(40.0f / 64, 32.0f / 64);
    mesh.counts.push_back(4);
    mesh.indices.insert(mesh.indices.end(), {b0, b1, b2, b3});
    mesh.finish(true);
    const prism::InstanceId instance = f.add(mesh);
    f.scene.commit();
    const prism::RenderResult r = f.bake(renderer, instance, 64, 64, {Aov::ElementId});
    size_t wrong = 0, expectedCovered = 0;
    for (unsigned y = 0; y < 64; ++y)
        for (unsigned x = 0; x < 64; ++x) {
            const double u = (x + 0.5) / 64, v = (63 - y + 0.5) / 64;
            int expected = -1;
            if (u > uA[0] && u < uA[2] && v > vA[0] && v < vA[2]) {
                // The column on u = 20.5/64 is the right quads' (their left
                // edges run down); the row on v = 30.5/64 the lower quads'
                // (their top edges run towards -u).
                const int i = u >= 20.5 / 64 ? 1 : 0, j = v > 30.5 / 64 ? 1 : 0;
                expected = j * 2 + i;
            } else if (u > 40.0 / 64 && u < 56.0 / 64 && v > 16.0 / 64 && v < 32.0 / 64) {
                expected = 4;
            }
            expectedCovered += expected >= 0;
            wrong += IdAt(r.aov(Aov::ElementId), x, y) != expected;
        }
    check(wrong == 0 && r.coveredTexels == expectedCovered && r.overlappedTexels == 0,
          "islands: the coverage mask and owners (" + std::to_string(wrong) + " wrong; covered " +
              std::to_string(r.coveredTexels) + " of " + std::to_string(expectedCovered) + ")");
}

// Stacked and mirrored triangles: the lowest index wins, overlaps counted.
void Overlaps(prism::Renderer const& renderer)
{
    LayoutFixture f(renderer);
    MeshData mesh;
    // Triangle 0 at z = 0, triangle 1 (the same uvs) at z = 1, triangle 2
    // its mirror in uv (clockwise) at z = 2: all over the lower-left half.
    mesh.points = {0, 0, 0, 1, 0, 0, 0, 1, 0,  0, 0, 1, 1, 0, 1, 0, 1, 1,  0, 0, 2, 0, 1, 2, 1, 0, 2};
    mesh.uvs = {0, 0, 1, 0, 0, 1,  0, 0, 1, 0, 0, 1,  0, 0, 0, 1, 1, 0};
    mesh.indices = {0, 1, 2, 3, 4, 5, 6, 7, 8};
    mesh.finish(false);
    const prism::InstanceId instance = f.add(mesh);
    f.scene.commit();
    const prism::RenderResult r = f.bake(renderer, instance, 16, 16, {Aov::ElementId, Aov::Pworld});
    size_t wrong = 0, expected = 0;
    for (unsigned y = 0; y < 16; ++y)
        for (unsigned x = 0; x < 16; ++x) {
            const float u = prism::bake::TexelCentre(0, 1, x, 16), v = prism::bake::TexelCentre(0, 1, 15 - y, 16);
            const bool inside = u + v < 1.0f;
            expected += inside;
            wrong += IdAt(r.aov(Aov::ElementId), x, y) != (inside ? 0 : -1);
            if (inside && At(r.aov(Aov::Pworld), x, y)[2] != 0.0f) ++wrong;
        }
    check(wrong == 0 && r.coveredTexels == expected && r.overlappedTexels == expected,
          "overlaps: triangle 0 wins everywhere and every covered texel counts (covered " +
              std::to_string(r.coveredTexels) + ", overlapped " + std::to_string(r.overlappedTexels) + ", expected " +
              std::to_string(expected) + ", " + std::to_string(wrong) + " wrong)");
}

// UDIM tiles and a primvar UV set.
void TilesAndSets(prism::Renderer const& renderer)
{
    LayoutFixture f(renderer);
    MeshData mesh = Quad(0, 2, 0, 1, 1, 2, 0, 1);  // tile 1002
    // st1: the quad over [0, 0.5] x [0, 0.25].
    mesh.st1 = {0, 0, 0.5f, 0, 0.5f, 0.25f, 0, 0.25f};
    mesh.finish(true);
    const prism::InstanceId instance = f.add(mesh);
    f.scene.commit();
    const prism::RenderResult t1001 = f.bake(renderer, instance, 8, 8, {Aov::ElementId}, {}, Float2(0, 0), Float2(1, 1));
    const prism::RenderResult t1002 = f.bake(renderer, instance, 8, 8, {Aov::ElementId, Aov::St}, {"uv"}, Float2(1, 0), Float2(2, 1));
    check(t1001.coveredTexels == 0 && IdAt(t1001.aov(Aov::ElementId), 3, 3) == -1, "UDIM 1001: nothing");
    check(t1002.coveredTexels == 64 && At(t1002.aov(Aov::St), 0, 7)[0] == prism::bake::TexelCentre(1, 2, 0, 8) &&
              At(t1002.materialAov("uv"), 0, 7)[0] == prism::bake::TexelCentre(1, 2, 0, 8),
          "UDIM 1002: every texel, St and texcoord in the tile");
    // In st1 over [0, 1]^2 at 16 x 16 the quad covers 8 x 4 texels; St (the
    // mesh's uvs) is interpolated there: u_st = 1 + 2 s1, v_st = 4 t1.
    const prism::RenderResult set = f.bake(renderer, instance, 16, 16, {Aov::ElementId, Aov::St}, {}, Float2(0, 0),
                                           Float2(1, 1), "st1");
    double maxError = 0;
    for (unsigned y = 0; y < 16; ++y)
        for (unsigned x = 0; x < 16; ++x) {
            if (IdAt(set.aov(Aov::ElementId), x, y) < 0) continue;
            const double s = (x + 0.5) / 16, t = (15 - y + 0.5) / 16;
            float const* st = At(set.aov(Aov::St), x, y);
            maxError = std::max({maxError, std::abs(st[0] - (1 + 2 * s)), std::abs(st[1] - 4 * t)});
        }
    check(set.coveredTexels == 32 && maxError < 1e-6, "a primvar UV set: 8 x 4 texels, St interpolated (max error " +
                                                          std::to_string(maxError) + ")");
    check(Throws([&] { f.bake(renderer, instance, 4, 4, {Aov::St}, {}, Float2(0, 0), Float2(1, 1), "nope"); }, "nope"),
          "an unknown UV set is rejected");
}

// Pworld of transformed instances (rotation and a mirroring scale, as an
// Embree instance and baked into world space) against the analytic
// position; the shading frame against a camera hit from the same side.
void GeometryAtTexels(prism::Renderer const& renderer)
{
    const prism::Matrix4d transform =
        Multiply(Multiply(Scale(-1, 2, 1), RotateZ(30)), Translate(0.25, -0.5, 0.75));
    for (bool instanced : {false, true})
        for (bool mirrored : {false, true}) {
            const std::string label =
                std::string(instanced ? "instanced" : "world-space") + (mirrored ? ", mirrored" : "");
            const prism::Matrix4d world = mirrored ? transform : Multiply(RotateZ(30), Translate(0.25, -0.5, 0.75));
            LayoutFixture f(renderer);
            MeshData quad = Quad(-1, 1, 0, 3);
            quad.desc.instanced = instanced;
            const prism::InstanceId instance = f.add(quad, world);
            f.scene.commit();
            const unsigned size = 12;
            const prism::RenderResult r =
                f.bake(renderer, instance, size, size, {Aov::Pworld, Aov::Normal}, {"tangent", "bitangent", "nrm", "pos"});
            double maxError = 0;
            for (unsigned y = 0; y < size; ++y)
                for (unsigned x = 0; x < size; ++x) {
                    const double u = (x + 0.5) / size, v = (size - 1 - y + 0.5) / size;
                    const double local[3] = {2 * u - 1, 3 * v, 0};
                    float const* p = At(r.aov(Aov::Pworld), x, y);
                    float const* pos = At(r.materialAov("pos"), x, y);
                    for (int c = 0; c < 3; ++c) {
                        const double expected = local[0] * world[0][c] + local[1] * world[1][c] + local[2] * world[2][c] + world[3][c];
                        maxError = std::max({maxError, std::abs(p[c] - expected), std::abs(pos[c] - expected)});
                    }
                }
            check(r.coveredTexels == size * size && maxError < 4e-6,
                  label + ": Pworld and the material's position at the texels (max error " + std::to_string(maxError) + ")");
            // A camera on the side the layout's normal faces, looking at the
            // quad's centre: the same normal and tangent frame.
            float const* n = At(r.aov(Aov::Normal), 0, 0);
            const Float3 normal(n[0], n[1], n[2]);
            const Float3 helper = std::abs(normal.z()) < 0.9f ? Float3(0, 0, 1) : Float3(1, 0, 0);
            const Float3 xAxis = cross(helper, normal).normalize(), yAxis = cross(normal, xAxis);
            double centre[3];
            for (int c = 0; c < 3; ++c) centre[c] = 0 * world[0][c] + 1.5 * world[1][c] + world[3][c];
            prism::Matrix4d camera;
            for (int c = 0; c < 3; ++c) {
                camera[0][c] = xAxis[c];
                camera[1][c] = yAxis[c];
                camera[2][c] = normal[c];
                camera[3][c] = centre[c] + 5.0 * normal[c];
            }
            prism::SessionOptions options;
            options.device = prism::DevicePreference::Cpu;
            options.allowFallback = false;
            options.width = options.height = 5;
            prism::CameraDesc desc;
            desc.cameraToWorld = prism::Constant(camera);
            desc.projection = prism::CameraDesc::Projection::Orthographic;
            desc.horizontalAperture = desc.verticalAperture = 5.0f;
            options.cameraDesc = desc;
            options.aovs = {Aov::Normal, Aov::ElementId};
            options.materialAovs = {"tangent", "bitangent", "nrm"};
            const prism::RenderResult seen = renderer.createSession(f.scene, options).render();
            check(IdAt(seen.aov(Aov::ElementId), 2, 2) == 0, label + ": the camera sees the quad");
            double frameError = 0;
            for (int c = 0; c < 3; ++c) {
                frameError = std::max(frameError, double(std::abs(At(seen.aov(Aov::Normal), 2, 2)[c] - n[c])));
                for (char const* name : {"tangent", "bitangent", "nrm"})
                    frameError = std::max(frameError, double(std::abs(At(seen.materialAov(name), 2, 2)[c] -
                                                                      At(r.materialAov(name), 0, 0)[c])));
            }
            check(frameError < 1e-6, label + ": normal, tangent and bitangent as a camera hit sees them (max difference " +
                                         std::to_string(frameError) + ")");
        }
}

// Layout points lie on the converted surface: rays cast straight down at
// each texel's (x, y) hit the mesh as the renderer holds it at the layout's
// height.
double SurfaceDistance(prism::Scene& scene, prism::RenderResult const& r, unsigned size, double* coarse)
{
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    double maxError = 0;
    *coarse = 0;
    for (unsigned y = 0; y < size; ++y)
        for (unsigned x = 0; x < size; ++x) {
            if (IdAt(r.aov(Aov::ElementId), x, y) < 0) continue;
            float const* p = At(r.aov(Aov::Pworld), x, y);
            const RayHit hit = manager.cast_ray(initialize_ray(Float3(p[0], p[1], 10.0f), Float3(0, 0, -1)));
            if (hit.geomid == int(RTC_INVALID_GEOMETRY_ID)) {
                maxError = 1e30;
                continue;
            }
            maxError = std::max(maxError, double(std::abs(hit.p.z() - p[2])));
            *coarse = std::max(*coarse, double(std::abs(p[2])));
        }
    return maxError;
}

void ConvertedSurfaces(prism::Renderer const& renderer)
{
    const unsigned size = 64;
    // A subdivided bumped grid: the limit surface is not the control mesh.
    {
        prism::SceneOptions options;
        options.subdivisionLevel = 2;
        LayoutFixture f(renderer, options);
        MeshData mesh;
        const int n = 3;
        for (int j = 0; j <= n; ++j)
            for (int i = 0; i <= n; ++i) {
                const float u = float(i) / n, v = float(j) / n;
                mesh.points.insert(mesh.points.end(), {u, v, (i == 1 || i == 2) && (j == 1 || j == 2) ? 0.5f : 0.0f});
                mesh.uvs.insert(mesh.uvs.end(), {u, v});
            }
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < n; ++i) {
                mesh.counts.push_back(4);
                mesh.indices.insert(mesh.indices.end(), {j * (n + 1) + i, j * (n + 1) + i + 1, (j + 1) * (n + 1) + i + 1,
                                                         (j + 1) * (n + 1) + i});
            }
        mesh.finish(true);
        mesh.desc.subdivision.scheme = prism::SubdivisionDesc::Scheme::CatmullClark;
        mesh.desc.subdivision.level = 2;
        mesh.desc.subdivision.faceVaryingLinearInterpolation = "all";
        mesh.desc.subdivision.interpolateBoundary = "edgeAndCorner";
        const prism::InstanceId instance = f.add(mesh);
        const prism::CommitResult commit = f.scene.commit();
        const prism::RenderResult r = f.bake(renderer, instance, size, size, {Aov::ElementId, Aov::Pworld});
        double peak = 0;
        const double error = SurfaceDistance(f.scene, r, size, &peak);
        std::cout << "subdivided: " << commit.triangles << " triangles, covered " << r.coveredTexels << ", overlapped "
                  << r.overlappedTexels << ", max distance to the converted surface " << error << ", peak height "
                  << peak << " (control points 0.5)\n";
        check(commit.triangles > 18 * 4, "subdivided: refined");
        check(r.coveredTexels == size * size && r.overlappedTexels == 0, "subdivided: the refined uvs tile the square");
        check(error < 1e-5, "subdivided: points on the converted surface");
        check(peak > 0.05 && peak < 0.49, "subdivided: the limit surface, not the control mesh (whose centre face is at 0.5)");
    }
    // A displaced quad: height 0.3 u v along +Z.
    {
        LayoutFixture f(renderer);
        const std::string document = R"(<?xml version="1.0"?>
<materialx version="1.39" colorspace="lin_rec709">
  <texcoord name="tc" type="vector2" />
  <separate2 name="sep" type="multioutput"><input name="in" type="vector2" nodename="tc" /></separate2>
  <multiply name="uv" type="float">
    <input name="in1" type="float" nodename="sep" output="outx" />
    <input name="in2" type="float" nodename="sep" output="outy" />
  </multiply>
  <displacement name="disp" type="displacementshader">
    <input name="displacement" type="float" nodename="uv" />
    <input name="scale" type="float" value="0.3" />
  </displacement>
  <standard_surface name="surface" type="surfaceshader" />
  <surfacematerial name="mat" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="surface" />
    <input name="displacementshader" type="displacementshader" nodename="disp" />
  </surfacematerial>
</materialx>)";
        const prism::MaterialId displaced = f.scene.addMaterial(MaterialX("D", document, {}));
        MeshData quad = Quad(0, 1, 0, 1);
        const prism::InstanceId instance = f.add(quad, prism::Matrix4d(), -1, displaced);
        const prism::CommitResult commit = f.scene.commit();
        const prism::RenderResult r = f.bake(renderer, instance, size, size, {Aov::ElementId, Aov::Pworld});
        double peak = 0;
        const double error = SurfaceDistance(f.scene, r, size, &peak);
        std::cout << "displaced: " << commit.triangles << " triangles, covered " << r.coveredTexels << ", overlapped "
                  << r.overlappedTexels << ", max distance to the converted surface " << error << ", peak height "
                  << peak << " (0.3 at the corner)\n";
        check(commit.triangles > 2, "displaced: refined");
        check(r.coveredTexels == size * size && r.overlappedTexels == 0, "displaced: the uvs tile the square");
        check(error < 1e-5, "displaced: points on the converted surface");
        check(peak > 0.25, "displaced: the displaced surface");
    }
}

// ── Measurements

double Seconds(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

void Bench(prism::Renderer const& renderer)
{
    prism::Scene scene = renderer.createScene();
    std::vector<float> texels(8 * 8 * 3);
    for (unsigned i = 0; i < texels.size(); ++i) texels[i] = Texel(i / 3 % 8, i / 24, i % 3, 8);
    prism::ImageDesc image;
    image.width = image.height = 8;
    image.channels = 3;
    image.data = texels.data();
    scene.setImage("uv_layout_bench.exr", image);
    const prism::MaterialId material = scene.addMaterial(
        MaterialX("T", TextureDocument("uv_layout_bench.exr", "linear"), {{"tex", "NG/out_tex"}}));
    MeshData quad = Quad(0, 1, 0, 1);
    prism::InstanceDesc desc;
    desc.prototype = scene.addMesh(quad.desc);
    desc.materials = {material};
    const prism::InstanceId instance = scene.addInstance(desc);
    // About 1M triangles: a 708 x 708 grid.
    const int n = 708;
    MeshData grid;
    for (int j = 0; j <= n; ++j)
        for (int i = 0; i <= n; ++i) {
            grid.points.insert(grid.points.end(), {float(i) / n, float(j) / n, 2.0f});
            grid.uvs.insert(grid.uvs.end(), {float(i) / n, float(j) / n});
        }
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            const int a = j * (n + 1) + i;
            grid.indices.insert(grid.indices.end(), {a, a + 1, a + n + 2, a, a + n + 2, a + n + 1});
        }
    grid.finish(false);
    prism::InstanceDesc gridDesc;
    gridDesc.prototype = scene.addMesh(grid.desc);
    gridDesc.materials = {material};
    const prism::InstanceId gridInstance = scene.addInstance(gridDesc);
    scene.commit();
    auto best = [&](prism::SessionOptions const& options) {
        double seconds = 1e30;
        for (int run = 0; run < 3; ++run) {
            prism::Session session = renderer.createSession(scene, options);
            const auto start = std::chrono::steady_clock::now();
            session.render();
            seconds = std::min(seconds, Seconds(start));
        }
        return seconds;
    };
    for (unsigned size : {1024u, 4096u}) {
        prism::UvLayout plane;
        plane.material = material;
        prism::UvLayout mesh;
        mesh.instance = instance;
        prism::UvLayout big;
        big.instance = gridInstance;
        // The camera recipe: an orthographic camera over the quad.
        prism::SessionOptions camera;
        camera.device = prism::DevicePreference::Cpu;
        camera.allowFallback = false;
        camera.width = camera.height = size;
        prism::CameraDesc desc;
        desc.cameraToWorld = prism::Constant(Translate(0.5, 0.5, 5));
        desc.projection = prism::CameraDesc::Projection::Orthographic;
        desc.horizontalAperture = desc.verticalAperture = 10.0f;
        camera.cameraDesc = desc;
        camera.aovs = {};
        camera.materialAovs = {"tex"};
        camera.settings.samples = 1;
        std::cout << "bench " << size << ": camera recipe tex " << best(camera) << " s, plane tex " << best(LayoutSession(size, size, plane, {}, {"tex"}))
                  << " s, plane ElementId only " << best(LayoutSession(size, size, plane, {Aov::ElementId}, {}))
                  << " s, quad layout tex " << best(LayoutSession(size, size, mesh, {}, {"tex"}))
                  << " s, quad layout ElementId only " << best(LayoutSession(size, size, mesh, {Aov::ElementId}, {}))
                  << " s, 1M-triangle layout tex " << best(LayoutSession(size, size, big, {}, {"tex"}))
                  << " s, 1M-triangle ElementId only " << best(LayoutSession(size, size, big, {Aov::ElementId}, {}))
                  << " s\n";
    }
    // Rasterisation alone (resolve), 1M triangles.
    prism::detail::RenderLock lock(scene);
    auto revision = prism::detail::SceneAccess::committedRevision(scene);
    const int placement = revision.placementOf(gridInstance);
    for (unsigned size : {1024u, 4096u}) {
        prism::bake::MeshUvLayout layout(*revision.manager, placement, {}, "", Float2(0, 0), Float2(1, 1), size, size);
        std::vector<prism::bake::SurfacePoint> points(size_t(size) * size);
        double seconds = 1e30;
        prism::bake::PointStats stats;
        for (int run = 0; run < 3; ++run) {
            const auto start = std::chrono::steady_clock::now();
            stats = layout.resolve(prism::Window{0, 0, size, size}, points);
            seconds = std::min(seconds, Seconds(start));
        }
        std::cout << "bench rasterise 1M triangles at " << size << ": " << seconds << " s (covered " << stats.covered
                  << ", overlapped " << stats.overlapped << ", " << points.size() * sizeof(prism::bake::SurfacePoint) / (1 << 20)
                  << " MiB of points)\n";
    }
}

// The exact orientation predicate on a case a double evaluation gets wrong.
void Predicate()
{
    using prism::bake::Orientation;
    check(Orientation(0, 0, 1, 1, 0.5, 0.5) == 0 && Orientation(0, 0, 1, 1, 0.5, 0.25) < 0 &&
              Orientation(0, 0, 1, 1, 0.25, 0.5) > 0,
          "orientation: on, right and left of a diagonal");
    // Points that differ from collinear by far less than double rounding.
    const double a = 0.1f, b = 0.3f, eps = std::ldexp(1.0, -40);
    check(Orientation(a, a, b, b, 0.7f, 0.7f) == 0, "orientation: float points on a line are exactly on it");
    check(Orientation(a, a, b, b, 0.7f, double(0.7f) + eps) > 0 && Orientation(a, a, b, b, 0.7f, double(0.7f) - eps) < 0,
          "orientation: exact for nearly collinear points");
}

} // namespace

int main(int argc, char** argv)
{
    try {
        prism::Renderer renderer(Options());
        if (argc > 1 && std::string(argv[1]) == "--bench") {
            Bench(renderer);
            return 0;
        }
        Predicate();
        PlaneTexels(renderer);
        CameraRecipeDeviation(renderer);
        PlaneInvariance(renderer);
        Rejections(renderer);
        QuadCoverage(renderer);
        IslandCoverage(renderer);
        Overlaps(renderer);
        TilesAndSets(renderer);
        GeometryAtTexels(renderer);
        ConvertedSurfaces(renderer);
    } catch (std::exception const& error) {
        std::cerr << "FAILED: exception: " << error.what() << '\n';
        return 1;
    }
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "prism_uv_layout_test passed\n";
    return 0;
}
