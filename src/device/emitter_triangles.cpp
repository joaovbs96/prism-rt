// The triangles of varying emission of the light table (emitter_triangles.h):
// their collection and the estimate of their emission.

#include "emitter_triangles.h"
#include "light_table.h"

namespace prism::device::light_table_detail {

// Visits the triangles whose material `emits` accepts, by placement id for a
// deterministic order. `visit` returns false to stop.
// `excluded`: placements left out (a blurring render's moving ones).
template <class Accept, class Visit>
void ForEachEmitterTriangle(SceneManager& scene, Accept const& emits, Visit const& visit,
                            std::unordered_set<int> const* excluded = nullptr)
{
    std::vector<int> placements;
    for (auto const& [id, geometry] : scene.placements()) {
        if (!geometry || scene.disabled_placements.contains(id)) continue;
        if (excluded && excluded->contains(id)) continue;
        if (geometry->type != RTC_GEOMETRY_TYPE_TRIANGLE) continue;
        bool any = false;
        ForEachPlacementMaterial(scene, id, geometry, [&](Material* material) {
            if (material && emits(material)) any = true;
        });
        if (any) placements.push_back(id);
    }
    std::sort(placements.begin(), placements.end());
    for (int id : placements) {
        Geometry* geometry = scene.placedGeometry(id);
        auto* mesh = dynamic_cast<Mesh*>(geometry);
        if (!mesh) continue;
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
        const size_t count = mesh->indices.size() / 3;
        for (size_t i = 0; i < count; ++i) {
            Material* material = PrimitiveMaterial(scene, id, geometry, unsigned(i), instanced);
            if (!material || !emits(material)) continue;
            const unsigned* idx = &mesh->indices[3 * i];
            float const* a = vertices + 3 * idx[0];
            float const* b = vertices + 3 * idx[1];
            float const* c = vertices + 3 * idx[2];
            EmitterTriangle t;
            t.placement = id;
            t.primitive = unsigned(i);
            t.material = material;
            t.p[0] = world(a);
            t.p[1] = world(b);
            t.p[2] = world(c);
            if (flip) std::swap(t.p[1], t.p[2]);
            t.swapped = flip;
            t.instanced = instanced;
            const Float3 va(a[0], a[1], a[2]);
            t.objectNormal = cross(Float3(b[0], b[1], b[2]) - va, Float3(c[0], c[1], c[2]) - va);
            if (!visit(t)) return;
        }
    }
}

// Embree barycentrics of the point with weights (b1, b2) of the record's
// second and third vertex.
inline void EmbreeBarycentrics(bool swapped, float b1, float b2, float* u, float* v)
{
    *u = swapped ? b2 : b1;
    *v = swapped ? b1 : b2;
}

// The radiance a triangle of varying emission sends along its normal from
// the point with record weights (b1, b2), from its front or back face.
inline Color3 EmittedAlongNormal(SceneManager& scene, EmitterTriangle const& triangle, float b1, float b2,
                                 bool back)
{
    const Float3 e1 = triangle.p[1] - triangle.p[0];
    const Float3 e2 = triangle.p[2] - triangle.p[0];
    const Float3 n = cross(e1, e2);
    const float length = n.length();
    if (!(length > 0.0f) || !std::isfinite(length)) return Color3(0.0f);
    const Float3 q = triangle.p[0] + b1 * e1 + b2 * e2;
    const Float3 direction = back ? n / length : -(n / length);
    float u, v;
    EmbreeBarycentrics(triangle.swapped, b1, b2, &u, &v);
    RayHit hit = EmitterHit(scene, triangle, u, v, q - direction, direction, 1.0f);
    return NonNegative(triangle.material->emittedRadiance(hit));
}

bool CollectVaryingEmitters(SceneManager& scene, size_t limit, VaryingEmitters* result,
                            std::unordered_set<int> const* excluded)
{
    std::vector<EmitterTriangle> triangles;
    bool overBudget = false;
    ForEachEmitterTriangle(scene, [](Material* material) { return material->variesEmission(); },
                           [&](EmitterTriangle const& t) {
                               if (triangles.size() >= limit) {
                                   overBudget = true;
                                   return false;
                               }
                               triangles.push_back(t);
                               return true;
                           }, excluded);
    result->triangles.clear();
    result->groups.clear();
    if (overBudget) return false;
    size_t start = 0;
    while (start < triangles.size()) {
        size_t end = start;
        while (end < triangles.size() && triangles[end].placement == triangles[start].placement) ++end;
        // The placement's materials in first-use order.
        std::vector<Material*> order;
        for (size_t i = start; i < end; ++i)
            if (std::find(order.begin(), order.end(), triangles[i].material) == order.end())
                order.push_back(triangles[i].material);
        for (Material* material : order) {
            result->groups.push_back(result->triangles.size());
            for (size_t i = start; i < end; ++i)
                if (triangles[i].material == material) result->triangles.push_back(triangles[i]);
        }
        start = end;
    }
    result->groups.push_back(result->triangles.size());
    return true;
}

bool GroupEmits(SceneManager& scene, EmitterTriangle const* triangles, size_t count, size_t* evaluations)
{
    if (count == 0) return false;
    const size_t step = std::max<size_t>(1, count / kEmissionProbeTriangles);
    const bool backFace = triangles[0].material->mayEmitBackFace();
    for (size_t i = 0; i < count; i += step) {
        for (int side = 0; side < (backFace ? 2 : 1); ++side) {
            ++*evaluations;
            if (Luminance(scene.color(), EmittedAlongNormal(scene, triangles[i], 1.0f / 3.0f, 1.0f / 3.0f, side == 1)) > 0.0f)
                return true;
        }
    }
    return false;
}

void AddVaryingEmitters(SceneManager& scene, LightTable& table, std::vector<double>& weights,
                        std::unordered_set<int> const* excluded)
{
    constexpr float pi = 3.14159265358979323846f;
    bool any = false;
    for (auto const& [id, geometry] : scene.placements()) {
        if (!geometry || scene.disabled_placements.contains(id) || geometry->type != RTC_GEOMETRY_TYPE_TRIANGLE)
            continue;
        if (excluded && excluded->contains(id)) continue;
        ForEachPlacementMaterial(scene, id, geometry, [&](Material* material) {
            any = any || (material && material->variesEmission());
        });
        if (any) break;
    }
    if (!any) return;
    prism::load_profile::Scope profile("light table: varying emitters");
    const auto start = std::chrono::steady_clock::now();
    VaryingEmitters emitters;
    if (!CollectVaryingEmitters(scene, MaxVaryingEmitterTriangles(), &emitters, excluded)) {
        table.varyingEmittersOverBudget = true;
        std::cerr << std::format("PrismRT: more than {} triangles have materials whose emission may vary; "
                                 "they are not sampled as lights\n", MaxVaryingEmitterTriangles());
        return;
    }
    // Groups that emit at all.
    const size_t groups = emitters.groups.size() - 1;
    std::vector<char> emitting(groups, 0);
    size_t probes = 0;
    std::vector<size_t> work;
    for (size_t g = 0; g < groups; ++g) {
        const size_t count = emitters.groups[g + 1] - emitters.groups[g];
        emitting[g] = GroupEmits(scene, emitters.triangles.data() + emitters.groups[g], count, &probes) ? 1 : 0;
        if (emitting[g])
            for (size_t i = emitters.groups[g]; i < emitters.groups[g + 1]; ++i) work.push_back(i);
    }
    table.emissionEvaluations += probes;
    if (!work.empty()) {
        size_t faces = 0;
        for (size_t i : work) faces += emitters.triangles[i].material->mayEmitBackFace() ? 2 : 1;
        const int strata = int(std::clamp(
            std::floor(std::sqrt(double(kEmissionEvaluationBudget) / double(faces))), 1.0, 4.0));
        // Per triangle: the mean luminance over its emitting faces (summed
        // over both faces where the back face may emit), and its area.
        std::vector<float> mean(emitters.triangles.size(), 0.0f);
        std::vector<float> area(emitters.triangles.size(), 0.0f);
        std::atomic<size_t> evaluations{0};
        tbb::parallel_for(tbb::blocked_range<size_t>(0, work.size(), 16),
                          [&](tbb::blocked_range<size_t> const& range) {
            size_t local = 0;
            for (size_t w = range.begin(); w != range.end(); ++w) {
                const size_t i = work[w];
                EmitterTriangle const& t = emitters.triangles[i];
                const float a = 0.5f * cross(t.p[1] - t.p[0], t.p[2] - t.p[0]).length();
                if (!(a > 0.0f) || !std::isfinite(a)) continue;
                area[i] = a;
                const bool back = t.material->mayEmitBackFace();
                double sum = 0.0;
                for (int sy = 0; sy < strata; ++sy) {
                    for (int sx = 0; sx < strata; ++sx) {
                        // The light sample's uniform warp (sampleLight, kLightTriangle).
                        const float ux = (float(sx) + 0.5f) / float(strata);
                        const float uy = (float(sy) + 0.5f) / float(strata);
                        const float su = std::sqrt(ux);
                        const float b1 = uy * su;
                        const float b2 = su - b1;
                        for (int side = 0; side < (back ? 2 : 1); ++side) {
                            sum += Luminance(scene.color(), EmittedAlongNormal(scene, t, b1, b2, side == 1));
                            ++local;
                        }
                    }
                }
                mean[i] = float(sum / double(strata * strata));
            }
            evaluations += local;
        });
        table.emissionEvaluations += evaluations.load();

        // The calling thread's logger shows "lights" debug output
        // (PRISM_VERBOSE_LIGHTS).
        const bool verbose = prism::logging::Debug("lights");
        for (size_t g = 0; g < groups; ++g) {
            if (!emitting[g]) continue;
            double power = 0.0;
            double groupArea = 0.0;
            for (size_t i = emitters.groups[g]; i < emitters.groups[g + 1]; ++i) {
                power += double(mean[i]) * area[i];
                groupArea += area[i];
            }
            const double floor = groupArea > 0.0 ? kVaryingEmitterFloor * power / groupArea : 0.0;
            if (verbose) {
                EmitterTriangle const& first = emitters.triangles[emitters.groups[g]];
                std::cerr << std::format("PrismRT lights: placement {} material {} triangles {} area {:.4g} "
                                         "mean luminance {:.4g} back face {}\n", first.placement,
                                         static_cast<const void*>(first.material),
                                         emitters.groups[g + 1] - emitters.groups[g], groupArea,
                                         groupArea > 0.0 ? power / groupArea : 0.0,
                                         first.material->mayEmitBackFace());
            }
            for (size_t i = emitters.groups[g]; i < emitters.groups[g + 1]; ++i) {
                EmitterTriangle const& t = emitters.triangles[i];
                if (!(mean[i] > 0.0f) || !(area[i] > 0.0f)) continue;
                const bool twoSided = t.material->mayEmitBackFace();
                const Float3 n = cross(t.p[1] - t.p[0], t.p[2] - t.p[0]);
                LightRecord record{};
                record.info.x = kLightTriangle;
                record.info.y = kLightVaryingEmission | (twoSided ? kLightTwoSided : 0u) |
                                (t.swapped ? kLightSwappedVertices : 0u) |
                                (t.material->diffuseEmission() ? kLightDiffuseEmission : 0u);
                record.info.z = t.primitive;
                record.info.w = ~0u;
                record.p0 = F4(t.p[0], asfloat(uint32_t(t.placement)));
                record.u = F4(t.p[1], 0.0f);
                record.v = F4(t.p[2], area[i]);
                record.n = F4(n.normalize(), 0.0f);
                record.radiance = float4(0.0f, 0.0f, 0.0f, 0.0f);
                record.lobes = float4(1.0f, 1.0f, 0.0f, 0.0f);
                table.records.push_back(record);
                weights.push_back(double(pi) * std::max(double(mean[i]), floor) * double(area[i]));
                ++table.varyingEmitterTriangles;
            }
        }
        profile.detail(std::format("triangles={} records={} points={} evaluations={}", work.size(),
                                   table.varyingEmitterTriangles, strata * strata, table.emissionEvaluations));
    }
    table.emissionEstimateSeconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

} // namespace prism::device::light_table_detail
