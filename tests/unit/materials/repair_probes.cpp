// Stale-repair probes: for each DocumentLoader repair that works around an
// upstream MaterialX, MDL library or libbsdf behaviour, a probe material is
// compiled through the full MaterialX -> MDL -> native pipeline without that
// repair (every other repair on, as a render has them), and the probe
// asserts the upstream behaviour is still there. When an upstream fix lands
// (a dependency update), the probe fails and names the repair that may have
// become obsolete. The probes check upstream behaviour only; the repairs'
// own results are covered by their tests.
//
//   prism_repair_probe_test <repair> <fixture directory>   one probe
//   prism_repair_probe_test --coverage <repair>...         the probes registered
//                                                           in CTest cover the registry
//   prism_repair_probe_test --list                          the probed repairs
//   prism_repair_probe_test --library-pin <digest>          the MaterialX libraries
//                                                           are the pinned ones
#include "material/mdl/context.h"
#include "material/mdl/mdl_material.h"
#include "material/volume_shader.h"
#include "material/materialx/generated_cache.h"
#include "material/materialx/mdl_generator.h"
#include "material/materialx/repairs/registry.h"
#include "renderer/renderer_options.h"

#include <MaterialXCore/Util.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

void require(bool condition, std::string const& message)
{
    if (!condition) throw std::runtime_error(message);
}

// Repairs without a probe: none. The repairs that normalise authored
// documents (names, types, a fallback for a missing definition, a renderer
// clamp, the unit a specification gives lengths in) are probed by what their
// documents do without them; the two a generator probe gates at run time
// (MDLGenerator::dropsLayerBaseUnderMix, reflectsAtUnitIor) by a compile.
const std::set<std::string> kUnprobed = {};

std::string Input(std::string const& name, std::string const& type, std::string const& value)
{
    return "    <input name=\"" + name + "\" type=\"" + type + "\" value=\"" + value + "\" />\n";
}

std::string Shader(std::string const& node, std::string const& inputs)
{
    return "  <" + node + " name=\"Surface\" type=\"surfaceshader\">\n" + inputs + "  </" + node + ">\n";
}

// A surface emitting the colour3 output of node `pattern`.
std::string Emitting(std::string const& pattern)
{
    return "  <uniform_edf name=\"Edf\" type=\"EDF\">\n"
           "    <input name=\"color\" type=\"color3\" nodename=\"" + pattern + "\" />\n"
           "  </uniform_edf>\n"
           "  <surface name=\"Surface\" type=\"surfaceshader\">\n"
           "    <input name=\"edf\" type=\"EDF\" nodename=\"Edf\" />\n"
           "  </surface>\n";
}

// A surface of BSDF node `bsdf`.
std::string Scattering(std::string const& bsdf)
{
    return "  <surface name=\"Surface\" type=\"surfaceshader\">\n"
           "    <input name=\"bsdf\" type=\"BSDF\" nodename=\"" + bsdf + "\" />\n"
           "  </surface>\n";
}

std::string Document(std::string const& body)
{
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n" + body +
           "  <surfacematerial name=\"PrismMaterial\" type=\"material\">\n"
           "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
           "  </surfacematerial>\n</materialx>\n";
}

// A hit on the plane z = 0 (normal +z) along d; d.z > 0 hits the back face.
RayHit Hit(Float3 d)
{
    d = d.normalize();
    RTCRayHit raw{};
    raw.ray.org_x = -d.x(); raw.ray.org_y = -d.y(); raw.ray.org_z = -d.z();
    raw.ray.dir_x = d.x(); raw.ray.dir_y = d.y(); raw.ray.dir_z = d.z();
    raw.ray.tfar = 1.0f;
    raw.hit.Ng_x = 0.0f; raw.hit.Ng_y = 0.0f; raw.hit.Ng_z = 1.0f;
    raw.hit.geomID = 0; raw.hit.primID = 0; raw.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
    RayHit hit(raw, nullptr, RTC_GEOMETRY_TYPE_USER);
    hit.n_s = hit.n;
    hit.tangent = Float3(1.0f, 0.0f, 0.0f);
    hit.u = hit.v = 0.5f;
    return hit;
}

// From outside (front face) or inside, at `degrees` from the normal.
RayHit HitAt(double degrees, bool inside = false)
{
    const double theta = degrees * 3.14159265358979 / 180.0;
    return Hit(Float3(float(std::sin(theta)), 0.0f, float(inside ? std::cos(theta) : -std::cos(theta))));
}

struct Albedo {
    std::array<double, 3> r{}, t{};
    double scattered = 0.0; // the share of samples that scatter (not absorbed)
    double mirror = 0.0;    // the share reflected into the mirror direction
    double total() const { return (r[0] + r[1] + r[2] + t[0] + t[1] + t[2]) / 3.0; }
};

Albedo Measure(MDLMaterial& material, RayHit const& hit, int count = 40000)
{
    Albedo a;
    std::mt19937 generator(11);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    Material::PreparedShadingContext context;
    require(material.prepare(hit, context), "prepare failed");
    context.hasXi = true;
    unsigned seed = 11;
    const Float3 d = hit.d.normalize(), mirror = d - hit.n_g * (2.0f * dot(d, hit.n_g));
    for (int i = 0; i < count; ++i) {
        for (float& x : context.xi) x = uniform(generator);
        const BRDFSample b = material.samplePrepared(hit, seed, context);
        if (!b.scattered || b.null_event) continue;
        const bool reflected = (dot(b.wi, hit.n_g) >= 0.0f) == (dot(d, hit.n_g) < 0.0f);
        const bool carries = b.color.x() + b.color.y() + b.color.z() > 0.0f;
        for (int c = 0; c < 3; ++c) (reflected ? a.r : a.t)[c] += b.color[c];
        if (carries) a.scattered += 1.0;
        if (carries && reflected && dot(b.wi.normalize(), mirror) > 0.99999f) a.mirror += 1.0;
    }
    for (int c = 0; c < 3; ++c) {
        a.r[c] /= count;
        a.t[c] /= count;
    }
    a.scattered /= count;
    a.mirror /= count;
    return a;
}

std::string Format(std::array<double, 3> const& v)
{
    char text[96];
    std::snprintf(text, sizeof(text), "(%.4f, %.4f, %.4f)", v[0], v[1], v[2]);
    return text;
}

double Largest(std::array<double, 3> const& a, std::array<double, 3> const& b)
{
    double d = 0.0;
    for (int c = 0; c < 3; ++c) d = std::max(d, std::abs(a[c] - b[c]));
    return d;
}

class Harness
{
public:
    Harness(std::filesystem::path fixtures)
        : m_fixtures(std::move(fixtures)),
          m_dir(std::filesystem::temp_directory_path() / ("prism-repair-probe-" + std::to_string(Pid())))
    {
        require(m_context.is_valid(), "MDL context initialization failed");
        std::filesystem::create_directories(m_dir);
    }
    ~Harness()
    {
        std::error_code ec;
        std::filesystem::remove_all(m_dir, ec);
    }

    // `body` compiled with every repair but `repair` ("" for all of them;
    // `also` lists more repairs to leave out).
    std::unique_ptr<MDLMaterial> Compile(std::string const& body, std::string const& repair,
                                         std::vector<std::string> const& also = {})
    {
        const prism::MaterialSettings settings = Settings(repair, also);
        const std::filesystem::path path = Write(Document(body));
        const char* libraries = std::getenv("PRISM_MATERIALX_LIBRARY_PATH");
        const char* mdlPath = std::getenv("PRISM_MATERIALX_MDL");
        return std::make_unique<MDLMaterial>(path.string(), m_context, libraries, mdlPath, settings);
    }

    // A volume material over the VDF node "Vdf" of `body`, compiled as Compile does.
    std::shared_ptr<const prism::material::VolumeShader> Volume(std::string const& body, std::string const& repair)
    {
        const std::filesystem::path path =
            Write("<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n" + body +
                  "  <volume name=\"V\" type=\"volumeshader\">\n"
                  "    <input name=\"vdf\" type=\"VDF\" nodename=\"Vdf\" />\n  </volume>\n"
                  "  <volumematerial name=\"PrismMaterial\" type=\"material\">\n"
                  "    <input name=\"volumeshader\" type=\"volumeshader\" nodename=\"V\" />\n"
                  "  </volumematerial>\n</materialx>\n");
        return prism::material::VolumeShader::Compile(path.string(), "", m_context,
                                                      std::getenv("PRISM_MATERIALX_LIBRARY_PATH"),
                                                      std::getenv("PRISM_MATERIALX_MDL"), Settings(repair, {}), "probe");
    }

    prism::MaterialSettings Settings(std::string const& repair, std::vector<std::string> const& also) const
    {
        // In ACEScg: several upstream behaviours the probes check show only where
        // the documents' colour spaces convert into another working space (with
        // the default, linear Rec.709, they do not show).
        prism::ColorOptions color;
        color.workingSpace = "ACEScg";
        prism::MaterialSettings settings{prism::color::ColorManagement::Create(color),
                                         prism::RendererOptions::FromEnvironment().CacheRoot()};
        std::string spec = "all";
        if (!repair.empty()) spec += ",-" + repair;
        for (auto const& other : also) spec += ",-" + other;
        settings.materialxRepairs = MaterialXRepairs::Parse(spec).spec();
        settings.generationCache = false;
        settings.mediaUnits = mediaUnits;
        return settings;
    }

    std::filesystem::path Write(std::string const& document)
    {
        const auto path = m_dir / ("probe_" + std::to_string(m_serial++) + ".mtlx");
        std::ofstream out(path);
        out << document;
        return path;
    }

    // How the compiles read media lengths.
    prism::materials::MediaUnits mediaUnits = prism::materials::kDefaultMediaUnits;

    std::unique_ptr<MDLMaterial> Valid(std::string const& body, std::string const& repair,
                                       std::vector<std::string> const& also = {})
    {
        auto material = Compile(body, repair, also);
        require(material->is_valid(), "the probe material does not compile" +
                                          (repair.empty() ? std::string() : " without " + repair));
        return material;
    }

    // The colour a surface of Emitting() emits toward the normal.
    std::array<double, 3> Emission(MDLMaterial& material)
    {
        const RayHit hit = HitAt(0.0);
        Material::PreparedShadingContext context;
        require(material.prepare(hit, context), "prepare failed");
        const Color3 e = material.emittedRadiance(hit);
        return {e.x(), e.y(), e.z()};
    }

    std::optional<float> Ior(MDLMaterial& material)
    {
        const RayHit hit = HitAt(0.0);
        Material::PreparedShadingContext context;
        require(material.prepare(hit, context), "prepare failed");
        return material.interiorIor(hit, context);
    }

    std::optional<SurfaceMedium> Medium(MDLMaterial& material)
    {
        const RayHit hit = HitAt(0.0);
        Material::PreparedShadingContext context;
        require(material.prepare(hit, context), "prepare failed");
        return material.medium(hit, context);
    }

    // A fixture texture beside the probe documents, by its relative name (MDL
    // rejects absolute Windows paths in resource names).
    std::string Texture(std::string const& name) const
    {
        std::filesystem::copy_file(m_fixtures / name, m_dir / name,
                                   std::filesystem::copy_options::overwrite_existing);
        return name;
    }

private:
    static unsigned long Pid()
    {
#ifdef _WIN32
        return GetCurrentProcessId();
#else
        return static_cast<unsigned long>(std::random_device{}());
#endif
    }

    std::filesystem::path m_fixtures;
    std::filesystem::path m_dir;
    mdl::Context m_context;
    int m_serial = 0;
};

// What a probe found: whether the upstream behaviour is still there, and the
// numbers that say so.
struct Finding {
    bool present = false;
    std::string evidence;
};

// The angles of the energy checks: from outside, and from inside below the
// critical angle of IOR 1.5 (41.8 degrees), where libbsdf's curve layer cuts
// the light leaving the medium by curve(k2) - curve(k1).
constexpr std::array<std::pair<bool, double>, 5> kEnergyAngles = {
    {{false, 0.0}, {false, 60.0}, {true, 0.0}, {true, 35.0}, {true, 40.0}}};

// R + T of a smooth dielectric surface from both sides at a few angles, as
// MaterialX's MDL library and libbsdf give it: the largest departure from 1.
double LargestEnergyLoss(MDLMaterial& material, std::string& evidence)
{
    double largest = 0.0;
    for (auto const& [inside, degrees] : kEnergyAngles) {
        const double total = Measure(material, HitAt(degrees, inside), 20000).total();
        char text[96];
        std::snprintf(text, sizeof(text), " %s %.0f deg R+T %.4f;", inside ? "inside" : "outside", degrees, total);
        evidence += text;
        largest = std::max(largest, std::abs(total - 1.0));
    }
    return largest;
}

using ProbeFunction = std::function<Finding(Harness&)>;

// The linked MaterialX is older than `version` ("1.39.6").
bool MaterialXOlderThan(std::string const& version)
{
    int major = 0, minor = 0, patch = 0;
    std::sscanf(version.c_str(), "%d.%d.%d", &major, &minor, &patch);
    const auto [linkedMajor, linkedMinor, linkedPatch] = MaterialX::getVersionIntegers();
    return std::tuple(linkedMajor, linkedMinor, linkedPatch) < std::tuple(major, minor, patch);
}

struct Probe {
    std::string repair;
    // The upstream behaviour the repair works around.
    std::string upstream;
    ProbeFunction run;
    // The MaterialX version that fixed the behaviour upstream, or empty. From
    // that version on the probe checks that the behaviour is gone (the repair
    // stays for the older versions PrismRT supports, and changes nothing
    // measurable with the fixed ones: the probes compare with and without it).
    std::string fixedIn = {};
};

// The emitted colours with every repair and without `repair` differ: the
// repair still changes what the probe pattern evaluates to.
Finding EmissionDiffers(Harness& h, std::string const& body, std::string const& repair)
{
    auto with = h.Valid(body, "");
    auto without = h.Valid(body, repair);
    const auto a = h.Emission(*with), b = h.Emission(*without);
    return {Largest(a, b) > 1e-4, "with " + Format(a) + ", without " + Format(b)};
}

std::string ChildBody(std::string const& repair, Harness& h);

// A child process compiles the probe without the repair: the upstream
// behaviour is present when it fails (an exception, an invalid material or a
// crash). Crashes stay in the child. The probe compiles with every repair
// first, so a broken probe does not pass as a failing compile.
Finding ChildFails(Harness& h, std::string const& self, std::string const& repair, std::string const& fixtures)
{
    h.Valid(ChildBody(repair, h), "");
    const std::string command = "\"\"" + self + "\" --child " + repair + " \"" + fixtures + "\"\"";
#ifdef _WIN32
    const int status = std::system(command.c_str());
#else
    const int status = std::system(command.substr(1, command.size() - 2).c_str());
#endif
    return {status != 0, "the compile without the repair exited with " + std::to_string(status)};
}

// The bodies of the probes that compile in a child process.
std::string ChildBody(std::string const& repair, Harness& h)
{
    if (repair == "unique-graph-node-names")
        return "  <nodegraph name=\"G1\">\n"
               "    <constant name=\"N\" type=\"color3\">\n" + Input("value", "color3", "0.2, 0.1, 0.05") +
               "    </constant>\n"
               "    <output name=\"out\" type=\"color3\" nodename=\"N\" />\n"
               "  </nodegraph>\n"
               "  <nodegraph name=\"G2\">\n"
               "    <constant name=\"N\" type=\"color3\">\n" + Input("value", "color3", "0.1, 0.3, 0.05") +
               "    </constant>\n"
               "    <output name=\"out\" type=\"color3\" nodename=\"N\" />\n"
               "  </nodegraph>\n"
               "  <add name=\"Sum\" type=\"color3\">\n"
               "    <input name=\"in1\" type=\"color3\" nodegraph=\"G1\" output=\"out\" />\n"
               "    <input name=\"in2\" type=\"color3\" nodegraph=\"G2\" output=\"out\" />\n"
               "  </add>\n" +
               Emitting("Sum");
    if (repair == "multi-output-node-names")
        return "  <texcoord name=\"St\" type=\"vector2\" />\n"
               "  <separate2 name=\"_MainTex\" type=\"multioutput\">\n"
               "    <input name=\"in\" type=\"vector2\" nodename=\"St\" />\n"
               "  </separate2>\n"
               "  <combine3 name=\"Sum\" type=\"color3\">\n"
               "    <input name=\"in1\" type=\"float\" nodename=\"_MainTex\" output=\"outx\" />\n"
               "    <input name=\"in2\" type=\"float\" nodename=\"_MainTex\" output=\"outy\" />\n"
               "  </combine3>\n" +
               Emitting("Sum");
    if (repair == "one-output-color-transform")
        return "  <triplanarprojection name=\"T\" type=\"color3\">\n"
               "    <input name=\"filex\" type=\"filename\" value=\"" + h.Texture("color_patch.ppm") +
               "\" colorspace=\"srgb_texture\" />\n"
               "    <input name=\"filey\" type=\"filename\" value=\"" + h.Texture("color_patch.ppm") +
               "\" colorspace=\"srgb_texture\" />\n"
               "    <input name=\"filez\" type=\"filename\" value=\"" + h.Texture("color_patch.ppm") +
               "\" colorspace=\"srgb_texture\" />\n"
               "  </triplanarprojection>\n" +
               Emitting("T");
    if (repair == "uniform-colors")
        return Shader("gltf_pbr", Input("roughness", "float", "0") + Input("transmission", "float", "1") +
                                      Input("thickness", "float", "1") + Input("attenuation_distance", "float", "1") +
                                      "    <input name=\"attenuation_color\" type=\"color3\" value=\"0.5, 0.5, 0.5\" "
                                      "colorspace=\"srgb_texture\" />\n");
    // hdMtlx's matrix primvar reader (no MaterialX definition) transforming a
    // vector that is emitted.
    if (repair == "matrix-primvar-readers")
        return "  <UsdPrimvarReader_matrix name=\"P\" type=\"matrix44\" nodedef=\"ND_UsdPrimvarReader_matrix\">\n" +
               Input("varname", "string", "xf") +
               "  </UsdPrimvarReader_matrix>\n"
               "  <transformmatrix name=\"X\" type=\"vector3\">\n" +
               Input("in", "vector3", "0.2, 0.4, 0.6") +
               "    <input name=\"mat\" type=\"matrix44\" nodename=\"P\" />\n"
               "  </transformmatrix>\n"
               "  <convert name=\"C\" type=\"color3\">\n"
               "    <input name=\"in\" type=\"vector3\" nodename=\"X\" />\n"
               "  </convert>\n" +
               Emitting("C");
    // A float input written as a string, as some exporters do.
    if (repair == "declared-input-types")
        return "  <oren_nayar_diffuse_bsdf name=\"D\" type=\"BSDF\">\n" + Input("roughness", "string", "0.5") +
               "  </oren_nayar_diffuse_bsdf>\n" + Scattering("D");
    // A colour3 output feeding a float input.
    if (repair == "connection-types")
        return "  <constant name=\"K\" type=\"color3\">\n" + Input("value", "color3", "0.5, 0.25, 0.125") +
               "  </constant>\n"
               "  <multiply name=\"M\" type=\"float\">\n"
               "    <input name=\"in1\" type=\"float\" nodename=\"K\" />\n" +
               Input("in2", "float", "2") +
               "  </multiply>\n"
               "  <convert name=\"C\" type=\"color3\">\n"
               "    <input name=\"in\" type=\"float\" nodename=\"M\" />\n"
               "  </convert>\n" +
               Emitting("C");
    throw std::runtime_error("no child probe " + repair);
}

std::vector<Probe> Probes(std::string const& self, std::string const& fixtures)
{
    const std::string glass = Input("base_weight", "float", "0") + Input("specular_roughness", "float", "0") +
                              Input("transmission_weight", "float", "1");
    // gltf_pbr's metallic defaults to 1: glass sets it to 0.
    const std::string gltfGlass = Input("metallic", "float", "0") + Input("roughness", "float", "0") +
                                  Input("transmission", "float", "1") + Input("thickness", "float", "1");
    std::vector<Probe> probes = {
        {"unique-graph-node-names", "MaterialX's MDL generator fails on nodes of one name in several node graphs",
         [=](Harness& h) { return ChildFails(h, self, "unique-graph-node-names", fixtures); }},
        {"multi-output-node-names",
         "MaterialX's MDL generator uses the name of a node with several outputs as it is, also when it is no identifier",
         [=](Harness& h) { return ChildFails(h, self, "multi-output-node-names", fixtures); }},
        {"one-output-color-transform",
         "MaterialX's shader generator fails on a node with several colour-tagged filename inputs",
         [=](Harness& h) { return ChildFails(h, self, "one-output-color-transform", fixtures); },
         "1.39.6"},
        {"uniform-colors", "a colour-tagged constant on a uniform input generates a varying transform MDL rejects",
         [=](Harness& h) { return ChildFails(h, self, "uniform-colors", fixtures); },
         "1.39.6"},
        {"matrix-primvar-readers",
         "MaterialX has no definition of hdMtlx's UsdPrimvarReader_matrix: a document using one does not generate",
         [=](Harness& h) { return ChildFails(h, self, "matrix-primvar-readers", fixtures); }},
        {"declared-input-types",
         "an input typed unlike its node definition (a float written as a string) does not generate",
         [=](Harness& h) { return ChildFails(h, self, "declared-input-types", fixtures); }},
        {"connection-types", "a colour3 output connected to a float input does not generate",
         [=](Harness& h) { return ChildFails(h, self, "connection-types", fixtures); }},
        {"color-space-names",
         "MaterialX does not know OCIO's colour-space aliases (srgb_tx): values tagged with one are not converted "
         "(1.39.5), or the material does not generate (1.39.6)",
         [](Harness& h) {
             const std::string body = "  <constant name=\"K\" type=\"color3\">\n"
                                      "    <input name=\"value\" type=\"color3\" value=\"0.5, 0.25, 0.125\" "
                                      "colorspace=\"srgb_tx\" />\n"
                                      "  </constant>\n" + Emitting("K");
             auto with = h.Valid(body, "");
             std::unique_ptr<MDLMaterial> without;
             std::string error;
             try {
                 without = h.Compile(body, "color-space-names");
             } catch (std::exception const& e) {
                 error = e.what();
             }
             if (!without || !without->is_valid())
                 return Finding{true, "with " + Format(h.Emission(*with)) + "; without, the material does not "
                                      "compile" + (error.empty() ? std::string() : " (" + error + ")")};
             const auto a = h.Emission(*with), b = h.Emission(*without);
             return Finding{Largest(a, b) > 1e-4, "with " + Format(a) + ", without " + Format(b)};
         }},
        {"standard-surface-conductor-clamp",
         "MaterialX's MDL standard_surface extrapolates the conductor IOR below zero from a specular_color above one",
         [](Harness& h) {
             // Gold with an edge colour well above one (1.001, physicallybased.info's
             // gold, changes the head-on reflectance too little to measure here).
             const std::string body = Shader("standard_surface", Input("metalness", "float", "1") +
                                                                     Input("base_color", "color3", "1, 0.766, 0.336") +
                                                                     Input("specular_color", "color3",
                                                                           "1.2, 0.9, 0.5") +
                                                                     Input("specular_roughness", "float", "0"));
             auto with = h.Valid(body, ""), without = h.Valid(body, "standard-surface-conductor-clamp");
             const auto a = Measure(*with, HitAt(0.0)).r, b = Measure(*without, HitAt(0.0)).r;
             const bool finite = std::isfinite(b[0] + b[1] + b[2]);
             return Finding{!finite || Largest(a, b) > 0.05,
                            "head-on reflectance with " + Format(a) + ", without " + Format(b)};
         },
         "1.39.6"},
        {"openpbr-length-units",
         "in auto media units MaterialX reads an open_pbr_surface transmission_depth without a unit in metres, not in "
         "OpenPBR's centimetres",
         [glass](Harness& h) {
             h.mediaUnits = prism::materials::MediaUnits::Auto;
             const std::string body = Shader("open_pbr_surface", glass + Input("transmission_color", "color3",
                                                                                "0.5, 0.8, 0.9") +
                                                                     Input("transmission_depth", "float", "2"));
             auto with = h.Valid(body, ""), without = h.Valid(body, "openpbr-length-units");
             const auto a = h.Medium(*with), b = h.Medium(*without);
             const double sa = a ? a->absorption.x() + a->absorption.y() + a->absorption.z() : 0.0;
             const double sb = b ? b->absorption.x() + b->absorption.y() + b->absorption.z() : 0.0;
             // 2 cm against 2 m: a hundredth of the absorption without the repair.
             return Finding{sb < 0.1 * sa, "absorption per metre with " + std::to_string(sa) + ", without " +
                                              std::to_string(sb) + " (transmission_depth 2)"};
         }},
        // Compile checks: the two repairs apply only where a generator probe
        // finds the linked MaterialX needs them (before 1.39.5); with a newer
        // one they leave the document alone.
        {"old-mdl-layers-over-mixes",
         "MaterialX 1.39.3's MDL generator drops the base of library layers under a mix (a compile check: the "
         "document compiles with and without the repair)",
         [](Harness& h) {
             const std::string body = Shader("open_pbr_surface", "");
             auto with = h.Compile(body, ""), without = h.Compile(body, "old-mdl-layers-over-mixes");
             const char* libraries = std::getenv("PRISM_MATERIALX_LIBRARY_PATH");
             const bool gated = MDLGenerator::dropsLayerBaseUnderMix(libraries ? libraries : "");
             return Finding{with->is_valid() && without->is_valid(),
                            std::string("compiles with the repair: ") + (with->is_valid() ? "yes" : "no") +
                                ", without: " + (without->is_valid() ? "yes" : "no") +
                                "; the linked MaterialX needs it: " + (gated ? "yes" : "no")};
         }},
        {"old-mdl-unit-ior-reflections",
         "MaterialX's MDL library before 1.39.5 reflects at IOR 1 (a compile check: the document compiles with and "
         "without the repair)",
         [](Harness& h) {
             const std::string body = "  <dielectric_bsdf name=\"R\" type=\"BSDF\">\n" +
                                      Input("scatter_mode", "string", "R") + Input("ior", "float", "1") +
                                      "  </dielectric_bsdf>\n" + Scattering("R");
             auto with = h.Compile(body, ""), without = h.Compile(body, "old-mdl-unit-ior-reflections");
             const char* mdlPath = std::getenv("PRISM_MATERIALX_MDL");
             const bool gated = MDLGenerator::reflectsAtUnitIor(mdlPath ? mdlPath : "");
             return Finding{with->is_valid() && without->is_valid(),
                            std::string("compiles with the repair: ") + (with->is_valid() ? "yes" : "no") +
                                ", without: " + (without->is_valid() ? "yes" : "no") +
                                "; the linked MaterialX needs it: " + (gated ? "yes" : "no")};
         }},
        {"empty-image-color-space",
         "the shader generator converts an image's default from the file's colour space as well as its own",
         [](Harness& h) {
             const std::string body = "  <image name=\"I\" type=\"color3\">\n"
                                      "    <input name=\"file\" type=\"filename\" value=\"\" colorspace=\"srgb_texture\" />\n"
                                      "    <input name=\"default\" type=\"color3\" value=\"0.2, 0.6, 0.9\" "
                                      "colorspace=\"lin_rec709\" />\n"
                                      "  </image>\n" + Emitting("I");
             return EmissionDiffers(h, body, "empty-image-color-space");
         }},
        {"constant-address-defaults",
         "outside [0, 1] with a constant address mode, the image default converts from the file's colour space too",
         [](Harness& h) {
             const std::string body = "  <image name=\"I\" type=\"color3\">\n"
                                      "    <input name=\"file\" type=\"filename\" value=\"" +
                                      h.Texture("color_patch.ppm") + "\" colorspace=\"srgb_texture\" />\n" +
                                      Input("default", "color3", "0.5, 0.25, 0.125") +
                                      Input("uaddressmode", "string", "constant") +
                                      Input("vaddressmode", "string", "constant") +
                                      Input("texcoord", "vector2", "2.5, 2.5") + "  </image>\n" + Emitting("I");
             return EmissionDiffers(h, body, "constant-address-defaults");
         }},
        {"geomprop-values",
         "the MDL generator reads an input's default geometric property even where a value is authored",
         [](Harness& h) {
             const std::string body = "  <noise3d name=\"N\" type=\"color3\">\n" +
                                      Input("position", "vector3", "0.3, 0.6, 0.9") +
                                      Input("pivot", "float", "0.5") + "  </noise3d>\n" + Emitting("N");
             return EmissionDiffers(h, body, "geomprop-values");
         }},
        {"remap-color4", "MaterialX's MDL library remaps colour4 adding outlow before it scales",
         [](Harness& h) {
             const std::string body = "  <remap name=\"R\" type=\"color4\">\n" +
                                      Input("in", "color4", "0.5, 0.5, 0.5, 1") +
                                      Input("outlow", "color4", "0.1, 0.2, 0.3, 0.4") + "  </remap>\n"
                                      "  <convert name=\"C\" type=\"color3\">\n"
                                      "    <input name=\"in\" type=\"color4\" nodename=\"R\" />\n"
                                      "  </convert>\n" + Emitting("C");
             return EmissionDiffers(h, body, "remap-color4");
         }},
        {"height-gradients",
         "MaterialX's MDL generator samples a height only from a texture node feeding heighttonormal directly",
         [](Harness& h) {
             // bump over a height of the texture coordinates, its normal emitted
             const std::string body = "  <texcoord name=\"Tc\" type=\"vector2\" />\n"
                                      "  <dotproduct name=\"H\" type=\"float\">\n"
                                      "    <input name=\"in1\" type=\"vector2\" nodename=\"Tc\" />\n" +
                                      Input("in2", "vector2", "0.3, 0.2") + "  </dotproduct>\n"
                                      "  <bump name=\"N\" type=\"vector3\">\n"
                                      "    <input name=\"height\" type=\"float\" nodename=\"H\" />\n"
                                      "  </bump>\n"
                                      "  <convert name=\"C\" type=\"color3\">\n"
                                      "    <input name=\"in\" type=\"vector3\" nodename=\"N\" />\n"
                                      "  </convert>\n" + Emitting("C");
             return EmissionDiffers(h, body, "height-gradients");
         }},
        {"splittb-axis", "MaterialX's MDL library splits splittb on u, the specification on v",
         [](Harness& h) {
             const std::string body = "  <splittb name=\"S\" type=\"color3\">\n" +
                                      Input("valuet", "color3", "0.9, 0.1, 0.1") +
                                      Input("valueb", "color3", "0.1, 0.1, 0.9") + Input("center", "float", "0.5") +
                                      Input("texcoord", "vector2", "0.2, 0.8") + "  </splittb>\n" + Emitting("S");
             return EmissionDiffers(h, body, "splittb-axis");
         }},
        {"hair-slot", "MaterialX's MDL library (MDL 1.9 and later) drops the hair slot from the surface material",
         [](Harness& h) {
             const std::string body = "  <chiang_hair_bsdf name=\"H\" type=\"BSDF\" />\n" + Scattering("H");
             auto with = h.Valid(body, "");
             auto without = h.Valid(body, "hair-slot");
             require(with->hairBsdf(), "the probe material has no hair BSDF with every repair");
             return Finding{!without->hairBsdf(),
                            std::string("without the repair the material ") +
                                (without->hairBsdf() ? "has" : "has no") + " hair BSDF"};
         }},
        {"hair-cuticle-angle", "MaterialX's MDL library passes chiang_hair_bsdf's cuticle_angle in [0, 1] as radians",
         [](Harness& h) {
             // A smooth fibre seen across its axis: its reflection peak moves with the cuticle tilt.
             const std::string body = "  <chiang_hair_bsdf name=\"H\" type=\"BSDF\">\n" +
                                      Input("roughness_R", "vector2", "0.2, 0.2") +
                                      Input("absorption_coefficient", "vector3", "1, 1, 1") +
                                      "  </chiang_hair_bsdf>\n" + Scattering("H");
             auto with = h.Valid(body, "");
             auto without = h.Valid(body, "hair-cuticle-angle");
             RayHit hit = HitAt(30.0);
             hit.curve = true;
             const Float3 mirror(hit.d.x(), hit.d.y(), -hit.d.z());
             auto value = [&](MDLMaterial& material) {
                 Material::PreparedShadingContext context;
                 require(material.prepare(hit, context), "prepare failed");
                 const Color3 f = material.evaluatePrepared(hit, mirror, context).value;
                 return std::array<double, 3>{f.x(), f.y(), f.z()};
             };
             const auto a = value(*with), b = value(*without);
             return Finding{Largest(a, b) > 1e-3 * std::max(1e-6, a[0]),
                            "mirror BSDF with " + Format(a) + ", without " + Format(b)};
         }},
        {"volume-shader", "MaterialX's MDL library drops a volume's phase function and has no volumematerial",
         [](Harness& h) {
             const std::string body = "  <anisotropic_vdf name=\"Vdf\" type=\"VDF\">\n" +
                                      Input("scattering", "vector3", "1, 1, 1") + Input("anisotropy", "float", "0.5") +
                                      "  </anisotropic_vdf>\n";
             const float value = 0.0f;
             require(std::abs(h.Volume(body, "")->extinction(&value).g - 0.5f) < 1e-5f, "the repaired anisotropy");
             try {
                 const float g = h.Volume(body, "volume-shader")->extinction(&value).g;
                 return Finding{std::abs(g - 0.5f) > 1e-3f, "anisotropy without the repair " + std::to_string(g) + " (0.5)"};
             } catch (std::exception const& e) {
                 return Finding{true, std::string("without the repair: ") + e.what()};
             }
         }},
        {"volume-vdf-multiply", "MaterialX's MDL library computes a weighted VDF's absorption as 1 - w (1 - a)",
         [](Harness& h) {
             auto without = h.Volume("  <absorption_vdf name=\"A\" type=\"VDF\">\n" +
                                         Input("absorption", "vector3", "0.25, 0.25, 0.25") + "  </absorption_vdf>\n"
                                         "  <multiply name=\"Vdf\" type=\"VDF\">\n"
                                         "    <input name=\"in1\" type=\"VDF\" nodename=\"A\" />\n" +
                                         Input("in2", "float", "0.5") + "  </multiply>\n",
                                     "volume-vdf-multiply");
             const float value = 0.0f, absorption = without->extinction(&value).sigmaA[0];
             return Finding{std::abs(absorption - 0.125f) > 1e-3f,
                            "absorption without the repair " + std::to_string(absorption) + " (0.25 weighted by 0.5)"};
         }},
        {"layers-over-mixes", "MaterialX's MDL generator drops the base of a layer whose top is a mix of BSDFs",
         [](Harness& h) {
             const std::string body =
                 "  <dielectric_bsdf name=\"R1\" type=\"BSDF\">\n" + Input("scatter_mode", "string", "R") +
                 "  </dielectric_bsdf>\n"
                 "  <dielectric_bsdf name=\"R2\" type=\"BSDF\">\n" + Input("scatter_mode", "string", "R") +
                 Input("roughness", "float", "0.5") + "  </dielectric_bsdf>\n"
                 "  <mix name=\"Top\" type=\"BSDF\">\n"
                 "    <input name=\"fg\" type=\"BSDF\" nodename=\"R1\" />\n"
                 "    <input name=\"bg\" type=\"BSDF\" nodename=\"R2\" />\n" + Input("mix", "float", "0.5") +
                 "  </mix>\n"
                 "  <oren_nayar_diffuse_bsdf name=\"D\" type=\"BSDF\">\n" + Input("color", "color3", "0.8, 0.8, 0.8") +
                 "  </oren_nayar_diffuse_bsdf>\n"
                 "  <layer name=\"L\" type=\"BSDF\">\n"
                 "    <input name=\"top\" type=\"BSDF\" nodename=\"Top\" />\n"
                 "    <input name=\"base\" type=\"BSDF\" nodename=\"D\" />\n"
                 "  </layer>\n" + Scattering("L");
             // A layer whose top is a layer hands the base on to that layer's
             // base, here the mix (a glaze under dust over a diffuse body).
             const std::string nested =
                 "  <dielectric_bsdf name=\"R0\" type=\"BSDF\">\n" + Input("scatter_mode", "string", "R") +
                 Input("weight", "float", "0.5") + "  </dielectric_bsdf>\n" +
                 body.substr(0, body.find("  <layer name=\"L\"")) +
                 "  <layer name=\"Upper\" type=\"BSDF\">\n"
                 "    <input name=\"top\" type=\"BSDF\" nodename=\"R0\" />\n"
                 "    <input name=\"base\" type=\"BSDF\" nodename=\"Top\" />\n"
                 "  </layer>\n"
                 "  <layer name=\"L\" type=\"BSDF\">\n"
                 "    <input name=\"top\" type=\"BSDF\" nodename=\"Upper\" />\n"
                 "    <input name=\"base\" type=\"BSDF\" nodename=\"D\" />\n"
                 "  </layer>\n" + Scattering("L");
             // The layer split distributes such layers too.
             Finding f;
             for (auto const& [name, document] : {std::pair{"layer(mix, diffuse)", body},
                                                  std::pair{"layer(layer(R, mix), diffuse)", nested}}) {
                 auto without = h.Valid(document, "layers-over-mixes", {"layer-split"});
                 const auto a = Measure(*without, HitAt(0.0));
                 // The diffuse base reflects 0.8: without it only the coats' few percent.
                 f.present = f.present || a.total() < 0.3;
                 f.evidence += std::string(name) + ": albedo without the repair " + Format(a.r) + "; ";
             }
             return f;
         }},
        {"thin-walled",
         "thin-walled standard_surface compiles to a closed MDL material; thin-walled open_pbr_surface keeps its "
         "transmission_depth medium instead of tinting by transmission_color",
         [](Harness& h) {
             auto openPbr = h.Valid(Shader("open_pbr_surface", Input("geometry_thin_walled", "boolean", "true") +
                                                                   Input("transmission_weight", "float", "1") +
                                                                   Input("specular_roughness", "float", "0") +
                                                                   Input("transmission_color", "color3",
                                                                         "0.2, 0.5, 0.8") +
                                                                   Input("transmission_depth", "float", "1")),
                                    "thin-walled");
             auto standard = h.Valid(Shader("standard_surface", Input("thin_walled", "boolean", "true") +
                                                                    Input("transmission", "float", "1")),
                                     "thin-walled");
             const auto closed = h.Ior(*standard);
             // OpenPBR's thin wall transmits transmission_color at normal
             // incidence whatever the depth; the graph's tint goes to the medium.
             const auto t = Measure(*openPbr, HitAt(0.0)).t;
             const bool untinted = t[2] < 1.5 * t[0];
             return Finding{bool(closed) || untinted,
                            std::string("without the repair standard_surface is ") +
                                (closed ? "closed" : "thin-walled") + "; open_pbr_surface transmits " + Format(t) +
                                " (transmission_color 0.2, 0.5, 0.8)"};
         }},
        {"gltf-pbr-volume", "gltf_pbr's graph leaves its KHR_materials_volume attenuation medium unconnected",
         [gltfGlass](Harness& h) {
             auto without = h.Valid(Shader("gltf_pbr", gltfGlass + Input("attenuation_distance", "float", "1") +
                                                           Input("attenuation_color", "color3", "0.5, 0.8, 0.9")),
                                    "gltf-pbr-volume");
             const auto medium = h.Medium(*without);
             const double absorption =
                 medium ? medium->absorption.x() + medium->absorption.y() + medium->absorption.z() : 0.0;
             return Finding{absorption <= 0.0,
                            "absorption without the repair " + std::to_string(absorption) + " (attenuation set)"};
         }},
        {"gltf-pbr-thin-walled", "gltf_pbr's graph ignores a zero thickness (thin-walled transmission)",
         [](Harness& h) {
             auto without = h.Valid(Shader("gltf_pbr", Input("transmission", "float", "1")), "gltf-pbr-thin-walled");
             const auto ior = h.Ior(*without);
             return Finding{bool(ior), std::string("without the repair the material is ") +
                                           (ior ? "closed" : "thin-walled") + " at thickness 0"};
         }},
        {"gltf-pbr-unit-ior-specular",
         "MaterialX's gltf_pbr graph keeps its Schlick reflectance at specular whatever the IOR: at IOR 1 the base "
         "still darkens toward grazing angles and a white reflection is added",
         [](Harness& h) {
             const std::string opaque = Input("metallic", "float", "0") + Input("roughness", "float", "0.5") +
                                        Input("base_color", "color3", "0.8, 0.2, 0.1") + Input("ior", "float", "1");
             auto without = h.Valid(Shader("gltf_pbr", opaque), "gltf-pbr-unit-ior-specular");
             auto reference =
                 h.Valid(Shader("gltf_pbr", opaque + Input("specular", "float", "0")), "gltf-pbr-unit-ior-specular");
             const auto a = Measure(*without, HitAt(75.0)).r, b = Measure(*reference, HitAt(75.0)).r;
             return Finding{Largest(a, b) > 0.02, "reflected at 75 degrees without the repair " + Format(a) +
                                                      ", with specular 0 " + Format(b)};
         }},
        {"gltf-pbr-unit-ior",
         "MaterialX's MDL library takes the IOR of a reflection lobe's F0 (at least 1.22) for gltf_pbr glass of IOR 1",
         [gltfGlass](Harness& h) {
             auto without = h.Valid(Shader("gltf_pbr", gltfGlass + Input("ior", "float", "1") +
                                                           Input("specular", "float", "0")),
                                    "gltf-pbr-unit-ior");
             const auto ior = h.Ior(*without);
             return Finding{ior && std::abs(*ior - 1.0f) > 1e-3f,
                            "refraction IOR without the repair " + (ior ? std::to_string(*ior) : "none") +
                                " (ior 1)"};
         }},
        {"transmission-fresnel",
         "layered dielectric transmission of open_pbr_surface, standard_surface and gltf_pbr loses energy",
         [glass, gltfGlass](Harness& h) {
             Finding f;
             for (auto const& [name, body] :
                  {std::pair{"open_pbr_surface", Shader("open_pbr_surface", glass)},
                   std::pair{"standard_surface",
                             Shader("standard_surface", Input("base", "float", "0") +
                                                            Input("specular_roughness", "float", "0") +
                                                            Input("transmission", "float", "1"))},
                   std::pair{"gltf_pbr", Shader("gltf_pbr", gltfGlass)}}) {
                 auto without = h.Valid(body, "transmission-fresnel");
                 std::string evidence;
                 const double loss = LargestEnergyLoss(*without, evidence);
                 f.present = f.present || loss > 0.02;
                 f.evidence += std::string(name) + ":" + evidence + " ";
             }
             return f;
         }},
        {"usd-preview-transmission", "transparent smooth UsdPreviewSurface loses energy through its layered lobes",
         [](Harness& h) {
             // Opacity 0: all glass.
             auto without = h.Valid(Shader("UsdPreviewSurface", Input("opacity", "float", "0") +
                                                                    Input("roughness", "float", "0")),
                                    "usd-preview-transmission");
             Finding f;
             f.present = LargestEnergyLoss(*without, f.evidence) > 0.02;
             return f;
         }},
        {"lama-dielectric", "LamaDielectric's layered reflection and transmission lose energy",
         [](Harness& h) {
             auto without = h.Valid("  <LamaDielectric name=\"L\" type=\"BSDF\">\n" +
                                        Input("roughness", "float", "0") + "  </LamaDielectric>\n" + Scattering("L"),
                                    "lama-dielectric");
             Finding f;
             const double loss = LargestEnergyLoss(*without, f.evidence);
             f.present = loss > 0.02;
             return f;
         }},
        {"lama-generalized-schlick", "LamaGeneralizedSchlick's layered reflection and transmission lose energy",
         [](Harness& h) {
             auto without = h.Valid("  <LamaGeneralizedSchlick name=\"L\" type=\"BSDF\">\n" +
                                        Input("reflectivity", "color3", "0.04, 0.04, 0.04") +
                                        Input("roughness", "float", "0") + "  </LamaGeneralizedSchlick>\n" +
                                        Scattering("L"),
                                    "lama-generalized-schlick");
             Finding f;
             const double loss = LargestEnergyLoss(*without, f.evidence);
             f.present = loss > 0.02;
             return f;
         }},
        {"black-bases",
         "libbsdf picks a curve layer's base by the curve alone, so over a black base most samples are absorbed",
         [](Harness& h) {
             auto without = h.Valid(Shader("open_pbr_surface", Input("base_weight", "float", "0")), "black-bases",
                                    {"layer-split", "rough-dielectric-reflection", "specular-layering"});
             const auto a = Measure(*without, HitAt(0.0));
             return Finding{a.scattered < 0.5, "share of samples that scatter without the repair " +
                                                   std::to_string(a.scattered) + " (the layer reflects " +
                                                   Format(a.r) + ")"};
         }},
        {"oren-nayar-energy",
         "MaterialX's MDL library leaves EON's multiple-scattering lobe white (multiscatter_tint 1)",
         [](Harness& h) {
             const std::string body = "  <oren_nayar_diffuse_bsdf name=\"D\" type=\"BSDF\">\n" +
                                      Input("color", "color3", "0.95, 0.5, 0.2") + Input("roughness", "float", "1") +
                                      Input("energy_compensation", "boolean", "true") +
                                      "  </oren_nayar_diffuse_bsdf>\n" + Scattering("D");
             auto with = h.Valid(body, ""), without = h.Valid(body, "oren-nayar-energy");
             const auto a = Measure(*with, HitAt(30.0)), b = Measure(*without, HitAt(30.0));
             return Finding{b.r[2] - a.r[2] > 0.02,
                            "albedo at 30 deg with " + Format(a.r) + ", without " + Format(b.r)};
         },
         "1.39.6"},
        {"dispersion", "gltf_pbr and open_pbr_surface graphs ignore their dispersion inputs",
         [gltfGlass, glass](Harness& h) {
             auto gltf = h.Valid(Shader("gltf_pbr", gltfGlass + Input("dispersion", "float", "1")), "dispersion");
             auto openPbr = h.Valid(Shader("open_pbr_surface",
                                           glass + Input("transmission_dispersion_scale", "float", "1")),
                                    "dispersion");
             return Finding{!gltf->dispersive() && !openPbr->dispersive(),
                            std::string("without the repair gltf_pbr is ") +
                                (gltf->dispersive() ? "dispersive" : "not dispersive") + ", open_pbr_surface " +
                                (openPbr->dispersive() ? "dispersive" : "not dispersive")};
         }},
        {"thin-walled-subsurface-color",
         "MaterialX's open_pbr_surface graph scales its thin-walled subsurface lobes, already of colour S, by S "
         "again (R + T = S^2, the specification's S)",
         [](Harness& h) {
             const std::string body = Shader("open_pbr_surface", Input("geometry_thin_walled", "boolean", "true") +
                                                                     Input("subsurface_weight", "float", "1") +
                                                                     Input("subsurface_color", "color3",
                                                                           "0.5, 0.5, 0.5") +
                                                                     Input("specular_weight", "float", "0"));
             auto with = h.Valid(body, ""), without = h.Valid(body, "thin-walled-subsurface-color");
             const double total = Measure(*without, HitAt(0.0)).total();
             return Finding{total < 0.375, "R + T with the repair " + std::to_string(Measure(*with, HitAt(0.0)).total()) +
                                               ", without " + std::to_string(total) +
                                               " (subsurface_color 0.5: S^2 0.25, S 0.5)"};
         },
         "1.39.6"},
        {"layer-split",
         "libbsdf picks a curve layer by weight * curve(n.k1) whatever the layer and base reflect",
         [](Harness& h) {
             // A smooth coat (F0 0.04) over a dark diffuse base (0.02): by the
             // curve the coat gets about 4% of the samples, by the albedos most.
             const std::string body = "  <dielectric_bsdf name=\"Coat\" type=\"BSDF\">\n" +
                                      Input("scatter_mode", "string", "R") + Input("roughness", "vector2", "0, 0") +
                                      "  </dielectric_bsdf>\n"
                                      "  <oren_nayar_diffuse_bsdf name=\"D\" type=\"BSDF\">\n" +
                                      Input("color", "color3", "0.02, 0.02, 0.02") +
                                      "  </oren_nayar_diffuse_bsdf>\n"
                                      "  <layer name=\"L\" type=\"BSDF\">\n"
                                      "    <input name=\"top\" type=\"BSDF\" nodename=\"Coat\" />\n"
                                      "    <input name=\"base\" type=\"BSDF\" nodename=\"D\" />\n"
                                      "  </layer>\n" + Scattering("L");
             // The rough dielectric reflection splits the layers the layer split leaves: off too.
             auto without = h.Valid(body, "layer-split", {"rough-dielectric-reflection"});
             const auto a = Measure(*without, HitAt(0.0));
             return Finding{a.mirror < 0.1, "share of samples on the coat without the repair " +
                                                std::to_string(a.mirror) + " (curve 0.04)"};
         }},
        {"rough-dielectric-reflection",
         "MaterialX's MDL library reflects the smooth F0 head-on from a rough reflection-only dielectric_bsdf "
         "(a rough dielectric interface reflects less: 0.030 at IOR 1.5 and alpha 0.5)",
         [](Harness& h) {
             const std::string body = "  <dielectric_bsdf name=\"R\" type=\"BSDF\">\n" +
                                      Input("scatter_mode", "string", "R") + Input("ior", "float", "1.5") +
                                      Input("roughness", "vector2", "0.5, 0.5") + "  </dielectric_bsdf>\n" +
                                      Scattering("R");
             auto without = h.Valid(body, "rough-dielectric-reflection");
             const double total = Measure(*without, HitAt(0.0)).total();
             return Finding{total > 0.036, "head-on reflectance without the repair " + std::to_string(total) +
                                               " (F0 0.04)"};
         }},
        {"coat-layering",
         "MaterialX's MDL library layers a coat through libbsdf's custom_curve_layer, which attenuates the base by "
         "the curve in and out (a smooth coat of IOR 1.5 over a white base returns about 0.954 head-on, not 1)",
         [](Harness& h) {
             const std::string body =
                 Shader("open_pbr_surface", Input("base_color", "color3", "1, 1, 1") +
                                                Input("base_diffuse_roughness", "float", "0") +
                                                Input("specular_weight", "float", "0") +
                                                Input("coat_weight", "float", "1") +
                                                Input("coat_roughness", "float", "0") +
                                                Input("coat_ior", "float", "1.5"));
             auto without = h.Valid(body, "coat-layering");
             const double total = Measure(*without, HitAt(0.0)).total();
             return Finding{total < 0.975, "white furnace head-on without the repair " + std::to_string(total)};
         }},
        {"specular-layering",
         "MaterialX's MDL library layers the specular reflection over the diffuse base through libbsdf's "
         "custom_curve_layer, which attenuates the base by the curve in and out (a smooth specular layer of IOR "
         "1.5 over a white base returns about 0.955 head-on, not 1)",
         [](Harness& h) {
             const std::string body =
                 Shader("open_pbr_surface", Input("base_color", "color3", "1, 1, 1") +
                                                Input("base_diffuse_roughness", "float", "0") +
                                                Input("specular_weight", "float", "1") +
                                                Input("specular_roughness", "float", "0") +
                                                Input("specular_ior", "float", "1.5"));
             auto without = h.Valid(body, "specular-layering");
             const double total = Measure(*without, HitAt(0.0)).total();
             return Finding{total < 0.975, "white furnace head-on without the repair " + std::to_string(total)};
         }},
        {"coat-darkening",
         "MaterialX's open_pbr_surface darkens a coated base with the rough-base K = 1 - (1 - F0) / ior^2 also "
         "for a smooth base, where the specification's K is the coat's reflectance (the blue of a smooth gold "
         "under a smooth IOR 1.5 coat is about 60% of the specified head-on)",
         [](Harness& h) {
             const std::string body =
                 Shader("open_pbr_surface", Input("base_color", "color3", "1, 0.766, 0.336") +
                                                Input("base_metalness", "float", "1") +
                                                Input("specular_roughness", "float", "0") +
                                                Input("coat_weight", "float", "1") +
                                                Input("coat_roughness", "float", "0") +
                                                Input("coat_ior", "float", "1.5"));
             auto without = h.Valid(body, "coat-darkening");
             const double blue = Measure(*without, HitAt(0.0)).r[2];
             return Finding{blue < 0.28, "head-on blue reflectance without the repair " + std::to_string(blue)};
         }},
    };
    return probes;
}

int Child(std::string const& repair, std::string const& fixtures)
{
    Harness h(fixtures);
    auto material = h.Compile(ChildBody(repair, h), repair);
    return material->is_valid() ? 0 : 3;
}

} // namespace

int main(int argc, char** argv)
{
#ifdef _WIN32
    // A crash in a child probe must not open an error dialog.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    const char* libraries = std::getenv("PRISM_MATERIALX_LIBRARY_PATH");
    const char* mdlPath = std::getenv("PRISM_MATERIALX_MDL");
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <repair> <fixtures> | --coverage <repair>... | --list\n", argv[0]);
        return 2;
    }
    const std::string self = std::filesystem::absolute(argv[0]).string();
    const std::string mode = argv[1];
    try {
        if (mode == "--list" || mode == "--coverage") {
            const auto probes = Probes(self, "");
            std::set<std::string> probed;
            for (auto const& p : probes) probed.insert(p.repair);
            if (mode == "--list") {
                for (auto const& p : probes) std::printf("%s: %s\n", p.repair.c_str(), p.upstream.c_str());
                return 0;
            }
            std::set<std::string> registered(argv + 2, argv + argc);
            int failures = 0;
            for (auto const& repair : materialx_repairs::Registry()) {
                const std::string name(repair.name);
                const bool exempt = kUnprobed.contains(name);
                if (!exempt && !probed.contains(name)) {
                    std::printf("FAILED: the repair %s has no probe\n", name.c_str());
                    ++failures;
                }
                if (exempt && probed.contains(name)) {
                    std::printf("FAILED: the repair %s is both probed and exempt\n", name.c_str());
                    ++failures;
                }
                if (probed.contains(name) && !registered.contains(name)) {
                    std::printf("FAILED: the probe of %s is not registered in CTest\n", name.c_str());
                    ++failures;
                }
            }
            for (auto const& name : probed)
                if (!materialx_repairs::FindRepair(name)) {
                    std::printf("FAILED: a probe for the unknown repair %s\n", name.c_str());
                    ++failures;
                }
            for (auto const& name : registered)
                if (!probed.contains(name)) {
                    std::printf("FAILED: CTest registers a probe of %s, which has none\n", name.c_str());
                    ++failures;
                }
            std::printf("%zu repairs probed, %zu exempt\n", probed.size(), kUnprobed.size());
            return failures ? 1 : 0;
        }
        if (!libraries || !*libraries || !mdlPath || !*mdlPath) return 77;
        if (mode == "--child") {
            require(argc >= 4, "--child <repair> <fixtures>");
            return Child(argv[2], argv[3]);
        }
        if (mode == "--library-pin") {
            // The libraries the probes run against are the ones
            // tools/deps.json pins (materialx.library_digest), which the
            // renderer compares at run time.
            std::string text;
            prism::materialx::MaterialXLibraryDigest(libraries, &text);
            require(argc >= 3, "--library-pin <pinned digest>");
            std::printf("MaterialX libraries in '%s': %s\npinned: %s\n", libraries, text.c_str(), argv[2]);
            if (text != argv[2]) {
                std::printf("FAILED: the MaterialX libraries are not the pinned ones; run the prism_repair_probe_* "
                            "tests against them and set tools/deps.json's materialx.library_digest to %s\n",
                            text.c_str());
                return 1;
            }
            return 0;
        }
        require(argc >= 3, "<repair> <fixtures>");
        const std::string fixtures = std::filesystem::absolute(argv[2]).generic_string();
        for (auto const& probe : Probes(self, fixtures)) {
            if (probe.repair != mode) continue;
            Harness harness(fixtures);
            const Finding finding = probe.run(harness);
            std::printf("%s: %s\n  %s\n", probe.repair.c_str(), probe.upstream.c_str(), finding.evidence.c_str());
            if (!probe.fixedIn.empty() && !MaterialXOlderThan(probe.fixedIn)) {
                if (finding.present) {
                    std::printf("FAILED: MaterialX %s fixed the behaviour the repair '%s' works around, but it is "
                                "present with MaterialX %s\n",
                                probe.fixedIn.c_str(), probe.repair.c_str(), MaterialX::getVersionString().c_str());
                    return 1;
                }
                std::printf("upstream behaviour gone, as expected since MaterialX %s: the repair stays for older "
                            "versions\n",
                            probe.fixedIn.c_str());
                return 0;
            }
            if (!finding.present) {
                std::printf("FAILED: the upstream behaviour the repair '%s' works around is gone; check whether "
                            "the repair is still needed (docs/materialx_compatibility.md) and retire it or update "
                            "this probe\n",
                            probe.repair.c_str());
                return 1;
            }
            std::printf("upstream behaviour present: the repair is still needed\n");
            return 0;
        }
        std::fprintf(stderr, "no probe for '%s'\n", mode.c_str());
        return 2;
    } catch (std::exception const& e) {
        std::fprintf(stderr, "FAILED: %s\n", e.what());
        return 1;
    }
}
