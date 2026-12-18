// The light table build (light_table.h): analytic lights, emissive spheres
// and constant-emission triangles, light shaping and the alias tables. In its
// own translation unit, away from the render loop (cpu_device.cpp), whose
// code generation the build's large code otherwise affects.

#include "light_table.h"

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
    bool varying = false;
    for (auto const& [id, geometry] : scene.geometry) {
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
    for (auto const& [id, geometry] : scene.geometry) {
        if (!geometry || scene.disabled_placements.contains(id) || geometry->type != RTC_GEOMETRY_TYPE_SPHERE_POINT)
            continue;
        if ((excluded && excluded->contains(id)) || moves(id)) continue;
        std::array<float, 12> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        if (scene.intersection_geometry.contains(id) && scene.scene)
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
        Geometry* geometry = scene.geometry.at(id);
        if (auto placement = scene.placement_transforms.find(id);
            placement != scene.placement_transforms.end() && placement->second.flipOrientation)
            continue;
        const bool instanced = scene.intersection_geometry.contains(id);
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

// Whether moving lights are left to BSDF sampling (PRISM_MOTION_LIGHTS=bsdf).
inline bool MovingLightsExcluded()
{
    const char* value = std::getenv("PRISM_MOTION_LIGHTS");
    return value && std::string_view(value) == "bsdf";
}

} // namespace light_table_detail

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

    float sceneRadius = 1.0f;
    if (scene.scene) {
        RTCBounds bounds{};
        rtcGetSceneBounds(scene.scene, &bounds);
        const Float3 extent(bounds.upper_x - bounds.lower_x, bounds.upper_y - bounds.lower_y,
                            bounds.upper_z - bounds.lower_z);
        const float r = 0.5f * extent.length();
        if (std::isfinite(r) && r > 0.0f) sceneRadius = r;
    }

    table.lobes = EnvironmentHasLobes(scene.environment);
    std::vector<double> weights;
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
            SetDistantLightFields(record, light);
            break;
        }
        if (record.info.x != kLightDistant && record.info.x != kLightPoint && !(light.area > 0.0f)) continue;
        double weight = double(prism::LightPower(light, sceneRadius, scene.color()));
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
            weight *= ShapingPowerFraction(light, scene.color());
        }
        table.records.push_back(record);
        weights.push_back(std::max(1e-12, weight));
    }
    table.analyticCount = uint32_t(table.records.size());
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
    for (auto const& [id, geometry] : scene.geometry) {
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
        Geometry* geometry = scene.geometry.at(id);
        const bool instanced = scene.intersection_geometry.contains(id);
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
        if (auto placement = scene.placement_transforms.find(id); placement != scene.placement_transforms.end())
            flip = placement->second.flipOrientation;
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
    if (table.records.empty()) {
        BuildPreviewLights(table, scene);
        return table;
    }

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
            Geometry* geometry = scene.geometry.at(int(asuint(record.p0.w)));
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
                auto* mesh = dynamic_cast<Mesh*>(scene.geometry.at(moving.placement));
                records.assign(mesh ? mesh->indices.size() / 3 : 0, ~0u);
            }
            if (moving.primitive < records.size()) records[moving.primitive] = moving.record;
        }
    }
    BuildPreviewLights(table, scene);
    return table;
}

void BuildPreviewLights(LightTable& table, SceneManager& scene)
{
    using namespace light_table_detail;
    constexpr float pi = 3.14159265358979323846f;
    table.preview.clear();
    table.previewPoints.clear();
    auto add = [&](LightRecord record, float scale, float2 point) {
        record.radiance.x *= scale;
        record.radiance.y *= scale;
        record.radiance.z *= scale;
        table.preview.push_back(record);
        table.previewPoints.push_back(float4(point.x, point.y, 0.0f, 0.0f));
    };
    // Analytic lights and triangles of constant emission, brightest first
    // (their selection probabilities n.w follow their power).
    std::vector<uint32_t> analytic, triangles;
    for (uint32_t i = 0; i < table.records.size(); ++i) {
        LightRecord const& record = table.records[i];
        if (record.info.x == kLightTriangle) {
            if ((record.info.y & kLightVaryingEmission) == 0u) triangles.push_back(i);
        } else {
            analytic.push_back(i);
        }
    }
    auto brighter = [&](uint32_t a, uint32_t b) {
        return table.records[a].n.w != table.records[b].n.w ? table.records[a].n.w > table.records[b].n.w : a < b;
    };
    std::stable_sort(analytic.begin(), analytic.end(), brighter);
    std::stable_sort(triangles.begin(), triangles.end(), brighter);
    size_t analyticRecords = 0, gridLights = 0;
    for (uint32_t i : analytic) {
        if (analyticRecords >= kPreviewAnalyticRecords) break;
        LightRecord const& record = table.records[i];
        const uint type = record.info.x;
        const bool area = type == kLightRect || type == kLightDisk || type == kLightCylinder;
        if (area && gridLights < kPreviewGridLights && analyticRecords + 4 <= kPreviewAnalyticRecords) {
            for (int k = 0; k < 4; ++k)
                add(record, 0.25f, float2(k % 2 == 0 ? 0.25f : 0.75f, k < 2 ? 0.25f : 0.75f));
            analyticRecords += 4;
            ++gridLights;
        } else {
            // The centre (sphere; rect, disk and cylinder past the grid ones),
            // the axis (distant).
            add(record, 1.0f, area ? float2(0.5f, 0.5f) : float2(0.0f, 0.0f));
            ++analyticRecords;
        }
    }
    double allTriangles = 0.0, chosen = 0.0;
    for (uint32_t i : triangles) allTriangles += double(table.records[i].n.w);
    if (triangles.size() > kPreviewEmitterTriangles) triangles.resize(kPreviewEmitterTriangles);
    for (uint32_t i : triangles) chosen += double(table.records[i].n.w);
    const float triangleScale = chosen > 0.0 ? float(allTriangles / chosen) : 1.0f;
    for (uint32_t i : triangles) add(table.records[i], triangleScale, float2(4.0f / 9.0f, 0.5f)); // centroid

    // The dome: a median-cut split of a coarse latitude-longitude map.
    if (!scene.environment) return;
    constexpr int W = 64, H = 32;
    const float cellPhi = 2.0f * pi / float(W), cellTheta = pi / float(H);
    std::vector<Color3> radiance(size_t(W) * H);
    std::vector<double> energy(size_t(W) * H);
    std::vector<Float3> direction(size_t(W) * H);
    double total = 0.0;
    for (int j = 0; j < H; ++j) {
        const float theta = (float(j) + 0.5f) * cellTheta;
        const float solid = std::sin(theta) * cellTheta * cellPhi;
        for (int i = 0; i < W; ++i) {
            const float phi = (float(i) + 0.5f) * cellPhi;
            const Float3 d(std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi));
            Color3 c = scene.environment->radiance(d, prism::DirectionFootprint{cellTheta, scene.textureFiltering});
            if (!(isFinite(c.x()) && isFinite(c.y()) && isFinite(c.z()))) c = Color3(0.0f);
            c = Color3(std::max(0.0f, c.x()), std::max(0.0f, c.y()), std::max(0.0f, c.z()));
            c = solid * c;
            const size_t index = size_t(j) * W + i;
            radiance[index] = c;
            direction[index] = d;
            energy[index] = double(Luminance(scene.color(), c));
            total += energy[index];
        }
    }
    if (!(total > 0.0)) return;
    struct Region { int i0, i1, j0, j1; };
    std::vector<Region> regions{{0, W, 0, H}};
    for (int level = 0; level < kPreviewDomeLevels; ++level) {
        std::vector<Region> next;
        for (Region const& r : regions) {
            // Along the longer side (longitude scaled by the sine of the
            // middle latitude), at the median of the region's energy.
            const float midTheta = 0.5f * float(r.j0 + r.j1) * cellTheta;
            const bool alongPhi = float(r.i1 - r.i0) * cellPhi * std::sin(midTheta) >= float(r.j1 - r.j0) * cellTheta;
            const int n = alongPhi ? r.i1 - r.i0 : r.j1 - r.j0;
            if (n < 2) {
                next.push_back(r);
                continue;
            }
            std::vector<double> line(size_t(n), 0.0);
            double sum = 0.0;
            for (int j = r.j0; j < r.j1; ++j)
                for (int i = r.i0; i < r.i1; ++i) {
                    const double e = energy[size_t(j) * W + i];
                    line[size_t(alongPhi ? i - r.i0 : j - r.j0)] += e;
                    sum += e;
                }
            int cut = n / 2;
            if (sum > 0.0) {
                double running = 0.0;
                cut = n - 1;
                for (int k = 0; k < n - 1; ++k) {
                    running += line[size_t(k)];
                    if (running >= 0.5 * sum) {
                        cut = k + 1;
                        break;
                    }
                }
            }
            if (alongPhi) {
                next.push_back({r.i0, r.i0 + cut, r.j0, r.j1});
                next.push_back({r.i0 + cut, r.i1, r.j0, r.j1});
            } else {
                next.push_back({r.i0, r.i1, r.j0, r.j0 + cut});
                next.push_back({r.i0, r.i1, r.j0 + cut, r.j1});
            }
        }
        regions = std::move(next);
    }
    const float diffuse = scene.environment->diffuseFactor;
    size_t first = table.preview.size(), brightest = first;
    double brightestEnergy = -1.0;
    for (Region const& r : regions) {
        Color3 sum(0.0f);
        double weight = 0.0;
        Float3 mean(0.0f);
        for (int j = r.j0; j < r.j1; ++j)
            for (int i = r.i0; i < r.i1; ++i) {
                const size_t index = size_t(j) * W + i;
                sum = sum + radiance[index];
                weight += energy[index];
                mean = mean + float(energy[index]) * direction[index];
            }
        if (!(weight > 0.0)) continue;
        mean = float(1.0 / weight) * mean;
        const float length = mean.length();
        if (!(length > 0.0f)) continue;
        const Float3 toward = mean / length;
        LightRecord record{};
        record.info = uint4{kLightDistant, kLightPreviewUnshadowed, kLightTextureNone, 0u};
        record.n = float4(-toward.x(), -toward.y(), -toward.z(), 0.0f); // the direction the light travels
        record.u = float4(0.0f, 0.0f, 0.0f, 1.0f);                      // parallel: a delta light
        const Color3 irradiance = (length * diffuse) * sum;
        record.radiance = float4(irradiance.x(), irradiance.y(), irradiance.z(), 0.0f);
        record.lobes = float4(1.0f, 0.0f, 0.0f, 0.0f); // diffuse lobes only
        if (weight > brightestEnergy) {
            brightestEnergy = weight;
            brightest = table.preview.size();
        }
        add(record, 1.0f, float2(0.0f, 0.0f));
    }
    if (brightest < table.preview.size() && brightest >= first) table.preview[brightest].info.y &= ~kLightPreviewUnshadowed;
}

LightTable BuildCpuLightTable(SceneManager& scene, std::shared_ptr<const prism::motion::Layer> layer)
{
    return BuildLightTable(scene, kMaxEmitterTriangles, std::move(layer));
}

} // namespace prism::device
