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

constexpr double kImportanceUnit = 16777216.0; // 2^24 per steradian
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
};

Slots MakeSlots(TexturePlanInput const& input)
{
    Slots result;
    result.materials.resize(input.materials.size());
    for (size_t m = 0; m < input.materials.size(); ++m) {
        using Key = std::tuple<std::array<float, 6>, uint32_t, uint32_t, bool>;
        std::map<Key, std::vector<PlanLookup const*>> groups;
        for (PlanLookup const& lookup : input.materials[m].lookups) {
            if (lookup.image >= input.images.size() || input.images[lookup.image].whole) continue;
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
                }
                result.images[lookup.slots[cell]].push_back(member->image);
            }
            result.materials[m].push_back(std::move(lookup));
        }
    }
    return result;
}

// A slot's solid angle by the level its footprints need.
struct Need {
    static constexpr uint32_t kLevels = 32;
    uint64_t importance[kLevels] = {};
};

Float3 TransformPoint(std::array<float, 12> const& m, Float3 const& p)
{
    return Float3(m[0] * p.x() + m[1] * p.y() + m[2] * p.z() + m[3], m[4] * p.x() + m[5] * p.y() + m[6] * p.z() + m[7],
                  m[8] * p.x() + m[9] * p.y() + m[10] * p.z() + m[11]);
}

// The largest factor by which the transform stretches a length, exact for
// rotations with a uniform scale and an upper bound for the others.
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

class Measure {
public:
    Measure(TexturePlanInput const& input, PlanCamera const& camera, Slots const& slots)
        : m_input(input), m_camera(camera), m_slots(slots) {}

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
            (std::max(0.0f, distance - m_camera.reach) * m_camera.pixelAngle + m_camera.pixelWidth);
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
        return uint64_t(std::min(angle * kImportanceUnit, 1e12)) + 1;
    }

    static void add(uint32_t slot, float texels, uint64_t importance, std::vector<Need>& needs)
    {
        if (slot == kNoSlot) return;
        needs[slot].importance[FootprintLevel(texels, 1.0f, Need::kLevels)] += importance;
    }

    void triangle(PlanGeometry const& geometry, PlanInstance const& instance, size_t primitive,
                  std::vector<Lookup> const& lookups, std::vector<Need>& needs) const
    {
        unsigned const* index = geometry.indices + 3 * primitive;
        if (!geometry.texcoords || index[0] >= geometry.vertices || index[1] >= geometry.vertices ||
            index[2] >= geometry.vertices) return;
        const Float3 a = TransformPoint(instance.toWorld, geometry.positions[index[0]]);
        const Float3 b = TransformPoint(instance.toWorld, geometry.positions[index[1]]);
        const Float3 c = TransformPoint(instance.toWorld, geometry.positions[index[2]]);
        const Float3 e1 = b - a, e2 = c - a;
        const std::array<double, 3> gram{dot(e1, e1), dot(e1, e2), dot(e2, e2)};
        const double determinant = gram[0] * gram[2] - gram[1] * gram[1];
        if (!(determinant > 0.0) || !std::isfinite(determinant)) return; // no ray hits it
        const Float3 centre = (a + b + c) / 3.0f;
        const float radius = std::max({(a - centre).length(), (b - centre).length(), (c - centre).length()});
        const uint64_t weight = importance(centre, radius, 0.5 * std::sqrt(determinant));
        const Float2 uv[3] = {geometry.texcoords[index[0]], geometry.texcoords[index[1]], geometry.texcoords[index[2]]};
        float narrowest = -1.0f; // the footprint, found when a slot asks for it
        for (Lookup const& lookup : lookups) {
            float s[3], t[3];
            for (int k = 0; k < 3; ++k) {
                s[k] = lookup.map[0] * uv[k].u() + lookup.map[1] * uv[k].v() + lookup.map[2];
                t[k] = lookup.map[3] * uv[k].u() + lookup.map[4] * uv[k].v() + lookup.map[5];
            }
            const double w = lookup.width, h = lookup.height;
            const float density = TexelDensity(gram, {(s[1] - s[0]) * w, (t[1] - t[0]) * h},
                                               {(s[2] - s[0]) * w, (t[2] - t[0]) * h});
            if (!(density > 0.0f)) continue; // one texel all over: any level serves
            if (narrowest < 0.0f) narrowest = width(nearest([&](Float3 const& p) { return TriangleDistance(p, a, b, c); }));
            const float texels = narrowest * density;
            if (!lookup.tiled) {
                add(lookup.slots[0], texels, weight, needs);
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
                    add(lookup.slots[size_t(v) * size_t(lookup.countU) + size_t(u)], texels, weight, needs);
        }
    }

    // A sphere's coordinates go once around it and from pole to pole; a step in
    // u is longest at the equator, where the image is seen the finest.
    void sphere(PlanSphere const& sphere, PlanInstance const& instance, std::vector<Lookup> const& lookups,
                std::vector<Need>& needs) const
    {
        const Float3 centre = TransformPoint(instance.toWorld, sphere.center);
        const float radius = std::abs(sphere.radius) * LargestScale(instance.toWorld);
        if (!(radius > 0.0f) || !std::isfinite(radius)) return;
        const double around = 2.0 * 3.14159265358979323846 * radius, down = 0.5 * around;
        const float footprint =
            width(nearest([&](Float3 const& p) { return std::max(0.0f, (p - centre).length() - radius); }));
        const uint64_t weight = importance(centre, radius, 3.14159265358979323846 * radius * radius);
        for (Lookup const& lookup : lookups) {
            const double w = lookup.width, h = lookup.height;
            const float density = TexelDensity({around * around, 0.0, down * down}, {lookup.map[0] * w, lookup.map[3] * h},
                                               {lookup.map[1] * w, lookup.map[4] * h});
            if (density > 0.0f)
                for (uint32_t slot : lookup.slots) add(slot, footprint * density, weight, needs);
        }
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
};

} // namespace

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
        if (lens)
            for (const prism::Vec3d& axis : {prism::Vec3d(now.apertureRadius, 0.0, 0.0), prism::Vec3d(0.0, now.apertureRadius, 0.0)})
                reach += float(now.cameraToWorld.transformDir(axis).length());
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

float TexelDensity(std::array<double, 3> const& gram, std::array<double, 2> const& t1, std::array<double, 2> const& t2)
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
    return float(std::sqrt(std::max(both / major, major / 256.0)));
}

uint32_t FootprintLevel(float width, float density, uint32_t levels)
{
    const float texels = width * density;
    if (!(texels >= 2.0f) || levels <= 1) return 0;
    return std::min(levels - 1, uint32_t(std::min(31.0f, std::floor(std::log2(texels)))));
}

std::vector<ImageNeed> ImageNeeds(TexturePlanInput const& input, PlanCamera const& camera, double negligible)
{
    const Slots slots = MakeSlots(input);
    // Ranges of primitives, so that one large mesh is shared between threads too.
    constexpr size_t kRange = 8192;
    struct Range {
        uint32_t instance = 0;
        size_t begin = 0, end = 0;
    };
    std::vector<Range> ranges;
    for (size_t i = 0; i < input.instances.size(); ++i) {
        PlanInstance const& instance = input.instances[i];
        if (instance.geometry >= input.geometries.size()) continue;
        if (!instance.materials &&
            (instance.material >= slots.materials.size() || slots.materials[instance.material].empty())) continue;
        const size_t primitives = input.geometries[instance.geometry].primitives();
        for (size_t begin = 0; begin < primitives; begin += kRange)
            ranges.push_back({uint32_t(i), begin, std::min(primitives, begin + kRange)});
    }
    const Measure measure(input, camera, slots);
    tbb::enumerable_thread_specific<std::vector<Need>> perThread(slots.images.size());
    tbb::parallel_for(tbb::blocked_range<size_t>(0, ranges.size(), 1), [&](tbb::blocked_range<size_t> const& some) {
        std::vector<Need>& needs = perThread.local();
        for (size_t r = some.begin(); r != some.end(); ++r)
            measure.primitives(input.instances[ranges[r].instance], ranges[r].begin, ranges[r].end, needs);
    });
    // Integer sums do not depend on the threads.
    std::vector<ImageNeed> result(input.images.size());
    for (size_t s = 0; s < slots.images.size(); ++s) {
        Need need;
        for (std::vector<Need> const& part : perThread)
            for (uint32_t l = 0; l < Need::kLevels; ++l) need.importance[l] += part[s].importance[l];
        const uint64_t total = std::accumulate(std::begin(need.importance), std::end(need.importance), uint64_t(0));
        if (total == 0) continue;
        uint32_t finest = 0;
        for (uint64_t left = 0; finest + 1 < Need::kLevels; ++finest)
            if (double(left += need.importance[finest]) > negligible * double(total)) break;
        for (uint32_t image : slots.images[s]) {
            const uint32_t level = std::min(finest, std::max(1u, input.images[image].image.levels) - 1);
            result[image].level = std::min(result[image].level, level);
            result[image].importance += total;
        }
    }
    return result;
}

TexturePlan FitNeeds(std::vector<PlanImage> const& images, std::vector<ImageNeed> const& needs, uint64_t budget,
                     bool extraLevel)
{
    TexturePlan plan;
    plan.finest.resize(images.size());
    std::vector<uint32_t> wanted(images.size());
    // Whole images first; when they alone exceed the budget the largest are
    // halved, as images are without a plan.
    std::vector<ImageFootprint> whole;
    std::vector<size_t> wholeImages;
    for (size_t i = 0; i < images.size(); ++i) {
        StreamedImage const& image = images[i].image;
        plan.finest[i] = std::min(image.tailLevel, std::max(1u, image.levels) - 1);
        wanted[i] = i < needs.size() ? std::min(plan.finest[i], needs[i].level) : plan.finest[i];
        if (!images[i].whole) continue;
        wanted[i] = plan.finest[i] = 0;
        whole.push_back({int(image.width), int(image.height), 1, int(image.texelBytes), false});
        wholeImages.push_back(i);
    }
    const std::vector<int> shift = FitImages(whole, budget);
    for (size_t k = 0; k < wholeImages.size(); ++k)
        plan.finest[wholeImages[k]] = std::min(uint32_t(shift[k]), std::max(1u, images[wholeImages[k]].image.levels) - 1);
    for (size_t i = 0; i < images.size(); ++i) plan.bytes += StreamedBytes(images[i].image, plan.finest[i]);

    // One level at a time, by importance per byte, down to `target`.
    auto raise = [&](std::vector<uint32_t> const& target) {
        using Step = std::tuple<double, uint64_t, uint32_t>; // priority, ~image (ties: lower index first), level
        std::priority_queue<Step> steps;
        auto push = [&](size_t i) {
            if (images[i].whole || plan.finest[i] <= target[i]) return;
            const uint32_t level = plan.finest[i] - 1;
            const uint64_t bytes = std::max<uint64_t>(1, StreamedLevelBytes(images[i].image, level));
            steps.push({double(needs[i].importance + 1) / double(bytes), ~uint64_t(i), level});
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
    };
    raise(wanted);
    for (size_t i = 0; i < images.size(); ++i) plan.belowNeed += plan.finest[i] > wanted[i] ? 1 : 0;
    if (!extraLevel || plan.belowNeed > 0) return plan;
    std::vector<uint32_t> finer = wanted;
    for (size_t i = 0; i < images.size(); ++i)
        if (!images[i].whole && i < needs.size() && needs[i].level != kNoRequest && needs[i].level > 0)
            finer[i] = std::min(finer[i], needs[i].level - 1);
    raise(finer);
    for (size_t i = 0; i < images.size(); ++i) plan.extraLevels += plan.finest[i] < wanted[i] ? 1 : 0;
    return plan;
}

TexturePlan PlanTextures(TexturePlanInput const& input, PlanCamera const& camera, uint64_t budget, bool extraLevel)
{
    TexturePlan whole;
    whole.finest.assign(input.images.size(), 0);
    for (PlanImage const& image : input.images) whole.bytes += StreamedBytes(image.image, 0);
    if (whole.bytes <= budget) return whole;
    return FitNeeds(input.images, ImageNeeds(input, camera), budget, extraLevel);
}

} // namespace prism::device::gpu
