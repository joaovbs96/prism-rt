// MaterialX chiang_hair_bsdf through MDL's hair slot (df::chiang_hair_bsdf)
// on curve hits: the program has a hair function and other materials none;
// a white fibre (no absorption) reflects and transmits all light (white
// furnace: its pdf and its value integrate to 1 over the sphere); for an
// absorbing fibre the sampled weights average to the evaluated BSDF's
// integral; a mesh hit of a hair-only material scatters nothing. Roughness
// 0.3 and up keeps libbsdf's longitudinal term on its exact branch.
// -v prints every estimate.
#include "material/mdl/context.h"
#include "material/mdl/mdl_material.h"
#include "renderer/renderer_options.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string>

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

// A hit on a fibre along x: seen from `wo` (towards the viewer) at
// elevation `elevation` from the plane across the fibre and azimuth
// `azimuth`, on the tube where its normal is at `offset` from the azimuth.
RayHit FibreHit(double elevation, double azimuth, double offset, bool curve = true)
{
    const double e = elevation * kPi / 180.0, a = azimuth * kPi / 180.0, n = (azimuth + offset) * kPi / 180.0;
    const Float3 wo(float(std::sin(e)), float(std::cos(e) * std::cos(a)), float(std::cos(e) * std::sin(a)));
    const Float3 d = -wo.normalize();
    RTCRayHit raw{};
    raw.ray.org_x = wo.x(); raw.ray.org_y = wo.y(); raw.ray.org_z = wo.z();
    raw.ray.dir_x = d.x(); raw.ray.dir_y = d.y(); raw.ray.dir_z = d.z();
    raw.ray.tfar = 1.0f;
    raw.hit.Ng_x = 0.0f; raw.hit.Ng_y = float(std::cos(n)); raw.hit.Ng_z = float(std::sin(n));
    raw.hit.geomID = 0; raw.hit.primID = 0; raw.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
    RayHit hit(raw, nullptr, RTC_GEOMETRY_TYPE_USER);
    hit.n_s = hit.n;
    hit.tangent = Float3(1.0f, 0.0f, 0.0f);
    hit.u = hit.v = 0.5f;
    hit.curve = curve;
    return hit;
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
        const auto dir = std::filesystem::temp_directory_path() / "prism-hair-bsdf";
        std::filesystem::create_directories(dir);
        int serial = 0;
        auto compile = [&](std::string const& nodes) {
            const auto path = dir / ("hair_" + std::to_string(serial++) + ".mtlx");
            { std::ofstream out(path); out << Document(nodes); }
            auto material = std::make_unique<MDLMaterial>(path.string(), context, libraries, mdlPath, Settings());
            require(material->is_valid(), "compile failed: " + path.string());
            return material;
        };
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
