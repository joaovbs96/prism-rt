// chiang_hair_bsdf on curve hits: white fibres conserve energy, sampled weights
// match the evaluated BSDF, mesh hits scatter nothing. Roughness >= 0.3 keeps
// libbsdf's longitudinal term exact. -v prints every estimate.
// --along-fibre sample|evaluate: the calls that give libbsdf a NaN angle return
// (SampleAlongFibre, EvaluateNan).
#include "material/mdl/context.h"
#include "material/mdl/mdl_material.h"
#include "renderer/renderer_options.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace {
constexpr double kPi = 3.14159265358979;

void require(bool condition, std::string const& message)
{
    if (!condition) throw std::runtime_error(message);
}

prism::MaterialSettings Settings()
{
    prism::MaterialSettings settings{prism::color::ColorManagement::Create({}),
                                     prism::RendererOptions::FromEnvironment().CacheRoot()};
    settings.untaggedColors = prism::color::UntaggedColorPolicy::MaterialsInWorkingSpace;
    return settings;
}

// A hit on a fibre along `axis`, seen from `wo` (towards the viewer).
RayHit FibreHit(Float3 const& axis, Float3 const& wo, Float3 const& normal, bool curve = true)
{
    RTCRayHit raw{};
    raw.ray.org_x = wo.x(); raw.ray.org_y = wo.y(); raw.ray.org_z = wo.z();
    raw.ray.dir_x = -wo.x(); raw.ray.dir_y = -wo.y(); raw.ray.dir_z = -wo.z();
    raw.ray.tfar = 1.0f;
    raw.hit.Ng_x = normal.x(); raw.hit.Ng_y = normal.y(); raw.hit.Ng_z = normal.z();
    raw.hit.geomID = 0; raw.hit.primID = 0; raw.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
    RayHit hit(raw, nullptr, RTC_GEOMETRY_TYPE_USER);
    hit.n_s = hit.n;
    hit.tangent = axis;
    hit.u = hit.v = 0.5f;
    hit.curve = curve;
    return hit;
}

// A hit on a fibre along x: seen from `wo` (towards the viewer) at
// elevation `elevation` from the plane across the fibre and azimuth
// `azimuth`, on the tube where its normal is at `offset` from the azimuth.
RayHit FibreHit(double elevation, double azimuth, double offset, bool curve = true)
{
    const double e = elevation * kPi / 180.0, a = azimuth * kPi / 180.0, n = (azimuth + offset) * kPi / 180.0;
    const Float3 wo(float(std::sin(e)), float(std::cos(e) * std::cos(a)), float(std::cos(e) * std::sin(a)));
    return FibreHit(Float3(1.0f, 0.0f, 0.0f), wo.normalize(), Float3(0.0f, float(std::cos(n)), float(std::sin(n))),
                    curve);
}

// Ends the process when one call takes longer than `limit`.
class CallTimer {
public:
    explicit CallTimer(std::chrono::seconds limit) : watcher([this, limit] { Watch(limit); }) {}
    ~CallTimer() { done = true; watcher.join(); }
    void Starts(std::string what) { call = std::move(what); ++calls; }

private:
    void Watch(std::chrono::seconds limit)
    {
        unsigned last = 0;
        auto since = std::chrono::steady_clock::now();
        while (!done) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            const auto now = std::chrono::steady_clock::now();
            if (const unsigned current = calls; current != last) { last = current; since = now; }
            if (now - since < limit) continue;
            std::fprintf(stderr, "FAILED: a call does not return: %s\n", call.c_str());
            std::fflush(stderr);
            std::_Exit(1);
        }
    }
    std::string call; // read only once `calls` stands still
    std::atomic<unsigned> calls{0};
    std::atomic<bool> done{false};
    std::thread watcher;
};

// A view of a fibre, and a sample point whose direction lies along it.
struct AlongView {
    Float3 wo, normal, axis;
    std::array<float, 4> xi;
};

std::string Describe(AlongView const& view, float roughness)
{
    char text[160];
    std::snprintf(text, sizeof(text), "roughness %g, wo %.9g %.9g %.9g, axis %.9g %.9g %.9g", roughness, view.wo.x(),
                  view.wo.y(), view.wo.z(), view.axis.x(), view.axis.y(), view.axis.z());
    return text;
}

// Every angle to a NaN direction is NaN, and libbsdf wraps an angle in a loop
// that a NaN may never leave.
void EvaluateNan(MDLMaterial& material, float roughness, AlongView const& view, CallTimer& timer)
{
    const RayHit hit = FibreHit(view.axis, view.wo, view.normal);
    const std::string where = Describe(view, roughness);
    Material::PreparedShadingContext context;
    require(material.prepare(hit, context), "prepare failed");
    timer.Starts("evaluate a NaN direction, " + where);
    require(!material.evaluatePrepared(hit, Float3(std::nanf(""), 0.0f, 1.0f), context).valid,
            "a NaN direction has no value");
    for (Float3 const& wi : {view.axis, -view.axis, view.wo}) {
        timer.Starts("evaluate along the fibre, " + where);
        const BRDFEvaluation f = material.evaluatePrepared(hit, wi, context);
        require(!f.valid || (std::isfinite(f.pdf) && std::isfinite(f.value.x())), "an evaluated value is finite");
    }
}

// The sine of a direction sampled along the fibre can round above 1. libbsdf's
// cosine, and with it the direction, is then NaN (EvaluateNan). The renderer
// drops these samples; returns how many there were.
int SampleAlongFibre(MDLMaterial& material, float roughness, AlongView const& view, CallTimer& timer)
{
    const RayHit hit = FibreHit(view.axis, view.wo, view.normal);
    const std::string where = Describe(view, roughness);
    Material::PreparedShadingContext context;
    require(material.prepare(hit, context), "prepare failed");
    int dropped = 0;
    unsigned seed = 1;
    auto sample = [&](std::array<float, 4> const& xi) {
        char point[96];
        std::snprintf(point, sizeof(point), "sample %.9g %.9g %.9g %.9g, ", xi[0], xi[1], xi[2], xi[3]);
        timer.Starts(std::string(point) + where);
        context.hasXi = true;
        std::copy(xi.begin(), xi.end(), context.xi);
        const BRDFSample s = material.samplePrepared(hit, seed, context);
        if (!s.scattered) ++dropped;
        else require(std::isfinite(s.pdf) && std::isfinite(s.wi.x()) && std::isfinite(s.color.x()),
                     "a sample is finite");
    };
    sample(view.xi);
    // The second numbers about the one that gives the fibre's direction for a
    // third number of 0, and the largest ones: which of them round above 1
    // depends on the processor.
    constexpr int kSteps = 1 << 24;
    const double tail = std::exp(-2.0 / roughness);
    const double along = (std::exp((-double(dot(view.wo, view.axis)) - 1.0) / roughness) - tail) / (1.0 - tail);
    for (const int first : {int(along * kSteps) - 300, kSteps - 600})
        for (int n = std::max(first, 0); n < std::min(first + 600, kSteps); ++n)
            sample({0.4f, float(n) / float(kSteps), 0.0f, 0.5f});
    return dropped;
}

// Views 5 and 2 degrees off the plane across the fibre, almost along it, and
// exactly along it.
std::vector<AlongView> AlongViews()
{
    std::vector<AlongView> views{
        {{0.373238057f, 0.250750899f, 0.893206298f}, {0.373238057f, 0.250750899f, 0.893206298f},
         {0.910877943f, 0.224712044f, -0.346129805f}, {0.4f, 0.0125932097f, 0.0f, 0.5f}},
        {{0.642943501f, -0.701888502f, 0.30655545f}, {0.642943501f, -0.701888502f, 0.30655545f},
         {0.551078141f, 0.732359409f, 0.399953425f}, {0.4f, 0.459211946f, 0.0f, 0.5f}},
        {{-0.586840987f, 0.319443882f, -0.744025111f}, {0.0f, 0.918883f, 0.394530f},
         {0.586927593f, -0.319457501f, 0.743950903f}, {0.630548418f, 0.998020768f, 0.128731966f, 0.5f}},
        {{0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.4f, 0.99999994f, 0.0f, 0.5f}}};
    // One fibre seen almost along it, in the bits of the numbers: wo, normal and sample point.
    constexpr uint32_t kSeen[][10] = {
        {0x3f2c9cc7, 0xbe898e75, 0x3f301917, 0xbf2fd3eb, 0xbf120b54, 0x3ee69436,
         0x3e0bc73c, 0x3f7fffff, 0x3f57746a, 0x3e5b252c},
        {0x3f2ca13c, 0xbe8988c7, 0x3f3015d5, 0xbf357ca6, 0xbefe323f, 0x3f003c83,
         0x3f0b424a, 0x3f7ffffe, 0x3f65b216, 0x3e1cea74},
        {0x3f2c9459, 0xbe898a5d, 0x3f302227, 0x3f17544e, 0xbeb957fc, 0xbf3884f0,
         0x3e112a48, 0x3f7fffff, 0x3e1a0ad4, 0x3f58daba},
        {0x3f2c95ce, 0xbe89795c, 0x3f30240c, 0x3e96ff2a, 0xbf418a33, 0xbf159807,
         0x3da93190, 0x3f7fffff, 0x3d19a9a0, 0x3f29e934},
        {0x3f2ca2a2, 0xbe899f87, 0x3f301004, 0xbf0a6c00, 0x3ee8e2ba, 0x3f352733,
         0x3d59ae10, 0x3f7ffffe, 0x3eb158f2, 0x3ea6bfc0},
        {0x3f2c9cc8, 0xbe897658, 0x3f301dcc, 0xbe19d0db, 0xbf763e66, 0xbe69f7b9,
         0x3f63c90e, 0x3f7fffff, 0x3e8a49de, 0x3f6a831d}};
    for (auto const& bits : kSeen) {
        std::array<float, 10> v;
        for (size_t i = 0; i < v.size(); ++i) v[i] = std::bit_cast<float>(bits[i]);
        views.push_back({{v[0], v[1], v[2]}, {v[3], v[4], v[5]},
                         {std::bit_cast<float>(0x3f2c9a9fu), std::bit_cast<float>(0xbe89920cu),
                          std::bit_cast<float>(0x3f301a83u)}, {v[6], v[7], v[8], v[9]}});
    }
    return views;
}

struct Estimates {
    std::array<double, 3> sampled{}; // mean sample weight
    std::array<double, 3> value{};   // integral of the evaluated BSDF over the sphere
    double pdf = 0.0;                // integral of its density
    double worstPdf = 0.0;           // largest relative gap between sampled and evaluated density
    int scattered = 0;
};

Estimates Estimate(MDLMaterial& material, RayHit const& hit, int count)
{
    Estimates e;
    std::mt19937 generator(11);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    Material::PreparedShadingContext context;
    require(material.prepare(hit, context), "prepare failed");
    unsigned seed = 7;
    for (int i = 0; i < count; ++i) {
        context.hasXi = true;
        for (float& x : context.xi) x = uniform(generator);
        const BRDFSample s = material.samplePrepared(hit, seed, context);
        if (!s.scattered || s.null_event) continue;
        ++e.scattered;
        for (int c = 0; c < 3; ++c) e.sampled[c] += s.color[c];
        if (i % 16 == 0 && s.pdf > 1e-3f) {
            const BRDFEvaluation f = material.evaluatePrepared(hit, s.wi, context);
            e.worstPdf = std::max(e.worstPdf, std::abs(double(f.pdf) / s.pdf - 1.0));
        }
    }
    for (double& s : e.sampled) s /= count;
    // Uniform directions over the sphere.
    for (int i = 0; i < count; ++i) {
        const float z = 1.0f - 2.0f * uniform(generator), phi = float(2.0 * kPi) * uniform(generator);
        const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
        const BRDFEvaluation f =
            material.evaluatePrepared(hit, Float3(r * std::cos(phi), r * std::sin(phi), z), context);
        if (!f.valid) continue;
        for (int c = 0; c < 3; ++c) e.value[c] += f.value[c];
        e.pdf += f.pdf;
    }
    const double scale = 4.0 * kPi / count;
    for (double& v : e.value) v *= scale;
    e.pdf *= scale;
    return e;
}

std::string Document(std::string const& nodes)
{
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n" + nodes +
           "  <surface name=\"Surface\" type=\"surfaceshader\">\n"
           "    <input name=\"bsdf\" type=\"BSDF\" nodename=\"Hair\" />\n  </surface>\n"
           "  <surfacematerial name=\"PrismMaterial\" type=\"material\">\n"
           "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
           "  </surfacematerial>\n</materialx>\n";
}

// Constant roughness and absorption.
std::string Hair(std::string const& absorption, std::string const& roughness)
{
    return "  <chiang_hair_bsdf name=\"Hair\" type=\"BSDF\">\n"
           "    <input name=\"roughness_R\" type=\"vector2\" value=\"" + roughness + "\" />\n"
           "    <input name=\"roughness_TT\" type=\"vector2\" value=\"" + roughness + "\" />\n"
           "    <input name=\"roughness_TRT\" type=\"vector2\" value=\"" + roughness + "\" />\n"
           "    <input name=\"absorption_coefficient\" type=\"vector3\" value=\"" + absorption + "\" />\n"
           "  </chiang_hair_bsdf>\n";
}

// Roughness from chiang_hair_roughness and absorption from melanin.
std::string MelaninHair()
{
    return "  <chiang_hair_roughness name=\"Roughness\" type=\"multioutput\">\n"
           "    <input name=\"longitudinal\" type=\"float\" value=\"0.6\" />\n"
           "    <input name=\"azimuthal\" type=\"float\" value=\"0.6\" />\n"
           "    <input name=\"scale_TT\" type=\"float\" value=\"1\" />\n"
           "    <input name=\"scale_TRT\" type=\"float\" value=\"1\" />\n"
           "  </chiang_hair_roughness>\n"
           "  <deon_hair_absorption_from_melanin name=\"Melanin\" type=\"vector3\">\n"
           "    <input name=\"melanin_concentration\" type=\"float\" value=\"0.3\" />\n"
           "  </deon_hair_absorption_from_melanin>\n"
           "  <chiang_hair_bsdf name=\"Hair\" type=\"BSDF\">\n"
           "    <input name=\"roughness_R\" type=\"vector2\" nodename=\"Roughness\" output=\"roughness_R\" />\n"
           "    <input name=\"roughness_TT\" type=\"vector2\" nodename=\"Roughness\" output=\"roughness_TT\" />\n"
           "    <input name=\"roughness_TRT\" type=\"vector2\" nodename=\"Roughness\" output=\"roughness_TRT\" />\n"
           "    <input name=\"absorption_coefficient\" type=\"vector3\" nodename=\"Melanin\" />\n"
           "  </chiang_hair_bsdf>\n";
}

std::string DiffuseSurface()
{
    return "  <oren_nayar_diffuse_bsdf name=\"Hair\" type=\"BSDF\">\n"
           "    <input name=\"color\" type=\"color3\" value=\"0.8, 0.8, 0.8\" />\n"
           "  </oren_nayar_diffuse_bsdf>\n";
}

// Its own for each run: the tests of this program may run together.
struct ScratchDirectory {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("prism-hair-bsdf-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    ScratchDirectory() { std::filesystem::create_directories(path); }
    ~ScratchDirectory() { std::error_code ec; std::filesystem::remove_all(path, ec); }
};
} // namespace

int main(int argc, char** argv)
{
    const char* libraries = std::getenv("PRISM_MATERIALX_LIBRARY_PATH");
    const char* mdlPath = std::getenv("PRISM_MATERIALX_MDL");
    if (!libraries || !*libraries || !mdlPath || !*mdlPath) return 77;
    const bool verbose = argc > 1 && std::strcmp(argv[1], "-v") == 0;
    try {
        mdl::Context context;
        require(context.is_valid(), "MDL context initialization failed");
        const ScratchDirectory scratch;
        int serial = 0;
        auto compile = [&](std::string const& nodes) {
            const auto path = scratch.path / ("hair_" + std::to_string(serial++) + ".mtlx");
            { std::ofstream out(path); out << Document(nodes); }
            auto material = std::make_unique<MDLMaterial>(path.string(), context, libraries, mdlPath, Settings());
            require(material->is_valid(), "compile failed: " + path.string());
            return material;
        };
        if (argc > 2 && std::strcmp(argv[1], "--along-fibre") == 0) {
            const bool samples = std::strcmp(argv[2], "sample") == 0;
            int dropped = 0;
            for (const float roughness : {0.25f, 4.2f, 0.00001f}) {
                auto material = compile(Hair("0.05, 0.1, 0.2", std::to_string(roughness) + ", 0.3"));
                CallTimer timer(std::chrono::seconds(10));
                for (AlongView const& view : AlongViews()) {
                    if (samples) dropped += SampleAlongFibre(*material, roughness, view, timer);
                    else EvaluateNan(*material, roughness, view, timer);
                }
                std::printf("roughness %g: every call returned, %d samples dropped so far\n", roughness, dropped);
            }
            // None: libbsdf keeps the sine in range, and hair programs need no opt_level (BackendCompiler).
            require(!samples || dropped > 0, "some samples along the fibre are dropped");
            return 0;
        }
        int failures = 0;
        auto check = [&](bool condition, std::string const& message) {
            if (condition) return;
            std::fprintf(stderr, "FAILED: %s\n", message.c_str());
            ++failures;
        };

        auto white = compile(Hair("0, 0, 0", "0.3, 0.3"));
        auto absorbing = compile(Hair("0.2, 0.8, 2.0", "0.4, 0.5"));
        auto melanin = compile(MelaninHair());
        auto diffuse = compile(DiffuseSurface());
        check(white->hairBsdf() && absorbing->hairBsdf() && melanin->hairBsdf(), "hair materials have a hair BSDF");
        check(!diffuse->hairBsdf(), "a surface material has no hair BSDF");
        check(!white->reflectionOnly(), "a hair material is not reflection-only");

        // A mesh hit of a hair-only material: the empty surface scatters nothing.
        {
            const RayHit hit = FibreHit(20.0, 30.0, 10.0, false);
            Material::PreparedShadingContext prepared;
            require(white->prepare(hit, prepared), "prepare failed");
            unsigned seed = 3;
            int scattered = 0;
            for (int i = 0; i < 64; ++i) scattered += white->samplePrepared(hit, seed, prepared).scattered ? 1 : 0;
            check(scattered == 0, "a hair-only material scatters nothing at a mesh hit");
        }

        const int count = 200000;
        struct View { double elevation, azimuth, offset; };
        for (View const& view : {View{0.0, 30.0, 0.0}, View{30.0, 75.0, 40.0}, View{60.0, -20.0, -70.0}}) {
            const RayHit hit = FibreHit(view.elevation, view.azimuth, view.offset);
            const std::string at = "elevation " + std::to_string(int(view.elevation)) + ", offset " +
                                   std::to_string(int(view.offset));
            const Estimates w = Estimate(*white, hit, count);
            if (verbose)
                std::printf("white %s: sampled %.4f, value %.4f %.4f %.4f, pdf %.4f, pdf gap %.2e\n", at.c_str(),
                            w.sampled[0], w.value[0], w.value[1], w.value[2], w.pdf, w.worstPdf);
            check(w.scattered == count, "white " + at + ": every sample scatters");
            for (int c = 0; c < 3; ++c) {
                check(std::abs(w.sampled[c] - 1.0) < 0.01, "white " + at + ": sampled albedo is 1");
                check(std::abs(w.value[c] - 1.0) < 0.04, "white " + at + ": the BSDF integrates to 1 (" +
                                                              std::to_string(w.value[c]) + ")");
            }
            check(std::abs(w.pdf - 1.0) < 0.04, "white " + at + ": the pdf integrates to 1 (" +
                                                     std::to_string(w.pdf) + ")");
            check(w.worstPdf < 1e-3, "white " + at + ": sampled and evaluated densities agree");
            for (auto* material : {absorbing.get(), melanin.get()}) {
                const char* name = material == absorbing.get() ? "absorbing" : "melanin";
                const Estimates a = Estimate(*material, hit, count);
                if (verbose)
                    std::printf("%s %s: sampled %.4f %.4f %.4f, value %.4f %.4f %.4f, pdf %.4f, pdf gap %.2e\n",
                                name, at.c_str(), a.sampled[0], a.sampled[1], a.sampled[2], a.value[0], a.value[1],
                                a.value[2], a.pdf, a.worstPdf);
                check(std::abs(a.pdf - 1.0) < 0.04, std::string(name) + " " + at + ": the pdf integrates to 1");
                check(a.worstPdf < 1e-3, std::string(name) + " " + at + ": sampled and evaluated densities agree");
                for (int c = 0; c < 3; ++c) {
                    check(a.sampled[c] < 0.97, std::string(name) + " " + at + ": absorbs");
                    check(std::abs(a.sampled[c] - a.value[c]) < 0.03 * std::max(a.value[c], 0.1),
                          std::string(name) + " " + at + ": sampled weights match the evaluated BSDF (" +
                              std::to_string(a.sampled[c]) + " vs " + std::to_string(a.value[c]) + ")");
                }
            }
        }
        if (failures) {
            std::fprintf(stderr, "%d check(s) failed\n", failures);
            return 1;
        }
        std::printf("hair BSDF: all checks passed\n");
        return 0;
    } catch (std::exception const& error) {
        std::fprintf(stderr, "hair BSDF test failed: %s\n", error.what());
        return 1;
    }
}
