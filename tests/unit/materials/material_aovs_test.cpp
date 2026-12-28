// Material outputs as AOVs (MaterialDesc::outputs, SessionOptions::materialAovs),
// through the public API on the CPU:
// - exact values at the pixel-centre hit: a texture (one texel per pixel), a
//   constant shader input, an unauthored shader input's default, a colour
//   procedural and a normal map (vector3);
// - misses and materials that do not declare a name are 0; two materials
//   declaring one name fill one AOV;
// - an output that does not resolve is NaN with a Warning diagnostic, and
//   fails a strict commit;
// - Scene::materialOutputs; EXR channel names (<name>.Y for one value);
// - declaring outputs changes neither the colour image nor the render
//   program's class (the class observer sees the same keys), and output
//   programs never reach the class observer;
// - material AOVs do not depend on samples, seed or pixel sampling;
// - the pi rewrite's guard: MaterialX's generator still emits the text.
//   prism_material_aovs_test <tests/hydra/fixtures directory> <output directory>
//   prism_material_aovs_test --bench <fixtures> <size>: host evaluation time
#include <prism/io.h>
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include "color/color_management.h"
#include "material/materialx/material_outputs.h"
#include "material/materialx/mdl_generator.h"
#include "material/mdl/backend_compiler.h"

#include <MaterialXFormat/XmlIo.h>
#include <OpenImageIO/imageio.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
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

// The layout: a 20 x 8 image of 0.25-unit pixels; quad A (columns 1-8) and
// quad B (columns 11-18) span all rows; columns 0, 9, 10 and 19 miss.
constexpr unsigned kWidth = 20, kHeight = 8;

prism::Matrix4d Translate(double x, double y, double z)
{
    prism::Matrix4d m;
    m[3][0] = x;
    m[3][1] = y;
    m[3][2] = z;
    return m;
}

struct Quad {
    std::vector<float> points, uvs;
    std::vector<int32_t> counts{4}, indices{0, 1, 2, 3};
    prism::MeshDesc desc;
    Quad(float x0, float x1, float y0, float y1)
    {
        points = {x0, y0, 0, x1, y0, 0, x1, y1, 0, x0, y1, 0};
        uvs = {0, 0, 1, 0, 1, 1, 0, 1};
        desc.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
        desc.faceVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
        desc.faceVertexIndices = prism::BufferView::Of(indices, 1, prism::DataType::Int32);
        desc.uvs = prism::BufferView::Of(uvs, 2, prism::DataType::Float32);
        desc.uvsInterpolation = prism::Interpolation::Vertex;
    }
};

// The 8 x 8 texture of the pixel-centre fixture, found through the
// materials' search path (MDL takes no absolute Windows paths).
std::string g_fixtures;
const std::string kTexture = "pixel_centers_texels.ppm";

std::string DocumentA()
{
    return R"(<?xml version="1.0"?>
<materialx version="1.39" colorspace="lin_rec709">
  <nodegraph name="NG">
    <image name="img" type="color3"><input name="file" type="filename" value=")" + kTexture + R"(" colorspace="raw" /></image>
    <output name="out_base" type="color3" nodename="img" />
    <ramplr name="ramp" type="color3">
      <input name="valuel" type="color3" value="0, 0, 0" />
      <input name="valuer" type="color3" value="1, 0.5, 0.25" />
    </ramplr>
    <multiply name="mul" type="color3">
      <input name="in1" type="color3" nodename="ramp" />
      <input name="in2" type="color3" value="0.5, 0.5, 0.5" />
    </multiply>
    <output name="out_proc" type="color3" nodename="mul" />
    <normalmap name="nm" type="vector3"><input name="in" type="vector3" value="1.0, 0.5, 1.0" /></normalmap>
    <output name="out_n" type="vector3" nodename="nm" />
    <texcoord name="tc" type="vector2" />
    <output name="out_uv" type="vector2" nodename="tc" />
  </nodegraph>
  <standard_surface name="surface" type="surfaceshader">
    <input name="base_color" type="color3" nodegraph="NG" output="out_base" />
    <input name="specular_roughness" type="float" value="0.3" />
  </standard_surface>
  <surfacematerial name="mat" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="surface" />
  </surfacematerial>
</materialx>)";
}

const char* kDocumentB = R"(<?xml version="1.0"?>
<materialx version="1.39" colorspace="lin_rec709">
  <standard_surface name="surface" type="surfaceshader">
    <input name="base_color" type="color3" value="0.1, 0.2, 0.4" />
    <input name="specular_roughness" type="float" value="0.7" />
  </standard_surface>
  <surfacematerial name="mat" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="surface" />
  </surfacematerial>
</materialx>)";

prism::MaterialDesc Material(std::string const& name, std::string document,
                             std::vector<prism::MaterialOutputDesc> outputs)
{
    prism::MaterialDesc desc;
    desc.kind = prism::MaterialDesc::Kind::MaterialXString;
    desc.name = name;
    desc.document = std::move(document);
    desc.searchPath = g_fixtures;
    desc.outputs = std::move(outputs);
    return desc;
}

std::vector<prism::MaterialOutputDesc> OutputsA()
{
    return {{"base_color", ""},           {"rough", "specular_roughness"}, {"coat", ""},
            {"proc", "NG/out_proc"},      {"nmap", "NG/out_n"},            {"half", "NG/mul/in2"},
            {"uv", "NG/out_uv"}};
}
std::vector<prism::MaterialOutputDesc> OutputsB() { return {{"base_color", ""}, {"rough", "specular_roughness"}}; }

prism::RendererOptions Options()
{
    prism::RendererOptions result = prism::RendererOptions::FromEnvironment();
    result.color = {};
    result.color.workingSpace = "lin_rec709";
    return result;
}

struct Fixture {
    prism::Scene scene;
    prism::MaterialId a, b;
    Quad quadA{-2.25f, -0.25f, -1.0f, 1.0f}, quadB{0.25f, 2.25f, -1.0f, 1.0f};
    Fixture(prism::Renderer const& renderer, bool declare, bool strict = false,
            std::vector<prism::MaterialOutputDesc> extraA = {})
        : scene(renderer.createScene([&] {
              prism::SceneOptions o;
              o.strict = strict;
              return o;
          }()))
    {
        auto outputsA = declare ? OutputsA() : std::vector<prism::MaterialOutputDesc>{};
        outputsA.insert(outputsA.end(), extraA.begin(), extraA.end());
        a = scene.addMaterial(Material("A", DocumentA(), outputsA));
        b = scene.addMaterial(Material("B", kDocumentB, declare ? OutputsB() : std::vector<prism::MaterialOutputDesc>{}));
        for (auto [quad, material] : {std::pair{&quadA, a}, std::pair{&quadB, b}}) {
            prism::InstanceDesc instance;
            instance.prototype = scene.addMesh(quad->desc);
            instance.materials = {material};
            scene.addInstance(instance);
        }
        prism::EnvironmentDesc environment;
        environment.kind = prism::EnvironmentDesc::Kind::Constant;
        scene.addEnvironment(environment);
    }
};

prism::SessionOptions SessionFor(std::vector<prism::Aov> aovs, std::vector<std::string> materialAovs, int samples = 1,
                                 uint32_t seed = 0, prism::PixelSampling sampling = prism::PixelSampling::Random)
{
    prism::SessionOptions options;
    options.device = prism::DevicePreference::Cpu;
    options.allowFallback = false;
    options.width = kWidth;
    options.height = kHeight;
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(Translate(0, 0, 5));
    camera.projection = prism::CameraDesc::Projection::Orthographic;
    camera.horizontalAperture = 50.0f;  // 5 units: 20 pixels of 0.25
    camera.verticalAperture = 20.0f;
    options.cameraDesc = camera;
    options.aovs = std::move(aovs);
    options.materialAovs = std::move(materialAovs);
    options.settings.samples = samples;
    options.settings.adaptiveThreshold = 0.0f;
    options.settings.seed = seed;
    options.settings.pixelSampling = sampling;
    return options;
}

// The 8 x 8 texels of the P3 fixture, top row first, as bytes.
std::vector<int> Texels(std::string const& path)
{
    std::ifstream in(path);
    std::string magic;
    int w = 0, h = 0, max = 0;
    in >> magic >> w >> h >> max;
    std::vector<int> values(size_t(w) * h * 3);
    for (int& v : values) in >> v;
    return values;
}

std::string Text(float const* v, unsigned n)
{
    std::ostringstream out;
    out.precision(9);
    out << '(';
    for (unsigned c = 0; c < n; ++c) out << (c ? ", " : "") << v[c];
    return out.str() + ')';
}

bool Same(float a, float b) { return a == b || (std::isnan(a) && std::isnan(b)); }

// Exact values against the documents, per pixel.
void Values(prism::Renderer const& renderer)
{
    Fixture f(renderer, true);
    f.scene.commit();
    for (auto const& d : f.scene.diagnostics())
        check(d.level == prism::DiagnosticLevel::Info, "unexpected diagnostic: " + d.message);
    prism::Session session = renderer.createSession(
        f.scene, SessionFor({}, {"base_color", "rough", "coat", "proc", "nmap", "half", "uv"}));
    const prism::RenderResult result = session.render();
    check(!result.traced, "material AOVs alone do not trace");
    const std::vector<int> texels = Texels(g_fixtures + "/" + kTexture);
    auto at = [&](char const* name, unsigned x, unsigned y) {
        prism::Image const& image = result.materialAov(name);
        return image.floats() + (size_t(y) * image.width() + x) * image.channels();
    };
    int inexactTexels = 0;
    float maxTexelError = 0.0f, maxUvError = 0.0f;
    for (unsigned y = 0; y < kHeight; ++y) {
        for (unsigned x = 0; x < kWidth; ++x) {
            const bool inA = x >= 1 && x <= 8, inB = x >= 11 && x <= 18;
            const std::string where = " at (" + std::to_string(x) + ", " + std::to_string(y) + ")";
            float expectedBase[3] = {0, 0, 0}, expectedRough = 0, expectedCoat = 0, expectedHalf[3] = {0, 0, 0};
            float expectedProc[3] = {0, 0, 0}, expectedN[3] = {0, 0, 0};
            if (inA) {
                const unsigned i = x - 1;
                for (int c = 0; c < 3; ++c) expectedBase[c] = float(texels[(size_t(y) * 8 + i) * 3 + c]) / 255.0f;
                expectedRough = 0.3f;
                const float u = (float(i) + 0.5f) / 8.0f;
                expectedProc[0] = 0.5f * u;
                expectedProc[1] = 0.25f * u;
                expectedProc[2] = 0.125f * u;
                expectedN[0] = expectedN[2] = 0.70710677f;
                expectedHalf[0] = expectedHalf[1] = expectedHalf[2] = 0.5f;
            } else if (inB) {
                expectedBase[0] = 0.1f;
                expectedBase[1] = 0.2f;
                expectedBase[2] = 0.4f;
                expectedRough = 0.7f;
            }
            float const* base = at("base_color", x, y);
            bool exact = true;
            for (int c = 0; c < 3; ++c) exact = exact && base[c] == expectedBase[c];
            if (inA) {
                // The hit's uv comes from the ray's barycentrics, a few ulps off
                // the texel centre, and bilinear filtering passes that on.
                float const* uv = at("uv", x, y);
                const float u = (float(x - 1) + 0.5f) / 8.0f, v = 1.0f - (float(y) + 0.5f) / 8.0f;
                maxUvError = std::max({maxUvError, std::abs(uv[0] - u), std::abs(uv[1] - v)});
                for (int c = 0; c < 3; ++c) maxTexelError = std::max(maxTexelError, std::abs(base[c] - expectedBase[c]));
                if (!exact) ++inexactTexels;
            } else {
                check(exact, "base_color" + where + ": " + Text(base, 3) + " expected " + Text(expectedBase, 3));
                check(at("uv", x, y)[0] == 0.0f && at("uv", x, y)[1] == 0.0f, "uv" + where + " is 0");
            }
            check(*at("rough", x, y) == expectedRough, "rough" + where + ": " + Text(at("rough", x, y), 1));
            check(*at("coat", x, y) == expectedCoat, "coat" + where);
            float const* half = at("half", x, y);
            check(half[0] == expectedHalf[0] && half[1] == expectedHalf[1] && half[2] == expectedHalf[2],
                  "half" + where + ": " + Text(half, 3));
            float const* proc = at("proc", x, y);
            float const* n = at("nmap", x, y);
            for (int c = 0; c < 3; ++c) {
                check(std::abs(proc[c] - expectedProc[c]) <= 1e-6f,
                      "proc" + where + ": " + Text(proc, 3) + " expected " + Text(expectedProc, 3));
                check(std::abs(n[c] - expectedN[c]) <= 1e-5f,
                      "nmap" + where + ": " + Text(n, 3) + " expected " + Text(expectedN, 3));
            }
        }
    }
    std::cout << "texels: " << inexactTexels << " of 64 not bit exact; largest error " << maxTexelError
              << "; largest uv error " << maxUvError << '\n';
    check(maxUvError <= 1e-6f, "the hit's uv is the texel centre to 1e-6");
    check(maxTexelError <= 2e-6f, "texture values are the texels to 2e-6");
    check(result.materialAov("uv").channels() == 2 && result.materialAovTypes.at("uv") == "vector2", "uv is a vector2");
    check(result.materialAov("rough").channels() == 1 && result.materialAov("base_color").channels() == 3 &&
              result.materialAov("proc").channels() == 3 && result.materialAov("nmap").channels() == 3,
          "channel counts");
    check(result.materialAovTypes.at("base_color") == "color3" && result.materialAovTypes.at("rough") == "float" &&
              result.materialAovTypes.at("nmap") == "vector3",
          "material AOV types");

    // Introspection.
    auto infos = f.scene.materialOutputs(f.a);
    check(infos.size() == OutputsA().size(), "A declares six outputs");
    if (infos.size() == OutputsA().size()) {
        check(infos[0].name == "base_color" && infos[0].source == "base_color" && infos[0].type == "color3" &&
                  infos[0].channels == 3 && infos[0].valid && !infos[0].constant,
              "base_color info");
        check(infos[1].type == "float" && infos[1].valid && infos[1].constant &&
                  *infos[1].constant == std::vector<float>{0.3f},
              "rough is the constant 0.3");
        check(infos[2].valid && infos[2].constant && *infos[2].constant == std::vector<float>{0.0f},
              "coat is standard_surface's default 0");
        check(infos[4].type == "vector3" && infos[4].channels == 3 && infos[4].valid, "nmap info");
    }

    // EXR: material layers by name, .Y for one value, data unconverted.
    for (bool multiPart : {false, true}) {
        const std::filesystem::path path =
            std::filesystem::temp_directory_path() / (multiPart ? "prism_material_aovs_parts.exr" : "prism_material_aovs.exr");
        prism::io::WriteOptions write;
        write.multiPart = multiPart;
        std::vector<std::string> warnings;
        prism::io::Write(path.string(), result, renderer, write, &warnings);
        std::set<std::string> channels;
        auto in = OIIO::ImageInput::open(path.string());
        check(bool(in), "the EXR reads back");
        if (!in) continue;
        for (int part = 0; in->seek_subimage(part, 0); ++part)
            for (auto const& name : in->spec().channelnames) channels.insert(name);
        for (char const* name : {"rough.Y", "coat.Y", "base_color.R", "base_color.G", "base_color.B", "nmap.X",
                                 "nmap.Y", "nmap.Z", "proc.R", "uv.X", "uv.Y"})
            check(channels.count(name) == 1, std::string("EXR channel ") + name + (multiPart ? " (multi-part)" : ""));
        if (!multiPart) {
            // rough.Y of pixel (1, 0) is 0.3 as written.
            in->seek_subimage(0, 0);
            const auto& spec = in->spec();
            std::vector<float> pixels(size_t(spec.width) * spec.height * spec.nchannels);
            in->read_image(0, 0, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, pixels.data());
            const auto found = std::find(spec.channelnames.begin(), spec.channelnames.end(), "rough.Y");
            if (found != spec.channelnames.end()) {
                const size_t c = size_t(found - spec.channelnames.begin());
                check(pixels[size_t(1) * spec.nchannels + c] == 0.3f, "the EXR holds rough = 0.3");
            }
        }
        in->close();
        std::filesystem::remove(path);
    }

    // Name rules.
    auto throwsInvalid = [&](prism::SessionOptions const& options, char const* what) {
        try {
            renderer.createSession(f.scene, options).render();
        } catch (prism::Error const& error) {
            check(error.code() == prism::ErrorCode::InvalidArgument, std::string(what) + ": error code");
            return;
        }
        check(false, std::string(what) + ": did not throw");
    };
    throwsInvalid(SessionFor({prism::Aov::Normal}, {"normal"}), "a material AOV named as a requested AOV");
    throwsInvalid(SessionFor({}, {"undeclared"}), "a name no material declares");
    throwsInvalid(SessionFor({}, {"rough", "rough"}), "a name asked for twice");
}

// Two materials with the same output name and different channel counts.
void ChannelConflict(prism::Renderer const& renderer)
{
    prism::Scene scene = renderer.createScene();
    Quad quad(-1, 1, -1, 1);
    prism::InstanceDesc instance;
    instance.prototype = scene.addMesh(quad.desc);
    instance.materials = {scene.addMaterial(Material("A", DocumentA(), {{"x", "specular_roughness"}}))};
    scene.addInstance(instance);
    scene.addMaterial(Material("B", kDocumentB, {{"x", "base_color"}}));
    scene.commit();
    try {
        renderer.createSession(scene, SessionFor({}, {"x"})).render();
        check(false, "different channel counts for one name did not throw");
    } catch (prism::Error const& error) {
        check(error.code() == prism::ErrorCode::InvalidArgument, "different channel counts: error code");
    }
}

// An output that does not resolve: NaN on its material, 0 elsewhere, a
// Warning; strict commits fail.
void Failing(prism::Renderer const& renderer)
{
    {
        Fixture f(renderer, true, false, {{"bad", "no_such_input"}, {"bsdf", "NG/nm"}});
        f.scene.commit();
        bool warned = false;
        for (auto const& d : f.scene.diagnostics())
            if (d.level == prism::DiagnosticLevel::Warning && d.message.find("'bad'") != std::string::npos &&
                d.message.find("A") != std::string::npos)
                warned = true;
        check(warned, "a Warning names the material and the failing output");
        check(f.scene.revision() == 1, "a failing output does not fail the commit");
        auto infos = f.scene.materialOutputs(f.a);
        check(infos.size() == OutputsA().size() + 2 && !infos[OutputsA().size()].valid &&
                  infos[OutputsA().size()].name == "bad",
              "the failing output is not valid");
        prism::Session session = renderer.createSession(f.scene, SessionFor({prism::Aov::Color}, {"bad", "rough"}));
        const prism::RenderResult result = session.render();
        prism::Image const& bad = result.materialAov("bad");
        for (unsigned x = 0; x < kWidth; ++x) {
            const float v = bad.floats()[x];
            const bool inA = x >= 1 && x <= 8;
            check(inA ? std::isnan(v) : v == 0.0f, "bad at column " + std::to_string(x) + ": " + Text(&v, 1));
        }
        check(result.materialAov("rough").floats()[1] == 0.3f, "the material's other outputs still evaluate");
    }
    Fixture strict(renderer, true, true, {{"bad", "no_such_input"}});
    try {
        strict.scene.commit();
        check(false, "a strict commit with a failing output did not throw");
    } catch (prism::Error const& error) {
        check(error.code() == prism::ErrorCode::InvalidArgument &&
                  std::string(error.what()).find("bad") != std::string::npos,
              std::string("strict: the error names the output: ") + error.what());
    }
    bool error = false;
    for (auto const& d : strict.scene.diagnostics())
        if (d.level == prism::DiagnosticLevel::Error && d.message.find("'bad'") != std::string::npos) error = true;
    check(error, "strict: an Error diagnostic names the output");
}

// Declared outputs change neither the colour nor the render programs; no
// output program reaches the class observer.
void Independence(prism::Renderer const& renderer)
{
    std::mutex mutex;
    std::vector<std::string> keys;
    mdl::SetClassObserver([&](mdl::Context const&, std::string const& key, mi::neuraylib::ITransaction*,
                              mi::neuraylib::ICompiled_material const*, prism::material::ProgramEvents*) {
        std::lock_guard lock(mutex);
        keys.push_back(key);
    });
    auto colour = [&](bool declare, std::vector<std::string>& seen) {
        Fixture f(renderer, declare);
        keys.clear();
        f.scene.commit();
        seen = keys;
        prism::Session session = renderer.createSession(f.scene, SessionFor({prism::Aov::Color}, {}, 4, 3));
        prism::Image image = session.render().aov(prism::Aov::Color);
        return std::vector<float>(image.floats(), image.floats() + image.valueCount());
    };
    std::vector<std::string> without, with;
    const std::vector<float> a = colour(false, without);
    const std::vector<float> b = colour(true, with);
    mdl::SetClassObserver(nullptr);
    check(a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0,
          "the colour is bit-identical with and without declared outputs");
    std::sort(without.begin(), without.end());
    std::sort(with.begin(), with.end());
    check(!without.empty() && without == with,
          "the class observer sees the same render classes with outputs (" + std::to_string(without.size()) + " vs " +
              std::to_string(with.size()) + ")");
}

// Material AOVs do not depend on samples, seeds or pixel sampling.
void Determinism(prism::Renderer const& renderer)
{
    Fixture f(renderer, true);
    f.scene.commit();
    auto render = [&](int samples, uint32_t seed, prism::PixelSampling sampling) {
        prism::Session session = renderer.createSession(
            f.scene, SessionFor({prism::Aov::Color}, {"base_color", "proc", "nmap"}, samples, seed, sampling));
        return session.render();
    };
    const prism::RenderResult reference = render(1, 0, prism::PixelSampling::Random);
    for (auto const& other : {render(8, 0, prism::PixelSampling::Random), render(1, 5, prism::PixelSampling::Random),
                              render(4, 2, prism::PixelSampling::Center)})
        for (auto const& [name, image] : reference.materialAovs) {
            prism::Image const& o = other.materialAov(name);
            check(std::memcmp(image.floats(), o.floats(), image.valueCount() * sizeof(float)) == 0,
                  "material AOV " + name + " is independent of samples, seed and pixel sampling");
        }
}

// The pi rewrite's guard: if a MaterialX version changes the wrapper text,
// this fails here rather than every output silently reading pi times its value.
void PiGuard()
{
    const char* libraries = std::getenv("PRISM_MATERIALX_LIBRARY_PATH");
    auto generator = MDLGenerator::shared(libraries);
    prism::ColorOptions colorOptions;
    colorOptions.workingSpace = "lin_rec709";
    auto color = prism::color::ColorManagement::Create(colorOptions, false);
    MaterialX::DocumentPtr doc = MaterialX::createDocument();
    MaterialX::readFromXmlString(doc, R"(<?xml version="1.0"?>
<materialx version="1.39">
  <constant name="c" type="float"><input name="value" type="float" value="0.25" /></constant>
  <output name="probe_out" type="float" nodename="c" />
</materialx>)");
    doc->setDataLibrary(generator->get_stdlib());
    GeneratedMDL gen = generator->generate(doc->getOutput("probe_out"), *color);
    check(gen.success, "an output element generates: " + gen.error_message);
    std::string source = gen.mdl_source;
    check(prism::materialx::UnscaleOutputIntensity(source),
          std::string("MaterialX ") + MaterialX::getVersionString() +
              " still wraps outputs as 'intensity : finalOutput__ * math::PI,' (material_outputs.h)");
    check(source.find("math::PI") == std::string::npos && source.find("intensity : finalOutput__,") != std::string::npos,
          "the rewrite leaves the value unscaled");
    std::string twice = "intensity : finalOutput__ * math::PI, intensity : finalOutput__ * math::PI,";
    check(!prism::materialx::UnscaleOutputIntensity(twice), "an ambiguous source is not rewritten");
    std::string none = "intensity : finalOutput__,";
    check(!prism::materialx::UnscaleOutputIntensity(none), "a source without the text is not rewritten");
}

size_t WorkingSet()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters);
    return counters.PeakWorkingSetSize;
#else
    // ru_maxrss is in bytes on macOS and in kilobytes on Linux.
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
    return size_t(usage.ru_maxrss);
#else
    return size_t(usage.ru_maxrss) * 1024;
#endif
#endif
}

// Host evaluation time of one textured colour output at size x size, against
// the same render with only the geometric pass (primId).
int Bench(prism::Renderer const& renderer, unsigned size)
{
    prism::Scene scene = renderer.createScene();
    Quad quad(-1, 1, -1, 1);
    prism::InstanceDesc instance;
    instance.prototype = scene.addMesh(quad.desc);
    instance.materials = {scene.addMaterial(Material("A", DocumentA(), {{"base_color", ""}}))};
    scene.addInstance(instance);
    const auto commitStart = std::chrono::steady_clock::now();
    scene.commit();
    const double commitSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - commitStart).count();
    auto options = [&](std::vector<std::string> material) {
        prism::SessionOptions o = SessionFor({prism::Aov::PrimId}, std::move(material));
        o.width = o.height = size;
        o.cameraDesc->horizontalAperture = o.cameraDesc->verticalAperture = 20.0f;
        return o;
    };
    double geometric = 1e30, material = 1e30;
    size_t before = WorkingSet(), after = 0;
    for (int round = 0; round < 3; ++round) {
        for (bool withMaterial : {false, true}) {
            prism::Session session = renderer.createSession(scene, options(withMaterial ? std::vector<std::string>{"base_color"}
                                                                                        : std::vector<std::string>{}));
            const auto start = std::chrono::steady_clock::now();
            prism::RenderResult result = session.render();
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            (withMaterial ? material : geometric) = std::min(withMaterial ? material : geometric, s);
            if (withMaterial) after = std::max(after, WorkingSet());
        }
    }
    std::cout << "bench " << size << "x" << size << ": commit " << commitSeconds << " s; geometric pass "
              << geometric << " s; with base_color " << material << " s; material evaluation "
              << (material - geometric) << " s; peak working set " << before / (1024 * 1024) << " -> "
              << after / (1024 * 1024) << " MiB (AOV image " << (size_t(size) * size * 3 * 4) / (1024 * 1024)
              << " MiB)\n";
    return 0;
}

// GPU check (not in CTest; run under the GPU rule): a session on `device`
// asking only for material AOVs matches a CPU session bit for bit, and its
// colour is bit-identical with and without declared outputs.
int DeviceParity(prism::Renderer const& renderer, std::string const& device)
{
    const prism::DevicePreference preference =
        device == "metal" ? prism::DevicePreference::Metal : prism::DevicePreference::Vulkan;
    Fixture f(renderer, true);
    f.scene.commit();
    const std::vector<std::string> names{"base_color", "rough", "coat", "proc", "nmap", "half", "uv"};
    prism::SessionOptions cpu = SessionFor({}, names);
    prism::SessionOptions gpu = cpu;
    gpu.device = preference;
    const prism::RenderResult a = renderer.createSession(f.scene, cpu).render();
    prism::Session gpuSession = renderer.createSession(f.scene, gpu);
    std::cout << "device: " << gpuSession.device().name << '\n';
    const prism::RenderResult b = gpuSession.render();
    for (auto const& name : names) {
        prism::Image const& x = a.materialAov(name);
        prism::Image const& y = b.materialAov(name);
        check(x.valueCount() == y.valueCount() &&
                  std::memcmp(x.floats(), y.floats(), x.valueCount() * sizeof(float)) == 0,
              "material AOV " + name + ": " + device + " matches the CPU");
    }
    auto colour = [&](bool declare) {
        Fixture g(renderer, declare);
        g.scene.commit();
        prism::SessionOptions options = SessionFor({prism::Aov::Color}, {}, 16, 3);
        options.device = preference;
        prism::Image image = renderer.createSession(g.scene, options).render().aov(prism::Aov::Color);
        return std::vector<float>(image.floats(), image.floats() + image.valueCount());
    };
    const std::vector<float> without = colour(false), with = colour(true);
    check(std::memcmp(without.data(), with.data(), without.size() * sizeof(float)) == 0,
          device + " colour is bit-identical with and without declared outputs");
    std::cout << (failures ? "device parity: FAILED\n" : "device parity: all checks passed\n");
    return failures ? 1 : 0;
}

// GPU check (not in CTest; run under the GPU rule, with PRISM_GPU_VERBOSE=1 and a
// cold PRISM_CACHE_DIR): one session on `device` that asks ONLY for material AOVs,
// bracketed by markers on stderr, then (as a control, so that the log shows what
// compile lines look like) a colour render on the same device. The GPU lines
// between "AOV-ONLY BEGIN" and "AOV-ONLY END" are the evidence that the
// material-AOV-only session compiles no GPU program.
int DeviceAovOnly(prism::Renderer const& renderer, std::string const& device)
{
    const prism::DevicePreference preference =
        device == "metal" ? prism::DevicePreference::Metal : prism::DevicePreference::Vulkan;
    Fixture f(renderer, true);
    f.scene.commit();
    prism::SessionOptions options = SessionFor({}, {"base_color", "rough", "uv"});
    options.device = preference;
    prism::Session session = renderer.createSession(f.scene, options);
    std::cout << "device: " << session.device().name << '\n';
    std::cerr << "=== AOV-ONLY BEGIN ===" << std::endl;
    const prism::RenderResult result = session.render();
    std::cerr << "=== AOV-ONLY END ===" << std::endl;
    for (auto const& name : {"base_color", "rough", "uv"})
        check(result.materialAov(name).valueCount() > 0, std::string("material AOV ") + name + " has values");
    Fixture g(renderer, false);
    g.scene.commit();
    prism::SessionOptions colour = SessionFor({prism::Aov::Color}, {}, 16, 3);
    colour.device = preference;
    std::cerr << "=== COLOUR CONTROL BEGIN ===" << std::endl;
    (void)renderer.createSession(g.scene, colour).render();
    std::cerr << "=== COLOUR CONTROL END ===" << std::endl;
    std::cout << (failures ? "device AOV-only: FAILED\n" : "device AOV-only: all checks passed\n");
    return failures ? 1 : 0;
}

} // namespace

int main(int argc, char** argv)
{
    const bool bench = argc >= 4 && std::strcmp(argv[1], "--bench") == 0;
    const bool parity = argc >= 4 && std::strcmp(argv[1], "--device-parity") == 0;
    const bool aovOnly = argc >= 4 && std::strcmp(argv[1], "--device-aov-only") == 0;
    if (argc < 2) {
        std::cerr << "usage: prism_material_aovs_test <tests/hydra/fixtures> | --bench <fixtures> <size>\n";
        return 2;
    }
    g_fixtures = std::filesystem::absolute(argv[bench || parity || aovOnly ? 2 : 1]).string();
    try {
        const prism::RendererOptions rendererOptions = Options();
        if (rendererOptions.materials.materialxLibraries.empty()) {
            std::cout << "material AOV checks skipped (no PRISM_MATERIALX_LIBRARY_PATH)\n";
            return 77;
        }
        const prism::Renderer renderer(rendererOptions);
        if (bench) return Bench(renderer, unsigned(std::atoi(argv[3])));
        if (parity) return DeviceParity(renderer, argv[3]);
        if (aovOnly) return DeviceAovOnly(renderer, argv[3]);
        PiGuard();
        Values(renderer);
        ChannelConflict(renderer);
        Failing(renderer);
        Independence(renderer);
        Determinism(renderer);
    } catch (std::exception const& error) {
        std::cerr << "FAILED with an exception: " << error.what() << '\n';
        return 1;
    }
    if (failures) return 1;
    std::cout << "material AOVs: all checks passed\n";
    return 0;
}
