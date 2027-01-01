#include "texture_plan.h"

#include "camera/camera_rays.h"
#include "device/gpu/texture_budget.h"

#include <tbb/blocked_range.h>
#include <tbb/enumerable_thread_specific.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <queue>
#include <tuple>

namespace prism::device::gpu {

namespace {

// Rounding of the renderer's single-precision footprints: a level is taken as
// needed when a footprint this much narrower would need it.
constexpr float kFootprintRounding = 0.98f;

// Importance is counted in parts of a pixel: each primitive counts for at least one,
// and a mesh may show thousands of them in a pixel.
constexpr double kImportanceUnit = 4096.0;
constexpr double kOutsidePicture = 1.0 / 16.0;

constexpr uint32_t kNoSlot = ~0u;
// Coordinates this close to a tile's edge do not count as inside the next one.
constexpr float kTileEdge = 1e-4f;

// Images of one size that a material reads through one map ask for the same
// level: they share a slot. A UDIM set has a slot per tile.
struct Lookup {
    std::array<float, 6> map{};
    uint32_t width = 0, height = 0;
    bool tiled = false;
    int firstU = 0, firstV = 0, countU = 1, countV = 1;
    std::vector<uint32_t> slots; // countU x countV
};

struct Slots {
    std::vector<std::vector<Lookup>> materials;
    std::vector<std::vector<uint32_t>> images; // per slot
    std::vector<uint32_t> sides;               // per slot: the smaller side of its images
};

Slots MakeSlots(TexturePlanInput const& input)
{
    Slots result;
    result.materials.resize(input.materials.size());
    for (size_t m = 0; m < input.materials.size(); ++m) {
        using Key = std::tuple<std::array<float, 6>, uint32_t, uint32_t, bool>;
        std::map<Key, std::vector<PlanLookup const*>> groups;
        for (PlanLookup const& lookup : input.materials[m].lookups) {
            if (lookup.image >= input.images.size() || input.images[lookup.image].whole ||
                input.images[lookup.image].keepResolution) continue;
            StreamedImage const& image = input.images[lookup.image].image;
            groups[{lookup.map, image.width, image.height, lookup.tiled}].push_back(&lookup);
        }
        for (auto const& [key, members] : groups) {
            Lookup lookup;
            std::tie(lookup.map, lookup.width, lookup.height, lookup.tiled) = key;
            if (lookup.tiled) {
                int lastU = members.front()->tileU, lastV = members.front()->tileV;
                lookup.firstU = lastU;
                lookup.firstV = lastV;
                for (PlanLookup const* member : members) {
                    lookup.firstU = std::min(lookup.firstU, member->tileU);
                    lookup.firstV = std::min(lookup.firstV, member->tileV);
                    lastU = std::max(lastU, member->tileU);
                    lastV = std::max(lastV, member->tileV);
                }
                lookup.countU = lastU - lookup.firstU + 1;
                lookup.countV = lastV - lookup.firstV + 1;
            }
            lookup.slots.assign(size_t(lookup.countU) * size_t(lookup.countV), kNoSlot);
            for (PlanLookup const* member : members) {
                const size_t cell = lookup.tiled ? size_t(member->tileV - lookup.firstV) * size_t(lookup.countU) +
                        size_t(member->tileU - lookup.firstU) : 0;
                if (lookup.slots[cell] == kNoSlot) {
                    lookup.slots[cell] = uint32_t(result.images.size());
                    result.images.emplace_back();
                    result.sides.push_back(std::min(lookup.width, lookup.height));
                }
                result.images[lookup.slots[cell]].push_back(member->image);
            }
            result.materials[m].push_back(std::move(lookup));
        }
    }
    return result;
}

// A slot's or an image's solid angle by the level its footprints need.
struct Need {
    static constexpr uint32_t kLevels = ImageNeed::kLevels;
    uint64_t importance[kLevels] = {};
};

Float3 TransformPoint(std::array<float, 12> const& m, Float3 const& p)
{
    return Float3(m[0] * p.x() + m[1] * p.y() + m[2] * p.z() + m[3], m[4] * p.x() + m[5] * p.y() + m[6] * p.z() + m[7],
                  m[8] * p.x() + m[9] * p.y() + m[10] * p.z() + m[11]);
}

// The distance from p to the triangle a, b, c.
float TriangleDistance(Float3 const& p, Float3 const& a, Float3 const& b, Float3 const& c)
{
    const Float3 ab = b - a, ac = c - a, ap = p - a;
    const float d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) return ap.length();
    const Float3 bp = p - b;
    const float d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0.0f && d4 <= d3) return bp.length();
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) return (ap - ab * (d1 / (d1 - d3))).length();
    const Float3 cp = p - c;
    const float d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0.0f && d5 <= d6) return cp.length();
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) return (ap - ac * (d2 / (d2 - d6))).length();
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && d4 - d3 >= 0.0f && d5 - d6 >= 0.0f)
        return (bp - (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)))).length();
    const float sum = va + vb + vc;
    if (!(sum > 0.0f)) return std::min({ap.length(), bp.length(), cp.length()});
    return (ap - ab * (vb / sum) - ac * (vc / sum)).length();
}

// The density of coordinates that do not change over a surface, as on models whose
// faces each show one colour of a palette: the lookups read one point of the image,
// from its finest level at any distance.
constexpr float kConstantDensity = 1e-12f;

// TexelDensity of a lookup, from the steps of its coordinates.
float LookupDensity(Lookup const& lookup, bool reference, std::array<double, 3> const& gram,
                    std::array<double, 2> const& st1, std::array<double, 2> const& st2)
{
    const double w = reference ? std::min(lookup.width, lookup.height) : lookup.width;
    const double h = reference ? w : lookup.height;
    const float density = TexelDensity(gram, {st1[0] * w, st1[1] * h}, {st2[0] * w, st2[1] * h},
                                       reference ? TexelRule::Reference : TexelRule::Sampler);
    return density > kConstantDensity ? density : kConstantDensity;
}

// Calls found(slot, density) for each slot a triangle reads. `gram`: of its edges
// from the first corner.
template <class Found>
void ForEachSlot(std::vector<Lookup> const& lookups, bool reference, std::array<double, 3> const& gram,
                 std::array<Float2, 3> const& uv, Found&& found)
{
    for (Lookup const& lookup : lookups) {
        float s[3], t[3];
        for (size_t k = 0; k < 3; ++k) {
            s[k] = lookup.map[0] * uv[k].u() + lookup.map[1] * uv[k].v() + lookup.map[2];
            t[k] = lookup.map[3] * uv[k].u() + lookup.map[4] * uv[k].v() + lookup.map[5];
        }
        const float density = LookupDensity(lookup, reference, gram, {s[1] - s[0], t[1] - t[0]}, {s[2] - s[0], t[2] - t[0]});
        if (!lookup.tiled) {
            found(lookup.slots[0], density);
            continue;
        }
        const auto range = [](float const* x, int first, int count) {
            const float low = std::min({x[0], x[1], x[2]}) + kTileEdge;
            const float high = std::max({x[0], x[1], x[2]}) - kTileEdge;
            const float limit = float(first + count);
            const int from = int(std::floor(std::clamp(low, float(first), limit)));
            const int to = int(std::floor(std::clamp(std::max(low, high), float(first) - 1.0f, limit - 0.5f)));
            return std::pair{from - first, to - first};
        };
        const auto [u0, u1] = range(s, lookup.firstU, lookup.countU);
        const auto [v0, v1] = range(t, lookup.firstV, lookup.countV);
        for (int v = v0; v <= v1 && v < lookup.countV; ++v)
            for (int u = u0; u <= u1 && u < lookup.countU; ++u)
                if (const uint32_t slot = lookup.slots[size_t(v) * size_t(lookup.countU) + size_t(u)]; slot != kNoSlot)
                    found(slot, density);
    }
}

struct Triangle {
    Float3 a, b, c;
    std::array<double, 3> gram{};
    double area = 0.0;
    std::array<Float2, 3> uv{Float2(0, 0), Float2(0, 0), Float2(0, 0)};
};

// Without texture coordinates all are 0. False for a triangle that no ray hits.
template <class Place>
bool GetTriangle(PlanGeometry const& geometry, size_t primitive, Place&& place, Triangle& result)
{
    unsigned const* index = geometry.indices + 3 * primitive;
    if (index[0] >= geometry.vertices || index[1] >= geometry.vertices ||
        index[2] >= geometry.vertices) return false;
    result.a = place(geometry.positions[index[0]]);
    result.b = place(geometry.positions[index[1]]);
    result.c = place(geometry.positions[index[2]]);
    const Float3 e1 = result.b - result.a, e2 = result.c - result.a;
    result.gram = {dot(e1, e1), dot(e1, e2), dot(e2, e2)};
    const double determinant = result.gram[0] * result.gram[2] - result.gram[1] * result.gram[1];
    if (!(determinant > 0.0) || !std::isfinite(determinant)) return false;
    result.area = 0.5 * std::sqrt(determinant);
    if (geometry.texcoords)
        for (size_t k = 0; k < 3; ++k) result.uv[k] = geometry.texcoords[index[k]];
    return true;
}

// A sphere's coordinates go once around it and from pole to pole; a step in
// u is longest at the equator, where the image is seen the finest.
template <class Found>
void ForEachSphereSlot(std::vector<Lookup> const& lookups, bool reference, float radius, Found&& found)
{
    const double around = 2.0 * 3.14159265358979323846 * radius, down = 0.5 * around;
    for (Lookup const& lookup : lookups) {
        const float density = LookupDensity(lookup, reference, {around * around, 0.0, down * down},
                                            {lookup.map[0], lookup.map[3]}, {lookup.map[1], lookup.map[4]});
        for (uint32_t slot : lookup.slots)
            if (slot != kNoSlot) found(slot, density);
    }
}

// Primitives of a cluster.
constexpr size_t kClusterPrimitives = 64;
// A cluster counts as a whole from this many times its radius on.
constexpr float kClusterDistance = 32.0f;
constexpr float kDensitySteps = 16.0f; // per level

// The surface of a cluster that shows the images of a slot at nearly one density.
struct Part {
    uint32_t slot = 0;
    int step = 0;         // of the density's logarithm
    float density = 0.0f; // the lowest
    float area = 0.0f;
};

struct Cluster {
    Float3 centre{0.0f};
    float radius = 0.0f;
    size_t begin = 0, end = 0; // primitives
    std::vector<Part> parts;
};

// A geometry with its materials.
struct Surface {
    Cluster all;
    std::vector<Cluster> clusters; // empty: too few primitives for more than one
};

void Merge(std::vector<Part>& parts)
{
    std::sort(parts.begin(), parts.end(), [](Part const& a, Part const& b) {
        return std::tie(a.slot, a.step, a.density, a.area) < std::tie(b.slot, b.step, b.density, b.area);
    });
    size_t kept = 0;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (kept > 0 && parts[kept - 1].slot == parts[i].slot && parts[kept - 1].step == parts[i].step)
            parts[kept - 1].area += parts[i].area; // the first has the lowest density
        else
            parts[kept++] = parts[i];
    }
    parts.resize(kept);
    parts.shrink_to_fit();
}

struct Bounds {
    Float3 low{std::numeric_limits<float>::max()}, high{std::numeric_limits<float>::lowest()};
    void add(Float3 const& p)
    {
        low = Float3(std::min(low.x(), p.x()), std::min(low.y(), p.y()), std::min(low.z(), p.z()));
        high = Float3(std::max(high.x(), p.x()), std::max(high.y(), p.y()), std::max(high.z(), p.z()));
    }
    void set(Cluster& cluster) const
    {
        if (!(low.x() <= high.x())) return;
        cluster.centre = 0.5f * (low + high);
        cluster.radius = 0.5f * (high - low).length();
    }
};

Cluster MakeCluster(TexturePlanInput const& input, Slots const& slots, PlanInstance const& instance, size_t begin,
                    size_t end)
{
    PlanGeometry const& geometry = input.geometries[instance.geometry];
    Cluster cluster;
    cluster.begin = begin;
    cluster.end = end;
    Bounds bounds;
    const auto same = [](Float3 const& p) { return p; };
    for (size_t primitive = begin; primitive < end; ++primitive) {
        const uint32_t material = instance.materials ? instance.materials[primitive] : instance.material;
        if (material >= slots.materials.size() || slots.materials[material].empty()) continue;
        float area = 0.0f;
        const auto found = [&](uint32_t slot, float density) {
            cluster.parts.push_back({slot, int(std::floor(std::log2(density) * kDensitySteps)), density, area});
        };
        if (geometry.spheres.empty()) {
            Triangle triangle;
            if (!GetTriangle(geometry, primitive, same, triangle)) continue;
            area = float(triangle.area);
            for (Float3 const& p : {triangle.a, triangle.b, triangle.c}) bounds.add(p);
            ForEachSlot(slots.materials[material], input.referenceFilter, triangle.gram, triangle.uv, found);
        } else {
            PlanSphere const& sphere = geometry.spheres[primitive];
            const float radius = std::abs(sphere.radius);
            if (!(radius > 0.0f) || !std::isfinite(radius)) continue;
            area = 3.14159265f * radius * radius;
            bounds.add(sphere.center - Float3(radius));
            bounds.add(sphere.center + Float3(radius));
            ForEachSphereSlot(slots.materials[material], input.referenceFilter, radius, found);
        }
    }
    bounds.set(cluster);
    Merge(cluster.parts);
    return cluster;
}

Surface MakeSurface(TexturePlanInput const& input, Slots const& slots, PlanInstance const& instance)
{
    Surface surface;
    const size_t primitives = input.geometries[instance.geometry].primitives();
    if (primitives <= kClusterPrimitives) {
        surface.all = MakeCluster(input, slots, instance, 0, primitives);
        return surface;
    }
    surface.clusters.resize((primitives + kClusterPrimitives - 1) / kClusterPrimitives);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, surface.clusters.size(), 16), [&](tbb::blocked_range<size_t> const& some) {
        for (size_t c = some.begin(); c != some.end(); ++c)
            surface.clusters[c] = MakeCluster(input, slots, instance, c * kClusterPrimitives,
                                              std::min(primitives, (c + 1) * kClusterPrimitives));
    });
    surface.all.end = primitives;
    std::erase_if(surface.clusters, [](Cluster const& cluster) { return cluster.parts.empty(); });
    Bounds bounds;
    for (Cluster const& cluster : surface.clusters) {
        bounds.add(cluster.centre - Float3(cluster.radius));
        bounds.add(cluster.centre + Float3(cluster.radius));
        surface.all.parts.insert(surface.all.parts.end(), cluster.parts.begin(), cluster.parts.end());
    }
    bounds.set(surface.all);
    Merge(surface.all.parts);
    return surface;
}

class Measure {
public:
    Measure(TexturePlanInput const& input, PlanCamera const& camera, Slots const& slots)
        : m_input(input), m_camera(camera), m_slots(slots)
    {
        const double side = camera.orthographic ? camera.pixelWidth : camera.pixelAngle;
        m_unit = kImportanceUnit / std::max(side * side, 1e-20);
    }

    // An instance's transform: the most it stretches a length, and an area on average.
    struct Placed {
        PlanInstance const& instance;
        float scale;
        double area;
        explicit Placed(PlanInstance const& placed) : instance(placed), scale(LargestScale(placed.toWorld)), area(0.0)
        {
            std::array<float, 12> const& m = placed.toWorld;
            const Float3 x(m[0], m[4], m[8]), y(m[1], m[5], m[9]), z(m[2], m[6], m[10]);
            const Float3 xy = cross(x, y), yz = cross(y, z), zx = cross(z, x);
            area = std::sqrt((dot(xy, xy) + dot(yz, yz) + dot(zx, zx)) / 3.0f);
        }
    };

    // Counts a cluster as a whole; false when it is too near for that.
    bool cluster(Cluster const& cluster, Placed const& placed, std::vector<Need>& needs) const
    {
        if (cluster.parts.empty()) return true;
        const Float3 centre = TransformPoint(placed.instance.toWorld, cluster.centre);
        const float radius = cluster.radius * placed.scale;
        if (!(radius > 0.0f) || !std::isfinite(radius)) return false;
        const float distance = nearest([&](Float3 const& p) { return (p - centre).length(); });
        if (!(distance - m_camera.reach - m_input.mediaReach >= kClusterDistance * radius)) return false;
        const float footprint = width(distance - radius) / placed.scale;
        for (Part const& part : cluster.parts)
            add(part.slot, footprint * part.density, importance(centre, radius, part.area * placed.area), needs);
        return true;
    }

    void primitives(PlanInstance const& instance, size_t begin, size_t end, std::vector<Need>& needs) const
    {
        PlanGeometry const& geometry = m_input.geometries[instance.geometry];
        for (size_t primitive = begin; primitive < end; ++primitive) {
            const uint32_t material = instance.materials ? instance.materials[primitive] : instance.material;
            if (material >= m_slots.materials.size() || m_slots.materials[material].empty()) continue;
            if (geometry.spheres.empty()) triangle(geometry, instance, primitive, m_slots.materials[material], needs);
            else sphere(geometry.spheres[primitive], instance, m_slots.materials[material], needs);
        }
    }

private:
    float width(float distance) const
    {
        return kFootprintRounding *
            (std::max(0.0f, distance - m_camera.reach - m_input.mediaReach) * m_camera.pixelAngle + m_camera.pixelWidth);
    }

    // `area` over the squared distance of its centre, less outside the picture.
    uint64_t importance(Float3 const& centre, float radius, double area) const
    {
        Float3 const& eye = m_camera.positions.front();
        const Float3 to = centre - eye;
        const float distance = to.length();
        double angle = m_camera.orthographic ? area : std::min(area / std::max(1e-20, double(distance) * distance), 6.0);
        const bool inside = m_camera.orthographic || distance <= radius ||
            dot(to, m_camera.direction) >= m_camera.coneCosine * distance - radius;
        if (!inside) angle *= kOutsidePicture;
        return uint64_t(std::min(angle * m_unit, 1e12)) + 1;
    }

    void add(uint32_t slot, float texels, uint64_t importance, std::vector<Need>& needs) const
    {
        const uint32_t level = m_input.referenceFilter ? ReferenceLevel(texels, m_slots.sides[slot], Need::kLevels)
                                                       : FootprintLevel(texels, 1.0f, Need::kLevels);
        needs[slot].importance[level] += importance;
    }

    void triangle(PlanGeometry const& geometry, PlanInstance const& instance, size_t primitive,
                  std::vector<Lookup> const& lookups, std::vector<Need>& needs) const
    {
        Triangle triangle;
        if (!GetTriangle(geometry, primitive, [&](Float3 const& p) { return TransformPoint(instance.toWorld, p); },
                         triangle)) return;
        auto const& [a, b, c, gram, area, uv] = triangle;
        const Float3 centre = (a + b + c) / 3.0f;
        const float radius = std::max({(a - centre).length(), (b - centre).length(), (c - centre).length()});
        const uint64_t weight = importance(centre, radius, area);
        float narrowest = -1.0f; // the footprint, found when a slot asks for it
        ForEachSlot(lookups, m_input.referenceFilter, gram, uv, [&](uint32_t slot, float density) {
            if (narrowest < 0.0f)
                narrowest = width(nearest([&](Float3 const& p) {
                    return TriangleDistance(p, triangle.a, triangle.b, triangle.c);
                }));
            add(slot, narrowest * density, weight, needs);
        });
    }

    void sphere(PlanSphere const& sphere, PlanInstance const& instance, std::vector<Lookup> const& lookups,
                std::vector<Need>& needs) const
    {
        const Float3 centre = TransformPoint(instance.toWorld, sphere.center);
        const float radius = std::abs(sphere.radius) * LargestScale(instance.toWorld);
        if (!(radius > 0.0f) || !std::isfinite(radius)) return;
        const float footprint =
            width(nearest([&](Float3 const& p) { return std::max(0.0f, (p - centre).length() - radius); }));
        const uint64_t weight = importance(centre, radius, 3.14159265358979323846 * radius * radius);
        ForEachSphereSlot(lookups, m_input.referenceFilter, radius,
                          [&](uint32_t slot, float density) { add(slot, footprint * density, weight, needs); });
    }

    template <class Distance>
    float nearest(Distance&& distance) const
    {
        float result = std::numeric_limits<float>::infinity();
        for (Float3 const& position : m_camera.positions) result = std::min(result, distance(position));
        return result;
    }

    TexturePlanInput const& m_input;
    PlanCamera const& m_camera;
    Slots const& m_slots;
    double m_unit = 0.0; // of importance, per steradian or area
};

} // namespace

float LargestScale(std::array<float, 12> const& m)
{
    float largest = 0.0f;
    for (int i = 0; i < 3; ++i) {
        float row = 0.0f;
        for (int j = 0; j < 3; ++j) {
            float product = 0.0f;
            for (int k = 0; k < 3; ++k) product += m[size_t(4 * k + i)] * m[size_t(4 * k + j)];
            row += std::abs(product);
        }
        largest = std::max(largest, row);
    }
    return std::sqrt(largest);
}

bool PlanCamera::operator==(PlanCamera const& other) const
{
    auto same = [](Float3 const& a, Float3 const& b) { return a.x() == b.x() && a.y() == b.y() && a.z() == b.z(); };
    return std::equal(positions.begin(), positions.end(), other.positions.begin(), other.positions.end(), same) &&
        same(direction, other.direction) && reach == other.reach && pixelAngle == other.pixelAngle &&
        pixelWidth == other.pixelWidth && coneCosine == other.coneCosine && orthographic == other.orthographic &&
        repeatable == other.repeatable;
}

PlanCamera MakePlanCamera(CameraRayParameters const& camera, unsigned width, unsigned height)
{
    PlanCamera plan;
    plan.orthographic = camera.orthographic;
    plan.positions.clear();
    width = std::max(1u, width);
    height = std::max(1u, height);
    const bool lens = !camera.orthographic && camera.apertureRadius > 0.0 && camera.focusDistance > 0.0;

    // The motion of the camera, as positions close enough to each other.
    constexpr int kSteps = 16;
    const bool moves = camera.motion.active && camera.motion.cameraToWorld.size() > 1;
    auto at = [&](int step) {
        Shutter const& shutter = camera.motion.shutter;
        return moves ? CameraAt(camera, shutter.open + (shutter.close - shutter.open) * step / kSteps) : camera;
    };
    float angle = std::numeric_limits<float>::infinity(), origin = std::numeric_limits<float>::infinity();
    float cone = 1.0f;
    for (int step = 0; step <= (moves ? kSteps : 0); ++step) {
        const CameraRayParameters now = at(step);
        const prism::Vec3d eye = now.cameraToWorld.transform(prism::Vec3d(0.0));
        const Float3 position{float(eye[0]), float(eye[1]), float(eye[2])};
        float reach = 0.0f;
        if (!plan.positions.empty()) reach = 0.5f * (position - plan.positions.back()).length();
        if (lens) {
            // The longest radius of the ellipse that the lens is in the world.
            const prism::Vec3d x = now.cameraToWorld.transformDir(prism::Vec3d(now.apertureRadius, 0.0, 0.0));
            const prism::Vec3d y = now.cameraToWorld.transformDir(prism::Vec3d(0.0, now.apertureRadius, 0.0));
            const double a = x[0] * x[0] + x[1] * x[1] + x[2] * x[2], c = y[0] * y[0] + y[1] * y[1] + y[2] * y[2];
            const double b = x[0] * y[0] + x[1] * y[1] + x[2] * y[2];
            reach += float(std::sqrt(0.5 * (a + c + std::sqrt((a - c) * (a - c) + 4.0 * b * b))));
        }
        plan.reach = std::max(plan.reach, reach);
        plan.positions.push_back(position);
    }
    // Neighbouring rays part the least in the corners of a perspective picture
    // (the farthest from its axis), and through the lens's rim.
    const CameraRayParameters first = at(0);
    auto vector = [](float x, float y, float z) { return Float3(x, y, z); };
    auto narrowest = [](Float3 const& x, Float3 const& y) {
        const double a = dot(x, x), b = dot(x, y), c = dot(y, y);
        const double half = 0.5 * (a + c);
        const double major = half + std::sqrt(std::max(0.0, half * half - (a * c - b * b)));
        return major > 0.0 ? float(std::sqrt(std::max(0.0, (a * c - b * b) / major))) : 0.0f;
    };
    const RTCRay axis = MakeCameraRayWithLens(first, 0.5f * float(width), 0.5f * float(height), width, height, nullptr);
    plan.direction = vector(axis.dir_x, axis.dir_y, axis.dir_z);
    for (int corner = 0; corner < 9; ++corner) {
        const float sx = 0.5f * float(width) * float(corner % 3), sy = 0.5f * float(height) * float(corner / 3);
        for (int rim = 0; rim < (lens ? 9 : 1); ++rim) {
            const float turn = 0.7853981634f * float(rim);
            const Float3 point = rim == 0 ? Float3(0.0f) : Float3(std::cos(turn), std::sin(turn), 0.0f);
            Float3 const* through = lens ? &point : nullptr;
            const RTCRay ray = MakeCameraRayWithLens(first, sx, sy, width, height, through);
            const RTCRay right = MakeCameraRayWithLens(first, sx + 1.0f, sy, width, height, through);
            const RTCRay below = MakeCameraRayWithLens(first, sx, sy + 1.0f, width, height, through);
            const Float3 d = vector(ray.dir_x, ray.dir_y, ray.dir_z), o = vector(ray.org_x, ray.org_y, ray.org_z);
            angle = std::min(angle, narrowest(vector(right.dir_x, right.dir_y, right.dir_z) - d,
                                              vector(below.dir_x, below.dir_y, below.dir_z) - d));
            origin = std::min(origin, narrowest(vector(right.org_x, right.org_y, right.org_z) - o,
                                                vector(below.org_x, below.org_y, below.org_z) - o));
            cone = std::min(cone, dot(d, plan.direction));
        }
    }
    plan.pixelAngle = camera.orthographic || !std::isfinite(angle) ? 0.0f : angle;
    plan.pixelWidth = camera.orthographic && std::isfinite(origin) ? origin : 0.0f;
    plan.coneCosine = cone;
    return plan;
}

float TexelDensity(std::array<double, 3> const& gram, std::array<double, 2> const& t1, std::array<double, 2> const& t2,
                   TexelRule rule)
{
    const double determinant = gram[0] * gram[2] - gram[1] * gram[1];
    if (!(determinant > 0.0)) return 0.0f;
    // The surface's map to texels, times its transpose: its eigenvalues are the
    // squared densities along the two axes of the image of a circle.
    auto product = [&](int i, int j) {
        return (gram[2] * t1[i] * t1[j] - gram[1] * (t1[i] * t2[j] + t2[i] * t1[j]) + gram[0] * t2[i] * t2[j]) / determinant;
    };
    const double half = 0.5 * (product(0, 0) + product(1, 1));
    const double jacobian = t1[0] * t2[1] - t2[0] * t1[1];
    const double both = jacobian * jacobian / determinant;
    const double major = half + std::sqrt(std::max(0.0, half * half - both));
    if (!(major > 0.0) || !std::isfinite(major)) return 0.0f;
    const double width = std::sqrt(both / major), sixteenth = std::sqrt(major) / 16.0;
    if (width >= sixteenth) return float(width);
    return float(rule == TexelRule::Reference ? 0.5 * (sixteenth + width) : sixteenth);
}

uint32_t FootprintLevel(float width, float density, uint32_t levels)
{
    const float texels = width * density;
    if (!(texels >= 2.0f) || levels <= 1) return 0;
    return std::min(levels - 1, uint32_t(std::min(31.0f, std::floor(std::log2(texels)))));
}

uint32_t ReferenceLevel(float texels, uint32_t side, uint32_t levels)
{
    // A level whose texels are as wide as the footprint or wider is read alone,
    // or blended with the next finer one; the sides round down from level to level.
    uint32_t level = 0;
    while (level + 1 < levels && float(side >> (level + 1)) * texels >= float(side)) ++level;
    return level;
}

struct PlanSurfaces::Data {
    TexturePlanInput const& input;
    Slots slots;
    std::vector<Surface> surfaces;
    std::vector<std::pair<uint32_t, uint32_t>> instances; // that read images: index, surface
};

PlanSurfaces::PlanSurfaces(TexturePlanInput const& input) : m_data(new Data{input, MakeSlots(input), {}, {}})
{
    Data& data = *m_data;
    std::map<std::tuple<uint32_t, uint32_t, uint32_t const*>, uint32_t> known;
    std::vector<PlanInstance const*> first; // per surface: an instance that has it
    for (size_t i = 0; i < input.instances.size(); ++i) {
        PlanInstance const& instance = input.instances[i];
        if (instance.geometry >= input.geometries.size()) continue;
        if (!instance.materials &&
            (instance.material >= data.slots.materials.size() || data.slots.materials[instance.material].empty())) continue;
        const auto key = std::tuple{instance.geometry, instance.materials ? 0u : instance.material, instance.materials};
        const auto [found, added] = known.emplace(key, uint32_t(first.size()));
        if (added) first.push_back(&instance);
        data.instances.emplace_back(uint32_t(i), found->second);
    }
    data.surfaces.resize(first.size());
    tbb::parallel_for(size_t(0), first.size(),
                      [&](size_t s) { data.surfaces[s] = MakeSurface(input, data.slots, *first[s]); });
}

PlanSurfaces::~PlanSurfaces() = default;

std::vector<ImageNeed> ImageNeeds(TexturePlanInput const& input, PlanCamera const& camera,
                                  Negligible const& negligible)
{
    return PlanSurfaces(input).needs(camera, negligible);
}

std::vector<ImageNeed> PlanSurfaces::needs(PlanCamera const& camera, Negligible const& negligible, bool exact) const
{
    TexturePlanInput const& input = m_data->input;
    Slots const& slots = m_data->slots;
    const Measure measure(input, camera, slots);
    // Integer sums do not depend on the threads.
    tbb::enumerable_thread_specific<std::vector<Need>> perThread(slots.images.size());
    // Instances too near to count as a whole, in ranges of their clusters, so that
    // one large mesh is shared between threads too.
    constexpr size_t kRange = 128;
    struct Range {
        size_t instance = 0, begin = 0, end = 0;
    };
    tbb::enumerable_thread_specific<std::vector<Range>> nearby;
    tbb::parallel_for(tbb::blocked_range<size_t>(0, m_data->instances.size(), 64), [&](tbb::blocked_range<size_t> const& some) {
        std::vector<Need>& needs = perThread.local();
        for (size_t i = some.begin(); i != some.end(); ++i) {
            auto const& [index, surface] = m_data->instances[i];
            PlanInstance const& instance = input.instances[index];
            Surface const& shown = m_data->surfaces[surface];
            if (!exact && measure.cluster(shown.all, Measure::Placed(instance), needs)) continue;
            if (shown.clusters.empty()) measure.primitives(instance, shown.all.begin, shown.all.end, needs);
            for (size_t begin = 0; begin < shown.clusters.size(); begin += kRange)
                nearby.local().push_back({i, begin, std::min(shown.clusters.size(), begin + kRange)});
        }
    });
    std::vector<Range> ranges;
    for (std::vector<Range> const& some : nearby) ranges.insert(ranges.end(), some.begin(), some.end());
    tbb::parallel_for(tbb::blocked_range<size_t>(0, ranges.size(), 1), [&](tbb::blocked_range<size_t> const& some) {
        std::vector<Need>& needs = perThread.local();
        for (size_t r = some.begin(); r != some.end(); ++r) {
            auto const& [index, surface] = m_data->instances[ranges[r].instance];
            const Measure::Placed placed(input.instances[index]);
            for (size_t c = ranges[r].begin; c < ranges[r].end; ++c) {
                Cluster const& cluster = m_data->surfaces[surface].clusters[c];
                if (exact || !measure.cluster(cluster, placed, needs))
                    measure.primitives(placed.instance, cluster.begin, cluster.end, needs);
            }
        }
    });
    const double pixels = negligible.pixels * kImportanceUnit;
    // The limits hold for an image, whatever number of materials and maps read it.
    std::vector<Need> perImage(input.images.size());
    for (std::vector<Need> const& part : perThread)
        for (size_t s = 0; s < slots.images.size(); ++s)
            for (uint32_t image : slots.images[s])
                for (uint32_t l = 0; l < Need::kLevels; ++l) perImage[image].importance[l] += part[s].importance[l];
    std::vector<ImageNeed> result(input.images.size());
    for (size_t i = 0; i < result.size(); ++i) {
        Need const& need = perImage[i];
        const uint64_t total = std::accumulate(std::begin(need.importance), std::end(need.importance), uint64_t(0));
        if (total == 0) continue;
        const double most = std::min(negligible.share * double(total), pixels);
        uint32_t finest = 0;
        for (uint64_t left = 0; finest + 1 < Need::kLevels; ++finest)
            if (double(left += need.importance[finest]) > most) break;
        result[i].level = std::min(finest, std::max(1u, input.images[i].image.levels) - 1);
        result[i].importance = total;
        std::partial_sum(std::begin(need.importance), std::end(need.importance), result[i].upTo.begin());
    }
    return result;
}

TexturePlan FitNeeds(std::vector<PlanImage> const& images, std::vector<ImageNeed> const& needs, uint64_t budget)
{
    TexturePlan plan;
    plan.finest.resize(images.size());
    std::vector<uint32_t> wanted(images.size());
    std::vector<ImageFootprint> whole;
    std::vector<size_t> wholeImages;
    uint64_t needed = 0; // by the images that are not whole
    for (size_t i = 0; i < images.size(); ++i) {
        StreamedImage const& image = images[i].image;
        plan.finest[i] = std::min(image.tailLevel, std::max(1u, image.levels) - 1);
        wanted[i] = i < needs.size() ? std::min(plan.finest[i], needs[i].level) : plan.finest[i];
        if (!images[i].whole && !images[i].keepResolution) {
            needed += StreamedBytes(image, wanted[i]);
            continue;
        }
        wanted[i] = plan.finest[i] = 0;
        whole.push_back({int(image.width), int(image.height), 1, int(image.texelBytes), images[i].keepResolution});
        wholeImages.push_back(i);
    }
    const std::vector<int> shift = FitImages(whole, std::max(budget / 2, budget - std::min(budget, needed)));
    for (size_t k = 0; k < wholeImages.size(); ++k)
        plan.finest[wholeImages[k]] = std::min(uint32_t(shift[k]), std::max(1u, images[wholeImages[k]].image.levels) - 1);
    for (size_t i = 0; i < images.size(); ++i) plan.bytes += StreamedBytes(images[i].image, plan.finest[i]);

    // One level at a time, by the importance of what needs it per byte.
    using Step = std::tuple<double, uint64_t, uint32_t>; // priority, ~image (ties: lower index first), level
    std::priority_queue<Step> steps;
    auto push = [&](size_t i) {
        if (images[i].whole || images[i].keepResolution || plan.finest[i] <= wanted[i]) return;
        const uint32_t level = plan.finest[i] - 1;
        const uint64_t bytes = std::max<uint64_t>(1, StreamedLevelBytes(images[i].image, level));
        steps.push({double(needs[i].upTo[std::min(level, ImageNeed::kLevels - 1)] + 1) / double(bytes), ~uint64_t(i), level});
    };
    for (size_t i = 0; i < images.size(); ++i) push(i);
    while (!steps.empty()) {
        const auto [priority, key, level] = steps.top();
        steps.pop();
        const size_t i = size_t(~key);
        const uint64_t bytes = StreamedLevelBytes(images[i].image, level);
        if (plan.bytes + bytes > budget) continue; // its finer levels cost more still
        plan.bytes += bytes;
        plan.finest[i] = level;
        push(i);
    }
    for (size_t i = 0; i < images.size(); ++i) plan.belowNeed += plan.finest[i] > wanted[i] ? 1 : 0;
    return plan;
}

void KeepLoaded(std::vector<PlanImage> const& images, std::vector<uint32_t> const& loaded, uint64_t budget,
                TexturePlan& plan)
{
    for (size_t i = 0; i < images.size() && i < loaded.size(); ++i) {
        if (loaded[i] >= plan.finest[i]) continue; // kNoRequest too
        const uint64_t more = StreamedBytes(images[i].image, loaded[i]) - StreamedBytes(images[i].image, plan.finest[i]);
        if (plan.bytes + more > budget) continue;
        plan.bytes += more;
        plan.finest[i] = loaded[i];
    }
}

} // namespace prism::device::gpu
