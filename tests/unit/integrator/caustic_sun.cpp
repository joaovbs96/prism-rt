// Light paths of the caustic pass from distant lights (shaders/integrator/caustic.h).
//
// A light path is a line: its direction in the light's cone and a point on a
// disc across it. The lines drawn have the density causticSunDensity states,
// for parallel lights, cones as narrow as rounding allows and up to every
// direction, for discs that overlap, inside each other and far from the
// origin, and whatever point of the line it is asked for; it matches known
// cases. A path starts where its line enters the scene's box, never inside,
// also along the axes and on the box's own planes.
#include "integrator/cpp/hlsl_math.h"
#include "integrator/path_tracer.h"
#include "integrator/caustic.h"
#include "caustic_aim_lists.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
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
        const double far = causticSunPathDensity(sun, causticSunDensity(disc, sun, x, w));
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

} // namespace

int main()
{
    AllLines();
    KnownCases();
    Starts();
    if (failures) return 1;
    std::printf("caustic sun ok\n");
    return 0;
}
