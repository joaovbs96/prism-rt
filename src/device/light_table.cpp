// The light table build (light_table.h): analytic lights, emissive spheres
// and constant-emission triangles, light shaping and the alias tables. In its
// own translation unit, away from the render loop (cpu_device.cpp), whose
// code generation the build's large code otherwise affects.

#include "light_table.h"

#include "scene/volume_grid.h"

#include <array>
#include <tuple>

namespace prism::device {

size_t MaxVaryingEmitterTriangles()
{
    static const size_t limit = [] {
        size_t value = size_t(1) << 20;
        if (const char* text = std::getenv("PRISM_MAX_VARYING_EMITTER_TRIANGLES"); text && *text)
            if (const unsigned long long parsed = std::strtoull(text, nullptr, 10); parsed > 0)
                value = size_t(parsed);
        return value;
    }();
    return limit;
}

bool SceneHasEmitters(SceneManager& scene)
{
    using namespace light_table_detail;
    if (scene.volumes)
        for (volume::Placed const& placed : scene.volumes->volumes)
            if (placed.emission) return true;
    bool varying = false;
    for (auto const& [id, geometry] : scene.placements()) {
        if (!geometry || scene.disabled_placements.contains(id)) continue;
        bool emits = false;
        ForEachPlacementMaterial(scene, id, geometry, [&](Material* material) {
            if (!material || emits) return;
            const auto emission = material->constantEmission();
            emits = emission && Luminance(scene.color(), emission->radiance) > 0.0f;
            varying = varying || (geometry->type == RTC_GEOMETRY_TYPE_TRIANGLE && material->variesEmission());
        });
        if (emits) return true;
    }
    if (!varying) return false;
    VaryingEmitters emitters;
    if (!CollectVaryingEmitters(scene, MaxVaryingEmitterTriangles(), &emitters)) return true;
    size_t evaluations = 0;
    for (size_t g = 0; g + 1 < emitters.groups.size(); ++g)
        if (GroupEmits(scene, emitters.triangles.data() + emitters.groups[g],
                       emitters.groups[g + 1] - emitters.groups[g], &evaluations))
            return true;
    return false;
}

namespace light_table_detail {

// The order of the light records follows the scene's geometry, not the order
// a front end attached it in, so every loader of one scene builds the same
// table (and draws the same light samples): a world-space position, then a
// count, with the placement id (or light index) breaking ties.
struct CanonicalLightKey {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    size_t count = 0;
    int id = 0;
    CanonicalLightKey() = default;
    CanonicalLightKey(Float3 p, size_t n, int i)
        : x(Finite(p.x())), y(Finite(p.y())), z(Finite(p.z())), count(n), id(i) {}
    static float Finite(float v) { return std::isfinite(v) ? v : 0.0f; }
    friend bool operator<(CanonicalLightKey const& a, CanonicalLightKey const& b)
    {
        return std::tie(a.x, a.y, a.z, a.count, a.id) < std::tie(b.x, b.y, b.z, b.count, b.id);
    }
};

// Emissive analytic spheres (prism:paths:emissiveSphereNee): a kLightSphere
// record with kLightGeometric for every sphere of constant emission (Sphere,
// and the entries of BatchedSpheres) of a static placement whose transform
// scales uniformly and keeps orientation, with its selection weight (pi times
// its power) in `weights`. Spheres of varying emission, moving or
// non-uniformly scaled (ellipsoids) and mirrored placements stay with BSDF
// sampling, as do all of them beyond kMaxEmitterSpheres.
template <typename Moves>
inline void AddEmitterSpheres(SceneManager& scene, LightTable& table, std::vector<double>& weights,
                              std::unordered_set<int> const* excluded, Moves const& moves)
{
    constexpr float pi = 3.14159265358979323846f;
    // By the world centre of the placement's first sphere and its sphere count.
    std::vector<std::pair<CanonicalLightKey, int>> keyed;
    for (auto const& [id, geometry] : scene.placements()) {
        if (!geometry || scene.disabled_placements.contains(id) || geometry->type != RTC_GEOMETRY_TYPE_SPHERE_POINT)
            continue;
        if ((excluded && excluded->contains(id)) || moves(id)) continue;
        std::array<float, 12> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        if (scene.instanced(id) && scene.scene)
            if (RTCGeometry embree = rtcGetGeometry(scene.scene, unsigned(id)))
                rtcGetGeometryTransform(embree, 0.0f, RTC_FORMAT_FLOAT3X4_ROW_MAJOR, m.data());
        float const* vertices = geometry->geom && geometry->vertex_count > 0 ? static_cast<float const*>(
            rtcGetGeometryBufferData(geometry->geom, RTC_BUFFER_TYPE_VERTEX, 0)) : nullptr;
        Float3 world(0.0f);
        if (vertices)
            world = Float3(m[0] * vertices[0] + m[1] * vertices[1] + m[2] * vertices[2] + m[3],
                           m[4] * vertices[0] + m[5] * vertices[1] + m[6] * vertices[2] + m[7],
                           m[8] * vertices[0] + m[9] * vertices[1] + m[10] * vertices[2] + m[11]);
        keyed.push_back({CanonicalLightKey(world, size_t(std::max(0, geometry->vertex_count)), id), id});
    }
    std::sort(keyed.begin(), keyed.end());
    std::vector<int> placements;
    for (auto const& entry : keyed) placements.push_back(entry.second);
    const size_t first = table.records.size();
    const size_t firstWeight = weights.size();
    for (int id : placements) {
        Geometry* geometry = scene.placedGeometry(id);
        if (auto const* placed = scene.placementTransform(id); placed && placed->flipOrientation) continue;
        const bool instanced = scene.instanced(id);
        std::array<float, 12> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        if (instanced && scene.scene)
            if (RTCGeometry embree = rtcGetGeometry(scene.scene, unsigned(id)))
                rtcGetGeometryTransform(embree, 0.0f, RTC_FORMAT_FLOAT3X4_ROW_MAJOR, m.data());
        const Float3 c0(m[0], m[4], m[8]), c1(m[1], m[5], m[9]), c2(m[2], m[6], m[10]);
        const float scale = c0.length();
        const float tolerance = 1e-4f * scale;
        if (!(scale > 0.0f) || std::fabs(c1.length() - scale) > tolerance ||
            std::fabs(c2.length() - scale) > tolerance || std::fabs(dot(c0, c1)) > tolerance * scale ||
            std::fabs(dot(c0, c2)) > tolerance * scale || std::fabs(dot(c1, c2)) > tolerance * scale ||
            dot(cross(c0, c1), c2) == 0.0f)  // a reflection (negative determinant) is still a sphere
            continue;
        float const* vertices = geometry->geom ? static_cast<float const*>(
            rtcGetGeometryBufferData(geometry->geom, RTC_BUFFER_TYPE_VERTEX, 0)) : nullptr;
        std::vector<uint32_t> records;
        for (unsigned prim = 0; prim < unsigned(std::max(0, geometry->vertex_count)); ++prim) {
            Material* material = PrimitiveMaterial(scene, id, geometry, prim, instanced);
            if (!material) continue;
            const auto emission = material->constantEmission();
            if (!emission) continue;
            const float luminance = Luminance(scene.color(), emission->radiance);
            // The sphere Embree intersects: its vertex buffer (centre, radius),
            // in the placement's space.
            if (!(luminance > 0.0f) || !vertices) continue;
            const Float3 center(vertices[4 * prim], vertices[4 * prim + 1], vertices[4 * prim + 2]);
            float radius = vertices[4 * prim + 3];
            const Float3 world(m[0] * center.x() + m[1] * center.y() + m[2] * center.z() + m[3],
                               m[4] * center.x() + m[5] * center.y() + m[6] * center.z() + m[7],
                               m[8] * center.x() + m[9] * center.y() + m[10] * center.z() + m[11]);
            radius *= scale;
            if (!(radius > 0.0f) || !std::isfinite(radius)) continue;
            if (records.empty()) records.assign(size_t(geometry->vertex_count), kNoEmitterSphere);
            records[prim] = uint32_t(table.records.size());
            LightRecord record{};
            record.info.x = kLightSphere;
            record.info.y = kLightGeometric;
            record.info.z = kLightTextureNone;
            record.info.w = 0u;
            record.p0 = F4(world, radius);
            record.radiance = F4(emission->radiance, 0.0f);
            record.lobes = float4(1.0f, 1.0f, 0.0f, 0.0f);
            table.records.push_back(record);
            weights.push_back(double(pi) * luminance * 4.0 * double(pi) * double(radius) * radius);
        }
        if (!records.empty()) table.sphereEmitters.emplace(id, std::move(records));
        if (table.records.size() - first > kMaxEmitterSpheres) break;
    }
    if (table.records.size() - first > kMaxEmitterSpheres) {
        table.records.resize(first);
        weights.resize(firstWeight);
        table.sphereEmitters.clear();
        table.emitterSpheresOverBudget = true;
    }
    table.emitterSpheres = table.records.size() - first;
}

} // namespace light_table_detail

LightShaping SceneLightShaping(prism::SceneLight const& light)
{
    constexpr float pi = 3.14159265358979323846f;
    LightShapingParameters const& p = light.shaping;
    LightShaping s{};
    s.axis = light_table_detail::F3(light.shapingAxis);
    s.xAxis = light_table_detail::F3(light.shapingX);
    s.focus = std::max(0.0f, p.focus);
    s.tint = light_table_detail::F3(p.focusTint);
    const float cutoff = std::clamp(p.coneAngle, 0.0f, 180.0f) * pi / 180.0f;
    s.cutoff = p.coneAngle >= 180.0f ? 4.0f : cutoff;
    s.smoothStart = cutoff * (1.0f - std::clamp(p.coneSoftness, 0.0f, 1.0f));
    s.angleScale = p.iesAngleScale;
    s.iesScale = 0.0f;
    if (p.ies) {
        s.iesScale = p.ies->peak;
        if (p.iesNormalize) s.iesScale = p.ies->mean > 0.0f ? p.ies->peak / p.ies->mean : 0.0f;
        s.profileSize = uint(p.ies->width) | (uint(p.ies->height) << 16u);
    }
    return s;
}

double ShapingPowerFraction(prism::SceneLight const& light, prism::color::ColorManagement const& color)
{
    if (!light.shaping.active || light.shape == prism::LightShape::Distant) return 1.0;
    const LightShaping s = SceneLightShaping(light);
    const bool planar = light.shape == prism::LightShape::Rect || light.shape == prism::LightShape::Disk;
    const float3 normal = light_table_detail::F3(light.normal);
    const float3 yAxis = cross(s.xAxis, s.axis);
    const float3 zAxis = -s.axis;
    constexpr int kTheta = 256, kPhi = 128;
    double shaped = 0.0, total = 0.0;
    for (int t = 0; t < kTheta; ++t) {
        // Uniform in cos(theta) about the local +Z: equal solid angles.
        const float cosTheta = 1.0f - 2.0f * (float(t) + 0.5f) / float(kTheta);
        const float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta));
        for (int f = 0; f < kPhi; ++f) {
            const float phi = 2.0f * 3.14159265358979f * (float(f) + 0.5f) / float(kPhi);
            const float3 e = s.xAxis * (sinTheta * std::cos(phi)) + yAxis * (sinTheta * std::sin(phi)) + zAxis * cosTheta;
            const float weight = planar ? std::max(0.0f, dot(e, normal)) : 1.0f;
            if (!(weight > 0.0f)) continue;
            float3 factor = shapingConeFocus(s, e);
            if (light.shaping.ies) {
                const float2 angles = iesAngles(s, e);
                factor = factor * (light.shaping.ies->sample(angles.x, angles.y) * s.iesScale);
            }
            shaped += double(weight) * light_table_detail::Luminance(color, Color3(factor.x, factor.y, factor.z));
            total += double(weight) * light_table_detail::Luminance(color, Color3(1.0f));
        }
    }
    return total > 0.0 ? shaped / total : 0.0;
}

std::vector<float4> BuildAliasTable(std::vector<double> const& pmf)
{
    const size_t n = pmf.size();
    std::vector<float4> alias(n, float4(1.0f, 0.0f, 0.0f, 0.0f));
    std::vector<double> scaled(n);
    std::vector<uint32_t> smallBin, largeBin;
    for (size_t i = 0; i < n; ++i) {
        scaled[i] = pmf[i] * double(n);
        (scaled[i] < 1.0 ? smallBin : largeBin).push_back(uint32_t(i));
        alias[i].y = asfloat(uint32_t(i));
        alias[i].z = float(pmf[i]);
    }
    while (!smallBin.empty() && !largeBin.empty()) {
        const uint32_t s = smallBin.back();
        smallBin.pop_back();
        const uint32_t l = largeBin.back();
        largeBin.pop_back();
        alias[s].x = float(scaled[s]);
        alias[s].y = asfloat(l);
        scaled[l] -= 1.0 - scaled[s];
        (scaled[l] < 1.0 ? smallBin : largeBin).push_back(l);
    }
    for (uint32_t i : largeBin) alias[i].x = 1.0f;
    for (uint32_t i : smallBin) alias[i].x = 1.0f;
    return alias;
}

void AppendShapingBlocks(LightTable& table, std::vector<prism::SceneLight const*> const& shaped)
{
    if (shaped.empty()) return;
    const size_t base = table.alias.size();
    table.alias.resize(base + 4 * shaped.size());
    std::vector<std::pair<prism::IesProfile const*, uint32_t>> profiles; // grid offsets from base
    for (size_t k = 0; k < shaped.size(); ++k) {
        prism::SceneLight const& light = *shaped[k];
        const LightShaping s = SceneLightShaping(light);
        uint32_t profile = 0u;
        if (light.shaping.ies) {
            auto found = std::find_if(profiles.begin(), profiles.end(),
                                      [&](auto const& p) { return p.first == light.shaping.ies.get(); });
            if (found != profiles.end()) {
                profile = found->second;
            } else {
                profile = uint32_t(table.alias.size() - base);
                profiles.emplace_back(light.shaping.ies.get(), profile);
                // The grid, then the maximum of each row.
                prism::IesProfile const& ies = *light.shaping.ies;
                std::vector<float> values = ies.grid;
                for (int j = 0; j < ies.height; ++j)
                    values.push_back(*std::max_element(ies.grid.begin() + size_t(j) * size_t(ies.width),
                                                       ies.grid.begin() + size_t(j + 1) * size_t(ies.width)));
                const size_t first = table.alias.size();
                table.alias.resize(first + (values.size() + 3) / 4, float4(0.0f));
                for (size_t i = 0; i < values.size(); ++i) {
                    float4& q = table.alias[first + i / 4];
                    (i % 4 == 0 ? q.x : i % 4 == 1 ? q.y : i % 4 == 2 ? q.z : q.w) = values[i];
                }
            }
        }
        float4* block = &table.alias[base + 4 * k];
        block[0] = float4(s.axis, s.focus);
        block[1] = float4(s.xAxis, s.cutoff);
        block[2] = float4(s.tint, s.smoothStart);
        block[3] = float4(s.angleScale, s.iesScale, asfloat(profile), asfloat(s.profileSize));
    }
}

namespace light_table_detail {

// Whether a moving placement's triangles keep their area over the shutter
// (rigid motion without a change of scale).
inline bool KeepsArea(prism::motion::MovingPlacement const& moving)
{
    if (moving.deformed) return false;
    auto const& m = moving.transform.matrices;
    for (size_t k = 1; k < m.size(); ++k)
        if (std::abs(std::abs(m[k].determinant()) - std::abs(m[0].determinant())) >
            1e-9 * std::max(1e-300, std::abs(m[0].determinant())))
            return false;
    return true;
}

// The ratio of a moving triangle's mean area over the shutter to its area
// in its record (its selection weight is its power over the shutter).
inline double MeanAreaRatio(SceneManager& scene, prism::motion::Layer const& layer, int placement,
                            unsigned primitive, float recordArea)
{
    prism::motion::MovingPlacement const* moving = layer.find(placement);
    if (!moving || KeepsArea(*moving) || !(recordArea > 0.0f)) return 1.0;
    const unsigned steps = std::max<unsigned>(
        {2u, unsigned(moving->transform.size()), moving->deformed ? moving->deformed->steps : 2u});
    const unsigned samples = 2 * (steps - 1) + 1;
    double sum = 0.0;
    for (unsigned j = 0; j < samples; ++j) {
        Float3 local[3], world[3];
        if (!MovingTriangle(scene, layer, placement, primitive, false, float(j) / float(samples - 1), local, world))
            return 1.0;
        sum += 0.5 * double(cross(world[1] - world[0], world[2] - world[0]).length());
    }
    return sum / double(samples) / double(recordArea);
}

// LightTable::backgroundLight. Every light as if aimed at the middle of the box around the
// glass, and no nearer than half the box's size; without shadows or linking. `power`: each
// record's, as if it emitted everywhere as in its brightest direction.
inline float BackgroundLight(SceneManager& scene, LightTable const& table, std::vector<double> const& power,
                             float sceneRadius)
{
    constexpr float pi = 3.14159265358979323846f;
    Float3 lower(std::numeric_limits<float>::infinity()), upper = -lower;
    for (auto const& [id, geometry] : scene.placements()) {
        if (scene.disabled_placements.contains(id) || !scene.transmits(id, geometry)) continue;
        std::array<float, 12> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        if (scene.instanced(id) && scene.scene)
            if (RTCGeometry embree = rtcGetGeometry(scene.scene, unsigned(id)))
                rtcGetGeometryTransform(embree, 0.0f, RTC_FORMAT_FLOAT3X4_ROW_MAJOR, m.data());
        const Float3 a = geometry->getBoundingBoxMin(), b = geometry->getBoundingBoxMax();
        for (int corner = 0; corner < 8; ++corner) {
            const Float3 p(corner & 1 ? b.x() : a.x(), corner & 2 ? b.y() : a.y(), corner & 4 ? b.z() : a.z());
            const Float3 world(m[0] * p.x() + m[1] * p.y() + m[2] * p.z() + m[3],
                               m[4] * p.x() + m[5] * p.y() + m[6] * p.z() + m[7],
                               m[8] * p.x() + m[9] * p.y() + m[10] * p.z() + m[11]);
            lower = lower.min(world);
            upper = upper.max(world);
        }
    }
    const Float3 center = 0.5f * (lower + upper);
    const double nearest = 0.5 * double((upper - lower).length());
    double irradiance = 0.0;
    for (size_t i = 0; i < table.records.size(); ++i) {
        LightRecord const& record = table.records[i];
        Float3 position(record.p0.x, record.p0.y, record.p0.z);
        double facing = 1.0;
        if (record.info.x == kLightTriangle) {
            position = (position + Float3(record.u.x, record.u.y, record.u.z) +
                        Float3(record.v.x, record.v.y, record.v.z)) / 3.0f;
            const Float3 to = center - position;
            const float cosine = to.length() > 0.0f
                ? dot(Float3(record.n.x, record.n.y, record.n.z), to) / to.length() : 1.0f;
            facing = record.info.y & kLightTwoSided ? 0.5 * std::abs(cosine) : std::max(0.0f, cosine);
        }
        const double distance = std::max(nearest, double((center - position).length()));
        double share = facing / (pi * distance * distance); // rect, disk and triangle
        if (record.info.x == kLightSphere || record.info.x == kLightPoint) share *= 0.25;
        else if (record.info.x == kLightCylinder) share /= pi;
        else if (record.info.x == kLightDistant) share = 1.0 / (pi * double(sceneRadius) * sceneRadius);
        irradiance += power[i] * share;
    }
    const float dome = scene.environment ? scene.environment->integratedLuminance(scene.color()) : 0.0f;
    const float light = (std::isfinite(dome) ? dome : 0.0f) / (4.0f * pi) + float(irradiance / pi);
    return std::isfinite(light) ? light : 0.0f;
}

// Whether moving lights are left to BSDF sampling (PRISM_MOTION_LIGHTS=bsdf).
inline bool MovingLightsExcluded()
{
    const char* value = std::getenv("PRISM_MOTION_LIGHTS");
    return value && std::string_view(value) == "bsdf";
}

} // namespace light_table_detail

float LightSceneRadius(SceneManager const& scene)
{
    if (!scene.scene) return 1.0f;
    const RTCBounds bounds = scene.sceneBounds();
    const Float3 extent(bounds.upper_x - bounds.lower_x, bounds.upper_y - bounds.lower_y,
                        bounds.upper_z - bounds.lower_z);
    const float r = 0.5f * extent.length();
    return std::isfinite(r) && r > 0.0f ? r : 1.0f;
}

LightSceneBox LightSceneBounds(SceneManager const& scene)
{
    LightSceneBox box;
    if (!scene.scene) return box;
    const RTCBounds bounds = scene.sceneBounds();
    const double low[3] = {bounds.lower_x, bounds.lower_y, bounds.lower_z};
    const double high[3] = {bounds.upper_x, bounds.upper_y, bounds.upper_z};
    double centre[3], half[3], reach = 0.0;
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(low[i]) || !std::isfinite(high[i]) || !(low[i] <= high[i])) return box;
        centre[i] = 0.5 * (low[i] + high[i]);
        half[i] = 0.5 * (high[i] - low[i]);
        reach = std::max({reach, std::abs(low[i]), std::abs(high[i])});
    }
    // Geometry lies on the bounds' faces, and other devices place it a few
    // rounding steps off Embree's: far from the origin those are more than a
    // share of a small scene's size.
    const double margin = 1e-3 * std::hypot(half[0], half[1], half[2]) + 1e-6 * reach;
    for (double& h : half) h += margin;
    const float radius = float(std::hypot(half[0], half[1], half[2]));
    if (!std::isfinite(radius)) return box;
    box.centre = float3(float(centre[0]), float(centre[1]), float(centre[2]));
    box.half = float3(float(half[0]), float(half[1]), float(half[2]));
    box.radius = radius;
    return box;
}

LightTable BuildLightTable(SceneManager& scene, size_t maxEmitterTriangles,
                           std::shared_ptr<const prism::motion::Layer> layer)
{
    using namespace light_table_detail;
    constexpr float pi = 3.14159265358979323846f;
    LightTable table;
    std::unordered_set<int> const* excluded = nullptr;
    const std::shared_ptr<const prism::motion::Layer> held = layer;
    if (layer && MovingLightsExcluded()) {
        excluded = &held->movingIds;
        table.excludesMoving = true;
        layer.reset();
    }
    table.layer = layer;
    // Moving records: (record, entry), and the weight of each record.
    auto moves = [&](int placement) { return layer && layer->find(placement); };

    const float sceneRadius = LightSceneRadius(scene);
    const LightSceneBox sceneBox = LightSceneBounds(scene);

    table.lobes = EnvironmentHasLobes(scene.environment);
    std::vector<double> weights, brightestPower; // the second for BackgroundLight, of the analytic lights
    std::vector<prism::SceneLight const*> shaped; // kLightShaped records, by block
    // UsdLux lights by shape, position and orientation (lights keep their
    // index in scene.lights, which moving lights refer to).
    std::vector<size_t> lightOrder(scene.lights.size());
    for (size_t i = 0; i < lightOrder.size(); ++i) lightOrder[i] = i;
    auto lightKey = [&](size_t i) {
        prism::SceneLight const& light = scene.lights[i];
        auto finite = [](Float3 v) {
            return std::array<float, 3>{CanonicalLightKey::Finite(v.x()), CanonicalLightKey::Finite(v.y()),
                                        CanonicalLightKey::Finite(v.z())};
        };
        return std::make_tuple(int(light.shape), finite(light.position), finite(light.normal),
                               finite(light.axisU), finite(light.axisV), CanonicalLightKey::Finite(light.radius), i);
    };
    std::sort(lightOrder.begin(), lightOrder.end(), [&](size_t a, size_t b) { return lightKey(a) < lightKey(b); });
    std::vector<double> shapingPower(scene.lights.size());
    tbb::parallel_for(size_t(0), shapingPower.size(),
                      [&](size_t i) { shapingPower[i] = ShapingPowerFraction(scene.lights[i], scene.color()); });
    for (size_t lightIndex : lightOrder) {
        prism::SceneLight const& light = scene.lights[lightIndex];
        if (!(Luminance(scene.color(), light.radiance) > 0.0f)) continue;
        table.lobes |= light.diffuse != 1.0f || light.specular != 1.0f;
        LightRecord record{};
        record.lobes = float4(light.diffuse, light.specular, 0.0f, 0.0f);
        record.info.y = (light.cameraVisible ? kLightCameraVisible : 0u);
        record.info.z = kLightTextureNone;
        record.info.w = light.lightLinkBit;
        record.radiance = F4(light.radiance,
            light.shadowLinkBit ? float(std::countr_zero(light.shadowLinkBit) + 1) : 0.0f);
        switch (light.shape) {
        case prism::LightShape::Sphere:
            record.info.x = kLightSphere;
            record.p0 = F4(light.position, light.radius);
            break;
        case prism::LightShape::Point:
            record.info.x = kLightPoint;
            record.p0 = F4(light.position, 0.0f);
            break;
        case prism::LightShape::Rect:
        case prism::LightShape::Disk:
            record.info.x = light.shape == prism::LightShape::Rect ? kLightRect : kLightDisk;
            record.p0 = F4(light.position, 0.0f);
            record.u = F4(light.axisU, 0.0f);
            record.v = F4(light.axisV, light.area);
            record.n = F4(light.normal, 0.0f);
            if (light.texture && light.shape == prism::LightShape::Rect) {
                record.info.y |= kLightTextured;
                record.info.z = uint32_t(table.textures.size());
                table.textures.push_back(light.texture);
            }
            break;
        case prism::LightShape::Cylinder:
            record.info.x = kLightCylinder;
            record.p0 = F4(light.position, 0.0f);
            record.u = F4(light.axisU, 0.0f);
            record.v = F4(light.axisV, light.area);
            break;
        case prism::LightShape::Distant:
            SetDistantLightFields(record, light, sceneBox);
            break;
        }
        if (record.info.x != kLightDistant && record.info.x != kLightPoint && !(light.area > 0.0f)) continue;
        double weight = double(prism::LightPower(light, sceneRadius, scene.color()));
        double brightest = weight; // the cone and the focus take nothing from it
        // A moving light's selection weight is its power at the frame time:
        // its motion is rigid (MoveAnalyticRecord).
        if (layer && layer->lights.contains(lightIndex)) {
            LightTable::MovingRecord moving;
            moving.record = uint32_t(table.records.size());
            moving.light = lightIndex;
            if (light.shaping.active && record.info.x != kLightDistant) moving.shaping = int32_t(shaped.size());
            table.moving.push_back(moving);
        }
        if (light.shaping.active && record.info.x != kLightDistant) {
            record.info.y |= kLightShaped;
            record.lobes.z = asfloat(uint32_t(shaped.size()));
            shaped.push_back(&light);
            weight *= shapingPower[lightIndex];
            if (light.shaping.ies) brightest *= SceneLightShaping(light).iesScale;
        }
        table.records.push_back(record);
        weights.push_back(std::max(1e-12, weight));
        brightestPower.push_back(brightest);
    }
    table.analyticCount = uint32_t(table.records.size());
    // Every ray tests every analytic light (PathTracer::crossedLights).
    if (table.analyticCount > kManyAnalyticLights)
        prism::logging::Current().warnOnce("lights", "manyAnalyticLights", std::format(
            "the scene has {} lights, counting each instance of a light in a prototype; every ray tests all of them, "
            "so render time grows with their number", table.analyticCount));
    // Emissive spheres count as analytic lights (spatial selection, every
    // light at the first hit) while there are few; beyond, they follow the
    // analytic lights as their own block, selected by power, so the loops
    // over the analytic lights at every vertex and segment stay short.
    if (scene.emissiveSphereNee) {
        AddEmitterSpheres(scene, table, weights, excluded, moves);
        if (table.records.size() <= kMaxAnalyticEmitterSpheres) table.analyticCount = uint32_t(table.records.size());
    }

    // Constant-emission triangles, placements in canonical order (by the
    // world position of their first emitting triangle's first vertex and
    // their emitting triangle count).
    std::vector<int> placements;
    for (auto const& [id, geometry] : scene.placements()) {
        if (!geometry || scene.disabled_placements.contains(id)) continue;
        if (excluded && excluded->contains(id)) continue;
        if (geometry->type != RTC_GEOMETRY_TYPE_TRIANGLE) continue;
        bool emits = false;
        ForEachPlacementMaterial(scene, id, geometry, [&](Material* material) {
            if (material && material->constantEmission()) emits = true;
        });
        if (emits) placements.push_back(id);
    }
    std::sort(placements.begin(), placements.end());

    struct ConstantTriangle {
        Float3 p[3];
        Material* material;
        ConstantEmission emission;
        int placement;
        unsigned primitive;
        bool swapped;
    };
    std::vector<ConstantTriangle> triangles;
    for (int id : placements) {
        Geometry* geometry = scene.placedGeometry(id);
        const bool instanced = scene.instanced(id);
        std::array<float, 12> transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        if (instanced && scene.scene)
            if (RTCGeometry embree = rtcGetGeometry(scene.scene, unsigned(id)))
                rtcGetGeometryTransform(embree, 0.0f, RTC_FORMAT_FLOAT3X4_ROW_MAJOR, transform.data());
        auto world = [&](float const* v) {
            return Float3(transform[0] * v[0] + transform[1] * v[1] + transform[2] * v[2] + transform[3],
                          transform[4] * v[0] + transform[5] * v[1] + transform[6] * v[2] + transform[7],
                          transform[8] * v[0] + transform[9] * v[1] + transform[10] * v[2] + transform[11]);
        };
        bool flip = false;
        if (auto const* placed = scene.placementTransform(id)) flip = placed->flipOrientation;
        float const* vertices = geometry->geom ? static_cast<float const*>(
            rtcGetGeometryBufferData(geometry->geom, RTC_BUFFER_TYPE_VERTEX, 0)) : nullptr;
        auto add = [&](unsigned primitive, float const* a, float const* b, float const* c) {
            Material* material = PrimitiveMaterial(scene, id, geometry, primitive, instanced);
            if (!material) return;
            const auto emission = material->constantEmission();
            if (!emission) return;
            ConstantTriangle t{{world(a), world(b), world(c)}, material, *emission, id, primitive, flip};
            if (flip) std::swap(t.p[1], t.p[2]);
            triangles.push_back(t);
        };
        if (geometry->type == RTC_GEOMETRY_TYPE_TRIANGLE) {
            auto* mesh = dynamic_cast<Mesh*>(geometry);
            if (!mesh) continue;
            const size_t count = mesh->indices.size() / 3;
            std::vector<float> local;
            if (!vertices) {
                local.resize(mesh->vertices.size() * 3);
                for (size_t v = 0; v < mesh->vertices.size(); ++v) {
                    local[3 * v] = mesh->vertices[v].x();
                    local[3 * v + 1] = mesh->vertices[v].y();
                    local[3 * v + 2] = mesh->vertices[v].z();
                }
                vertices = local.data();
            }
            for (size_t i = 0; i < count; ++i) {
                const unsigned* idx = &mesh->indices[3 * i];
                add(unsigned(i), vertices + 3 * idx[0], vertices + 3 * idx[1], vertices + 3 * idx[2]);
            }
        }
        if (triangles.size() > maxEmitterTriangles) break;
    }
    if (triangles.size() > maxEmitterTriangles) {
        table.emittersOverBudget = true;
        triangles.clear();
    }
    {
        // Placements are contiguous runs of `triangles`: order the runs.
        std::vector<std::pair<CanonicalLightKey, std::pair<size_t, size_t>>> runs;
        for (size_t begin = 0; begin < triangles.size();) {
            size_t end = begin + 1;
            while (end < triangles.size() && triangles[end].placement == triangles[begin].placement) ++end;
            runs.push_back({CanonicalLightKey(triangles[begin].p[0], end - begin, triangles[begin].placement),
                            {begin, end}});
            begin = end;
        }
        std::sort(runs.begin(), runs.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
        std::vector<ConstantTriangle> ordered;
        ordered.reserve(triangles.size());
        for (auto const& run : runs)
            ordered.insert(ordered.end(), triangles.begin() + std::ptrdiff_t(run.second.first),
                           triangles.begin() + std::ptrdiff_t(run.second.second));
        triangles = std::move(ordered);
    }
    for (ConstantTriangle const& t : triangles) {
        const Float3 n = cross(t.p[1] - t.p[0], t.p[2] - t.p[0]);
        const float area = 0.5f * n.length();
        const float luminance = Luminance(scene.color(), t.emission.radiance);
        if (!(area > 0.0f) || !(luminance > 0.0f)) continue;
        LightRecord record{};
        record.info.x = kLightTriangle;
        record.info.y = t.emission.twoSided ? kLightTwoSided : 0u;
        record.info.z = kLightTextureNone;
        record.info.w = ~0u;
        record.p0 = F4(t.p[0], 0.0f);
        record.u = F4(t.p[1], 0.0f);
        record.v = F4(t.p[2], area);
        record.n = F4(n.normalize(), 0.0f);
        record.radiance = F4(t.emission.radiance, 0.0f);
        record.lobes = float4(1.0f, 1.0f, 0.0f, 0.0f);
        double ratio = 1.0;
        if (moves(t.placement)) {
            table.moving.push_back({uint32_t(table.records.size()), t.placement, t.primitive, t.swapped, 0, -1});
            ratio = MeanAreaRatio(scene, *layer, t.placement, t.primitive, area);
        }
        table.records.push_back(record);
        weights.push_back(double(pi) * luminance * area * (t.emission.twoSided ? 2.0 : 1.0) * ratio);
        table.emitters[t.material].twoSided = t.emission.twoSided;
    }
    const size_t varyingFirst = table.records.size();
    AddVaryingEmitters(scene, table, weights, excluded);
    for (size_t i = varyingFirst; i < table.records.size(); ++i) {
        LightRecord const& record = table.records[i];
        const int placement = int(asuint(record.p0.w));
        if (!moves(placement)) continue;
        table.moving.push_back({uint32_t(i), placement, record.info.z,
                                (record.info.y & kLightSwappedVertices) != 0u, 0, -1});
        weights[i] *= MeanAreaRatio(scene, *layer, placement, record.info.z, record.v.w);
    }
    table.emitterTriangles = table.records.size() - table.analyticCount;
    if (table.emitterSpheres > 0 && table.emitterSpheres <= table.emitterTriangles &&
        table.records[table.analyticCount].info.x == kLightSphere)
        table.emitterTriangles -= table.emitterSpheres; // the spheres' own block after the analytic lights
    if (scene.transparentBackground()) {
        std::vector<double> power = weights;
        std::copy(brightestPower.begin(), brightestPower.end(), power.begin());
        table.backgroundLight = BackgroundLight(scene, table, power, sceneRadius);
    }
    if (table.records.empty()) return table;

    // The dome competes by its power through a disk of the scene's size.
    double domeWeight = 0.0;
    if (scene.environment) {
        const float integral = scene.environment->integratedLuminance(scene.color());
        if (std::isfinite(integral) && integral > 0.0f)
            domeWeight = double(integral) * pi * sceneRadius * sceneRadius;
    }
    weights.push_back(domeWeight);

    double total = 0.0;
    for (double w : weights) total += w;
    const size_t n = weights.size();
    std::vector<double> pmf(n);
    for (size_t i = 0; i < n; ++i) pmf[i] = total > 0.0 ? weights[i] / total : 1.0 / double(n);
    for (size_t i = 0; i < table.records.size(); ++i) table.records[i].n.w = float(pmf[i]);
    for (auto& [material, emitter] : table.emitters) {
        const auto emission = material->constantEmission();
        const double perArea = double(pi) * Luminance(scene.color(), emission->radiance) *
            (emitter.twoSided ? 2.0 : 1.0);
        emitter.pdfArea = total > 0.0 ? float(perArea / total) : 0.0f;
    }
    // Per-primitive densities of the varying emitters (negative: front face only).
    for (size_t i = varyingFirst; i < table.records.size(); ++i) {
        LightRecord const& record = table.records[i];
        if (moves(int(asuint(record.p0.w)))) continue;  // movingEmitters
        auto& densities = table.varyingEmitters[int(asuint(record.p0.w))];
        if (densities.empty()) {
            Geometry* geometry = scene.placedGeometry(int(asuint(record.p0.w)));
            auto* mesh = dynamic_cast<Mesh*>(geometry);
            densities.assign(mesh ? mesh->indices.size() / 3 : 0, 0.0f);
        }
        if (record.info.z >= densities.size()) continue;
        const float density = float(pmf[i] / double(record.v.w));
        densities[record.info.z] = (record.info.y & kLightTwoSided) != 0u ? density : -density;
    }

    table.alias = BuildAliasTable(pmf);
    // The dome's share of the table (the light selection one entry per vertex
    // would use; prism:paths:separateDome samples the dome besides it).
    if (prism::logging::Debug("lights"))
        std::cerr << std::format("PrismRT lights: {} records, dome share {:.6g}, scene radius {:.4g}\n",
                                 table.records.size(), pmf.back(), sceneRadius);
    AppendShapingBlocks(table, shaped);
    // prism:paths:separateDome: the alias table of the records alone, their
    // probabilities conditioned on not choosing the dome, after everything
    // else; its offset in the dome's entry (w, 0: none). Not with moving
    // lights, whose probabilities change with time (MovedAliasEntry).
    if (domeWeight > 0.0 && pmf.back() < 1.0 && table.moving.empty()) {
        const double nonDome = 1.0 - pmf.back();
        std::vector<double> conditional(table.records.size());
        for (size_t i = 0; i < conditional.size(); ++i) conditional[i] = pmf[i] / nonDome;
        const std::vector<float4> block = BuildAliasTable(conditional);
        const uint32_t offset = uint32_t(table.alias.size());
        table.alias.insert(table.alias.end(), block.begin(), block.end());
        table.alias[table.records.size()].w = asfloat(offset);
    }
    if (!table.moving.empty()) {
        table.movingOf.assign(table.records.size(), -1);
        for (size_t m = 0; m < table.moving.size(); ++m) {
            LightTable::MovingRecord const& moving = table.moving[m];
            table.movingOf[moving.record] = int32_t(m);
            if (moving.shaping >= 0) {
                if (table.movingShaping.empty()) table.movingShaping.assign(shaped.size(), -1);
                table.movingShaping[size_t(moving.shaping)] = int32_t(m);
            }
            if (moving.placement < 0) continue;
            auto& records = table.movingEmitters[moving.placement];
            if (records.empty()) {
                auto* mesh = dynamic_cast<Mesh*>(scene.placedGeometry(moving.placement));
                records.assign(mesh ? mesh->indices.size() / 3 : 0, ~0u);
            }
            if (moving.primitive < records.size()) records[moving.primitive] = moving.record;
        }
    }
    return table;
}

LightTable BuildCpuLightTable(SceneManager& scene, std::shared_ptr<const prism::motion::Layer> layer)
{
    return BuildLightTable(scene, kMaxEmitterTriangles, std::move(layer));
}

} // namespace prism::device
