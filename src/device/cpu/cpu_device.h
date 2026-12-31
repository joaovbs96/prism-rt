#pragma once

#include "core/internal_export.h"
#include "device/device.h"
#include "integrator/cpp/hlsl_math.h"

#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace prism::motion { struct Layer; }

namespace prism::device {

struct CausticChoice;
struct MneeGlassBounds;

struct LightTable;
class OpaqueOccluders;
struct CpuVolumes;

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
    // Where its light paths are aimed at (CausticTargets). Null: not built,
    // or nowhere; only frames that trace them build it (CpuDevice::AimedScene).
    std::shared_ptr<const std::vector<float4>> causticAim;
    // Its choice of lights with that list; null: the light table's (LightTable::causticAlias).
    std::shared_ptr<const CausticChoice> causticChoice;
    // The caustic pass's light paths per camera sample (CausticPathsPerSample).
    float causticPathsPerSample = 1.0f;
    // A blurring render's motion layer (its light table leaves the moving
    // emitters out); null: the static scene.
    std::shared_ptr<const prism::motion::Layer> motion;
    // The scene's volumes (cpu_volumes.h; null: none).
    std::shared_ptr<const CpuVolumes> volumes;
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
    RTCRayHit Intersect(SceneManager& scene, prism::PathRay const& ray) override;
    void SceneChanged(SceneManager& scene) override;
    void Prepare(SceneManager& scene) override { (void)PreparedScene(scene); }

private:
    // The scene's CpuSceneState, cached until it changes; for a camera whose
    // motion is active, the state of the scene's motion layer for its
    // shutter (the static one when nothing in the scene moves).
    std::shared_ptr<const CpuSceneState> PreparedScene(SceneManager& scene, prism::CameraMotion const* motion = nullptr);

    // The state of a frame that renders with the caustic pass: with the
    // targets of its light paths, built once per state by the first such
    // frame. Null: `stop` was true first.
    std::shared_ptr<const CpuSceneState> AimedScene(SceneManager& scene, std::shared_ptr<const CpuSceneState> const& state,
                                                    std::function<bool()> const& stop);

    std::mutex m_stateMutex;
    SceneManager const* m_stateOf = nullptr;
    std::shared_ptr<const CpuSceneState> m_state;
    // The blurring state (m_stateOf's), and the layer it was built for.
    std::shared_ptr<const CpuSceneState> m_motionState;
    // AimedScene's last result and the state it was built for. Its own mutex:
    // frames without the pass do not wait while the targets are built.
    std::timed_mutex m_aimMutex;
    std::shared_ptr<const CpuSceneState> m_aimOf, m_aimed;
    // What RenderPass keeps from one pass to the next (cpu_device.cpp).
    struct PassCache;
    std::unique_ptr<PassCache> m_pass;
};

} // namespace prism::device
