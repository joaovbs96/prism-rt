#pragma once

// Test helper: a small scene for the whole integrator without a renderer, a
// diffuse floor with convex glass, mirrors and black solids and one light above
// it, and the light of its image by the path tracer's strategies
// (shaders/integrator/caustic.h).

#include "integrator/cpp/hlsl_math.h"
#include "integrator/path_tracer.h"
#include "integrator/caustic.h"
#include "caustic_aim_lists.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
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

LightRecord Record(uint type, bool twoSided)
{
    LightRecord light{};
    light.info = uint4(type, twoSided ? kLightTwoSided : 0u, kLightTextureNone, 0u);
    light.radiance = float4(2.0f, 3.0f, 4.0f, 0.0f);
    light.n.w = 0.25f;
    return light;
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
    float ior;                   // kMirror, kBlack, kThin: not glass
    float strength;              // dispersedIor's; 0: not dispersive. kThin: the angle it turns rays by
};
constexpr float kMirror = 0.0f, kBlack = -1.0f;
// A wall without a thickness, all of the plane y = planes[0].w. Light that
// goes through turns by a small angle in x and y, from above as from below, so
// that a path is the same from both ends; by 0: a cutout.
constexpr float kThin = -2.0f;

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
    float3 sky = float3(0.0f);     // the dome's radiance, which only BSDF samples find
    bool floorBelow = false;       // rays from below meet the floor too
    std::vector<Ray>* rays = nullptr;  // the rays traced, where a test asks for them

    bool lampHit(TestHit const& hit) const { return hit.object == kLamp; }
    bool lampShines(TestHit const& hit) const
    {
        return lampHit(hit) && (hit.surface.front_face || (lamp.info.y & kLightTwoSided) != 0u);
    }
    bool isThin(TestHit const& hit) const { return hit.object >= 0 && (*glass)[hit.object].ior == kThin; }
    bool isDispersive(TestHit const& hit) const { return hit.object >= 0 && !isThin(hit) && (*glass)[hit.object].strength != 0.0f; }

    TestHit intersect(PathRay const& ray) const
    {
        if (rays) rays->push_back(ray.ray);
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
        if (floorBelow && d.y > 0.0f && -o.y / d.y > ray.ray.tnear && -o.y / d.y < t) {
            t = -o.y / d.y;
            found = true;
            front = false;
        }
        for (size_t g = 0; g < glass->size(); ++g) {
            float enter = -infinity(), leave = infinity();
            int in = -1, out = -1;
            std::vector<float4> const& planes = (*glass)[g].planes;
            if ((*glass)[g].ior == kThin) {
                const float s = (planes[0].w - o.y) / d.y;
                if (!(s > ray.ray.tnear) || !(s < t)) continue;
                t = s;
                found = true;
                front = d.y < 0.0f;
                best.object = int(g);
                primitive = 0u;
                n = float3(0.0f, 1.0f, 0.0f);
                continue;
            }
            for (size_t i = 0; i < planes.size(); ++i) {
                const float slope = dot(xyz(planes[i]), d), gap = planes[i].w - dot(xyz(planes[i]), o);
                if (slope < 0.0f && gap / slope > enter) {
                    enter = gap / slope;
                    in = int(i);
                } else if (slope > 0.0f && gap / slope < leave) {
                    leave = gap / slope;
                    out = int(i);
                } else if (slope == 0.0f && gap < 0.0f) {
                    enter = infinity(); // beside the solid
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
        if (hit.object != kFloor || !hit.surface.front_face || !(cosine > 0.0f)) return e;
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
        if (g.ior == kBlack) {
            s.scattered = false;
            return r;
        }
        if (g.ior == kThin) {
            const float angle = hit.surface.front_face ? g.strength : -g.strength;
            const float c = std::cos(angle), e = std::sin(angle);
            s.null_event = g.strength == 0.0f;
            s.transmitted = true;
            s.color = float3(1.0f);
            s.pdf = 1.0f;
            s.wi = s.null_event ? hit.surface.d : normalize(float3(-c * a.x + e * a.y, -e * a.x - c * a.y, -a.z));
            return r;
        }
        if (g.ior == kMirror) {
            s.delta = true;
            s.color = float3(1.0f);
            s.pdf = 1.0f;
            s.wi = normalize(n * (2.0f * dot(n, a)) - a);
            return r;
        }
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
    bool thinTransmissive(TestHit const& hit) const { return isThin(hit) && (*glass)[hit.object].strength != 0.0f; }
    BsdfSample thinSample(TestHit const&, float4) const { return noBsdfSample(); }
    bool occludedByOpaque(PathRay const& ray) const { return intersect(ray).surface.valid; }
    bool mayHaveCutouts() const { return false; }
    TestHit intersectNonOpaque(PathRay const& ray) const { return intersect(ray); }
    float3 environmentRadiance(float3, float) const { return sky; }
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
    bool causticSmoothLobes(TestHit const& hit) const { return hit.object >= 0 && !isThin(hit) && (*glass)[hit.object].ior != kBlack; }
    float causticIor(TestHit const& hit) const { return causticIorAt(hit, 0.0f); }
    float causticIorAt(TestHit const& hit, float l) const
    {
        return hit.object >= 0 && !isThin(hit) ? dispersedIor((*glass)[hit.object].ior, (*glass)[hit.object].strength, l) : 0.0f;
    }
    bool causticNoCutout(TestHit const& hit) const { return !isThin(hit) || (*glass)[hit.object].strength != 0.0f; }
    bool emitterCaustic(TestHit const& hit) const { return lampHit(hit); }
    uint causticAimTargets() const { return aim ? aim->causticAimTargets() : 0u; }
    float4 causticAimEntry(uint i) const { return aim->causticAimEntry(i); }
    uint causticSunList() const { return aim ? aim->causticSunList() : 0u; }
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
             float clamp = 0.0f, AimList const* aim = nullptr, float3 sky = float3(0.0f), bool floorBelow = false)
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
        tracer.backend.sky = sky;
        tracer.backend.floorBelow = floorBelow;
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
                AimList const* aim = nullptr, uint paths = 4u, float3 sky = float3(0.0f))
{
    const CameraParams camera = Below(1.6f);
    const Light off = Render(glass, lamp, camera, 0u, 0u, rounds, 1u, depth, kContributionAll, 0.5f, 0.0f, nullptr, sky);
    auto render = [&](uint debug, uint seed) {
        return Render(glass, lamp, camera, paths, debug, rounds, seed, depth, kContributionAll, 0.5f, 0.0f, aim, sky);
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

} // namespace
