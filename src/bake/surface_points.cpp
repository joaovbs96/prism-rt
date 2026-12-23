// Surface points of UV layouts (surface_points.h).

#include "surface_points.h"

#include "scene/geometry.h"
#include "material/builtin_materials.h"
#include "scene/scene_manager.h"

#include <prism/types.h>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>

namespace prism::bake {
namespace {

[[noreturn]] void Invalid(std::string const& message) { throw Error(ErrorCode::InvalidArgument, message); }

// a + b as the rounded sum and its exact error.
inline void TwoSum(double a, double b, double& sum, double& error)
{
    sum = a + b;
    const double bv = sum - a;
    const double av = sum - bv;
    error = (a - av) + (b - bv);
}

// The sign of a + b + c + d, exactly (Shewchuk's expansion growth: the
// components stay nonoverlapping in increasing magnitude, so the sign is the
// largest nonzero one's).
int ExactSign(double a, double b, double c, double d)
{
    double h[4];
    int n = 0;
    for (double x : {a, b, c, d}) {
        double q = x;
        for (int i = 0; i < n; ++i) TwoSum(q, h[i], q, h[i]);
        h[n++] = q;
    }
    for (int i = n - 1; i >= 0; --i)
        if (h[i] != 0.0) return h[i] > 0.0 ? 1 : -1;
    return 0;
}

// The edge a -> b owns the centres on it (the top-left rule on
// counter-clockwise triangles, v up): a left edge runs down in v, a top edge
// runs towards -u. Of an edge and its reverse exactly one owns.
inline bool OwnsEdge(double ax, double ay, double bx, double by)
{
    const double du = bx - ax, dv = by - ay;
    return dv < 0.0 || (dv == 0.0 && du < 0.0);
}

} // namespace

int Orientation(double ax, double ay, double bx, double by, double px, double py)
{
    // The differences of float coordinates are exact in double (exponents
    // within 29 of each other: any uv layout); the products and their
    // difference are not, so a filter decides and an exact sum settles the
    // close cases.
    const double d1 = bx - ax, d2 = py - ay, d3 = by - ay, d4 = px - ax;
    const double p1 = d1 * d2, p2 = d3 * d4;
    const double det = p1 - p2;
    const double bound = 4.5e-16 * (std::abs(p1) + std::abs(p2));
    if (det > bound) return 1;
    if (det < -bound) return -1;
    const double e1 = std::fma(d1, d2, -p1), e2 = std::fma(d3, d4, -p2);
    return ExactSign(p1, -p2, e1, -e2);
}

// ── UvPlane

UvPlane::UvPlane(Material* material, Float2 uvMin, Float2 uvMax, unsigned width, unsigned height)
    : m_material(material), m_min(uvMin), m_max(uvMax), m_width(width), m_height(height)
{
}

PointStats UvPlane::resolve(Window const& window, std::span<SurfacePoint> points) const
{
    tbb::parallel_for(0u, window.height, [&](unsigned row) {
        const unsigned y = window.y + row;
        const float v = TexelCentre(m_min.v(), m_max.v(), m_height - 1 - y, m_height);
        for (unsigned column = 0; column < window.width; ++column) {
            SurfacePoint& point = points[size_t(row) * window.width + column];
            point = {};
            point.placement = kPlanePlacement;
            point.u = TexelCentre(m_min.u(), m_max.u(), window.x + column, m_width);
            point.v = v;
        }
    });
    PointStats stats;
    stats.covered = uint64_t(window.width) * window.height;
    return stats;
}

bool UvPlane::surface(SurfacePoint const& point, Surface& out) const
{
    if (point.placement != kPlanePlacement) return false;
    RTCRayHit query{};
    query.hit.geomID = RTC_INVALID_GEOMETRY_ID;
    query.hit.primID = RTC_INVALID_GEOMETRY_ID;
    for (auto& id : query.hit.instID) id = RTC_INVALID_GEOMETRY_ID;
    RayHit hit(query);
    hit.p = Float3(point.u, point.v, 0.0f);
    hit.d = Float3(0.0f, 0.0f, -1.0f);
    hit.o = hit.p - hit.d;
    hit.t = 1.0f;
    hit.n = hit.n_g = hit.n_s = Float3(0.0f, 0.0f, 1.0f);
    hit.tangent = Float3(1.0f, 0.0f, 0.0f);
    hit.bitangent_sign = 1.0f;
    hit.front_face = true;
    hit.u = point.u;
    hit.v = point.v;
    // Not a placement of the scene, but a surface (geometric AOVs read
    // geomid only to tell a hit from a miss).
    hit.geomid = kPlanePlacement;
    hit.primid = 0;
    out.hit = hit;
    out.material = m_material;
    out.primId = out.instanceId = -1;
    out.elementId = 0;
    return true;
}

// ── MeshUvLayout

MeshUvLayout::MeshUvLayout(SceneManager& manager, int placement, PlacementIds ids, std::string const& uvSet,
                           Float2 uvMin, Float2 uvMax, unsigned width, unsigned height)
    : m_manager(manager), m_placement(placement), m_ids(std::move(ids)), m_min(uvMin), m_max(uvMax),
      m_width(width), m_height(height)
{
    Geometry* geometry = manager.placedGeometry(placement);
    m_mesh = geometry && geometry->type == RTC_GEOMETRY_TYPE_TRIANGLE ? dynamic_cast<Mesh const*>(geometry) : nullptr;
    if (!m_mesh || m_mesh->indices.size() < 3)
        Invalid("the UV layout's instance has no triangle mesh (spheres have no UV layout)");
    if (uvSet.empty()) {
        if (m_mesh->texcoords.size() != m_mesh->vertices.size()) Invalid("the UV layout's mesh has no uvs");
    } else {
        m_primaryUvs = false;
        bool foundSet = false;
        for (auto const& primvar : m_mesh->primvars)
            if (primvar.name == uvSet) {
                if (primvar.components < 2)
                    Invalid("the UV set '" + uvSet + "' has fewer than two components");
                m_uvOffset = primvar.offset;
                foundSet = true;
                break;
            }
        if (!foundSet) Invalid("the UV layout's mesh has no primvar '" + uvSet + "'");
    }
    m_instanced = manager.instanced(placement);
    if (m_instanced)
        if (RTCGeometry embree = rtcGetGeometry(manager.scene, unsigned(placement)))
            rtcGetGeometryTransform(embree, 0.0f, RTC_FORMAT_FLOAT3X4_ROW_MAJOR, m_transform);
}

Float2 MeshUvLayout::uvOf(unsigned vertex) const
{
    if (m_primaryUvs) return m_mesh->texcoords[vertex];
    float const* values = &m_mesh->primvarValues[size_t(vertex) * size_t(m_mesh->primvarStride) + size_t(m_uvOffset)];
    return Float2(values[0], values[1]);
}

PointStats MeshUvLayout::resolve(Window const& window, std::span<SurfacePoint> points) const
{
    constexpr uint32_t kNone = std::numeric_limits<uint32_t>::max();
    // While rasterising, `placement` counts the triangles covering a centre
    // and `triangle` holds the lowest of them.
    for (SurfacePoint& point : points) {
        point = {};
        point.placement = 0;
        point.triangle = kNone;
    }
    // The texel centres of the window's columns and rows.
    std::vector<float> us(window.width), vs(window.height);
    for (unsigned c = 0; c < window.width; ++c) us[c] = TexelCentre(m_min.u(), m_max.u(), window.x + c, m_width);
    for (unsigned r = 0; r < window.height; ++r)
        vs[r] = TexelCentre(m_min.v(), m_max.v(), m_height - 1 - (window.y + r), m_height);
    const double uLo = m_min.u(), uSpan = double(m_max.u()) - m_min.u();
    const double vLo = m_min.v(), vSpan = double(m_max.v()) - m_min.v();

    Mesh const& mesh = *m_mesh;
    const size_t triangles = mesh.indices.size() / 3;
    auto rasterise = [&](size_t t) {
        const unsigned* index = &mesh.indices[3 * t];
        // Triangles with no area in space are never hit: not in the layout.
        const Float3 e1 = mesh.vertices[index[1]] - mesh.vertices[index[0]];
        const Float3 e2 = mesh.vertices[index[2]] - mesh.vertices[index[0]];
        if (cross(e1, e2).is_zero()) return;
        Float2 uv[3] = {uvOf(index[0]), uvOf(index[1]), uvOf(index[2])};
        double x[3], y[3];
        for (int k = 0; k < 3; ++k) x[k] = uv[k].u(), y[k] = uv[k].v();
        const int orientation = Orientation(x[0], y[0], x[1], y[1], x[2], y[2]);
        if (orientation == 0) return;  // no area in UV space
        if (orientation < 0) std::swap(x[1], x[2]), std::swap(y[1], y[2]);  // counter-clockwise
        bool owns[3];
        for (int k = 0; k < 3; ++k) owns[k] = OwnsEdge(x[k], y[k], x[(k + 1) % 3], y[(k + 1) % 3]);
        // The window's columns and rows whose centres the triangle's bounds
        // may hold (one texel of margin; the edge tests decide).
        const double u0 = std::min({x[0], x[1], x[2]}), u1 = std::max({x[0], x[1], x[2]});
        const double v0 = std::min({y[0], y[1], y[2]}), v1 = std::max({y[0], y[1], y[2]});
        auto columnOf = [&](double u) { return (u - uLo) / uSpan * m_width - 0.5; };
        auto indexOf = [&](double v) { return (v - vLo) / vSpan * m_height - 0.5; };
        const double cFirst = std::floor(std::min(columnOf(u0), columnOf(u1))) - 1;
        const double cLast = std::ceil(std::max(columnOf(u0), columnOf(u1))) + 1;
        const double jFirst = std::floor(std::min(indexOf(v0), indexOf(v1))) - 1;
        const double jLast = std::ceil(std::max(indexOf(v0), indexOf(v1))) + 1;
        // Grid index j counts from the bottom; row y = height - 1 - j.
        const double yFirst = double(m_height) - 1 - jLast, yLast = double(m_height) - 1 - jFirst;
        const double wx0 = window.x, wx1 = double(window.x) + window.width - 1;
        const double wy0 = window.y, wy1 = double(window.y) + window.height - 1;
        const double cx0 = std::max(cFirst, wx0), cx1 = std::min(cLast, wx1);
        const double ry0 = std::max(yFirst, wy0), ry1 = std::min(yLast, wy1);
        if (!(cx0 <= cx1) || !(ry0 <= ry1)) return;
        const unsigned c0 = unsigned(cx0) - window.x, c1 = unsigned(cx1) - window.x;
        const unsigned r0 = unsigned(ry0) - window.y, r1 = unsigned(ry1) - window.y;
        auto row = [&](unsigned r) {
            const double py = vs[r];
            for (unsigned c = c0; c <= c1; ++c) {
                const double px = us[c];
                bool inside = true;
                for (int k = 0; k < 3 && inside; ++k) {
                    const int side = Orientation(x[k], y[k], x[(k + 1) % 3], y[(k + 1) % 3], px, py);
                    inside = side > 0 || (side == 0 && owns[k]);
                }
                if (!inside) continue;
                SurfacePoint& point = points[size_t(r) * window.width + c];
                std::atomic_ref<int32_t>(point.placement).fetch_add(1, std::memory_order_relaxed);
                std::atomic_ref<uint32_t> winner(point.triangle);
                uint32_t current = winner.load(std::memory_order_relaxed);
                while (uint32_t(t) < current &&
                       !winner.compare_exchange_weak(current, uint32_t(t), std::memory_order_relaxed)) {
                }
            }
        };
        // Large triangles (a quad at 4096 x 4096) split their rows too.
        if (uint64_t(r1 - r0 + 1) * (c1 - c0 + 1) > (uint64_t(1) << 16))
            tbb::parallel_for(r0, r1 + 1, row);
        else
            for (unsigned r = r0; r <= r1; ++r) row(r);
    };
    tbb::parallel_for(tbb::blocked_range<size_t>(0, triangles, 256), [&](tbb::blocked_range<size_t> const& range) {
        for (size_t t = range.begin(); t != range.end(); ++t) rasterise(t);
    });

    // Each covered centre's barycentrics in its winning triangle, solved
    // from its uv in double.
    std::atomic<uint64_t> covered{0}, overlapped{0};
    tbb::parallel_for(0u, window.height, [&](unsigned r) {
        uint64_t rowCovered = 0, rowOverlapped = 0;
        for (unsigned c = 0; c < window.width; ++c) {
            SurfacePoint& point = points[size_t(r) * window.width + c];
            const int32_t count = point.placement;
            point.u = us[c];
            point.v = vs[r];
            if (count == 0) {
                point.placement = kEmptyPoint;
                point.triangle = 0;
                continue;
            }
            ++rowCovered;
            if (count > 1) ++rowOverlapped;
            point.placement = m_placement;
            const unsigned* index = &mesh.indices[3 * size_t(point.triangle)];
            const Float2 a = uvOf(index[0]), b = uvOf(index[1]), d = uvOf(index[2]);
            const double ax = a.u(), ay = a.v(), bx = b.u(), by = b.v(), dx = d.u(), dy = d.v();
            const double px = point.u, py = point.v;
            const double area = (bx - ax) * (dy - ay) - (by - ay) * (dx - ax);
            double b1 = ((px - ax) * (dy - ay) - (py - ay) * (dx - ax)) / area;
            double b2 = ((bx - ax) * (py - ay) - (by - ay) * (px - ax)) / area;
            b1 = std::clamp(b1, 0.0, 1.0);
            b2 = std::clamp(b2, 0.0, 1.0 - b1);
            point.b1 = float(b1);
            point.b2 = float(b2);
        }
        covered.fetch_add(rowCovered, std::memory_order_relaxed);
        overlapped.fetch_add(rowOverlapped, std::memory_order_relaxed);
    });
    return {covered.load(), overlapped.load()};
}

bool MeshUvLayout::surface(SurfacePoint const& point, Surface& out) const
{
    if (point.placement != m_placement) return false;
    Mesh const& mesh = *m_mesh;
    const unsigned* index = &mesh.indices[3 * size_t(point.triangle)];
    const Float3 a = mesh.vertices[index[0]], b = mesh.vertices[index[1]], c = mesh.vertices[index[2]];
    // The geometric normal Embree reports (object space), and the front's
    // in world space as prepareHit turns it.
    const Float3 objectNormal = cross(b - a, c - a);
    Float3 front = objectNormal;
    if (auto const* placed = m_manager.placementTransform(m_placement)) {
        auto const& m = placed->normal;
        front = Float3(front.x() * m[0] + front.y() * m[3] + front.z() * m[6],
                       front.x() * m[1] + front.y() * m[4] + front.z() * m[7],
                       front.x() * m[2] + front.y() * m[5] + front.z() * m[8]);
    }
    const Float3 view = front.normalize();
    // The position, interpolated and transformed in double, rounded once.
    const double w0 = 1.0 - double(point.b1) - double(point.b2), w1 = point.b1, w2 = point.b2;
    double local[3];
    for (int k = 0; k < 3; ++k) local[k] = w0 * a[k] + w1 * b[k] + w2 * c[k];
    double world[3] = {local[0], local[1], local[2]};
    if (m_instanced)
        for (int r = 0; r < 3; ++r)
            world[r] = double(m_transform[4 * r]) * local[0] + double(m_transform[4 * r + 1]) * local[1] +
                       double(m_transform[4 * r + 2]) * local[2] + double(m_transform[4 * r + 3]);
    const Float3 p{float(world[0]), float(world[1]), float(world[2])};

    // A ray from one unit in front of the point (EmitterHit's construction).
    RTCRayHit query{};
    const Float3 origin = p + view;
    query.ray.org_x = origin.x();
    query.ray.org_y = origin.y();
    query.ray.org_z = origin.z();
    query.ray.dir_x = -view.x();
    query.ray.dir_y = -view.y();
    query.ray.dir_z = -view.z();
    query.ray.tnear = 0.0f;
    query.ray.tfar = 1.0f;
    query.ray.mask = unsigned(-1);
    query.hit.Ng_x = objectNormal.x();
    query.hit.Ng_y = objectNormal.y();
    query.hit.Ng_z = objectNormal.z();
    query.hit.u = point.b1;
    query.hit.v = point.b2;
    query.hit.primID = point.triangle;
    for (auto& id : query.hit.instID) id = RTC_INVALID_GEOMETRY_ID;
    if (m_instanced) {
        query.hit.geomID = 0u;
        query.hit.instID[0] = unsigned(m_placement);
    } else {
        query.hit.geomID = unsigned(m_placement);
    }
    prism::PathRay ray;
    ray.ray = query.ray;
    out.hit = m_manager.prepareHit(query, ray);
    out.hit.p = p;
    out.hit.o = origin;
    // The texel centre is the texture coordinate when the layout is in the
    // mesh's uvs; a primvar set keeps the uvs interpolated at the point.
    if (m_primaryUvs) {
        out.hit.u = point.u;
        out.hit.v = point.v;
    }
    out.material = m_manager.getMaterial(out.hit);
    out.primId = m_ids.primId;
    out.instanceId = m_ids.instanceId;
    if (m_ids.triangleList && m_ids.coarseFaces.size() == 0) out.elementId = int32_t(point.triangle);
    else out.elementId = point.triangle < m_ids.coarseFaces.size() ? int32_t(m_ids.coarseFaces[point.triangle]) : -1;
    return true;
}

} // namespace prism::bake
