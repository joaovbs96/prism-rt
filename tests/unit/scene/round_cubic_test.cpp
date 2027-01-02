// Curves traced as cubic segments (cubic_curves.h, round_cubic.h): random curves
// of every basis against the exact union of their spheres in double precision,
// for rays from outside, far away, grazing, along the curve, at joints and from
// inside, with and without exits; rays that leave a hit; intervals that end at a
// hit; repeated points; corners far from the origin; the hits' shading data; and
// instances of hairs whose boxes share Embree primitives.
//   prism_round_cubic_test [-v] [<seed of other curves and rays>]
#include "integrator/cpp/hlsl_math.h"
#include "integrator/types.h"
#include "integrator/round_cubic.h"
#include "scene/curve_geometry.h"

#include <embree4/rtcore.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

using prism::CurveAcceleration;
using prism::CurvesDesc;
using prism::curves::CubicCurves;

int failures = 0;
bool verbose = false;

void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message.c_str());
        ++failures;
    }
}

struct D3 {
    double x = 0, y = 0, z = 0;
};
D3 operator+(D3 a, D3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
D3 operator-(D3 a, D3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
D3 operator*(double s, D3 a) { return {s * a.x, s * a.y, s * a.z}; }
double Dot(D3 a, D3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
D3 Cross(D3 a, D3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double Length(D3 a) { return std::sqrt(Dot(a, a)); }
D3 Unit(D3 a) { return (1.0 / Length(a)) * a; }
D3 ToD(float3 v) { return {v.x, v.y, v.z}; }
float3 ToF(D3 v) { return float3(float(v.x), float(v.y), float(v.z)); }

struct Curves {
    std::shared_ptr<CubicCurves const> cubic;
    std::vector<float> guards;
    std::vector<uint32_t> first;  // each curve's first segment, and the end
};

float4 Control(Curves const& curves, size_t segment, int j)
{
    float const* c = &curves.cubic->controls[4 * (size_t(curves.cubic->segments[segment]) + size_t(j))];
    return float4(c[0], c[1], c[2], c[3]);
}
RoundCubic Segment(Curves const& curves, size_t segment)
{
    return {Control(curves, segment, 0), Control(curves, segment, 1), Control(curves, segment, 2),
            Control(curves, segment, 3)};
}

struct Hit {
    bool hit = false;
    unsigned segment = 0;
    double t = 0, u = 0;
    D3 ng;
};

struct D4 {
    D3 p;
    double r = 0;
};

// The union of a curve's spheres along a ray, in double precision: dense
// samples of the curve, each boundary refined at its extremum.
struct Union {
    struct Boundary {
        double t, v;  // v: segment + u
        bool entry;
    };
    std::vector<D4> k;  // control points in the ray's frame: x, y, z along the ray
    void at(double v, double& x, double& y, double& z, double& r) const
    {
        const size_t s = std::min(size_t(std::max(v, 0.0)), k.size() / 4 - 1);
        const double u = v - double(s), w = 1 - u, b[4] = {w * w * w, 3 * w * w * u, 3 * w * u * u, u * u * u};
        x = y = z = r = 0;
        for (int i = 0; i < 4; ++i) {
            D4 const& c = k[4 * s + i];
            x += b[i] * c.p.x, y += b[i] * c.p.y, z += b[i] * c.p.z, r += b[i] * c.r;
        }
    }
    // The squared half chord of the sphere at v, and its middle.
    double chord(double v, double& z) const
    {
        double x, y, r;
        at(v, x, y, z, r);
        return r > 0 ? r * r - x * x - y * y : -(x * x + y * y);
    }
    // To minimise; beside the ray it falls towards the spheres the ray meets.
    static constexpr double kMissed = 1e6;
    double distance(double v, int side) const
    {
        double z;
        const double c = chord(v, z);
        return c > 0 ? (side < 0 ? z - std::sqrt(c) : -(z + std::sqrt(c))) : kMissed - 1e9 * c;
    }
    template <typename F> static double Minimum(double lo, double hi, F f)
    {
        double a = lo + 0.381966 * (hi - lo), b = hi - 0.381966 * (hi - lo), fa = f(a), fb = f(b);
        for (int i = 0; i < 64; ++i) {
            if (fa < fb) { hi = b; b = a; fb = fa; a = lo + 0.381966 * (hi - lo); fa = f(a); }
            else { lo = a; a = b; fa = fb; b = hi - 0.381966 * (hi - lo); fb = f(b); }
        }
        return 0.5 * (lo + hi);
    }
    std::vector<Boundary> boundaries() const
    {
        constexpr int kSamples = 160;
        const int n = int(k.size() / 4) * kSamples;
        const double end = double(k.size() / 4), step = 1.0 / kSamples;
        std::vector<double> c(size_t(n) + 1), z(size_t(n) + 1);
        for (int i = 0; i <= n; ++i) c[i] = chord(i * step, z[i]);
        struct Interval { double t0, v0, t1, v1; };
        std::vector<Interval> parts;
        // The nearest minimum around the samples i to j, which all meet the ray: beside each
        // low one, and beside each joint, where the curve may turn between two samples.
        auto nearest = [&](int i, int j, int side, double& best, double& v) {
            auto sample = [&](int k) { return k < i || k > j ? kMissed : side * -z[k] - std::sqrt(c[k]); };
            auto along = [&](double x) { return distance(x, side); };
            best = kMissed;
            for (int k = i; k <= j; ++k) {
                if (k % kSamples != 0 && (sample(k) > sample(k - 1) || sample(k) > sample(k + 1))) continue;
                const double at = k * step;
                const double before = Minimum(std::max(0.0, at - step), at, along);
                for (double x : {before, at, Minimum(at, std::min(end, at + step), along)})
                    if (distance(x, side) < best) best = distance(x, side), v = x;
            }
        };
        for (int i = 0; i <= n; ++i) {
            if (c[i] > 0) {
                int j = i;
                while (j < n && c[j + 1] > 0) ++j;
                double t0, v0 = 0.0, t1, v1 = 0.0;
                nearest(i, j, -1, t0, v0);
                nearest(i, j, 1, t1, v1);
                parts.push_back({t0, v0, -t1, v1});
                i = j;
            } else if ((i == 0 || c[i - 1] <= c[i]) && (i == n || c[i + 1] < c[i]) && (i == 0 || c[i - 1] <= 0) && (i == n || c[i + 1] <= 0)) {
                const double v = Minimum(std::max(0.0, (i - 1) * step), std::min(end, (i + 1) * step), [&](double x) { double q; return -chord(x, q); });
                double q;
                if (chord(v, q) > 0) {
                    auto near = [&](int side) { return Minimum(std::max(0.0, v - step), std::min(end, v + step), [&](double x) { return distance(x, side); }); };
                    double a = near(-1), b = near(1);
                    if (distance(v, -1) < distance(a, -1)) a = v;
                    if (distance(v, 1) < distance(b, 1)) b = v;
                    parts.push_back({distance(a, -1), a, -distance(b, 1), b});
                }
            }
        }
        std::sort(parts.begin(), parts.end(), [](Interval const& a, Interval const& b) { return a.t0 < b.t0; });
        std::vector<Boundary> out;
        for (size_t i = 0; i < parts.size();) {
            Interval m = parts[i];
            for (++i; i < parts.size() && parts[i].t0 <= m.t1; ++i)
                if (parts[i].t1 > m.t1) m.t1 = parts[i].t1, m.v1 = parts[i].v1;
            out.push_back({m.t0, m.v0, true});
            out.push_back({m.t1, m.v1, false});
        }
        return out;
    }
};

// `scale` scales the radii; `pad`, of the float rounding of the points and the
// ray, is added.
Hit TraceReference(Curves const& curves, float3 of, float3 df, double tnear, double tfar, bool exits, double scale,
                   double pad)
{
    Hit best;
    const D3 o = ToD(of), dir = Unit(ToD(df));
    const double toT = 1.0 / Length(ToD(df));
    const D3 x = Unit(Cross(dir, std::abs(dir.x) < 0.7 ? D3{1, 0, 0} : D3{0, 1, 0})), y = Cross(dir, x);
    Union u;
    for (size_t c = 0; c + 1 < curves.first.size(); ++c) {
        const uint32_t first = curves.first[c], last = curves.first[c + 1];
        u.k.clear();
        double loX = 1e30, hiX = -1e30, loY = 1e30, hiY = -1e30;
        for (uint32_t s = first; s < last; ++s)
            for (int j = 0; j < 4; ++j) {
                const float4 p = Control(curves, s, j);
                const D3 q = D3{p.x, p.y, p.z} - o;
                const double r = scale * p.w +
                    pad * 2.4e-7 * (std::max({std::abs(p.x), std::abs(p.y), std::abs(p.z)}) + std::abs(Dot(q, dir)));
                u.k.push_back({{Dot(q, x), Dot(q, y), Dot(q, dir)}, r});
                D3 const& e = u.k.back().p;
                loX = std::min(loX, e.x - r), hiX = std::max(hiX, e.x + r);
                loY = std::min(loY, e.y - r), hiY = std::max(hiY, e.y + r);
            }
        if (loX > 0 || hiX < 0 || loY > 0 || hiY < 0) continue;
        for (Union::Boundary const& b : u.boundaries()) {
            const double t = b.t * toT;
            if (t < tnear || t > (best.hit ? best.t : tfar) || (!b.entry && !exits)) continue;
            double px, py, pz, pr;
            u.at(b.v, px, py, pz, pr);
            best.hit = true;
            best.t = t;
            best.segment = std::min(first + uint32_t(b.v), last - 1);
            best.u = b.v - double(best.segment - first);
            best.ng = (-px) * x + (-py) * y + (b.t - pz) * dir;
            break;
        }
    }
    return best;
}

unsigned seed = 0;  // of the curves and rays, from the command line

// The same numbers with every compiler: std's distributions differ, and so does
// the order of several draws in one expression.
struct Random {
    std::mt19937 rng;
    explicit Random(unsigned test) : rng(1000u * seed + test) {}
    double operator()() { return double(rng()) / 4294967296.0; }
    D3 direction()
    {
        const double z = 2.0 * (*this)() - 1.0, a = 6.283185307179586 * (*this)(), s = std::sqrt(1.0 - z * z);
        return {s * std::cos(a), s * std::sin(a), z};
    }
    // Up to `most` long.
    D3 offset(double most)
    {
        const double length = most * (*this)();
        return length * direction();
    }
};

struct Shape {
    char const* name;
    double bend;        // turn per control leg, radians
    double rmin, rmax;  // each control point's own radius; the legs are about 0.1 long
    bool taper;         // to a radius of zero at the last point
    bool corners;       // Bezier joints turn freely
    double offset;      // of the curves from the origin
    bool stops = false; // some control points lie on the one before
    double unit = 1.0;  // scales everything
};

Curves MakeCurves(Random& random, Shape const& shape, CurvesDesc::Basis basis, CurveAcceleration acceleration)
{
    std::vector<int32_t> counts;
    std::vector<float> points, widths;
    Curves curves;
    curves.first.push_back(0u);
    const bool bezier = basis == CurvesDesc::Basis::Bezier;
    for (int c = 0; c < 10; ++c) {
        const int segments = 1 + int(random() * 4.0), count = bezier ? 3 * segments + 1 : segments + 3;
        D3 p{shape.offset + 0.4 * random() - 0.2, 0.4 * random() - 0.2, 0.4 * random() - 0.2};
        D3 d = random.direction();
        for (int i = 0; i < count; ++i) {
            const double r = shape.taper ? shape.rmax * (1.0 - double(i) / (count - 1))
                                         : shape.rmin + (shape.rmax - shape.rmin) * random();
            const D3 q = shape.unit * p;
            points.insert(points.end(), {float(q.x), float(q.y), float(q.z)});
            widths.push_back(float(2.0 * shape.unit * r));
            if (shape.stops && i > 0 && random() < 0.4) continue;  // every curve has a length
            if (shape.corners || !bezier || i == 0 || i % 3 != 0) d = Unit(d + random.offset(shape.bend));
            p = p + 0.1 * (0.5 + random()) * d;
        }
        counts.push_back(count);
    }
    CurvesDesc desc;
    desc.basis = basis;
    desc.curveVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
    desc.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
    desc.widths = prism::BufferView::Of(widths, 1, prism::DataType::Float32);
    const prism::curves::ConvertedCurves converted = prism::curves::Convert(desc, 0.01, false, acceleration);
    check(converted.droppedCurves == 0 && converted.curves == counts.size(), "the curves convert");
    auto cubic = converted.cubic;
    for (size_t s = 1; s < cubic->segments.size(); ++s)
        if (!cubic->joinedBefore(s)) curves.first.push_back(uint32_t(s));
    curves.first.push_back(uint32_t(cubic->segments.size()));
    check(curves.first.size() == counts.size() + 1, "every curve has segments");
    curves.guards.resize(4 * (cubic->segments.size() * cubic->boxes + counts.size()));
    cubic->guards(curves.guards.data());
    curves.cubic = std::move(cubic);
    return curves;
}

int unguarded = 0;  // hits that roundCubicNear would drop
int outside = 0;    // hits outside the ray's interval

// Every segment's boxes against the closest hit so far; `curve`: only its own.
Hit Trace(Curves const& curves, float3 o, float3 d, float tnear, float tfar, bool exits, int curve = -1)
{
    Hit best;
    CubicCurves const& c = *curves.cubic;
    for (size_t s = 0; s < c.segments.size(); ++s) {
        if (curve >= 0 && c.curve(s) != size_t(curve)) continue;
        const bool left = c.joinedBefore(s), right = c.joinedAfter(s);
        const float3 before = left ? roundCubicXyz(Control(curves, s, 0) - Control(curves, s, -1)) : float3(0.0f);
        const float3 after = right ? roundCubicXyz(Control(curves, s, 4) - Control(curves, s, 3)) : float3(0.0f);
        for (uint32_t k = 0; k < c.boxes; ++k) {
            const float last = best.hit ? float(best.t) : tfar;
            const RoundCubicHit h = roundCubicIntersect(
                o, d, Segment(curves, s), float(k) / float(c.boxes), float(k + 1) / float(c.boxes),
                (left ? kRoundCubicBefore : 0u) | (right ? kRoundCubicAfter : 0u), before, after, tnear, last, exits);
            if (h.t < 0.0f) continue;
            outside += !(h.t >= tnear && h.t <= last);
            // The hit's own box must be one the quick test lets through.
            const uint32_t own = std::min(uint32_t(h.u * float(c.boxes)), c.boxes - 1);
            float const* g = &curves.guards[4 * (c.guard(s) + own)];
            if (!roundCubicNear(o, d, float4(g[0], g[1], g[2], g[3]), float4(g[4], g[5], g[6], g[7]), tnear, last))
                ++unguarded;
            best = {true, unsigned(s), h.t, h.u, ToD(h.ng)};
        }
    }
    return best;
}

struct Embree {
    RTCDevice device = rtcNewDevice(nullptr);
    RTCScene scene = rtcNewScene(device);
    const prism::curves::CubicGroups groups;
    explicit Embree(std::shared_ptr<CubicCurves const> curves) : groups(std::move(curves))
    {
        RTCGeometry geometry = groups.embreeGeometry(device);
        rtcCommitGeometry(geometry);
        rtcAttachGeometry(scene, geometry);
        rtcReleaseGeometry(geometry);
        rtcCommitScene(scene);
    }
    ~Embree()
    {
        rtcReleaseScene(scene);
        rtcReleaseDevice(device);
    }
    float trace(float3 o, float3 d, float tnear, float tfar) const
    {
        RTCRayHit rh{};
        rh.ray.org_x = o.x, rh.ray.org_y = o.y, rh.ray.org_z = o.z;
        rh.ray.dir_x = d.x, rh.ray.dir_y = d.y, rh.ray.dir_z = d.z;
        rh.ray.tnear = tnear, rh.ray.tfar = tfar;
        rh.ray.mask = ~0u;
        rh.hit.geomID = RTC_INVALID_GEOMETRY_ID;
        rtcIntersect1(scene, &rh);
        return rh.hit.geomID == RTC_INVALID_GEOMETRY_ID ? -1.0f : rh.ray.tfar;
    }
};

void Run(Shape const& shape, CurvesDesc::Basis basis, CurveAcceleration acceleration, bool exits)
{
    static const char* const bases[] = {"bezier", "bspline", "catmullRom"};
    static const char* const kinds[] = {"outside", "far", "grazing", "along", "joint", "inside"};
    constexpr int kRays = 400;
    Random random(7u + unsigned(basis));
    const Curves curves = MakeCurves(random, shape, basis, acceleration);
    const Embree embree(curves.cubic);
    const size_t segments = curves.cubic->segments.size();
    for (int kind = 0; kind < 6; ++kind) {
        // This tube meets itself: a ray inside one part enters another.
        if (kind == 5 && shape.stops) continue;
        int off = 0, differ = 0, hits = 0, edges = 0;
        double largest = 0.0, largestAngle = 0.0;
        for (int i = 0; i < kRays; ++i) {
            const size_t segment = size_t(random() * double(segments)) % segments;
            const double u = kind == 4 ? (random() < 0.5 ? 0.0 : 1.0) : random();
            const std::array<float, 4> at = curves.cubic->point(segment, float(u));
            const std::array<float, 4> along = curves.cubic->derivative(segment, float(u));
            const double r = at[3];
            const D3 p{at[0], at[1], at[2]}, tangent = Unit(D3{along[0], along[1], along[2]});
            const D3 side = Unit(Cross(tangent, random.direction()));
            D3 target = p + (1.3 * r * random()) * side, from = random.direction();
            double distance = 0.1 + 0.4 * random(), stretch = 1.0;
            if (kind == 1) distance = 40.0, stretch = 0.03 + 5.0 * random();
            if (kind == 2) target = p + (r * (0.98 + 0.04 * random())) * side, from = Unit(Cross(side, random.direction()));
            if (kind == 3) from = Unit(tangent + random.offset(0.02));
            if (kind == 4) target = p + (0.9 * r * random()) * side, from = Unit(side + 0.5 * random.direction());
            D3 o = target + distance * from, d = (stretch / distance) * (target - o);
            float tnear = 0.0f;
            if (kind == 5) o = p + (0.8 * r * random()) * side, d = random.direction(), tnear = float(1e-3 * r);
            const float3 of = ToF(o), df = ToF(d);
            const float tfar = 1e30f;
            const Hit found = Trace(curves, of, df, tnear, tfar, exits);
            // With a thousandth more or less radius the hit moves a little; a ray whose
            // hit then jumps or disappears grazes the tube.
            const Hit thin = TraceReference(curves, of, df, tnear, tfar, exits, 0.999, -1.0);
            const Hit wide = TraceReference(curves, of, df, tnear, tfar, exits, 1.001, 1.0);
            const Hit truth = TraceReference(curves, of, df, tnear, tfar, exits, 1.0, 0.0);
            hits += truth.hit;
            const double radius = truth.hit ? std::max(1e-12f, curves.cubic->point(truth.segment, float(truth.u))[3]) : 1.0;
            const double toRadii = Length(ToD(df)) / radius;
            if (thin.hit != wide.hit || (thin.hit && std::abs(thin.t - wide.t) * toRadii > 2.0)) {
                ++edges;
                continue;
            }
            // Rays along an edge depend on the number of boxes.
            if (!exits && embree.groups.boxes == curves.cubic->boxes) {
                const float t = embree.trace(of, df, tnear, tfar);
                differ += (t >= 0.0f) != found.hit || (found.hit && std::abs(t - float(found.t)) > 1e-5f * t);
            }
            const double low = std::min(thin.t, wide.t), high = std::max(thin.t, wide.t);
            const double error = found.hit && truth.hit ? std::max({low - found.t, found.t - high, 0.0}) * toRadii : 0.0;
            if (found.hit != truth.hit || error > 0.05) {
                ++off;
                if (verbose)
                    std::fprintf(stderr, "ray %d: reference %d t %.7g at %.6g, found %d t %.7g at %.6g (radius %.3g)\n", i,
                                 truth.hit, truth.t, truth.segment + truth.u, found.hit, found.t, found.segment + found.u, radius);
            } else if (truth.hit) {
                largest = std::max(largest, error);
                largestAngle = std::max(largestAngle, std::atan2(Length(Cross(found.ng, truth.ng)), Dot(found.ng, truth.ng)));
            }
        }
        const std::string label = std::string(shape.name) + " " + bases[int(basis)] + " " +
            prism::CurveAccelerationName(acceleration) + (exits ? " +exits " : " ") + kinds[kind];
        if (verbose)
            std::printf("%-44s hits %3d edges %3d off %2d largest %.1e radii, %.1e rad\n", label.c_str(), hits, edges, off,
                        largest, largestAngle);
        // The most over 30 seeds: 7, where a curve turns sharply or a ray runs along it; 18
        // along the long one, where the ray meets its first ball far from where it runs closest.
        const int most = kind == 3 && shape.rmax < 1e-4 ? 24 : 8;
        check(off <= most, label + ": " + std::to_string(off) + " of " + std::to_string(kRays) + " rays are off");
        // A box also finds hits of its neighbours: a few depend on the boxes' order.
        check(differ <= 2, label + ": " + std::to_string(differ) + " rays differ through Embree");
    }
}

// Rays that go on from a hit, outward or `into` the tube, starting off it by the
// hit's error alone (the integrator adds more: offsetRayOrigin), must not meet the
// curve there again; half of those into it start where segments join.
void Leave(Shape shape, double unit, bool into)
{
    shape.unit = unit;
    Random random(11u);
    const Curves curves = MakeCurves(random, shape, CurvesDesc::Basis::Bspline, CurveAcceleration::Balanced);
    const size_t segments = curves.cubic->segments.size();
    int hits = 0, again = 0;
    for (int i = 0; i < 4000; ++i) {
        const size_t segment = size_t(random() * double(segments)) % segments;
        const double u = random(), joint = 1e-3 * random();
        const std::array<float, 4> at =
            curves.cubic->point(segment, float(!into || u < 0.5 ? u : u < 0.75 ? joint : 1.0 - joint));
        const D3 target = D3{at[0], at[1], at[2]} + random.offset(0.9 * at[3]);
        const D3 o = target + (0.5 * unit) * random.direction();
        const float3 of = ToF(o), df = ToF(Unit(target - o));
        const Hit hit = Trace(curves, of, df, 0.0f, 1e30f, false);
        if (!hit.hit) continue;
        ++hits;
        const float radius = curves.cubic->point(hit.segment, float(hit.u))[3];
        const float3 n = ToF(Unit(hit.ng));
        const float3 side = into ? -n : n;
        const float3 from = of + float3(float(hit.t)) * df + hitOffsetError(of, float(hit.t), radius) * side;
        float3 out = ToF(random.direction());
        if (dot(out, side) < 0.0f) out = -out;
        const float reach = (into ? 3.0f : 0.1f) * radius;
        const Hit found = Trace(curves, from, out, 0.0f, reach, false);
        again += found.hit && !TraceReference(curves, from, out, 0.0, reach, false, 1.0, 0.0).hit;
    }
    const std::string label =
        std::string(shape.name) + (into ? " into it" : "") + " in units of " + std::to_string(unit);
    if (verbose) std::printf("%s: %d of %d rays meet the curve again\n", label.c_str(), again, hits);
    check(hits > 2000, label + ": rays hit");
    // A ray that slides on just inside the wall of a bend may meet it again: 1 of 4,000 in 1 of 30 seeds.
    check(again <= (into ? 4 : 0),
          label + ": " + std::to_string(again) + " of " + std::to_string(hits) + " rays meet the curve again");
}

// A ray that ends or begins at a hit, or a few float steps past it, still has it,
// however far away it starts and whatever its direction's length.
void Interval()
{
    Random random(17u);
    const Curves curves = MakeCurves(random, {"thick", 0.5, 0.008, 0.012, false, false, 0.0, false, 10.0},
                                     CurvesDesc::Basis::Bspline, CurveAcceleration::Balanced);
    const size_t segments = curves.cubic->segments.size();
    int hits = 0, lost = 0;
    for (const double distance : {1.0, 1e3, 1e5})
        for (int i = 0; i < 2000; ++i) {
            const size_t segment = size_t(random() * double(segments)) % segments;
            const std::array<float, 4> at = curves.cubic->point(segment, float(random()));
            const D3 target = D3{at[0], at[1], at[2]} + random.offset(0.9 * at[3]);
            const D3 from = random.direction();
            const float3 o = ToF(target + distance * from), d = ToF(-(0.03 + 5.0 * random()) * from);
            const Hit hit = Trace(curves, o, d, 0.0f, 1e30f, false);
            if (!hit.hit) continue;
            ++hits;
            float before = float(hit.t), after = before;
            for (int k = 0; k < 4; ++k) {
                lost += !Trace(curves, o, d, 0.0f, after, false).hit;
                lost += !Trace(curves, o, d, before, 1e30f, false).hit;
                // Whether these hit is open, but not outside the interval (`outside`).
                Trace(curves, o, d, 0.0f, before, false);
                Trace(curves, o, d, after, 1e30f, false);
                before = std::nextafter(before, 0.0f);
                after = std::nextafter(after, INFINITY);
            }
        }
    check(hits > 4000, "rays from near and far hit");
    check(lost == 0, std::to_string(lost) + " rays that end or begin at a hit lose it");
}

// A sharp corner (a point three times) keeps its tangents and has no gap on its
// outer side at any distance from the origin.
void Corner(double offset, double turn, double radius)
{
    const D3 corner{offset + 0.03, 0.01, 0.02}, in{1.0, 0.0, 0.0}, out{std::cos(turn), std::sin(turn), 0.0};
    const D3 authored[] = {corner - 0.2 * in, corner - 0.1 * in, corner, corner, corner, corner + 0.1 * out, corner + 0.2 * out};
    std::vector<float> points;
    for (D3 const& p : authored) points.insert(points.end(), {float(p.x), float(p.y), float(p.z)});
    const std::vector<int32_t> counts{int32_t(points.size() / 3)};
    CurvesDesc desc;
    desc.basis = CurvesDesc::Basis::Bspline;
    desc.curveVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
    desc.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
    Curves curves;
    curves.cubic = prism::curves::Convert(desc, 2.0 * radius).cubic;
    curves.guards.resize(4 * (curves.cubic->segments.size() * curves.cubic->boxes + 1));
    curves.cubic->guards(curves.guards.data());
    Random random(19u);
    int lost = 0, still = 0;
    for (size_t s = 0; s < curves.cubic->segments.size(); ++s)
        for (float u : {0.0f, 1.0f}) {
            const std::array<float, 4> d = curves.cubic->derivative(s, u);
            still += !(Length({d[0], d[1], d[2]}) > 0.0);
        }
    for (int i = 0; i < 1000; ++i) {
        const D3 from = random.direction();
        if (Dot(from, in) < 0.05 || Dot(from, out) > -0.05) continue;
        const Hit hit = Trace(curves, ToF(corner + 0.5 * from), ToF(-1.0 * from), 0.0f, 1e30f, false);
        lost += !hit.hit || std::abs(hit.t - 0.5 + radius) > 0.1 * radius;
    }
    const std::string label = "a corner of " + std::to_string(turn) + " with radius " + std::to_string(radius) + ", " +
        std::to_string(offset) + " from the origin: ";
    check(lost == 0, label + std::to_string(lost) + " rays find a gap");
    check(still == 0, label + std::to_string(still) + " segment ends have no tangent");
}

// A hit of `piece` at `u` to prepare (CurveGeometry::prepareHit).
RayHit At(unsigned piece, float u)
{
    RTCRayHit raw{};
    raw.hit.geomID = RTC_INVALID_GEOMETRY_ID;
    RayHit hit(raw);
    hit.primid = int(piece);
    hit.u = u;
    return hit;
}

// A hit's tangent and primvars follow the authored curve, also where its
// segments are split. `cubic`: with a vertex primvar beside the varying one.
void HitData(CurvesDesc::Basis basis, bool cubic)
{
    const int step = basis == CurvesDesc::Basis::Bezier ? 3 : 1, segments = 3, count = (segments - 1) * step + 4;
    Random random(5u);
    std::vector<float> points, vertex, varying;
    for (int i = 0; i < count; ++i) {
        const D3 p = random.direction();
        points.insert(points.end(), {float(p.x), float(p.y), float(p.z)});
        vertex.push_back(float(random()));
    }
    for (int i = 0; i <= segments; ++i) varying.push_back(float(random()));
    const std::vector<int32_t> counts{count};
    CurvesDesc desc;
    desc.basis = basis;
    desc.curveVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
    desc.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
    prism::Primvar primvar;
    primvar.name = "varying";
    primvar.interpolation = prism::Interpolation::Varying;
    primvar.data = prism::BufferView::Of(varying, 1, prism::DataType::Float32);
    desc.primvars.push_back(primvar);
    primvar.name = "vertex";
    primvar.interpolation = prism::Interpolation::Vertex;
    primvar.data = prism::BufferView::Of(vertex, 1, prism::DataType::Float32);
    if (cubic) desc.primvars.push_back(primvar);
    const CurveGeometry geometry(prism::curves::Convert(desc, 0.02));
    check(geometry.cubic->segments.size() > size_t(segments), "strongly bent segments are split");
    // The coefficient of u^3 of the values v0 to v3 is this times v3 - v0 + 3 (v1 - v2).
    const double leading = basis == CurvesDesc::Basis::Bezier ? 1.0 : basis == CurvesDesc::Basis::Bspline ? 1.0 / 6.0 : 0.5;
    double worstVertex = 0.0, worstVarying = 0.0, worstTangent = 0.0;
    for (size_t piece = 0; piece < geometry.pieceCount(); ++piece)
        for (float t : {0.0f, 0.2f, 0.5f, 0.9f}) {
            RayHit hit = At(unsigned(piece), t);
            geometry.prepareHit(hit, Float3(0.0f, 1.0f, 0.0f), nullptr);
            const double at = double(hit.u) * segments;
            const int s = std::min(int(at), segments - 1);
            double w[4], d[4], value = 0.0;
            prism::curves::CubicWeights(basis, at - s, w, d);
            D3 tangent;
            for (int j = 0; j < 4; ++j) {
                const int i = s * step + j;
                value += w[j] * vertex[size_t(i)];
                tangent = tangent + d[j] * D3{points[size_t(3 * i)], points[size_t(3 * i + 1)], points[size_t(3 * i + 2)]};
            }
            const double linear = varying[size_t(s)] + (at - s) * (varying[size_t(s) + 1] - varying[size_t(s)]);
            float found = 0.0f;
            check(geometry.primvarTable.interpolatePrimvar("varying", unsigned(piece), hit.bary_u, hit.bary_v, &found, 1),
                  "the varying primvar is found");
            worstVarying = std::max(worstVarying, std::abs(found - linear));
            // Kept as the quadratic through three points of each half: this far off at most.
            float const* v = &vertex[size_t(s * step)];
            const double most = leading * std::abs(v[3] - v[0] + 3.0 * (double(v[1]) - v[2])) / (96.0 * std::sqrt(3.0));
            if (cubic && geometry.primvarTable.interpolatePrimvar("vertex", unsigned(piece), hit.bary_u, hit.bary_v, &found, 1))
                worstVertex = std::max(worstVertex, std::abs(found - value) - most);
            const D3 along{hit.tangent.x(), hit.tangent.y(), hit.tangent.z()};
            worstTangent = std::max(worstTangent, Length(Unit(tangent) - along));
        }
    if (verbose) std::printf("hit data: vertex %.1e, varying %.1e, tangent %.1e\n", worstVertex, worstVarying, worstTangent);
    check(worstVarying < 1e-5, "varying primvars are linear along the authored segment");
    check(worstVertex < 1e-5, "vertex primvars follow the authored cubic");
    check(worstTangent < 1e-3, "tangents follow the authored curve");
}

// Points repeated at the start, in the middle or at the end of a strand, as when
// strands are padded to one point count, change nothing but the curve parameter.
void Padded(CurvesDesc::Basis basis)
{
    const bool bezier = basis == CurvesDesc::Basis::Bezier;
    std::vector<float> controls, values;
    for (int places = 0; places < 8; ++places) {
        const std::string label = "basis " + std::to_string(int(basis)) + " padded at places " + std::to_string(places) + ": ";
        std::vector<float> points, widths, vertex, varying;
        for (int i = 0; i <= 6; ++i) {
            // The third copy makes a B-spline or Catmull-Rom curve reach the point;
            // more only add segments without length.
            const int extra = i % 3 == 0 && (places >> (i / 3) & 1) ? 3 : 0;
            for (int k = 0; k < (bezier || i % 3 != 0 ? 1 : 3) + extra; ++k) {
                points.insert(points.end(), {0.1f * float(i) + 0.3f, 0.03f * float(i % 2), 0.01f * float(i * i % 5)});
                widths.push_back(0.02f + 0.004f * float(i % 4));
                vertex.push_back(float(i * i % 7));
            }
        }
        const int count = int(vertex.size()), segments = bezier ? (count - 1) / 3 : count - 3;
        for (int i = 0; i <= segments; ++i) varying.push_back(float(i) / float(segments));
        const std::vector<int32_t> counts{count};
        CurvesDesc desc;
        desc.basis = basis;
        desc.curveVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
        desc.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
        desc.widths = prism::BufferView::Of(widths, 1, prism::DataType::Float32);
        prism::Primvar primvar;
        primvar.name = "varying";
        primvar.interpolation = prism::Interpolation::Varying;
        primvar.data = prism::BufferView::Of(varying, 1, prism::DataType::Float32);
        desc.primvars.push_back(primvar);
        primvar.name = "vertex";
        primvar.interpolation = prism::Interpolation::Vertex;
        primvar.data = prism::BufferView::Of(vertex, 1, prism::DataType::Float32);
        desc.primvars.push_back(primvar);
        const CurveGeometry geometry(prism::curves::Convert(desc, 0.02));
        std::vector<float> found;
        double worst = 0.0;
        for (size_t piece = 0; piece < geometry.pieceCount(); ++piece)
            for (float t : {0.0f, 0.4f, 1.0f}) {
                RayHit hit = At(unsigned(piece), t);
                geometry.prepareHit(hit, Float3(0.0f, 1.0f, 0.0f), nullptr);
                float u = -1.0f;
                geometry.primvarTable.interpolatePrimvar("varying", unsigned(piece), hit.bary_u, hit.bary_v, &u, 1);
                // At the segments' ends, which a gap in the parameter joins.
                if (t != 0.4f && (piece + (t == 1.0f)) % geometry.cubic->halves == 0)
                    worst = std::max(worst, double(std::abs(u - hit.u)));
                geometry.primvarTable.interpolatePrimvar("vertex", unsigned(piece), hit.bary_u, hit.bary_v, &u, 1);
                found.push_back(u);
            }
        check(worst < 1e-5, label + "varying primvars follow the curve parameter");
        if (places == 0) controls = geometry.cubic->controls, values = found;
        check(geometry.cubic->controls == controls, label + "the same segments");
        check(found == values, label + "the same vertex primvars");
        // Turns back at a point given three times, so that its tube meets itself.
        if (basis == CurvesDesc::Basis::CatmullRom) continue;
        // Rays inside the tube towards its joints meet no ball there.
        Curves curves;
        curves.cubic = geometry.cubic;
        curves.first = {0u, uint32_t(curves.cubic->segments.size())};
        curves.guards.resize(4 * (curves.cubic->segments.size() * curves.cubic->boxes + 1));
        curves.cubic->guards(curves.guards.data());
        int met = 0;
        for (size_t s = 0; s < curves.cubic->segments.size(); ++s)
            for (float joint : {0.0f, 1.0f}) {
                const std::array<float, 4> a = curves.cubic->point(s, 0.5f), b = curves.cubic->point(s, joint);
                const float3 o(a[0], a[1], a[2]), d = ToF(Unit(D3{b[0], b[1], b[2]} - ToD(o)));
                met += Trace(curves, o, d, 1e-4f, 1e30f, false).hit &&
                    !TraceReference(curves, o, d, 1e-4, 1e30, false, 1.0, 0.0).hit;
            }
        check(met == 0, label + std::to_string(met) + " rays inside the tube meet a joint");
    }
}

// A shadow query that only one hair blocks.
struct HairQuery {
    RTCRayQueryContext context;
    CubicCurves const* curves;
    unsigned geometry, hair;
};

void OnlyHair(RTCFilterFunctionNArguments const* args)
{
    auto const* query = reinterpret_cast<HairQuery const*>(args->context);
    auto const* hit = reinterpret_cast<RTCHit const*>(args->hit);
    if (hit->geomID != query->geometry ||
        query->curves->curve(hit->primID / query->curves->halves) != query->hair)
        args->valid[0] = 0;
}

void HairOccluded(RTCOccludedFunctionNArguments const* args) { prism::curves::OccludedByCubic(args, OnlyHair); }

// Hairs of two prims side by side, so that the groups mix them, in two instances
// of which one moves: a hit names its own hair, prim and instance, and shadow
// rays pass the other hairs of a group. Returns the prims' bytes on the CPU.
size_t Groups(CurveAcceleration acceleration)
{
    constexpr int kHairs = 9, kSegments = 3;
    const std::string label = std::string("groups of ") + prism::CurveAccelerationName(acceleration) + " curves: ";
    Random random(13u);
    RTCDevice device = rtcNewDevice(nullptr);
    RTCScene prototype = rtcNewScene(device), top = rtcNewScene(device);
    std::vector<Curves> curves(2);
    std::vector<std::unique_ptr<CurveGeometry>> prims;
    for (int prim = 0; prim < 2; ++prim) {
        std::vector<float> points, names;
        const std::vector<float> widths{0.005f};
        const std::vector<int32_t> counts(kHairs, 3 * kSegments + 1);
        for (int h = 0; h < kHairs; ++h) {
            names.push_back(float(100 * prim + h));
            for (int i = 0; i <= 3 * kSegments; ++i)
                points.insert(points.end(), {float(0.01 * h + 0.005 * prim + 0.002 * random()), 0.03f * float(i),
                                             float(0.004 * random())});
        }
        CurvesDesc desc;
        desc.basis = CurvesDesc::Basis::Bezier;
        desc.curveVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
        desc.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
        desc.widths = prism::BufferView::Of(widths, 1, prism::DataType::Float32);
        desc.widthsInterpolation = prism::Interpolation::Constant;
        prism::Primvar name;
        name.name = "hair";
        name.interpolation = prism::Interpolation::Uniform;
        name.data = prism::BufferView::Of(names, 1, prism::DataType::Float32);
        desc.primvars.push_back(name);
        prims.push_back(std::make_unique<CurveGeometry>(prism::curves::Convert(desc, 1.0, false, acceleration)));
        auto const& cubic = prims.back()->cubic;
        curves[size_t(prim)].guards.resize(4 * (cubic->segments.size() * cubic->boxes + kHairs));
        cubic->guards(curves[size_t(prim)].guards.data());
        curves[size_t(prim)].cubic = cubic;
        check(prims.back()->setupEmbree(device, prototype) == unsigned(prim), label + "the prims' ids");
        size_t mixed = 0;
        auto const& groups = prims.back()->cubicGroups->groups;
        const uint32_t boxes = prims.back()->cubicGroups->boxes;
        for (auto const& group : groups) {
            bool other = false;
            for (const uint32_t box : group.box)
                other = other || cubic->curve(box / boxes) != cubic->curve(group.box[0] / boxes);
            mixed += other;
        }
        check(4 * mixed > groups.size(), label + "hairs share groups");
        check(4 * groups.size() == cubic->segments.size() * boxes, label + "every box is in a group");
    }
    rtcCommitScene(prototype);
    RTCGeometry instances[2];
    for (RTCGeometry& instance : instances) {
        instance = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_INSTANCE);
        rtcSetGeometryInstancedScene(instance, prototype);
        rtcAttachGeometry(top, instance);
        rtcReleaseGeometry(instance);
    }
    int hits = 0, wrong = 0, blocked = 0, wronglyBlocked = 0;
    for (const float moved : {0.5f, 0.75f}) {
        const float shifts[2] = {0.0f, moved};
        for (int i = 0; i < 2; ++i) {
            const float transform[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, shifts[i], 0, 0};
            rtcSetGeometryTransform(instances[i], 0, RTC_FORMAT_FLOAT3X4_COLUMN_MAJOR, transform);
            rtcCommitGeometry(instances[i]);
        }
        rtcCommitScene(top);
        for (int i = 0; i < 3000; ++i) {
            const unsigned at = random() < 0.5 ? 0u : 1u;
            const size_t prim = random() < 0.5 ? 0 : 1;
            const size_t segment = size_t(random() * double(curves[prim].cubic->segments.size()));
            const std::array<float, 4> p = curves[prim].cubic->point(segment, float(random()));
            const D3 target = D3{p[0], p[1], p[2]} + random.offset(0.9 * p[3]);
            // Every second ray runs along the row of hairs and meets many.
            const D3 from = i % 2 ? Unit(D3{1.0, 0.1 * random(), 0.02 * random()}) : random.direction();
            float3 o = ToF(target + 0.2 * from);
            const float3 d = ToF(-1.0 * from);
            RTCRayHit rh{};
            rh.ray.org_x = o.x + shifts[at], rh.ray.org_y = o.y, rh.ray.org_z = o.z;
            rh.ray.dir_x = d.x, rh.ray.dir_y = d.y, rh.ray.dir_z = d.z;
            rh.ray.tfar = 0.4f;  // short of the other instance
            rh.ray.mask = ~0u;
            rh.hit.geomID = RTC_INVALID_GEOMETRY_ID;
            const RTCRay shadow = rh.ray;
            o.x = rh.ray.org_x - shifts[at];
            Hit best;
            size_t bestPrim = 0;
            for (size_t k = 0; k < 2; ++k) {
                const Hit found = Trace(curves[k], o, d, 0.0f, best.hit ? float(best.t) : 0.4f, false);
                if (found.hit) best = found, bestPrim = k;
            }
            rtcIntersect1(top, &rh);
            const bool hit = rh.hit.geomID != RTC_INVALID_GEOMETRY_ID;
            hits += hit;
            if (hit != best.hit) ++wrong;
            else if (hit) {
                RayHit found = At(rh.hit.primID, rh.hit.u);
                float name = -1.0f;
                // At a joint either segment has the hit.
                bool same = rh.hit.geomID == bestPrim && rh.hit.instID[0] == at &&
                    std::abs(double(rh.hit.primID) + rh.hit.u - best.segment - best.u) < 1e-3;
                if (same) {
                    prims[bestPrim]->prepareHit(found, Float3(rh.hit.Ng_x, rh.hit.Ng_y, rh.hit.Ng_z).normalize(), nullptr);
                    same = prims[bestPrim]->primvarTable.interpolatePrimvar("hair", rh.hit.primID, found.bary_u,
                                                                           found.bary_v, &name, 1) &&
                        std::abs(name - float(100 * bestPrim + curves[bestPrim].cubic->curve(best.segment))) < 0.01f;
                }
                wrong += !same;
            }
            HairQuery query;
            rtcInitRayQueryContext(&query.context);
            query.curves = curves[prim].cubic.get();
            query.geometry = unsigned(prim);
            query.hair = unsigned(random() * kHairs);
            RTCOccludedArguments args;
            rtcInitOccludedArguments(&args);
            args.flags = RTC_RAY_QUERY_FLAG_INVOKE_ARGUMENT_FILTER;
            args.context = &query.context;
            args.occluded = HairOccluded;
            RTCRay ray = shadow;
            rtcOccluded1(top, &ray, &args);
            const bool expected = Trace(curves[prim], o, d, 0.0f, 0.4f, false, int(query.hair)).hit;
            blocked += expected;
            wronglyBlocked += (ray.tfar < 0.0f) != expected;
        }
    }
    if (verbose) std::printf("%s%d hits, %d wrong; %d blocked, %d wrong\n", label.c_str(), hits, wrong, blocked, wronglyBlocked);
    check(hits > 4000 && blocked > 500, label + "rays hit");
    check(wrong == 0, label + std::to_string(wrong) + " hits name another hair");
    check(wronglyBlocked == 0, label + std::to_string(wronglyBlocked) + " shadow rays are wrong");
    const size_t bytes = prims[0]->bytes() + prims[1]->bytes();
    prims.clear();
    rtcReleaseScene(top);
    rtcReleaseScene(prototype);
    rtcReleaseDevice(device);
    return bytes;
}

} // namespace

int main(int argc, char** argv)
{
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "-v") verbose = true;
        else seed = unsigned(std::stoul(argv[i]));
    const Shape shapes[] = {
        {"hair", 0.5, 0.0009, 0.0012, false, false, 0.0},
        {"thick", 0.5, 0.008, 0.012, false, false, 0.0},
        {"tapered", 0.4, 0.0, 0.004, true, false, 0.0},
        {"bent", 2.5, 0.001, 0.0012, false, false, 0.0},
        {"corners", 1.2, 0.004, 0.004, false, true, 0.0},
        {"beads", 0.3, 0.002, 0.03, false, false, 0.0},
        {"long", 0.5, 1e-5, 2e-5, false, false, 0.0},
        {"stops", 1.5, 0.002, 0.003, false, false, 0.0, true},
        {"off origin", 0.5, 0.002, 0.003, false, false, 10.0},
    };
    for (Shape const& shape : shapes)
        for (CurvesDesc::Basis basis : {CurvesDesc::Basis::Bezier, CurvesDesc::Basis::Bspline, CurvesDesc::Basis::CatmullRom}) {
            for (CurveAcceleration a : {CurveAcceleration::Compact, CurveAcceleration::Balanced, CurveAcceleration::Fast})
                Run(shape, basis, a, false);
            if (basis == CurvesDesc::Basis::Bezier) Run(shape, basis, CurveAcceleration::Balanced, true);
        }
    for (double unit : {0.001, 0.01, 1.0, 100.0}) {
        for (bool into : {false, true}) {
            Leave(shapes[0], unit, into);
            Leave({"off origin", 0.5, 0.0009, 0.0012, false, false, 10.0}, unit, into);
        }
    }
    for (CurvesDesc::Basis basis : {CurvesDesc::Basis::Bezier, CurvesDesc::Basis::Bspline, CurvesDesc::Basis::CatmullRom}) {
        HitData(basis, false);
        HitData(basis, true);
        Padded(basis);
    }
    Interval();
    for (double offset : {0.0, 100.0, 1000.0})
        for (double turn : {0.8, 1.6, 2.6})
            for (double radius : {0.002, 0.01, 0.05}) Corner(offset, turn, radius);
    const size_t balanced = Groups(CurveAcceleration::Balanced);
    check(Groups(CurveAcceleration::Compact) < balanced, "compact curves take less memory");
    check(Groups(CurveAcceleration::Fast) == balanced, "fast curves take the memory of balanced ones on the CPU");
    check(unguarded == 0, std::to_string(unguarded) + " hits outside their box's capsule");
    check(outside == 0, std::to_string(outside) + " hits outside the ray's interval");
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::printf("round cubic curves match the reference\n");
    return failures ? 1 : 0;
}
