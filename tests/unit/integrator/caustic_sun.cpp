// Light paths of the caustic pass from distant lights (shaders/integrator/caustic.h).
//
// A light path is a line: its direction in the light's cone and a point on a
// disc across it. The lines drawn have the density causticSunDensity states,
// for parallel lights, cones as narrow as rounding allows and up to every
// direction, for discs that overlap, inside each other and far from the
// origin, and whatever point of the line it is asked for; it matches known
// cases. A path starts where its line enters the scene's box, never inside,
// also along the axes and on the box's own planes.
//
// The two ends' weights of a path, each from its own computation, add up to 1.
// In a small scene of its own the camera paths alone, the light paths alone
// and both give the same light, with and without discs for the objects, before
// a dome, behind what shades the glass and on a ground of any size; parallel
// light through a pane and off a mirror, and a light all around, give the
// light known for them.
#include "integrator/cpp/hlsl_math.h"
#include "integrator/path_tracer.h"
#include "integrator/caustic.h"
#include "caustic_aim_lists.h"
#include "caustic_test_scene.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace {

struct Double3 {
    double x, y, z;
};
Double3 Wide(float3 v) { return {v.x, v.y, v.z}; }
Double3 operator+(Double3 a, Double3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Double3 operator-(Double3 a, Double3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Double3 operator*(Double3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double Dot(Double3 a, Double3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Double3 Cross(Double3 a, Double3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Double3 Unit(Double3 a) { return a * (1.0 / std::sqrt(Dot(a, a))); }
float3 Narrow(Double3 a) { return float3(float(a.x), float(a.y), float(a.z)); }

// Two unit vectors across the unit a, of this test's own.
void Across(Double3 a, Double3* t, Double3* b)
{
    *t = Unit(Cross(std::abs(a.x) < 0.6 ? Double3{1.0, 0.0, 0.0} : Double3{0.0, 1.0, 0.0}, a));
    *b = Cross(a, *t);
}

// A distant light over the box around `centre`; its angle is the whole
// cone's, in degrees. Radiance 2, 3, 4 (parallel: irradiance).
LightRecord Sun(float3 travel, double degrees, float3 centre, float3 half)
{
    LightRecord light{};
    light.info = uint4(kLightDistant, 0u, kLightTextureNone, 0u);
    light.p0 = float4(centre, length(half));
    const double quarter = degrees * 3.14159265358979323846 / 720.0;
    light.u = float4(float(2.0 * std::sin(quarter) * std::sin(quarter)), 0.0f, 0.0f, float(std::cos(2.0 * quarter)));
    light.v = float4(half, 0.0f);
    light.n = float4(normalize(travel), 1.0f);
    light.radiance = float4(2.0f, 3.0f, 4.0f, 0.0f);
    light.lobes = float4(1.0f, 1.0f, 1.0f, 1.0f);
    return light;
}

struct Uniform {
    std::mt19937 generator;
    std::uniform_real_distribution<float> uniform{0.0f, std::nextafter(1.0f, 0.0f)};
    explicit Uniform(unsigned seed) : generator(seed) {}
    float operator()() { return uniform(generator); }
};

// The lines drawn against their density, estimated in the same bins with
// lines of this test's own in double precision: parts of every disc, and of
// the cone. The density and the paths that carry nothing add up to 1.
void Lines(std::string const& name, LightRecord const& light, std::vector<float4> const& objects)
{
    constexpr int kSamples = 300000;
    const AimList list = WithDiscs({}, objects);
    std::vector<float4> discs = objects;
    std::sort(discs.begin(), discs.end(), [](float4 a, float4 b) { return a.w < b.w; });
    discs.push_back(light.p0);
    const Double3 axis = Unit(Wide(xyz(light.n)));
    const bool parallel = !(light.u.x > 0.0f);
    const double solid = parallel ? 1.0 : 2.0 * 3.14159265358979323846 * light.u.x;
    auto place = [](float4 disc, Double3 x, Double3 w) {
        const Double3 across = Cross(w, Wide(xyz(disc)) - x);
        return std::sqrt(Dot(across, across)) / disc.w;
    };
    const size_t bins = discs.size() * 64u;
    auto bin = [&](Double3 x, Double3 w) {
        Double3 t, b;
        Across(w, &t, &b);
        const Double3 turn = Cross(w, axis);
        const double down = parallel ? 0.0 : (Dot(w, axis) > 0.0 ? Dot(turn, turn) / (1.0 + Dot(w, axis)) : 1.0 - Dot(w, axis)) / light.u.x;
        for (size_t k = 0; k < discs.size(); ++k) {
            const double r = place(discs[k], x, w);
            if (r > 1.0) continue;
            const Double3 d = x - Wide(xyz(discs[k]));
            const double phi = std::atan2(Dot(d, b), Dot(d, t)) / 3.14159265358979323846;
            return k * 64u + (down > 0.5 ? 32u : 0u) + size_t(std::min(3.0, r * r * 4.0)) * 8u +
                   size_t(std::clamp((phi + 1.0) * 4.0, 0.0, 7.0));
        }
        return bins;
    };
    Uniform next(5);
    std::vector<double> drawn(bins + 1, 0.0), expected(bins + 1, 0.0), squares(bins + 1, 0.0);
    double nothing = 0.0, total = 0.0, totalSquares = 0.0;
    int misweighted = 0, turned = 0;
    for (int i = 0; i < kSamples; ++i) {
        const float2 up(next(), next()), ud(next(), next());
        const CausticEmission e = sampleCausticSun(list, light, up, ud, next());
        if (e.valid) {
            drawn[bin(Wide(e.p), Unit(Wide(e.w)))] += 1.0 / kSamples;
            const double line = causticSunDensity(list, light, e.p, e.w);
            misweighted += !(std::abs(e.weight.x * line / (2.0 * solid) - 1.0) < 1e-5) || e.delta != parallel ||
                (parallel ? !std::isinf(e.density) : !(std::abs(e.density * solid / line - 1.0) < 1e-5));
        } else {
            nothing += 1.0 / kSamples;
        }
        // This test's line: a disc, each as likely, and a point on it.
        const double h = double(next()) * light.u.x, phi = 2.0 * 3.14159265358979323846 * next();
        Double3 t, b;
        Across(axis, &t, &b);
        const double s = std::sqrt(h * (2.0 - h));
        const Double3 w = Unit(t * (s * std::cos(phi)) + b * (s * std::sin(phi)) + axis * (1.0 - h));
        const size_t k = std::min(discs.size() - 1, size_t(next() * float(discs.size())));
        Across(w, &t, &b);
        const double r = discs[k].w * std::sqrt(double(next())), turn = 2.0 * 3.14159265358979323846 * next();
        const Double3 x = Wide(xyz(discs[k])) + t * (r * std::cos(turn)) + b * (r * std::sin(turn));
        double q = 0.0;
        for (float4 disc : discs)
            if (place(disc, x, w) <= 1.0) q += 1.0 / (double(discs.size()) * 3.14159265358979323846 * disc.w * disc.w);
        // From any point of the line.
        const double far = (2.0 * next() - 1.0) * light.p0.w;
        const double value = double(causticSunDensity(list, light, Narrow(x + w * far), Narrow(w))) / q;
        const double here = double(causticSunDensity(list, light, Narrow(x), Narrow(w))) / q;
        turned += !(std::abs(value - here) <= 1e-3 * here);
        const size_t at = bin(x, w);
        expected[at] += value / kSamples;
        squares[at] += value * value / kSamples;
        total += value / kSamples;
        totalSquares += value * value / kSamples;
    }
    double worst = 0.0;
    for (size_t b = 0; b <= bins; ++b) {
        const double variance = std::max(0.0, squares[b] - expected[b] * expected[b]) + expected[b] + 4.0 / kSamples;
        worst = std::max(worst, std::abs(drawn[b] - expected[b]) / std::sqrt(variance / kSamples));
    }
    const double error = std::sqrt((std::max(0.0, totalSquares - total * total) + nothing) / kSamples);
    std::printf("lines, %s: worst bin %.1f errors, density %.4f (%.4f), nothing %.5f, %d of %d on a rim\n", name.c_str(),
                worst, total, error, nothing, turned, kSamples);
    Check(misweighted == 0, name + ": " + std::to_string(misweighted) + " light paths misweighted");
    Check(worst < 5.0, name + ": lines do not have their density");
    Check(std::abs(total + nothing - 1.0) <= 4.0 * error + 1e-4, name + ": the density does not add up to 1");
    Check(nothing < 2e-3, name + ": too many light paths dropped at a rim");
    Check(turned < kSamples / 500, name + ": the density depends on the point of the line");
}

void AllLines()
{
    const float3 travel(0.4f, -1.0f, -0.3f);
    for (const double degrees : {0.0, 0.005, 0.53, 40.0, 360.0}) {
        const std::string angle = std::to_string(degrees).substr(0, 5) + " degrees";
        for (const float away : {0.0f, 100.0f, 10000.0f}) {
            // Far from the origin with objects that rounding still resolves.
            const float size = away > 1000.0f ? 10.0f : 1.0f;
            const float3 centre(away, 0.5f * away, -away);
            auto at = [&](float x, float y, float z, float r) { return float4(centre + float3(x, y, z) * size, r * size); };
            const LightRecord sun = Sun(travel, degrees, centre, float3(3.0f, 1.0f, 2.0f) * size);
            const std::string name = angle + ", " + std::to_string(int(away)) + " away";
            Lines(name + ", scene only", sun, {});
            Lines(name + ", one object", sun, {at(1.0f, 0.0f, 0.5f, 0.3f)});
            Lines(name + ", overlapping", sun,
                  {at(1.0f, 0.0f, 0.5f, 0.3f), at(1.2f, 0.1f, 0.4f, 0.25f), at(0.9f, -0.5f, 0.6f, 0.5f), at(-1.5f, 0.2f, 0.0f, 0.1f),
                   at(1.0f, 0.05f, 0.5f, 0.05f)});
        }
        Lines(angle + ", down an axis", Sun(float3(0.0f, -1.0f, 0.0f), degrees, float3(0.0f), float3(3.0f, 1.0f, 2.0f)),
              {float4(1.0f, 0.0f, 0.5f, 0.3f), float4(0.0f, 0.0f, 0.0f, 0.5f)});
    }
}

// The density and the weight in cases whose value is known otherwise.
void KnownCases()
{
    Uniform next(3);
    const float3 half(3.0f, 1.0f, 2.0f);
    const double pi = 3.14159265358979323846, r2 = Dot(Wide(half), Wide(half));
    for (const double degrees : {0.0, 0.53, 40.0}) {
        const LightRecord sun = Sun(float3(0.4f, -1.0f, -0.3f), degrees, float3(0.0f), half);
        const double arriving = degrees > 0.0 ? 2.0 * 2.0 * pi * double(sun.u.x) : 2.0; // across its own direction
        // Without objects a path carries the light's whole power.
        const CausticEmission e = sampleCausticSun(AimList{}, sun, float2(0.3f, 0.6f), float2(0.1f, 0.2f), 0.7f);
        Check(e.valid && std::abs(e.weight.x / (arriving * pi * r2) - 1.0) < 1e-5, "a light path's power without objects");
        // The paths that meet a ball bring the light that falls on it.
        const float4 ball(1.0f, 0.2f, -0.5f, 0.25f);
        const AimList list = WithDiscs({}, {ball});
        double power = 0.0;
        constexpr int kPaths = 400000;
        for (int i = 0; i < kPaths; ++i) {
            const float2 up(next(), next()), ud(next(), next());
            const CausticEmission b = sampleCausticSun(list, sun, up, ud, next());
            if (b.valid && causticSunMeets(xyz(ball), ball.w, b.p, b.w)) power += b.weight.x / kPaths;
        }
        const double ratio = power / (arriving * pi * ball.w * ball.w);
        std::printf("the light on a ball, %g degrees: %.4f of the expected\n", degrees, ratio);
        Check(std::abs(ratio - 1.0) < 4e-3, "the light on a ball");
    }
    // A distant disk lamp, aimed at a ball, sends its paths with the density of
    // the distant light it looks like from there.
    const float4 ball(0.0f, 0.0f, 0.0f, 20.0f);
    const double distance = 1e4, radius = 100.0;
    LightRecord lamp{};
    lamp.info = uint4(kLightDisk, 0u, kLightTextureNone, 0u);
    lamp.p0 = float4(0.0f, float(distance), 0.0f, 0.0f);
    lamp.u = float4(float(radius), 0.0f, 0.0f, 0.0f);
    lamp.v = float4(0.0f, 0.0f, float(radius), float(pi * radius * radius));
    lamp.n = float4(0.0f, -1.0f, 0.0f, 1.0f);
    const AimList cone = Aim({ball});
    const LightRecord sun = Sun(float3(0.0f, -1.0f, 0.0f), 2.0 * std::atan(radius / distance) * 180.0 / pi, float3(0.0f),
                                float3(1e3f, 1e3f, 1e3f));
    const AimList disc = WithDiscs({}, {ball});
    double worst = 0.0;
    for (int i = 0; i < 100; ++i) {
        const float2 at = concentricDisk(float2(next(), next()));
        const float3 y = xyz(lamp.p0) + xyz(lamp.u) * at.x + xyz(lamp.v) * at.y;
        const float3 x(12.0f * next(), 0.1f, 12.0f * next()), w = normalize(x - y);
        const double near = causticAimLightDensity(lamp, 1.0f, causticAimDensity(cone, kCausticEmitsFront, 0u, y, xyz(lamp.n), w));
        const double far = causticSunPathDensity(disc, sun, causticSunDensity(disc, sun, x, w));
        worst = std::max(worst, std::abs(near / far - 1.0));
    }
    std::printf("a far lamp against the distant light it looks like: densities differ by %.1e\n", worst);
    Check(worst < 2e-3, "a distant light is the limit of a far lamp");
}

// The path's start in the scene's box.
void Starts()
{
    Uniform next(7);
    int crossings = 0, inside = 0, wrong = 0, past = 0, off = 0, bad = 0;
    auto coordinate = [&](float reach) { return (2.0f * next() - 1.0f) * reach; };
    const float tiny[] = {0.0f, -0.0f, 1e-9f, -1e-7f, 9.9e-7f, -1.1e-6f, 1e-5f, 1e-3f};
    for (int i = 0; i < 2000000; ++i) {
        // The things in the box, some of them flat, and the box with its padding.
        const float away = i % 3 == 0 ? 0.0f : i % 3 == 1 ? 1000.0f : 10000.0f;
        const float size = i % 5 == 0 ? 1e-2f : i % 5 == 1 ? 1e4f : 1.0f;
        const float scale = std::max(size, 1e-4f * away);
        const float3 centre(coordinate(away), coordinate(away), coordinate(away));
        float3 things(next() * scale, next() * scale, next() * scale);
        if (i % 7 == 0) things.y = 0.0f;
        const float pad = 1e-3f * length(things) + 1e-6f * (away + scale);
        const float3 half = things + float3(pad, pad, pad);
        float3 w(coordinate(1.0f), coordinate(1.0f), coordinate(1.0f));
        const int kind = (i / 16) % 4;
        if (kind > 0) w.x = tiny[i % 8];
        if (kind > 1) w.z = tiny[(i / 128) % 8];
        if (kind == 3) w.y = i & 1 ? -1.0f : 1.0f;
        if (!(length(w) > 1e-2f)) continue;
        w = normalize(w);
        const LightRecord sun = Sun(w, 0.0, centre, half);
        // A point on the scene's disc; now and then in a plane of the box.
        const Frame f = frameAround(w);
        const float2 d = concentricDisk(float2(next(), next()));
        float3 p = centre + (f.t * d.x + f.b * d.y) * sun.p0.w;
        if (i % 11 == 0) p.x = centre.x + half.x;
        if (i % 13 == 0) p.y = centre.y - half.y;
        const CausticSunStart start = causticSunStart(sun, p, w);
        // The line and the things in double precision.
        const Double3 o = Wide(p) - Wide(centre), v = Wide(w);
        auto cross = [&](Double3 from, float3 box, double* enter) {
            double leave = std::numeric_limits<double>::infinity();
            *enter = -leave;
            const double at[3] = {from.x, from.y, from.z}, to[3] = {v.x, v.y, v.z}, h[3] = {box.x, box.y, box.z};
            for (int a = 0; a < 3; ++a) {
                if (to[a] == 0.0) {
                    if (std::abs(at[a]) > h[a]) return false;
                    continue;
                }
                const double t0 = (-h[a] - at[a]) / to[a], t1 = (h[a] - at[a]) / to[a];
                *enter = std::max(*enter, std::min(t0, t1));
                leave = std::min(leave, std::max(t0, t1));
            }
            return *enter <= leave;
        };
        double enter = 0.0;
        if (!cross(o, things, &enter)) continue;
        ++crossings;
        if (!start.valid) {
            ++wrong;
            continue;
        }
        const Double3 s = Wide(start.origin) - Wide(centre);
        inside += std::abs(s.x) < things.x && std::abs(s.y) < things.y && std::abs(s.z) < things.z;
        double before = 0.0;
        past += cross(s, things, &before) && !(before > 0.0);
        const Double3 aside = Cross(s - o, v);
        off += !(Dot(aside, aside) < double(pad) * pad);
    }
    std::printf("starts: %d lines through the things, %d without a start, %d inside, %d past them, %d off the line\n", crossings,
                wrong, inside, past, off);
    Check(crossings > 400000, "starts: too few lines to tell");
    Check(wrong == 0, "a line through the scene without a start");
    Check(inside == 0 && past == 0, "a light path starts inside the scene");
    Check(off == 0, "a light path's start is off its line");
    // Beside the box, and values no line has.
    const LightRecord down = Sun(float3(0.0f, -1.0f, 0.0f), 0.0, float3(0.0f), float3(1.0f, 0.001f, 1.0f));
    const float3 w(0.0f, -1.0f, 0.0f);
    Check(!causticSunStart(down, float3(1.1f, 0.0f, 0.0f), w).valid, "a line beside the box");
    const CausticSunStart edge = causticSunStart(down, float3(1.0f, 0.0f, -1.0f), w);
    Check(edge.valid && edge.origin.y > 0.0f, "a line in the box's faces");
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    for (const float value : {nan, inf, -inf}) {
        for (int a = 0; a < 3; ++a) {
            float p[3] = {0.0f, 0.0f, 0.0f}, d[3] = {0.0f, 0.0f, 0.0f};
            p[a] = value;
            d[a] = value;
            bad += causticSunStart(down, float3(p[0], p[1], p[2]), w).valid;
            bad += causticSunStart(down, float3(p[0], p[1], p[2]), normalize(float3(0.3f, -1.0f, 0.2f))).valid;
            bad += causticSunStart(down, float3(0.0f), float3(d[0], d[1], d[2])).valid;
        }
    }
    Check(bad == 0, "a start from values that are not finite");
}

// The weights of one path from its two ends, each from what that end knows:
// the light path from the line it drew, the path tracer from the segment that
// left its last vertex and escapes into the light (crossedLights), given any
// density of the path tracer's. They add up to 1. The vertex may lie anywhere
// on the line: the glass, or a cutout or thin wall crossed after it. Left out
// are lines on a disc's rim up to rounding, and directions that rounding turns
// out of the light's cone, which no camera path finds.
void Weights()
{
    Uniform next(23);
    const std::vector<Glass> none;
    std::vector<double> film(3, 0.0);
    struct Place {
        std::string name;
        float3 centre, half;
        float object, rim;     // the objects' size; how near a rim rounding can turn the answer
    };
    for (const double degrees : {0.0, 0.005, 0.53, 5.3, 40.0, 150.0, 360.0}) {
        for (Place const& place : {Place{"a room", float3(0.3f, 1.0f, -0.2f), float3(3.0f, 1.0f, 2.0f), 1.0f, 1e-5f},
                                   Place{"a wide ground", float3(0.0f, 1.0f, 0.0f), float3(1e4f, 1.0f, 1e4f), 1.0f, 1e-5f},
                                   Place{"1000 from the origin", float3(1000.0f, 0.0f, 1000.0f), float3(3.0f, 1.0f, 2.0f), 1.0f, 3e-3f},
                                   Place{"10000 from the origin", float3(1e4f, 1e4f, 1e4f), float3(30.0f, 10.0f, 20.0f), 10.0f, 3e-3f},
                                   Place{"a small scene", float3(0.0f), float3(0.005f, 0.004f, 0.005f), 0.003f, 1e-5f}}) {
            for (const bool objects : {false, true}) {
                LightRecord sun = Sun(float3(0.3f, -1.0f, 0.2f), degrees, place.centre, place.half);
                sun.radiance = float4(1.0f, 1.0f, 1.0f, 0.0f);
                sun.n.w = 0.3f;
                auto at = [&](float x, float y, float z, float r) { return float4(place.centre + float3(x, y, z) * place.object, r * place.object); };
                const std::vector<float4> spheres = {at(0.2f, 0.0f, 0.0f, 0.5f), at(0.5f, 0.3f, 0.1f, 0.4f), at(-0.7f, 0.0f, 0.4f, 0.05f)};
                const AimList list = objects ? WithDiscs({}, spheres, 0.03f) : AimList{};
                const std::string name = std::to_string(degrees).substr(0, 5) + " degrees, " + place.name + (objects ? ", objects" : "");
                std::vector<float4> discs = {sun.p0};
                if (objects) discs.insert(discs.end(), spheres.begin(), spheres.end());
                TestTracer tracer;
                tracer.backend.glass = &none;
                tracer.backend.lamp = sun;
                tracer.backend.film = &film;
                tracer.backend.aim = &list;
                tracer.settings = Settings(7u, 0u, kContributionAll);
                tracer.settings.causticMass = 0.8f;
                tracer.mis = true;
                tracer.mneeOn = false;
                tracer.lobes = false;
                tracer.causticRound = true;
                tracer.path.depth = 2;
                tracer.path.causticCandidate = true;
                tracer.path.causticChain = 1;
                tracer.path.causticInterior = 0;
                int paths = 0, rims = 0, missed = 0, off = 0;
                double worst = 0.0;
                float peak = 0.0f, low = infinity();
                constexpr int kPaths = 40000;
                for (int i = 0; i < kPaths; ++i) {
                    const float2 up(next(), next()), ud(next(), next());
                    const CausticEmission e = sampleCausticAimed(tracer.backend, sun, 0u, up, ud, next());
                    if (!e.valid) continue;
                    ++paths;
                    bool rim = false;
                    for (float4 disc : discs) {
                        const Double3 w = Unit(Wide(e.w)), across = Cross(w, Wide(xyz(disc)) - Wide(e.p));
                        rim = rim || std::abs(std::sqrt(Dot(across, across)) / disc.w - 1.0) < place.rim;
                    }
                    if (rim) {
                        ++rims;
                        continue;
                    }
                    const float lightSide = 7.0f * causticAimLightDensity(sun, 0.8f, e.density);
                    const float cameraSide = (e.delta ? 1.0f : lightSide) * std::exp(4.0f * (next() - 0.5f));
                    const float weight = e.delta ? 1.0f : powerHeuristic(lightSide, cameraSide);
                    peak = std::max(peak, lightSide);
                    low = std::min(low, lightSide);
                    tracer.path.causticDensity = cameraSide;
                    PathRay ray;
                    const float3 vertex = e.p + e.w * ((2.0f * next() - 1.0f) * place.object);
                    // The ray starts off its vertex, as from a surface that faces anywhere.
                    SurfaceHit surface{};
                    surface.p = vertex;
                    surface.n_g = normalize(float3(next() - 0.5f, next() - 0.5f, next() - 0.5f));
                    ray.ray = makeRay(offsetRayOrigin(surface, -e.w), normalize(-e.w));
                    ray.footprint = emptyFootprint();
                    tracer.path.causticLine = vertex;
                    const TestHit escaped = tracer.backend.intersect(ray);
                    const float3 found = tracer.crossedLights(ray, infinity(), true, false, true, 1.0f, 1.0f, ~0u, vertex,
                                                              false, 1u, escaped, false);
                    if (e.delta) {
                        Check(found.x == 0.0f, name + ": a camera path finds a parallel light");
                    } else if (!escapedDistantLight(sun, ray.ray.direction).hit) {
                        ++missed;
                        continue;
                    }
                    const double share = std::abs(double(found.x) + weight - 1.0); // NaN fails too
                    if (!(share <= worst)) worst = share;
                    off += !(share <= 1e-4);
                }
                std::printf("weights, %s: %d paths, %d on a rim, %d out of the cone, densities %.3g to %.3g, sum off 1 by %.1e\n",
                            name.c_str(), paths, rims, missed, low, peak, worst);
                Check(off == 0, name + ": the weights of " + std::to_string(off) + " paths do not add up to 1");
                Check(paths > kPaths * 99 / 100 && rims < paths / 50 && missed < paths / 500, name + ": too few paths to tell");
                Check(!objects || degrees == 0.0 || peak > 2.0f * low, name + ": the density does not depend on the line");
            }
        }
    }
}

// The box of the small scene's floor, as far as the image shows it, and what
// stands on it.
LightRecord SunOver(float3 travel, double degrees, float radiance, float height = 1.2f, float width = 1.5f)
{
    LightRecord sun = Sun(travel, degrees, float3(0.0f, 0.5f * height, 0.0f), float3(width, 0.501f * height, width));
    sun.radiance = float4(radiance, radiance, radiance, 0.0f);
    return sun;
}

// Above the floor at `at`, looking down on twice as much of it to each side.
CameraParams Down(float3 at)
{
    CameraParams camera = Below(2.0f);
    camera.cameraToWorld[3] = float4(at, 1.0f);
    camera.nearClip = 1e-3f * at.y;
    camera.farClip = 10.0f * at.y;
    return camera;
}

// The rays of light path i of `tracer`, its light on the film.
double LightPath(TestTracer& tracer, std::vector<Glass> const& objects, CameraParams const& camera, SampleSettings settings,
                 uint i, uint debug, std::vector<Ray>& rays)
{
    rays.clear();
    std::vector<double> film(3, 0.0);
    tracer.backend.glass = &objects;
    tracer.backend.film = &film;
    tracer.backend.rays = &rays;
    tracer.backend.rng.state = i;
    tracer.path.sampler = {0u, tea64(i, 3u), 0u, kSobolGroups};
    settings.causticDebug = debug;
    tracer.traceCausticPath(camera, kSize, kSize, settings);
    tracer.backend.film = nullptr;
    tracer.backend.rays = nullptr;
    return film[0];
}

Glass Wall(float height, float turn)
{
    Glass wall;
    wall.planes = {float4(0.0f, 1.0f, 0.0f, height)};
    wall.ior = kThin;
    wall.strength = turn;
    return wall;
}

// The two ends' weights behind walls that let the light through without a
// vertex, cutouts and thin walls that turn it slightly: a light path goes
// through them, off a small mirror and to the floor, and the path tracer walks
// the same path back. Both are the integrator's own, whole.
void WallWeights()
{
    Uniform next(29);
    struct Place {
        std::string name;
        float3 centre;
        float size, disc;      // a unit of the scene; the small disc's radius in it
        double rim;            // how near a rim rounding can turn the answer
    };
    struct Slope {
        std::string name;
        float3 travel;
        double degrees;
        float top, gap;        // the first wall over the centre and the gaps between them
    };
    for (Slope const& slope : {Slope{"steep", float3(0.3f, -1.0f, 0.2f), 40.0, 3.0f, 0.7f},
                               Slope{"grazing", float3(1.0f, -0.1f, 0.2f), 4.0, 0.5f, 0.1f}})
    for (Place const& place : {Place{"a room", float3(0.3f, 20.0f, -0.2f), 1.0f, 0.04f, 1e-3},
                               Place{"1000 from the origin", float3(1000.0f, 1000.0f, 1000.0f), 1.0f, 0.4f, 3e-3},
                               Place{"10000 from the origin", float3(1e4f, 1e4f, 1e4f), 10.0f, 0.4f, 3e-3}}) {
        // The walls, from the light: the angles they turn it by.
        for (std::vector<float> const& turns : {std::vector<float>{0.0f}, std::vector<float>{1e-3f}, std::vector<float>{0.012f},
                                                std::vector<float>{0.01f, 0.0f, 0.01f, 0.01f}}) {
            const float3 half = float3(8.0f, 4.0f, 8.0f) * place.size;
            LightRecord sun = Sun(slope.travel, slope.degrees, place.centre, half);
            sun.radiance = float4(1.0f, 1.0f, 1.0f, 0.0f);
            const float4 small(place.centre, place.disc * place.size);
            const AimList list = WithDiscs({}, {small});
            std::vector<Glass> walls;
            std::string name = slope.name + ", " + place.name + ", walls";
            for (size_t i = 0; i < turns.size(); ++i) {
                walls.push_back(Wall(place.centre.y + (slope.top - slope.gap * float(i)) * place.size, turns[i]));
                name += " " + std::to_string(turns[i]).substr(0, 5);
            }
            TestTracer tracer;
            tracer.backend.lamp = sun;
            tracer.backend.aim = &list;
            const float3 below(place.centre.x, 0.5f * place.centre.y, place.centre.z);
            const CameraParams camera = Down(below);
            // The path tracer's density of a path (causticAdvance), the same
            // over all of the floor; the mass makes the light paths' its like.
            const float cameraSide = causticEyeDensity(causticViewOf(camera, kSize, kSize), below,
                                                       float3(below.x, 0.0f, below.z), float3(0.0f, 1.0f, 0.0f)) / kPi;
            SampleSettings settings = Settings(7u, 0u, kContributionAll);
            settings.causticMass = 7.0f * causticAimLightDensity(sun, 1.0f, causticSunPathDensity(tracer.backend, sun,
                                   causticSunDensity(tracer.backend, sun, place.centre, normalize(slope.travel)))) / cameraSide;
            int paths = 0, rims = 0, missed = 0, off = 0;
            double worst = 0.0, sum = 0.0;
            std::vector<Ray> rays, again;
            constexpr int kPaths = 20000;
            for (int i = 0; i < kPaths; ++i) {
                // To the first wall, between the walls and on from the last one.
                LightPath(tracer, walls, camera, settings, uint(i), 0u, rays);
                // Lines that enter below the first wall, or meet it far from the
                // scene, tell nothing.
                if (rays.size() != turns.size() + 1 || !(rays[0].origin.y > walls[0].planes[0].w)) continue;
                if (!(length(rays[1].origin - place.centre) < 12.0f * place.size)) continue;
                ++paths;
                // Below the last wall a small mirror sends it down to the floor.
                const float3 travel = normalize(rays.back().direction);
                const float3 at = rays.back().origin + travel * ((1.0f + 1.5f * next()) * place.size);
                const float3 down = normalize(float3(-0.4f - 0.2f * next(), -1.0f, 0.2f * (next() - 0.5f)));
                const float3 n = normalize(down - travel);
                const Frame f = frameAround(n);
                Glass mirror;
                mirror.ior = kMirror;
                mirror.strength = 0.0f;
                for (float3 const& axis : {n, -n, f.t, -f.t, f.b, -f.b})
                    mirror.planes.push_back(float4(axis, dot(axis, at) + (dot(axis, n) > 0.5f ? 0.0f : 0.02f * place.size)));
                std::vector<Glass> scene = walls;
                scene.push_back(mirror);
                const double weighted = LightPath(tracer, scene, camera, settings, uint(i), 0u, rays);
                const double whole = LightPath(tracer, scene, camera, settings, uint(i), kCausticDebugLightTracer, again);
                if (rays.size() < turns.size() + 2 || !(whole > 0.0)) {
                    ++missed; // rounding turned it off the mirror, or out of the image
                    continue;
                }
                // The path tracer, from a little below the mirror.
                PathRay from, last;
                last.ray = rays[turns.size()];
                last.footprint = emptyFootprint();
                const float3 vertex = tracer.backend.intersect(last).surface.p;
                from.ray = makeRay(vertex + down * (0.01f * place.size), -down);
                from.footprint = emptyFootprint();
                tracer.path.sampler = {0u, uint(i), 0u, kSobolGroups};
                tracer.beginPath(from, settings);
                tracer.path.depth = 1;
                tracer.path.causticCandidate = true;
                tracer.path.causticDensity = cameraSide;
                while (tracer.path.active) {
                    const TestHit hit = tracer.extend();
                    if (hit.surface.valid) tracer.scatterAtSurface(hit);
                }
                // Both weigh the line on which the path tracer meets the light.
                const Double3 w = Unit(Wide(tracer.path.ray.ray.direction));
                const Double3 across = Cross(w, Wide(xyz(small)) - Wide(tracer.path.causticLine));
                if (std::abs(std::sqrt(Dot(across, across)) / small.w - 1.0) < place.rim) {
                    ++rims;
                    continue;
                }
                const double wrong = double(tracer.path.radiance.x) + weighted / whole - 1.0;
                if (tracer.path.depth != 2 || !escapedDistantLight(sun, tracer.path.ray.ray.direction).hit) {
                    ++missed; // out of the cone or off the mirror
                    continue;
                }
                sum += wrong;
                if (!(std::abs(wrong) <= worst)) worst = std::abs(wrong);
                off += !(std::abs(wrong) <= 1e-4);
            }
            std::printf("weights, %s: %d paths, %d on a rim, %d missed, %d off, by %.1e at most, %+.2e in the mean\n", name.c_str(),
                        paths, rims, missed, off, worst, sum / paths);
            Check(off == 0, name + ": the weights of " + std::to_string(off) + " paths do not add up to 1");
            Check(paths > kPaths * 7 / 10 && rims < paths / 50 && missed < paths / 50, name + ": too few paths to tell");
        }
    }
}

// Light paths through a cutout onto the side of a mirror that stands close
// behind it, nearer than its ray gets along the wall in leaving it: all of them
// must meet the mirror.
void CloseBehindWall()
{
    for (const float far : {1000.0f, 10000.0f}) {
        const float offset = std::abs(offsetCoordinate(far, 1.0f) - far);  // a ray's start off the wall
        const float3 centre(0.0f, far, 0.0f);
        LightRecord sun = Sun(float3(1.0f, -0.2f, 0.0f), 0.1, centre, float3(1.0f) * far * 0.01f);
        const AimList list = WithDiscs({}, {float4(centre, 8.0f * offset)});
        TestTracer tracer;
        tracer.backend.lamp = sun;
        tracer.backend.aim = &list;
        const float face = 4.0f * offset;
        const std::vector<Glass> scene = {Wall(far, 0.0f), Solid(float3(face, far - 50.0f * offset, -20.0f * offset),
                                                                 float3(face + 20.0f * offset, far, 20.0f * offset), false, kMirror, 0.0f)};
        const std::vector<Glass> wall = {scene[0]};
        std::vector<Ray> rays;
        int paths = 0, lost = 0;
        for (uint i = 0u; i < 20000u; ++i) {
            LightPath(tracer, wall, Down(float3(0.0f, 0.5f * far, 0.0f)), Settings(1u, 0u, kContributionAll), i, 0u, rays);
            if (rays.size() != 2u) continue;
            // Where the ray meets the wall: before the mirror's side by less
            // than four and more than half an offset.
            const float3 at = rays[0].origin + rays[0].direction * ((far - rays[0].origin.y) / rays[0].direction.y);
            if (!(at.x > 0.5f * offset && at.x < 3.5f * offset) || std::abs(at.z) > 10.0f * offset) continue;
            ++paths;
            LightPath(tracer, scene, Down(float3(0.0f, 0.5f * far, 0.0f)), Settings(1u, 0u, kContributionAll), i, 0u, rays);
            lost += !(rays.size() >= 3u && std::abs(rays[2].origin.x - face) < offset);
        }
        const std::string name = "a mirror close behind a wall at " + std::to_string(int(far));
        std::printf("%s: %d of %d light paths miss it\n", name.c_str(), lost, paths);
        Check(paths > 500, name + ": too few paths to tell");
        Check(lost == 0, name + ": light paths miss it");
    }
}

Glass Prism() { return Solid(float3(-0.4f, 0.6f, -0.4f), float3(0.4f, 1.1f, 0.4f), true, 1.5f, 0.0f); }
const float4 kAroundPrism(0.0f, 0.8f, 0.0f, 0.65f);

void Strategies(uint rounds)
{
    const Glass prism = Prism();
    const float3 slanted(0.25f, -1.0f, 0.1f), down(0.0f, -1.0f, 0.0f);
    const AimList one = WithDiscs({}, {kAroundPrism});
    const AimList overlapping = WithDiscs({}, {kAroundPrism, float4(0.2f, 0.9f, 0.1f, 0.5f), float4(-0.3f, 0.7f, -0.2f, 0.45f)});
    Estimators("sun of 20 degrees, scene only", {prism}, 12, rounds, SunOver(slanted, 20.0, 10.0f), nullptr, 12u);
    Estimators("sun of 40 degrees, scene only", {prism}, 12, rounds, SunOver(slanted, 40.0, 5.0f), nullptr, 32u);
    Estimators("sun of 20 degrees, aimed", {prism}, 12, rounds, SunOver(slanted, 20.0, 10.0f), &one, 1u);
    Estimators("sun of 40 degrees, overlapping discs", {prism}, 12, rounds, SunOver(slanted, 40.0, 5.0f), &overlapping, 8u);
    Estimators("sun straight down", {prism}, 12, rounds, SunOver(down, 30.0, 10.0f), &one, 2u);
    Estimators("sun and dome", {prism}, 12, rounds, SunOver(slanted, 30.0, 5.0f), &one, 2u, float3(0.03f, 0.04f, 0.05f));
    const Glass beside = Solid(float3(-0.9f, 1.13f, -0.4f), float3(-0.45f, 1.18f, 0.4f), false, 1.5f, 0.0f);
    Estimators("sun, a glass without a disc", {prism, beside}, 12, rounds, SunOver(slanted, 30.0, 5.0f), &one, 6u);
    // What shades half of the glass stands far above it: a path that started
    // near the glass would pass through.
    const Glass shade = Solid(float3(-1.4f, 1.9f, -1.4f), float3(0.0f, 2.0f, 1.4f), false, kBlack, 0.0f);
    Estimators("sun, half of the glass shaded", {prism, shade}, 12, rounds, SunOver(down, 20.0, 10.0f, 2.1f), &one, 1u);
    // The size of the ground takes light paths from no object.
    Estimators("sun on a ground of 10 km", {prism}, 12, rounds, SunOver(slanted, 20.0, 10.0f, 1.2f, 1e4f), &one, 1u);
}

// The light paths' light on the floor against what a parallel sun of
// irradiance 3 across its direction sends there. No camera path finds it.
void Parallel()
{
    const float3 travel = normalize(float3(0.5f, -1.0f, 0.2f));
    const double cosine = -travel.y, albedo = 0.5;
    const CameraParams camera = Below(1.6f);
    auto light = [&](Glass const& solid, LightRecord const& sun, AimList const* aim, uint paths, uint debug) {
        return Render({solid}, sun, camera, paths, debug, 4096u, 31u, 12, kContributionAll, float(albedo), 0.0f, aim);
    };
    auto same = [](std::string const& name, double value, double error, double expected) {
        std::printf("parallel, %s: %.4f (%.4f), expected %.4f\n", name.c_str(), value, error, expected);
        Check(std::abs(value - expected) <= 4.0 * error + 1e-3 * expected, name + ": another light than the known one");
        Check(error < 0.01 * expected, name + ": too noisy to tell");
    };
    // Through a pane over all of the image: both surfaces let through
    // 1 - R, and what they reflect to each other leaves in the end:
    // (1 - R) / (1 + R). (Seven pairs of reflections are within the depth.)
    const float ior = 1.5f;
    const double sine = std::sqrt(1.0 - cosine * cosine) / ior, inside = std::sqrt(1.0 - sine * sine);
    const double rs = (cosine - ior * inside) / (cosine + ior * inside), rp = (ior * cosine - inside) / (ior * cosine + inside);
    const double reflectance = 0.5 * (rs * rs + rp * rp), through = (1.0 - reflectance) / (1.0 + reflectance);
    const Glass pane = Solid(float3(-9.0f, 0.7f, -9.0f), float3(9.0f, 0.8f, 9.0f), false, ior, 0.0f);
    LightRecord sun = SunOver(travel, 0.0, 3.0f, 0.8f, 9.0f);
    const double pixels = kSize * kSize, lit = 3.0 * cosine * albedo / 3.14159265358979323846;
    for (const bool aimed : {false, true}) {
        const AimList disc = WithDiscs({}, {float4(0.0f, 0.75f, 0.0f, 2.5f)});
        const Light pass = light(pane, sun, aimed ? &disc : nullptr, aimed ? 64u : 512u, 0u);
        same(aimed ? "through a pane, aimed" : "through a pane", pass.splats[1], pass.error[1], lit * through * pixels);
    }
    // Off one side of a mirror box, which sends the light back to the floor
    // before it.
    Glass mirror = Solid(float3(0.5f, 0.1f, -0.1f), float3(0.6f, 0.3f, 0.1f), false, kMirror, 0.0f);
    const float3 aside = normalize(float3(0.5f, -1.0f, 0.0f));
    sun = SunOver(aside, 0.0, 3.0f, 0.8f, 1.5f);
    const AimList disc = WithDiscs({}, {float4(0.55f, 0.2f, 0.0f, 0.2f)});
    const Light pass = light(mirror, sun, &disc, 256u, 0u);
    // The flux across the face, all of it on the floor in the image.
    const double flux = 3.0 * aside.x * 0.2 * 0.2, pixel = 1.6 / kSize * 1.6 / kSize;
    same("off a mirror", pass.splats[1], pass.error[1], flux * albedo / 3.14159265358979323846 / pixel);
    const Light unaimed = light(mirror, sun, nullptr, 2048u, 0u);
    same("off a mirror, the scene's disc alone", unaimed.splats[1], unaimed.error[1], flux * albedo / 3.14159265358979323846 / pixel);
    // At as many light paths.
    Check(unaimed.error[1] * std::sqrt(8.0) > 3.0 * pass.error[1], "a disc around the mirror hardly lowers the noise");
    // So narrow a light that a float holds the density of one path, but not
    // that of all of them: neither end may give the path up.
    LightRecord narrow = sun;
    narrow.u.x = 5.6e-38f;
    const float radiance = 3.0f / (2.0f * kPi * narrow.u.x);
    narrow.radiance = float4(radiance, radiance, radiance, 0.0f);
    const float one = causticSunPathDensity(disc, narrow, causticSunDensity(disc, narrow, float3(0.55f, 0.2f, 0.0f), aside));
    Check(std::isfinite(one) && std::isinf(one * 256.0f), "a narrow light: the density of all paths fits a float");
    const Light thin = light(mirror, narrow, &disc, 256u, 0u);
    same("off a mirror, a narrow light", thin.splats[1], thin.error[1], flux * albedo / 3.14159265358979323846 / pixel);
    // The light enters the scene a million units away: the hit is looked for
    // again from nearby.
    const LightRecord far = SunOver(aside, 0.0, 3.0f, 1e6f, 6e5f);
    const Light distant = light(mirror, far, &disc, 256u, 0u);
    same("off a mirror, from far away", distant.splats[1], distant.error[1], flux * albedo / 3.14159265358979323846 / pixel);
    const Light alone = light(mirror, sun, &disc, 64u, kCausticDebugPathTracer), none = light(mirror, sun, nullptr, 0u, 0u);
    Check(std::abs(alone.mean[1] - none.mean[1]) <= 4.0 * std::hypot(alone.error[1], none.error[1]) + 1e-6 &&
              pass.mean[1] > none.mean[1] + 0.5 * pass.splats[1],
          "camera paths find a parallel light");
}

// A light of radiance 1 from every direction over a white floor: everything
// looks 1, glass too, whichever strategy finds the light.
void AllAround()
{
    // The floor has no end: a wide box, so that hardly any line from below it
    // enters the box above it.
    const LightRecord sky = SunOver(float3(0.3f, -1.0f, 0.2f), 360.0, 1.0f, 1.2f, 1e4f);
    const AimList one = WithDiscs({}, {kAroundPrism});
    const double pixels = kSize * kSize;
    for (const uint debug : {0u, kCausticDebugPathTracer, kCausticDebugLightTracer}) {
        const Light light = Render({Prism()}, sky, Below(1.6f), 128u, debug, 4096u, 41u + debug, 200, kContributionAll, 1.0f,
                                   0.0f, &one, float3(0.0f), true);
        std::printf("light all around, strategy %u: %.4f (%.4f), %.4f of it from light paths\n", debug, light.mean[1] / pixels,
                    light.error[1] / pixels, light.splats[1] / pixels);
        Check(std::abs(light.mean[1] - pixels) <= 4.0 * light.error[1] + 2e-4 * pixels, "a light all around is not 1");
        Check(light.error[1] < 0.002 * pixels, "a light all around: too noisy to tell");
        Check(debug == kCausticDebugPathTracer || light.splats[1] > 0.02 * pixels, "a light all around: no light paths");
    }
}

} // namespace

int main()
{
    AllLines();
    KnownCases();
    Starts();
    Weights();
    WallWeights();
    CloseBehindWall();
    Strategies(4096u);
    Parallel();
    AllAround();
    if (failures) return 1;
    std::printf("caustic sun ok\n");
    return 0;
}
