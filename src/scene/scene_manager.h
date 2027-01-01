#pragma once

#include <filesystem>
#include <format>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <array>
#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <embree4/rtcore.h>
#include <embree4/rtcore_common.h>

// project libraries
#include "core/math_types.h"
#include "core/object_space.h"
#include "scene/bvh_build_memory.h"
#include "scene/placement_table.h"
#include "scene/shared_values.h"
#include "core/ray.h"
#include "core/sampling.h"
#include "material/builtin_materials.h"
#include "geometry.h"
#include "curve_geometry.h"
#include "environment.h"
#include "scene_lights.h"
#include "core/render_profile.h"
#include "renderer/render_defaults.h"
#include "prism/math/matrix4d.h"
#include "motion/motion_layer.h"

namespace prism::volume { struct VolumeSet; }

// The materials of a placement's triangles that differ from its fallback: a
// dense table indexed by primitive id, null where the fallback applies. The
// placements of one prototype share the table.
class TriangleMaterials
{
public:
    TriangleMaterials() = default;
    explicit TriangleMaterials(std::vector<Material *> table)
    {
        if (std::any_of(table.begin(), table.end(), [](Material *m) { return m != nullptr; }))
            m_table = std::make_shared<const std::vector<Material *>>(std::move(table));
    }

    // The primitive's own material, or null (the binding's fallback applies).
    Material *at(size_t primitive) const
    {
        return m_table && primitive < m_table->size() ? (*m_table)[primitive] : nullptr;
    }
    Material *at(int primitive) const { return primitive < 0 ? nullptr : at(size_t(primitive)); }
    bool empty() const { return !m_table; }
    // The table's length (primitives past it have no material of their own).
    size_t size() const { return m_table ? m_table->size() : 0; }
    // The table's storage: bindings that share it have equal tables (null
    // when there is none).
    const void *storage() const { return m_table.get(); }

    // Each material of the table once per run of equal entries.
    template <class F> void forEach(F const &visit) const
    {
        if (!m_table) return;
        Material *last = nullptr;
        for (Material *material : *m_table)
            if (material && material != last) visit(material), last = material;
    }

private:
    std::shared_ptr<const std::vector<Material *>> m_table;
};

// The load-time warning of a scene with media whose values auto media units
// convert, at a metres per unit other than 1 (SceneManager::metersPerUnit;
// the SDK's commit and the Hydra delegate).
inline std::string MetersPerUnitNote(double metersPerUnit)
{
    return std::format("the scene has absorbing or scattering media and {:g} metres per scene unit: with auto media "
                       "units their lengths and coefficients are read in their specifications' units (metres; "
                       "centimetres for OpenPBR's) and converted to scene units, so a coefficient per metre is "
                       "multiplied by {:g}; prism:materials:mediaUnits scene reads every value in scene units "
                       "(docs/site/media_units.md)",
                       metersPerUnit, metersPerUnit);
}

// The same warning for a scene with volumes, whose density auto media units
// read as an extinction per metre.
inline std::string VolumeMetersPerUnitNote(double metersPerUnit)
{
    return std::format("the scene has volumes and {:g} metres per scene unit: with auto media units a volume's "
                       "density is an extinction per metre, multiplied by {:g} per scene unit; "
                       "prism:materials:mediaUnits scene reads it per scene unit (docs/site/media_units.md)",
                       metersPerUnit, metersPerUnit);
}

// What a hit needs of its placement, in two cache lines. `binding` indexes
// SceneManager's shared bindings.
struct alignas(64) PlacementRecord {
    static constexpr uint32_t kNone = ~0u;
    enum Flags : uint32_t {
        kInstanced = 1u,   // an Embree instance, not geometry of the top level
        kTransform = 2u,   // `transform` is its shading transform
        kFlattened = 4u,   // `transform` is the object space of geometry in world space
        kTriangles = 8u,   // RTC_GEOMETRY_TYPE_TRIANGLE
        kSpheres = 16u,    // RTC_GEOMETRY_TYPE_SPHERE_POINT
        kCurves = 32u,     // RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE
        kBackdrop = 64u,   // the studio backdrop (prism/backdrop.h)
        kShadowCatcher = 128u, // InstanceDesc::shadowCatcher
    };
    prism::PlacementTransform transform;
    uint32_t flags = 0;
    uint32_t binding = kNone;
    uint32_t lightLinks = 0, shadowLinks = 0;
    Geometry *geometry = nullptr;
};
static_assert(sizeof(PlacementRecord) == 128 && std::is_trivially_copyable_v<PlacementRecord>);

class SceneManager
{
public:
    using PlacementTransform = prism::PlacementTransform;
    static PlacementTransform PlacementTransformOf(prism::Matrix4d const& world, bool flipWithMirror)
    {
        return prism::PlacementTransformOf(world, flipWithMirror);
    }
    // `color`: the colour management the scene was loaded with (its lights,
    // materials and textures are in its working space); devices read it.
    SceneManager(RTCDevice &device_, std::shared_ptr<const prism::color::ColorManagement> color)
        : colorManagement(std::move(color))
    {
        if (!colorManagement) throw std::invalid_argument("SceneManager needs a colour management");
        device = &device_;
        scene = rtcNewScene(*device);
    }

    prism::color::ColorManagement const& color() const { return *colorManagement; }

    // The scale of the medium a path enters (SampleSettings::metersPerUnit):
    // the scene's metres per unit in auto media units, where volume
    // coefficients are per metre; 1 in scene media units, where they are per
    // scene unit. Devices read it per render.
    float metersPerUnit = 1.0f;

    // The build quality of the BVHs of this scene's meshes and of its top
    // level; call before the first attach.
    void setBvhQuality(prism::BvhQuality quality)
    {
        bvhQuality = quality;
        prism::SetSceneBvhQuality(scene, quality);
    }
    prism::BvhQuality bvhQuality = prism::BvhQuality::Medium;

    // Attaches a mesh's triangles (when it has any) as one placement. The
    // public scene's commit (src/scene/commit.cpp) builds SceneManagers; the
    // Hydra delegate builds its own.
    void attachMesh(Mesh* mesh) {
        if (!mesh->vertices.empty() && !mesh->indices.empty()) {
            mesh->bvhQuality = bvhQuality;
            const unsigned id = mesh->setupEmbree(*device, scene);
            place(int(id), mesh, false);
        }
    }

    // ── Placements, by id: the Embree geometry or instance id.
    struct PlacementMaterialBinding {
        Material *fallback = nullptr;
        TriangleMaterials triangles;
        std::tuple<Material *, void const *> key() const { return {fallback, triangles.storage()}; }
    };
    using LinkMasks = std::pair<uint32_t, uint32_t>;
    // (id, geometry) pairs in id order.
    class Placements {
    public:
        class const_iterator {
        public:
            using value_type = std::pair<int, Geometry *>;
            using difference_type = std::ptrdiff_t;
            const_iterator() = default;
            explicit const_iterator(prism::PlacementTable<PlacementRecord>::const_iterator at) : m_at(at) {}
            value_type operator*() const
            {
                auto const placed = *m_at;
                return {placed.first, placed.second.geometry};
            }
            const_iterator& operator++() { ++m_at; return *this; }
            void operator++(int) { ++m_at; }
            bool operator==(const_iterator const& other) const { return m_at == other.m_at; }

        private:
            prism::PlacementTable<PlacementRecord>::const_iterator m_at;
        };
        explicit Placements(SceneManager const *manager) : m_manager(manager) {}
        const_iterator begin() const { return const_iterator(m_manager->m_records.begin()); }
        const_iterator end() const { return const_iterator(m_manager->m_records.end()); }
        size_t size() const { return m_manager->m_records.size(); }

    private:
        SceneManager const *m_manager;
    };
    Placements placements() const { return Placements(this); }
    // Null: no such placement.
    Geometry *placedGeometry(int id) const
    {
        PlacementRecord const *record = m_records.get(id);
        return record ? record->geometry : nullptr;
    }
    // Whether it is an Embree instance rather than geometry of the top level.
    bool instanced(int id) const { return has(id, PlacementRecord::kInstanced); }
    // Whether its geometry is triangles, analytic spheres, or curves.
    bool triangles(int id) const { return has(id, PlacementRecord::kTriangles); }
    bool spheres(int id) const { return has(id, PlacementRecord::kSpheres); }
    bool curves(int id) const { return has(id, PlacementRecord::kCurves); }
    // Its shading transform (null: its geometry is in world space).
    PlacementTransform const *placementTransform(int id) const
    {
        return has(id, PlacementRecord::kTransform) ? &m_records.get(id)->transform : nullptr;
    }
    // The object space (MDL state::coordinate_object) of geometry flattened
    // into world space whose prim's local space is not world space. Instances
    // have it in placementTransform.
    PlacementTransform const *flattenedObject(int id) const
    {
        return has(id, PlacementRecord::kFlattened) ? &m_records.get(id)->transform : nullptr;
    }
    // The materials bound to it (null: its geometry's own).
    PlacementMaterialBinding const *binding(int id) const
    {
        PlacementRecord const *record = m_records.get(id);
        return record && record->binding != PlacementRecord::kNone ? &m_bindings[record->binding] : nullptr;
    }
    // Its instance-rate primvars (null: none).
    InstancePrimvars const *instancePrimvars(int id) const
    {
        auto const *primvars = m_primvars.get(id);
        return primvars ? primvars->get() : nullptr;
    }
    // Its light and shadow link categories (bits, see SceneLight).
    LinkMasks linkMasks(int id) const
    {
        PlacementRecord const *record = m_records.get(id);
        return record ? LinkMasks{record->lightLinks, record->shadowLinks} : LinkMasks{0u, 0u};
    }

    // Places geometry, or replaces a placement's. The setters below ignore ids
    // that are not placed.
    void place(int id, Geometry *geometry, bool instance)
    {
        m_records[id].geometry = geometry;
        uint32_t flags = instance ? PlacementRecord::kInstanced : 0u;
        if (geometry->type == RTC_GEOMETRY_TYPE_TRIANGLE) flags |= PlacementRecord::kTriangles;
        if (geometry->type == RTC_GEOMETRY_TYPE_SPHERE_POINT) flags |= PlacementRecord::kSpheres;
        if (geometry->type == RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE) flags |= PlacementRecord::kCurves;
        setFlags(id, PlacementRecord::kInstanced | PlacementRecord::kTriangles | PlacementRecord::kSpheres |
                         PlacementRecord::kCurves, flags);
    }
    void setPlacementTransform(int id, PlacementTransform const& transform)
    {
        setTransform(id, transform, PlacementRecord::kTransform);
    }
    void setFlattenedObject(int id, PlacementTransform const& object)
    {
        setTransform(id, object, PlacementRecord::kFlattened);
    }
    void bind(int id, PlacementMaterialBinding binding)
    {
        if (!m_records.contains(id)) return;
        const uint32_t before = m_records.at(id).binding;
        const uint32_t index = m_bindings.acquire(std::move(binding));
        if (before != PlacementRecord::kNone) m_bindings.release(before);
        if (before != index) m_records[id].binding = index;
    }
    // Null: none.
    void setInstancePrimvars(int id, std::shared_ptr<const InstancePrimvars> primvars)
    {
        if (primvars && m_records.contains(id)) m_primvars[id] = std::move(primvars);
        else m_primvars.erase(id);
    }
    void clearInstancePrimvars() { m_primvars.clear(); }
    void setLinkMasks(int id, LinkMasks masks)
    {
        if (!m_records.contains(id) || linkMasks(id) == masks) return;
        PlacementRecord& record = m_records[id];
        record.lightLinks = masks.first;
        record.shadowLinks = masks.second;
    }
    void setBackdrop(int id, bool backdrop)
    {
        if (m_records.contains(id))
            setFlags(id, PlacementRecord::kBackdrop, backdrop ? PlacementRecord::kBackdrop : 0u);
    }
    // The studio backdrop while light bounced to it stays neutral (neutralBackdrop).
    bool isNeutralBackdrop(int id) const { return neutralBackdrop && has(id, PlacementRecord::kBackdrop); }
    // Returns whether the placement was the other way before.
    bool setShadowCatcher(int id, bool catcher)
    {
        if (!m_records.contains(id) || has(id, PlacementRecord::kShadowCatcher) == catcher) return false;
        setFlags(id, PlacementRecord::kShadowCatcher, catcher ? PlacementRecord::kShadowCatcher : 0u);
        return true;
    }
    bool isShadowCatcher(int id) const { return shadowCatchers && has(id, PlacementRecord::kShadowCatcher); }
    void clearLinkMasks()
    {
        for (auto const& [id, record] : m_records) setLinkMasks(id, {0u, 0u});
    }
    void removePlacement(int id)
    {
        if (PlacementRecord const *record = m_records.get(id)) {
            if (record->binding != PlacementRecord::kNone) m_bindings.release(record->binding);
            m_records.erase(id);
        }
        m_primvars.erase(id);
    }
    void clearPlacements()
    {
        m_records.clear();
        m_bindings = {};
        m_primvars.clear();
    }
    // The placements of `other`, sharing its tables.
    void sharePlacements(SceneManager const& other)
    {
        m_records = other.m_records;
        m_bindings = other.m_bindings;
        m_primvars = other.m_primvars;
    }
    bool sameLinkMasks(SceneManager const& other) const
    {
        for (auto const& [id, record] : m_records)
            if (!m_records.sharesChunk(other.m_records, id) && linkMasks(id) != other.linkMasks(id)) return false;
        return true;
    }

    RTCRayHit intersectRaw(prism::PathRay const &pathRay)
    {
        RTCRayHit e_rayhit{};
        e_rayhit.ray = pathRay.ray;
        // initialize_ray supplies the normal transport epsilon. Preserve an
        // explicit primary clipping interval, including a near plane of zero.
        e_rayhit.hit.geomID = RTC_INVALID_GEOMETRY_ID;
        e_rayhit.hit.primID = RTC_INVALID_GEOMETRY_ID;
        for (auto& id : e_rayhit.hit.instID)
            id = RTC_INVALID_GEOMETRY_ID;

        // intersect a single ray with the scene
        prism::profiling::Scope intersectionTimer(prism::profiling::Intersection,
                                                  prism::profiling::ShadowIntersection);
        RTCScene top = pathRay.motion && pathRay.motion->scene ? pathRay.motion->scene : scene;
        if (RTCScene meshes = meshesBefore(top)) rtcIntersect1(meshes, &e_rayhit);
        rtcIntersect1(top, &e_rayhit);
        intersectionTimer.stop();
        return e_rayhit;
    }

    // The scene a query of `top` traces first (null: none): meshScene, unless
    // `top` is a motion layer's scene, which places everything. The query of
    // `top` then takes only nearer hits, so ties resolve as in one scene:
    // Embree traces a scene's triangles before its instances.
    RTCScene meshesBefore(RTCScene top) const { return top == scene ? meshScene : nullptr; }

    // The Embree geometry of a placement of the static scene.
    RTCGeometry attachedGeometry(int id) const
    {
        return rtcGetGeometry(meshScene && !instanced(id) ? meshScene : scene, unsigned(id));
    }

    // The bounds of everything the static scene places.
    RTCBounds sceneBounds() const
    {
        RTCBounds bounds{};
        rtcGetSceneBounds(scene, &bounds);
        if (!meshScene) return bounds;
        RTCBounds meshes{};
        rtcGetSceneBounds(meshScene, &meshes);
        bounds.lower_x = std::min(bounds.lower_x, meshes.lower_x);
        bounds.lower_y = std::min(bounds.lower_y, meshes.lower_y);
        bounds.lower_z = std::min(bounds.lower_z, meshes.lower_z);
        bounds.upper_x = std::max(bounds.upper_x, meshes.upper_x);
        bounds.upper_y = std::max(bounds.upper_y, meshes.upper_y);
        bounds.upper_z = std::max(bounds.upper_z, meshes.upper_z);
        return bounds;
    }

    // What hit preparation reads of a placement: its geometry, the Embree
    // geometry its attributes are interpolated on, its shading transform
    // and its instance-rate primvars (null: none).
    struct HitPlacement {
        Geometry *geometry = nullptr;
        RTCGeometry interpolation = nullptr;
        PlacementTransform const *transform = nullptr;
        InstancePrimvars const *primvars = nullptr;
        PlacementTransform const *object = nullptr;
    };
    HitPlacement hitPlacement(unsigned int placementId) const
    {
        HitPlacement facts;
        PlacementRecord const& record = m_records.known(int(placementId));
        facts.geometry = record.geometry;
        facts.interpolation = facts.geometry->geom;
        if (record.flags & PlacementRecord::kTransform) facts.transform = &record.transform;
        facts.primvars = instancePrimvars(int(placementId));
        if ((record.flags & PlacementRecord::kFlattened) || (facts.transform && facts.transform->object))
            facts.object = &record.transform;
        return facts;
    }

    RayHit prepareHit(RTCRayHit const &e_rayhit,
                      prism::PathRay const &pathRay)
    {
        prism::profiling::Scope hitTimer(prism::profiling::HitPreparation,
                                         prism::profiling::ShadowHitPreparation);
        // Both paths return a prvalue built in the caller's RayHit: with the
        // two named results in one function, each hit was copied on return.
        if (e_rayhit.hit.geomID == RTC_INVALID_GEOMETRY_ID)
            return MissHit(e_rayhit, pathRay.footprint);
        return prepareSurfaceHit(e_rayhit, pathRay);
    }

    static RayHit MissHit(RTCRayHit const &e_rayhit, prism::RayFootprint const &footprint)
    {
        RayHit miss(e_rayhit);
        miss.ray_footprint = footprint;
        return miss;
    }

    // prepareHit of a ray that hit a surface.
    RayHit prepareSurfaceHit(RTCRayHit e_rayhit,
                             prism::PathRay const &pathRay)
    {
        const unsigned int placementId =
            e_rayhit.hit.instID[0] != RTC_INVALID_GEOMETRY_ID
                ? e_rayhit.hit.instID[0] : e_rayhit.hit.geomID;
        const HitPlacement facts = hitPlacement(placementId);
        Geometry *geom = facts.geometry;
        RTCGeometry interpolation = facts.interpolation;
        PlacementTransform const *placement = facts.transform;
        // A blurring ray: a moving placement's transform at its time.
        prism::motion::MovingPlacement const *moving = nullptr;
        std::optional<PlacementTransform> movingTransform;
        if (pathRay.motion) {
            moving = pathRay.motion->find(int(placementId));
            if (moving && !moving->transform.empty()) {
                movingTransform.emplace(MovingTransformAt(*moving, pathRay.ray.time));
                placement = &*movingTransform;
            }
        }
        Float3 localAnalyticNormal;
        Float3 const *analyticNormal = nullptr;
        CurveGeometry const *curve = geom->type == RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE
            ? static_cast<CurveGeometry const *>(geom) : nullptr;
        // The rest of a linear curve hit's distance (LeavingFilter).
        if (curve && !curve->cubic) e_rayhit.ray.tfar += e_rayhit.hit.v;
        Float3 curveNormal(e_rayhit.hit.Ng_x, e_rayhit.hit.Ng_y, e_rayhit.hit.Ng_z);
        // Only Mesh (and its loaders' subclasses) makes triangle geometry, so the
        // type check stands in for a per-hit dynamic_cast.
        Mesh const *mesh = geom->type == RTC_GEOMETRY_TYPE_TRIANGLE ? static_cast<Mesh const *>(geom) : nullptr;
        TriangleFetch triangle;
        if (mesh) triangle = FetchTriangle(*mesh, e_rayhit.hit.primID);
        if (placement) {
            Float3 ng(e_rayhit.hit.Ng_x, e_rayhit.hit.Ng_y,
                      e_rayhit.hit.Ng_z);
            if (geom->type == RTC_GEOMETRY_TYPE_SPHERE_POINT) {
                localAnalyticNormal = ng;
                analyticNormal = &localAnalyticNormal;
            }
            auto const &m = placement->normal;
            // The inverse transpose keeps the normal on the side of the
            // surface it was on in prototype space, a mirroring transform
            // included: the prototype's winding keeps naming the front.
            ng = Float3(ng.x()*m[0] + ng.y()*m[3] + ng.z()*m[6],
                        ng.x()*m[1] + ng.y()*m[4] + ng.z()*m[7],
                        ng.x()*m[2] + ng.y()*m[5] + ng.z()*m[8]);
            e_rayhit.hit.Ng_x = ng.x(); e_rayhit.hit.Ng_y = ng.y();
            e_rayhit.hit.Ng_z = ng.z();
        }
        RayHit hit(e_rayhit, &interpolation, geom->type, analyticNormal,
                   triangle.attributes ? &triangle.corners : nullptr);
        if (moving && moving->deformed && mesh)
            deformedShading(hit, *moving->deformed, geom, pathRay.ray.time);
        if (mesh) hit.primvarMesh = mesh;
        CurveGeometry::Axes curveAxes;
        if (curve) curve->prepareHit(hit, curveNormal.normalize(), &curveAxes);
        hit.curve = curve != nullptr;
        if (facts.primvars) hit.instancePrimvars = facts.primvars;
        hit.objectSpace.fixed = facts.object;
        if (moving && !moving->transform.empty()) {
            hit.objectSpace.moving = moving;
            hit.objectSpace.time = pathRay.ray.time;
        }
        hit.ray_footprint = pathRay.footprint;
        hit.geomid = static_cast<int>(placementId);
        if (placement) {
            auto transformDirection = [](Float3 const &v,
                                         std::array<float, 9> const &m) {
                return Float3(v.x()*m[0] + v.y()*m[3] + v.z()*m[6],
                              v.x()*m[1] + v.y()*m[4] + v.z()*m[7],
                              v.x()*m[2] + v.y()*m[5] + v.z()*m[8]);
            };
            // Triangle shading normals are interpolated in prototype
            // space. Sphere-point normals already came from the
            // transformed geometric normal above.
            if (geom->type == RTC_GEOMETRY_TYPE_TRIANGLE)
                hit.n = transformDirection(
                    hit.n, placement->normal).normalize();
            if (!hit.tangent.is_zero())
                hit.tangent = transformDirection(
                    hit.tangent, placement->tangent).normalize();
            // Ng was transformed before constructing RayHit so its
            // front-face decision and the interpolated normal agree.
            if (placement->mirrored)
                hit.bitangent_sign *= -1.0f;
        }
        prepareFootprint(hit, geom, placement, mesh ? &triangle : nullptr, curve ? &curveAxes : nullptr);
        return hit;
    }

    // A moving placement's shading transforms at Embree time `time` (out of
    // line: the static scenes' hit preparation stays as small as it was).
#ifdef _MSC_VER
    __declspec(noinline)
#else
    __attribute__((noinline))
#endif
    static PlacementTransform MovingTransformAt(prism::motion::MovingPlacement const &moving, float time)
    {
        return PlacementTransformOf(moving.transformAt(time), moving.flipWithMirror);
    }

    // A deformed triangle's shading normal and tangent at the ray's time:
    // its steps' attributes, interpolated in time, then over the triangle
    // (RayHit's static ones came from the static mesh, and stay where the
    // steps hold none: they do not move).
#ifdef _MSC_VER
    __declspec(noinline)
#else
    __attribute__((noinline))
#endif
    static void deformedShading(RayHit &hit, prism::motion::DeformedSteps const &deformed,
                                Geometry const *geom, float time)
    {
        auto const *mesh = dynamic_cast<Mesh const *>(geom);
        if (!mesh || hit.primid < 0) return;
        if (deformed.normals.empty() && deformed.tangents.empty()) return;
        const size_t base = size_t(hit.primid) * 3;
        if (base + 2 >= mesh->indices.size()) return;
        size_t k = 0;
        float f = 0.0f;
        prism::motion::StepWeights(deformed.steps, time, &k, &f);
        const size_t k1 = std::min<size_t>(k + 1, deformed.steps - 1);
        const float w[3] = {1.0f - hit.bary_u - hit.bary_v, hit.bary_u, hit.bary_v};
        Float3 n(0.0f), t(0.0f);
        for (int c = 0; c < 3; ++c) {
            const unsigned v = mesh->indices[base + size_t(c)];
            if (!deformed.normals.empty()) {
                auto const &a = deformed.normals[k];
                auto const &b = deformed.normals[k1];
                if (v >= a.size() || v >= b.size()) return;
                n = n + w[c] * ((1.0f - f) * a[v] + f * b[v]);
            }
            if (!deformed.tangents.empty()) {
                auto const &ta = deformed.tangents[k];
                auto const &tb = deformed.tangents[k1];
                if (4 * size_t(v) + 3 < ta.size() && 4 * size_t(v) + 3 < tb.size())
                    t = t + w[c] * Float3((1.0f - f) * ta[4 * v] + f * tb[4 * v],
                                          (1.0f - f) * ta[4 * v + 1] + f * tb[4 * v + 1],
                                          (1.0f - f) * ta[4 * v + 2] + f * tb[4 * v + 2]);
            }
        }
        if (!deformed.normals.empty() && dot(n, n) > 0.0f) {
            n = n.normalize();
            hit.n = hit.front_face ? n : -n;
        }
        if (!deformed.tangents.empty() && dot(t, t) > 0.0f) hit.tangent = t.normalize();
    }

    RayHit cast_ray(prism::PathRay const &pathRay)
    {
        return prepareHit(intersectRaw(pathRay), pathRay);
    }

    RayHit cast_ray(RTCRay ray) { return cast_ray(prism::PathRay{ray, {}, nullptr}); }

    // A triangle hit's vertex indices, edges and corner attributes, read
    // once from the mesh for the attribute interpolation and both footprints.
    struct TriangleFetch {
        unsigned index[3] = {0u, 0u, 0u};
        // The indices and their vertices are in range: e1 and e2 hold the
        // triangle's prototype-space edges from its first vertex.
        bool positions = false;
        // ... and their texture coordinates.
        bool uvs = false;
        Float3 e1, e2;
        // `corners` holds the corners' normal, uv and tangent (as Embree's
        // attribute buffers read them; else RayHit interpolates through Embree).
        bool attributes = false;
        prism::TriangleCorners corners;
    };
    static TriangleFetch FetchTriangle(Mesh const &mesh, int primid)
    {
        TriangleFetch t;
        const size_t base = static_cast<size_t>(primid) * 3;
        if (primid < 0 || base + 2 >= mesh.indices.size()) return t;
        const unsigned *tri = mesh.indices.data() + base;
        const size_t vertexCount = mesh.vertices.size(), normalCount = mesh.normals.size(),
                     uvCount = mesh.texcoords.size(), tangentCount = mesh.tangents.size() / 4;
        bool positions = true, uvs = true, attributes = true;
        for (int c = 0; c < 3; ++c) {
            const unsigned i = tri[c];
            t.index[c] = i;
            positions = positions && i < vertexCount;
            uvs = uvs && i < uvCount;
            attributes = attributes && i < normalCount && i < uvCount && i < tangentCount;
        }
        t.positions = positions;
        t.uvs = positions && uvs;
        if (positions) {
            t.e1 = mesh.vertices[t.index[1]] - mesh.vertices[t.index[0]];
            t.e2 = mesh.vertices[t.index[2]] - mesh.vertices[t.index[0]];
        }
        if (attributes) {
            t.attributes = true;
            for (int c = 0; c < 3; ++c) {
                t.corners.normal[c] = reinterpret_cast<float const *>(mesh.normals.data() + t.index[c]);
                t.corners.uv[c] = reinterpret_cast<float const *>(mesh.texcoords.data() + t.index[c]);
                t.corners.tangent[c] = mesh.tangents.data() + 4 * size_t(t.index[c]);
            }
        }
        return t;
    }

    // The barycentric differentials of a triangle hit (RayHit::bary_derivatives):
    // dpdx and dpdy written in the basis of the triangle's world-space edges,
    // dp = e1 d(bary_u) + e2 d(bary_v), as the UV footprint below writes them
    // in dP/du and dP/dv. Named primvars are linear in the barycentrics, so
    // these give their derivatives whatever their texture coordinates.
    // `e1`, `e2`: the triangle's prototype-space edges (TriangleFetch).
    // False, without them, for a degenerate triangle.
    static bool BaryDerivatives(RayHit &hit, Float3 e1, Float3 e2, PlacementTransform const *placement)
    {
        if (placement) {
            auto const &m = placement->tangent;
            auto transform = [&](Float3 const &v) {
                return Float3(v.x()*m[0]+v.y()*m[3]+v.z()*m[6],
                              v.x()*m[1]+v.y()*m[4]+v.z()*m[7],
                              v.x()*m[2]+v.y()*m[5]+v.z()*m[8]); };
            e1 = transform(e1); e2 = transform(e2);
        }
        const float a = dot(e1, e1), b = dot(e1, e2), c = dot(e2, e2);
        const float determinant = a * c - b * b;
        if (!(determinant > 1.0e-7f * a * c) || !isFinite(determinant)) return false;
        float result[4];
        auto solve = [&](Float3 const &dp, float *du, float *dv) {
            const float x = dot(dp, e1), y = dot(dp, e2);
            *du = (c * x - b * y) / determinant; *dv = (a * y - b * x) / determinant; };
        solve(hit.dpdx, &result[0], &result[1]);
        solve(hit.dpdy, &result[2], &result[3]);
        for (float value : result) if (!isFinite(value)) return false;
        for (int i = 0; i < 4; ++i) hit.bary_derivatives[i] = result[i];
        return true;
    }

    void prepareFootprint(RayHit &hit, Geometry *geom,
                          PlacementTransform const *placement)
    {
        if (geom->type != RTC_GEOMETRY_TYPE_TRIANGLE) return prepareFootprint(hit, geom, placement, nullptr);
        const TriangleFetch triangle = FetchTriangle(*static_cast<Mesh const *>(geom), hit.primid);
        prepareFootprint(hit, geom, placement, &triangle);
    }

    // `triangle`: a triangle hit's fetched vertices (null: not a triangle);
    // `curve`: a curve hit's surface derivatives in prototype space.
    void prepareFootprint(RayHit &hit, Geometry *geom,
                          PlacementTransform const *placement,
                          TriangleFetch const *triangle,
                          CurveGeometry::Axes const *curve = nullptr)
    {
        auto rayOrigin = hit.o;
        auto rayDirection = hit.d;
        const float predicted = std::max(1.0e-8f,
            hit.ray_footprint.width + std::max(0.0f, hit.t) *
                hit.ray_footprint.spread);
        auto planeDifferential = [&](Float3 const &dO, Float3 const &dD) {
            const Float3 o = rayOrigin + dO;
            const Float3 d = rayDirection + dD;
            const float denominator = dot(d, hit.n_g);
            if (std::abs(denominator) < 1.0e-6f) return Float3(0.0f);
            const float distance = dot(hit.p - o, hit.n_g) / denominator;
            const Float3 value = o + distance * d - hit.p;
            const float length = value.length();
            if (!isFinite(length) || length > predicted * 8.0f)
                return Float3(0.0f);
            return value;
        };
        if (hit.ray_footprint.exact) {
            hit.dpdx = planeDifferential(
                hit.ray_footprint.dOdx, hit.ray_footprint.dDdx);
            hit.dpdy = planeDifferential(
                hit.ray_footprint.dOdy, hit.ray_footprint.dDdy);
        }
        if (hit.dpdx.is_zero() || hit.dpdy.is_zero()) {
            Float3 axis = std::abs(hit.n_g.x()) < 0.8f
                ? Float3(1.0f,0.0f,0.0f) : Float3(0.0f,1.0f,0.0f);
            Float3 x = cross(axis, hit.n_g).normalize();
            Float3 y = cross(hit.n_g, x).normalize();
            hit.dpdx = predicted * x;
            hit.dpdy = predicted * y;
            hit.texture_footprint.fallback = true;
        }

        Float3 dpdu(0.0f), dpdv(0.0f);
        bool spherePole=false;
        // The steps of a triangle's texture coordinates along its edges.
        float du1=0.0f, dv1=0.0f, du2=0.0f, dv2=0.0f;
        if (triangle) {
            if (triangle->uvs) {
                auto const *mesh = static_cast<Mesh const *>(geom);  // triangle geometry is always a Mesh
                const Float2 uv0 = mesh->texcoords[triangle->index[0]];
                const Float2 uv1 = mesh->texcoords[triangle->index[1]];
                const Float2 uv2 = mesh->texcoords[triangle->index[2]];
                const Float3 e1=triangle->e1;
                const Float3 e2=triangle->e2;
                du1=uv1.u()-uv0.u();
                dv1=uv1.v()-uv0.v();
                du2=uv2.u()-uv0.u();
                dv2=uv2.v()-uv0.v();
                const float determinant=du1*dv2-du2*dv1;
                if (std::abs(determinant)>1.0e-12f) {
                    const float inverse=1.0f/determinant;
                    dpdu=inverse*(dv2*e1-dv1*e2);
                    dpdv=inverse*(-du2*e1+du1*e2);
                }
            }
        } else if (curve) {
            dpdu = curve->dpdu;
            dpdv = curve->dpdv;
        } else if (geom->type == RTC_GEOMETRY_TYPE_SPHERE_POINT) {
            Float3 sphereCenter;
            float radius = 0.0f;
            const bool validSphere = geom->analyticSphere(
                static_cast<unsigned int>(std::max(hit.primid, 0)),
                &sphereCenter, &radius);
            if (!validSphere || !(radius > 0.0f) || !isFinite(radius)) {
                spherePole = true;
                dpdu = Float3(0.0f);
                dpdv = Float3(0.0f);
            } else {
            const float theta = PI - 2.0f*PI*hit.u;
            const float phi = PI*hit.v;
            const float sinPhi=std::sin(phi), cosPhi=std::cos(phi);
            spherePole=std::abs(sinPhi)<1.0e-4f;
            dpdu=2.0f*PI*radius*Float3(
                sinPhi*std::sin(theta),0.0f,-sinPhi*std::cos(theta));
            dpdv=PI*radius*Float3(
                cosPhi*std::cos(theta),-sinPhi,cosPhi*std::sin(theta));
            }
        }
        if (placement) {
            auto transform = [&](Float3 const &v) {
                auto const &m=placement->tangent;
                return Float3(v.x()*m[0]+v.y()*m[3]+v.z()*m[6],
                              v.x()*m[1]+v.y()*m[4]+v.z()*m[7],
                              v.x()*m[2]+v.y()*m[5]+v.z()*m[8]); };
            dpdu=transform(dpdu); dpdv=transform(dpdv);
        }
        const bool edges = triangle && triangle->positions &&
            BaryDerivatives(hit, triangle->e1, triangle->e2, placement);
        const float a=dot(dpdu,dpdu), b=dot(dpdu,dpdv), c=dot(dpdv,dpdv);
        const float determinant=a*c-b*b;
        hit.texture_footprint.filtering = textureFiltering;
        if (determinant > 1.0e-20f && isFinite(determinant)) {
            auto solve = [&](Float3 const &dp, float &du, float &dv) {
                const float x=dot(dp,dpdu), y=dot(dp,dpdv);
                du=(c*x-b*y)/determinant; dv=(a*y-b*x)/determinant; };
            solve(hit.dpdx,hit.texture_footprint.dudx,hit.texture_footprint.dvdx);
            solve(hit.dpdy,hit.texture_footprint.dudy,hit.texture_footprint.dvdy);
            hit.texture_footprint.valid =
                isFinite(hit.texture_footprint.dudx) &&
                isFinite(hit.texture_footprint.dvdx) &&
                isFinite(hit.texture_footprint.dudy) &&
                isFinite(hit.texture_footprint.dvdy);
        }
        if (!hit.texture_footprint.valid && triangle && (edges || !triangle->uvs)) {
            // Coordinates that are constant over the triangle or run along a line
            // have no dP/du and dP/dv, but known steps. Without coordinates all are 0.
            auto const &d = hit.bary_derivatives;
            hit.texture_footprint.dudx = du1*d[0] + du2*d[1];
            hit.texture_footprint.dvdx = dv1*d[0] + dv2*d[1];
            hit.texture_footprint.dudy = du1*d[2] + du2*d[3];
            hit.texture_footprint.dvdy = dv1*d[2] + dv2*d[3];
            hit.texture_footprint.valid = isFinite(hit.texture_footprint.dudx + hit.texture_footprint.dvdx +
                                                   hit.texture_footprint.dudy + hit.texture_footprint.dvdy);
        }
        if(spherePole) {
            const float meridianScale=std::sqrt(std::max(c,1.0e-12f));
            const float dv=std::min(1.0f,predicted/meridianScale);
            hit.texture_footprint={0.5f,dv,0.5f,dv,true,true,textureFiltering};
        }
        else if (!hit.texture_footprint.valid) {
            const float scale=std::sqrt(std::max({a,c,1.0e-12f}));
            const float rho=std::min(1.0f,predicted/scale);
            hit.texture_footprint={rho,0.0f,0.0f,rho,true,true,textureFiltering};
        }
    }

    // The placement a ray hit, read once for what a hit asks of it.
    PlacementRecord const &hitRecord(int id) const { return m_records.known(id); }
    Geometry *geometryOf(PlacementRecord const &record) const { return record.geometry; }
    Material *materialOf(PlacementRecord const &record, unsigned int primitive, unsigned int instance) const
    {
        if (record.binding != PlacementRecord::kNone) {
            PlacementMaterialBinding const &bound = m_bindings[record.binding];
            if (Material *own = bound.triangles.at(size_t(primitive))) return own;
            if (bound.fallback) return bound.fallback;
        }
        return geometryOf(record)->getMaterial(primitive, instance);
    }

    Material *getMaterial(RayHit const &hit)
    {
        return materialOf(hitRecord(hit.geomid), unsigned(hit.primid), unsigned(hit.instid));
    }

    Material *getMaterial(RTCRayHit const &hit)
    {
        const unsigned int placementId =
            hit.hit.instID[0] != RTC_INVALID_GEOMETRY_ID
                ? hit.hit.instID[0] : hit.hit.geomID;
        return materialOf(hitRecord(int(placementId)), hit.hit.primID, hit.hit.instID[0]);
    }

    void commitScene()
    {
        prism::CommitLargeScene(scene);
    }

    std::shared_ptr<const prism::color::ColorManagement> colorManagement;
    RTCDevice *device;
    RTCScene scene;
    // The world-space meshes of a scene that also places Embree instances, in
    // a committed scene of their own with their placement ids (null: they are
    // in `scene`): moving instances rebuilds only `scene`. Trace it through
    // meshesBefore. Set and owned by the public scene's commit.
    RTCScene meshScene = nullptr;
    // Placements disabled in the Embree scene (Hydra visibility). Embree
    // cannot be queried for this; GPU devices mirror the scene from here.
    std::unordered_set<int> disabled_placements;
    Environment *environment;
    // environment is the black background: the scene has no dome (camera
    // rays that escape are then transparent).
    bool noEnvironment = false;
    // Analytic lights (UsdLux shapes); domes are the environment.
    std::vector<prism::SceneLight> lights;
    // Whether lights are linked (linkMasks).
    bool lightLinking = false;
    // BackdropLightBounce::Neutral.
    bool neutralBackdrop = false;
    // Some placement is a shadow catcher (setShadowCatcher).
    bool shadowCatchers = false;
    // What the camera sees behind the scene, and whether its image can hold it.
    struct BackgroundView {
        bool alpha = true;       // the output has an alpha channel
        bool domeVisible = true; // RenderSettings::domeCameraVisibility
        bool backdrop = false;   // a studio backdrop, itself the background
    };
    // The alpha holds what gets through glass to the background: decided here alone,
    // from the placements, their materials and the environment. False without glass.
    PRISM_INTERNAL_API bool transparentBackground(BackgroundView const& view) const;
    // Call it again when any of them changed.
    void setBackgroundView(BackgroundView const& view) { m_transparentBackground = transparentBackground(view); }
    bool transparentBackground() const { return m_transparentBackground; }
    // Whether the background may show through a placement (Material::transmissive; never through curves).
    PRISM_INTERNAL_API bool transmits(int id, Geometry *geometry) const;
    // The coverage of a sample may be any number, with noise like the colour's.
    bool noisyCoverage() const { return shadowCatchers || transparentBackground(); }
    // Heterogeneous volumes (scene/volume_grid.h); null or empty: none.
    std::shared_ptr<const prism::volume::VolumeSet> volumes;
    int rr_min_depth = 4;
    int max_depth = 32;
    // Scattering events in volumes per path (RenderSettings::maxVolumeDepth).
    int max_volume_depth = prism::defaults::kMaxVolumeDepth;
    bool environmentSampling = true;
    // Emissive analytic spheres in the light table (prism:paths:emissiveSphereNee).
    bool emissiveSphereNee = prism::defaults::kEmissiveSphereNee;
    // The other sampling settings (NeeSettings): the GPU devices compile their
    // code into the kernel only when one is on and changes the scene's
    // sampling (samplingOptions here; GpuSceneData::samplingOptions).
    bool separateDome = prism::defaults::kSeparateDome;
    int rouletteMode = 0;
    int sobolGroups = 4;
    bool domeFolding = false;
    // Manifold next-event estimation through smooth solid glass (prism:paths:mnee).
    // Not part of samplingOptions(): no GPU kernel feature depends on it.
    prism::MneeMode mneeMode = prism::MneeMode::Auto;
    // Light paths through smooth surfaces connected to the camera
    // (prism:paths:causticPass). Not part of samplingOptions(): GPU devices
    // have no light-tracing kernel and render as off.
    prism::CausticPassMode causticPassMode = prism::CausticPassMode::Off;
    bool samplingOptions() const
    {
        return emissiveSphereNee || separateDome || rouletteMode != 0 || sobolGroups > 4 || domeFolding;
    }
    prism::TextureFiltering textureFiltering =
        prism::TextureFiltering::Filtered;
    // GPU devices that stream textures (Vulkan) load the mip levels shading
    // asks for instead of whole textures (prism:materials:textureStreaming).
    bool textureStreaming = true;
    // The most texels on the larger side of a material's textures
    // (prism:materials:textureSizeLimit, texture/texture_size_limit.h); 0: no
    // limit. Every device leaves the finer mip levels out. The dome, light
    // textures and displacement are not limited.
    int textureSizeLimit = 0;
    // GPU texture budget in MiB (prism:materials:gpuTextureBudgetMiB); 0 is 45% of the
    // device's memory. Textures beyond it upload at reduced resolution. The
    // front ends set it (their default is PRISM_GPU_TEXTURE_BUDGET_MIB).
    int gpuTextureBudgetMiB = 0;
    // Bits per component (8 or 16; prism:materials:gpuTexturePrecision) of the GPU
    // images whose texels are all k/255 and that have mip levels: 8-bit UNORM
    // rounds their filtered levels to k/255; 16 keeps them exact to 1/65535.
    int gpuTexturePrecision = 8;
    // How GPU devices filter texture lookups (prism:materials:gpuTextureFilter):
    // the hardware sampler, or the CPU's filter in software.
    prism::GpuTextureFilter gpuTextureFilter = prism::GpuTextureFilter::Hardware;
    // USD doubleSided (prism:geometry:honorDoubleSided, off by default): with it, the
    // back faces of single-sided geometry are not hit, unless their material
    // transmits. Single-sided are the placements listed here (Hydra) and the
    // triangles Mesh::single_sided marks (the CLI's merged mesh).
    bool honorDoubleSided = false;
    std::unordered_set<int> single_sided_placements;

    // `state` names this content (0: unnamed); render settings may change under it
    // (texture_plan_scene.cpp compares those it reads). `moves`, when
    // set, lists the visible instances whose transforms are all that differs
    // from state `moves->from`, so a device can update its copy.
    struct InstanceMoves {
        uint64_t from = 0;
        std::vector<int> placements;
    };
    uint64_t state = 0;
    std::shared_ptr<const InstanceMoves> moves;

    // Whether some geometry is single-sided while doubleSided is honoured.
    bool cullsBackFaces() const
    {
        if (!honorDoubleSided) return false;
        if (!single_sided_placements.empty()) return true;
        for (auto const& [id, g] : placements())
            if (auto const* mesh = dynamic_cast<Mesh const*>(g);
                mesh && (mesh->single_sided_all || !mesh->single_sided.empty())) return true;
        return false;
    }

    // Whether a back-face hit on this primitive of this placement is culled.
    bool culledBackFace(int placement, int primitive)
    {
        if (!honorDoubleSided || primitive < 0) return false;
        bool single = single_sided_placements.contains(placement);
        Geometry *placed = placedGeometry(placement);
        if (!placed || placed->type != RTC_GEOMETRY_TYPE_TRIANGLE) return false;
        if (!single) {
            auto const* mesh = dynamic_cast<Mesh const*>(placed);
            single = mesh && (mesh->single_sided_all ||
                (size_t(primitive) < mesh->single_sided.size() && mesh->single_sided[size_t(primitive)]));
        }
        if (!single) return false;
        Material* material = nullptr;
        if (auto const *bound = binding(placement)) {
            material = bound->triangles.at(primitive);
            if (!material) material = bound->fallback;
        }
        if (!material) {
            const unsigned instance = instanced(placement) ? unsigned(placement) : RTC_INVALID_GEOMETRY_ID;
            try { material = placed->getMaterial(primitive, instance); }
            catch (std::exception const&) { material = nullptr; }
        }
        return !(material && material->transmissive());
    }

    // cast_ray that passes through culled back faces (culledBackFace), for
    // the integrator's rays and the primary hits.
    RayHit castRayCulled(prism::PathRay pathRay, bool culling)
    {
        RayHit hit = cast_ray(pathRay);
        if (!culling) return hit;
        for (int crossings = 0; crossings < 64; ++crossings) {
            if (hit.geomid == int(RTC_INVALID_GEOMETRY_ID) || hit.front_face || !culledBackFace(hit.geomid, hit.primid))
                return hit;
            pathRay.ray.tnear = std::nextafter(hit.t, std::numeric_limits<float>::infinity());
            if (!(pathRay.ray.tnear <= pathRay.ray.tfar)) break;
            hit = cast_ray(pathRay);
        }
        RTCRayHit miss{};
        miss.ray = pathRay.ray;
        miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
        RayHit result(miss);
        result.ray_footprint = pathRay.footprint;
        return result;
    }
    RayHit castRayCulled(RTCRay ray, bool culling) { return castRayCulled(prism::PathRay{ray, {}, nullptr}, culling); }

    // -- Motion (src/motion/motion_layer.h)
    //
    // What moves, set by the front end with the static scene (null:
    // nothing). Setting it drops the layer built for the previous inputs.
    void setMotion(std::shared_ptr<const prism::motion::Inputs> inputs)
    {
        std::lock_guard lock(motionCache.mutex);
        motion = inputs && !inputs->empty() ? std::move(inputs) : nullptr;
        motionCache.layer.reset();
    }
    bool hasMotion() const { return motion != nullptr; }
    // The time-stepped scene for a shutter, built on first use and kept until
    // the motion or the shutter changes; null without motion or for a closed
    // shutter. Defined with the CPU device (src/motion/motion_layer.cpp).
    std::shared_ptr<const prism::motion::Layer> motionLayer(prism::Shutter const& shutter);
    void dropMotionLayer()
    {
        std::lock_guard lock(motionCache.mutex);
        motionCache.layer.reset();
    }
    std::shared_ptr<const prism::motion::Inputs> motion;
    struct MotionCache {
        std::mutex mutex;
        std::shared_ptr<const prism::motion::Layer> layer;
        MotionCache() = default;
        MotionCache(MotionCache const &) {}
        MotionCache &operator=(MotionCache const &) { layer.reset(); return *this; }
    } motionCache;

private:
    bool m_transparentBackground = false;
    bool has(int id, uint32_t flag) const
    {
        PlacementRecord const *record = m_records.get(id);
        return record && (record->flags & flag) != 0u;
    }
    void setFlags(int id, uint32_t mask, uint32_t flags)
    {
        if ((m_records.at(id).flags & mask) != flags) m_records[id].flags = (m_records.at(id).flags & ~mask) | flags;
    }
    void setTransform(int id, PlacementTransform const& transform, uint32_t kind)
    {
        if (!m_records.contains(id)) return;
        PlacementRecord& record = m_records[id];
        record.transform = transform;
        record.flags = (record.flags & ~(PlacementRecord::kTransform | PlacementRecord::kFlattened)) | kind;
    }

    prism::PlacementTable<PlacementRecord> m_records;
    prism::SharedValues<PlacementMaterialBinding> m_bindings;
    prism::PlacementTable<std::shared_ptr<const InstancePrimvars>> m_primvars;
};
