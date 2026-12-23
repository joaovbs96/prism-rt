// Consistency of a compiled material's BSDF sample, evaluate and pdf
// functions, through the full MaterialX -> MDL -> native pipeline, at a flat
// surface seen from several outgoing directions. Multiple importance sampling
// combines the three, so they must agree:
// - the density a sample reports is the pdf function's at its direction;
// - the sample weights' mean (the directional albedo as the sampler sees it)
//   is the integral of the evaluated value (BSDF times cosine);
// - a one-sample mixture of the BSDF sampler and a cosine sampler, weighted
//   with the pdf function, and the two-sample power-heuristic combination
//   NEE uses, both give that albedo;
// - a state built for another hit in between changes nothing;
// - two mapped normals at a smoothed corner (-m), where the interpolated
//   normal faces away from the viewer or the light, scatter as on the flat
//   triangle;
// - at a leaning interpolated normal nothing is transmitted between it and
//   the triangle, sampled or evaluated.
// Integrals over the sphere use a defensive mixture of cones about the
// mirror direction, a cosine and a uniform density (exact densities).
// The pdf function need not integrate to one: libbsdf's multiple-scattering
// microfacet sampler accepts a single-scattering sample with the probability
// of its weight, so its directions do not have the pdf function's density;
// MIS only needs every strategy to weigh with the same function.
//
// The checks run with the state's shading normal equal to its geometric one,
// as the renderer passes them, and the material's own normal either the same
// or tilted (-m degrees, a normal map's): MDLMaterial then calls the BSDF
// with that normal as the geometric one and keeps directions on the same
// side of both surfaces, so sample, evaluate and pdf describe one BSDF.
// With the state's shading normal tilted (-t degrees) they only print: libbsdf absorbs a
// single-scattering sample reflected below the geometric surface, and its
// multiple-scattering sampler then samples the diffuse multiple-scattering
// part instead, which its evaluate and pdf functions weigh by the tabulated
// albedo alone. The sampled BSDF then reflects more than the evaluated one
// near the horizon (a white GGX lobe, roughness 0.3, normal tilted 15
// degrees, seen at 60 degrees: 1.00 sampled, 0.92 evaluated).
//
// -v: print every case. -c name: one case. -f file.mtlx: that document's
// first material (prints, no checks). -b: print the angular bins too.
// -t degrees: tilt the state's shading normal. -m degrees: tilt the
// material's normal input. -n / -i: sample / integration counts.
#include "../scoped_cache_dir.h"
#include "material/mdl/context.h"
#include "material/mdl/mdl_material.h"
#include "renderer/renderer_options.h"

#include <algorithm>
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
#include <vector>

namespace {
constexpr double kPi = 3.14159265358979323846;

void require(bool condition, std::string const& message)
{
    if (!condition) throw std::runtime_error(message);
}

prism::MaterialSettings Settings(const char* repairs)
{
    prism::MaterialSettings settings{prism::color::ColorManagement::Create({}),
                                     prism::RendererOptions::FromEnvironment().CacheRoot()};
    settings.untaggedColors = prism::color::UntaggedColorPolicy::MaterialsInWorkingSpace;
    if (repairs) settings.materialxRepairs = repairs;
    return settings;
}

std::string Document(std::string const& body)
{
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n" + body +
           "  <surfacematerial name=\"PrismMaterial\" type=\"material\">\n"
           "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
           "  </surfacematerial>\n</materialx>\n";
}

std::string Input(std::string const& name, std::string const& type, std::string const& value)
{
    return "    <input name=\"" + name + "\" type=\"" + type + "\" value=\"" + value + "\" />\n";
}

double gMapped = 0.0; // degrees: the material's normal (a normal map's), tilted about the tangent's bitangent

// The material's normal input `name`, tilted by gMapped (none if 0).
std::string MappedNormal(std::string const& name)
{
    if (gMapped == 0.0) return "";
    const double t = gMapped * 3.14159265358979323846 / 180.0;
    return "    <input name=\"" + name + "\" type=\"vector3\" value=\"" + std::to_string(std::sin(t)) + ", 0, " +
           std::to_string(std::cos(t)) + "\" />\n";
}

std::string Shader(std::string const& node, std::string const& inputs)
{
    const std::string normal = MappedNormal(node == "open_pbr_surface" ? "geometry_normal" : "normal");
    return "  <" + node + " name=\"Surface\" type=\"surfaceshader\">\n" + inputs + normal + "  </" + node + ">\n";
}

// A surface of the single BSDF node `category`.
std::string Bsdf(std::string const& category, std::string const& inputs)
{
    return "  <" + category + " name=\"Top\" type=\"BSDF\">\n" + inputs + MappedNormal("normal") + "  </" + category + ">\n" +
           "  <surface name=\"Surface\" type=\"surfaceshader\">\n"
           "    <input name=\"bsdf\" type=\"BSDF\" nodename=\"Top\" />\n  </surface>\n";
}

double gTilt = 0.0;
bool gEvaluateFirst = false; // evaluate towards the shading normal before each sample

// A triangle with the constant primvar `tint`, which the diffuse case reads.
Mesh const& TintedTriangle()
{
    static Mesh mesh;
    if (mesh.primvars.empty()) {
        mesh.indices = {0, 1, 2};
        mesh.primvars.push_back({"tint", 3, 0});
        mesh.primvarStride = 3;
        for (int k = 0; k < 3; ++k) mesh.primvarValues.insert(mesh.primvarValues.end(), {0.8f, 0.5f, 0.2f});
    }
    return mesh;
}

// A hit on the plane z = 0 (normal +z) along d.
RayHit Hit(Float3 d, double tilt = gTilt)
{
    RTCRayHit raw{};
    raw.ray.org_x = -d.x(); raw.ray.org_y = -d.y(); raw.ray.org_z = -d.z();
    raw.ray.dir_x = d.x(); raw.ray.dir_y = d.y(); raw.ray.dir_z = d.z();
    raw.ray.tfar = 1.0f;
    raw.hit.Ng_x = 0.0f; raw.hit.Ng_y = 0.0f; raw.hit.Ng_z = 1.0f;
    raw.hit.geomID = 0; raw.hit.primID = 0; raw.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
    RayHit hit(raw, nullptr, RTC_GEOMETRY_TYPE_USER);
    // A shading normal tilted by `tilt` degrees about the tangent's bitangent
    // (as an interpolated normal leans away from the facet's).
    const double t = tilt * kPi / 180.0;
    hit.n = Float3(float(std::sin(t)), 0.0f, float(std::cos(t))).normalize();
    hit.n_s = hit.n;
    hit.tangent = Float3(1.0f, 0.0f, 0.0f);
    hit.u = hit.v = 0.5f;
    hit.primvarMesh = &TintedTriangle();
    return hit;
}

double Mean(Color3 const& c) { return (double(c.x()) + c.y() + c.z()) / 3.0; }

// An orthonormal frame about a unit axis.
void Frame(Float3 const& a, Float3& t, Float3& b)
{
    t = std::abs(a.x()) < 0.9f ? Float3(1.0f, 0.0f, 0.0f) : Float3(0.0f, 1.0f, 0.0f);
    t = (t - a * dot(t, a)).normalize();
    b = cross(a, t);
}

// The defensive mixture: cones about the mirror direction, a cosine about the
// normal, the uniform sphere.
struct Proposal {
    Float3 mirror, n{0.0f, 0.0f, 1.0f}, mt, mb;
    std::vector<double> cosines{std::cos(1.0 * kPi / 180), std::cos(3.0 * kPi / 180), std::cos(8.0 * kPi / 180),
                                std::cos(20.0 * kPi / 180), std::cos(45.0 * kPi / 180)};
    double coneWeight = 0.12, cosineWeight = 0.3, uniformWeight = 0.1;

    Proposal(Float3 const& wo, Float3 const& shading)
    {
        mirror = (shading * (2.0f * dot(shading, wo)) - wo).normalize();
        Frame(mirror, mt, mb);
    }
    double density(Float3 const& w) const
    {
        double q = uniformWeight / (4.0 * kPi);
        const double c = dot(w, n);
        if (c > 0.0) q += cosineWeight * c / kPi;
        const double m = dot(w, mirror);
        for (double ca : cosines)
            if (m >= ca) q += coneWeight / (2.0 * kPi * (1.0 - ca));
        return q;
    }
    Float3 sample(std::mt19937& g) const
    {
        std::uniform_real_distribution<double> u(0.0, 1.0);
        double x = u(g);
        const double u1 = u(g), u2 = u(g);
        const double phi = 2.0 * kPi * u2;
        for (double ca : cosines) {
            if (x < coneWeight) {
                const double ct = 1.0 - u1 * (1.0 - ca), st = std::sqrt(std::max(0.0, 1.0 - ct * ct));
                return (mt * float(st * std::cos(phi)) + mb * float(st * std::sin(phi)) + mirror * float(ct)).normalize();
            }
            x -= coneWeight;
        }
        if (x < cosineWeight) {
            const double st = std::sqrt(u1), ct = std::sqrt(1.0 - u1);
            return Float3(float(st * std::cos(phi)), float(st * std::sin(phi)), float(ct)).normalize();
        }
        const double z = 1.0 - 2.0 * u1, s = std::sqrt(std::max(0.0, 1.0 - z * z));
        return Float3(float(s * std::cos(phi)), float(s * std::sin(phi)), float(z));
    }
};

// A running mean with its standard error.
struct Stat {
    double sum = 0.0, square = 0.0;
    long long n = 0;
    void add(double x) { sum += x; square += x * x; ++n; }
    void skip() { ++n; }
    double mean() const { return n ? sum / n : 0.0; }
    double error() const { return n > 1 ? std::sqrt(std::max(0.0, square / n - mean() * mean()) / (n - 1)) : 0.0; }
};

constexpr int kBins = 12; // polar angle of the direction (0..180 deg), 15 deg each
int Bin(Float3 const& w)
{
    const double t = std::acos(std::clamp(double(w.z()), -1.0, 1.0)) * 180.0 / kPi;
    return std::clamp(int(t / 15.0), 0, kBins - 1);
}

// 0: below the geometric surface; 1: below the shading normal only; -1: neither.
int Wedge(Float3 const& w, Float3 const& shading)
{
    if (w.z() < 0.0f) return 0;
    return dot(w, shading) < 0.0f ? 1 : -1;
}

struct Result {
    double degrees = 0.0;
    Stat albedo;            // mean sample weight (channel mean)
    Stat scatter;           // fraction of samples that scatter (not absorbed)
    Stat evalOverPdf;       // value / pdf function at the samples' directions
    Stat integral;          // integral of the value over the sphere (mixture)
    Stat pdfIntegral;       // integral of the pdf function (mixture)
    Stat evalPdfIntegral;   // integral of evaluate's own density (mixture)
    Stat uniformIntegral;   // integral of the value by uniform sphere sampling (no importance)
    Stat oneSample;         // one-sample MIS of BSDF and cosine samplers, c = 1/2
    Stat oneSampleSampled;  // the same with the sampled density in the BSDF branch's weight
    Stat twoSample;         // power-heuristic two-sample MIS with a cosine "light"
    double pdfError = 0.0;  // largest |sampled pdf / pdf function - 1|
    double weightRatioMax = 0.0; // largest |weight / (value / pdf) - 1| (per-lobe weights may differ)
    long long pdfMismatches = 0, comparable = 0;
    std::array<Stat, kBins> binWeight, binCount, binValue, binPdf;
    // The wedges between the geometric and the shading hemispheres:
    // [0] below the geometric surface (k2.ng < 0), [1] below the shading
    // normal but above the geometric surface (k2.ns < 0 < k2.ng).
    std::array<Stat, 2> wedgeWeight, wedgeMass, wedgeValue, wedgePdf;
    std::array<double, 3> albedoRgb{}, integralRgb{};
};

Result Measure(MDLMaterial& material, double degrees, int samples, int integration)
{
    Result r;
    r.degrees = degrees;
    const double theta = degrees * kPi / 180.0;
    const Float3 d = Float3(float(std::sin(theta)), 0.0f, float(-std::cos(theta))).normalize();
    const RayHit hit = Hit(d);
    const Float3 wo = -d;
    Material::PreparedShadingContext context;
    require(material.prepare(hit, context), "prepare failed");
    context.hasXi = true;
    context.misDensity = true;
    std::mt19937 generator(11);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    unsigned seed = 3;
    auto cosine = [&](Float3& w) {
        const double u1 = uniform(generator), phi = 2.0 * kPi * uniform(generator);
        const double st = std::sqrt(u1), ct = std::sqrt(1.0 - u1);
        w = Float3(float(st * std::cos(phi)), float(st * std::sin(phi)), float(ct)).normalize();
        return ct / kPi;
    };
    auto evaluate = [&](Float3 const& w, bool mis) {
        context.misDensity = mis;
        const BRDFEvaluation e = material.evaluatePrepared(hit, w, context);
        context.misDensity = true;
        return e;
    };
    std::array<Stat, 3> rgb;
    for (int i = 0; i < samples; ++i) {
        for (float& x : context.xi) x = uniform(generator);
        if (gEvaluateFirst) evaluate(hit.n, false);
        const BRDFSample s = material.samplePrepared(hit, seed, context);
        const bool scattered = s.scattered && !s.null_event;
        if (!scattered) {
            r.albedo.add(0.0); r.scatter.add(0.0); r.evalOverPdf.add(0.0);
            for (auto& c : rgb) c.add(0.0);
            for (int b = 0; b < kBins; ++b) { r.binWeight[b].add(0.0); r.binCount[b].add(0.0); }
            for (int k = 0; k < 2; ++k) { r.wedgeWeight[k].add(0.0); r.wedgeMass[k].add(0.0); }
        } else {
            r.albedo.add(Mean(s.color));
            r.scatter.add(1.0);
            for (int c = 0; c < 3; ++c) rgb[c].add(s.color[c]);
            const int bin = Bin(s.wi);
            const int wedge = Wedge(s.wi, hit.n);
            for (int k = 0; k < 2; ++k) {
                r.wedgeWeight[k].add(k == wedge ? Mean(s.color) : 0.0);
                r.wedgeMass[k].add(k == wedge ? 1.0 : 0.0);
            }
            for (int b = 0; b < kBins; ++b) {
                r.binWeight[b].add(b == bin ? Mean(s.color) : 0.0);
                r.binCount[b].add(b == bin ? 1.0 : 0.0);
            }
            const BRDFEvaluation e = evaluate(s.wi, true);
            if (!s.delta && e.valid && e.pdf > 0.0f) {
                r.evalOverPdf.add(Mean(e.value) / e.pdf);
                ++r.comparable;
                const double rel = std::abs(double(s.pdf) / e.pdf - 1.0);
                r.pdfError = std::max(r.pdfError, rel);
                if (rel > 1e-3) ++r.pdfMismatches;
                const double ratio = Mean(e.value) / e.pdf;
                if (ratio > 1e-6) r.weightRatioMax = std::max(r.weightRatioMax, std::abs(Mean(s.color) / ratio - 1.0));
            } else {
                r.evalOverPdf.add(s.delta ? Mean(s.color) : 0.0);
            }
        }
        // One-sample MIS: with probability c a cosine direction weighted by
        // value / m, else the BSDF sample weighted by weight * p_b / m, with
        // m = c p_cos + (1 - c) p_b and p_b the pdf function's density (or,
        // in the second estimator, the sampled one in the BSDF branch).
        const double c = 0.5;
        if (uniform(generator) < c) {
            Float3 w;
            const double pc = cosine(w);
            const BRDFEvaluation e = evaluate(w, true);
            const double m = c * pc + (1.0 - c) * (e.valid ? e.pdf : 0.0);
            const double v = e.valid && m > 0.0 ? Mean(e.value) / m : 0.0;
            r.oneSample.add(v);
            r.oneSampleSampled.add(v);
        } else if (!scattered) {
            r.oneSample.add(0.0);
            r.oneSampleSampled.add(0.0);
        } else if (s.delta) {
            r.oneSample.add(Mean(s.color) / (1.0 - c));
            r.oneSampleSampled.add(Mean(s.color) / (1.0 - c));
        } else {
            const double pc = s.wi.z() > 0.0f ? s.wi.z() / kPi : 0.0;
            const BRDFEvaluation e = evaluate(s.wi, true);
            const double pb = e.valid ? e.pdf : 0.0;
            const double m = c * pc + (1.0 - c) * pb, ms = c * pc + (1.0 - c) * s.pdf;
            r.oneSample.add(m > 0.0 ? Mean(s.color) * pb / m : 0.0);
            r.oneSampleSampled.add(ms > 0.0 ? Mean(s.color) * s.pdf / ms : 0.0);
        }
        // Two-sample MIS as NEE does it: a cosine "light" sample weighted
        // with the pdf function's density, the BSDF sample with its own.
        {
            Float3 w;
            const double pl = cosine(w);
            const BRDFEvaluation e = evaluate(w, true);
            double v = 0.0;
            if (e.valid) {
                const double pb = e.pdf;
                v += Mean(e.value) / pl * (pl * pl / (pl * pl + pb * pb));
            }
            if (scattered) {
                if (s.delta) {
                    v += Mean(s.color);
                } else {
                    const double pls = s.wi.z() > 0.0f ? s.wi.z() / kPi : 0.0;
                    const double pb = s.pdf;
                    v += pb > 0.0 ? Mean(s.color) * (pb * pb / (pb * pb + pls * pls)) : Mean(s.color);
                }
            }
            r.twoSample.add(v);
        }
    }
    for (int c = 0; c < 3; ++c) r.albedoRgb[c] = rgb[c].mean();
    // Integrals of the value and the densities over the sphere.
    const Proposal proposal(wo, hit.n);
    std::mt19937 g(23);
    std::array<Stat, 3> irgb;
    for (int i = 0; i < integration; ++i) {
        const Float3 w = proposal.sample(g);
        const double q = proposal.density(w);
        const BRDFEvaluation e = evaluate(w, true);
        const BRDFEvaluation eo = evaluate(w, false);
        const int bin = Bin(w);
        if (!e.valid || !(q > 0.0)) {
            r.integral.add(0.0); r.pdfIntegral.add(0.0); r.evalPdfIntegral.add(0.0);
            for (auto& c : irgb) c.add(0.0);
            for (int b = 0; b < kBins; ++b) { r.binValue[b].add(0.0); r.binPdf[b].add(0.0); }
            for (int k = 0; k < 2; ++k) { r.wedgeValue[k].add(0.0); r.wedgePdf[k].add(0.0); }
            continue;
        }
        r.integral.add(Mean(e.value) / q);
        for (int c = 0; c < 3; ++c) irgb[c].add(e.value[c] / q);
        r.pdfIntegral.add(e.pdf / q);
        r.evalPdfIntegral.add(eo.valid ? eo.pdf / q : 0.0);
        const int wedge = Wedge(w, hit.n);
        for (int k = 0; k < 2; ++k) {
            r.wedgeValue[k].add(k == wedge ? Mean(e.value) / q : 0.0);
            r.wedgePdf[k].add(k == wedge ? e.pdf / q : 0.0);
        }
        for (int b = 0; b < kBins; ++b) {
            r.binValue[b].add(b == bin ? Mean(e.value) / q : 0.0);
            r.binPdf[b].add(b == bin ? e.pdf / q : 0.0);
        }
    }
    for (int c = 0; c < 3; ++c) r.integralRgb[c] = irgb[c].mean();
    // The same integral by uniform sphere directions: an independent check
    // that relies on no density but 1 / (4 pi).
    std::mt19937 gu(29);
    std::uniform_real_distribution<double> u01(0.0, 1.0);
    for (int i = 0; i < integration; ++i) {
        const double z = 1.0 - 2.0 * u01(gu), phi = 2.0 * kPi * u01(gu), sz = std::sqrt(std::max(0.0, 1.0 - z * z));
        const Float3 w(float(sz * std::cos(phi)), float(sz * std::sin(phi)), float(z));
        const BRDFEvaluation e = evaluate(w, false);
        r.uniformIntegral.add(e.valid ? Mean(e.value) * 4.0 * kPi : 0.0);
    }
    return r;
}

// Whether the BSDF stays the same after a state built for another hit on this
// thread, as a shadow ray's cutout builds one between two light samples.
bool KeepsHit(MDLMaterial& material, double degrees)
{
    const double theta = degrees * kPi / 180.0;
    const RayHit hit = Hit(Float3(float(std::sin(theta)), 0.0f, float(-std::cos(theta))).normalize());
    RayHit other = Hit(Float3(0.0f, 0.0f, -1.0f));
    other.primvarMesh = nullptr;
    const Float3 w = Float3(-0.3f, 0.2f, 0.9f).normalize();
    Material::PreparedShadingContext context, otherContext;
    require(material.prepare(hit, context), "prepare failed");
    BRDFEvaluation evaluated[2];
    BRDFSample sampled[2];
    for (int k = 0; k < 2; ++k) {
        unsigned seed = 3;
        require(k == 0 || material.prepare(other, otherContext), "prepare failed");
        evaluated[k] = material.evaluatePrepared(hit, w, context);
        require(k == 0 || material.prepare(other, otherContext), "prepare failed");
        sampled[k] = material.samplePrepared(hit, seed, context);
    }
    return evaluated[0].pdf == evaluated[1].pdf && Mean(evaluated[0].value) == Mean(evaluated[1].value) &&
           sampled[0].pdf == sampled[1].pdf && Mean(sampled[0].color) == Mean(sampled[1].color);
}

// A base under a rough or a smooth coat with two normals: one tilted by gMapped, on the coat or the base, and one
// near the triangle's.
std::string TwoMaps(bool tiltedCoat, bool smooth)
{
    const char* names[2] = {"geometry_normal", "geometry_coat_normal"};
    return "  <open_pbr_surface name=\"Surface\" type=\"surfaceshader\">\n" + Input("coat_weight", "float", "1") +
           Input("specular_weight", "float", smooth ? "0" : "1") +
           Input("coat_roughness", "float", smooth ? "0" : "0.3") + MappedNormal(names[tiltedCoat ? 1 : 0]) +
           Input(names[tiltedCoat ? 0 : 1], "vector3", "-0.0348995, 0, 0.9993908") + "  </open_pbr_surface>\n";
}

// Whether a material scatters at a smoothed corner, whose interpolated normal leans away from the triangle's
// by a little more than gMapped, as on the flat triangle, seen from `degrees` and lit from w.
bool MatchesFlat(MDLMaterial& material, double degrees, Float3 const& w)
{
    const double theta = degrees * kPi / 180.0;
    const Float3 d = Float3(float(std::sin(theta)), 0.0f, float(-std::cos(theta))).normalize();
    const RayHit flat = Hit(d, 0.0), corner = Hit(d, gMapped + 3.0);
    Material::PreparedShadingContext flatContext, cornerContext;
    require(material.prepare(flat, flatContext) && material.prepare(corner, cornerContext), "prepare failed");
    const auto same = [](double a, double b) { return std::abs(a - b) <= 1e-3 * a; };
    const BRDFEvaluation e = material.evaluatePrepared(flat, w, flatContext);
    const BRDFEvaluation f = material.evaluatePrepared(corner, w, cornerContext);
    bool matches = e.pdf > 0.0f && same(Mean(e.value), Mean(f.value)) && same(e.pdf, f.pdf);
    for (unsigned i = 0; i < 32; ++i) {
        unsigned flatSeed = i, cornerSeed = i;
        const BRDFSample s = material.samplePrepared(flat, flatSeed, flatContext);
        const BRDFSample t = material.samplePrepared(corner, cornerSeed, cornerContext);
        matches = matches && s.scattered == t.scattered &&
                  (!s.scattered || (same(Mean(s.color), Mean(t.color)) && same(s.pdf, t.pdf)));
    }
    return matches;
}

// |a - b| in joint standard errors.
double Sigmas(Stat const& a, Stat const& b)
{
    return std::abs(a.mean() - b.mean()) / (std::sqrt(a.error() * a.error() + b.error() * b.error()) + 1e-9);
}
double Relative(Stat const& a, Stat const& b) { return a.mean() / std::max(1e-9, b.mean()) - 1.0; }

void Print(const char* name, Result const& r, bool bins)
{
    std::printf("%-26s %2.0f deg | albedo %.5f (+-%.5f) integral %.5f (+-%.5f) %+.2f%% uniform %.5f (+-%.5f) | eval/pdf %+.2f%% | "
                "pdf: integral %.4f scatter %.4f eval-own %.4f, sampled vs function max %.1e (%lld/%lld) | "
                "weight vs value/pdf max %.1e | 1-sample %+.2f%% (%.1f sigma; sampled pdf %+.2f%%) 2-sample %+.2f%% "
                "(%.1f sigma) | albedo vs integral %.1f sigma\n",
                name, r.degrees, r.albedo.mean(), r.albedo.error(), r.integral.mean(), r.integral.error(),
                100.0 * Relative(r.albedo, r.integral), r.uniformIntegral.mean(), r.uniformIntegral.error(),
                100.0 * Relative(r.evalOverPdf, r.albedo),
                r.pdfIntegral.mean(), r.scatter.mean(), r.evalPdfIntegral.mean(), r.pdfError, r.pdfMismatches,
                r.comparable, r.weightRatioMax, 100.0 * Relative(r.oneSample, r.albedo),
                Sigmas(r.oneSample, r.albedo), 100.0 * Relative(r.oneSampleSampled, r.albedo),
                100.0 * Relative(r.twoSample, r.albedo), Sigmas(r.twoSample, r.albedo), Sigmas(r.albedo, r.integral));
    if (!bins) return;
    std::printf("    rgb albedo %.4f %.4f %.4f integral %.4f %.4f %.4f\n", r.albedoRgb[0], r.albedoRgb[1],
                r.albedoRgb[2], r.integralRgb[0], r.integralRgb[1], r.integralRgb[2]);
    for (int k = 0; k < 2; ++k)
        std::printf("    %s: sampled weight %.5f+-%.5f mass %.5f | value integral %.5f+-%.5f pdf integral %.5f\n",
                    k == 0 ? "below ng      " : "below ns only ", r.wedgeWeight[k].mean(), r.wedgeWeight[k].error(),
                    r.wedgeMass[k].mean(), r.wedgeValue[k].mean(), r.wedgeValue[k].error(), r.wedgePdf[k].mean());
    std::printf("    bin(deg)  sampled-weight  value-integral   sampled-mass  pdf-integral\n");
    for (int b = 0; b < kBins; ++b) {
        if (r.binCount[b].mean() < 1e-5 && r.binPdf[b].mean() < 1e-5 && r.binValue[b].mean() < 1e-6) continue;
        std::printf("    %3d-%3d   %.5f+-%.5f %.5f+-%.5f %.5f+-%.5f %.5f+-%.5f\n", b * 15, b * 15 + 15,
                    r.binWeight[b].mean(), r.binWeight[b].error(), r.binValue[b].mean(), r.binValue[b].error(),
                    r.binCount[b].mean(), r.binCount[b].error(), r.binPdf[b].mean(), r.binPdf[b].error());
    }
}
} // namespace

int main(int argc, char** argv)
{
    const char* libraries = std::getenv("PRISM_MATERIALX_LIBRARY_PATH");
    const char* mdlPath = std::getenv("PRISM_MATERIALX_MDL");
    if (!libraries || !*libraries || !mdlPath || !*mdlPath) return 77;
    bool verbose = false, bins = false;
    const char* only = nullptr;
    const char* file = nullptr;
    const char* repairs = nullptr;
    int samples = 200000, integration = 1000000;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "-v") == 0) verbose = true;
        else if (std::strcmp(argv[i], "-b") == 0) verbose = bins = true;
        else if (std::strcmp(argv[i], "-c") == 0 && i + 1 < argc) only = argv[++i];
        else if (std::strcmp(argv[i], "-f") == 0 && i + 1 < argc) file = argv[++i];
        else if (std::strcmp(argv[i], "-r") == 0 && i + 1 < argc) repairs = argv[++i];
        else if (std::strcmp(argv[i], "-n") == 0 && i + 1 < argc) samples = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "-w") == 0) gEvaluateFirst = true;
        else if (std::strcmp(argv[i], "-t") == 0 && i + 1 < argc) gTilt = std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "-m") == 0 && i + 1 < argc) gMapped = std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "-i") == 0 && i + 1 < argc) integration = std::atoi(argv[++i]);
    }
    try {
        mdl::Context context;
        require(context.is_valid(), "MDL context initialization failed");
        const ScopedCacheDir scratch("bsdf-consistency", false);
        const std::vector<double> angles{0.0, 30.0, 60.0, 80.0};
        if (file) {
            MDLMaterial material(file, context, libraries, mdlPath, Settings(repairs));
            require(material.is_valid(), std::string("compile failed: ") + file);
            for (double degrees : angles) Print(file, Measure(material, degrees, samples, integration), bins);
            return 0;
        }
        struct Case {
            const char* name;
            std::string body;
        };
        const std::string metal = Input("base_color", "color3", "0.95, 0.55, 0.3") + Input("metalness", "float", "1");
        const Case cases[] = {
            {"diffuse", "  <geompropvalue name=\"Tint\" type=\"color3\">\n" + Input("geomprop", "string", "tint") +
                            "  </geompropvalue>\n" +
                            Bsdf("oren_nayar_diffuse_bsdf",
                                 "    <input name=\"color\" type=\"color3\" nodename=\"Tint\" />\n")},
            {"conductor_ggx",
             Bsdf("conductor_bsdf", Input("ior", "color3", "0.18, 0.42, 1.37") +
                                        Input("extinction", "color3", "3.42, 2.35, 1.77") +
                                        Input("roughness", "vector2", "0.04, 0.04"))},
            // GGX with a unit Fresnel: the microfacet lobe and its multiple-scattering part alone.
            {"ggx_white",
             Bsdf("generalized_schlick_bsdf", Input("color0", "color3", "1, 1, 1") + Input("color90", "color3", "1, 1, 1") +
                                                  Input("roughness", "vector2", "0.04, 0.04"))},
            {"ggx_white_rough",
             Bsdf("generalized_schlick_bsdf", Input("color0", "color3", "1, 1, 1") + Input("color90", "color3", "1, 1, 1") +
                                                  Input("roughness", "vector2", "0.3, 0.3"))},
            {"conductor_ggx_rough",
             Bsdf("conductor_bsdf", Input("ior", "color3", "0.18, 0.42, 1.37") +
                                        Input("extinction", "color3", "3.42, 2.35, 1.77") +
                                        Input("roughness", "vector2", "0.3, 0.3"))},
            {"open_pbr_coat",
             Shader("open_pbr_surface", Input("base_color", "color3", "0.6, 0.2, 0.1") +
                                            Input("specular_roughness", "float", "0.3") +
                                            Input("coat_weight", "float", "1") +
                                            Input("coat_roughness", "float", "0.1"))},
            // A standard_surface metal (metalness 1), half metal, and a shader-ball scene's diffuse parts.
            {"standard_surface_metal", Shader("standard_surface", metal)},
            {"standard_surface_half_metal",
             Shader("standard_surface", Input("base_color", "color3", "0.95, 0.55, 0.3") +
                                            Input("metalness", "float", "0.5"))},
            {"standard_surface_neutral",
             Shader("standard_surface", Input("base_color", "color3", "0.18, 0.18, 0.18") +
                                            Input("specular", "float", "0") +
                                            Input("specular_roughness", "float", "0"))},
            {"open_pbr_rough_diffuse",
             Shader("open_pbr_surface", Input("base_color", "color3", "0.5, 0.5, 0.5") +
                                            Input("base_diffuse_roughness", "float", "0.8") +
                                            Input("specular_weight", "float", "0"))},
        };
        int failures = 0;
        for (auto const& test : cases) {
            if (only && std::strcmp(only, test.name) != 0) continue;
            const auto path = scratch.path() / (std::string(test.name) + ".mtlx");
            { std::ofstream out(path); out << Document(test.body); }
            MDLMaterial material(path.string(), context, libraries, mdlPath, Settings(repairs));
            require(material.is_valid(), std::string("compile failed: ") + test.name);
            for (double degrees : angles) {
                const Result r = Measure(material, degrees, samples, integration);
                // A difference fails where it is both significant and larger than
                // the tables' approximations (libbsdf's multiple-scattering albedo
                // tables differ from the lobes they describe by about 0.2%).
                auto differs = [](Stat const& a, Stat const& b) {
                    return std::abs(Relative(a, b)) > 3e-3 && Sigmas(a, b) > 6.0;
                };
                std::string why;
                // Isolated directions may differ (one in two million samples of
                // the metal here), which cannot bias an image measurably.
                if (r.pdfMismatches > r.comparable / 100000) why += " sampled density differs from the pdf function;";
                if (differs(r.albedo, r.integral)) why += " sample weights' mean differs from the evaluated integral;";
                if (differs(r.oneSample, r.albedo)) why += " one-sample MIS differs from the sample mean;";
                if (differs(r.twoSample, r.albedo)) why += " two-sample MIS differs from the sample mean;";
                if (!KeepsHit(material, degrees)) why += " another hit's state changed the BSDF;";
                // With a tilted shading normal the checks only print: libbsdf's
                // multiple-scattering sampler moves the single-scattering samples
                // it loses below the geometric surface into its diffuse part,
                // which evaluate does not (see the file comment).
                const bool fail = !why.empty() && gTilt == 0.0;
                if (verbose || fail) Print(test.name, r, bins);
                if (fail) {
                    std::printf("  FAIL:%s\n", why.c_str());
                    ++failures;
                }
            }
        }
        // Transmissions where the interpolated normal leans 20 degrees from the triangle's. The integral is
        // compared for the diffuse one only: libbsdf's rough refraction value and density lack the square of
        // the second IOR, which the sampled weights and directions have.
        const Case leaning[] = {
            {"translucent_leaning", Bsdf("translucent_bsdf", Input("color", "color3", "0.8, 0.8, 0.8"))},
            {"dielectric_leaning", Bsdf("dielectric_bsdf", Input("roughness", "vector2", "0.3, 0.3") +
                                                               Input("scatter_mode", "string", "RT"))},
        };
        for (auto const& test : leaning) {
            if (gMapped != 0.0 || gTilt != 0.0 || (only && std::strcmp(only, test.name) != 0)) continue;
            const auto path = scratch.path() / (std::string(test.name) + ".mtlx");
            { std::ofstream out(path); out << Document(test.body); }
            MDLMaterial material(path.string(), context, libraries, mdlPath, Settings(repairs));
            require(material.is_valid(), std::string("compile failed: ") + test.name);
            gTilt = 20.0;
            for (double degrees : {0.0, 30.0, 60.0}) {
                const Result r = Measure(material, degrees, samples, integration);
                const bool passes = r.wedgeMass[1].mean() > 0.0 || r.wedgeValue[1].mean() > 0.0;
                const bool differs = &test == &leaning[0] && std::abs(Relative(r.albedo, r.uniformIntegral)) > 5e-3 &&
                                     Sigmas(r.albedo, r.uniformIntegral) > 6.0;
                if (verbose || passes || differs) Print(test.name, r, bins);
                if (!passes && !differs) continue;
                std::printf("  FAIL:%s%s\n", passes ? " light passes between the interpolated surface and the triangle;" : "",
                            differs ? " sample weights' mean differs from the evaluated integral;" : "");
                ++failures;
            }
            gTilt = 0.0;
        }
        // Two maps at a smoothed corner, with the ray or the light between the interpolated and the triangle's surface,
        // or both in front of the two, where a smooth coat must not mirror the ray below the triangle.
        for (int i = 0; gMapped != 0.0 && !only && i < 4; ++i) {
            const bool tilted = i % 2 == 1, smooth = i / 2 == 1;
            const auto path = scratch.path() / ("two_maps_" + std::to_string(i) + ".mtlx");
            { std::ofstream out(path); out << Document(TwoMaps(tilted, smooth)); }
            MDLMaterial material(path.string(), context, libraries, mdlPath, Settings(repairs));
            require(material.is_valid(), "compile failed: two maps");
            if (MatchesFlat(material, 80.0, Float3(0.5f, 0.2f, 0.8f).normalize()) &&
                MatchesFlat(material, 0.0, Float3(-0.95f, 0.1f, 0.25f).normalize()) &&
                MatchesFlat(material, 30.0, Float3(0.5f, 0.2f, 0.8f).normalize())) continue;
            std::printf("  FAIL: two maps, the %s's near the interpolated normal, under a %s coat do not scatter at a "
                        "smoothed corner as on a flat triangle\n", tilted ? "coat" : "base", smooth ? "smooth" : "rough");
            ++failures;
        }
        require(failures == 0, std::to_string(failures) + " cases are inconsistent");
        std::printf("BSDF sample, evaluate and pdf agree\n");
    } catch (std::exception const& e) {
        std::fprintf(stderr, "FAILED: %s\n", e.what());
        return 1;
    }
    return 0;
}
