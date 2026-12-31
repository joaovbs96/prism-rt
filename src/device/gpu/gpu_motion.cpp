#include "gpu_motion.h"

#include "device/caustic_scene.h"
#include "device/light_table.h"
#include "scene/scene_manager.h"

#include <algorithm>
#include <unordered_map>

namespace prism::device::gpu {

GpuMotion::GpuMotion(SceneManager& scene, GpuSceneData const& data, std::shared_ptr<const prism::motion::Layer> layer)
    : m_scene(&scene), m_layer(std::move(layer))
{
    lights = data.lights;
    lightAlias = data.lightAlias;
    materials = data.materials;
    instances = data.instances;
    primitiveMaterials = data.primitiveMaterials;
    if (!m_layer) return;
    std::unordered_map<int, uint32_t> instanceOf;
    for (uint32_t i = 0; i < instances.size(); ++i) instanceOf.emplace(int(instances[i].info.w), i);

    // The blurring render's light table (moving lights kept), in place of
    // the static one: the static densities are dropped first.
    if (!m_layer->movingIds.empty() || !m_layer->lights.empty()) {
        LightTable table = BuildLightTable(scene, kMaxEmitterTriangles, m_layer);
        ClearCausticBoxes(table); // motion blur keeps the caustic pass out
        m_table = std::make_shared<LightTable>(std::move(table));
        for (GpuMaterial& material : materials) material.emitter = float4(0.0f, 0.0f, 0.0f, 0.0f);
        for (GpuInstance& instance : instances) instance.emitters.x = kInstanceNoEmitters;
        std::unordered_map<const void*, uint32_t> images;
        for (uint32_t i = 0; i < data.images.size(); ++i) images.emplace(data.images[i].get(), i);
        ApplyLightTable(*m_table, {lights, lightAlias, materials, instances, primitiveMaterials},
            [&](std::shared_ptr<const prism::TextureResource> const& resource) {
                auto found = images.find(resource.get());
                return found != images.end() ? found->second : kImageNone;
            },
            [&](Material const* material) -> std::optional<uint32_t> {
                auto found = data.materialIndices.find(material);
                if (found == data.materialIndices.end()) return std::nullopt;
                return found->second;
            });
        // Moving emitters: a table of densities per instance, written at
        // each instant (their areas may change).
        for (auto const& [placement, records] : m_table->movingEmitters) {
            auto found = instanceOf.find(placement);
            if (found == instanceOf.end()) continue;
            instances[found->second].emitters.x = uint32_t(primitiveMaterials.size());
            m_emitters.push_back({uint32_t(primitiveMaterials.size()), placement});
            primitiveMaterials.resize(primitiveMaterials.size() + records.size(), 0u);
        }
        m_shapingBase = uint32_t(m_table->records.size() + 1);
    }

    std::vector<int> ids;
    for (auto const& [id, moving] : m_layer->moving) ids.push_back(id);
    std::sort(ids.begin(), ids.end());
    for (int id : ids) {
        auto found = instanceOf.find(id);
        if (found == instanceOf.end()) continue;
        prism::motion::MovingPlacement const& moving = m_layer->moving.at(id);
        GpuPrototype const& prototype = data.prototypes[instances[found->second].info.x];
        const bool spheres = prototype.info.x == kProtoSpheres;
        if (!moving.transform.empty())
            m_instances.push_back({found->second, id, prototype.info.x == kProtoTriangles});
        // Curves render their frame-time shape (no deformed steps).
        if (moving.deformed && moving.deformed->steps > 0 && prototype.info.x != kProtoCurves) {
            const uint32_t index = instances[found->second].info.x;
            if (std::none_of(m_deforming.begin(), m_deforming.end(),
                             [&](DeformingPrototype const& d) { return d.prototype == index; }) &&
                moving.deformed->spheres == spheres &&
                (!spheres || moving.deformed->elements == prototype.info.w)) {
                m_deforming.push_back({index, id, spheres ? prototype.info.z : prototype.info.y, spheres});
                deformingPrototypes.push_back(index);
            }
        }
    }
}

GpuMotion::~GpuMotion() = default;

void GpuMotion::at(double time, GpuInstant& out) const
{
    out = GpuInstant{};
    if (!m_layer) return;
    const float t = m_layer->rayTime(time);
    for (MovingInstance const& moving : m_instances) {
        prism::motion::MovingPlacement const& placement = m_layer->moving.at(moving.placement);
        const prism::Matrix4d m = placement.transformAt(t);
        GpuInstant::Instance entry;
        entry.index = moving.index;
        entry.record = instances[moving.index];
        const SceneManager::PlacementTransform p = SceneManager::PlacementTransformOf(m, placement.flipWithMirror);
        entry.record.info.y &= ~(kInstancePlacement | kInstanceFlip | kInstanceMirrored);
        entry.record.info.y |= kInstancePlacement;
        if (p.mirrored) entry.record.info.y |= kInstanceMirrored;
        // The translations for object space (gpu_object_transforms): geometry
        // flattened into world space keeps its static object space before this.
        const ObjectTransform o = ObjectTransformOf(m);
        for (int c = 0; c < 3; ++c) {
            entry.record.normalColumns[c] = {p.normal[c], p.normal[3 + c], p.normal[6 + c], o.toObject[c][3]};
            entry.record.tangentColumns[c] = {p.tangent[c], p.tangent[3 + c], p.tangent[6 + c], o.toWorld[c][3]};
        }
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c) entry.transform[size_t(r * 4 + c)] = float(m[size_t(c)][r]);
        out.instances.push_back(entry);
    }
    for (DeformingPrototype const& d : m_deforming) {
        prism::motion::DeformedSteps const& steps = *m_layer->moving.at(d.placement).deformed;
        size_t k = 0;
        float f = 0.0f;
        prism::motion::StepWeights(steps.steps, t, &k, &f);
        const size_t k1 = std::min<size_t>(k + 1, steps.steps - 1);
        float const* a = steps.positions(unsigned(k));
        float const* b = steps.positions(unsigned(k1));
        if (!a || !b) continue;
        auto lerp = [f](float x, float y) { return x + f * (y - x); };
        if (d.spheres) {
            GpuInstant::Spheres entry{d.prototype, d.first, {}};
            entry.spheres.resize(steps.elements);
            for (size_t i = 0; i < steps.elements; ++i)
                entry.spheres[i] = float4(lerp(a[4 * i], b[4 * i]), lerp(a[4 * i + 1], b[4 * i + 1]),
                                          lerp(a[4 * i + 2], b[4 * i + 2]), lerp(a[4 * i + 3], b[4 * i + 3]));
            out.spheres.push_back(std::move(entry));
            continue;
        }
        GpuInstant::Vertices entry;
        entry.prototype = d.prototype;
        entry.first = d.first;
        entry.positions.resize(3 * steps.elements);
        for (size_t i = 0; i < 3 * steps.elements; ++i) entry.positions[i] = lerp(a[i], b[i]);
        if (!steps.normals.empty()) {
            auto const& na = steps.normals[k];
            auto const& nb = steps.normals[k1];
            entry.normals.resize(3 * steps.elements);
            for (size_t i = 0; i < steps.elements && i < na.size() && i < nb.size(); ++i) {
                Float3 n = (1.0f - f) * na[i] + f * nb[i];
                if (dot(n, n) > 0.0f) n = n.normalize();
                entry.normals[3 * i] = n.x();
                entry.normals[3 * i + 1] = n.y();
                entry.normals[3 * i + 2] = n.z();
            }
        }
        if (!steps.tangents.empty()) {
            auto const& ta = steps.tangents[k];
            auto const& tb = steps.tangents[k1];
            entry.tangents.resize(4 * steps.elements);
            for (size_t i = 0; i < entry.tangents.size() && i < ta.size() && i < tb.size(); ++i)
                entry.tangents[i] = (i % 4 == 3) ? ta[i] : lerp(ta[i], tb[i]);
        }
        out.vertices.push_back(std::move(entry));
    }
    if (!m_table || m_table->moving.empty()) return;
    // Moving lights: their records at the instant, as the GPU names them.
    std::unordered_map<uint32_t, LightRecord> moved;
    for (LightTable::MovingRecord const& m : m_table->moving) {
        LightRecord record = MovedLightRecord(*m_table, *m_scene, m.record, t);
        record.p0.w = lights[m.record].p0.w;
        record.info = lights[m.record].info;
        out.lights.emplace_back(m.record, record);
        moved.emplace(m.record, record);
    }
    for (size_t block = 0; block < m_table->movingShaping.size(); ++block) {
        if (m_table->movingShaping[block] < 0) continue;
        for (uint32_t k = 0; k < 2; ++k) {
            const uint32_t index = m_shapingBase + uint32_t(4 * block) + k;
            out.lightAlias.emplace_back(index, MovedAliasEntry(*m_table, index, t));
        }
    }
    for (EmitterTable const& table : m_emitters) {
        auto const& records = m_table->movingEmitters.at(table.placement);
        GpuInstant::Run run{table.first, std::vector<uint32_t>(records.size(), 0u)};
        for (size_t p = 0; p < records.size(); ++p) {
            if (records[p] == ~0u) continue;
            auto found = moved.find(records[p]);
            if (found == moved.end()) continue;
            LightRecord const& record = found->second;
            if (!(record.v.w > 0.0f)) continue;
            const float density = record.n.w / record.v.w;
            run.values[p] = asuint((record.info.y & kLightTwoSided) != 0u ? density : -density);
        }
        out.densities.push_back(std::move(run));
    }
}

} // namespace prism::device::gpu
