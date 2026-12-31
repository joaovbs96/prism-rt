#include "device/caustic_scene.h"

#include "device/emitter_triangles.h"
#include "device/light_table.h"
#include "integrator/caustic.h"
#include "renderer/logger.h"
#include "scene/batched_spheres.h"
#include "scene/curve_geometry.h"
#include "scene/scene_manager.h"
#include "scene/volume_grid.h"

#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <format>
#include <iostream>
#include <limits>
#include <map>
#include <numbers>
#include <random>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace prism::device {

namespace {

bool AnyEligibleLight(LightTable const& lights)
{
    for (LightRecord const& light : lights.records)
        if (causticLightEligible(light)) return true;
    return false;
}

// A light whose paths are aimed at the targets: distant lights are not.
bool TracedLamp(LightRecord const& light) { return light.info.x != kLightDistant && causticLightEligible(light); }

} // namespace

void RefuseCausticSuns(LightTable& lights)
{
    for (LightRecord& light : lights.records) {
        if (light.info.x != kLightDistant) continue;
        lights.causticSunsRefused = lights.causticSunsRefused || causticLightEligible(light);
        light.p0 = light.v = float4(0.0f, 0.0f, 0.0f, 0.0f);
    }
}

namespace {

enum class MaterialsVerdict { Eligible, NoSmooth, NoSmoothButDispersive, DispersiveCrossed };

MaterialsVerdict CausticSceneMaterials(SceneManager const& scene)
{
    bool smooth = false;
    bool dispersive = false;
    auto check = [&](Material const* material) {
        if (!material) return true;
        if (material->dispersive() && (material->thinTransmissive() || !material->noCutout())) return false;
        smooth = smooth || material->smoothLobes();
        dispersive = dispersive || material->dispersive();
        return true;
    };
    for (auto const& [id, geometry] : scene.placements()) {
        auto const* binding = scene.binding(id);
        if (!binding || scene.disabled_placements.contains(id)) continue;
        if (!check(binding->fallback)) return MaterialsVerdict::DispersiveCrossed;
        for (size_t i = 0; i < binding->triangles.size(); ++i)
            if (!check(binding->triangles.at(i))) return MaterialsVerdict::DispersiveCrossed;
    }
    if (smooth) return MaterialsVerdict::Eligible;
    return dispersive ? MaterialsVerdict::NoSmoothButDispersive : MaterialsVerdict::NoSmooth;
}

} // namespace

bool CausticSceneMaterialsEligible(SceneManager const& scene)
{
    return CausticSceneMaterials(scene) == MaterialsVerdict::Eligible;
}

char const* CausticPassSceneBlocker(SceneManager const& scene, LightTable const* lights)
{
    if (scene.lightLinking) return "the scene uses light or shadow linking";
    // Light paths would show their caustics on the invisible surfaces.
    if (scene.shadowCatchers) return "the scene has a shadow catcher";
    // Light paths are traced without the volumes' tracking.
    if (prism::volume::HasVolumes(scene.volumes)) return "the scene has volumes";
    if (!lights) return "the scene has no light table";
    if (lights->lobes) return "a light has inputs:diffuse or inputs:specular other than 1";
    if (!AnyEligibleLight(*lights)) {
        if (lights->causticSunsRefused)
            return "it traces distant lights on the CPU device only, and the scene has no other light for it";
        for (LightRecord const& light : lights->records)
            if (light.info.x == kLightDistant && !(light.p0.w > 0.0f))
                return "the scene has no finite bounds, without which it traces from no distant light, and no other light "
                       "for it (sphere, rect, disk, cylinder or point lights and emissive meshes of constant emission)";
        return "no light it traces from (sphere, rect, disk, cylinder, point or distant lights and emissive meshes of "
               "constant emission; dome lights are not traced)";
    }
    switch (CausticSceneMaterials(scene)) {
    case MaterialsVerdict::Eligible: return nullptr;
    case MaterialsVerdict::NoSmooth: return "no material is a smooth mirror or smooth glass";
    case MaterialsVerdict::NoSmoothButDispersive:
        return "no material is a smooth mirror or smooth glass; dispersive glass counts only when it is smooth and "
               "its index of refraction stays on one side of 1 from 400 to 700 nm";
    case MaterialsVerdict::DispersiveCrossed: return "a dispersive material is thin-walled or has a cutout";
    }
    return nullptr;
}

void WarnCausticPassUnused(SceneManager const& scene, char const* reason)
{
    // auto asks for the pass where it applies; on asks for it outright, so a
    // render it does not apply to says why.
    if (!reason || scene.causticPassMode != prism::CausticPassMode::On) return;
    prism::logging::Current().warnOnce("caustic", std::string("causticPass|") + reason,
                                       std::string("the caustic pass is on but not used: ") + reason + ".");
}

bool CausticPassSceneEnabled(SceneManager const& scene, LightTable const* lights)
{
    if (scene.causticPassMode == prism::CausticPassMode::Off) return false;
    char const* blocker = CausticPassSceneBlocker(scene, lights);
    WarnCausticPassUnused(scene, blocker);
    if (!blocker && lights->causticSunsRefused && scene.causticPassMode == prism::CausticPassMode::On)
        prism::logging::Current().warnOnce("caustic", "causticPass|suns",
            "the caustic pass leaves out the scene's distant lights: it traces them on the CPU device only. Their caustics "
            "here come from camera paths alone, which find none of a distant light with angle 0.");
    return blocker == nullptr;
}

char const* CausticFrameBlocker(bool environmentSampling, bool orthographic, bool motionBlur, bool pixelCenters,
                                bool lightAovs)
{
    if (lightAovs) return "the render has light AOVs";
    if (motionBlur) return "the render has motion blur";
    if (orthographic) return "the camera is orthographic";
    if (pixelCenters) return "pixel-centre sampling is on";
    if (!environmentSampling) return "environment sampling is off";
    return nullptr;
}

unsigned CausticDebugMode()
{
    static const unsigned mode = [] {
        const char* value = std::getenv("PRISM_CAUSTIC_DEBUG");
        if (!value) return 0u;
        const std::string_view text(value);
        if (text == "pt") return kCausticDebugPathTracer;
        if (text == "lt") return kCausticDebugLightTracer;
        return 0u;
    }();
    return mode;
}

CausticAim CausticAimMode()
{
    static const CausticAim mode = [] {
        const char* value = std::getenv("PRISM_CAUSTIC_AIM");
        const std::string_view text(value ? value : "");
        return text == "off" ? CausticAim::Off : text == "cones" ? CausticAim::Cones : CausticAim::Cells;
    }();
    return mode;
}

unsigned CausticPassSeed(unsigned seed, unsigned firstPixel) { return tea64(seed, firstPixel ^ 0x2545f491u); }

CausticChoice ChooseCausticLights(std::vector<LightRecord> const& lights, std::vector<float4> const& aim)
{
    const uint suns = aim.empty() ? 0u : asuint(aim[0].w);
    const double share = suns != 0u ? double(aim[suns].y) : 1.0;
    CausticChoice choice;
    std::vector<uint32_t> records;
    std::vector<double> pmf;
    double mass = 0.0;
    for (size_t i = 0; i < lights.size(); ++i) {
        if (!causticLightEligible(lights[i])) continue;
        records.push_back(uint32_t(i));
        pmf.push_back(double(lights[i].n.w) * (lights[i].info.x == kLightDistant ? share : 1.0));
        mass += pmf.back();
    }
    if (records.empty() || !(mass > 0.0)) return choice;
    for (double& p : pmf) p /= mass;
    choice.alias = BuildAliasTable(pmf);
    for (size_t k = 0; k < records.size(); ++k) choice.alias[k].w = asfloat(records[k]);
    choice.mass = float(mass);
    return choice;
}

bool BuildCausticAlias(LightTable& lights)
{
    CausticChoice choice = ChooseCausticLights(lights.records, {});
    lights.causticAlias = std::move(choice.alias);
    lights.causticMass = choice.mass;
    return !lights.causticAlias.empty();
}

namespace {

struct Ball {
    std::array<double, 3> c{};
    double r = 0.0;
};

double Distance(std::array<double, 3> const& a, std::array<double, 3> const& b)
{
    return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
}

bool Before(Ball const& a, Ball const& b) { return std::tie(a.c, a.r) < std::tie(b.c, b.r); }

// The smallest sphere around two.
Ball Joined(Ball const& a, Ball const& b)
{
    const double d = Distance(a.c, b.c);
    if (d + b.r <= a.r) return a;
    if (d + a.r <= b.r) return b;
    Ball ball;
    ball.r = 0.5 * (d + a.r + b.r);
    const double t = (ball.r - a.r) / d;
    for (int i = 0; i < 3; ++i) ball.c[i] = a.c[i] + (b.c[i] - a.c[i]) * t;
    return ball;
}

// A sphere around points given one by one, twice over: about the centre of
// their box, to the farthest.
class PointBounds {
public:
    void box(std::array<double, 3> const& p)
    {
        for (int i = 0; i < 3; ++i) {
            m_low[i] = std::min(m_low[i], p[i]);
            m_high[i] = std::max(m_high[i], p[i]);
        }
    }
    void centre()
    {
        for (int i = 0; i < 3; ++i) m_ball.c[i] = 0.5 * (m_low[i] + m_high[i]);
    }
    void reach(std::array<double, 3> const& p) { m_ball.r = std::max(m_ball.r, Distance(m_ball.c, p)); }
    bool empty() const { return !(m_low[0] <= m_high[0]); }
    std::array<double, 3> corner(int k) const
    {
        return {k & 1 ? m_high[0] : m_low[0], k & 2 ? m_high[1] : m_low[1], k & 4 ? m_high[2] : m_low[2]};
    }
    Ball const& ball() const { return m_ball; }

private:
    std::array<double, 3> m_low{INFINITY, INFINITY, INFINITY};
    std::array<double, 3> m_high{-INFINITY, -INFINITY, -INFINITY};
    Ball m_ball;
};

// The largest singular value of a row-major 3x4 transform's linear part: the
// root of the largest eigenvalue of A^T A, in closed form.
double LargestScale(std::array<float, 12> const& m)
{
    double g[3][3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            g[i][j] = 0.0;
            for (int r = 0; r < 3; ++r) g[i][j] += double(m[4 * r + i]) * double(m[4 * r + j]);
        }
    const double q = (g[0][0] + g[1][1] + g[2][2]) / 3.0;
    const double off = g[0][1] * g[0][1] + g[0][2] * g[0][2] + g[1][2] * g[1][2];
    const double spread = (g[0][0] - q) * (g[0][0] - q) + (g[1][1] - q) * (g[1][1] - q) +
                          (g[2][2] - q) * (g[2][2] - q) + 2.0 * off;
    const double p = std::sqrt(spread / 6.0);
    if (!(p > 0.0)) return std::sqrt(q);
    double b[3][3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) b[i][j] = (g[i][j] - (i == j ? q : 0.0)) / p;
    const double half = 0.5 * (b[0][0] * (b[1][1] * b[2][2] - b[1][2] * b[2][1]) -
                               b[0][1] * (b[1][0] * b[2][2] - b[1][2] * b[2][0]) +
                               b[0][2] * (b[1][0] * b[2][1] - b[1][1] * b[2][0]));
    return std::sqrt(q + 2.0 * p * std::cos(std::acos(std::clamp(half, -1.0, 1.0)) / 3.0));
}

std::array<double, 3> Moved(std::array<double, 3> const& p, std::array<float, 12> const& m)
{
    std::array<double, 3> moved;
    for (int i = 0; i < 3; ++i)
        moved[i] = double(m[4 * i]) * p[0] + double(m[4 * i + 1]) * p[1] + double(m[4 * i + 2]) * p[2] + double(m[4 * i + 3]);
    return moved;
}

Ball Moved(Ball const& ball, std::array<float, 12> const& m, double scale) { return {Moved(ball.c, m), ball.r * scale}; }

// The sphere around a moved box.
Ball MovedBox(PointBounds const& box, std::array<float, 12> const& m)
{
    PointBounds bounds;
    for (int k = 0; k < 8; ++k) bounds.box(Moved(box.corner(k), m));
    bounds.centre();
    for (int k = 0; k < 8; ++k) bounds.reach(Moved(box.corner(k), m));
    return bounds.ball();
}

// The sphere around the triangles of a mesh, as its vertex buffer has them or
// moved by `transform`; `smooth` null: all of them, else those it takes.
// Empty: none. Adds the corners it holds to *corners.
template <class Smooth>
PointBounds MeshBounds(Mesh const& mesh, Smooth const* smooth, std::array<float, 12> const* transform = nullptr,
                       size_t* corners = nullptr)
{
    float const* vertices = mesh.geom ? static_cast<float const*>(
        rtcGetGeometryBufferData(mesh.geom, RTC_BUFFER_TYPE_VERTEX, 0)) : nullptr;
    auto each = [&](auto const& visit) {
        for (size_t t = 0; 3 * t + 2 < mesh.indices.size(); ++t) {
            if (smooth && !(*smooth)(unsigned(t))) continue;
            for (size_t k = 0; k < 3; ++k) {
                const size_t v = mesh.indices[3 * t + k];
                std::array<double, 3> p;
                if (vertices) p = {vertices[3 * v], vertices[3 * v + 1], vertices[3 * v + 2]};
                else p = {mesh.vertices[v].x(), mesh.vertices[v].y(), mesh.vertices[v].z()};
                visit(transform ? Moved(p, *transform) : p);
            }
        }
    };
    PointBounds bounds;
    size_t count = 0;
    each([&](std::array<double, 3> const& p) { bounds.box(p), ++count; });
    if (corners) *corners += count;
    if (bounds.empty()) return bounds;
    bounds.centre();
    each([&](std::array<double, 3> const& p) { bounds.reach(p); });
    return bounds;
}

// The corners of instances whose spheres are found from the moved vertices,
// in all. Such a sphere is as tight as that of the same mesh with its
// transform baked in, whatever the front end did.
constexpr size_t kExactCorners = 4000000;

// The spheres around the scene's smooth surfaces, one per mesh or curves
// placement and one per analytic sphere, in no particular order.
std::vector<Ball> SmoothBalls(SceneManager& scene, CausticStop const& stop)
{
    using namespace light_table_detail;
    std::vector<Ball> balls;
    std::unordered_map<Material const*, bool> known;
    auto smooth = [&](Material const* material) {
        if (!material) return false;
        auto [entry, added] = known.try_emplace(material, false);
        if (added) entry->second = material->smoothLobes();
        return entry->second;
    };
    // A mesh with the materials of a binding, in its own space: once for all
    // its instances. Empty bounds: nothing smooth.
    struct Prototype {
        PointBounds bounds;
        size_t corners = 0;
        bool all = true;
    };
    std::map<std::tuple<Geometry const*, void const*, Material const*>, Prototype> prototypes;
    auto prototype = [&](int id, Mesh* mesh, bool instanced) -> Prototype const& {
        auto const* binding = scene.binding(id);
        auto [entry, added] = prototypes.try_emplace(
            {mesh, binding ? binding->triangles.storage() : nullptr, binding ? binding->fallback : nullptr});
        Prototype& of = entry->second;
        if (!added) return of;
        bool some = false;
        auto note = [&](Material const* material) {
            if (smooth(material)) some = true;
            else of.all = false;
        };
        if (binding) binding->triangles.forEach(note);
        if (binding && binding->fallback) note(binding->fallback);
        else if (mesh->material_override) note(mesh->material_override);
        else for (auto const& [index, material] : mesh->materials) note(material);
        if (!some) return of;
        auto triangle = [&](unsigned t) { return smooth(PrimitiveMaterial(scene, id, mesh, t, instanced)); };
        of.bounds = MeshBounds(*mesh, of.all ? nullptr : &triangle, nullptr, &of.corners);
        return of;
    };
    struct Instance {
        int id;
        Mesh* mesh;
        Prototype const* prototype;
        std::array<float, 12> transform;
        double scale;
    };
    std::vector<Instance> instances;
    size_t corners = 0;
    auto add = [&](Ball const& ball) {
        // Such a placement cannot be hit, and one NaN would spoil every
        // comparison between the spheres.
        for (double c : ball.c)
            if (!std::isfinite(float(c))) return;
        balls.push_back(ball);
    };
    for (auto const& [id, geometry] : scene.placements()) {
        if (!geometry || scene.disabled_placements.contains(id)) continue;
        if (stop && stop()) return {};
        const bool instanced = scene.instanced(id);
        std::array<float, 12> transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        double scale = 1.0;
        if (instanced && scene.scene)
            if (RTCGeometry embree = rtcGetGeometry(scene.scene, unsigned(id))) {
                rtcGetGeometryTransform(embree, 0.0f, RTC_FORMAT_FLOAT3X4_ROW_MAJOR, transform.data());
                scale = LargestScale(transform);
            }
        if (auto* mesh = dynamic_cast<Mesh*>(geometry)) {
            Prototype const& of = prototype(id, mesh, instanced);
            if (of.bounds.empty()) continue;
            if (!instanced) {
                add(of.bounds.ball());
                continue;
            }
            instances.push_back({id, mesh, &of, transform, scale});
            corners += of.corners;
        } else if (scene.curves(id)) {
            bool some = smooth(PrimitiveMaterial(scene, id, geometry, 0u, instanced));
            ForEachPlacementMaterial(scene, id, geometry, [&](Material const* material) {
                some = some || smooth(material);
            });
            if (!some) continue;
            const Float3 low = geometry->bounding_box.getMin(), high = geometry->bounding_box.getMax();
            PointBounds bounds;
            for (Float3 const& p : {low, high}) bounds.box({p.x(), p.y(), p.z()});
            if (bounds.empty()) continue;
            add(MovedBox(bounds, transform));
        } else {
            auto const* batch = dynamic_cast<BatchedSpheres const*>(geometry);
            const size_t count = batch ? batch->entries.size() : 1;
            for (size_t i = 0; i < count; ++i) {
                Float3 centre;
                float radius = 0.0f;
                if (!geometry->analyticSphere(unsigned(i), &centre, &radius)) continue;
                if (!smooth(PrimitiveMaterial(scene, id, geometry, unsigned(i), instanced))) continue;
                Ball ball;
                ball.c = {centre.x(), centre.y(), centre.z()};
                ball.r = radius;
                add(Moved(ball, transform, scale));
            }
        }
    }
    for (Instance const& at : instances) {
        if (stop && stop()) return {};
        if (corners <= kExactCorners) {
            auto triangle = [&](unsigned t) { return smooth(PrimitiveMaterial(scene, at.id, at.mesh, t, true)); };
            add(MeshBounds(*at.mesh, at.prototype->all ? nullptr : &triangle, &at.transform).ball());
            continue;
        }
        // Too many: the smaller of the moved box's sphere and the moved sphere.
        const Ball ball = Moved(at.prototype->bounds.ball(), at.transform, at.scale);
        const Ball box = MovedBox(at.prototype->bounds, at.transform);
        add(box.r < ball.r ? box : ball);
    }
    return balls;
}

// The spheres with a margin: a thousandth of their size and `share` of their
// reach from the origin. Hits lie on their surfaces up to rounding, which grows
// with the reach; the margin also keeps glass out of the thin edge of a cone or
// a disc where a path that the two ends round differently may be inside for one
// and outside for the other.
std::vector<Ball> Padded(std::vector<Ball> const& balls, double share)
{
    std::vector<Ball> padded;
    padded.reserve(balls.size());
    for (Ball ball : balls) {
        double reach = 0.0;
        for (double c : ball.c) reach = std::max(reach, std::abs(c) + ball.r);
        ball.r += 1e-3 * ball.r + share * reach;
        if (std::isfinite(float(ball.r)) && ball.r > 0.0) padded.push_back(ball);
    }
    return padded;
}

// The margins' shares. A cone's edge turns with the point on the light and is
// far from it; a line's distance from a centre is known to a few rounding steps
// of the coordinates, and small objects far from the origin need that: a disc
// twice as wide as its glass takes four times the light paths.
constexpr double kConeMargin = 1e-4;
constexpr double kDiscMargin = 1e-6;

// The sphere around a light.
Ball LampBall(LightRecord const& light)
{
    auto point = [](float4 v) { return std::array<double, 3>{v.x, v.y, v.z}; };
    if (light.info.x == kLightTriangle) {
        PointBounds bounds;
        for (float4 const& p : {light.p0, light.u, light.v}) bounds.box(point(p));
        bounds.centre();
        for (float4 const& p : {light.p0, light.u, light.v}) bounds.reach(point(p));
        return bounds.ball();
    }
    const double u = length(xyz(light.u)), v = length(xyz(light.v));
    Ball ball;
    ball.c = point(light.p0);
    if (light.info.x == kLightSphere) ball.r = light.p0.w;
    else if (light.info.x == kLightDisk || light.info.x == kLightCylinder) ball.r = std::hypot(u, v);
    else if (light.info.x == kLightRect) ball.r = u + v; // a sheared one's diagonals are no longer
    return ball;
}

// The spheres around the lights the pass traces from.
std::vector<Ball> LampBalls(std::vector<LightRecord> const& lights)
{
    std::vector<Ball> balls;
    for (LightRecord const& light : lights)
        if (TracedLamp(light)) balls.push_back(LampBall(light));
    return balls;
}

// Takes out the spheres whose cones are too wide from every point of every
// light; whether there were any.
bool DropWide(std::vector<Ball>& balls, std::vector<Ball> const& lamps)
{
    return std::erase_if(balls, [&](Ball const& ball) {
        return std::all_of(lamps.begin(), lamps.end(), [&](Ball const& lamp) {
            const double far = Distance(ball.c, lamp.c) + lamp.r;
            return ball.r * ball.r > double(kCausticAimWide) * far * far;
        });
    }) > 0;
}

std::atomic<uint64_t> gGroupVisits{0};

// Splits the most spread group of spheres in the middle of its longest side
// until there are `count`, and joins each group. In space and not by number,
// so that heaps of small objects come apart. A group is a list of its spheres
// sorted along each axis: its sides are the lists' ends, and a split walks
// from both ends of one list and moves the smaller half alone, so that a
// sphere moves at most log2(n) times however unevenly the splits fall.
std::vector<Ball> Grouped(std::vector<Ball> const& balls, size_t count)
{
    constexpr uint32_t kEnd = ~0u;
    struct Link {
        std::array<uint32_t, 3> before, after;
    };
    struct Group {
        std::array<uint32_t, 3> first, last;
        int axis = 0;
        double side = 0.0, middle = 0.0;
    };
    std::vector<Link> links(balls.size());
    uint64_t visits = 0;
    auto measure = [&](Group& g) {
        g.side = 0.0;
        for (int i = 0; i < 3; ++i) {
            const double low = balls[g.first[i]].c[i], high = balls[g.last[i]].c[i];
            if (!(high - low > g.side)) continue;
            g.axis = i;
            g.side = high - low;
            // Below the highest, so that neither half is empty.
            g.middle = std::min(0.5 * (low + high), std::nextafter(high, -INFINITY));
        }
    };
    auto group = [&](std::vector<uint32_t>& members) {
        Group g;
        for (int i = 0; i < 3; ++i) {
            std::sort(members.begin(), members.end(), [&](uint32_t a, uint32_t b) {
                return std::tie(balls[a].c[i], a) < std::tie(balls[b].c[i], b);
            });
            g.first[i] = members.front();
            g.last[i] = members.back();
            for (size_t k = 0; k < members.size(); ++k) {
                links[members[k]].before[i] = k > 0 ? members[k - 1] : kEnd;
                links[members[k]].after[i] = k + 1 < members.size() ? members[k + 1] : kEnd;
            }
        }
        visits += members.size();
        measure(g);
        return g;
    };
    std::vector<uint32_t> members(balls.size());
    for (size_t k = 0; k < members.size(); ++k) members[k] = uint32_t(k);
    std::vector<Group> groups{group(members)};
    auto less = [](Group const& a, Group const& b) { return a.side < b.side; };
    std::vector<uint32_t> low, high;
    while (groups.size() < count && groups.front().side > 0.0) {
        std::pop_heap(groups.begin(), groups.end(), less);
        Group rest = groups.back();
        groups.pop_back();
        const int axis = rest.axis;
        low.clear();
        high.clear();
        uint32_t a = rest.first[axis], b = rest.last[axis];
        const double middle = rest.middle;
        while (balls[a].c[axis] <= middle && balls[b].c[axis] > middle) {
            low.push_back(a);
            high.push_back(b);
            a = links[a].after[axis];
            b = links[b].before[axis];
        }
        const bool lowMoves = balls[a].c[axis] > middle;
        std::vector<uint32_t>& moved = lowMoves ? low : high;
        for (uint32_t k : moved)
            for (int i = 0; i < 3; ++i) {
                const uint32_t before = links[k].before[i], after = links[k].after[i];
                (before == kEnd ? rest.first[i] : links[before].after[i]) = after;
                (after == kEnd ? rest.last[i] : links[after].before[i]) = before;
            }
        measure(rest);
        const Group other = group(moved);
        for (Group const& half : {lowMoves ? other : rest, lowMoves ? rest : other}) {
            groups.push_back(half);
            std::push_heap(groups.begin(), groups.end(), less);
        }
    }
    std::vector<Ball> joined;
    for (Group const& g : groups) {
        PointBounds bounds;
        for (uint32_t k = g.first[0]; k != kEnd; k = links[k].after[0], ++visits)
            for (const double sign : {-1.0, 1.0})
                bounds.box({balls[k].c[0] + sign * balls[k].r, balls[k].c[1] + sign * balls[k].r,
                            balls[k].c[2] + sign * balls[k].r});
        bounds.centre();
        Ball ball = bounds.ball();
        for (uint32_t k = g.first[0]; k != kEnd; k = links[k].after[0])
            ball.r = std::max(ball.r, Distance(ball.c, balls[k].c) + balls[k].r);
        joined.push_back(ball);
    }
    gGroupVisits.fetch_add(visits, std::memory_order_relaxed);
    return joined;
}

// Joins the two spheres that waste the least, while there are more than
// `count` or joining wastes nothing (they overlap). Spheres whose radii differ
// by more than `ratio` times waste all of the joined one: else a ball would
// vanish in the sphere of the floor below it.
void Join(std::vector<Ball>& balls, size_t count, double ratio = INFINITY)
{
    const size_t n = balls.size();
    auto cost = [&](size_t a, size_t b) {
        const double r = Joined(balls[a], balls[b]).r;
        if (std::max(balls[a].r, balls[b].r) > ratio * std::min(balls[a].r, balls[b].r)) return r * r;
        return r * r - balls[a].r * balls[a].r - balls[b].r * balls[b].r;
    };
    std::vector<double> costs(n * n, INFINITY); // of a < b
    for (size_t a = 0; a < n; ++a)
        for (size_t b = a + 1; b < n; ++b) costs[a * n + b] = cost(a, b);
    std::vector<uint8_t> gone(n, 0);
    for (size_t left = n; left > 1; --left) {
        const size_t best = size_t(std::min_element(costs.begin(), costs.end()) - costs.begin());
        if (left <= count && costs[best] > 0.0) break;
        const size_t a = best / n, b = best % n;
        balls[a] = Joined(balls[a], balls[b]);
        gone[b] = 1;
        for (size_t k = 0; k < n; ++k) {
            costs[std::min(b, k) * n + std::max(b, k)] = INFINITY;
            if (k != a && !gone[k]) costs[std::min(a, k) * n + std::max(a, k)] = cost(std::min(a, k), std::max(a, k));
        }
    }
    std::vector<Ball> kept;
    for (size_t k = 0; k < n; ++k)
        if (!gone[k]) kept.push_back(balls[k]);
    balls = std::move(kept);
}

} // namespace

namespace {

constexpr size_t kTables = 8;       // pairs of a light and a target with cells
constexpr int kPilotRays = 65536;   // per pair
// Narrower cones have cells that rounding alone would leave too often.
constexpr double kTableSine = 1e-2;

// Numbers in [0, 1) of a fixed sequence, the same on every platform.
struct Uniform {
    std::mt19937 generator{0x9e3779b9u};
    float operator()() { return float(generator() >> 8) * 0x1p-24f; }
};

// Whether the first surface on the ray leads a light path on: a smooth one,
// or one that light may cross without a vertex.
bool ReachesSmooth(SceneManager& scene, bool culling, float3 origin, float3 direction)
{
    RTCRay ray{};
    ray.org_x = origin.x, ray.org_y = origin.y, ray.org_z = origin.z;
    ray.dir_x = direction.x, ray.dir_y = direction.y, ray.dir_z = direction.z;
    ray.tnear = 0.0f;
    ray.tfar = std::numeric_limits<float>::infinity();
    ray.mask = unsigned(-1);
    const RayHit hit = scene.castRayCulled(ray, culling);
    if (hit.geomid == int(RTC_INVALID_GEOMETRY_ID)) return false;
    Material const* material = scene.getMaterial(hit);
    return material && (material->smoothLobes() || !material->noCutout() || material->thinTransmissive());
}

// The probabilities of a pair's cells: a tenth evenly, the rest by the light
// that reaches smooth surfaces first, from pilot rays off the whole light.
// Empty: none does, or `stop`.
std::vector<double> CellProbabilities(SceneManager& scene, bool culling, LightRecord const& light, float4 target,
                                      uint fixedAxis, CausticStop const& stop)
{
    const uint emits = causticEmits(light);
    std::vector<double> counts(kCausticAimCells, 0.0);
    Uniform next;
    // Points of the light that face away from the target cost no ray.
    for (int ray = 0, tries = 0; ray < kPilotRays && tries < 8 * kPilotRays; ++tries) {
        // One number per statement: compilers order the arguments of a call
        // differently.
        const float u0 = next();
        const float u1 = next();
        const float s0 = next();
        const float s1 = next();
        const float side = next();
        const float2 up(u0, u1), square(s0, s1);
        const CausticEmission e = sampleCausticEmission(light, up, float2(0.5f, 0.5f), side);
        const CausticAimTerm t = causticAimTerm(target, e.p, e.n, emits);
        if (!e.valid || !(t.lit > 0.0f)) continue;
        if ((++ray & 1023) == 0 && stop && stop()) return {};
        const float3 axis = xyz(target) - e.p;
        const float3 unit = axis / length(axis);
        const Frame frame = causticAimFrame(unit, fixedAxis);
        const float3 w = causticAimDirection(frame, unit, t.h, concentricDisk(square));
        const float cosine = dot(w, e.n);
        if (emits == kCausticEmitsFront && !(cosine > 0.0f)) continue;
        if (!ReachesSmooth(scene, culling, e.p, w)) continue;
        counts[causticAimCell(frame, unit, t.h, w)] += emits == kCausticEmitsAround ? 1.0 : std::abs(cosine);
    }
    // Over the neighbours: a cell the pilot rays missed beside one they hit is
    // likely to carry light too.
    const int side = int(kCausticAimSide);
    std::vector<double> pmf(kCausticAimCells, 0.0);
    double total = 0.0;
    for (int row = 0; row < side; ++row)
        for (int column = 0; column < side; ++column) {
            double sum = 0.0;
            int cells = 0;
            for (int r = std::max(0, row - 1); r <= std::min(side - 1, row + 1); ++r)
                for (int c = std::max(0, column - 1); c <= std::min(side - 1, column + 1); ++c, ++cells)
                    sum += counts[size_t(r * side + c)];
            total += pmf[size_t(row * side + column)] = sum / cells;
        }
    if (!(total > 0.0)) return {};
    for (double& p : pmf) p = 0.1 / kCausticAimCells + 0.9 * p / total;
    return pmf;
}

// Appends the cells of the pairs of an analytic light and a target with the
// most light (causticAimPair).
void AddTables(SceneManager& scene, std::vector<LightRecord> const& lights, std::vector<Ball> const& balls, std::vector<float4>& aim,
               CausticStop const& stop)
{
    struct Pair {
        uint light, target;
        double power;
    };
    std::vector<Pair> pairs;
    for (uint i = 0u; i < lights.size(); ++i) {
        LightRecord const& light = lights[i];
        if (!TracedLamp(light) || light.info.x == kLightTriangle) continue;
        const uint emits = causticEmits(light);
        for (uint j = 0u; j < balls.size(); ++j) {
            // From the farthest point of the light.
            const Ball lamp = LampBall(light);
            if (balls[j].r < kTableSine * (Distance(balls[j].c, lamp.c) + lamp.r)) continue;
            Uniform next;
            double power = 0.0;
            for (int k = 0; k < 16; ++k) {
                const float u0 = next();
                const float u1 = next();
                const float2 up(u0, u1);
                const CausticEmission e = sampleCausticEmission(light, up, float2(0.5f, 0.5f), 0.0f);
                const CausticAimTerm t = causticAimTerm(aim[1u + j], e.p, e.n, emits);
                power += double(light.n.w) * t.lit * t.h * causticEmitDensity(emits);
            }
            if (power > 0.0) pairs.push_back({i, j, power});
        }
    }
    std::stable_sort(pairs.begin(), pairs.end(), [](Pair const& a, Pair const& b) { return a.power > b.power; });
    if (pairs.size() > kTables) pairs.resize(kTables);
    const bool culling = scene.cullsBackFaces();
    std::vector<uint> fixedAxes(pairs.size(), 0u);
    std::vector<std::vector<double>> pmfs(pairs.size());
    // Each table is one thread's work with its own numbers, so the result
    // does not depend on the threads. Isolated: a caller may hold a lock that
    // other work of this thread's arena waits for.
    tbb::this_task_arena::isolate([&] {
        tbb::parallel_for(size_t(0), pairs.size(), [&](size_t k) {
            LightRecord const& light = lights[pairs[k].light];
            Ball const& ball = balls[pairs[k].target];
            // The coordinate axis farthest from the cone's.
            const std::array<double, 3> centre = LampBall(light).c;
            for (uint a = 1u; a < 3u; ++a)
                if (std::abs(ball.c[a] - centre[a]) < std::abs(ball.c[fixedAxes[k]] - centre[fixedAxes[k]])) fixedAxes[k] = a;
            pmfs[k] = CellProbabilities(scene, culling, light, aim[1u + pairs[k].target], fixedAxes[k], stop);
        });
    });
    if (stop && stop()) return;
    // By target, in the order of their power.
    std::vector<float4> ranges, entries, cells;
    for (uint target = 0u; target < balls.size(); ++target) {
        const uint before = uint(entries.size());
        for (size_t k = 0; k < pairs.size(); ++k) {
            if (pairs[k].target != target || pmfs[k].empty()) continue;
            const std::vector<float4> table = BuildAliasTable(pmfs[k]);
            entries.push_back(float4(asfloat(pairs[k].light), asfloat(target), asfloat(uint(cells.size())), asfloat(fixedAxes[k])));
            cells.insert(cells.end(), table.begin(), table.end());
        }
        ranges.push_back(float4(asfloat(uint(aim.size() + balls.size()) + before), asfloat(uint(entries.size()) - before), 0.0f, 0.0f));
    }
    if (entries.empty()) return;
    const uint first = uint(aim.size() + ranges.size() + entries.size());
    for (float4& entry : entries) entry.z = asfloat(asuint(entry.z) + first);
    aim[0].y = asfloat(uint(entries.size()));
    aim.insert(aim.end(), ranges.begin(), ranges.end());
    aim.insert(aim.end(), entries.begin(), entries.end());
    aim.insert(aim.end(), cells.begin(), cells.end());
}

// The lamps' part of the list: the spheres their light paths are aimed at.
std::vector<float4> LampTargets(SceneManager& scene, std::vector<LightRecord> const& lights, std::vector<Ball> const& lamps,
                                std::vector<Ball> const& smooth, bool cells, CausticStop const& stop)
{
    std::vector<Ball> balls = Padded(smooth, kConeMargin);
    std::sort(balls.begin(), balls.end(), Before);
    // Before joining: a mirror floor would take in what stands on it.
    bool leftOut = DropWide(balls, lamps);
    if (balls.size() > 256) balls = Grouped(balls, 256);
    Join(balls, kCausticAimTargets);
    leftOut = DropWide(balls, lamps) || leftOut;
    if (balls.empty()) return {};
    std::sort(balls.begin(), balls.end(), Before);
    std::vector<float4> aim;
    aim.push_back(float4(asfloat(uint(balls.size())), asfloat(0u), asfloat(leftOut ? 1u : 0u), 0.0f));
    for (Ball const& ball : balls)
        aim.push_back(float4(float(ball.c[0]), float(ball.c[1]), float(ball.c[2]), float(ball.r * (1.0 + 1e-6))));
    if (cells) AddTables(scene, lights, balls, aim, stop);
    if (prism::logging::Debug("lights")) {
        std::string text = std::format("PrismRT lights: light paths aimed at {} targets{}, {} tables\n", balls.size(),
                                       leftOut ? " (some left out)" : "", asuint(aim[0].y));
        for (size_t j = 0; j < balls.size(); ++j)
            text += std::format("PrismRT lights: target {}: centre {:.5g} {:.5g} {:.5g}, radius {:.5g}\n", j, balls[j].c[0],
                                balls[j].c[1], balls[j].c[2], balls[j].r);
        std::cerr << text;
    }
    return aim;
}

// Radii that differ by more than this many times are not the same size.
constexpr double kSameSize = 4.0;

// Grouped for each size of its own, so that a group is not as wide as the
// largest sphere that happens to stand in it.
std::vector<Ball> GroupedBySize(std::vector<Ball> balls, size_t count)
{
    std::sort(balls.begin(), balls.end(), [](Ball const& a, Ball const& b) {
        return a.r != b.r ? a.r > b.r : Before(a, b);
    });
    std::vector<std::vector<Ball>> sizes;
    for (Ball const& ball : balls) {
        // The smallest ones share a group in the end: at most 16 sizes.
        if (sizes.empty() || (sizes.size() < 16 && sizes.back().front().r > kSameSize * ball.r)) sizes.emplace_back();
        sizes.back().push_back(ball);
    }
    std::vector<Ball> grouped;
    for (std::vector<Ball> const& size : sizes) {
        const size_t part = std::max<size_t>(1, count * size.size() / balls.size());
        const std::vector<Ball> groups = size.size() > part ? Grouped(size, part) : size;
        grouped.insert(grouped.end(), groups.begin(), groups.end());
    }
    return grouped;
}

// The discs of distant lights (sampleCausticSun): the scene's smooth surfaces
// as at most kCausticAimTargets spheres. Nothing is too wide for a disc, and the
// same discs serve every direction.
std::vector<Ball> SunDiscs(std::vector<Ball> const& smooth)
{
    std::vector<Ball> balls = Padded(smooth, kDiscMargin);
    // So small that a float holds no density for it: left to the scene's disc.
    std::erase_if(balls, [](Ball const& ball) { return ball.r < 1e-15; });
    std::sort(balls.begin(), balls.end(), Before);
    if (balls.size() > 256) balls = GroupedBySize(std::move(balls), 256);
    Join(balls, kCausticAimTargets, kSameSize);
    std::sort(balls.begin(), balls.end(), Before);
    return balls;
}

// Of the light paths, distant lights get at least this part beside lamps.
constexpr double kLeastSuns = 0.1;

// causticSunShare for discs of the squared radii's sum `area`: the part of the
// scene's disc that they cover, so that the lights' mass counts the power that
// reaches smooth surfaces and not that on the ground around them. The lamps'
// probabilities are of all their light, wherever it goes: hence a least part.
// Neither depends on the size of the ground. Without lamps: 1.
float SunShare(std::vector<LightRecord> const& lights, double area)
{
    double suns = 0.0, lamps = 0.0, scene = 0.0;
    for (LightRecord const& light : lights) {
        if (!causticLightEligible(light)) continue;
        if (light.info.x == kLightDistant) scene = double(light.p0.w) * light.p0.w;
        (light.info.x == kLightDistant ? suns : lamps) += light.n.w;
    }
    if (!(suns > 0.0) || !(lamps > 0.0)) return 1.0f;
    const double share = std::max(std::min(1.0, area / scene), kLeastSuns / (1.0 - kLeastSuns) * lamps / suns);
    return share < 1e30 ? float(std::max(share, 1e-30)) : 1.0f;
}

// Appends the discs to the list, with their shares of the light paths that do
// not take the scene's disc: half by area, half evenly. By area alone a mirror
// floor would leave next to nothing for the ball on it; evenly, no disc gets
// less than half of what it would get by area.
void AddSunDiscs(std::vector<LightRecord> const& lights, std::vector<Ball> const& balls, std::vector<float4>& aim)
{
    if (balls.empty()) return;
    if (aim.empty()) aim.push_back(float4(asfloat(0u), asfloat(0u), asfloat(0u), 0.0f)); // no lamps' targets
    aim[0].w = asfloat(uint(aim.size()));
    double area = 0.0, before = kCausticAimBase;
    for (Ball const& ball : balls) area += ball.r * ball.r;
    aim.push_back(float4(asfloat(uint(balls.size())), SunShare(lights, area), 0.0f, 0.0f));
    for (Ball const& ball : balls) {
        const float radius = float(ball.r * (1.0 + 1e-6));
        const double share = (1.0 - kCausticAimBase) * 0.5 * (ball.r * ball.r / area + 1.0 / double(balls.size()));
        before += share;
        aim.push_back(float4(float(ball.c[0]), float(ball.c[1]), float(ball.c[2]), radius));
        aim.push_back(float4(float(share), float(share / (std::numbers::pi * double(radius) * radius)), float(before), 0.0f));
    }
}

std::atomic<uint64_t> gTargetBuilds{0};

} // namespace

uint64_t CausticTargetBuilds() { return gTargetBuilds.load(std::memory_order_relaxed); }
uint64_t CausticGroupVisits() { return gGroupVisits.load(std::memory_order_relaxed); }

float CausticPathsPerSample(std::vector<LightRecord> const& lights, std::vector<float4> const& aim)
{
    const uint targets = aim.empty() ? 0u : asuint(aim[0].x);
    if (targets == 0u) return 1.0f;
    const uint suns = asuint(aim[0].w);
    const double sunShare = suns != 0u ? double(aim[suns].y) : 1.0;
    auto part = [&](LightRecord const& light) {
        if (!causticLightEligible(light)) return 0.0;
        return double(light.n.w) * (light.info.x == kLightDistant ? sunShare : 1.0);
    };
    double mass = 0.0;
    for (LightRecord const& light : lights) mass += part(light);
    if (!(mass > 0.0)) return 1.0f;
    // As many points for each light as its part of the paths, and as many in
    // all for any number of lights: emissive meshes have very many triangles.
    constexpr int kPoints = 1024;
    Uniform next;
    int point = 0;
    double before = 0.0, aimed = 0.0;
    for (LightRecord const& light : lights) {
        before += part(light);
        for (; point < kPoints && (double(point) + 0.5) / kPoints * mass < before; ++point) {
            const float u0 = next();
            const float u1 = next();
            const float side = next();
            if (light.info.x == kLightDistant) continue;
            const uint emits = causticEmits(light);
            const CausticEmission e = sampleCausticEmission(light, float2(u0, u1), float2(0.5f, 0.5f), side);
            CausticAimSums sums = causticAimStart(asuint(aim[0].z));
            for (uint i = 0u; i < targets; ++i) sums = causticAimAdd(sums, causticAimTerm(aim[1u + i], e.p, e.n, emits));
            aimed += 1.0 - double(causticAimAlpha(sums, emits));
        }
    }
    return causticAimPaths(float(aimed / kPoints));
}

size_t CausticPathCount(size_t pixels, float perSample)
{
    if (pixels == 0) return 0;
    return std::clamp(size_t(std::ceil(double(pixels) * double(perSample))), size_t(1), pixels);
}

std::vector<float4> CausticTargets(SceneManager& scene, std::vector<LightRecord> const& lights, bool cells,
                                   CausticStop const& stop)
{
    gTargetBuilds.fetch_add(1, std::memory_order_relaxed);
    const std::vector<Ball> lamps = LampBalls(lights);
    const bool suns = std::any_of(lights.begin(), lights.end(), [](LightRecord const& light) {
        return light.info.x == kLightDistant && causticLightEligible(light);
    });
    if (lamps.empty() && !suns) return {};
    const std::vector<Ball> smooth = SmoothBalls(scene, stop);
    if (stop && stop()) return {};
    std::vector<float4> aim;
    if (!lamps.empty()) aim = LampTargets(scene, lights, lamps, smooth, cells, stop);
    if (!suns || (stop && stop())) return aim;
    const std::vector<Ball> discs = SunDiscs(smooth);
    AddSunDiscs(lights, discs, aim);
    if (prism::logging::Debug("lights")) {
        std::string text = std::format("PrismRT lights: light paths of distant lights start on {} discs, {:.3g} of their power\n",
                                       discs.size(), discs.empty() ? 1.0f : aim[asuint(aim[0].w)].y);
        for (size_t j = 0; j < discs.size(); ++j)
            text += std::format("PrismRT lights: disc {}: centre {:.5g} {:.5g} {:.5g}, radius {:.5g}, share {:.3g}\n", j,
                                discs[j].c[0], discs[j].c[1], discs[j].c[2], discs[j].r,
                                aim[asuint(aim[0].w) + 2u + 2u * uint(j)].x);
        std::cerr << text;
    }
    return aim;
}

std::optional<std::vector<float4>> FrameCausticTargets(SceneManager& scene, std::vector<LightRecord> const& lights,
                                                       CausticStop const& stop)
{
    const CausticAim mode = CausticAimMode();
    if (mode == CausticAim::Off) return std::vector<float4>();
    std::atomic<bool> stopped{false};
    std::vector<float4> targets = CausticTargets(scene, lights, mode == CausticAim::Cells, [&] {
        if (!stopped.load(std::memory_order_relaxed) && stop && stop()) stopped.store(true, std::memory_order_relaxed);
        return stopped.load(std::memory_order_relaxed);
    });
    if (stopped.load()) return std::nullopt;
    return targets;
}

} // namespace prism::device
