// The GPU devices' round-cone intersector (shaders/integrator/round_cone.h)
// against Embree's RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE, which the CPU device
// traces: random curves (sharp bends, steep tapers, short pieces) and rays
// from outside, from inside tubes and joints, grazing, along the axis and
// from far away; hits, distances, piece parameters and normals agree.
//   prism_round_cone_test [-v]
#include "integrator/cpp/hlsl_math.h"
#include "integrator/round_cone.h"

#include <embree4/rtcore.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace {

int failures = 0;
bool verbose = false;

void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message.c_str());
        ++failures;
    }
}

struct Curves {
    std::vector<float4> vertices;
    std::vector<uint32_t> pieces;
};

// Curves as random walks: bends up to `bend` radians per piece, radii from
// `rmin` to `rmax` (each vertex its own), piece lengths from `lmin` to `lmax`.
Curves MakeCurves(std::mt19937& rng, int count, float bend, float rmin, float rmax, float lmin, float lmax)
{
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    auto randomDirection = [&] {
        const float z = 2.0f * unit(rng) - 1.0f, a = 6.2831853f * unit(rng), s = std::sqrt(1.0f - z * z);
        return float3(s * std::cos(a), s * std::sin(a), z);
    };
    Curves curves;
    for (int c = 0; c < count; ++c) {
        const int vertices = 2 + int(unit(rng) * 6.0f);
        float3 p(4.0f * unit(rng) - 2.0f, 4.0f * unit(rng) - 2.0f, 4.0f * unit(rng) - 2.0f);
        float3 d = randomDirection();
        const uint32_t first = uint32_t(curves.vertices.size());
        for (int v = 0; v < vertices; ++v) {
            curves.vertices.push_back(float4(p, rmin + (rmax - rmin) * unit(rng)));
            const float3 turn = randomDirection();
            d = normalize(d + float3(bend * unit(rng)) * turn);
            p = p + float3(lmin + (lmax - lmin) * unit(rng)) * d;
        }
        for (int v = 0; v + 1 < vertices; ++v) curves.pieces.push_back(first + uint32_t(v));
    }
    return curves;
}

struct Hit {
    bool hit = false;
    unsigned piece = 0;
    float t = 0.0f, u = 0.0f;
    float3 ng;
};

void DropExits(const RTCFilterFunctionNArguments* args)
{
    for (unsigned i = 0; i < args->N; ++i) {
        if (args->valid[i] == 0) continue;
        const float d = RTCRayN_dir_x(args->ray, args->N, i) * RTCHitN_Ng_x(args->hit, args->N, i) +
                        RTCRayN_dir_y(args->ray, args->N, i) * RTCHitN_Ng_y(args->hit, args->N, i) +
                        RTCRayN_dir_z(args->ray, args->N, i) * RTCHitN_Ng_z(args->hit, args->N, i);
        if (d > 0.0f) args->valid[i] = 0;
    }
}

struct EmbreeCurves {
    RTCDevice device = nullptr;
    RTCScene scene = nullptr;
    EmbreeCurves(Curves const& curves, bool exits)
    {
        device = rtcNewDevice(nullptr);
        scene = rtcNewScene(device);
        RTCGeometry geometry = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE);
        auto* v = static_cast<float4*>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_VERTEX, 0, RTC_FORMAT_FLOAT4,
                                                               sizeof(float4), curves.vertices.size()));
        std::memcpy(v, curves.vertices.data(), curves.vertices.size() * sizeof(float4));
        auto* index = static_cast<uint32_t*>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT,
                                                                     sizeof(uint32_t), curves.pieces.size()));
        std::memcpy(index, curves.pieces.data(), curves.pieces.size() * sizeof(uint32_t));
        if (!exits) rtcSetGeometryIntersectFilterFunction(geometry, DropExits);
        rtcCommitGeometry(geometry);
        rtcAttachGeometry(scene, geometry);
        rtcReleaseGeometry(geometry);
        rtcCommitScene(scene);
    }
    ~EmbreeCurves()
    {
        rtcReleaseScene(scene);
        rtcReleaseDevice(device);
    }
    Hit trace(float3 o, float3 d, float tnear, float tfar) const
    {
        RTCRayHit rh{};
        rh.ray.org_x = o.x;
        rh.ray.org_y = o.y;
        rh.ray.org_z = o.z;
        rh.ray.dir_x = d.x;
        rh.ray.dir_y = d.y;
        rh.ray.dir_z = d.z;
        rh.ray.tnear = tnear;
        rh.ray.tfar = tfar;
        rh.ray.mask = ~0u;
        rh.hit.geomID = RTC_INVALID_GEOMETRY_ID;
        rtcIntersect1(scene, &rh);
        Hit hit;
        if (rh.hit.geomID == RTC_INVALID_GEOMETRY_ID) return hit;
        hit.hit = true;
        hit.piece = rh.hit.primID;
        hit.t = rh.ray.tfar;
        hit.u = rh.hit.u;
        hit.ng = float3(rh.hit.Ng_x, rh.hit.Ng_y, rh.hit.Ng_z);
        return hit;
    }
};

// What the GPU's ray query does: every piece's test against the closest hit so far.
Hit TraceRoundCones(Curves const& curves, float3 o, float3 d, float tnear, float tfar, bool exits)
{
    Hit best;
    const size_t n = curves.pieces.size();
    for (size_t i = 0; i < n; ++i) {
        const uint32_t a = curves.pieces[i];
        const bool left = i > 0 && curves.pieces[i - 1] + 1 == a;
        const bool right = i + 1 < n && curves.pieces[i + 1] == a + 1;
        const float4 v0 = curves.vertices[a], v1 = curves.vertices[a + 1];
        const float4 vL = left ? curves.vertices[a - 1] : v0;
        const float4 vR = right ? curves.vertices[a + 2] : v1;
        const RoundConeHit h = roundConeIntersect(o, d, v0, v1, vL, vR, left, right, tnear, best.hit ? best.t : tfar,
                                                  exits);
        if (h.t < 0.0f) continue;
        best.hit = true;
        best.piece = unsigned(i);
        best.t = h.t;
        best.u = h.u;
        best.ng = h.ng;
    }
    return best;
}

struct Stats {
    int rays = 0, hits = 0, disagree = 0, tOff = 0, uOff = 0, nOff = 0;
    float tMax = 0.0f, nMax = 0.0f;
};

// The surface point of a hit: hit-for-hit agreement, or both at the same
// place when Embree and the intersector pick neighbouring pieces at a joint.
void Compare(Curves const& curves, EmbreeCurves const& embree, float3 o, float3 d, float tnear, float tfar,
             bool exits, Stats& stats, char const* label)
{
    ++stats.rays;
    const Hit e = embree.trace(o, d, tnear, tfar);
    const Hit g = TraceRoundCones(curves, o, d, tnear, tfar, exits);
    if (e.hit != g.hit) {
        ++stats.disagree;
        if (verbose)
            std::fprintf(stderr, "%s: embree %s (t %g) vs round cone %s (t %g)\n", label, e.hit ? "hit" : "miss", e.t,
                         g.hit ? "hit" : "miss", g.t);
        if (verbose && g.hit) {
            const uint32_t a = curves.pieces[g.piece];
            std::fprintf(stderr, "  piece %u u %g o (%g %g %g) d (%g %g %g)\n", g.piece, g.u, o.x, o.y, o.z, d.x, d.y, d.z);
            for (uint32_t v = a > 0 ? a - 1 : a; v <= a + 2 && v < curves.vertices.size(); ++v)
                std::fprintf(stderr, "  v%u (%g %g %g) r %g\n", v, curves.vertices[v].x, curves.vertices[v].y,
                             curves.vertices[v].z, curves.vertices[v].w);
        }
        return;
    }
    if (!e.hit) return;
    ++stats.hits;
    const float scale = std::max(1.0f, std::abs(e.t)) * length(d);
    const float dt = std::abs(e.t - g.t) / scale;
    stats.tMax = std::max(stats.tMax, dt);
    if (dt > 1e-3f) {
        ++stats.tOff;
        if (verbose) std::fprintf(stderr, "%s: t %g vs %g (pieces %u, %u)\n", label, e.t, g.t, e.piece, g.piece);
        return;
    }
    const float cosine = dot(normalize(e.ng), normalize(g.ng));
    const float angle = std::acos(std::min(1.0f, std::max(-1.0f, cosine)));
    stats.nMax = std::max(stats.nMax, angle);
    if (angle > 0.05f) {
        ++stats.nOff;
        if (verbose)
            std::fprintf(stderr, "%s: normal off by %g rad (pieces %u, %u, u %g, %g)\n", label, angle, e.piece, g.piece,
                         e.u, g.u);
    }
    // The parameter: the same piece, or the shared vertex of neighbours.
    const float ue = float(curves.pieces[e.piece]) + e.u, ug = float(curves.pieces[g.piece]) + g.u;
    if (std::abs(ue - ug) > 2e-2f) {
        ++stats.uOff;
        if (verbose) std::fprintf(stderr, "%s: u %g (piece %u) vs %g (piece %u)\n", label, e.u, e.piece, g.u, g.piece);
    }
}

void Report(char const* label, Stats const& s, double allowed)
{
    std::printf("%-28s rays %6d hits %6d disagree %4d t-off %4d u-off %4d n-off %4d (max t err %.2e, max angle %.3f)\n",
                label, s.rays, s.hits, s.disagree, s.tOff, s.uOff, s.nOff, double(s.tMax), double(s.nMax));
    const int bad = s.disagree + s.tOff + s.uOff + s.nOff;
    check(double(bad) <= allowed * double(s.rays),
          std::string(label) + ": " + std::to_string(bad) + " of " + std::to_string(s.rays) + " rays differ from Embree");
}

void Run(char const* name, Curves const& curves, std::mt19937& rng, bool exits, double allowed)
{
    EmbreeCurves embree(curves, exits);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    auto randomDirection = [&] {
        const float z = 2.0f * unit(rng) - 1.0f, a = 6.2831853f * unit(rng), s = std::sqrt(1.0f - z * z);
        return float3(s * std::cos(a), s * std::sin(a), z);
    };
    auto pointOn = [&](float* radius) {
        const size_t i = size_t(unit(rng) * float(curves.pieces.size())) % curves.pieces.size();
        const float4 a = curves.vertices[curves.pieces[i]], b = curves.vertices[curves.pieces[i] + 1];
        const float s = unit(rng);
        if (radius) *radius = a.w + s * (b.w - a.w);
        return roundConeXyz(a) + float3(s) * (roundConeXyz(b) - roundConeXyz(a));
    };
    const std::string prefix = std::string(name) + (exits ? "" : " (no exits)");
    Stats outside, inside, axial, far, grazing;
    for (int i = 0; i < 4000; ++i) {
        // From outside towards a point near the axis.
        const float3 target = pointOn(nullptr) + float3(0.2f) * randomDirection();
        const float3 o = target + float3(5.0f + 5.0f * unit(rng)) * randomDirection();
        Compare(curves, embree, o, target - o, 0.0f, 1e30f, exits, outside, (prefix + " outside").c_str());
        // From inside a tube (or a joint), any direction, with a small tnear.
        float r = 0.0f;
        const float3 p = pointOn(&r);
        const float3 inner = p + float3(0.5f * r * unit(rng)) * randomDirection();
        Compare(curves, embree, inner, randomDirection(), 1e-4f, 1e30f, exits, inside, (prefix + " inside").c_str());
        // Along a piece's axis.
        const size_t k = size_t(unit(rng) * float(curves.pieces.size())) % curves.pieces.size();
        const float3 a = roundConeXyz(curves.vertices[curves.pieces[k]]);
        const float3 b = roundConeXyz(curves.vertices[curves.pieces[k] + 1]);
        Compare(curves, embree, a + float3(-3.0f) * (b - a) + float3(0.01f) * randomDirection(), b - a, 0.0f, 1e30f,
                exits, axial, (prefix + " axial").c_str());
        // From far away, with an unnormalised direction (an instance's scale).
        const float3 fo = target + float3(200.0f) * randomDirection();
        Compare(curves, embree, fo, float3(0.37f) * (target - fo), 0.0f, 1e30f, exits, far, (prefix + " far").c_str());
        // Grazing: aimed at a point just about one radius off the axis.
        const float3 gp = pointOn(&r);
        const float3 side = normalize(cross(randomDirection(), float3(1.0f, 2.0f, 3.0f)));
        const float3 go = gp + float3(r * (0.98f + 0.04f * unit(rng))) * side + float3(-8.0f) * normalize(cross(side, float3(0.3f, 1.0f, 0.2f)));
        Compare(curves, embree, go, gp + float3(r) * side - go, 0.0f, 1e30f, exits, grazing,
                (prefix + " grazing").c_str());
    }
    Report((prefix + " outside").c_str(), outside, allowed);
    Report((prefix + " inside").c_str(), inside, allowed);
    // Rays along a piece's axis inside the tube's infinite cone: Embree's
    // discriminant (without the cross-product form) rounds below zero for
    // some and drops the whole piece; the intersector keeps them.
    Report((prefix + " axial").c_str(), axial, 10.0 * allowed);
    Report((prefix + " far").c_str(), far, allowed);
    // Grazing rays decide hit or miss on a rounding: a looser bound.
    Report((prefix + " grazing").c_str(), grazing, 10.0 * allowed);
}

} // namespace

int main(int argc, char** argv)
{
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "-v") verbose = true;
    std::mt19937 rng(7);
    for (bool exits : {true, false}) {
        Run("hair", MakeCurves(rng, 60, 0.6f, 0.01f, 0.03f, 0.1f, 0.4f), rng, exits, 0.002);
        Run("sharp bends", MakeCurves(rng, 40, 3.0f, 0.05f, 0.2f, 0.2f, 0.6f), rng, exits, 0.005);
        Run("steep tapers", MakeCurves(rng, 40, 0.8f, 0.0f, 0.4f, 0.1f, 0.5f), rng, exits, 0.005);
        Run("short pieces", MakeCurves(rng, 40, 1.5f, 0.1f, 0.3f, 0.02f, 0.15f), rng, exits, 0.01);
    }
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::printf("round cone intersector matches Embree\n");
    return failures ? 1 : 0;
}
