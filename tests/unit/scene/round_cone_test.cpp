// The GPU round-cone intersector against Embree's round linear curves, for
// random curves and rays from outside, inside, along the axis and grazing; and
// rays through a strand seen close up, which start on the piece they leave.
//   prism_round_cone_test [-v]
#include "integrator/cpp/hlsl_math.h"
#include "integrator/types.h"
#include "integrator/round_cone.h"
#include "scene/curve_geometry.h"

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

Hit Trace(RTCScene scene, float3 o, float3 d, float tnear, float tfar)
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
    hit.t = rh.ray.tfar + rh.hit.v;  // v: the filter's correction, else 0
    hit.u = rh.hit.u;
    hit.ng = float3(rh.hit.Ng_x, rh.hit.Ng_y, rh.hit.Ng_z);
    return hit;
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
    Hit trace(float3 o, float3 d, float tnear, float tfar) const { return Trace(scene, o, d, tnear, tfar); }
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

// The start of a ray from a hit into or out of the tube, as offsetRayOrigin places it.
float3 Start(float3 o, float3 d, Hit const& hit, float radius, bool into)
{
    const float3 p = o + float3(hit.t) * d, n = float3(into ? -1.0f : 1.0f) * normalize(hit.ng);
    auto moved = [](float x, float along) {
        const int steps = int(256.0f * along);
        const float next = asfloat(uint(int(asuint(x)) + (x < 0.0f ? -steps : steps)));
        return std::abs(x) < 1.0f / 32.0f ? x + along * (1.0f / 65536.0f) : next;
    };
    return float3(moved(p.x, n.x), moved(p.y, n.y), moved(p.z, n.z)) + float3(hitOffsetError(o, hit.t, radius)) * n;
}

// A straight strand of `length` radii, as the curves are converted, seen from 2 radii
// above it near one end: every ray hits it, at the right depth, and a ray that goes on
// into the strand leaves it. `aligned`: along x and centred, where the starts' offsets are
// the smallest.
void CloseUp(float length, bool aligned)
{
    const float3 axis = aligned ? float3(1.0f, 0.0f, 0.0f) : float3(0.6f, 0.48f, 0.64f);
    const float3 side = aligned ? float3(0.0f, 0.0f, 1.0f) : float3(0.8f, -0.36f, -0.48f), across = cross(axis, side);
    const float before = aligned ? 0.5f : 0.95f;
    const float3 begin = float3(-before * length) * axis, end = float3((1.0f - before) * length) * axis;
    const std::vector<float> points{begin.x, begin.y, begin.z, end.x, end.y, end.z}, widths{2.0f};
    const std::vector<int> counts{2};
    prism::CurvesDesc desc;
    desc.type = prism::CurvesDesc::Type::Linear;
    desc.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
    desc.curveVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
    desc.widths = prism::BufferView::Of(widths, 1, prism::DataType::Float32);
    desc.widthsInterpolation = prism::Interpolation::Constant;
    CurveGeometry geometry(prism::curves::Convert(desc, 1.0));
    Curves curves;
    for (size_t i = 0; i < geometry.data.vertices.size(); i += 4) {
        float const* v = &geometry.data.vertices[i];
        curves.vertices.push_back(float4(v[0], v[1], v[2], v[3]));
    }
    curves.pieces = geometry.data.pieces;
    // The longest segments keep pieces of more than 100 radii.
    const float piece = std::max(1.0f, length / float(curves.pieces.size()) / 100.0f);
    const float tolerance = 5e-3f * piece * piece;
    RTCDevice device = rtcNewDevice(nullptr);
    RTCScene scene = rtcNewScene(device);
    geometry.setupEmbree(device, scene);
    rtcCommitScene(scene);
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    for (bool embree : {true, false}) {
        int rays = 0, missed = 0, off = 0, again = 0;
        auto trace = [&](float3 o, float3 d) {
            return embree ? Trace(scene, o, d, 0.0f, 1e30f) : TraceRoundCones(curves, o, d, 0.0f, 1e30f, false);
        };
        for (int i = 0; i < 20000; ++i) {
            const float3 o = float3(3.0f) * side;
            const float3 d = normalize(float3(0.9f * unit(rng)) * across + float3(2.0f * unit(rng)) * axis - o);
            ++rays;
            const Hit hit = trace(o, d);
            if (!hit.hit) {
                ++missed;
                continue;
            }
            const float3 p = o + float3(hit.t) * d, radial = p - float3(dot(p, axis)) * axis;
            if (std::abs(std::sqrt(dot(radial, radial)) - 1.0f) > tolerance) ++off;
            const float3 n = normalize(hit.ng);
            float3 into(unit(rng), unit(rng), unit(rng));
            if (dot(into, n) > 0.0f) into = -into;
            if (trace(Start(o, d, hit, 1.0f, true), normalize(into)).hit) ++again;
        }
        const std::string label = "strand of " + std::to_string(int(length)) + (aligned ? " radii along x, " : " radii, ") + (embree ? "Embree" : "round cone");
        std::printf("%-44s rays %6d missed %4d off %4d again %4d\n", label.c_str(), rays, missed, off, again);
        check(missed == 0, label + ": " + std::to_string(missed) + " rays miss it");
        check(off == 0, label + ": " + std::to_string(off) + " hits are off its surface");
        check(again <= rays / 1000, label + ": " + std::to_string(again) + " rays through it meet it again");
    }
    rtcReleaseScene(scene);
    rtcReleaseDevice(device);
}

// A cylinder of radius 1 without ends, in double precision.
struct Cylinder {
    double c[3], a[3];

    Cylinder(float3 point, float3 axis) : c{point.x, point.y, point.z}, a{axis.x, axis.y, axis.z}
    {
        const double l = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        for (double& x : a) x /= l;
    }
    // Across the axis: p - c.
    void across(double const p[3], bool point, double out[3]) const
    {
        double along = 0.0;
        for (int k = 0; k < 3; ++k) along += (out[k] = p[k] - (point ? c[k] : 0.0)) * a[k];
        for (int k = 0; k < 3; ++k) out[k] -= along * a[k];
    }
    double height(double const p[3]) const
    {
        double q[3];
        across(p, true, q);
        return std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]) - 1.0;
    }
    // The entry of a ray from outside, else a negative number; `nearest`: how near the axis its line gets.
    double enter(double const o[3], double const d[3], double& nearest) const
    {
        double q[3], e[3], ee = 0.0, qe = 0.0, qq = 0.0;
        across(o, true, q);
        across(d, false, e);
        for (int k = 0; k < 3; ++k) ee += e[k] * e[k], qe += q[k] * e[k], qq += q[k] * q[k];
        nearest = std::sqrt(std::max(0.0, qq - qe * qe / ee));
        const double disc = qe * qe - ee * (qq - 1.0);
        return disc < 0.0 || qq < 1.0 ? -1.0 : (-qe - std::sqrt(disc)) / ee;
    }
};

// Two strands of `length` radii whose axes pass each other at `gap` radii (2: they
// touch, less: they cross): rays that leave one near the other meet the other at once,
// against the exact strands. Only a ray that starts on both, to the hits' rounding error,
// may go into the other.
void Crossing(float length, float gap)
{
    const float3 axis(0.6f, 0.48f, 0.64f), side(0.8f, -0.36f, -0.48f);
    const float3 second = normalize(float3(0.3f) * axis + cross(axis, side));
    const float3 ends[4] = {float3(-0.45f * length) * axis, float3(0.55f * length) * axis,
                            float3(gap) * side - float3(0.45f * length) * second,
                            float3(gap) * side + float3(0.55f * length) * second};
    std::vector<float> points;
    for (float3 const& p : ends) points.insert(points.end(), {p.x, p.y, p.z});
    const std::vector<float> widths{2.0f};
    const std::vector<int> counts{2, 2};
    prism::CurvesDesc desc;
    desc.type = prism::CurvesDesc::Type::Linear;
    desc.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
    desc.curveVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
    desc.widths = prism::BufferView::Of(widths, 1, prism::DataType::Float32);
    desc.widthsInterpolation = prism::Interpolation::Constant;
    CurveGeometry geometry(prism::curves::Convert(desc, 1.0));
    Curves curves;
    for (size_t i = 0; i < geometry.data.vertices.size(); i += 4) {
        float const* v = &geometry.data.vertices[i];
        curves.vertices.push_back(float4(v[0], v[1], v[2], v[3]));
    }
    curves.pieces = geometry.data.pieces;
    // Rounding decides the number of pieces at the length limit: it can differ between the strands.
    const unsigned count = unsigned(curves.pieces.size());
    unsigned first = 1;
    while (first < count && curves.pieces[first] == curves.pieces[first - 1] + 1) ++first;
    check(first < count, "crossing: two strands");
    const double piece = length / std::min(first, std::max(1u, count - first)), error = 3e-7 * piece * piece;
    const Cylinder exact[2] = {Cylinder(float3(0.0f), axis), Cylinder(float3(gap) * side, second)};
    RTCDevice device = rtcNewDevice(nullptr);
    RTCScene scene = rtcNewScene(device);
    geometry.setupEmbree(device, scene);
    rtcCommitScene(scene);
    std::mt19937 rng(12);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    auto random = [&] { return float3(unit(rng), unit(rng), unit(rng)); };
    for (bool embree : {true, false}) {
        int rays = 0, meet = 0, lost = 0, wrong = 0, extra = 0;
        double highest = 0.0;
        auto trace = [&](float3 o, float3 d) {
            return embree ? Trace(scene, o, d, 0.0f, 1e30f) : TraceRoundCones(curves, o, d, 0.0f, 1e30f, false);
        };
        for (int i = 0; i < 200000; ++i) {
            const float3 o = float3(0.5f * gap) * side + float3(6.0f) * normalize(random());
            const float3 d = normalize(float3(0.5f * gap) * side + float3(1.5f) * random() - o);
            const Hit hit = trace(o, d);
            if (!hit.hit) continue;
            const int own = hit.piece < first ? 0 : 1;
            const float3 n = normalize(hit.ng);
            float3 out = normalize(random());
            if (dot(out, n) < 0.0f) out = -out;
            // The exact ray, from the exact hit.
            const double from[3] = {o.x, o.y, o.z}, along[3] = {d.x, d.y, d.z}, to[3] = {out.x, out.y, out.z};
            double nearest = 0.0;
            const double t = exact[own].enter(from, along, nearest);
            if (t < 0.0) continue;
            const double p[3] = {from[0] + t * along[0], from[1] + t * along[1], from[2] + t * along[2]};
            const double height = exact[1 - own].height(p);
            const double expected = exact[1 - own].enter(p, to, nearest);
            if (height < 0.0 || std::abs(nearest - 1.0) < 0.02) continue;
            ++rays;
            const Hit next = trace(Start(o, d, hit, 1.0f, false), out);
            const bool met = next.hit && (next.piece < first ? 0 : 1) != own;
            const bool expect = expected >= 0.0 && expected < 5.0;
            if (expect) ++meet;
            if (expect && !met) {
                ++lost;
                highest = std::max(highest, height);
                if (height > 1e-4 + 5.0 * error) ++wrong;
            }
            if (expected < 0.0 && met) ++extra;
        }
        const std::string label = "strands of " + std::to_string(int(length)) + " radii, " + (gap < 2.0f ? "crossing, " : "touching, ") +
                                  (embree ? "Embree" : "round cone");
        std::printf("%-48s rays %6d meet %6d lost %4d (up to %.2g radii away) extra %4d\n", label.c_str(), rays, meet, lost,
                    highest, extra);
        check(wrong == 0, label + ": " + std::to_string(wrong) + " rays that start off the other strand miss it");
        check(lost <= meet / 200, label + ": " + std::to_string(lost) + " rays miss the other strand");
        check(extra == 0, label + ": " + std::to_string(extra) + " rays meet a strand they pass");
    }
    rtcReleaseScene(scene);
    rtcReleaseDevice(device);
}

// Random curves of a given size as the CPU device traces them, against the intersector: Embree
// lets a piece begin early by a fixed amount, which is much of a very short one's length.
void Sized(char const* name, Curves curves, float size)
{
    for (float4& v : curves.vertices) v = float4(size * v.x, size * v.y, size * v.z, size * v.w);
    prism::curves::ConvertedCurves converted;
    for (float4 const& v : curves.vertices) converted.vertices.insert(converted.vertices.end(), {v.x, v.y, v.z, v.w});
    converted.pieces = curves.pieces;
    CurveGeometry geometry(std::move(converted));
    RTCDevice device = rtcNewDevice(nullptr);
    RTCScene scene = rtcNewScene(device);
    geometry.setupEmbree(device, scene);
    rtcCommitScene(scene);
    std::mt19937 rng(13);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    int rays = 0, hits = 0, holes = 0, extra = 0, off = 0;
    for (int i = 0; i < 40000; ++i) {
        // Past a point in or beside a piece, a third of them near its ends.
        const uint32_t a = curves.pieces[size_t(rng() % curves.pieces.size())];
        const float4 v0 = curves.vertices[a], v1 = curves.vertices[a + 1];
        const float u = i % 3 == 0 ? (unit(rng) > 0.0f ? 1.0f : 0.0f) + 0.05f * unit(rng) : 0.5f + 0.5f * unit(rng);
        const float3 axis = float3(v1.x - v0.x, v1.y - v0.y, v1.z - v0.z);
        const float3 beside = float3(1.2f * std::max(v0.w, v1.w) * unit(rng)) * normalize(float3(unit(rng), unit(rng), unit(rng)));
        const float3 target = float3(v0.x, v0.y, v0.z) + float3(u) * axis + beside;
        const float3 d = normalize(float3(unit(rng), unit(rng), unit(rng))), o = target - float3(8.0f * size) * d;
        const Hit cpu = Trace(scene, o, d, 0.0f, 1e30f), gpu = TraceRoundCones(curves, o, d, 0.0f, 1e30f, false);
        ++rays;
        if (gpu.hit) ++hits;
        if (gpu.hit && !cpu.hit) ++holes;
        if (!gpu.hit && cpu.hit) ++extra;
        if (gpu.hit && cpu.hit && std::abs(cpu.t - gpu.t) > 2e-3f * size) ++off;
    }
    const std::string label = std::string(name) + ", size " + std::to_string(size);
    std::printf("%-30s rays %6d hits %6d holes %4d extra %4d off %4d\n", label.c_str(), rays, hits, holes, extra, off);
    check(holes <= rays / 2000, label + ": " + std::to_string(holes) + " rays miss on the CPU");
    check(extra + off <= rays / 200, label + ": " + std::to_string(extra + off) + " rays hit elsewhere on the CPU");
    rtcReleaseScene(scene);
    rtcReleaseDevice(device);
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
    for (float length : {30.0f, 50.0f, 100.0f, 800.0f, 5000.0f, 20000.0f})
        for (bool aligned : {false, true}) CloseUp(length, aligned);
    for (float length : {20.0f, 100.0f, 800.0f})
        for (float gap : {1.0f, 2.0f}) Crossing(length, gap);
    for (float size : {1.0f, 0.01f, 0.001f}) {
        Sized("hair", MakeCurves(rng, 60, 0.6f, 0.01f, 0.03f, 0.1f, 0.4f), size);
        Sized("sharp bends", MakeCurves(rng, 40, 3.0f, 0.05f, 0.2f, 0.2f, 0.6f), size);
        Sized("steep tapers", MakeCurves(rng, 40, 0.8f, 0.0f, 0.4f, 0.1f, 0.5f), size);
        // Embree misses the round ends of the smallest pieces that are thicker than long.
        if (size > 0.001f) Sized("short pieces", MakeCurves(rng, 40, 1.5f, 0.1f, 0.3f, 0.02f, 0.15f), size);
    }
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::printf("round cone intersector matches Embree\n");
    return failures ? 1 : 0;
}
