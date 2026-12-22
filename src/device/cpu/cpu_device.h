#pragma once

#include "core/internal_export.h"
#include "device/device.h"

#include <memory>
#include <mutex>

namespace prism::motion { struct Layer; }

namespace prism::device {

class CpuPlacements;
struct MneeGlassBounds;

struct LightTable;
class OpaqueOccluders;

// While one lives, blurring CPU renders take one instant per pass, as the GPU
// devices do (PRISM_MOTION_TIME=pass).
struct MotionTimePerPass {
    MotionTimePerPass();
    ~MotionTimePerPass();
    MotionTimePerPass(MotionTimePerPass const&) = delete;
};

// Per-scene state of the CPU device, rebuilt when the scene changes.
struct CpuSceneState {
    // The primitives that always block shadow rays.
    std::shared_ptr<const OpaqueOccluders> occluders;
    // Back faces of single-sided geometry are culled (SceneManager::cullsBackFaces).
    bool culling = false;
    std::shared_ptr<const LightTable> lights;
    // Manifold next-event estimation runs (MneeSceneEnabled), and the boxes
    // around its glass (MneeGlassBoxes).
    bool mnee = false;
    std::shared_ptr<const MneeGlassBounds> mneeGlass;
    // The caustic pass runs (CausticPassSceneEnabled; `lights` holds its
    // alias table).
    bool caustic = false;
    // Per-placement facts the integrator reads per hit (cpu_placements.h);
    // they point into the scene and `lights`.
    std::shared_ptr<const CpuPlacements> placements;
    // A blurring render's motion layer (its light table leaves the moving
    // emitters out); null: the static scene.
    std::shared_ptr<const prism::motion::Layer> motion;
};

// CPU rendering (Embree intersection, TBB parallelism, MDL native code): the
// shared integrator (shaders/integrator) on a CPU backend. Keeps the scene's prepared
// state (CpuSceneState) until SceneChanged, and what passes share (PassCache).
class PRISM_INTERNAL_API CpuDevice final : public RenderDevice {
public:
    CpuDevice();
    ~CpuDevice() override;
    DeviceInfo Info() const override;
    std::vector<float> RenderImage(SceneManager& scene, ImageRequest const& request) override;
    void RenderPass(SceneManager& scene, PassRequest const& request) override;
    bool RenderPreview(SceneManager& scene, PreviewRequest const& request) override;
    void RenderPrimaryGuides(SceneManager& scene, PrimaryGuidesRequest const& request) override;
    RTCRayHit Intersect(SceneManager& scene, prism::PathRay const& ray) override;
    void SceneChanged(SceneManager& scene) override;
    void Prepare(SceneManager& scene) override { (void)PreparedScene(scene); }

private:
    // The scene's CpuSceneState, cached until it changes; for a camera whose
    // motion is active, the state of the scene's motion layer for its
    // shutter (the static one when nothing in the scene moves).
    std::shared_ptr<const CpuSceneState> PreparedScene(SceneManager& scene, prism::CameraMotion const* motion = nullptr);

    std::mutex m_stateMutex;
    SceneManager const* m_stateOf = nullptr;
    std::shared_ptr<const CpuSceneState> m_state;
    // The blurring state (m_stateOf's), and the layer it was built for.
    std::shared_ptr<const CpuSceneState> m_motionState;
    // What RenderPass keeps from one pass to the next (cpu_device.cpp).
    struct PassCache;
    std::unique_ptr<PassCache> m_pass;
};

} // namespace prism::device
