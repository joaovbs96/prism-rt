#pragma once

// What moves in a scene revision, and the time-stepped Embree scene the CPU
// device traces it with (docs/motion_blur.md).
//
// The front ends build the static scene exactly as without motion (the
// instant of the frame time), so a render with motion blur off is the image
// it always was. Beside it they record, per placement that moves, its
// transform samples and, for deforming prototypes, how to evaluate their
// geometry at a time (Inputs), and the transform samples of analytic lights
// that move. When a render blurs, the device asks the scene for the layer of
// its shutter (SceneManager::motionLayer): a second top-level Embree scene
// with the same placement ids, in which the placements that do not move are
// the static scene's own Embree geometry and the moving ones are instances
// with their own time steps over the shutter (authored samples resampled
// onto them by bracketing; rotations by quaternion decomposition) over the
// static prototypes, or over time-stepped copies of the deforming ones.
//
// The steps hold only what changes (docs/motion_blur.md): each moving placement takes the fewest steps that follow its
// motion (2 for linear motion), a mesh the static scene baked into world
// space is instanced as it is (its frame-time transform undone by the
// instance's pivot, not by a copy), and deformed copies keep their per-step
// positions and only the normals and tangents that move; indices, texture
// coordinates and primvars stay the static prototype's. The GPU devices read
// the same steps (one instant per pass) without building the Embree
// hierarchies, which the CPU device commits on its first blurring render.

#include <prism/types.h>

#include "motion.h"
#include "core/math_types.h"
#include "prism/math/matrix4d.h"

#include <embree4/rtcore.h>

#include <array>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class Geometry;
class SceneManager;

namespace prism::motion {

// A deforming prototype's geometry at one time, in the static geometry's own
// space, with its element counts: meshes their vertices and normals (and
// tangents, 4 floats per vertex, or none: the static ones); spheres their
// centres and radii (4 floats per sphere).
struct GeometryAt {
    std::vector<Float3> vertices, normals;
    std::vector<float> tangents;
    std::vector<float> spheres;
};

// How a prototype deforms; shared by its placements.
struct Deformer {
    Geometry* geometry = nullptr;     // the static geometry (topology, uvs, materials)
    std::vector<double> times;        // authored sample times (the most steps it may need)
    unsigned minimumSteps = 2;        // accelerations may want more than two
    // The geometry at a time; false: it cannot be evaluated (the prototype
    // renders static).
    std::function<bool(double time, GeometryAt& out)> evaluate;
};

// A reference to an Embree scene for the inputs' lifetime.
class RetainedScene {
public:
    RetainedScene() = default;
    explicit RetainedScene(RTCScene scene) : m_scene(scene)
    {
        if (m_scene) rtcRetainScene(m_scene);
    }
    RetainedScene(RetainedScene const& o) : RetainedScene(o.m_scene) {}
    RetainedScene& operator=(RetainedScene const& o)
    {
        if (this != &o) {
            RetainedScene copy(o);
            std::swap(m_scene, copy.m_scene);
        }
        return *this;
    }
    ~RetainedScene()
    {
        if (m_scene) rtcReleaseScene(m_scene);
    }
    RTCScene get() const { return m_scene; }

private:
    RTCScene m_scene = nullptr;
};

// A placement that moves (by its transform, its geometry, or both).
struct PlacementMotion {
    // Local to world over time (one sample or none: placed as in the static
    // scene, at `attached`).
    Sampled<Matrix4d> transform;
    // The transform the static scene placed it with: the instance's world,
    // or for geometry attached directly (baked into world space, `baked`)
    // the world it was baked with. A baked placement that moves becomes an
    // instance of its baked geometry at transform(t) after inverse(attached).
    Matrix4d attached;
    bool baked = false;
    // Mirroring transforms flip triangle winding (not sphere winding).
    bool flipWithMirror = true;
    RetainedScene prototype;          // instanced: the static prototype scene
    std::shared_ptr<const Deformer> deformer;  // null: rigid
};

// An analytic light (SceneManager::lights) that moves: its world transform
// over time and the one the static scene placed it with.
struct LightMotion {
    Sampled<Matrix4d> transform;
    Matrix4d attached;
};

// A revision's motion inputs (SceneManager::motion), set by the front end
// with the static scene.
struct Inputs {
    std::unordered_map<int, PlacementMotion> placements;  // by placement id
    std::unordered_map<size_t, LightMotion> lights;       // by index in SceneManager::lights
    double timeCodesPerSecond = 24.0;
    bool empty() const { return placements.empty() && lights.empty(); }
};

// The time-stepped copy of a deforming prototype: its positions per step (in
// the Embree geometry's vertex buffers), and the shading attributes that
// change.
struct DeformedSteps {
    RTCGeometry geometry = nullptr;   // time-stepped
    RTCScene scene = nullptr;         // a prototype scene holding it (instanced placements)
    unsigned steps = 0;
    size_t elements = 0;              // vertices, or spheres
    bool spheres = false;
    // Per step; empty when they do not move (the static mesh's).
    std::vector<std::vector<Float3>> normals;
    std::vector<std::vector<float>> tangents;
    size_t vertexBytes = 0, normalBytes = 0, tangentBytes = 0, sphereBytes = 0;
    DeformedSteps() = default;
    DeformedSteps(DeformedSteps const&) = delete;
    DeformedSteps& operator=(DeformedSteps const&) = delete;
    ~DeformedSteps()
    {
        if (scene) rtcReleaseScene(scene);
        if (geometry) rtcReleaseGeometry(geometry);
    }
    // Step k's positions: 3 floats per vertex, or 4 per sphere (centre, radius).
    float const* positions(unsigned k) const
    {
        return geometry ? static_cast<float const*>(rtcGetGeometryBufferData(geometry, RTC_BUFFER_TYPE_VERTEX, k))
                        : nullptr;
    }
};

// A moving placement of a layer.
struct MovingPlacement {
    // The instance transform over its steps (empty: geometry attached
    // directly, which only deforms).
    TransformSteps transform;
    bool flipWithMirror = true;
    std::shared_ptr<const DeformedSteps> deformed;
    // The prim's object space in the instanced geometry's space: the
    // identity, or for geometry baked into world space the world it was
    // baked with. Object to world at `time` is object * transformAt(time).
    Matrix4d object;

    // The instance transform at Embree time `time` in [0, 1], interpolated
    // as Embree interpolates it.
    Matrix4d transformAt(float time) const { return transform.at(time); }
};

// An analytic light that moves: its world transform at a time after the
// inverse of its static one (applied to the static light's record).
struct MovingLight {
    TransformSteps relative;
};

// Bilinear-in-time weights of a deformed attribute: steps k and k + 1, and
// the weight of k + 1.
inline void StepWeights(size_t count, float time, size_t* k, float* f)
{
    if (count <= 1) {
        *k = 0;
        *f = 0.0f;
        return;
    }
    const float scaled = std::clamp(time, 0.0f, 1.0f) * float(count - 1);
    *k = std::min(size_t(scaled), count - 2);
    *f = scaled - float(*k);
}

// A scene's motion for one shutter (SceneManager::motionLayer).
struct Layer {
    Shutter shutter;
    unsigned steps = 1;               // the most of any moving placement
    RTCScene scene = nullptr;         // the time-stepped top level
    std::unordered_map<int, MovingPlacement> moving;
    std::unordered_set<int> movingIds;
    std::unordered_map<size_t, MovingLight> lights;   // by index in SceneManager::lights
    double timeCodesPerSecond = 24.0;
    // Prototype scenes the layer made (baked geometry placed by instances).
    std::vector<RetainedScene> prototypes;
    // The memory report: the bytes of the steps by kind, the placements by
    // step count, and the time the layer took (evaluation and Embree
    // geometry; the hierarchies when committed).
    struct Memory {
        size_t transforms = 0, vertices = 0, normals = 0, tangents = 0, spheres = 0;
        size_t total() const { return transforms + vertices + normals + tangents + spheres; }
    } memory;
    std::map<unsigned, size_t> placementsBySteps;
    size_t deformedPrototypes = 0;
    double buildSeconds = 0.0;
    mutable double bvhSeconds = 0.0;

    Layer() = default;
    Layer(Layer const&) = delete;
    Layer& operator=(Layer const&) = delete;
    ~Layer()
    {
        if (scene) rtcReleaseScene(scene);
    }
    MovingPlacement const* find(int placement) const
    {
        auto found = moving.find(placement);
        return found == moving.end() ? nullptr : &found->second;
    }
    // A sample time (time codes) as Embree's ray time over the steps.
    float rayTime(double time) const
    {
        const double span = shutter.close - shutter.open;
        if (!(span > 0.0)) return 0.0f;
        return float(std::clamp((time - shutter.open) / span, 0.0, 1.0));
    }
    // Builds the Embree hierarchies of the layer for tracing (the CPU
    // device), once: the prototype scenes it made, then the top level.
    void commit() const;

    // The scenes commit() builds, prototypes first.
    std::vector<RTCScene> uncommitted;

private:
    mutable std::once_flag m_committed;
};

// The layer of `inputs` for an open shutter over the scene's static Embree
// scene (SceneManager::motionLayer calls it; prints a one-line memory and
// build-time report).
std::shared_ptr<const Layer> BuildLayer(SceneManager& scene, Inputs const& inputs, Shutter const& shutter);

} // namespace prism::motion
