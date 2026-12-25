// Directional albedo (reflection + transmission) of smooth, non-absorbing
// dielectrics through the full MaterialX -> MDL -> native pipeline, sampled at
// a flat surface from outside (front face) and inside (back face). A smooth
// dielectric must return all the energy at every angle: R + T = 1, with
// R = Fresnel(theta) (1 under total internal reflection); tinted ones
// R = s Fresnel and T = t (1 - Fresnel). Covers DocumentLoader's dielectric
// repairs (docs/materialx_compatibility_details.md), and the head-on
// reflectance of rough reflection-only dielectrics.
#include "material/mdl/context.h"
#include "material/mdl/mdl_material.h"
#include "renderer/renderer_options.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void require(bool condition, std::string const& message)
{
    if (!condition) throw std::runtime_error(message);
}

// The documents' untagged colours are the tints the checks expect, so they
// are read as working-space values (the "working" untagged colour policy).
prism::MaterialSettings Settings()
{
    prism::MaterialSettings settings{prism::color::ColorManagement::Create({}),
                                     prism::RendererOptions::FromEnvironment().CacheRoot()};
    settings.untaggedColors = prism::color::UntaggedColorPolicy::MaterialsInWorkingSpace;
    return settings;
}

std::string Document(std::string const& body)
{
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n" + body +
           "  <surfacematerial name=\"PrismMaterial\" type=\"material\">\n"
           "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
           "  </surfacematerial>\n</materialx>\n";
}

std::string Shader(std::string const& node, std::string const& inputs)
{
    return "  <" + node + " name=\"Surface\" type=\"surfaceshader\">\n" + inputs + "  </" + node + ">\n";
}

std::string Input(std::string const& name, std::string const& type, std::string const& value)
{
    return "    <input name=\"" + name + "\" type=\"" + type + "\" value=\"" + value + "\" />\n";
}

// A hit on the plane z = 0 (normal +z) along d; d.z > 0 hits the back face.
RayHit Hit(Float3 d)
{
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

// Unpolarized Fresnel reflectance; cosI from the incident side, eta = n_t / n_i.
double Fresnel(double cosI, double eta)
{
    const double sin2T = (1.0 - cosI * cosI) / (eta * eta);
    if (sin2T >= 1.0) return 1.0;
    const double cosT = std::sqrt(1.0 - sin2T);
    const double rs = (cosI - eta * cosT) / (cosI + eta * cosT);
    const double rp = (eta * cosI - cosT) / (eta * cosI + cosT);
    return 0.5 * (rs * rs + rp * rp);
}

struct Albedo {
    double r = 0.0, t = 0.0;
    int nr = 0, nt = 0, delta = 0;
    double spread = 0.0; // largest angle (degrees) of a reflection from the mirror direction
};

Albedo Measure(MDLMaterial& material, RayHit const& hit, int count)
{
    Albedo a;
    // Stratified-free but well distributed sample points (the renderer's LCG
    // correlates consecutive dimensions).
    std::mt19937 generator(11);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    Material::PreparedShadingContext context;
    require(material.prepare(hit, context), "prepare failed");
    context.hasXi = true;
    unsigned seed = 11;
    for (int i = 0; i < count; ++i) {
        for (float& x : context.xi) x = uniform(generator);
        const BRDFSample b = material.samplePrepared(hit, seed, context);
        if (!b.scattered || b.null_event) continue;
        const double w = (double(b.color.x()) + b.color.y() + b.color.z()) / 3.0;
        const bool reflected = dot(b.wi, hit.n_g) >= 0.0f;
        (reflected ? a.r : a.t) += w;
        ++(reflected ? a.nr : a.nt);
        a.delta += b.delta;
        if (reflected) {
            const Float3 d = hit.d.normalize(), m = d - hit.n_g * (2.0f * dot(d, hit.n_g));
            a.spread = std::max(a.spread, std::acos(std::min(1.0, double(dot(m, b.wi.normalize())))) * 57.2958);
        }
    }
    a.r /= count;
    a.t /= count;
    return a;
}

// Whether evaluation agrees with sampling (next-event estimation weighs one
// against the other): the reflected and transmitted energy from evaluating
// directions drawn uniformly over the sphere against the samples' own, the
// integral of the evaluated density over the sphere, the largest differences
// between a sample's density and weight and those evaluated at its direction,
// and the energy a renderer gathers under a uniform white light it samples
// uniformly over the sphere, weighting each strategy by the power heuristic
// (1 when evaluation and sampling agree; the BSDF samples' weights take the
// densities evaluated at their directions, as in a render).
struct Consistency {
    double evaluated = 0.0, evaluatedT = 0.0, density = 0.0, pdfError = 0.0, weightError = 0.0, mis = 0.0;
};

Consistency Compare(MDLMaterial& material, RayHit const& hit, int count)
{
    Consistency c;
    std::mt19937 generator(23);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    Material::PreparedShadingContext context;
    require(material.prepare(hit, context), "prepare failed");
    context.hasXi = true;
    unsigned seed = 11;
    const double pi = 3.14159265358979, lightPdf = 1.0 / (4.0 * pi);
    auto heuristic = [](double a, double b) { return a * a / (a * a + b * b); };
    for (int i = 0; i < count; ++i) {
        const float z = 1.0f - 2.0f * uniform(generator), phi = float(2.0 * pi) * uniform(generator);
        const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
        const Float3 wi(r * std::cos(phi), r * std::sin(phi), z);
        const BRDFEvaluation e = material.evaluatePrepared(hit, wi, context);
        if (e.valid) {
            const double value = (double(e.value.x()) + e.value.y() + e.value.z()) / 3.0;
            (dot(wi, hit.n_g) >= 0.0f ? c.evaluated : c.evaluatedT) += value / lightPdf / count;
            c.density += double(e.pdf) / lightPdf / count;
            c.mis += value / lightPdf * heuristic(lightPdf, e.pdf) / count;
        }
        for (float& x : context.xi) x = uniform(generator);
        const BRDFSample b = material.samplePrepared(hit, seed, context);
        if (!b.scattered || b.null_event) continue;
        const double weight = (double(b.color.x()) + b.color.y() + b.color.z()) / 3.0;
        if (b.delta) {
            c.mis += weight / count;
            continue;
        }
        const BRDFEvaluation s = material.evaluatePrepared(hit, b.wi, context);
        c.mis += weight * heuristic(s.valid ? s.pdf : 0.0, lightPdf) / count;
        if (!s.valid || !(b.pdf > 0.0f)) continue;
        c.pdfError = std::max(c.pdfError, std::abs(double(s.pdf) / b.pdf - 1.0));
        for (int k = 0; k < 3; ++k)
            c.weightError = std::max(c.weightError, std::abs(double(s.value[k]) / s.pdf - double(b.color[k])));
    }
    return c;
}

// The largest difference between tinted glass and clear glass times the tints
// (of reflections and transmissions), sample by sample: a sample that took the
// colour of a part of the reflection would be right only in the mean. A rough
// lobe's multiple scattering, a reflection, takes both tints.
double TintError(MDLMaterial& tinted, MDLMaterial& clear, RayHit const& hit, Float3 reflection, Float3 transmission,
                 int count)
{
    std::mt19937 generator(17);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    Material::PreparedShadingContext contexts[2];
    require(tinted.prepare(hit, contexts[0]) && clear.prepare(hit, contexts[1]), "prepare failed");
    contexts[0].hasXi = contexts[1].hasXi = true;
    double error = 0.0;
    for (int i = 0; i < count; ++i) {
        for (int k = 0; k < 4; ++k) contexts[0].xi[k] = contexts[1].xi[k] = uniform(generator);
        unsigned seeds[2] = {11, 11};
        const BRDFSample a = tinted.samplePrepared(hit, seeds[0], contexts[0]);
        const BRDFSample b = clear.samplePrepared(hit, seeds[1], contexts[1]);
        require(a.scattered == b.scattered, "tinted glass absorbs where clear glass does not");
        if (!b.scattered) continue;
        const bool reflected = dot(b.wi, hit.n_g) >= 0.0f;
        double single = 0.0, multiple = 0.0;
        for (int k = 0; k < 3; ++k) {
            const double tint = reflected ? reflection[k] : transmission[k];
            single = std::max(single, std::abs(a.color[k] - b.color[k] * tint));
            multiple = std::max(multiple, std::abs(a.color[k] - b.color[k] * tint * transmission[k]));
            error = std::max(error, std::abs(double(a.wi[k]) - b.wi[k]));
        }
        error = std::max(error, reflected ? std::min(single, multiple) : single);
    }
    return error;
}

// The fraction of light that leaves a closed sphere entered at `degrees`: a
// chord keeps the incidence angle, so paths alternate between the plane's
// front face and back faces at the refracted angle. Refraction and total
// internal reflection must agree on one IOR, or paths are trapped inside.
double SphereEscape(MDLMaterial& material, double degrees, int paths)
{
    std::mt19937 generator(5);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    double escaped = 0.0;
    for (int p = 0; p < paths; ++p) {
        double weight = 1.0, cosine = std::cos(degrees * 3.14159265358979 / 180.0);
        bool front = true;
        for (int bounce = 0; bounce < 64 && weight > 0.0; ++bounce) {
            const double sine = std::sqrt(std::max(0.0, 1.0 - cosine * cosine));
            const RayHit hit = Hit(Float3(float(sine), 0.0f, float(front ? -cosine : cosine)).normalize());
            Material::PreparedShadingContext context;
            require(material.prepare(hit, context), "prepare failed");
            context.hasXi = true;
            for (float& x : context.xi) x = uniform(generator);
            unsigned seed = 3;
            const BRDFSample b = material.samplePrepared(hit, seed, context);
            if (!b.scattered) break;
            weight *= (double(b.color.x()) + b.color.y() + b.color.z()) / 3.0;
            // Up (+z) leaves: reflected from outside, transmitted from inside.
            if (b.wi.z() > 0.0f) {
                escaped += weight;
                break;
            }
            cosine = std::abs(double(b.wi.normalize().z()));
            front = false;
        }
    }
    return escaped / paths;
}
} // namespace

int main(int argc, char** argv)
{
    const char* libraries = std::getenv("PRISM_MATERIALX_LIBRARY_PATH");
    const char* mdlPath = std::getenv("PRISM_MATERIALX_MDL");
    if (!libraries || !*libraries || !mdlPath || !*mdlPath) return 77;
    // -v [case]: print every albedo (of one case).
    // -s [case]: survey other layered models (never fails; prints each angle
    // and the worst R + T per side).
    // -f file.mtlx: survey that document's first material.
    const char* file = argc > 2 && std::strcmp(argv[1], "-f") == 0 ? argv[2] : nullptr;
    const bool survey = file || (argc > 1 && std::strcmp(argv[1], "-s") == 0);
    const bool verbose = survey || (argc > 1 && std::strcmp(argv[1], "-v") == 0);
    const char* only = verbose && !file && argc > 2 ? argv[2] : nullptr;
    try {
        mdl::Context context;
        require(context.is_valid(), "MDL context initialization failed");
        // Per run: concurrent runs (ctest -j and -f surveys) must not share their documents.
        const auto dir = std::filesystem::temp_directory_path() /
                         ("prism-dielectric-albedo-" + std::to_string(std::random_device{}()));
        std::filesystem::create_directories(dir);
        const std::string glass = Input("base_weight", "float", "0") +
                                  Input("specular_roughness", "float", "0") +
                                  Input("specular_ior", "float", "1.5") +
                                  Input("transmission_weight", "float", "1");
        // check: R + T must be 1 (energy) and R must be the exact Fresnel
        // reflectance (within sampling noise); otherwise the case is only
        // reported with -v.
        // Tinted cases expect R = rtint * Fresnel and T = tint * (1 - Fresnel)
        // (mean tints).
        struct Case {
            const char* name;
            std::string body;
            bool energy, fresnel;
            double tint = 1.0, rtint = 1.0;
            // R + T and the sphere's escape: within this of 1 (libbsdf's rough
            // lobes compensate multiple scattering from tables, not exactly).
            double energyTolerance = 2e-3;
        };
        const std::string dielectric =
            "  <dielectric_bsdf name=\"Bsdf\" type=\"BSDF\">\n" + Input("ior", "float", "1.5") +
            Input("roughness", "vector2", "0, 0") + Input("scatter_mode", "string", "RT") +
            "  </dielectric_bsdf>\n  <surface name=\"Surface\" type=\"surfaceshader\">\n"
            "    <input name=\"bsdf\" type=\"BSDF\" nodename=\"Bsdf\" />\n  </surface>\n";
        const std::string rough = Input("base_weight", "float", "0") + Input("specular_roughness", "float", "0.3") +
                                  Input("specular_ior", "float", "1.5") + Input("transmission_weight", "float", "1");
        const std::string coat = Input("coat_weight", "float", "1") + Input("coat_roughness", "float", "0");
        const std::string tint = "0.5, 0.8, 0.9";
        const double tintMean = (0.5 + 0.8 + 0.9) / 3.0;
        const std::string ssGlass = Input("base", "float", "0") + Input("specular_roughness", "float", "0") +
                                    Input("specular_IOR", "float", "1.5") + Input("transmission", "float", "1");
        // A non-zero thickness: a closed glTF solid (thickness 0 is a thin wall).
        const std::string gltfGlass = Input("metallic", "float", "0") + Input("roughness", "float", "0") +
                                      Input("ior", "float", "1.5") + Input("transmission", "float", "1") +
                                      Input("thickness", "float", "1");
        auto bsdf = [](std::string const& nodes) {
            return nodes + "  <surface name=\"Surface\" type=\"surfaceshader\">\n"
                           "    <input name=\"bsdf\" type=\"BSDF\" nodename=\"Top\" />\n  </surface>\n";
        };
        auto node = [](std::string const& category, std::string const& name, std::string const& inputs) {
            return "  <" + category + " name=\"" + name + "\" type=\"BSDF\">\n" + inputs + "  </" + category + ">\n";
        };
        const Case cases[] = {
            {"dielectric_rt", dielectric, true, true},
            {"open_pbr", Shader("open_pbr_surface", glass), true, true},
            {"open_pbr_depth",
             Shader("open_pbr_surface", glass + Input("transmission_color", "color3", "0.5, 0.8, 0.9") +
                                            Input("transmission_depth", "float", "1")),
             true, true},
            {"open_pbr_rough", Shader("open_pbr_surface", rough), false, false},
            {"standard_surface",
             Shader("standard_surface", Input("base", "float", "0") + Input("specular_roughness", "float", "0") +
                                            Input("specular_IOR", "float", "1.5") + Input("transmission", "float", "1")),
             true, true},
            {"gltf_pbr", Shader("gltf_pbr", gltfGlass), true, true},
            // Smooth: tinted (prism_dielectric_split), thin films, smooth
            // coats (prism_fresnel_layer), thin walls, UsdPreviewSurface and
            // LamaDielectric. Thin walls and the standard_surface and glTF
            // coats reflect more or other than Fresnel's R; OpenPBR's coat of
            // the glass's IOR reflects once (Fresnel's R).
            {"open_pbr_tint_depth0",
             Shader("open_pbr_surface", glass + Input("transmission_color", "color3", tint)), true, true, tintMean},
            {"open_pbr_specular_tint",
             Shader("open_pbr_surface", glass + Input("specular_color", "color3", "1, 0.5, 0.5")), true, true, 1.0,
             2.0 / 3.0},
            {"standard_surface_tint",
             Shader("standard_surface", ssGlass + Input("transmission_color", "color3", tint)), true, true, tintMean},
            {"gltf_pbr_tint", Shader("gltf_pbr", gltfGlass + Input("base_color", "color3", tint)), true, true, tintMean},
            {"open_pbr_thin_film",
             Shader("open_pbr_surface", glass + Input("thin_film_weight", "float", "1") +
                                            Input("thin_film_thickness", "float", "0.5")),
             true, false},
            {"standard_surface_thin_film",
             Shader("standard_surface", ssGlass + Input("thin_film_thickness", "float", "500") +
                                            Input("thin_film_IOR", "float", "1.4")),
             true, false},
            {"gltf_pbr_iridescence",
             Shader("gltf_pbr", gltfGlass + Input("iridescence", "float", "1") +
                                    Input("iridescence_thickness", "float", "400")),
             true, false},
            {"open_pbr_coat_no_darkening",
             Shader("open_pbr_surface", glass + coat + Input("coat_darkening", "float", "0") +
                                            Input("coat_ior", "float", "1.5")),
             true, true},
            {"standard_surface_coat",
             Shader("standard_surface", ssGlass + Input("coat", "float", "1") + Input("coat_roughness", "float", "0")),
             true, false},
            {"gltf_pbr_clearcoat", Shader("gltf_pbr", gltfGlass + Input("clearcoat", "float", "1")), true, false},
            {"standard_surface_thin_walled",
             Shader("standard_surface", ssGlass + Input("thin_walled", "boolean", "true")), true, false},
            {"gltf_pbr_thin_walled",
             Shader("gltf_pbr", Input("metallic", "float", "0") + Input("roughness", "float", "0") +
                                    Input("ior", "float", "1.5") + Input("transmission", "float", "1")),
             true, false},
            // Rough thin walls (coupled into a thin-walled RT dielectric): R + T
            // 0.57 at 85 degrees for roughness 0.5 when uncoupled.
            {"open_pbr_thin_walled_rough",
             Shader("open_pbr_surface", rough + Input("geometry_thin_walled", "boolean", "true")), true, false, 1.0, 1.0, 0.01},
            {"standard_surface_thin_walled_rough",
             Shader("standard_surface", Input("base", "float", "0") + Input("specular_roughness", "float", "0.3") +
                                            Input("specular_IOR", "float", "1.5") + Input("transmission", "float", "1") +
                                            Input("thin_walled", "boolean", "true")),
             true, false, 1.0, 1.0, 0.01},
            {"gltf_pbr_thin_walled_rough",
             Shader("gltf_pbr", Input("metallic", "float", "0") + Input("roughness", "float", "0.3") +
                                    Input("ior", "float", "1.5") + Input("transmission", "float", "1")),
             true, false, 1.0, 1.0, 0.01},
            {"usd_preview_glass",
             Shader("UsdPreviewSurface", Input("opacity", "float", "0") + Input("roughness", "float", "0") +
                                             Input("ior", "float", "1.5")),
             true, true},
            {"lama_dielectric",
             bsdf(node("LamaDielectric", "Top", Input("fresnelMode", "integer", "1") + Input("IOR", "float", "1.5") +
                                                    Input("roughness", "float", "0"))),
             true, true},
            {"lama_generalized_schlick",
             bsdf(node("LamaGeneralizedSchlick", "Top", Input("roughness", "float", "0"))), true, true},
            // Not repaired (docs/materialx_compatibility_details.md): coat darkening.
            {"open_pbr_coat", Shader("open_pbr_surface", glass + coat), false, false},
        };
        // Survey (-s): configurations outside the repair or only partly
        // repaired, rough ones, and opaque surfaces.
        auto link = [](std::string const& name, std::string const& node) {
            return "    <input name=\"" + name + "\" type=\"BSDF\" nodename=\"" + node + "\" />\n";
        };
        // A specular_color of 0.9999 is a tint: it takes prism_dielectric_split.
        const std::string dodge = Input("specular_color", "color3", "0.9999, 0.9999, 0.9999");
        const std::string transmitT = Input("ior", "float", "1.5") + Input("roughness", "vector2", "0, 0") +
                                      Input("scatter_mode", "string", "T");
        const Case surveyCases[] = {
            {"open_pbr_unrepaired", Shader("open_pbr_surface", glass + dodge), false, false},
            {"open_pbr_rough_unrepaired", Shader("open_pbr_surface", rough + dodge), false, false},
            {"open_pbr_tint_rough", Shader("open_pbr_surface", rough + Input("transmission_color", "color3", tint)),
             false, false, tintMean},
            {"open_pbr_specular_tint_rough",
             Shader("open_pbr_surface", rough + Input("specular_color", "color3", "1, 0.5, 0.5")), false, false, 1.0,
             2.0 / 3.0},
            {"open_pbr_thin_film_rough",
             Shader("open_pbr_surface", rough + Input("thin_film_weight", "float", "1") +
                                            Input("thin_film_thickness", "float", "0.5")),
             false, false},
            {"open_pbr_thin_film_tint",
             Shader("open_pbr_surface", glass + Input("thin_film_weight", "float", "1") +
                                            Input("thin_film_thickness", "float", "0.5") +
                                            Input("transmission_color", "color3", tint)),
             false, false, tintMean},
            // Half a coat of the glass's IOR: R + T 1, R near Fresnel's.
            {"open_pbr_coat_half",
             Shader("open_pbr_surface", glass + Input("coat_weight", "float", "0.5") +
                                            Input("coat_roughness", "float", "0") +
                                            Input("coat_darkening", "float", "0") + Input("coat_ior", "float", "1.5")),
             false, false},
            // Coat IOR 1.6 (the default) over glass of 1.5: not repaired.
            {"open_pbr_coat_ior",
             Shader("open_pbr_surface", glass + coat + Input("coat_darkening", "float", "0")), false, false},
            {"open_pbr_coat_rough",
             Shader("open_pbr_surface", glass + Input("coat_weight", "float", "1") +
                                            Input("coat_roughness", "float", "0.3") +
                                            Input("coat_darkening", "float", "0")),
             false, false},
            {"open_pbr_thin_walled",
             Shader("open_pbr_surface", glass + Input("geometry_thin_walled", "boolean", "true")), false, false},
            {"open_pbr_fuzz", Shader("open_pbr_surface", glass + Input("fuzz_weight", "float", "1")), false, false},
            {"open_pbr_opaque_white",
             Shader("open_pbr_surface",
                    Input("base_color", "color3", "1, 1, 1") + Input("specular_roughness", "float", "0")),
             false, false},
            {"open_pbr_opaque_white_rough",
             Shader("open_pbr_surface",
                    Input("base_color", "color3", "1, 1, 1") + Input("specular_roughness", "float", "0.3")),
             false, false},
            {"standard_surface_unrepaired", Shader("standard_surface", ssGlass + dodge), false, false},
            {"standard_surface_tint_rough",
             Shader("standard_surface", Input("base", "float", "0") + Input("specular_roughness", "float", "0.3") +
                                            Input("specular_IOR", "float", "1.5") + Input("transmission", "float", "1") +
                                            Input("transmission_color", "color3", tint)),
             false, false, tintMean},
            {"standard_surface_sheen", Shader("standard_surface", ssGlass + Input("sheen", "float", "1")), false, false},
            {"standard_surface_opaque_white",
             Shader("standard_surface", Input("base", "float", "1") + Input("base_color", "color3", "1, 1, 1") +
                                            Input("specular_roughness", "float", "0")),
             false, false},
            {"standard_surface_opaque_white_rough",
             Shader("standard_surface", Input("base", "float", "1") + Input("base_color", "color3", "1, 1, 1") +
                                            Input("specular_roughness", "float", "0.3")),
             false, false},
            {"gltf_pbr_sheen",
             Shader("gltf_pbr", gltfGlass + Input("sheen_color", "color3", "1, 1, 1") +
                                    Input("sheen_roughness", "float", "0.3")),
             false, false},
            {"usd_preview_glass_rough",
             Shader("UsdPreviewSurface", Input("opacity", "float", "0") + Input("roughness", "float", "0.3") +
                                             Input("ior", "float", "1.5")),
             false, false},
            {"usd_preview_half_opacity",
             Shader("UsdPreviewSurface", Input("opacity", "float", "0.5") + Input("roughness", "float", "0") +
                                             Input("diffuseColor", "color3", "1, 1, 1") + Input("ior", "float", "1.5")),
             false, false},
            {"disney_glass",
             Shader("disney_principled", Input("baseColor", "color3", "1, 1, 1") + Input("roughness", "float", "0") +
                                             Input("specTrans", "float", "1") + Input("ior", "float", "1.5")),
             false, false},
            {"lama_dielectric_rough",
             bsdf(node("LamaDielectric", "Top", Input("fresnelMode", "integer", "1") + Input("IOR", "float", "1.5") +
                                                    Input("roughness", "float", "0.3"))),
             false, false},
            {"lama_generalized_schlick_tinted",
             bsdf(node("LamaGeneralizedSchlick", "Top", Input("roughness", "float", "0") +
                                                            Input("reflectionTint", "color3", "1, 0.5, 0.5"))),
             false, false},
            {"schlick_r_over_dielectric_t",
             bsdf(node("dielectric_bsdf", "Trans", transmitT) +
                  node("generalized_schlick_bsdf", "Refl",
                       Input("color0", "color3", "0.04, 0.04, 0.04") + Input("roughness", "vector2", "0, 0")) +
                  node("layer", "Top", link("top", "Refl") + link("base", "Trans"))),
             false, false},
            {"sheen_over_dielectric_rt",
             bsdf(node("dielectric_bsdf", "Glass",
                       Input("ior", "float", "1.5") + Input("roughness", "vector2", "0, 0") +
                           Input("scatter_mode", "string", "RT")) +
                  node("sheen_bsdf", "Sheen", Input("roughness", "float", "0.3")) +
                  node("layer", "Top", link("top", "Sheen") + link("base", "Glass"))),
             false, false},
        };
        const int count = 20000;
        const std::vector<double> angles =
            survey ? std::vector<double>{0.0, 20.0, 30.0, 40.0, 41.0, 50.0, 60.0, 75.0, 85.0}
                   : std::vector<double>{0.0, 20.0, 40.0, 60.0, 75.0, 85.0};
        std::vector<Case const*> selected;
        std::string fileBody;
        Case fileCase{"file", "", false, false};
        if (file) {
            std::ifstream in(file);
            fileBody.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            require(!fileBody.empty(), std::string("cannot read ") + file);
            selected.push_back(&fileCase);
        } else if (survey)
            for (auto const& test : surveyCases) selected.push_back(&test);
        if (!file)
            for (auto const& test : cases) selected.push_back(&test);
        int failures = 0;
        for (Case const* entry : selected) {
            auto const& test = *entry;
            if (only && std::strcmp(only, test.name) != 0) continue;
            const auto path = dir / (std::string(test.name) + ".mtlx");
            { std::ofstream out(path); out << (entry == &fileCase ? fileBody : Document(test.body)); }
            MDLMaterial material(path.string(), context, libraries, mdlPath, Settings());
            require(material.is_valid(), std::string("compile failed: ") + test.name);
            if (file) {
                Material::PreparedShadingContext context;
                const RayHit hit = Hit(Float3(0.0f, 0.0f, -1.0f));
                require(material.prepare(hit, context), "prepare failed");
                const auto medium = material.medium(hit, context);
                std::printf("medium: %s", medium ? "" : "none\n");
                if (medium)
                    std::printf("absorption %.4f %.4f %.4f scattering %.4f %.4f %.4f\n", medium->absorption.x(),
                                medium->absorption.y(), medium->absorption.z(), medium->scattering.x(),
                                medium->scattering.y(), medium->scattering.z());
            }
            for (bool front : {true, false}) {
                double worst = 2.0, worstAngle = 0.0;
                for (double degrees : angles) {
                    const double theta = degrees * 3.14159265358979 / 180.0;
                    const Float3 d(float(std::sin(theta)), 0.0f, float(front ? -std::cos(theta) : std::cos(theta)));
                    const RayHit hit = Hit(d.normalize());
                    require(hit.front_face == front, std::string(test.name) + ": wrong side");
                    const Albedo a = Measure(material, hit, count);
                    const double fresnel = Fresnel(std::cos(theta), front ? 1.5 : 1.0 / 1.5);
                    // R is a binomial fraction (each sample weighs 1): 4 sigma.
                    // Tinted cases pick lobes by their tints, a binomial
                    // fraction too (at most 4 sigma = 0.014).
                    const bool tinted = test.tint != 1.0 || test.rtint != 1.0;
                    const double noise = 4.0 * std::sqrt(fresnel * (1.0 - fresnel) / count) + (tinted ? 4.0 * std::sqrt(0.25 / count) : 1e-3);
                    const double expected = test.rtint * fresnel + test.tint * (1.0 - fresnel);
                    const bool energyOk =
                        std::abs(a.r + a.t - (tinted ? expected : 1.0)) <= (tinted ? 4.0 * std::sqrt(0.25 / count) + 1e-3 : test.energyTolerance);
                    const bool fresnelOk = std::abs(a.r - test.rtint * fresnel) <= noise;
                    const bool ok = (!test.energy || energyOk) && (!test.fresnel || fresnelOk);
                    if (verbose || !ok)
                        std::printf("%-26s %s %2.0f deg: R %.4f T %.4f R+T %.4f (Fresnel R %.4f%s)%s\n", test.name,
                                    front ? "outside" : "inside ", degrees, a.r, a.t, a.r + a.t, fresnel,
                                    tinted ? (" expected R+T " + std::to_string(expected).substr(0, 6)).c_str() : "",
                                    ok ? "" : "  FAIL");
                    // How the energy is spread over the samples: few heavy
                    // ones are noise in a render (lobe selection).
                    if (survey)
                        std::printf("%-26s          scattering samples %.3f, mean weight %.3f\n", "",
                                    double(a.nr + a.nt) / count, (a.r + a.t) * count / std::max(1, a.nr + a.nt));
                    if (survey) {
                        const Consistency c = Compare(material, hit, count);
                        std::printf("%-26s          evaluated R %.4f T %.4f, density integral %.4f, largest "
                                    "sample/evaluate difference: density %.3g, weight %.3g; with a uniform "
                                    "light %.4f\n",
                                    "", c.evaluated, c.evaluatedT, c.density, c.pdfError, c.weightError, c.mis);
                    }
                    if (!ok && !survey) ++failures;
                    // Tinted: R + T relative to the expected R + T.
                    const double kept = (a.r + a.t) / (tinted ? expected : 1.0);
                    if (kept < worst) worst = kept, worstAngle = degrees;
                }
                if (survey)
                    std::printf("SUMMARY %-28s %s worst R+T %.4f at %2.0f deg%s\n", test.name,
                                front ? "outside" : "inside ", worst, worstAngle,
                                test.tint != 1.0 || test.rtint != 1.0 ? " (of the expected)" : "");
            }
            // Light entering a closed sphere must leave it (untinted cases).
            if (test.tint == 1.0 && test.rtint == 1.0) {
                double worst = 2.0, worstAngle = 0.0;
                for (double degrees : {0.0, 40.0, 60.0, 75.0, 85.0}) {
                    const double escaped = SphereEscape(material, degrees, 4000);
                    const bool ok = !test.energy || escaped >= 1.0 - test.energyTolerance;
                    if (verbose || !ok)
                        std::printf("%-26s sphere  %2.0f deg: escaped %.4f%s\n", test.name, degrees, escaped,
                                    ok ? "" : "  FAIL");
                    if (!ok && !survey) ++failures;
                    if (escaped < worst) worst = escaped, worstAngle = degrees;
                }
                if (survey)
                    std::printf("SUMMARY %-28s sphere  escaped %.4f at %2.0f deg\n", test.name, worst, worstAngle);
            }
        }
        // Tinted glass is clear glass times its tints in every sample.
        if (!file && !survey && (!only || std::strcmp(only, "tint_samples") == 0)) {
            const std::string green = "0.6, 1, 0.6", half = "0.5, 1, 0.5";
            for (const char* roughness : {"0", "0.3"}) {
                const std::string base = Input("specular_roughness", "float", roughness);
                const std::string openPbr = Input("base_weight", "float", "0") + base +
                                            Input("specular_ior", "float", "1.5") +
                                            Input("transmission_weight", "float", "1");
                const std::string standard = Input("base", "float", "0") + base +
                                             Input("specular_IOR", "float", "1.5") + Input("transmission", "float", "1");
                const std::string gltf = Input("metallic", "float", "0") + Input("roughness", "float", roughness) +
                                         Input("ior", "float", "1.5") + Input("transmission", "float", "1") +
                                         Input("thickness", "float", "1");
                const struct {
                    const char* name;
                    std::string node, inputs, tint;
                    Float3 reflection, transmission;
                } glasses[] = {
                    {"open_pbr transmission", "open_pbr_surface", openPbr, Input("transmission_color", "color3", green),
                     Float3(1.0f), Float3(0.6f, 1.0f, 0.6f)},
                    {"open_pbr specular", "open_pbr_surface", openPbr, Input("specular_color", "color3", half),
                     Float3(0.5f, 1.0f, 0.5f), Float3(1.0f)},
                    {"standard_surface", "standard_surface", standard, Input("transmission_color", "color3", green),
                     Float3(1.0f), Float3(0.6f, 1.0f, 0.6f)},
                    {"gltf_pbr", "gltf_pbr", gltf, Input("base_color", "color3", green), Float3(1.0f),
                     Float3(0.6f, 1.0f, 0.6f)},
                };
                for (auto const& glass : glasses) {
                    const auto load = [&](const char* name, std::string const& inputs) {
                        const auto path = dir / (std::string("tint_samples_") + name + ".mtlx");
                        { std::ofstream out(path); out << Document(Shader(glass.node, inputs)); }
                        return std::make_unique<MDLMaterial>(path.string(), context, libraries, mdlPath, Settings());
                    };
                    const auto tinted = load("tinted", glass.inputs + glass.tint), clear = load("clear", glass.inputs);
                    require(tinted->is_valid() && clear->is_valid(), std::string("compile failed: ") + glass.name);
                    for (const float cosine : {-0.9f, -0.3f, 0.9f, 0.3f}) {
                        const RayHit hit = Hit(Float3(std::sqrt(1.0f - cosine * cosine), 0.0f, cosine));
                        const double error = TintError(*tinted, *clear, hit, glass.reflection, glass.transmission, 2000);
                        const bool ok = error < 1e-4;
                        if (verbose || !ok)
                            std::printf("tint_samples: %s, roughness %s, cosine %.1f: largest difference %.3g%s\n",
                                        glass.name, roughness, cosine, error, ok ? "" : "  FAIL");
                        if (!ok) ++failures;
                    }
                }
            }
        }
        // The density an evaluation reports for MIS agrees with the sample's at the sampled
        // directions, for rough metals whose microfacet lobe has a multiple-scattering part
        // (libbsdf's evaluate functions report that part's density without its cosine; the
        // material reports the generated pdf function's).
        if (!file && !survey) {
            const std::string metal = Input("specular_roughness", "float", "1");
            const struct {
                const char* name;
                std::string body;
            } metals[] = {
                {"rough_metal_standard_surface",
                 Shader("standard_surface", Input("base", "float", "1") +
                                                Input("base_color", "color3", "0.95, 0.95, 0.95") +
                                                Input("metalness", "float", "1") + metal)},
                {"rough_metal_open_pbr", Shader("open_pbr_surface", Input("base_color", "color3", "0.95, 0.95, 0.95") +
                                                                        Input("base_metalness", "float", "1") + metal)},
            };
            for (auto const& m : metals) {
                if (only && std::strcmp(only, m.name) != 0) continue;
                const auto path = dir / (std::string(m.name) + ".mtlx");
                { std::ofstream out(path); out << Document(m.body); }
                MDLMaterial material(path.string(), context, libraries, mdlPath, Settings());
                require(material.is_valid(), std::string("compile failed: ") + m.name);
                for (double degrees : {0.0, 45.0, 75.0}) {
                    const double theta = degrees * 3.14159265358979 / 180.0;
                    const RayHit hit = Hit(Float3(float(std::sin(theta)), 0.0f, float(-std::cos(theta))).normalize());
                    const Consistency c = Compare(material, hit, 4000);
                    const bool ok = c.pdfError < 1e-3;
                    if (verbose || !ok)
                        std::printf("%-30s %2.0f deg: largest sample/evaluate density difference %.3g%s\n", m.name,
                                    degrees, c.pdfError, ok ? "" : "  FAIL");
                    if (!ok) ++failures;
                }
            }
        }
        // Rough reflection-only dielectrics (the rough-dielectric-reflection repair): head-on,
        // the reflectance of a rough dielectric interface of IOR 1.5 (random walk of Heitz et al.
        // 2016: 0.0361, 0.0301, 0.0234 at alpha 0.316, 0.5, 0.7) within 5%; without the repair the
        // library's F0 (0.040) at every roughness. At 85 degrees the repair reflects more than the
        // library, whose curve falls short there.
        if (!file && !survey && (!only || std::strcmp(only, "rough_reflection") == 0)) {
            const struct {
                const char* alpha;
                double truth;
            } rough[] = {{"0.316", 0.0361}, {"0.5", 0.0301}, {"0.7", 0.0234}};
            for (auto const& r : rough) {
                const std::string body =
                    "  <dielectric_bsdf name=\"Bsdf\" type=\"BSDF\">\n" + Input("ior", "float", "1.5") +
                    Input("roughness", "vector2", std::string(r.alpha) + ", " + r.alpha) +
                    Input("scatter_mode", "string", "R") +
                    "  </dielectric_bsdf>\n  <surface name=\"Surface\" type=\"surfaceshader\">\n"
                    "    <input name=\"bsdf\" type=\"BSDF\" nodename=\"Bsdf\" />\n  </surface>\n";
                double grazing[2] = {};
                for (bool repaired : {true, false}) {
                    const auto path = dir / (std::string("rough_reflection_") + r.alpha + (repaired ? "" : "_stock") +
                                             ".mtlx");
                    { std::ofstream out(path); out << Document(body); }
                    prism::MaterialSettings settings = Settings();
                    if (!repaired) settings.materialxRepairs = "-rough-dielectric-reflection";
                    MDLMaterial material(path.string(), context, libraries, mdlPath, settings);
                    require(material.is_valid(), std::string("compile failed: rough reflection ") + r.alpha);
                    const Albedo head = Measure(material, Hit(Float3(0.0f, 0.0f, -1.0f)), count);
                    const double theta = 85.0 * 3.14159265358979 / 180.0;
                    grazing[repaired ? 0 : 1] =
                        Measure(material, Hit(Float3(float(std::sin(theta)), 0.0f, float(-std::cos(theta))).normalize()),
                                count)
                            .r;
                    const double expected = repaired ? r.truth : 0.04;
                    const double tolerance = repaired ? 0.05 * r.truth : 1e-3;
                    const bool ok = std::abs(head.r - expected) <= tolerance && head.t == 0.0;
                    if (verbose || !ok)
                        std::printf("rough_reflection alpha %-5s %s  0 deg: R %.4f (expected %.4f)%s\n", r.alpha,
                                    repaired ? "repaired" : "stock   ", head.r, expected, ok ? "" : "  FAIL");
                    if (!ok) ++failures;
                }
                const bool ok = grazing[0] > grazing[1];
                if (verbose || !ok)
                    std::printf("rough_reflection alpha %-5s 85 deg: R %.4f repaired, %.4f stock%s\n", r.alpha,
                                grazing[0], grazing[1], ok ? "" : "  FAIL");
                if (!ok) ++failures;
            }
        }
        std::filesystem::remove_all(dir);
        require(failures == 0, std::to_string(failures) + " directional albedos or densities off");
    } catch (std::exception const& e) {
        std::fprintf(stderr, "FAILED: %s\n", e.what());
        return 1;
    }
    std::printf("dielectric albedo ok\n");
    return 0;
}
