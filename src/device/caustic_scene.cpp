#include "device/caustic_scene.h"

#include "device/emitter_triangles.h"
#include "device/light_table.h"
#include "integrator/caustic.h"
#include "renderer/logger.h"
#include "scene/batched_spheres.h"
#include "scene/curve_geometry.h"
#include "scene/scene_manager.h"
#include "scene/volume_grid.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <map>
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

} // namespace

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
    if (!AnyEligibleLight(*lights))
        return "no light it traces from (sphere, rect, disk, cylinder or point lights and emissive meshes of "
               "constant emission; dome and distant lights are not traced)";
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

bool CausticAimEnabled()
{
    static const bool enabled = [] {
        const char* value = std::getenv("PRISM_CAUSTIC_AIM");
        return !value || std::string_view(value) != "off";
    }();
    return enabled;
}

unsigned CausticPassSeed(unsigned seed, unsigned firstPixel) { return tea64(seed, firstPixel ^ 0x2545f491u); }

bool BuildCausticAlias(LightTable& lights)
{
    lights.causticAlias.clear();
    lights.causticMass = 0.0f;
    std::vector<uint32_t> records;
    double mass = 0.0;
    for (size_t i = 0; i < lights.records.size(); ++i) {
        if (!causticLightEligible(lights.records[i])) continue;
        records.push_back(uint32_t(i));
        mass += double(lights.records[i].n.w);
    }
    if (records.empty() || !(mass > 0.0)) return false;
    std::vector<double> pmf(records.size());
    for (size_t k = 0; k < records.size(); ++k) pmf[k] = double(lights.records[records[k]].n.w) / mass;
    lights.causticAlias = BuildAliasTable(pmf);
    for (size_t k = 0; k < records.size(); ++k) lights.causticAlias[k].w = asfloat(records[k]);
    lights.causticMass = float(mass);
    return true;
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

Ball Moved(Ball const& ball, std::array<float, 12> const& m, double scale)
{
    Ball moved;
    for (int i = 0; i < 3; ++i)
        moved.c[i] = double(m[4 * i]) * ball.c[0] + double(m[4 * i + 1]) * ball.c[1] +
                     double(m[4 * i + 2]) * ball.c[2] + double(m[4 * i + 3]);
    moved.r = ball.r * scale;
    return moved;
}

// The sphere around the triangles of a mesh, in the space of its vertex
// buffer; `smooth` null: all of them, else those it takes. False: none.
template <class Smooth>
bool MeshBall(Mesh const& mesh, Smooth const* smooth, Ball* ball)
{
    float const* vertices = mesh.geom ? static_cast<float const*>(
        rtcGetGeometryBufferData(mesh.geom, RTC_BUFFER_TYPE_VERTEX, 0)) : nullptr;
    auto each = [&](auto const& visit) {
        for (size_t t = 0; 3 * t + 2 < mesh.indices.size(); ++t) {
            if (smooth && !(*smooth)(unsigned(t))) continue;
            for (size_t k = 0; k < 3; ++k) {
                const size_t v = mesh.indices[3 * t + k];
                if (vertices) visit({vertices[3 * v], vertices[3 * v + 1], vertices[3 * v + 2]});
                else visit({mesh.vertices[v].x(), mesh.vertices[v].y(), mesh.vertices[v].z()});
            }
        }
    };
    PointBounds bounds;
    each([&](std::array<double, 3> const& p) { bounds.box(p); });
    if (bounds.empty()) return false;
    bounds.centre();
    each([&](std::array<double, 3> const& p) { bounds.reach(p); });
    *ball = bounds.ball();
    return true;
}

// The spheres around the scene's smooth surfaces, one per mesh or curves
// placement and one per analytic sphere, in no particular order.
std::vector<Ball> SmoothBalls(SceneManager& scene)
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
    // The sphere of a mesh with the materials of a binding, in the mesh's own
    // space: once for all its instances. A negative radius: nothing smooth.
    std::map<std::tuple<Geometry const*, void const*, Material const*>, Ball> prototypes;
    auto prototype = [&](int id, Mesh* mesh, bool instanced) -> Ball const& {
        auto const* binding = scene.binding(id);
        auto [entry, added] = prototypes.try_emplace(
            {mesh, binding ? binding->triangles.storage() : nullptr, binding ? binding->fallback : nullptr});
        Ball& ball = entry->second;
        if (!added) return ball;
        ball.r = -1.0;
        bool some = false, all = true;
        auto note = [&](Material const* material) {
            if (smooth(material)) some = true;
            else all = false;
        };
        if (binding) binding->triangles.forEach(note);
        if (binding && binding->fallback) note(binding->fallback);
        else if (mesh->material_override) note(mesh->material_override);
        else for (auto const& [index, material] : mesh->materials) note(material);
        if (!some) return ball;
        auto triangle = [&](unsigned t) { return smooth(PrimitiveMaterial(scene, id, mesh, t, instanced)); };
        MeshBall(*mesh, all ? nullptr : &triangle, &ball);
        return ball;
    };
    auto add = [&](Ball ball) {
        double reach = 0.0;
        for (double c : ball.c) reach = std::max(reach, std::abs(c) + ball.r);
        // Hits lie on their surfaces up to rounding; the margin also keeps
        // glass out of the thin edge of a cone where a direction that the two
        // ends round differently may be inside for one and outside for the other.
        ball.r += 1e-3 * ball.r + 1e-4 * reach;
        if (std::isfinite(ball.r) && ball.r > 0.0) balls.push_back(ball);
    };
    for (auto const& [id, geometry] : scene.placements()) {
        if (!geometry || scene.disabled_placements.contains(id)) continue;
        const bool instanced = scene.instanced(id);
        std::array<float, 12> transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        double scale = 1.0;
        if (instanced && scene.scene)
            if (RTCGeometry embree = rtcGetGeometry(scene.scene, unsigned(id))) {
                rtcGetGeometryTransform(embree, 0.0f, RTC_FORMAT_FLOAT3X4_ROW_MAJOR, transform.data());
                scale = LargestScale(transform);
            }
        if (auto* mesh = dynamic_cast<Mesh*>(geometry)) {
            Ball const& ball = prototype(id, mesh, instanced);
            if (ball.r >= 0.0) add(Moved(ball, transform, scale));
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
            bounds.centre();
            bounds.reach({low.x(), low.y(), low.z()});
            add(Moved(bounds.ball(), transform, scale));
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
    return balls;
}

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
std::vector<Ball> LampBalls(LightTable const& lights)
{
    std::vector<Ball> balls;
    for (LightRecord const& light : lights.records)
        if (causticLightEligible(light)) balls.push_back(LampBall(light));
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

// Splits the most spread group of spheres in the middle of its longest side
// until there are `count`, and joins each group. In space and not by number,
// so that heaps of small objects come apart.
std::vector<Ball> Grouped(std::vector<Ball> balls, size_t count)
{
    struct Group {
        size_t first, last;
        int axis = 0;
        double side = 0.0, middle = 0.0;
    };
    auto group = [&](size_t first, size_t last) {
        Group g{first, last};
        for (int i = 0; i < 3; ++i) {
            const auto [low, high] = std::minmax_element(balls.begin() + first, balls.begin() + last,
                                                         [i](Ball const& a, Ball const& b) { return a.c[i] < b.c[i]; });
            if (!(high->c[i] - low->c[i] > g.side)) continue;
            g.axis = i;
            g.side = high->c[i] - low->c[i];
            // Below the highest, so that neither half is empty.
            g.middle = std::min(0.5 * (low->c[i] + high->c[i]), std::nextafter(high->c[i], -INFINITY));
        }
        return g;
    };
    auto less = [](Group const& a, Group const& b) { return a.side < b.side; };
    std::vector<Group> groups{group(0, balls.size())};
    while (groups.size() < count && groups.front().side > 0.0) {
        std::pop_heap(groups.begin(), groups.end(), less);
        const Group g = groups.back();
        groups.pop_back();
        const size_t middle = size_t(std::partition(balls.begin() + g.first, balls.begin() + g.last,
                                                    [&](Ball const& ball) { return ball.c[g.axis] <= g.middle; }) -
                                     balls.begin());
        for (Group const& half : {group(g.first, middle), group(middle, g.last)}) {
            groups.push_back(half);
            std::push_heap(groups.begin(), groups.end(), less);
        }
    }
    std::vector<Ball> joined;
    for (Group const& g : groups) {
        PointBounds bounds;
        for (size_t k = g.first; k < g.last; ++k)
            for (const double sign : {-1.0, 1.0})
                bounds.box({balls[k].c[0] + sign * balls[k].r, balls[k].c[1] + sign * balls[k].r,
                            balls[k].c[2] + sign * balls[k].r});
        bounds.centre();
        Ball ball = bounds.ball();
        for (size_t k = g.first; k < g.last; ++k) ball.r = std::max(ball.r, Distance(ball.c, balls[k].c) + balls[k].r);
        joined.push_back(ball);
    }
    return joined;
}

// Joins the two spheres that waste the least, while there are more than
// `count` or joining wastes nothing (they overlap).
void Join(std::vector<Ball>& balls, size_t count)
{
    const size_t n = balls.size();
    auto cost = [&](size_t a, size_t b) {
        const double r = Joined(balls[a], balls[b]).r;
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

bool BuildCausticTargets(SceneManager& scene, LightTable& lights)
{
    lights.causticAim.clear();
    std::vector<Ball> balls = SmoothBalls(scene);
    const std::vector<Ball> lamps = LampBalls(lights);
    std::sort(balls.begin(), balls.end(), Before);
    // Before joining: a mirror floor would take in what stands on it.
    bool leftOut = DropWide(balls, lamps);
    if (balls.size() > 256) balls = Grouped(std::move(balls), 256);
    Join(balls, kCausticAimTargets);
    leftOut = DropWide(balls, lamps) || leftOut;
    if (balls.empty()) return false;
    std::sort(balls.begin(), balls.end(), Before);
    lights.causticAim.push_back(float4(asfloat(uint(balls.size())), asfloat(0u), asfloat(leftOut ? 1u : 0u), 0.0f));
    for (Ball const& ball : balls)
        lights.causticAim.push_back(float4(float(ball.c[0]), float(ball.c[1]), float(ball.c[2]),
                                           float(ball.r * (1.0 + 1e-6))));
    return true;
}

} // namespace prism::device
