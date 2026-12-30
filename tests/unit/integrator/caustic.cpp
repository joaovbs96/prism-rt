// The caustic pass's shared functions (shaders/integrator/caustic.h): the
// smooth-event test for mirror reflections and Snell refractions, the
// interior walk, and the light paths' emission: points on the light's
// emitting surface, cosine-distributed directions, and weights that match
// the light's radiance where a ray finds it (intersectLight) over the
// densities causticLightDensity states. Both ends of a path classify it
// alike (the smooth-event test and the interior walk, from the camera and
// from the light), and the camera end's functions invert cameraRay and give
// its pixel samples' density at a point (pinhole, thin lens, non-square
// images and pixels). Dispersive glass: the smooth-event test at one wavelength
// is the same from both ends, up to near the critical angle, and in a small
// scene of its own the path tracer alone, the light paths alone and both give
// the same light in each channel; dispersion moves the light and keeps its
// amount, and a clamp of the contributions takes its share of it.
//
// Aimed light paths: the directions drawn have the density causticAimDensity
// states, for every kind of light, cones that overlap, are too wide or as
// narrow as rounding allows, and with cells; no direction weighs more than its
// own cone allows; the two ends' weights of a path, each from its own
// computation, add up to 1; and the strategies agree on the light with aimed
// paths, also where the list of targets is incomplete.
#include "integrator/cpp/hlsl_math.h"
#include "integrator/path_tracer.h"
#include "integrator/caustic.h"
#include "device/light_table.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

namespace {

int failures = 0;

void Check(bool ok, std::string const& what)
{
    if (ok) return;
    std::printf("FAILED: %s\n", what.c_str());
    ++failures;
}

bool Near(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance * std::max(1.0f, std::abs(b)); }

float3 Refract(float3 n, float3 a, float eta)
{
    const float cosA = dot(n, a);
    const float k = 1.0f - eta * eta * (1.0f - cosA * cosA);
    return normalize(n * (eta * cosA - std::sqrt(k)) - a * eta);
}

void SmoothEvents()
{
    const float3 n = normalize(float3(0.2f, 1.0f, -0.1f));
    const float3 a = normalize(float3(0.5f, 0.8f, 0.3f));
    const float3 mirror = normalize(n * (2.0f * dot(n, a)) - a);
    Check(causticSmooth(true, 0.0f, n, a, mirror, true), "mirror reflection is smooth");
    Check(causticSmooth(true, 0.0f, -n, a, mirror, true), "either side of the normal");
    Check(!causticSmooth(false, 0.0f, n, a, mirror, true), "no smooth lobes: never smooth");
    const float3 off = normalize(mirror + float3(0.01f, 0.0f, 0.0f));
    Check(!causticSmooth(true, 0.0f, n, a, off, true), "a reflection off the mirror direction is not smooth");
    // Into glass of IOR 1.5 from the front, and out of it from the back.
    const float3 into = Refract(n, a, 1.0f / 1.5f);
    Check(causticSmooth(true, 1.5f, n, a, into, true), "Snell refraction into the interior");
    Check(!causticSmooth(true, 0.0f, n, a, into, true), "no interior IOR: a transmission is not smooth");
    Check(!causticSmooth(true, 1.33f, n, a, into, true), "another IOR's refraction is not smooth");
    // The same event walked the other way: from the interior side.
    const float3 out = Refract(-n, into, 1.5f);
    Check(causticSmooth(true, 1.5f, n, into, out, false), "Snell refraction out of the interior");
    Check(Near(dot(out, a), 1.0f, 1e-5f), "the refraction out retraces the one in");
    // Total internal reflection: no transmission at a grazing angle inside.
    const float3 tangent = normalize(float3(1.0f, 0.0f, 0.0f) - n * dot(n, float3(1.0f, 0.0f, 0.0f)));
    const float3 grazing = normalize(tangent - n * 0.2f);  // inside, towards the back face
    Check(!causticSmooth(true, 1.5f, n, grazing, normalize(tangent + n * 0.5f), false),
          "no transmission under total internal reflection");
}

void Interiors()
{
    CausticInterior s = causticOutside();
    s = causticInteriorStep(s, true, 7u);
    Check(s.count == 1 && s.object == 7u, "entering an object");
    Check(causticInteriorStep(s, false, 8u).count == -1, "leaving through another object");
    Check(causticInteriorStep(s, true, 8u).count == -1, "a second interior");
    s = causticInteriorStep(s, false, 7u);
    Check(s.count == 0, "leaving the object entered");
    Check(causticInteriorStep(s, false, 7u).count == -1, "leaving an object never entered");
}

LightRecord Record(uint type, bool twoSided)
{
    LightRecord light{};
    light.info = uint4(type, twoSided ? kLightTwoSided : 0u, kLightTextureNone, 0u);
    light.radiance = float4(2.0f, 3.0f, 4.0f, 0.0f);
    light.n.w = 0.25f;
    return light;
}

// A Halton point, for deterministic well-spread samples.
float Halton(uint i, uint base)
{
    float f = 1.0f, r = 0.0f;
    while (i > 0u) {
        f /= float(base);
        r += f * float(i % base);
        i /= base;
    }
    return r;
}

// Every emission of `light`: a ray towards its point from the emitted
// direction finds the light there with its radiance, the weight is the
// radiance times pi area (both sides: 2 pi area), and the directions are
// cosine-distributed about the side's normal (mean cosine 2/3). `center`:
// the mean of the points.
void Emission(char const* name, LightRecord light, float area, float3 center)
{
    const int n = 4096;
    const float sides = causticProjectedDensity(light) < 1.0f / kPi ? 2.0f : 1.0f;
    double cosine = 0.0, flipped = 0.0;
    double mean[3] = {0.0, 0.0, 0.0};
    int bad = 0;
    for (int i = 0; i < n; ++i) {
        const uint k = uint(i) + 1u;
        const CausticEmission e = sampleCausticEmission(light, float2(Halton(k, 2u), Halton(k, 3u)),
                                                        float2(Halton(k, 5u), Halton(k, 7u)), Halton(k, 11u));
        if (!e.valid) {
            ++bad;
            continue;
        }
        cosine += dot(e.n, e.w);
        flipped += light.info.x != kLightSphere && light.info.x != kLightCylinder &&
                   dot(e.n, normalize(xyz(light.n))) < 0.0f;
        mean[0] += e.p.x;
        mean[1] += e.p.y;
        mean[2] += e.p.z;
        if (!Near(e.weight.x, 2.0f * kPi * area * sides, 1e-4f) || !Near(e.weight.z, 4.0f * kPi * area * sides, 1e-4f))
            ++bad;
        if (light.info.x == kLightTriangle) continue;  // found by the acceleration structure
        Ray ray;
        ray.origin = e.p + e.w * 0.5f;
        ray.direction = -e.w;
        ray.tnear = 0.0f;
        ray.tfar = 1.0f;
        const LightHitTextured hit = intersectLight(light, ray, 1.0f, ray.origin);
        if (!hit.hit.hit || !Near(hit.hit.t, 0.5f, 1e-3f) || !Near(hit.hit.radiance.y, 3.0f, 1e-6f)) ++bad;
    }
    Check(bad == 0, std::string(name) + ": " + std::to_string(bad) + " emissions off the light or misweighted");
    Check(Near(float(cosine / n), 2.0f / 3.0f, 0.01f), std::string(name) + ": directions are not cosine-distributed");
    if (sides == 2.0f)
        Check(std::abs(flipped / n - 0.5) < 0.02, std::string(name) + ": both sides are not emitted alike");
    const float3 m(float(mean[0] / n), float(mean[1] / n), float(mean[2] / n));
    Check(length(m - center) < 0.01f, std::string(name) + ": points are not uniform over the light");
    // The density the path tracer weighs a hit on the light with.
    const float density = causticLightDensity(light, 0.5f);
    Check(Near(density, 0.5f / area / (kPi * sides), 1e-5f), std::string(name) + ": density");
}

void Emissions()
{
    for (bool twoSided : {false, true}) {
        const std::string sided = twoSided ? " (two-sided)" : "";
        LightRecord rect = Record(kLightRect, twoSided);
        rect.p0 = float4(1.0f, 2.0f, 3.0f, 0.0f);
        rect.u = float4(0.5f, 0.0f, 0.0f, 0.0f);
        rect.v = float4(0.0f, 0.0f, 0.25f, 0.5f);
        rect.n = float4(0.0f, -1.0f, 0.0f, 0.25f);
        Emission(("rect" + sided).c_str(), rect, 0.5f, float3(1.0f, 2.0f, 3.0f));
        LightRecord disk = Record(kLightDisk, twoSided);
        disk.p0 = float4(-1.0f, 1.0f, 0.0f, 0.0f);
        disk.u = float4(0.3f, 0.0f, 0.0f, 0.0f);
        disk.v = float4(0.0f, 0.3f, 0.0f, kPi * 0.09f);
        disk.n = float4(0.0f, 0.0f, 1.0f, 0.25f);
        Emission(("disk" + sided).c_str(), disk, kPi * 0.09f, float3(-1.0f, 1.0f, 0.0f));
        LightRecord triangle = Record(kLightTriangle, twoSided);
        triangle.p0 = float4(0.0f, 0.0f, 0.0f, 0.0f);
        triangle.u = float4(1.0f, 0.0f, 0.0f, 0.0f);
        triangle.v = float4(0.0f, 1.0f, 0.0f, 0.5f);
        triangle.n = float4(0.0f, 0.0f, 1.0f, 0.25f);
        Emission(("triangle" + sided).c_str(), triangle, 0.5f, float3(1.0f / 3.0f, 1.0f / 3.0f, 0.0f));
    }
    LightRecord sphere = Record(kLightSphere, true);  // spheres emit outward only
    sphere.p0 = float4(0.0f, 1.0f, 0.0f, 0.2f);
    Emission("sphere", sphere, 4.0f * kPi * 0.04f, float3(0.0f, 1.0f, 0.0f));
    LightRecord cylinder = Record(kLightCylinder, false);
    cylinder.p0 = float4(0.0f, 0.0f, 1.0f, 0.0f);
    cylinder.u = float4(0.0f, 0.0f, 0.5f, 0.0f);
    cylinder.v = float4(0.1f, 0.0f, 0.0f, 2.0f * kPi * 0.1f);
    Emission("cylinder", cylinder, 4.0f * kPi * 0.05f, float3(0.0f, 0.0f, 1.0f));
    // Point lights: their intensity over the uniform density of directions;
    // the path tracer never reaches them (infinite density).
    LightRecord point = Record(kLightPoint, false);
    point.p0 = float4(1.0f, 1.0f, 1.0f, 0.0f);
    const CausticEmission e = sampleCausticEmission(point, float2(0.3f, 0.6f), float2(0.1f, 0.2f), 0.0f);
    Check(e.valid && e.delta && Near(length(e.w), 1.0f, 1e-5f) && Near(e.weight.y, 12.0f * kPi, 1e-5f), "point light");
    Check(std::isinf(causticLightDensity(point, 1.0f)), "point light density");
    // Eligibility: the dome, distant lights, linked and varying lights are not traced from.
    Check(causticLightEligible(sphere), "sphere eligible");
    LightRecord linked = sphere;
    linked.info.w = 4u;
    Check(!causticLightEligible(linked), "light-linked light");
    LightRecord shadowLinked = sphere;
    shadowLinked.radiance.w = 1.0f;
    Check(!causticLightEligible(shadowLinked), "shadow-linked light");
    LightRecord distant = Record(kLightDistant, false);
    distant.n.w = 0.25f;
    Check(!causticLightEligible(distant), "distant light");
    LightRecord varying = Record(kLightTriangle, false);
    varying.info.y |= kLightVaryingEmission;
    Check(!causticLightEligible(varying), "varying-emission triangle");
}

// Targets as a backend gives them (caustic.h): spheres, and cells of light 0.
struct AimList {
    std::vector<float4> entries;

    uint causticAimTargets() const { return entries.empty() ? 0u : asuint(entries[0].x); }
    float4 causticAimEntry(uint i) const { return entries[i]; }
};

AimList Aim(std::vector<float4> const& spheres, bool leftOut = false)
{
    AimList aim;
    aim.entries.push_back(float4(asfloat(uint(spheres.size())), asfloat(0u), asfloat(leftOut ? 1u : 0u), 0.0f));
    aim.entries.insert(aim.entries.end(), spheres.begin(), spheres.end());
    return aim;
}

// The same with cells for every target seen from light 0: random
// probabilities, some cells a hundred times others.
AimList WithCells(AimList aim, float3 from)
{
    std::mt19937 generator(11);
    std::uniform_real_distribution<double> uniform(0.0, 1.0);
    const uint targets = aim.causticAimTargets();
    aim.entries[0].y = asfloat(targets);
    std::vector<float4> cells;
    for (uint j = 0u; j < targets; ++j)
        aim.entries.push_back(float4(asfloat(1u + 2u * targets + j), asfloat(1u), 0.0f, 0.0f));
    for (uint j = 0u; j < targets; ++j) {
        const float3 axis = xyz(aim.entries[1u + j]) - from;
        const float3 size(std::abs(axis.x), std::abs(axis.y), std::abs(axis.z));
        const uint fixed = size.x <= size.y && size.x <= size.z ? 0u : size.y <= size.z ? 1u : 2u;
        aim.entries.push_back(float4(asfloat(0u), asfloat(j), asfloat(1u + 3u * targets + j * kCausticAimCells),
                                     asfloat(fixed)));
        std::vector<double> pmf(kCausticAimCells);
        double sum = 0.0;
        for (double& p : pmf) sum += p = std::pow(100.0, uniform(generator));
        for (double& p : pmf) p /= sum;
        const std::vector<float4> table = prism::device::BuildAliasTable(pmf);
        cells.insert(cells.end(), table.begin(), table.end());
    }
    aim.entries.insert(aim.entries.end(), cells.begin(), cells.end());
    return aim;
}

struct Double3 {
    double x, y, z;
};
Double3 Wide(float3 v) { return {v.x, v.y, v.z}; }
double Dot(Double3 a, Double3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Double3 Cross(Double3 a, Double3 b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// A cone in double precision: its axis from y, its radius over the distance
// (none: inside the sphere), and where a direction lies in it.
struct Cone {
    Double3 axis, t, b;
    double sine, h;

    Cone(float4 target, float3 y)
    {
        const Double3 v{double(target.x) - y.x, double(target.y) - y.y, double(target.z) - y.z};
        const double d = std::sqrt(Dot(v, v));
        axis = d > 0.0 ? Double3{v.x / d, v.y / d, v.z / d} : Double3{0.0, 0.0, 1.0};
        sine = d > 0.0 ? std::min(1.0, std::max(1e-3, target.w / d)) : 1.0;
        h = sine * sine / (1.0 + std::sqrt(1.0 - sine * sine));
        const Double3 e = std::abs(axis.x) < 0.6 ? Double3{1.0, 0.0, 0.0} : Double3{0.0, 1.0, 0.0};
        t = Cross(e, axis);
        const double l = std::sqrt(Dot(t, t));
        t = {t.x / l, t.y / l, t.z / l};
        b = Cross(axis, t);
    }
    // The sine from the axis over the cone's (> 1: outside).
    double place(float3 w) const
    {
        const Double3 u = Wide(w), across = Cross(u, axis);
        return Dot(u, axis) > 0.0 ? std::sqrt(Dot(across, across) / Dot(u, u)) / sine : 2.0;
    }
    double turn(float3 w) const { return std::atan2(Dot(Wide(w), b), Dot(Wide(w), t)); }
    float3 direction(double u, double v) const
    {
        const double down = u * h, s = std::sqrt(down * (2.0 - down)), phi = 2.0 * 3.14159265358979323846 * v;
        const double x = s * std::cos(phi), y = s * std::sin(phi), z = 1.0 - down;
        return normalize(float3(float(t.x * x + b.x * y + axis.x * z), float(t.y * x + b.y * y + axis.y * z),
                                float(t.z * x + b.z * y + axis.z * z)));
    }
};

// The directions of light paths from one point of `light` (at `up`) against
// their density, estimated in the same bins with directions of this test's
// own, drawn from the sphere and the cones in double precision: parts of every
// cone and of the sphere outside them. The density and the paths that carry
// nothing add up to 1.
void AimedDirections(std::string const& name, LightRecord light, AimList const& aim, float2 up)
{
    constexpr int kSamples = 200000;
    const uint emits = causticEmits(light), lamp = causticAimLight(light, 0u);
    const float3 y = sampleCausticEmission(light, up, float2(0.5f, 0.5f), 0.0f).p;
    const float3 n = causticEmitNormal(light, y);
    std::vector<Cone> cones;
    for (uint j = 0u; j < aim.causticAimTargets(); ++j) cones.push_back(Cone(aim.causticAimEntry(1u + j), y));
    const size_t bins = cones.size() * 32u + 8u;
    auto bin = [&](float3 w) {
        for (size_t j = 0; j < cones.size(); ++j) {
            const double r = cones[j].place(w);
            if (r <= 1.0)
                return j * 32u + size_t(std::min(3.0, r * r * 4.0)) * 8u +
                    size_t(std::clamp((cones[j].turn(w) / kPi + 1.0) * 4.0, 0.0, 7.0));
        }
        return cones.size() * 32u + (w.x > 0.0f ? 4u : 0u) + (w.y > 0.0f ? 2u : 0u) + (w.z > 0.0f ? 1u : 0u);
    };
    std::mt19937 generator(5);
    std::uniform_real_distribution<float> uniform(0.0f, std::nextafter(1.0f, 0.0f));
    auto next = [&] { return uniform(generator); };
    std::vector<double> drawn(bins, 0.0), expected(bins, 0.0), squares(bins, 0.0);
    double nothing = 0.0, total = 0.0, totalSquares = 0.0;
    int misweighted = 0;
    const float area = emits == kCausticEmitsAround ? 1.0f : causticLightArea(light);
    for (int i = 0; i < kSamples; ++i) {
        const float2 u = emits == kCausticEmitsAround ? float2(next(), next()) : up;
        const float2 ud(next(), next());
        const CausticEmission e = sampleCausticAimed(aim, light, 0u, u, ud, next());
        if (e.valid) {
            drawn[bin(e.w)] += 1.0 / kSamples;
            misweighted += !Near(e.weight.x * e.density, 2.0f * area, 1e-5f * 2.0f * area) ||
                (emits != kCausticEmitsAround && !(dot(e.w, e.n) >= 0.0f));
        } else {
            nothing += 1.0 / kSamples;
        }
        // This test's direction: half from the sphere, half from a cone.
        float3 w;
        if (cones.empty() || next() < 0.5f) {
            const float z = 1.0f - 2.0f * next(), phi = 2.0f * kPi * next(), r = std::sqrt(std::max(0.0f, 1.0f - z * z));
            w = float3(r * std::cos(phi), r * std::sin(phi), z);
        } else {
            w = cones[std::min(cones.size() - 1, size_t(next() * float(cones.size())))].direction(next(), next());
        }
        double q = (cones.empty() ? 1.0 : 0.5) / (4.0 * kPi);
        for (Cone const& cone : cones)
            if (cone.place(w) <= 1.0) q += 0.5 / double(cones.size()) / (2.0 * kPi * cone.h);
        const double cosine = emits == kCausticEmitsAround ? 1.0 : emits == kCausticEmitsBoth ? std::abs(dot(w, n)) : dot(w, n);
        if (!(cosine > 0.0)) continue;
        const double x = double(causticAimDensity(aim, emits, lamp, y, n, w)) * cosine / q;
        expected[bin(w)] += x / kSamples;
        squares[bin(w)] += x * x / kSamples;
        total += x / kSamples;
        totalSquares += x * x / kSamples;
    }
    Check(misweighted == 0, name + ": " + std::to_string(misweighted) + " emissions misweighted");
    double worst = 0.0;
    for (size_t b = 0; b < bins; ++b) {
        const double variance = std::max(0.0, squares[b] - expected[b] * expected[b]) + expected[b] + 4.0 / kSamples;
        worst = std::max(worst, std::abs(drawn[b] - expected[b]) / std::sqrt(variance / kSamples));
    }
    const double error = std::sqrt((std::max(0.0, totalSquares - total * total) + nothing) / kSamples);
    std::printf("aimed, %s: worst bin %.1f errors, density %.4f (%.4f) and nothing %.4f\n", name.c_str(), worst, total,
                error, nothing);
    Check(worst < 5.0, name + ": directions do not have their density");
    Check(std::abs(total + nothing - 1.0) <= 4.0 * error + 1e-4, name + ": the density does not add up to 1");
}

LightRecord Lamp(uint type, bool twoSided, float3 centre, float size)
{
    LightRecord light = Record(type, twoSided);
    light.p0 = float4(centre, 0.0f);
    light.n = float4(0.0f, -1.0f, 0.0f, 1.0f);
    light.lobes = float4(1.0f, 1.0f, 1.0f, 1.0f);
    if (type == kLightSphere) {
        light.p0.w = size;
    } else if (type == kLightRect) {
        light.u = float4(size, 0.0f, 0.0f, 0.0f);
        light.v = float4(0.0f, 0.0f, size, 4.0f * size * size);
    } else if (type == kLightDisk) {
        light.u = float4(size, 0.0f, 0.0f, 0.0f);
        light.v = float4(0.0f, 0.0f, size, kPi * size * size);
    } else if (type == kLightCylinder) {
        light.u = float4(0.0f, 0.0f, size, 0.0f);
        light.v = float4(0.5f * size, 0.0f, 0.0f, 4.0f * kPi * size * 0.5f * size);
    } else if (type == kLightTriangle) {
        light.p0 = float4(centre + float3(-size, 0.0f, -size), 0.0f);
        light.u = float4(centre + float3(size, 0.0f, -size), 0.0f);
        light.v = float4(centre + float3(0.0f, 0.0f, size), 2.0f * size * size);
    }
    return light;
}

struct NamedLamp {
    std::string name;
    LightRecord light;
};

std::vector<NamedLamp> Lamps(float3 centre, float size)
{
    std::vector<NamedLamp> lamps;
    for (auto const& [type, name] : {std::pair{kLightSphere, "sphere"}, std::pair{kLightCylinder, "cylinder"},
                                     std::pair{kLightRect, "rect"}, std::pair{kLightDisk, "disk"},
                                     std::pair{kLightTriangle, "triangle"}, std::pair{kLightPoint, "point"}})
        lamps.push_back({name, Lamp(type, false, centre, size)});
    for (auto const& [type, name] : {std::pair{kLightRect, "two-sided rect"}, std::pair{kLightDisk, "two-sided disk"},
                                     std::pair{kLightTriangle, "two-sided triangle"}})
        lamps.push_back({name, Lamp(type, true, centre, size)});
    return lamps;
}

void AimedEmission()
{
    const float3 centre(0.3f, 2.0f, -0.2f);
    auto below = [&](float distance, float ratio, float aside = 0.0f) {
        return float4(centre + normalize(float3(aside, -1.0f, 0.3f * aside)) * distance, ratio * distance);
    };
    struct Scene {
        std::string name;
        AimList aim;
    };
    const std::vector<Scene> scenes = {
        {"one target", Aim({below(2.0f, 0.2f)})},
        {"narrow", Aim({below(3.0f, 1e-2f, 0.2f)})},
        {"narrower than rounding", Aim({below(3.0f, 1e-4f, 0.2f)})},
        {"overlapping", Aim({below(2.0f, 0.2f), below(3.0f, 0.25f, 0.1f), below(1.5f, 0.1f, 0.15f), below(4.0f, 0.3f, -0.8f)})},
        {"above and at the horizon", Aim({float4(centre + float3(0.2f, 3.0f, 0.0f), 0.5f), float4(centre + float3(2.0f, 0.1f, 0.0f), 0.6f), below(2.0f, 0.1f)})},
        {"fading and too wide", Aim({below(2.0f, 0.6f), below(2.0f, 0.68f, 0.7f), below(2.0f, 0.8f, -1.0f), below(3.0f, 0.1f)})},
        {"inside and touching", Aim({float4(centre, 1.0f), below(1.0f, 1.0f), below(2.0f, 0.15f, 0.4f)})},
        {"one left out", Aim({below(2.0f, 0.2f)}, true)},
        {"cells", WithCells(Aim({below(2.0f, 0.3f), below(3.0f, 0.25f, 0.2f), below(2.0f, 0.62f, -0.8f)}), centre)},
    };
    for (NamedLamp const& lamp : Lamps(centre, 0.2f))
        for (Scene const& scene : scenes)
            AimedDirections(lamp.name + ", " + scene.name, lamp.light, scene.aim, float2(0.7f, 0.35f));
    const LightRecord rect = Lamp(kLightRect, false, centre, 0.2f);
    const AimList none;
    const CausticEmission aimed = sampleCausticAimed(none, rect, 0u, float2(0.3f, 0.6f), float2(0.1f, 0.2f), 0.7f);
    const CausticEmission plain = sampleCausticEmission(rect, float2(0.3f, 0.6f), float2(0.1f, 0.2f), 0.7f);
    Check(aimed.w.x == plain.w.x && aimed.w.y == plain.w.y && aimed.w.z == plain.w.z && aimed.weight.x == plain.weight.x &&
              causticAimLightDensity(rect, 0.5f, aimed.density) == causticLightDensity(rect, 0.5f),
          "without targets the emission is not the unaimed one");
}

// Rounding at the rims of cones and cells, at scenes near the origin and far
// from it: an aimed direction carries at least the density of its own cone and
// cell, so nothing weighs thousands of times too much, and hardly any is
// dropped.
void AimedEdges()
{
    std::mt19937 generator(17);
    std::uniform_real_distribution<float> uniform(0.0f, std::nextafter(1.0f, 0.0f));
    auto next = [&] { return uniform(generator); };
    for (const float ratio : {1e-4f, 1e-3f, 1e-2f, 0.1f, 0.4f, 0.65f}) {
        for (const float reach : {1.0f, 100.0f}) {
            for (const bool cells : {false, true}) {
                if (cells && ratio < 1e-2f) continue; // no table has them (CausticTargets)
                int light = 0, dropped = 0;
                constexpr int kSamples = 1000000;
                for (int block = 0; block < 100; ++block) {
                    const float3 at = (float3(next(), next(), next()) - 0.5f) * (2.0f * reach);
                    const LightRecord lamp = Lamp(kLightPoint, false, at, 0.0f);
                    const float distance = 0.5f + 4.0f * next();
                    const float z = 1.0f - 2.0f * next(), phi = 2.0f * kPi * next(), r = std::sqrt(1.0f - z * z);
                    AimList aim = Aim({float4(at + float3(r * std::cos(phi), r * std::sin(phi), z) * distance, ratio * distance)});
                    if (cells) aim = WithCells(aim, at);
                    const CausticAimTerm t = causticAimTerm(aim.entries[1], xyz(lamp.p0), float3(0.0f), kCausticEmitsAround);
                    const float alpha = causticAimAlpha(causticAimAdd(causticAimStart(0u), t), kCausticEmitsAround);
                    const double floor = 0.999 * (1.0 - alpha) / (2.0 * kPi * t.h);
                    for (int i = 0; i < kSamples / 100; ++i) {
                        // Half of them on the rim, where the disk's edge is.
                        const float2 ud = i & 1 ? float2(next(), next())
                                                : float2(std::nextafter(1.0f, 0.0f), next());
                        const CausticEmission e = sampleCausticAimed(aim, lamp, 0u, float2(0.5f, 0.5f), ud,
                                                                     alpha + (1.0f - alpha) * next() * 0.9999f);
                        if (!e.valid) {
                            ++dropped;
                            continue;
                        }
                        // The cell the alias table gives for ud.
                        double share = 1.0;
                        if (cells) {
                            const uint column = uint(ud.x * float(kCausticAimCells));
                            const float4 entry = aim.entries[4u + column];
                            const bool kept = ud.x * float(kCausticAimCells) - float(column) < entry.x;
                            share = double(aim.entries[4u + (kept ? column : asuint(entry.y))].z) * kCausticAimCells;
                        }
                        light += e.density < floor * share;
                    }
                }
                std::printf("edges, radius over distance %g, reach %g%s: %d dropped, %d misweighted\n", ratio, reach,
                            cells ? ", cells" : "", dropped, light);
                Check(light == 0, "an aimed direction without its own cone's density");
            }
        }
    }
    // Directions from the whole cone: the paths lost are too few to see.
    const LightRecord lamp = Lamp(kLightPoint, false, float3(3.0f, -2.0f, 1.0f), 0.0f);
    for (const float ratio : {1e-4f, 1e-3f, 1e-2f, 0.1f}) {
        const AimList aim = Aim({float4(3.5f, 1.0f, 2.0f, ratio * std::sqrt(10.25f))});
        int dropped = 0;
        for (int i = 0; i < 1000000; ++i) {
            const float2 up(next(), next()), ud(next(), next());
            dropped += !sampleCausticAimed(aim, lamp, 0u, up, ud, next()).valid;
        }
        std::printf("edges, radius over distance %g: %d of 1000000 light paths dropped\n", ratio, dropped);
        Check(dropped < 300, "too many aimed light paths dropped at the rim of their cone");
    }
}

// Random smooth chains walked from both ends: a vertex's smooth test with
// (a, b) from the camera end and (b, a) from the light end, and the interior
// walk forwards and backwards (each event entering from one end leaves from
// the other), must agree: C2 membership is the same from either end. A
// refraction scales angles differently on its two sides, so directions near
// the test's tolerance (kCausticSmooth) may be classified differently; the
// smooth events here are exact to rounding, the others well off them.
void Classification()
{
    std::mt19937 generator(3);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    auto unit = [&]() {
        const float z = 1.0f - 2.0f * uniform(generator), phi = 2.0f * kPi * uniform(generator);
        const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
        return float3(r * std::cos(phi), r * std::sin(phi), z);
    };
    int disagreements = 0, events = 0, chains = 0, members = 0, smooth = 0;
    for (int c = 0; c < 20000; ++c) {
        // A chain of up to four events at surfaces of glass (IOR 1.5) or
        // mirrors, object ids 1 and 2; a in each event points back along the
        // chain (to the camera), b on (to the light).
        struct Event {
            float3 n, a, b;
            bool aFront, entering, leaving, glass;
            uint object;
        };
        Event chain[4];
        const int length = 1 + int(uniform(generator) * 4.0f) % 4;
        for (int i = 0; i < length; ++i) {
            Event& e = chain[i];
            e.n = unit();
            e.a = unit();
            e.glass = uniform(generator) < 0.6f;
            e.object = uniform(generator) < 0.8f ? 1u : 2u;
            e.aFront = dot(e.n, e.a) > 0.0f;
            const float3 n = e.aFront ? e.n : -e.n;
            const float cosA = dot(n, e.a);
            const float3 mirror = normalize(n * (2.0f * cosA) - e.a);
            e.b = mirror;
            if (e.glass && uniform(generator) < 0.7f) {
                const float eta = e.aFront ? 1.0f / 1.5f : 1.5f;
                const float k = 1.0f - eta * eta * (1.0f - cosA * cosA);
                if (k > 0.0f) e.b = normalize(n * (eta * cosA - std::sqrt(k)) - e.a * eta);
            }
            // Events that are not smooth: a direction well off the smooth one, or any.
            const float roll = uniform(generator);
            if (roll < 0.1f) {
                e.b = unit();
            } else if (roll < 0.2f) {
                const float3 u = unit();
                e.b = normalize(e.b + normalize(u - e.b * dot(u, e.b)) * 0.2f);
            }
            // Not near grazing on either side: there a refraction magnifies
            // angles enormously, and the ends' tolerances differ.
            if (std::abs(dot(e.n, e.a)) < 0.05f || std::abs(dot(e.n, e.b)) < 0.05f) {
                --i;
                continue;
            }
            // A transmission enters the interior towards the light when a is outside.
            const bool transmitted = e.glass && e.aFront != (dot(e.n, e.b) > 0.0f);
            e.entering = transmitted && e.aFront;
            e.leaving = transmitted && !e.aFront;
        }
        ++chains;
        bool cameraSmooth = true, lightSmooth = true;
        CausticInterior fromCamera = causticOutside(), fromLight = causticOutside();
        for (int i = 0; i < length; ++i) {
            const Event& e = chain[i];
            const float ior = e.glass ? 1.5f : 0.0f;
            const bool forward = causticSmooth(true, ior, e.n, e.a, e.b, e.aFront);
            const bool backward = causticSmooth(true, ior, e.n, e.b, e.a, dot(e.n, e.b) > 0.0f);
            ++events;
            if (forward != backward) ++disagreements;
            smooth += forward;
            cameraSmooth = cameraSmooth && forward;
            if (forward && (e.entering || e.leaving)) fromCamera = causticInteriorStep(fromCamera, e.entering, e.object);
            // The light end meets the events in reverse order; an entry from
            // the camera is an exit from the light.
            const Event& r = chain[length - 1 - i];
            const bool rSmooth = causticSmooth(true, r.glass ? 1.5f : 0.0f, r.n, r.b, r.a, dot(r.n, r.b) > 0.0f);
            lightSmooth = lightSmooth && rSmooth;
            if (rSmooth && (r.entering || r.leaving)) fromLight = causticInteriorStep(fromLight, r.leaving, r.object);
        }
        const bool cameraMember = cameraSmooth && fromCamera.count == 0;
        const bool lightMember = lightSmooth && fromLight.count == 0;
        members += cameraMember;
        if (cameraMember != lightMember) {
            Check(false, "the two ends classify a chain differently");
            break;
        }
    }
    std::printf("classification: %d chains (%d in C2), %d events (%d smooth), %d disagreements\n", chains, members,
                events, smooth, disagreements);
    Check(members > 1000 && smooth < events, "too few chains in C2 or no event that is not smooth");
    Check(disagreements == 0, "the ends' smooth tests disagree");
}

// A perspective camera at `origin` looking along the rotated -z, its image
// plane at distance 1 spanning tanX by tanY (half extents) around the offset
// (offsetX, offsetY); a thin lens of `aperture` radius focused at `focus`.
CameraParams Camera(float tanX, float tanY, float offsetX, float offsetY, float aperture, float focus)
{
    CameraParams camera{};
    camera.inverseProjection[0] = float4(tanX, 0.0f, 0.0f, 0.0f);
    camera.inverseProjection[1] = float4(0.0f, tanY, 0.0f, 0.0f);
    camera.inverseProjection[2] = float4(0.0f, 0.0f, 1.0f, 0.0f);
    camera.inverseProjection[3] = float4(offsetX, offsetY, 0.0f, 1.0f);
    const float3 x = normalize(float3(0.9f, 0.0f, 0.3f));
    const float3 y = normalize(cross(float3(-0.3f, 0.2f, 0.9f), x));
    const float3 z = cross(x, y);
    camera.cameraToWorld[0] = float4(x, 0.0f);
    camera.cameraToWorld[1] = float4(y, 0.0f);
    camera.cameraToWorld[2] = float4(z, 0.0f);
    camera.cameraToWorld[3] = float4(0.3f, 1.2f, -0.5f, 1.0f);
    camera.nearClip = 0.01f;
    camera.farClip = 100.0f;
    camera.apertureRadius = aperture;
    camera.focusDistance = focus;
    camera.orthographic = false;
    return camera;
}

// The camera under a parent that scales world z by 3 and shears x along y,
// as in a rig: camera space is no longer a rotated, uniformly scaled world.
CameraParams Rigged(CameraParams camera)
{
    auto parent = [](float4 v) { return float4(v.x + 0.4f * v.y, v.y, 3.0f * v.z, v.w); };
    for (int r = 0; r < 4; ++r) camera.cameraToWorld[r] = parent(camera.cameraToWorld[r]);
    return camera;
}

// For random pixel positions and lens points: causticProject finds the
// pixel position of cameraRay's ray through a point on it, and
// causticEyeDensity is the density of the pixel samples (one per pixel) per
// unit area at that point, the Jacobian of the projection on the surface.
void CameraEnd(char const* name, CameraParams camera, uint width, uint height)
{
    std::mt19937 generator(7);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    const CausticView view = causticViewOf(camera, width, height);
    Check(view.valid, std::string(name) + ": view");
    const bool lens = hasLens(camera);
    double worstPixel = 0.0, worstDensity = 0.0;
    for (int i = 0; i < 2000; ++i) {
        const float sx = uniform(generator) * float(width), sy = uniform(generator) * float(height);
        const float angle = 2.0f * kPi * uniform(generator), radius = std::sqrt(uniform(generator));
        const float2 lensSample(std::sin(angle) * radius, std::cos(angle) * radius);
        const Ray ray = cameraRay(camera, sx, sy, width, height, lens, lensSample);
        const float t = 1.0f + 4.0f * uniform(generator);
        const float3 z = ray.origin + ray.direction * t;
        const float3 lensPoint =
            lens ? float3(lensSample.x * camera.apertureRadius, lensSample.y * camera.apertureRadius, 0.0f) : float3(0.0f);
        const CausticPixel pixel = causticProject(view, camera, lensPoint, z, width, height);
        Check(pixel.valid, std::string(name) + ": projection valid");
        worstPixel = std::max(worstPixel, double(std::max(std::abs(pixel.sx - sx), std::abs(pixel.sy - sy))));
        // A surface at z facing the eye at a random angle.
        float3 ng = normalize(-ray.direction + float3(uniform(generator), uniform(generator), uniform(generator)) - 0.5f);
        if (dot(ng, ray.direction) > -0.2f) ng = -ray.direction;
        const float3 t1 = normalize(cross(ng, std::abs(ng.x) < 0.9f ? float3(1.0f, 0.0f, 0.0f) : float3(0.0f, 1.0f, 0.0f)));
        const float3 t2 = cross(ng, t1);
        const float h = 2e-3f * t;
        auto at = [&](float3 p) { return causticProject(view, camera, lensPoint, p, width, height); };
        const CausticPixel px0 = at(z - t1 * h), px1 = at(z + t1 * h), py0 = at(z - t2 * h), py1 = at(z + t2 * h);
        const double j00 = (double(px1.sx) - px0.sx) / (2.0 * h), j10 = (double(px1.sy) - px0.sy) / (2.0 * h);
        const double j01 = (double(py1.sx) - py0.sx) / (2.0 * h), j11 = (double(py1.sy) - py0.sy) / (2.0 * h);
        const double jacobian = std::abs(j00 * j11 - j01 * j10);
        const float4 eye = transformRows(float4(lensPoint, 1.0f), camera.cameraToWorld[0], camera.cameraToWorld[1],
                                         camera.cameraToWorld[2], camera.cameraToWorld[3]);
        const double density = causticEyeDensity(view, float3(eye.x, eye.y, eye.z), z, ng);
        worstDensity = std::max(worstDensity, std::abs(density / jacobian - 1.0));
    }
    std::printf("%s: largest pixel error %.2e, largest relative density error %.2e\n", name, worstPixel, worstDensity);
    Check(worstPixel <= 2e-3, std::string(name) + ": causticProject does not invert cameraRay");
    Check(worstDensity <= 2e-3, std::string(name) + ": the eye density is not the pixel samples' density");
}

void CameraEnds()
{
    CameraEnd("pinhole", Camera(0.5f, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f), 64, 64);
    CameraEnd("non-square image", Camera(0.8f, 0.45f, 0.0f, 0.0f, 0.0f, 0.0f), 160, 90);
    // Pixels twice as wide as high: the plane's aspect differs from the image's.
    CameraEnd("non-square pixels", Camera(0.8f, 0.2f, 0.0f, 0.0f, 0.0f, 0.0f), 80, 40);
    CameraEnd("aperture offset", Camera(0.5f, 0.4f, 0.1f, -0.05f, 0.0f, 0.0f), 96, 72);
    CameraEnd("thin lens", Camera(0.6f, 0.4f, 0.0f, 0.0f, 0.08f, 2.5f), 120, 80);
    CameraEnd("scaled and sheared parent", Rigged(Camera(0.5f, 0.4f, 0.0f, 0.0f, 0.0f, 0.0f)), 96, 72);
    CameraEnd("scaled and sheared parent, thin lens", Rigged(Camera(0.6f, 0.4f, 0.0f, 0.0f, 0.08f, 2.5f)), 120, 80);
}

// The strength of dispersedIor for an IOR and an Abbe number.
float Strength(float ior, float abbe)
{
    return (ior - 1.0f) / (abbe * (1.0f / (0.4861f * 0.4861f) - 1.0f / (0.6563f * 0.6563f)));
}

void Dispersion()
{
    const float strength = Strength(1.5f, 20.0f);
    Check(dispersedIor(1.5f, strength, 0.0f) == 1.5f && dispersedIor(1.5f, strength, -1.0f) == 1.5f,
          "no wavelength: the material's own IOR");
    Check(Near(dispersedIor(1.5f, strength, 0.5876f), 1.5f, 1e-6f), "the d line's IOR");
    Check(Near((dispersedIor(1.5f, strength, 0.4861f) - dispersedIor(1.5f, strength, 0.6563f)) * 20.0f, 0.5f, 1e-4f),
          "the Abbe number");
    Check(dispersedIor(1.5f, 0.0f, 0.4f) == 1.5f, "no dispersion: one IOR");
    // Refractions out of the glass, at one wavelength from either end: at
    // angles up to a hair below the critical one the ends agree on the event
    // of that wavelength; the event of another is smooth for neither.
    const float3 n(0.0f, 0.0f, 1.0f);
    for (int step = 0; step <= 30; ++step) {
        const float l = 0.4f + 0.01f * float(step);
        const float ior = dispersedIor(1.5f, strength, l);
        for (const float share : {0.2f, 0.7f, 0.95f, 0.99f}) {
            const float sine = share / ior;
            const float3 inside(sine, 0.0f, -std::sqrt(1.0f - sine * sine));
            const float3 outside(-share, 0.0f, std::sqrt(1.0f - share * share));
            Check(causticSmooth(true, ior, n, inside, outside, false), "a refraction out at its wavelength");
            Check(causticSmooth(true, ior, n, outside, inside, true), "the same refraction walked the other way");
        }
        const float other = dispersedIor(1.5f, strength, l < 0.55f ? 0.7f : 0.4f);
        const float3 inside(0.6f, 0.0f, -0.8f);
        const float3 outside(-0.6f * ior, 0.0f, std::sqrt(1.0f - 0.36f * ior * ior));
        Check(!causticSmooth(true, other, n, inside, outside, false) &&
                  !causticSmooth(true, other, n, outside, inside, true),
              "a refraction at another wavelength is not smooth");
        // Beyond the critical angle: the mirror event, from both ends.
        const float3 a(0.8f, 0.0f, -0.6f), b(-0.8f, 0.0f, -0.6f);
        Check(causticSmooth(true, ior, n, a, b, false) && causticSmooth(true, ior, n, b, a, false),
              "total internal reflection");
    }
}

// A scene for the whole integrator without a renderer: a diffuse floor
// (y = 0), convex glass above it and one light above the glass.
constexpr int kFloor = -1, kLamp = -2;  // kLamp: a triangle lamp, which is geometry
struct TestHit {
    SurfaceHit surface;
    int object = kFloor;
};
struct TestShading {
    TestHit hit;
};
struct Glass {
    std::vector<float4> planes;  // dot(n, p) <= w inside
    float ior;
    float strength;              // dispersedIor's; 0: not dispersive
};

struct TestBackend {
    std::vector<Glass> const* glass = nullptr;
    LightRecord lamp{};
    int depth = 12;
    float albedo = 0.5f;  // the floor's
    Rng rng = {0u};
    uint blockers = 0u;
    // The wavelength as setDispersionWavelength left it, and the ones that
    // dispersive glass was shaded with since the caller cleared them.
    float wavelength = 0.0f;
    std::vector<float> shaded;
    std::vector<double>* film = nullptr;
    AimList const* aim = nullptr;

    bool lampHit(TestHit const& hit) const { return hit.object == kLamp; }
    bool lampShines(TestHit const& hit) const
    {
        return lampHit(hit) && (hit.surface.front_face || (lamp.info.y & kLightTwoSided) != 0u);
    }
    bool isDispersive(TestHit const& hit) const { return hit.object >= 0 && (*glass)[hit.object].strength != 0.0f; }

    TestHit intersect(PathRay const& ray) const
    {
        TestHit best;
        best.surface = SurfaceHit{};
        const float3 o = ray.ray.origin, d = ray.ray.direction;
        float t = ray.ray.tfar;
        float3 n(0.0f, 1.0f, 0.0f);
        bool found = false, front = true;
        uint primitive = 0u;
        if (d.y < 0.0f && -o.y / d.y > ray.ray.tnear && -o.y / d.y < t) {
            t = -o.y / d.y;
            found = true;
        }
        for (size_t g = 0; g < glass->size(); ++g) {
            float enter = -infinity(), leave = infinity();
            int in = -1, out = -1;
            std::vector<float4> const& planes = (*glass)[g].planes;
            for (size_t i = 0; i < planes.size(); ++i) {
                const float slope = dot(xyz(planes[i]), d), gap = planes[i].w - dot(xyz(planes[i]), o);
                if (slope < 0.0f && gap / slope > enter) {
                    enter = gap / slope;
                    in = int(i);
                } else if (slope > 0.0f && gap / slope < leave) {
                    leave = gap / slope;
                    out = int(i);
                }
            }
            if (in < 0 || out < 0 || !(enter < leave)) continue;
            const bool outside = enter > ray.ray.tnear;
            const float s = outside ? enter : leave;
            if (!(s > ray.ray.tnear) || !(s < t)) continue;
            t = s;
            found = true;
            front = outside;
            best.object = int(g);
            primitive = uint(outside ? in : out);
            n = xyz(planes[primitive]);
        }
        if (lamp.info.x == kLightTriangle) {
            const float3 normal = normalize(xyz(lamp.n)), a = xyz(lamp.p0), b = xyz(lamp.u), c = xyz(lamp.v);
            const float s = dot(a - o, normal) / dot(d, normal);
            const float3 p = o + d * s;
            auto side = [&](float3 from, float3 to) { return dot(cross(to - from, p - from), normal); };
            const float ab = side(a, b), bc = side(b, c), ca = side(c, a);
            if (s > ray.ray.tnear && s < t && ((ab >= 0.0f && bc >= 0.0f && ca >= 0.0f) || (ab <= 0.0f && bc <= 0.0f && ca <= 0.0f))) {
                t = s;
                found = true;
                front = dot(d, normal) < 0.0f;
                best.object = kLamp;
                primitive = 0u;
                n = normal;
            }
        }
        if (!found) return best;
        SurfaceHit& hit = best.surface;
        hit.valid = true;
        hit.o = o;
        hit.d = d;
        hit.p = o + d * t;
        hit.t = t;
        hit.front_face = front;
        hit.n = hit.n_g = front ? n : -n;
        hit.instance = uint(best.object + 2);
        hit.primitive = primitive;
        hit.offsetError = hitOffsetError(o, t, 0.0f);
        hit.ray_footprint = ray.footprint;
        return best;
    }

    TestShading prepare(TestHit const& hit)
    {
        if (isDispersive(hit)) shaded.push_back(wavelength);
        return {hit};
    }

    BsdfEvaluation evaluate(TestHit const& hit, float3 wi) const
    {
        BsdfEvaluation e = {float3(0.0f), 0.0f, true, float3(0.0f)};
        const float cosine = dot(hit.surface.n, normalize(wi));
        if (hit.object != kFloor || !(cosine > 0.0f)) return e;
        e.value = e.diffuse = float3(albedo * cosine / kPi);
        e.pdf = cosine / kPi;
        return e;
    }

    MaterialResult shade(TestShading const& shading, MaterialQuery const& query)
    {
        TestHit const& hit = shading.hit;
        MaterialResult r;
        r.sample = noBsdfSample();
        r.light = invalidBsdfEvaluation();
        r.medium = noMedium();
        r.interior = false;
        r.ior = 1.0f;
        r.sampleDiffuse = float3(0.0f);
        if (query.evaluateLight) r.light = evaluate(hit, query.lightWi);
        if (query.evaluateOnly) return r;
        BsdfSample& s = r.sample;
        if (lampHit(hit)) {
            if (lampShines(hit)) s.emission = xyz(lamp.radiance);
            return r;
        }
        s.scattered = true;
        const float3 n = hit.surface.n;
        const float3 a = -normalize(hit.surface.d);
        if (hit.object == kFloor) {
            s.wi = causticCosineDirection(n, float2(query.xi.x, query.xi.y));
            s.pdf = dot(n, s.wi) / kPi;
            s.color = float3(albedo);
            s.scattered = s.pdf > 0.0f;
            r.sampleDiffuse = float3(1.0f);
            return r;
        }
        Glass const& g = (*glass)[hit.object];
        const float ior = dispersedIor(g.ior, g.strength, wavelength);
        const float eta = hit.surface.front_face ? 1.0f / ior : ior;
        const float cosA = dot(n, a);
        const float k = 1.0f - eta * eta * (1.0f - cosA * cosA);
        float reflectance = 1.0f;
        if (k > 0.0f) {
            const float cosT = std::sqrt(k);
            const float rs = (eta * cosA - cosT) / (eta * cosA + cosT), rp = (cosA - eta * cosT) / (cosA + eta * cosT);
            reflectance = 0.5f * (rs * rs + rp * rp);
        }
        s.delta = true;
        s.color = float3(1.0f);
        s.transmitted = query.xi.z >= reflectance;
        s.pdf = s.transmitted ? 1.0f - reflectance : reflectance;
        s.wi = normalize(s.transmitted ? n * (eta * cosA - std::sqrt(k)) - a * eta : n * (2.0f * cosA) - a);
        if (entersMedium(s, hit.surface.front_face)) {
            r.interior = true;
            r.ior = ior;
        }
        return r;
    }

    uint mediumObject(TestHit const& hit) const { return hit.surface.instance; }
    bool supportsNee(TestShading const&) const { return true; }
    bool provenOpaque(TestHit const&) const { return true; }
    bool reflectionOnly(TestShading const&) const { return false; }
    float cutoutOpacity(TestHit const&) const { return 1.0f; }
    bool thinTransmissive(TestHit const&) const { return false; }
    BsdfSample thinSample(TestHit const&, float4) const { return noBsdfSample(); }
    bool occludedByOpaque(PathRay const& ray) const { return intersect(ray).surface.valid; }
    bool mayHaveCutouts() const { return false; }
    TestHit intersectNonOpaque(PathRay const& ray) const { return intersect(ray); }
    float3 environmentRadiance(float3, float) const { return float3(0.0f); }
    EnvironmentLightSample sampleEnvironment(float4, float) const { return {float3(0.0f, 1.0f, 0.0f), float3(0.0f), 0.0f}; }
    float environmentPdf(float3) const { return 0.0f; }
    EnvironmentLobes environmentLobes(float3, float) const { return {float3(0.0f), float3(0.0f)}; }
    bool lightLobes() const { return false; }
    bool environmentMis() const { return true; }
    int maxDepth() const { return depth; }
    int rouletteDepth() const { return 64; }
    uint lightCount() const { return 1u; }
    uint analyticLightCount() const { return lamp.info.x == kLightTriangle ? 0u : 1u; }
    LightRecord light(uint) const { return lamp; }
    // The lamp, then the (black) dome, which is never chosen.
    float4 lightAlias(uint i) const { return i == 0u ? float4(1.0f, asfloat(0u), 1.0f, 0.0f) : float4(0.0f, asfloat(0u), 0.0f, 0.0f); }
    float3 lightTexture(uint, float2) const { return float3(1.0f); }
    uint lightLinkMask(TestHit const&) const { return ~0u; }
    uint shadowLinkMask(TestHit const&) const { return ~0u; }
    bool neutralBackdrop(TestHit const&) const { return false; }
    bool shadowCatcher(TestHit const&) const { return false; }
    bool onCurve(TestHit const&) const { return false; }
    float emitterPdfArea(TestHit const& hit) const { return lampShines(hit) ? lamp.n.w / lamp.v.w : 0.0f; }
    uint emitterSphere(TestHit const&) const { return kNoEmitterSphere; }
    bool varyingEmitters() const { return false; }
    float3 emitterRadiance(LightRecord const&, float2, PathRay const&, float) const { return float3(0.0f); }
    void pathWeight(float3) const {}

    bool mneeEnabled() const { return false; }
    bool mneeMayMeetGlass(PathRay const&) const { return false; }
    float smoothGlassIor(TestHit const&) const { return 0.0f; }
    bool emitterTwoSided(TestHit const&) const { return (lamp.info.y & kLightTwoSided) != 0u; }
    bool emitterMnee(TestHit const&) const { return false; }
    MneeFrame surfaceFrame(TestHit const&) const { return invalidMneeFrame(); }

    bool dispersive(TestHit const& hit) const { return isDispersive(hit); }
    void setDispersionWavelength(float micrometres) { wavelength = micrometres; }
    bool causticSmoothLobes(TestHit const& hit) const { return hit.object >= 0; }
    float causticIor(TestHit const& hit) const { return causticIorAt(hit, 0.0f); }
    float causticIorAt(TestHit const& hit, float l) const
    {
        return hit.object >= 0 ? dispersedIor((*glass)[hit.object].ior, (*glass)[hit.object].strength, l) : 0.0f;
    }
    bool causticNoCutout(TestHit const&) const { return true; }
    bool emitterCaustic(TestHit const& hit) const { return lampHit(hit); }
    uint causticAimTargets() const { return aim ? aim->causticAimTargets() : 0u; }
    float4 causticAimEntry(uint i) const { return aim->causticAimEntry(i); }
    uint causticLightCount() const { return 1u; }
    float4 causticAlias(uint) const { return float4(1.0f, asfloat(0u), 1.0f, asfloat(0u)); }
    bool causticTraced(uint) const { return true; }
    void causticSplat(uint, float3 value)
    {
        (*film)[0] += value.x;
        (*film)[1] += value.y;
        (*film)[2] += value.z;
    }
};

using TestTracer = PathTracer<TestBackend, TestHit, TestShading>;

// A box, or with `apex` a prism of triangular section along z.
Glass Solid(float3 low, float3 high, bool apex, float ior, float strength)
{
    Glass g;
    g.ior = ior;
    g.strength = strength;
    g.planes = {float4(0.0f, -1.0f, 0.0f, -low.y), float4(0.0f, 0.0f, 1.0f, high.z), float4(0.0f, 0.0f, -1.0f, -low.z)};
    if (!apex) {
        g.planes.push_back(float4(0.0f, 1.0f, 0.0f, high.y));
        g.planes.push_back(float4(1.0f, 0.0f, 0.0f, high.x));
        g.planes.push_back(float4(-1.0f, 0.0f, 0.0f, -low.x));
        return g;
    }
    const float3 top(0.5f * (low.x + high.x), high.y, 0.0f);
    const float3 right = normalize(float3(high.y - low.y, high.x - top.x, 0.0f));
    const float3 left(-right.x, right.y, 0.0f);
    g.planes.push_back(float4(right, dot(right, top)));
    g.planes.push_back(float4(left, dot(left, top)));
    return g;
}

SampleSettings Settings(uint paths, uint debug, uint contributions)
{
    SampleSettings s{};
    s.exposureScale = 1.0f;
    s.contributions = contributions;
    s.luminance = float3(0.27f, 0.67f, 0.06f);
    s.metersPerUnit = 1.0f;
    s.pixelFilter = 0u;
    s.sobolGroups = kSobolGroups;
    s.causticPaths = paths;
    s.causticMass = 1.0f;
    s.causticDebug = debug;
    return s;
}

// The light of an image per channel (the sum of its pixels, the mean over
// `rounds` samples of each pixel and of the light paths), its standard error,
// and the light paths' share.
struct Light {
    double mean[3] = {0.0, 0.0, 0.0};
    double error[3] = {0.0, 0.0, 0.0};
    double splats[3] = {0.0, 0.0, 0.0};
};

constexpr uint kSize = 8u;

Light Render(std::vector<Glass> const& glass, LightRecord const& lamp, CameraParams const& camera, uint paths,
             uint debug, uint rounds, uint seed, int depth, uint contributions = kContributionAll, float albedo = 0.5f,
             float clamp = 0.0f, AimList const* aim = nullptr)
{
    SampleSettings settings = Settings(paths, debug, contributions);
    settings.indirectClamp = clamp;
    Light light;
    double squares[3] = {0.0, 0.0, 0.0};
    // Independent batches: the samples of one pixel are a low-discrepancy sequence.
    constexpr uint kBatches = 32u;
    int bad = 0, repeated = 0, drawn = 0, coloured = 0;
    for (uint batch = 0u; batch < kBatches; ++batch) {
        std::vector<double> sum(3, 0.0), splats(3, 0.0);
        const uint base = tea64(seed, batch);
        TestTracer tracer;
        tracer.backend.glass = &glass;
        tracer.backend.lamp = lamp;
        tracer.backend.depth = depth;
        tracer.backend.albedo = albedo;
        tracer.backend.film = &splats;
        tracer.backend.aim = aim;
        for (uint sample = 0u; sample < rounds / kBatches; ++sample) {
            for (uint pixel = 0u; pixel < kSize * kSize; ++pixel) {
                tracer.path.sampler = {sample, tea64(pixel, base), 0u, kSobolGroups};
                tracer.backend.rng.state = tea64(pixel ^ base, sample);
                const float3 c = tracer.renderSample(camera, pixel % kSize, pixel / kSize, kSize, kSize, settings).color;
                sum[0] += c.x;
                sum[1] += c.y;
                sum[2] += c.z;
            }
            float former = 0.0f;
            for (uint t = 0u; t < paths; ++t) {
                const uint pathSeed = causticPathSeed(t, base);
                tracer.path.sampler = {sample, pathSeed, 0u, kSobolGroups};
                tracer.backend.rng.state = causticPathRng(pathSeed, sample);
                tracer.backend.shaded.clear();
                const std::vector<double> before = splats;
                tracer.traceCausticPath(camera, kSize, kSize, settings);
                // One wavelength per light path, drawn before the first
                // dispersive glass is shaded and its own (two in a row are
                // equal only by the numbers' rounding); the
                // light it leaves has that wavelength's channel weights (the
                // lamp and the floor are grey), or is grey without one.
                std::vector<float> const& shaded = tracer.backend.shaded;
                float3 w(1.0f);
                if (shaded.empty()) {
                    bad += tracer.backend.wavelength != 0.0f;
                } else {
                    bad += !(shaded[0] > 0.0f);
                    repeated += shaded[0] == former;
                    ++drawn;
                    for (float l : shaded) bad += l != shaded[0];
                    former = shaded[0];
                    w = dispersionWeights(0u, shaded[0]);
                }
                const double left[3] = {splats[0] - before[0], splats[1] - before[1], splats[2] - before[2]};
                const double total = left[0] + left[1] + left[2], weights = w.x + w.y + w.z;
                const double share[3] = {w.x / weights, w.y / weights, w.z / weights};
                for (int c = 0; c < 3; ++c) coloured += std::abs(left[c] - share[c] * total) > 1e-5 * total + 1e-9;
            }
        }
        for (int c = 0; c < 3; ++c) {
            const double value = (sum[c] + splats[c]) / double(rounds / kBatches);
            light.mean[c] += value / kBatches;
            squares[c] += value * value / kBatches;
            light.splats[c] += splats[c] / double(rounds / kBatches) / kBatches;
        }
    }
    for (int c = 0; c < 3; ++c)
        light.error[c] = std::sqrt(std::max(0.0, squares[c] - light.mean[c] * light.mean[c]) / (kBatches - 1u));
    Check(bad == 0, std::to_string(bad) + " light paths with another wavelength than their own");
    Check(repeated <= 1 + drawn / 100000, std::to_string(repeated) + " light paths with the wavelength of the one before");
    Check(coloured == 0, std::to_string(coloured) + " channels of light paths without their wavelength's weight");
    return light;
}

// Below the glass, looking down at the floor, of which it sees `reach` half
// units to each side. Every pixel covers the same area of the floor, so the
// image's sum is the light on the part it sees.
CameraParams Below(float reach)
{
    CameraParams camera{};
    camera.inverseProjection[0] = float4(reach, 0.0f, 0.0f, 0.0f);
    camera.inverseProjection[1] = float4(0.0f, reach, 0.0f, 0.0f);
    camera.inverseProjection[2] = float4(0.0f, 0.0f, 1.0f, 0.0f);
    camera.inverseProjection[3] = float4(0.0f, 0.0f, 0.0f, 1.0f);
    camera.cameraToWorld[0] = float4(1.0f, 0.0f, 0.0f, 0.0f);
    camera.cameraToWorld[1] = float4(0.0f, 0.0f, -1.0f, 0.0f);
    camera.cameraToWorld[2] = float4(0.0f, 1.0f, 0.0f, 0.0f);
    camera.cameraToWorld[3] = float4(0.0f, 0.5f, 0.0f, 1.0f);
    camera.nearClip = 0.001f;
    camera.farClip = 100.0f;
    return camera;
}

// The path tracer without the pass, both strategies, and either alone
// (causticDebug) agree per channel; the light paths have between a fifth and
// four fifths of the weight. aim: where the light paths are aimed at.
void Estimators(char const* name, std::vector<Glass> const& glass, int depth, uint rounds, LightRecord const& lamp,
                AimList const* aim = nullptr, uint paths = 4u)
{
    const CameraParams camera = Below(1.6f);
    const Light off = Render(glass, lamp, camera, 0u, 0u, rounds, 1u, depth);
    auto render = [&](uint debug, uint seed) {
        return Render(glass, lamp, camera, paths, debug, rounds, seed, depth, kContributionAll, 0.5f, 0.0f, aim);
    };
    const Light both = render(0u, 2u);
    const Light camera1 = render(kCausticDebugPathTracer, 3u);
    const Light light1 = render(kCausticDebugLightTracer, 4u);
    const double share = both.splats[1] / light1.splats[1];
    std::printf("%s: light paths weigh %.2f\n", name, share);
    for (int c = 0; c < 3; ++c) {
        std::printf("  channel %d: off %.4f (%.4f), both %.4f (%.4f), camera paths %.4f (%.4f), light paths %.4f (%.4f; %.4f of it theirs)\n",
                    c, off.mean[c], off.error[c], both.mean[c], both.error[c], camera1.mean[c], camera1.error[c],
                    light1.mean[c], light1.error[c], light1.splats[c]);
        Check(light1.splats[c] > 0.1 * off.mean[c], std::string(name) + ": the caustic is too weak to tell");
        for (Light const* test : {&both, &camera1, &light1}) {
            const double bound = 4.0 * std::sqrt(off.error[c] * off.error[c] + test->error[c] * test->error[c]);
            Check(std::abs(test->mean[c] - off.mean[c]) <= bound, std::string(name) + ": the strategies differ");
        }
    }
    Check(share > 0.2 && share < 0.8, std::string(name) + ": one strategy has nearly all of the weight");
}

void DispersiveScenes(uint rounds)
{
    LightRecord lamp = Record(kLightRect, false);
    lamp.p0 = float4(-0.3f, 1.6f, 0.0f, 0.0f);
    lamp.u = float4(0.23f, 0.0f, 0.0f, 0.0f);
    lamp.v = float4(0.0f, 0.0f, 0.23f, 0.2116f);
    lamp.n = float4(0.0f, -1.0f, 0.0f, 1.0f);
    lamp.radiance = float4(10.0f, 10.0f, 10.0f, 0.0f);
    lamp.lobes = float4(1.0f, 1.0f, 1.0f, 1.0f);
    const float strength = Strength(1.5f, 10.0f);
    const Glass prism = Solid(float3(-0.4f, 0.6f, -0.4f), float3(0.4f, 1.1f, 0.4f), true, 1.5f, strength);
    const Glass plain = Solid(float3(-0.7f, 1.25f, -0.4f), float3(0.1f, 1.35f, 0.4f), false, 1.6f, 0.0f);
    const Glass slab = Solid(float3(-0.7f, 1.25f, -0.4f), float3(0.1f, 1.35f, 0.4f), false, 1.4f, Strength(1.4f, 15.0f));
    Estimators("ordinary prism", {Solid(float3(-0.4f, 0.6f, -0.4f), float3(0.4f, 1.1f, 0.4f), true, 1.5f, 0.0f)}, 12, rounds, lamp);
    Estimators("dispersive prism", {prism}, 12, rounds, lamp);
    Estimators("ordinary slab over a dispersive prism", {plain, prism}, 12, rounds, lamp);
    Estimators("two dispersive solids", {slab, prism}, 12, rounds, lamp);
    Estimators("dispersive prism, few bounces", {prism}, 4, rounds, lamp);
    // A lamp beside a prism whose sloping side reflects its light totally, down
    // through the bottom.
    Glass reflector;
    reflector.ior = 1.5f;
    reflector.strength = strength;
    const float3 slope(0.5f, std::sqrt(0.75f), 0.0f);
    reflector.planes = {float4(0.0f, -1.0f, 0.0f, -0.6f), float4(-1.0f, 0.0f, 0.0f, 0.4f),
                        float4(slope, dot(slope, float3(-0.4f, 1.1f, 0.0f))), float4(0.0f, 0.0f, 1.0f, 0.4f),
                        float4(0.0f, 0.0f, -1.0f, 0.4f)};
    lamp.p0 = float4(-1.0f, 0.85f, 0.0f, 0.0f);
    lamp.u = float4(0.0f, 0.15f, 0.0f, 0.0f);
    lamp.v = float4(0.0f, 0.0f, 0.15f, 0.09f);
    lamp.n = float4(1.0f, 0.0f, 0.0f, 1.0f);
    Estimators("total reflection in a dispersive prism", {reflector}, 12, rounds, lamp);
}

// Far from the origin the positions are rounded to a visible part of a small
// lamp or a narrow cone, so the two ends of a path find different normals of
// a round lamp near grazing, and different sides of a rim. The weights' sum
// is then off 1 for single paths; its mean over the light paths is bounded.
void AimedFar()
{
    std::mt19937 generator(29);
    std::uniform_real_distribution<float> uniform(0.0f, std::nextafter(1.0f, 0.0f));
    auto next = [&] { return uniform(generator); };
    const std::vector<Glass> none;
    std::vector<double> film(3, 0.0);
    struct Case {
        uint type;
        float size, sine, away;
        double limit;
    };
    for (Case const& c : {Case{kLightSphere, 0.01f, 0.15f, 100.0f, 5e-3}, Case{kLightSphere, 0.01f, 0.15f, 1000.0f, 5e-3},
                          Case{kLightRect, 0.2f, 1e-3f, 100.0f, 1e-3}, Case{kLightRect, 0.2f, 1e-3f, 1000.0f, 1e-3}}) {
        const float3 centre = float3(c.away, c.away, c.away) + float3(0.3f, 2.0f, -0.2f);
        const LightRecord lamp = Lamp(c.type, false, centre, c.size);
        const AimList aim = Aim({float4(centre + normalize(float3(0.2f, -1.0f, 0.06f)) * 2.0f, 2.0f * c.sine)});
        TestTracer tracer;
        tracer.backend.glass = &none;
        tracer.backend.lamp = lamp;
        tracer.backend.film = &film;
        tracer.backend.aim = &aim;
        tracer.settings = Settings(4u, 0u, kContributionAll);
        tracer.path.causticCandidate = true;
        tracer.path.causticChain = 1;
        tracer.path.causticInterior = 0;
        double sum = 0.0;
        int paths = 0, off = 0;
        for (int i = 0; i < 500000; ++i) {
            const float2 up(next(), next()), ud(next(), next());
            const CausticEmission e = sampleCausticAimed(tracer.backend, lamp, 0u, up, ud, next());
            if (!e.valid) continue;
            const float lightSide = 4.0f * causticAimLightDensity(lamp, 1.0f, e.density);
            const float cameraSide = lightSide * std::exp(4.0f * (next() - 0.5f));
            tracer.path.causticDensity = cameraSide;
            const float t = 0.5f + 3.0f * next();
            PathRay ray;
            ray.ray = makeRay(e.p + e.w * t, normalize(-e.w));
            ray.footprint = emptyFootprint();
            const LightHitTextured hit = intersectLight(lamp, ray.ray, 100.0f, ray.ray.origin);
            if (!hit.hit.hit) continue;
            const float weight = tracer.causticLightWeight(0u, lamp, ray.ray.origin + ray.ray.direction * hit.hit.t,
                                                           -normalize(ray.ray.direction));
            const double share = double(weight) + powerHeuristic(lightSide, cameraSide) - 1.0;
            sum += share;
            off += std::abs(share) > 1e-3;
            ++paths;
        }
        std::printf("weights, %s %g from the origin: %.2f %% of the paths off 1 by over 1e-3, mean %+.1e\n",
                    c.type == kLightRect ? "rect" : "sphere", double(c.away), 100.0 * off / paths, sum / paths);
        Check(paths > 400000, "far lamps: too few paths to tell");
        Check(std::abs(sum / paths) < c.limit, "far lamps: the weights' sum is off 1 in the mean");
    }
}

// The same with light paths aimed at the glass, for every kind of light the
// path tracer can reach. Point lights: the aimed light paths against unaimed.
void AimedScenes(uint rounds)
{
    const Glass prism = Solid(float3(-0.4f, 0.6f, -0.4f), float3(0.4f, 1.1f, 0.4f), true, 1.5f, 0.0f);
    const float4 around(0.0f, 0.8f, 0.0f, 0.65f);
    const float3 centre(-0.3f, 2.6f, 0.0f);
    AimList const one = Aim({around});
    for (NamedLamp lamp : Lamps(centre, 0.45f)) {
        lamp.light.radiance = float4(10.0f, 10.0f, 10.0f, 0.0f);
        if (lamp.light.info.x == kLightPoint) {
            Light light[2];
            for (uint aimed = 0u; aimed < 2u; ++aimed)
                light[aimed] = Render({prism}, lamp.light, Below(1.6f), 64u, 0u, rounds, 21u + aimed, 12,
                                      kContributionAll, 0.5f, 0.0f, aimed ? &one : nullptr);
            for (int c = 0; c < 3; ++c) {
                std::printf("aimed, point light, channel %d: unaimed %.4f (%.4f; %.4f from light paths), aimed %.4f (%.4f; %.4f)\n",
                            c, light[0].mean[c], light[0].error[c], light[0].splats[c], light[1].mean[c],
                            light[1].error[c], light[1].splats[c]);
                Check(light[0].splats[c] > 0.1 * light[0].mean[c], "point light: the caustic is too weak to tell");
                Check(std::abs(light[0].mean[c] - light[1].mean[c]) <= 4.0 * std::hypot(light[0].error[c], light[1].error[c]),
                      "point light: aimed light paths change the light");
            }
            Check(light[1].error[1] < 0.5 * light[0].error[1], "point light: aiming does not lower the noise");
            continue;
        }
        // Light paths per round that leave both strategies weight.
        const uint paths = lamp.light.info.x == kLightSphere ? 12u : lamp.light.info.x == kLightTriangle ? 1u : 4u;
        Estimators(("aimed, " + lamp.name).c_str(), {prism}, 12, rounds, lamp.light, &one, paths);
    }
    LightRecord sphere = Lamp(kLightSphere, false, centre, 0.45f);
    sphere.radiance = float4(10.0f, 10.0f, 10.0f, 0.0f);
    LightRecord rect = Lamp(kLightRect, false, centre, 0.45f);
    rect.radiance = float4(10.0f, 10.0f, 10.0f, 0.0f);
    const AimList inside = Aim({float4(centre, 0.8f), around});
    Estimators("aimed, light inside a target", {prism}, 12, rounds, sphere, &inside, 24u);
    const AimList overlapping = Aim({around, float4(0.2f, 0.9f, 0.1f, 0.5f), float4(-0.3f, 0.7f, -0.2f, 0.45f)});
    Estimators("aimed, overlapping targets", {prism}, 12, rounds, rect, &overlapping);
    const Glass beside = Solid(float3(-1.0f, 1.3f, -0.4f), float3(-0.5f, 1.35f, 0.4f), false, 1.5f, 0.0f);
    Estimators("aimed, a glass that is no target", {prism, beside}, 12, rounds, rect, &one);
    const AimList cells = WithCells(one, centre);
    Estimators("aimed, cells", {prism}, 12, rounds, rect, &cells);
}

// The weights of one path from its two ends, each from what that end knows:
// the light path from the emission it drew, the path tracer from the point
// where its ray crosses the light and the ray's direction, given any density
// of the path tracer's. They add up to 1, except where the direction is on the
// rim of a cone or a cell, up to rounding: those paths are left out. Near
// grazing on a round light the rounding of a ray moves the normal where it
// meets the light, and with it the cosine in the density, by a share that
// grows with 1 / cosine^2; below a cosine of 0.02 (0.04 % of the light) that
// is no small share any more.
void AimedWeights()
{
    const float3 centre(0.3f, 2.0f, -0.2f);
    const float3 far = centre + float3(-3.0f, 0.5f, 1.0f);
    std::vector<std::pair<std::string, AimList>> lists;
    lists.push_back({"overlapping", Aim({float4(0.2f, 0.0f, 0.0f, 0.5f), float4(0.5f, -0.5f, 0.1f, 0.7f), float4(0.3f, 4.0f, 0.0f, 0.4f)})});
    lists.push_back({"wide", Aim({float4(0.4f, 0.0f, 0.0f, 1.25f), float4(0.3f, 0.8f, 0.4f, 0.8f), float4(far, 0.1f)}, true)});
    lists.push_back({"cells", WithCells(Aim({float4(0.2f, 0.0f, 0.0f, 0.5f), float4(0.5f, -0.5f, 0.1f, 0.7f)}), centre)});
    std::mt19937 generator(23);
    std::uniform_real_distribution<float> uniform(0.0f, std::nextafter(1.0f, 0.0f));
    auto next = [&] { return uniform(generator); };
    const std::vector<Glass> none;
    std::vector<double> film(3, 0.0);
    for (NamedLamp const& lamp : Lamps(centre, 0.3f)) {
        if (lamp.light.info.x == kLightPoint) continue;  // no ray finds it
        for (auto const& [listName, aim] : lists) {
            const std::string name = lamp.name + ", " + listName;
            TestTracer tracer;
            tracer.backend.glass = &none;
            tracer.backend.lamp = lamp.light;
            tracer.backend.film = &film;
            tracer.backend.aim = &aim;
            tracer.settings = Settings(4u, 0u, kContributionAll);
            tracer.path.causticCandidate = true;
            tracer.path.causticChain = 1;
            tracer.path.causticInterior = 0;
            const bool round = lamp.light.info.x == kLightSphere || lamp.light.info.x == kLightCylinder;
            int paths = 0, rims = 0, missed = 0, off = 0, grazing = 0;
            double worst = 0.0;
            float peak = 0.0f, low = infinity();
            for (int i = 0; i < 40000; ++i) {
                const float2 up(next(), next()), ud(next(), next());
                const CausticEmission e = sampleCausticAimed(tracer.backend, lamp.light, 0u, up, ud, next());
                if (!e.valid) continue;
                ++paths;
                bool rim = false;
                for (uint j = 0u; j < aim.causticAimTargets(); ++j) {
                    const Cone cone(aim.causticAimEntry(1u + j), e.p);
                    const double r = cone.place(e.w);
                    rim = rim || std::abs(r - 1.0) < 1e-4;
                    if (asuint(aim.entries[0].y) == 0u || r > 1.0) continue;
                    // On a cell's edge: another cell a hair to some side.
                    const CausticAimTerm t = causticAimTerm(aim.causticAimEntry(1u + j), e.p, e.n, causticEmits(lamp.light));
                    const float3 axis = t.v / std::sqrt(t.d2);
                    const Frame f = causticAimFrame(axis, causticAimPair(aim, 0u, j).w);
                    const uint cell = causticAimCell(f, axis, t.h, e.w);
                    for (float3 side : {f.t, f.b, -f.t, -f.b})
                        rim = rim || causticAimCell(f, axis, t.h, normalize(e.w + side * 2e-6f)) != cell;
                }
                if (rim) {
                    ++rims;
                    continue;
                }
                const float lightSide = 4.0f * causticAimLightDensity(lamp.light, 1.0f, e.density);
                const float cameraSide = lightSide * std::exp(4.0f * (next() - 0.5f));
                peak = std::max(peak, lightSide);
                low = std::min(low, lightSide);
                tracer.path.causticDensity = cameraSide;
                const float t = 0.5f + 3.0f * next();
                PathRay ray;
                ray.ray = makeRay(e.p + e.w * t, normalize(-e.w));
                ray.footprint = emptyFootprint();
                float weight = -1.0f;
                if (lamp.light.info.x == kLightTriangle) {
                    const TestHit hit = tracer.backend.intersect(ray);
                    if (hit.object == kLamp) weight = tracer.causticEmitterWeight(hit, -normalize(hit.surface.d));
                } else {
                    const LightHitTextured hit = intersectLight(lamp.light, ray.ray, 100.0f, ray.ray.origin);
                    if (hit.hit.hit)
                        weight = tracer.causticLightWeight(0u, lamp.light, ray.ray.origin + ray.ray.direction * hit.hit.t,
                                                           -normalize(ray.ray.direction));
                }
                if (weight < 0.0f) {
                    ++missed;
                    continue;
                }
                const double sum = double(weight) + powerHeuristic(lightSide, cameraSide);
                const double cosine = dot(e.w, e.n);
                if (round && cosine < 0.02) {
                    ++grazing;
                    continue;
                }
                const double share = std::abs(sum - 1.0) / (round && cosine < 0.1 ? 0.01 / (cosine * cosine) : 1.0);
                worst = std::max(worst, share);
                off += share > 1e-4;
            }
            std::printf("weights, %s: %d paths, %d on a rim, %d past the light, %d grazing, densities %.3g to %.3g, sum off 1 by %.1e\n",
                        name.c_str(), paths, rims, missed, grazing, low, peak, worst);
            Check(off == 0, name + ": the weights of " + std::to_string(off) + " paths do not add up to 1");
            Check(paths > 15000 && rims < paths / 10 && missed < paths / 100 && grazing < paths / 50, name + ": too few paths to tell");
            Check(peak > 4.0f * low, name + ": the density does not depend on the direction");
        }
    }
}

// The light a wedge of glass sends to the floor, all of it in the image: a
// dispersion spreads its colours and leaves each channel's amount as it was,
// but for the few thousandths by which the surfaces' reflectance differs
// between the mean IOR of a channel's band and that of the d line.
Glass Wedge(float strength)
{
    // Its top faces up and to +x at 15 degrees; wide and thin, so that hardly
    // any light meets its sides.
    const float3 up(std::sin(kPi / 12.0f), std::cos(kPi / 12.0f), 0.0f);
    Glass wedge;
    wedge.ior = 1.5f;
    wedge.planes = {float4(0.0f, -1.0f, 0.0f, -0.6f), float4(up, dot(up, float3(0.0f, 0.75f, 0.0f))),
                    float4(-1.0f, 0.0f, 0.0f, 0.5f), float4(0.0f, 0.0f, 1.0f, 0.5f), float4(0.0f, 0.0f, -1.0f, 0.5f)};
    wedge.strength = strength;
    return wedge;
}

void White(char const* name, LightRecord const& lamp, uint paths, uint rounds)
{
    Light light[2];
    for (int dispersive = 0; dispersive < 2; ++dispersive) {
        const Glass wedge = Wedge(dispersive ? Strength(1.5f, 60.0f) : 0.0f);
        // Not the light that reaches the floor beside the glass; a dark
        // floor, so that hardly any goes from it to the glass and back, which
        // the camera paths alone find, with much noise.
        light[dispersive] = Render({wedge}, lamp, Below(4.0f), paths, 0u, rounds, 5u + uint(dispersive), 12,
                                   kContributionIndirect, 0.01f);
    }
    for (int c = 0; c < 3; ++c) {
        const double mean = light[0].mean[c], ratio = light[1].mean[c] / mean;
        const double error = std::hypot(light[0].error[c], light[1].error[c]) / mean;
        std::printf("%s, channel %d: dispersion keeps %.4f (%.4f) of the light, %.2f of it from light paths\n", name, c,
                    ratio, error, light[1].splats[c] / light[1].mean[c]);
        Check(std::abs(ratio - 1.0) <= 0.01, std::string(name) + ": dispersion changes the amount of light");
        Check(error <= 0.0025, std::string(name) + ": too noisy to tell");
    }
}

// A rect light above the wedge, `half` to each side.
LightRecord Panel(float half)
{
    LightRecord rect = Record(kLightRect, false);
    rect.p0 = float4(-0.1f, 1.1f, 0.0f, 0.0f);
    rect.u = float4(half, 0.0f, 0.0f, 0.0f);
    rect.v = float4(0.0f, 0.0f, half, 4.0f * half * half);
    rect.n = float4(0.0f, -1.0f, 0.0f, 1.0f);
    rect.radiance = float4(10.0f, 10.0f, 10.0f, 0.0f);
    rect.lobes = float4(1.0f, 1.0f, 1.0f, 1.0f);
    return rect;
}

void WhiteLight()
{
    LightRecord point = Record(kLightPoint, false);
    point.p0 = float4(-0.1f, 1.1f, 0.0f, 0.0f);
    point.n.w = 1.0f;
    point.radiance = float4(1.0f, 1.0f, 1.0f, 0.0f);
    point.lobes = float4(1.0f, 1.0f, 1.0f, 1.0f);
    White("point light", point, 512u, 4096u);
    White("rect light", Panel(0.05f), 512u, 4096u);
}

// A clamp of the indirect light (indirectClamp) keeps a contribution's hue, and
// a path through dispersive glass contributes in its wavelength's channels, the
// brightest up to three times ordinary glass's. So where every contribution is
// clamped, as the path tracer's of a small lamp are, dispersive glass keeps the
// share E[w_k / max w] of what ordinary glass keeps in channel k: less than
// half, and least in blue. The light paths bring the same light in many small
// contributions below the limit: with the pass both images stay as they are.
void ClampedLight()
{
    const float limit = 0.01f;
    const float strength = Strength(1.5f, 60.0f);
    double kept[3] = {0.0, 0.0, 0.0};
    constexpr uint kSteps = 30000u;
    for (uint channel = 0u; channel < 3u; ++channel) {
        for (uint i = 0u; i < kSteps; ++i) {
            const float3 w = dispersionWeights(channel, dispersionWavelength(channel, (float(i) + 0.5f) / float(kSteps)));
            const double peak = 3.0 * kSteps * maxComponent(w);
            kept[0] += w.x / peak;
            kept[1] += w.y / peak;
            kept[2] += w.z / peak;
        }
    }
    const auto image = [&](float glass, float half, uint paths, uint rounds, float clamp) {
        return Render({Wedge(glass)}, Panel(half), Below(4.0f), paths, 0u, rounds, 7u, 12, kContributionIndirect, 0.01f,
                      clamp);
    };
    const Light plain = image(0.0f, 0.15f, 0u, 65536u, limit), dispersive = image(strength, 0.15f, 0u, 65536u, limit);
    for (int c = 0; c < 3; ++c) {
        const double ratio = dispersive.mean[c] / plain.mean[c];
        const double error = std::hypot(dispersive.error[c], ratio * plain.error[c]) / plain.mean[c];
        std::printf("clamped, channel %d: dispersive glass keeps %.4f (%.4f) of ordinary glass's light, expected %.4f\n", c,
                    ratio, error, kept[c]);
        Check(std::abs(ratio - kept[c]) <= 4.0 * error, "a clamp takes another share of the dispersed light");
        Check(error <= 0.01, "the clamped light is too noisy to tell");
    }
    for (const float glass : {0.0f, strength}) {
        // One seed: the same paths, clamped or not.
        const Light open = image(glass, 0.05f, 64u, 4096u, 0.0f), clamped = image(glass, 0.05f, 64u, 4096u, limit);
        for (int c = 0; c < 3; ++c) {
            const double ratio = clamped.mean[c] / open.mean[c];
            std::printf("clamped, %s glass, channel %d: the pass keeps %.4f of the light\n",
                        glass != 0.0f ? "dispersive" : "ordinary", c, ratio);
            Check(std::abs(ratio - 1.0) <= 0.01, "a clamp takes light from the light paths");
        }
    }
}

} // namespace

int main()
{
    SmoothEvents();
    Interiors();
    Emissions();
    AimedEmission();
    AimedEdges();
    Classification();
    CameraEnds();
    Dispersion();
    DispersiveScenes(4096u);
    AimedWeights();
    AimedFar();
    AimedScenes(4096u);
    WhiteLight();
    ClampedLight();
    if (failures) return 1;
    std::printf("caustic ok\n");
    return 0;
}
