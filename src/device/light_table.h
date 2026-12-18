#pragma once

// The light table of a scene (shaders/integrator/lights.h): its analytic
// lights, the triangles of emissive materials, and the dome, with a
// power-proportional alias table for next-event estimation. Built once per
// scene change by each device.
//
// Triangles of constant emission (Material::constantEmission) are selected by
// their power. Those of varying emission (Material::variesEmission: textures,
// primvars, cutouts, directional EDFs) by an estimate of it: their emission
// is evaluated through the material at stratified points (the CPU MDL code),
// and each triangle's average radiance times its area, with a floor of a
// fraction of its material's mean, is its weight. The light sample evaluates
// the true emission at the sampled point, so the estimate only shapes the
// noise; BSDF hits weight these triangles by their own density
// (LightTable::varyingEmitters).

#include "integrator/cpp/hlsl_math.h"
#include "renderer/logger.h"
#include "integrator/lights.h"
#include "scene/scene_manager.h"
#include "color/color_management.h"

#include "core/load_profile.h"
#include "core/internal_export.h"
#include "device/emitter_triangles.h"

#include <tbb/parallel_for.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <format>
#include <iostream>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace prism::device {

struct LightTable {
    std::vector<LightRecord> records;      // analytic lights first
    uint32_t analyticCount = 0;
    // records.size() + 1 entries (the last: the dome); empty without records.
    // After them, the shaping blocks of kLightShaped lights and their IES
    // grids (LightShaping in shaders/integrator/light_shaping.h).
    std::vector<float4> alias;
    std::vector<std::shared_ptr<Texture<Color3>>> textures; // LightRecord.info.z
    struct Emitter {
        float pdfArea = 0.0f;   // selection density per unit area
        bool twoSided = false;
    };
    std::unordered_map<const Material*, Emitter> emitters;
    size_t emitterTriangles = 0;
    bool emittersOverBudget = false;
    // Triangles of varying emission, by placement: the selection density per
    // unit area of each primitive, negative when only its front face emits,
    // 0 for primitives next-event estimation does not sample.
    std::unordered_map<int, std::vector<float>> varyingEmitters;
    // Emissive analytic spheres (kLightGeometric records), by placement: the
    // record of each primitive (kNoEmitterSphere: none).
    std::unordered_map<int, std::vector<uint32_t>> sphereEmitters;
    size_t emitterSpheres = 0;
    bool emitterSpheresOverBudget = false;
    size_t varyingEmitterTriangles = 0;   // their records (part of emitterTriangles)
    size_t emissionEvaluations = 0;       // emission evaluations of the estimate
    double emissionEstimateSeconds = 0.0;
    bool varyingEmittersOverBudget = false;
    // Some light or dome has UsdLux diffuse or specular multipliers other
    // than 1 (the integrator's light lobes).
    bool lobes = false;
    // The caustic pass (CausticPassSceneEnabled, shaders/integrator/caustic.h):
    // the alias table over the lights it traces light paths from, their
    // probabilities n.w over causticMass (z the entry's probability, w its
    // record's index as float bits), and causticMass, the total n.w of those
    // lights. Empty when the pass is not used.
    std::vector<float4> causticAlias;
    float causticMass = 0.0f;

    // Motion blur (docs/motion_blur.md): the table of a
    // blurring render keeps moving emitters and lights that move, placed at
    // a ray's time by MovedLightRecord (their records hold their pose at the
    // frame time, and the selection probability over the shutter). Empty
    // without motion.
    struct MovingRecord {
        uint32_t record = 0;
        int placement = -1;       // a triangle's placement; -1: an analytic light
        unsigned primitive = 0;
        bool swapped = false;     // the record's second and third vertex swapped
        size_t light = 0;         // an analytic light's index (SceneManager::lights)
        int32_t shaping = -1;     // its shaping block (kLightShaped)
    };
    std::vector<MovingRecord> moving;
    std::vector<int32_t> movingOf;       // per record: its entry of `moving`, or -1 (empty: nothing moves)
    std::vector<int32_t> movingShaping;  // per shaping block: its entry of `moving`, or -1 (empty: none)
    // The records of each moving emissive placement, per primitive (~0u:
    // none): a BSDF hit's density is the record's at the hit's time.
    std::unordered_map<int, std::vector<uint32_t>> movingEmitters;
    std::shared_ptr<const prism::motion::Layer> layer;
    // PRISM_MOTION_LIGHTS=bsdf (diagnostics): moving emitters are left to
    // BSDF sampling and lights stay at the frame time.
    bool excludesMoving = false;
    // The approximate preview's lights (PathTracer::approx; BuildPreviewLights):
    // records sampled at the fixed points of previewPoints (xy), each weighing
    // its share in its radiance.
    std::vector<LightRecord> preview;
    std::vector<float4> previewPoints;
};

// The approximate preview's lights, deterministic and few (each vertex
// connects to all of them, so at most kPreviewAnalyticRecords +
// kPreviewEmitterTriangles + 2^kPreviewDomeLevels):
// - the analytic lights, brightest first, as up to kPreviewAnalyticRecords
//   records: point, distant and sphere lights at their centre or axis, rect,
//   disk and cylinder lights at a fixed 2x2 grid of sample points, a quarter
//   each, for the kPreviewGridLights brightest of them and at their centre
//   for the others; the dimmest lights past the budget are left out;
// - the kPreviewEmitterTriangles brightest triangles of constant emission at
//   their centroid, scaled by the power of all of them over theirs;
// - the dome as kPreviewDomeDirections distant lights from a median-cut split
//   of a coarse map of it: each region's radiance integrated over its solid
//   angle and scaled by the length of its mean direction (a Lambertian
//   surface then receives about the region's irradiance), for diffuse lobes
//   only (lobes.y 0; the preview adds the glossy part along the BSDF sample),
//   without shadow rays but for the brightest (kLightPreviewUnshadowed).
// Varying emitters are left out.
constexpr size_t kPreviewAnalyticRecords = 16;
constexpr size_t kPreviewGridLights = 2;
constexpr size_t kPreviewEmitterTriangles = 8;
constexpr int kPreviewDomeLevels = 3; // 2^3 directions
PRISM_INTERNAL_API void BuildPreviewLights(LightTable& table, SceneManager& scene);

// Emissive triangles beyond this many are left to BSDF sampling.
constexpr size_t kMaxEmitterTriangles = size_t(1) << 22;
// Emissive analytic spheres beyond this many are left to BSDF sampling (the
// spatial light selection loops over the analytic records).
constexpr size_t kMaxEmitterSpheres = size_t(1) << 16;
// Analytic lights and emissive spheres together up to this many: the spheres
// join the analytic lights (PathTracer::kMaxSpatialLights).
constexpr size_t kMaxAnalyticEmitterSpheres = 64;
// Triangles of varying emission beyond this many are left to BSDF sampling
// (a record is 112 bytes). PRISM_MAX_VARYING_EMITTER_TRIANGLES lowers the
// limit for tests of what counts against it.
size_t MaxVaryingEmitterTriangles();
// Emission evaluations of the estimate: k x k stratified points per triangle,
// k from 4 down to 1 as the triangle count grows.
constexpr size_t kEmissionEvaluationBudget = size_t(1) << 22;
// A triangle whose estimate is not zero weighs at least this fraction of its
// material's mean radiance on that placement (dark-on-average texels, and
// bright ones the estimate missed, stay reachable).
constexpr float kVaryingEmitterFloor = 0.1f;
// Material groups whose emission is zero at the centres of this many of their
// triangles (spread over the group) are taken as not emitting.
constexpr size_t kEmissionProbeTriangles = 64;

namespace light_table_detail {

// Luminance in the scene's working space (SceneManager::color).
inline float Luminance(prism::color::ColorManagement const& color, Color3 const& c)
{
    const float l = color.Luminance(c);
    return std::isfinite(l) ? std::max(0.0f, l) : 0.0f;
}

inline float3 F3(Float3 const& v) { return float3(v.x(), v.y(), v.z()); }

inline float4 F4(Float3 const& v, float w) { return float4(v.x(), v.y(), v.z(), w); }

// The record fields of a distant light: the direction it travels, and its cone as 1 - cos of the half
// angle (u.x) next to the cosine (u.w); the shaders use the former, which keeps a narrow cone's solid
// angle exact.
inline void SetDistantLightFields(LightRecord& record, prism::SceneLight const& light)
{
    record.info.x = kLightDistant;
    record.u = float4(light.oneMinusCosHalfAngle, 0.0f, 0.0f, light.cosHalfAngle);
    record.n = F4(light.normal.normalize(), 0.0f);
}

// ── Motion (docs/motion_blur.md)

// The transform of the moving placement (or analytic light: -2 - its index)
// a path last placed (a path has one time): its light samples and hits on
// one light interpolate it once.
struct PlacementAtTime {
    int placement = -1;
    prism::Matrix4d matrix;
};

// An analytic moving light's relative transform at `time`, through `cache`.
inline prism::Matrix4d LightAt(prism::motion::MovingLight const& light, size_t index, float time,
                               PlacementAtTime* cache)
{
    const int key = -2 - int(index);
    if (cache && cache->placement == key) return cache->matrix;
    const prism::Matrix4d m = light.relative.at(time);
    if (cache) {
        cache->placement = key;
        cache->matrix = m;
    }
    return m;
}

// A moving placement's triangle at Embree time `time` of its layer: its
// vertices in its prototype's space (`local`, the deformed steps' when it
// deforms) and in world space in the light record's order (`world`, the
// second and third swapped when `swapped`). False when it is not one.
// `cache`: the path's (for one time only).
inline bool MovingTriangle(SceneManager& scene, prism::motion::Layer const& layer, int placement,
                           unsigned primitive, bool swapped, float time, Float3 local[3], Float3 world[3],
                           PlacementAtTime* cache = nullptr)
{
    auto found = scene.geometry.find(placement);
    if (found == scene.geometry.end() || !found->second) return false;
    auto* mesh = dynamic_cast<Mesh*>(found->second);
    if (!mesh || 3 * size_t(primitive) + 2 >= mesh->indices.size()) return false;
    prism::motion::MovingPlacement const* moving = layer.find(placement);
    unsigned const* idx = &mesh->indices[3 * size_t(primitive)];
    if (moving && moving->deformed && !moving->deformed->spheres) {
        prism::motion::DeformedSteps const& d = *moving->deformed;
        size_t k = 0;
        float f = 0.0f;
        prism::motion::StepWeights(d.steps, time, &k, &f);
        float const* a = d.positions(unsigned(k));
        float const* b = d.positions(unsigned(std::min<size_t>(k + 1, d.steps - 1)));
        if (!a || !b) return false;
        for (int c = 0; c < 3; ++c) {
            float const* pa = a + 3 * size_t(idx[c]);
            float const* pb = b + 3 * size_t(idx[c]);
            local[c] = Float3(pa[0] + f * (pb[0] - pa[0]), pa[1] + f * (pb[1] - pa[1]), pa[2] + f * (pb[2] - pa[2]));
        }
    } else {
        float const* v = found->second->geom ? static_cast<float const*>(
            rtcGetGeometryBufferData(found->second->geom, RTC_BUFFER_TYPE_VERTEX, 0)) : nullptr;
        for (int c = 0; c < 3; ++c)
            local[c] = v ? Float3(v[3 * size_t(idx[c])], v[3 * size_t(idx[c]) + 1], v[3 * size_t(idx[c]) + 2])
                         : mesh->vertices[idx[c]];
    }
    if (moving && !moving->transform.empty()) {
        prism::Matrix4d m;
        if (cache && cache->placement == placement) {
            m = cache->matrix;
        } else {
            m = moving->transformAt(time);
            if (cache) {
                cache->placement = placement;
                cache->matrix = m;
            }
        }
        for (int c = 0; c < 3; ++c) {
            const prism::Vec3d p = m.transform(prism::Vec3d(local[c].x(), local[c].y(), local[c].z()));
            world[c] = Float3(float(p[0]), float(p[1]), float(p[2]));
        }
    } else {
        for (int c = 0; c < 3; ++c) world[c] = local[c];
    }
    if (swapped) std::swap(world[1], world[2]);
    return true;
}

// An analytic light's record moved by `relative` (its world transform at a
// time after the inverse of its static one; row vectors).
inline LightRecord MoveAnalyticRecord(LightRecord record, prism::Matrix4d const& relative)
{
    auto point = [&](float4 v) {
        const prism::Vec3d p = relative.transform(prism::Vec3d(v.x, v.y, v.z));
        return float4(float(p[0]), float(p[1]), float(p[2]), v.w);
    };
    auto direction = [&](float4 v) {
        const prism::Vec3d d = relative.transformDir(prism::Vec3d(v.x, v.y, v.z));
        return float4(float(d[0]), float(d[1]), float(d[2]), v.w);
    };
    auto unit = [](float4 v) {
        const float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
        return l > 0.0f ? float4(v.x / l, v.y / l, v.z / l, v.w) : v;
    };
    auto length3 = [](float4 v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); };
    const uint32_t type = record.info.x;
    if (type == kLightSphere) {
        record.p0 = point(record.p0);
        record.p0.w *= float(std::cbrt(std::abs(relative.determinant())));
    } else if (type == kLightPoint) {
        record.p0 = point(record.p0);
    } else if (type == kLightRect || type == kLightDisk) {
        const float3 u0(record.u.x, record.u.y, record.u.z), v0(record.v.x, record.v.y, record.v.z);
        const float before = length(cross(u0, v0));
        // The normal keeps its side of the plane its axes span.
        const float side = dot(float3(record.n.x, record.n.y, record.n.z), cross(u0, v0)) < 0.0f ? -1.0f : 1.0f;
        record.p0 = point(record.p0);
        record.u = direction(record.u);
        record.v = direction(record.v);
        const float3 n = cross(float3(record.u.x, record.u.y, record.u.z), float3(record.v.x, record.v.y, record.v.z));
        const float after = length(n);
        if (after > 0.0f) record.n = float4(side * n.x / after, side * n.y / after, side * n.z / after, record.n.w);
        if (before > 0.0f) record.v.w *= after / before;
    } else if (type == kLightCylinder) {
        const float before = length3(record.u) * length3(record.v);
        record.p0 = point(record.p0);
        record.u = direction(record.u);
        record.v = direction(record.v);
        if (before > 0.0f) record.v.w *= length3(record.u) * length3(record.v) / before;
    } else if (type == kLightDistant) {
        record.n = unit(direction(record.n));
    }
    return record;
}

// Record `index` of a blurring render's table at Embree time `time` of its
// layer: as it is when it does not move.
inline LightRecord MovedLightRecord(LightTable const& table, SceneManager& scene, uint32_t index, float time,
                                    PlacementAtTime* cache = nullptr)
{
    LightRecord record = table.records[index];
    if (table.movingOf.empty() || !table.layer) return record;
    const int32_t m = table.movingOf[index];
    if (m < 0) return record;
    LightTable::MovingRecord const& moving = table.moving[size_t(m)];
    if (moving.placement < 0) {
        auto light = table.layer->lights.find(moving.light);
        if (light == table.layer->lights.end()) return record;
        return MoveAnalyticRecord(record, LightAt(light->second, moving.light, time, cache));
    }
    Float3 local[3], world[3];
    if (!MovingTriangle(scene, *table.layer, moving.placement, moving.primitive, moving.swapped, time, local, world,
                        cache))
        return record;
    const Float3 n = cross(world[1] - world[0], world[2] - world[0]);
    const float area = 0.5f * n.length();
    record.p0 = F4(world[0], record.p0.w);
    record.u = F4(world[1], 0.0f);
    record.v = F4(world[2], area);
    record.n = area > 0.0f ? F4(n.normalize(), record.n.w) : float4(0.0f, 0.0f, 0.0f, record.n.w);
    return record;
}

// Entry `i` of a blurring render's alias table (its light shaping blocks
// turn with their lights) at Embree time `time`.
inline float4 MovedAliasEntry(LightTable const& table, uint32_t i, float time, PlacementAtTime* cache = nullptr)
{
    float4 entry = table.alias[i];
    if (table.movingShaping.empty() || !table.layer) return entry;
    const size_t base = table.records.size() + 1;
    if (i < base) return entry;
    const size_t block = (i - base) / 4, k = (i - base) % 4;
    if (block >= table.movingShaping.size() || k > 1) return entry;
    const int32_t m = table.movingShaping[block];
    if (m < 0) return entry;
    const size_t index = table.moving[size_t(m)].light;
    auto light = table.layer->lights.find(index);
    if (light == table.layer->lights.end()) return entry;
    const prism::Vec3d d =
        LightAt(light->second, index, time, cache).transformDir(prism::Vec3d(entry.x, entry.y, entry.z));
    const double l = std::sqrt(d.dot(d));
    if (l > 0.0) entry = float4(float(d[0] / l), float(d[1] / l), float(d[2] / l), entry.w);
    return entry;
}

} // namespace light_table_detail

// Whether some placement's material emits, so its own geometry lights the
// scene: a constant radiance, or varying emission that is not zero at the
// centres of some of its triangles (light_table_detail::GroupEmits).
PRISM_INTERNAL_API bool SceneHasEmitters(SceneManager& scene);

namespace light_table_detail {

// Estimates the weights of the triangles of varying emission and appends
// their records to the table (BuildLightTable), and their selection weights
// (pi times the estimated power) to `weights`.
void AddVaryingEmitters(SceneManager& scene, LightTable& table, std::vector<double>& weights,
                        std::unordered_set<int> const* excluded = nullptr);

} // namespace light_table_detail

// UsdLuxShapingAPI: the fraction of an analytic light's power its shaping
// leaves (the luminance of the cone, focus and IES factors over the
// directions it emits in, weighted as the shape emits: uniformly for spheres,
// points and cylinders, by the cosine to the emitting side for rect and disk
// lights), for its selection weight. 1 without shaping.
LightShaping SceneLightShaping(prism::SceneLight const& light);
PRISM_INTERNAL_API double ShapingPowerFraction(prism::SceneLight const& light,
                                               prism::color::ColorManagement const& color);

// Vose's alias method over the selection probabilities `pmf`: x the
// probability of keeping the column, y its alias (as float bits), z the
// entry's probability (PathTracer::pickLight).
PRISM_INTERNAL_API std::vector<float4> BuildAliasTable(std::vector<double> const& pmf);

// The shaping blocks of the shaped lights, then their IES grids (shared
// between lights), after the alias entries (LightShaping).
void AppendShapingBlocks(LightTable& table, std::vector<prism::SceneLight const*> const& shaped);

// `layer`: a blurring render's motion layer: its moving emitters and lights
// stay in the table, placed at a ray's time (MovedLightRecord) and selected
// by their power over the shutter (docs/motion_blur.md).
LightTable BuildLightTable(SceneManager& scene, size_t maxEmitterTriangles = kMaxEmitterTriangles,
                           std::shared_ptr<const prism::motion::Layer> layer = nullptr);

// BuildLightTable with the default emitter budget (the CPU device's call).
LightTable BuildCpuLightTable(SceneManager& scene, std::shared_ptr<const prism::motion::Layer> layer = nullptr);

using light_table_detail::MovedAliasEntry;
using light_table_detail::MovedLightRecord;
using light_table_detail::MovingTriangle;

} // namespace prism::device
