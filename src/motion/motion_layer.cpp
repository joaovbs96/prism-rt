// The motion layer of a scene for a shutter (motion_layer.h): built at the
// first blurring render of a device; its Embree hierarchies are committed by
// the CPU device only.

#include "motion_layer.h"

#include "scene/geometry.h"
#include "scene/scene_manager.h"

#include <tbb/parallel_for.h>

#include <chrono>
#include <cstring>
#include <iostream>
#include <sstream>
#include <type_traits>

namespace prism::motion {
namespace {

using Clock = std::chrono::steady_clock;

double Seconds(Clock::time_point start) { return std::chrono::duration<double>(Clock::now() - start).count(); }

// The bounds of a geometry's static Embree vertices (its prototype space:
// baked geometry in world space).
Box GeometryBounds(Geometry* geometry)
{
    Box box;
    if (!geometry || !geometry->geom) return box;
    auto const* v = static_cast<float const*>(rtcGetGeometryBufferData(geometry->geom, RTC_BUFFER_TYPE_VERTEX, 0));
    if (!v) return box;
    if (geometry->type == RTC_GEOMETRY_TYPE_SPHERE_POINT) {
        for (int i = 0; i < geometry->vertex_count; ++i) {
            const float* s = v + 4 * size_t(i);
            box.add(s[0] - s[3], s[1] - s[3], s[2] - s[3]);
            box.add(s[0] + s[3], s[1] + s[3], s[2] + s[3]);
        }
    } else {
        for (int i = 0; i < geometry->vertex_count; ++i) box.add(v[3 * i], v[3 * i + 1], v[3 * i + 2]);
    }
    return box;
}

double Diagonal(Box const& box)
{
    if (box.empty()) return 0.0;
    double d = 0.0;
    for (int i = 0; i < 3; ++i) d += (box.upper[i] - box.lower[i]) * (box.upper[i] - box.lower[i]);
    return std::sqrt(d);
}

// Whether the interior steps of `at` lie within `tolerance` of the straight
// line between its first and last (positions; sphere centres and radii).
bool Linear(std::vector<GeometryAt> const& at, double tolerance)
{
    const size_t n = at.size();
    if (n <= 2) return true;
    GeometryAt const& a = at.front();
    GeometryAt const& b = at.back();
    for (size_t k = 1; k + 1 < n; ++k) {
        const float f = float(k) / float(n - 1);
        GeometryAt const& m = at[k];
        if (m.vertices.size() != a.vertices.size() || m.spheres.size() != a.spheres.size()) return false;
        for (size_t i = 0; i < m.vertices.size(); ++i) {
            const Float3 expected = a.vertices[i] + f * (b.vertices[i] - a.vertices[i]);
            if (double((m.vertices[i] - expected).length()) > tolerance) return false;
        }
        for (size_t i = 0; i + 3 < m.spheres.size(); i += 4) {
            double d = 0.0;
            for (size_t c = 0; c < 4; ++c) {
                const float expected = a.spheres[i + c] + f * (b.spheres[i + c] - a.spheres[i + c]);
                d = std::max(d, double(std::abs(m.spheres[i + c] - expected)));
            }
            if (d > tolerance) return false;
        }
    }
    return true;
}

// Whether every step's values equal the static ones (within float noise).
template <class T>
bool Unchanged(std::vector<GeometryAt> const& at, std::vector<T> GeometryAt::*member, std::vector<T> const& reference)
{
    for (GeometryAt const& g : at) {
        std::vector<T> const& values = g.*member;
        if (values.size() != reference.size()) return false;
        if constexpr (std::is_same_v<T, float>) {
            for (size_t i = 0; i < values.size(); ++i)
                if (std::abs(values[i] - reference[i]) > 1e-6f) return false;
        } else {
            for (size_t i = 0; i < values.size(); ++i)
                if (std::abs(values[i].x() - reference[i].x()) > 1e-6f ||
                    std::abs(values[i].y() - reference[i].y()) > 1e-6f ||
                    std::abs(values[i].z() - reference[i].z()) > 1e-6f)
                    return false;
        }
    }
    return true;
}

// The time-stepped copy of a prototype's geometry from its steps; null when
// the counts do not match the static geometry. Indices stay the static
// mesh's; normals and tangents are kept only when they move.
std::shared_ptr<DeformedSteps> BuildSteps(RTCDevice device, Geometry* geometry, std::vector<GeometryAt>& at)
{
    const unsigned steps = unsigned(at.size());
    auto result = std::make_shared<DeformedSteps>();
    result->steps = steps;
    if (geometry->type == RTC_GEOMETRY_TYPE_TRIANGLE) {
        auto* mesh = dynamic_cast<Mesh*>(geometry);
        if (!mesh || mesh->indices.empty()) return nullptr;
        const size_t vertices = mesh->vertices.size();
        for (GeometryAt const& g : at)
            if (g.vertices.size() != vertices || g.normals.size() != vertices ||
                (!g.tangents.empty() && g.tangents.size() != 4 * vertices))
                return nullptr;
        RTCGeometry geom = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_TRIANGLE);
        rtcSetGeometryTimeStepCount(geom, steps);
        for (unsigned k = 0; k < steps; ++k) {
            auto* buffer = static_cast<Float3*>(rtcSetNewGeometryBuffer(geom, RTC_BUFFER_TYPE_VERTEX, k,
                                                                         RTC_FORMAT_FLOAT3, sizeof(Float3), vertices));
            std::memcpy(static_cast<void*>(buffer), at[k].vertices.data(), vertices * sizeof(Float3));
        }
        // The static mesh's indices (it outlives the layer: the layer goes
        // with the scene's revision).
        rtcSetSharedGeometryBuffer(geom, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT3, mesh->indices.data(), 0,
                                   3 * sizeof(unsigned), mesh->indices.size() / 3);
        rtcCommitGeometry(geom);
        result->geometry = geom;
        result->elements = vertices;
        result->vertexBytes = size_t(steps) * vertices * sizeof(Float3);
        if (!Unchanged(at, &GeometryAt::normals, mesh->normals)) {
            result->normals.resize(steps);
            for (unsigned k = 0; k < steps; ++k) result->normals[k] = std::move(at[k].normals);
            result->normalBytes = size_t(steps) * vertices * sizeof(Float3);
        }
        bool tangents = true;
        for (GeometryAt const& g : at) tangents = tangents && !g.tangents.empty();
        if (tangents && !Unchanged(at, &GeometryAt::tangents, mesh->tangents)) {
            result->tangents.resize(steps);
            for (unsigned k = 0; k < steps; ++k) result->tangents[k] = std::move(at[k].tangents);
            result->tangentBytes = size_t(steps) * vertices * 4 * sizeof(float);
        }
    } else if (geometry->type == RTC_GEOMETRY_TYPE_SPHERE_POINT) {
        const size_t spheres = size_t(std::max(0, geometry->vertex_count));
        if (!spheres) return nullptr;
        for (GeometryAt const& g : at)
            if (g.spheres.size() != 4 * spheres) return nullptr;
        RTCGeometry geom = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_SPHERE_POINT);
        rtcSetGeometryTimeStepCount(geom, steps);
        for (unsigned k = 0; k < steps; ++k) {
            auto* buffer = static_cast<float*>(rtcSetNewGeometryBuffer(geom, RTC_BUFFER_TYPE_VERTEX, k,
                                                                        RTC_FORMAT_FLOAT4, 4 * sizeof(float), spheres));
            std::memcpy(buffer, at[k].spheres.data(), 4 * spheres * sizeof(float));
        }
        rtcCommitGeometry(geom);
        result->geometry = geom;
        result->elements = spheres;
        result->spheres = true;
        result->sphereBytes = size_t(steps) * spheres * 4 * sizeof(float);
    } else {
        return nullptr;
    }
    result->scene = rtcNewScene(device);
    rtcAttachGeometry(result->scene, result->geometry);
    return result;
}

// The time-stepped copy of a deforming prototype in its static geometry's
// space: evaluated at the uniform steps its authored samples ask for, kept
// at two steps when the others lie on the line between them (linear
// motion); null when it cannot be evaluated (it then renders static).
std::shared_ptr<DeformedSteps> BuildDeformed(RTCDevice device, Deformer const& deformer, Shutter const& shutter)
{
    Geometry* geometry = deformer.geometry;
    if (!geometry || !deformer.evaluate) return nullptr;
    const unsigned steps = StepCount(shutter, deformer.times, deformer.minimumSteps);
    std::vector<GeometryAt> at(steps);
    std::vector<char> ok(steps, 0);
    tbb::parallel_for(0u, steps, [&](unsigned k) {
        try {
            ok[k] = deformer.evaluate(StepTime(shutter, k, steps), at[k]) ? 1 : 0;
        } catch (std::exception const&) {
            ok[k] = 0;
        }
    });
    for (char good : ok)
        if (!good) return nullptr;
    if (steps > 2 && Linear(at, kStepTolerance * Diagonal(GeometryBounds(geometry)))) {
        std::vector<GeometryAt> ends(2);
        ends[0] = std::move(at.front());
        ends[1] = std::move(at.back());
        at = std::move(ends);
    }
    return BuildSteps(device, geometry, at);
}

void SetStepTransform(RTCGeometry instance, unsigned step, TransformSteps const& steps)
{
    if (steps.quaternion) {
        Decomposition const& d = steps.decompositions[step];
        RTCQuaternionDecomposition q;
        rtcInitQuaternionDecomposition(&q);
        q.scale_x = float(d.scale[0]);
        q.scale_y = float(d.scale[1]);
        q.scale_z = float(d.scale[2]);
        q.skew_xy = float(d.skew[0]);
        q.skew_xz = float(d.skew[1]);
        q.skew_yz = float(d.skew[2]);
        q.shift_x = float(d.shift[0]);
        q.shift_y = float(d.shift[1]);
        q.shift_z = float(d.shift[2]);
        q.quaternion_r = float(d.quaternion[0]);
        q.quaternion_i = float(d.quaternion[1]);
        q.quaternion_j = float(d.quaternion[2]);
        q.quaternion_k = float(d.quaternion[3]);
        q.translation_x = float(d.translation[0]);
        q.translation_y = float(d.translation[1]);
        q.translation_z = float(d.translation[2]);
        rtcSetGeometryTransformQuaternion(instance, step, &q);
        return;
    }
    Matrix4d const& world = steps.matrices[step];
    float matrix[16];
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) matrix[c * 4 + r] = float(world[size_t(c)][r]);
    rtcSetGeometryTransform(instance, step, RTC_FORMAT_FLOAT4X4_COLUMN_MAJOR, matrix);
}

std::string Bytes(size_t bytes)
{
    std::ostringstream out;
    out.precision(3);
    if (bytes < 1024) out << bytes << " B";
    else if (bytes < 1024 * 1024) out << double(bytes) / 1024.0 << " KiB";
    else out << double(bytes) / (1024.0 * 1024.0) << " MiB";
    return out.str();
}

} // namespace

void Layer::commit() const
{
    std::call_once(m_committed, [this] {
        const auto start = Clock::now();
        for (RTCScene s : uncommitted) rtcCommitScene(s);
        if (scene) rtcCommitScene(scene);
        bvhSeconds = Seconds(start);
        std::ostringstream report;
        report.precision(3);
        report << "PrismRT: motion blur: Embree hierarchies of the steps built in " << bvhSeconds << " s\n";
        std::cout << report.str() << std::flush;
    });
}

std::shared_ptr<const Layer> BuildLayer(SceneManager& scene, Inputs const& inputs, Shutter const& shutter)
{
    const auto start = Clock::now();
    auto layer = std::make_shared<Layer>();
    layer->shutter = shutter;
    layer->timeCodesPerSecond = inputs.timeCodesPerSecond;
    RTCDevice device = *scene.device;
    layer->scene = rtcNewScene(device);
    std::unordered_map<Deformer const*, std::shared_ptr<DeformedSteps>> deformed;
    size_t movingCount = 0;
    auto count = [&](unsigned steps) {
        ++layer->placementsBySteps[steps];
        layer->steps = std::max(layer->steps, steps);
    };
    for (auto const& [id, geometry] : scene.geometry) {
        // World-space meshes of the static scene's own mesh scene too: the layer places everything.
        RTCGeometry attached = scene.attachedGeometry(unsigned(id));
        if (!attached) continue;
        auto input = inputs.placements.find(id);
        if (input == inputs.placements.end() || scene.disabled_placements.contains(id)) {
            rtcAttachGeometryByID(layer->scene, attached, unsigned(id));
            continue;
        }
        PlacementMotion const& placement = input->second;
        const bool rigid = Animated(placement.transform);
        std::shared_ptr<DeformedSteps> deformation;
        if (placement.deformer) {
            auto [found, added] = deformed.try_emplace(placement.deformer.get());
            if (added) {
                found->second = BuildDeformed(device, *placement.deformer, shutter);
                if (found->second) {
                    DeformedSteps const& d = *found->second;
                    layer->memory.vertices += d.vertexBytes;
                    layer->memory.normals += d.normalBytes;
                    layer->memory.tangents += d.tangentBytes;
                    layer->memory.spheres += d.sphereBytes;
                    ++layer->deformedPrototypes;
                    layer->uncommitted.push_back(d.scene);
                }
            }
            deformation = found->second;
        }
        if (!rigid && !deformation) {
            rtcAttachGeometryByID(layer->scene, attached, unsigned(id));
            continue;
        }
        MovingPlacement moving;
        moving.flipWithMirror = placement.flipWithMirror;
        moving.deformed = deformation;
        if (placement.baked && !rigid) {
            // Deformation only: the deformed copy is in world space too.
            rtcAttachGeometryByID(layer->scene, deformation->geometry, unsigned(id));
            count(deformation->steps);
            layer->moving.emplace(id, std::move(moving));
            layer->movingIds.insert(id);
            ++movingCount;
            continue;
        }
        RTCScene prototype = nullptr;
        if (deformation) {
            prototype = deformation->scene;
        } else if (placement.baked) {
            // The baked geometry itself, in a scene of its own: placed from
            // world space by its frame-time transform undone (the pivot).
            RTCScene own = rtcNewScene(device);
            rtcAttachGeometry(own, attached);
            layer->prototypes.emplace_back(own);
            rtcReleaseScene(own);
            layer->uncommitted.push_back(own);
            prototype = own;
        } else {
            prototype = placement.prototype.get();
        }
        if (!prototype) {
            rtcAttachGeometryByID(layer->scene, attached, unsigned(id));
            continue;
        }
        if (rigid) {
            const Matrix4d pivot = placement.baked ? placement.attached.inverse() : Matrix4d();
            const unsigned steps = TransformStepCount(placement.transform, pivot, shutter, GeometryBounds(geometry));
            moving.transform = MakeTransformSteps(placement.transform, pivot, shutter, steps);
            if (placement.baked) moving.object = placement.attached;
        } else {
            moving.transform.matrices = {placement.attached};
        }
        layer->memory.transforms += moving.transform.bytes();
        count(std::max<unsigned>(unsigned(moving.transform.size()), deformation ? deformation->steps : 1u));
        RTCGeometry instance = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_INSTANCE);
        rtcSetGeometryInstancedScene(instance, prototype);
        rtcSetGeometryTimeStepCount(instance, unsigned(moving.transform.size()));
        for (unsigned k = 0; k < moving.transform.size(); ++k) SetStepTransform(instance, k, moving.transform);
        rtcCommitGeometry(instance);
        rtcAttachGeometryByID(layer->scene, instance, unsigned(id));
        rtcReleaseGeometry(instance);
        layer->moving.emplace(id, std::move(moving));
        layer->movingIds.insert(id);
        ++movingCount;
    }
    // Analytic lights: their motion relative to their static pose.
    for (auto const& [index, light] : inputs.lights) {
        if (index >= scene.lights.size() || !Animated(light.transform)) continue;
        MovingLight moving;
        const Matrix4d pivot = light.attached.inverse();
        // The light's local unit cube in world space (its size is not known
        // here; UsdLux shapes are about that size in their own space).
        Box box;
        for (int c = 0; c < 8; ++c) {
            const Vec3d p = light.attached.transform(Vec3d((c & 1) ? 1.0 : -1.0, (c & 2) ? 1.0 : -1.0,
                                                           (c & 4) ? 1.0 : -1.0));
            box.add(p[0], p[1], p[2]);
        }
        const unsigned steps = TransformStepCount(light.transform, pivot, shutter, box);
        moving.relative = MakeTransformSteps(light.transform, pivot, shutter, steps);
        layer->memory.transforms += moving.relative.bytes();
        layer->lights.emplace(index, std::move(moving));
    }
    // Only lights move: rays trace the static scene (no top level to build).
    if (layer->moving.empty()) {
        rtcReleaseScene(layer->scene);
        layer->scene = nullptr;
    }
    layer->buildSeconds = Seconds(start);
    std::ostringstream report;
    report.precision(3);
    report << "PrismRT: motion blur: shutter [" << shutter.open << ", " << shutter.close << "], " << movingCount
           << " moving placement(s) (";
    bool first = true;
    for (auto const& [steps, placements] : layer->placementsBySteps) {
        report << (first ? "" : ", ") << placements << " with " << steps << " steps";
        first = false;
    }
    if (first) report << "none";
    report << "), " << layer->deformedPrototypes << " deformed prototype(s), " << layer->lights.size()
           << " moving light(s); steps hold transforms " << Bytes(layer->memory.transforms) << ", vertices "
           << Bytes(layer->memory.vertices) << ", normals " << Bytes(layer->memory.normals) << ", tangents "
           << Bytes(layer->memory.tangents) << ", spheres " << Bytes(layer->memory.spheres) << "; built in "
           << layer->buildSeconds << " s\n";
    std::cout << report.str() << std::flush;
    return layer;
}

} // namespace prism::motion

std::shared_ptr<const prism::motion::Layer> SceneManager::motionLayer(prism::Shutter const& shutter)
{
    if (!prism::motion::Open(shutter)) return nullptr;
    std::lock_guard lock(motionCache.mutex);
    if (!motion) return nullptr;
    if (motionCache.layer && motionCache.layer->shutter == shutter) return motionCache.layer;
    motionCache.layer = prism::motion::BuildLayer(*this, *motion, shutter);
    return motionCache.layer;
}
