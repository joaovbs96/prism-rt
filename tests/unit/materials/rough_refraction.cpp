// Rough refraction at a flat surface: its value straight through against the closed form (Walter et al. 2007,
// equation 21), entering and leaving, against air and a liquid; its value and density integrated against the
// samples; and each sample's density against the evaluated one, also beside diffuse transmission.
#include "../scoped_cache_dir.h"
#include "material/mdl/context.h"
#include "material/mdl/mdl_material.h"
#include "renderer/renderer_options.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kAlpha = 0.3, kIor = 1.5;
int gFailures = 0;

double Mean(Color3 const& c) { return (double(c.x()) + c.y() + c.z()) / 3.0; }

void Check(const char* name, double value, double expected, double tolerance)
{
    const bool pass = std::abs(value / expected - 1.0) <= tolerance;
    std::printf("%s%s: %.5f, expected %.5f\n", pass ? "" : "FAIL: ", name, value, expected);
    gFailures += pass ? 0 : 1;
}

// `body` defines the BSDF node Glass.
std::string Document(std::string const& body, bool thin)
{
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n" + body +
           "  <surface name=\"Surface\" type=\"surfaceshader\">\n"
           "    <input name=\"bsdf\" type=\"BSDF\" nodename=\"Glass\" />\n"
           "    <input name=\"thin_walled\" type=\"boolean\" value=\"" + (thin ? "true" : "false") + "\" />\n"
           "  </surface>\n"
           "  <surfacematerial name=\"PrismMaterial\" type=\"material\">\n"
           "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
           "  </surfacematerial>\n</materialx>\n";
}

std::string Dielectric(const char* name)
{
    return std::string("  <dielectric_bsdf name=\"") + name + "\" type=\"BSDF\">\n"
           "    <input name=\"roughness\" type=\"vector2\" value=\"0.3, 0.3\" />\n"
           "    <input name=\"ior\" type=\"float\" value=\"1.5\" />\n"
           "    <input name=\"scatter_mode\" type=\"string\" value=\"RT\" />\n  </dielectric_bsdf>\n";
}

// The plane z = 0, seen from the front (d.z < 0) or from inside.
RayHit Hit(Float3 d)
{
    RTCRayHit raw{};
    raw.ray.org_x = -d.x(); raw.ray.org_y = -d.y(); raw.ray.org_z = -d.z();
    raw.ray.dir_x = d.x(); raw.ray.dir_y = d.y(); raw.ray.dir_z = d.z();
    raw.ray.tfar = 1.0f;
    raw.hit.Ng_z = 1.0f;
    raw.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
    RayHit hit(raw, nullptr, RTC_GEOMETRY_TYPE_USER);
    hit.n_s = hit.n;
    hit.tangent = Float3(1.0f, 0.0f, 0.0f);
    hit.u = hit.v = 0.5f;
    return hit;
}

void Prepare(MDLMaterial& material, RayHit const& hit, Material::PreparedShadingContext& context, float outsideIor)
{
    material.prepare(hit, context);
    context.outsideIor = outsideIor;
    context.hasXi = context.misDensity = true;
}

// Along the normal: the BSDF times cosine is (1 - F) D n2^2 / (n1 - n2)^2.
void Straight(const char* name, MDLMaterial& material, bool leaving, double outside)
{
    const Float3 d(0.0f, 0.0f, leaving ? 1.0f : -1.0f);
    const RayHit hit = Hit(d);
    Material::PreparedShadingContext context;
    Prepare(material, hit, context, float(outside));
    const double n1 = leaving ? kIor : outside, n2 = leaving ? outside : kIor;
    const double f = (n1 - n2) / (n1 + n2), peak = (1.0 - f * f) / (kPi * kAlpha * kAlpha);
    const double expected = peak * n2 * n2 / ((n1 - n2) * (n1 - n2));
    const double value = Mean(material.evaluatePrepared(hit, d, context).value);
    Check(name, value, expected, 2e-3);
    if (n2 > 1.0 && std::abs(value / (expected * n2 * n2) - 1.0) <= 2e-3)
        std::printf("  The MDL SDK now has the square of the far side's IOR itself: remove RefractionScale "
                    "(mdl_material_shading.h) and gpu_mdl_refraction_scale (gpu_mdl_shading.hlsl).\n");
}

void Sampled(std::string const& name, MDLMaterial& material, double degrees, float outside, bool density)
{
    const double t = degrees * kPi / 180.0;
    const Float3 d(float(std::sin(t)), 0.0f, float(-std::cos(t)));
    const RayHit hit = Hit(d);
    Material::PreparedShadingContext context;
    Prepare(material, hit, context, outside);
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> uniform(0.0, 1.0);
    unsigned seed = 3;
    constexpr int kSamples = 100000, kDirections = 400000;
    double weight = 0.0, value = 0.0, pdf = 0.0;
    int refracted = 0, mismatches = 0;
    for (int i = 0; i < kSamples; ++i) {
        for (float& x : context.xi) x = float(std::min(uniform(rng), 0.99999994));
        const BRDFSample s = material.samplePrepared(hit, seed, context);
        if (!s.scattered || s.wi.z() >= 0.0f) continue;
        ++refracted;
        weight += Mean(s.color);
        const BRDFEvaluation e = material.evaluatePrepared(hit, s.wi, context);
        if (!e.valid || std::abs(e.pdf - s.pdf) > 0.01f * s.pdf) ++mismatches;
    }
    for (int i = 0; i < kDirections; ++i) {
        const double z = -uniform(rng), phi = 2.0 * kPi * uniform(rng), r = std::sqrt(1.0 - z * z);
        const BRDFEvaluation e = material.evaluatePrepared(
            hit, Float3(float(r * std::cos(phi)), float(r * std::sin(phi)), float(z)), context);
        value += Mean(e.value);
        pdf += e.pdf;
    }
    const double solidAngle = 2.0 * kPi / kDirections;
    Check((name + ", refracted light").c_str(), value * solidAngle, weight / kSamples, 0.03);
    if (density) Check((name + ", density").c_str(), pdf * solidAngle, double(refracted) / kSamples, 0.03);
    if (mismatches > refracted / 1000) {
        std::printf("FAIL: %s: %d of %d samples report another density than evaluated\n", name.c_str(), mismatches, refracted);
        ++gFailures;
    }
}
} // namespace

int main()
{
    const char* libraries = std::getenv("PRISM_MATERIALX_LIBRARY_PATH");
    const char* mdlPath = std::getenv("PRISM_MATERIALX_MDL");
    if (!libraries || !*libraries || !mdlPath || !*mdlPath) return 77;
    try {
        mdl::Context context;
        const ScopedCacheDir scratch("rough-refraction", false);
        prism::MaterialSettings settings{prism::color::ColorManagement::Create({}),
                                         prism::RendererOptions::FromEnvironment().CacheRoot()};
        auto compile = [&](const char* name, std::string const& document) {
            const auto path = scratch.path() / (std::string(name) + ".mtlx");
            { std::ofstream out(path); out << document; }
            auto material = std::make_unique<MDLMaterial>(path.string(), context, libraries, mdlPath, settings);
            if (!material->is_valid()) throw std::runtime_error(std::string("compile failed: ") + name);
            return material;
        };
        const auto solid = compile("solid", Document(Dielectric("Glass"), false));
        Straight("air to glass", *solid, false, 1.0);
        Straight("glass to air", *solid, true, 1.0);
        Straight("liquid to glass", *solid, false, 1.33);
        Straight("glass to liquid", *solid, true, 1.33);
        Sampled("air to glass", *solid, 0.0, 1.0f, true);
        Sampled("air to glass at 60 degrees", *solid, 60.0, 1.0f, true);

        const auto mixed = compile("mixed", Document(
            Dielectric("Refraction") +
            "  <translucent_bsdf name=\"Diffuse\" type=\"BSDF\">\n"
            "    <input name=\"color\" type=\"color3\" value=\"0.8, 0.8, 0.8\" />\n  </translucent_bsdf>\n"
            "  <mix name=\"Glass\" type=\"BSDF\">\n"
            "    <input name=\"fg\" type=\"BSDF\" nodename=\"Refraction\" />\n"
            "    <input name=\"bg\" type=\"BSDF\" nodename=\"Diffuse\" />\n"
            "    <input name=\"mix\" type=\"float\" value=\"0.5\" />\n  </mix>\n", false));
        Sampled("glass beside diffuse transmission", *mixed, 0.0, 1.0f, false);

        const auto thin = compile("thin", Document(Dielectric("Glass"), true));
        const RayHit hit = Hit(Float3(0.0f, 0.0f, -1.0f));
        Material::PreparedShadingContext shading;
        Prepare(*thin, hit, shading, 1.0f);
        Check("thin wall", Mean(thin->evaluatePrepared(hit, Float3(0.0f, 0.0f, -1.0f), shading).value),
              0.96 / (4.0 * kPi * kAlpha * kAlpha), 2e-3);
    } catch (std::exception const& e) {
        std::fprintf(stderr, "FAILED: %s\n", e.what());
        return 1;
    }
    return gFailures == 0 ? 0 : 1;
}
