// Cubic curve segments (cubic_curves.h).
#include "scene/cubic_curves.h"

#include "integrator/cpp/hlsl_math.h"

#include <OpenImageIO/simd.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_sort.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace prism::curves {

namespace {

#include "integrator/round_cubic.h"

// A segment that turns more, in degrees, is split.
constexpr double kMostTurn = 90.0;

RoundCubic Segment(CubicCurves const& curves, size_t segment)
{
    RoundCubic c;
    std::memcpy(&c, &curves.controls[4 * size_t(curves.segments[segment])], sizeof c);
    return c;
}

double Distance(std::array<double, 4> const& a, std::array<double, 4> const& b)
{
    return std::hypot(b[0] - a[0], b[1] - a[1], b[2] - a[2]);
}

std::array<double, 4> Mix(std::array<double, 4> const& a, std::array<double, 4> const& b, double t)
{
    std::array<double, 4> out;
    for (size_t i = 0; i < 4; ++i) out[i] = (1.0 - t) * a[i] + t * b[i];
    return out;
}

// The control points' polygon: its length and the angle it turns by, in degrees.
void Polygon(CubicControls const& c, double* length, double* turn)
{
    *length = *turn = 0.0;
    double last[3] = {0, 0, 0}, lastLength = 0.0;
    for (size_t j = 0; j < 3; ++j) {
        const double leg[3] = {c[j + 1][0] - c[j][0], c[j + 1][1] - c[j][1], c[j + 1][2] - c[j][2]};
        const double size = Distance(c[j], c[j + 1]);
        if (!(size > 0.0)) continue;
        if (lastLength > 0.0) {
            const double cosine = (leg[0] * last[0] + leg[1] * last[1] + leg[2] * last[2]) / (size * lastLength);
            *turn += std::acos(std::clamp(cosine, -1.0, 1.0)) * (180.0 / 3.14159265358979323846);
        }
        std::copy(leg, leg + 3, last);
        *length += lastLength = size;
    }
}

// How far the curve's spheres in box `part` of `parts` reach from the chord
// between the box's ends.
float ChordReach(float const* c, uint32_t part, uint32_t parts)
{
    // A cubic's second derivative is largest at an end; an arc leaves its chord
    // by at most h^2 / 8 of it.
    double axis = 0.0, radius = 0.0, size = 0.0, widest = 0.0;
    for (const double u : {double(part) / parts, double(part + 1) / parts}) {
        double square = 0.0;
        for (int i = 0; i < 4; ++i) {
            const double w = 6 * ((1 - u) * (double(c[8 + i]) - 2.0 * c[4 + i] + c[i]) +
                                  u * (double(c[12 + i]) - 2.0 * c[8 + i] + c[4 + i]));
            const double p = std::abs((1 - u) * (1 - u) * (1 - u) * c[i] + 3 * u * (1 - u) * (1 - u) * c[4 + i] +
                                      3 * u * u * (1 - u) * c[8 + i] + u * u * u * c[12 + i]);
            if (i < 3) square += w * w;
            else radius = std::max(radius, std::abs(w));
            (i < 3 ? size : widest) = std::max(i < 3 ? size : widest, p);
        }
        axis = std::max(axis, std::sqrt(square));
    }
    // Padded as the bounds are.
    return float(1.0001 * widest + (axis + radius) / (8.0 * parts * parts) + 1e-6 * size);
}

// The boxes of a group whose capsule the ray meets, a bit each: roundCubicNear
// for four.
unsigned Near(CubicGroups::Group const& g, RTCRay const& ray)
{
    using OIIO::simd::vfloat4;
    const float dd = ray.dir_x * ray.dir_x + ray.dir_y * ray.dir_y + ray.dir_z * ray.dir_z;
    if (!(dd > 0.0f)) return 0u;
    const vfloat4 dx(ray.dir_x), dy(ray.dir_y), dz(ray.dir_z), scale(1.0f / dd), length(std::sqrt(dd));
    const vfloat4 bx(g.begin[0]), by(g.begin[1]), bz(g.begin[2]);
    const vfloat4 sx = bx - vfloat4(ray.org_x), sy = by - vfloat4(ray.org_y), sz = bz - vfloat4(ray.org_z);
    const vfloat4 cx = vfloat4(g.end[0]) - bx, cy = vfloat4(g.end[1]) - by, cz = vfloat4(g.end[2]) - bz;
    const vfloat4 t0 = (sx * dx + sy * dy + sz * dz) * scale, t1 = (cx * dx + cy * dy + cz * dz) * scale;
    const vfloat4 px = sx - t0 * dx, py = sy - t0 * dy, pz = sz - t0 * dz;
    const vfloat4 qx = cx - t1 * dx, qy = cy - t1 * dy, qz = cz - t1 * dz;
    const vfloat4 qq = max(qx * qx + qy * qy + qz * qz, vfloat4(1.0e-38f));
    const vfloat4 s = min(max(-(px * qx + py * qy + pz * qz) / qq, vfloat4(0.0f)), vfloat4(1.0f));
    const vfloat4 mx = px + s * qx, my = py + s * qy, mz = pz + s * qz;
    const vfloat4 reach = vfloat4(g.reach) + vfloat4(1.0e-6f) * length * abs(t0);
    return unsigned(((mx * mx + my * my + mz * mz < reach * reach) &
                     ((max(t0, t0 + t1) - vfloat4(ray.tnear)) * length > -reach) &
                     ((min(t0, t0 + t1) - vfloat4(ray.tfar)) * length < reach))
                        .bitmask());
}

// Whether `ray` meets part `part` of `parts` of segment `s`: ends it there and
// fills `hit`.
bool FindHit(CubicCurves const& curves, uint32_t s, uint32_t part, uint32_t parts, RTCRay& ray, RTCHit& hit)
{
    const float3 origin(ray.org_x, ray.org_y, ray.org_z), direction(ray.dir_x, ray.dir_y, ray.dir_z);
    float const* c = &curves.controls[4 * size_t(curves.segments[s])];
    uint ends = 0;
    float3 before(0.0f), after(0.0f);
    if (curves.joinedBefore(s)) {
        ends |= kRoundCubicBefore;
        before = float3(c[0] - c[-4], c[1] - c[-3], c[2] - c[-2]);
    }
    if (curves.joinedAfter(s)) {
        ends |= kRoundCubicAfter;
        after = float3(c[16] - c[12], c[17] - c[13], c[18] - c[14]);
    }
    const RoundCubicHit found = roundCubicIntersect(
        origin, direction, Segment(curves, s), float(part) / float(parts), float(part + 1) / float(parts), ends, before,
        after, ray.tnear, ray.tfar, false);
    if (found.t < 0.0f) return false;
    const float at = found.u * float(curves.halves);
    const uint32_t half = std::min(uint32_t(at), curves.halves - 1);
    ray.tfar = found.t;
    hit.Ng_x = found.ng.x;
    hit.Ng_y = found.ng.y;
    hit.Ng_z = found.ng.z;
    hit.u = at - float(half);
    hit.v = 0.0f;
    hit.primID = s * curves.halves + half;
    return true;
}

// Every hit of `ray` in the group args.primID, until `found` returns true.
template <class Arguments, class Found>
void ForEachHit(Arguments const& args, RTCRay& ray, RTCHit& hit, Found const& found)
{
    auto const& groups = *static_cast<CubicGroups const*>(args.geometryUserPtr);
    CubicGroups::Group const& group = groups.groups[args.primID];
    // Most boxes a ray enters hold the curve elsewhere.
    for (unsigned near = Near(group, ray); near != 0u; near &= near - 1u) {
        const uint32_t box = group.box[std::countr_zero(near)];
        if (!FindHit(*groups.curves, box / groups.boxes, box % groups.boxes, groups.boxes, ray, hit)) continue;
        hit.geomID = args.geomID;
        hit.instID[0] = args.context->instID[0];
        if (found()) return;
    }
}

void Bounds(RTCBoundsFunctionArguments const* args)
{
    auto const& groups = *static_cast<CubicGroups const*>(args->geometryUserPtr);
    std::array<float, 6> all{INFINITY, INFINITY, INFINITY, -INFINITY, -INFINITY, -INFINITY};
    for (const uint32_t box : groups.groups[args->primID].box) {
        CubicCurves const& c = *groups.curves;
        const std::array<float, 6> b =
            CubicBounds(&c.controls[4 * size_t(c.segments[box / groups.boxes])], box % groups.boxes, groups.boxes);
        for (size_t i = 0; i < 3; ++i) {
            all[i] = std::min(all[i], b[i]);
            all[3 + i] = std::max(all[3 + i], b[3 + i]);
        }
    }
    *args->bounds_o = {all[0], all[1], all[2], 0.0f, all[3], all[4], all[5], 0.0f};
}

void Intersected(RTCIntersectFunctionNArguments const* args)
{
    if (args->valid[0] == 0) return;
    auto* rayhit = reinterpret_cast<RTCRayHit*>(args->rayhit);
    ForEachHit(*args, rayhit->ray, rayhit->hit, [] { return false; });
}

void Occluded(RTCOccludedFunctionNArguments const* args)
{
    OccludedByCubic(args, nullptr);
}

// The lower 21 bits, two apart.
uint64_t Spread(uint64_t v)
{
    v &= 0x1fffff;
    v = (v | v << 32) & 0x1f00000000ffffull;
    v = (v | v << 16) & 0x1f0000ff0000ffull;
    v = (v | v << 8) & 0x100f00f00f00f00full;
    v = (v | v << 4) & 0x10c30c30c30c30c3ull;
    return (v | v << 2) & 0x1249249249249249ull;
}

} // namespace

void OccludedByCubic(RTCOccludedFunctionNArguments const* args, RTCFilterFunctionN filter)
{
    if (args->valid[0] == 0) return;
    auto* ray = reinterpret_cast<RTCRay*>(args->ray);
    const float end = ray->tfar;
    RTCHit hit{};
    ForEachHit(*args, *ray, hit, [&] {
        int valid = -1;
        const RTCFilterFunctionNArguments found{&valid, args->geometryUserPtr, args->context,
                                                reinterpret_cast<RTCRayN*>(ray), reinterpret_cast<RTCHitN*>(&hit), 1};
        if (filter) filter(&found);
        ray->tfar = valid ? -INFINITY : end;
        return valid != 0;
    });
}

void IntersectedByCubic(RTCIntersectFunctionNArguments const* args, RTCFilterFunctionN filter)
{
    if (args->valid[0] == 0) return;
    auto* rayhit = reinterpret_cast<RTCRayHit*>(args->rayhit);
    RTCRayHit closest = *rayhit;
    ForEachHit(*args, rayhit->ray, rayhit->hit, [&] {
        int valid = -1;
        const RTCFilterFunctionNArguments found{&valid, args->geometryUserPtr, args->context,
                                                reinterpret_cast<RTCRayN*>(&rayhit->ray),
                                                reinterpret_cast<RTCHitN*>(&rayhit->hit), 1};
        filter(&found);
        if (valid) closest = *rayhit;
        else *rayhit = closest;
        return false;
    });
}

CubicControls ToBezier(CurvesDesc::Basis basis, CubicControls const& p)
{
    CubicControls out = p;
    for (size_t i = 0; i < 4; ++i) {
        if (basis == CurvesDesc::Basis::Bspline) {
            out[0][i] = (p[0][i] + 4 * p[1][i] + p[2][i]) / 6;
            out[1][i] = (2 * p[1][i] + p[2][i]) / 3;
            out[2][i] = (p[1][i] + 2 * p[2][i]) / 3;
            out[3][i] = (p[1][i] + 4 * p[2][i] + p[3][i]) / 6;
        } else if (basis == CurvesDesc::Basis::CatmullRom) {
            out[0][i] = p[1][i];
            out[1][i] = p[1][i] + (p[2][i] - p[0][i]) / 6;
            out[2][i] = p[2][i] - (p[3][i] - p[1][i]) / 6;
            out[3][i] = p[2][i];
        }
    }
    return out;
}

CubicControls CubicPart(CubicControls const& c, uint32_t part, uint32_t parts)
{
    if (parts == 1) return c;
    // The polar form at each mix of the part's ends.
    const double ends[2] = {double(part) / parts, double(part + 1) / parts};
    CubicControls out;
    for (size_t j = 0; j < 4; ++j) {
        const double a = ends[j > 2], b = ends[j > 1], d = ends[j > 0];
        const auto p01 = Mix(c[0], c[1], a), p12 = Mix(c[1], c[2], a), p23 = Mix(c[2], c[3], a);
        out[j] = Mix(Mix(p01, p12, b), Mix(p12, p23, b), d);
    }
    return out;
}

uint32_t CubicParts(CubicControls const& c)
{
    // A cusp keeps its turn.
    constexpr uint32_t kMost = 4;
    for (uint32_t parts = 1; parts < kMost; ++parts) {
        bool within = true;
        for (uint32_t k = 0; k < parts && within; ++k) {
            double length, turn;
            Polygon(CubicPart(c, k, parts), &length, &turn);
            within = turn <= kMostTurn;
        }
        if (within) return parts;
    }
    return kMost;
}

bool HasLength(CubicControls const& c)
{
    for (size_t j = 1; j < 4; ++j)
        for (size_t i = 0; i < 3; ++i)
            if (float(c[j][i]) != float(c[0][i])) return true;
    return false;
}

std::array<double, 4> CubicPoint(CubicControls const& c, double u)
{
    return Mix(Mix(Mix(c[0], c[1], u), Mix(c[1], c[2], u), u), Mix(Mix(c[1], c[2], u), Mix(c[2], c[3], u), u), u);
}

std::array<double, 4> CubicDerivative(CubicControls const& c, double u)
{
    const auto a = Mix(Mix(c[0], c[1], u), Mix(c[1], c[2], u), u), b = Mix(Mix(c[1], c[2], u), Mix(c[2], c[3], u), u);
    return {3 * (b[0] - a[0]), 3 * (b[1] - a[1]), 3 * (b[2] - a[2]), 3 * (b[3] - a[3])};
}

std::array<float, 4> CubicCurves::point(size_t segment, float u) const
{
    const float4 p = roundCubicPoint(Segment(*this, segment), u);
    return {p.x, p.y, p.z, std::max(0.0f, p.w)};
}

std::array<float, 4> CubicCurves::derivative(size_t segment, float u) const
{
    const float4 p = roundCubicDerivative(Segment(*this, segment), u);
    return {p.x, p.y, p.z, p.w};
}

std::array<float, 6> CubicBounds(float const* c, uint32_t part, uint32_t parts)
{
    const double begin = double(part) / parts, end = double(part + 1) / parts;
    const double widest = std::max({std::abs(c[3]), std::abs(c[7]), std::abs(c[11]), std::abs(c[15])});
    std::array<float, 6> out;
    for (int axis = 0; axis < 3; ++axis)
        for (int side = 0; side < 2; ++side) {
            // The extremes of position -+ radius, a cubic.
            const double sign = side == 0 ? -1.0 : 1.0;
            double q[4], scale = 0.0;
            for (int j = 0; j < 4; ++j) {
                q[j] = double(c[4 * j + axis]) + sign * std::abs(double(c[4 * j + 3]));
                scale = std::max(scale, std::abs(q[j]));
            }
            const double a1 = 3 * (q[1] - q[0]), a2 = 3 * (q[2] - 2 * q[1] + q[0]), a3 = q[3] - q[0] - 3 * (q[2] - q[1]);
            auto value = [&](double u) { return q[0] + u * (a1 + u * (a2 + u * a3)); };
            double best = sign * std::max(sign * value(begin), sign * value(end));
            auto consider = [&](double u) {
                if (u > begin && u < end) best = sign * std::max(sign * best, sign * value(u));
            };
            const double disc = a2 * a2 - 3 * a3 * a1;
            if (disc >= 0) {
                const double s = -(a2 + (a2 >= 0 ? 1.0 : -1.0) * std::sqrt(disc));
                if (a3 != 0) consider(s / (3 * a3));
                if (s != 0) consider(a1 / s);
            }
            // Padded for the rounding of the intersector's roots.
            out[size_t(axis + 3 * side)] = float(best + sign * (1e-4 * widest + 1e-6 * scale));
        }
    return out;
}

void CubicCurves::add(CubicControls const& segment, bool first)
{
    CubicControls c = segment;
    // Joints and tangents need a direction at each end: a control point on the
    // segment's end moves off it, by a few float steps at least.
    double length, turn, largest = 0.0;
    Polygon(c, &length, &turn);
    for (auto const& p : c) largest = std::max({largest, std::abs(p[0]), std::abs(p[1]), std::abs(p[2])});
    const double least = std::max(1e-4 * length, 4e-7 * largest);
    if (Distance(c[0], c[1]) < least) {
        auto const& to = Distance(c[0], c[2]) < least ? c[3] : c[2];
        const double d = Distance(c[0], to);
        for (size_t i = 0; i < 3 && d > 0.0; ++i) c[1][i] = c[0][i] + (to[i] - c[0][i]) * std::min(1.0, least / d);
    }
    if (Distance(c[3], c[2]) < least) {
        auto const& to = Distance(c[3], c[1]) < least ? c[0] : c[1];
        const double d = Distance(c[3], to);
        for (size_t i = 0; i < 3 && d > 0.0; ++i) c[2][i] = c[3][i] + (to[i] - c[3][i]) * std::min(1.0, least / d);
    }
    if (first)
        for (double v : c[0]) controls.push_back(float(v));
    segments.push_back(uint32_t(controls.size() / 4 - 1));
    for (size_t j = 1; j < 4; ++j)
        for (double v : c[j]) controls.push_back(float(v));
}

float CubicCurves::reach(size_t segment, uint32_t part, uint32_t parts) const
{
    return ChordReach(&controls[4 * size_t(segments[segment])], part, parts);
}

void CubicCurves::guards(float* out) const
{
    tbb::parallel_for(size_t(0), segments.size(), [&](size_t s) {
        float* g = out + 4 * guard(s);
        auto write = [&](uint32_t i, float radius) {
            const std::array<float, 4> p = point(s, float(i) / float(boxes));
            std::copy(p.begin(), p.begin() + 3, g + 4 * i);
            g[4 * i + 3] = radius;
        };
        // A guard serves the boxes at both its sides.
        float before = joinedBefore(s) ? reach(s - 1, boxes - 1, boxes) : 0.0f;
        for (uint32_t i = 0; i < boxes; ++i) {
            const float own = reach(s, i, boxes);
            write(i, std::max(before, own));
            before = own;
        }
        if (!joinedAfter(s)) write(boxes, before);
    });
}

CubicGroups::CubicGroups(std::shared_ptr<CubicCurves const> source)
    : curves(std::move(source)), boxes(std::min(curves->boxes, kMostBoxes))
{
    CubicCurves const& c = *curves;
    const size_t count = c.segments.size() * boxes;
    if (count == 0) return;
    float low[3] = {INFINITY, INFINITY, INFINITY}, high[3] = {-INFINITY, -INFINITY, -INFINITY};
    for (size_t i = 0; i < c.controls.size(); ++i)
        if (i % 4 < 3) {
            low[i % 4] = std::min(low[i % 4], c.controls[i]);
            high[i % 4] = std::max(high[i % 4], c.controls[i]);
        }
    const float size = std::max({high[0] - low[0], high[1] - low[1], high[2] - low[2], 1.0e-30f});
    // The boxes along a Morton curve.
    std::vector<std::pair<uint64_t, uint32_t>> order(count);
    tbb::parallel_for(size_t(0), count, [&](size_t box) {
        const std::array<float, 4> p = c.point(box / boxes, (float(box % boxes) + 0.5f) / float(boxes));
        uint64_t key = 0;
        for (size_t i = 0; i < 3; ++i)
            key |= Spread(uint64_t(std::clamp((p[i] - low[i]) / size, 0.0f, 1.0f) * float(0x1fffff))) << i;
        order[box] = {key, uint32_t(box)};
    });
    tbb::parallel_sort(order.begin(), order.end());
    groups.resize(count / 4);
    tbb::parallel_for(size_t(0), groups.size(), [&](size_t g) {
        Group& group = groups[g];
        for (size_t k = 0; k < 4; ++k) {
            const uint32_t box = order[4 * g + k].second;
            const std::array<float, 4> begin = c.point(box / boxes, float(box % boxes) / float(boxes));
            const std::array<float, 4> end = c.point(box / boxes, float(box % boxes + 1) / float(boxes));
            for (size_t i = 0; i < 3; ++i) {
                group.begin[i][k] = begin[i];
                group.end[i][k] = end[i];
            }
            group.reach[k] = c.reach(box / boxes, box % boxes, boxes);
            group.box[k] = box;
        }
    });
}

RTCGeometry CubicGroups::embreeGeometry(RTCDevice device) const
{
    RTCGeometry geometry = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_USER);
    rtcSetGeometryUserPrimitiveCount(geometry, unsigned(groups.size()));
    rtcSetGeometryUserData(geometry, const_cast<CubicGroups*>(this));
    rtcSetGeometryBoundsFunction(geometry, Bounds, nullptr);
    rtcSetGeometryIntersectFunction(geometry, Intersected);
    rtcSetGeometryOccludedFunction(geometry, Occluded);
    return geometry;
}

} // namespace prism::curves
