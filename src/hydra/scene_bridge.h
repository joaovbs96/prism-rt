#pragma once

#include "cache/cache.h"
#include "device/device.h"
#include "color/color_management.h"
#include "core/progress.h"
#include "renderer/render_defaults.h"
#include "renderer/renderer_options.h"
#include "renderer/viewport_defaults.h"
#include "texture/texture_service.h"
#include "host_thread_priority.h"
#include "published_pick_scene.h"
#include "render_drive.h"

#include "pxr/base/gf/matrix4d.h"
#include "pxr/usd/sdf/path.h"
#include "pxr/base/gf/vec4f.h"
#include "pxr/imaging/hd/aov.h"
#include "pxr/imaging/hd/sceneIndex.h"
#include "pxr/base/vt/dictionary.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE
class HdRenderThread;
class PrismRenderBuffer;
class HdRenderBuffer;
PXR_NAMESPACE_CLOSE_SCOPE

namespace prism::hydra {

// prism:preview:minScale by default in an interactive host and in a batch one.
inline constexpr float kInteractivePreviewMinScale = 0.1f;
inline constexpr float kBatchPreviewMinScale = 0.5f;

struct RenderSettings;
// The scale of media the settings give the scene (SceneManager::
// metersPerUnit): 1 in scene media units; in auto media units the host's
// metres per unit, else USD's fallback for a stage that authors none.
float MediaScale(RenderSettings const &settings);

struct RenderSettings {
    // Defaults shared with the CLI and prism_hydra_render (render_defaults.h).
    int samples = prism::defaults::kSamplesPerPixel;
    int maxDepth = prism::defaults::kMaxDepth;
    int rouletteDepth = prism::defaults::kRouletteDepth;
    int maxVolumeDepth = prism::defaults::kMaxVolumeDepth;
    int seed = int(prism::defaults::kSeed);
    // The radiance clamps (RenderSettings::indirectClamp).
    float indirectClamp = prism::defaults::kIndirectClamp;
    float directClamp = prism::defaults::kDirectClamp;
    float sampleClamp = prism::defaults::kSampleClamp;
    // prism:color:exposure: stops on top of the camera's exposure; scales the
    // colour, the denoised colour and the radiance AOVs.
    float exposure = prism::defaults::kExposure;
    // Adaptive sampling error threshold (0 disables); `samples` is then the
    // per-pixel maximum.
    float adaptiveThreshold = prism::defaults::kAdaptiveThreshold;
    int adaptiveMinSamples = prism::defaults::kAdaptiveMinSamples;
    // Wall-clock limit of an accumulation in seconds (0: none): refinement
    // stops and reports convergence at the first pass boundary past it.
    double timeLimitSeconds = prism::defaults::kTimeLimitSeconds;
    // Mesh conversion (prism:geometry:subdivisionLevel and so on); their defaults
    // come from the PRISM_* environment variables. Process-wide, like the
    // colour management.
    int subdivisionLevel = prism::defaults::FromEnvironment().subdivisionLevel;
    int subdivisionMaxFaces = prism::defaults::FromEnvironment().subdivisionMaxFaces;
    int subdivisionBudgetFaces = prism::defaults::FromEnvironment().subdivisionBudgetFaces;
    int displacementLevel = prism::defaults::FromEnvironment().displacementLevel;
    int displacementMaxFaces = prism::defaults::FromEnvironment().displacementMaxFaces;
    // The diameter of curves without widths (prism:geometry:defaultCurveWidth).
    double defaultCurveWidth = prism::defaults::FromEnvironment().defaultCurveWidth;
    // How finely cubic curves are divided (prism:geometry:curveAcceleration).
    prism::CurveAcceleration curveAcceleration = prism::defaults::FromEnvironment().curveAcceleration;
    // The most texels on the larger side of a material's textures, 0: no limit
    // (prism:materials:textureSizeLimit, default PRISM_TEXTURE_SIZE_LIMIT), and
    // the limit of interactive hosts (enableInteractive) in its place
    // (prism:materials:viewportTextureSizeLimit, default
    // PRISM_VIEWPORT_TEXTURE_SIZE_LIMIT; 0: the same limit).
    int textureSizeLimit = prism::defaults::FromEnvironment().textureSizeLimit;
    int viewportTextureSizeLimit = prism::defaults::FromEnvironment().viewportTextureSizeLimit;
    // The limit of this host's renders.
    int EffectiveTextureSizeLimit() const
    {
        return enableInteractive && viewportTextureSizeLimit > 0 ? viewportTextureSizeLimit : textureSizeLimit;
    }
    // GPU texture budget in MiB, 0: 45% of device memory
    // (prism:materials:gpuTextureBudgetMiB, default PRISM_GPU_TEXTURE_BUDGET_MIB).
    int gpuTextureBudgetMiB = prism::defaults::FromEnvironment().gpuTextureBudgetMiB;
    // Bits per component (8 or 16) of the GPU images whose texels are all k/255
    // and that have mip levels (prism:materials:gpuTexturePrecision, default
    // PRISM_GPU_TEXTURE_PRECISION).
    int gpuTexturePrecision = prism::defaults::FromEnvironment().gpuTexturePrecision;
    // How GPU devices filter texture lookups (prism:materials:gpuTextureFilter,
    // default PRISM_GPU_TEXTURE_FILTER).
    prism::GpuTextureFilter gpuTextureFilter = prism::defaults::FromEnvironment().gpuTextureFilter;
    // Subsurface scattering renders its diffuse lobe (prism:materials:sssFallback,
    // default PRISM_SSS_FALLBACK). Process-wide.
    bool sssFallback = prism::defaults::FromEnvironment().sssFallback;
    // How media lengths and coefficients are read (prism:materials:mediaUnits,
    // default PRISM_MEDIA_UNITS; docs/site/media_units.md). Changing it compiles
    // every material again.
    prism::materials::MediaUnits mediaUnits = prism::defaults::FromEnvironment().mediaUnits;
    // Metres per scene unit of auto media units (prism:materials:metersPerUnit;
    // 0: USD's 0.01 for a stage that authors none). Hydra's scene index does
    // not carry the stage's metersPerUnit, so a host that knows it passes it
    // here (PrismRT's usdview plug-in and prism_hydra_render do; the CLI reads
    // the stage's). Ignored in scene media units.
    float metersPerUnit = 0.0f;
    // The MaterialX repairs (prism:materials:materialxRepairs, default
    // PRISM_MATERIALX_REPAIRS): all, none or -name,+name. Process-wide.
    std::string materialxRepairs = prism::defaults::FromEnvironment().materialxRepairs;
    // Material compilation (prism:materials:compileMode, default
    // PRISM_MDL_COMPILE_MODE): auto folds class parameters, class keeps them
    // arguments. Changing it compiles every material again.
    prism::MaterialOptions::CompileMode compileMode = prism::defaults::FromEnvironment().compileMode;
    // Seconds without material edits after which the materials compiled for
    // editing fold again (prism:materials:refoldDelay; 0: never).
    float materialRefoldDelay = 2.0f;
    // What untagged colours are read as (prism:materials:untaggedColors,
    // default PRISM_UNTAGGED_COLORS). Changing it rebuilds the scene.
    prism::color::UntaggedColorPolicy untaggedColors = prism::defaults::FromEnvironment().untaggedColors;
    // Mesh conversion derives one tangent per merged vertex
    // (prism:geometry:sharedTangents, default PRISM_SHARED_TANGENTS).
    prism::SharedTangents sharedTangents = prism::defaults::FromEnvironment().sharedTangents;
    // CPU BVH build quality (prism:geometry:bvhQuality, default
    // PRISM_BVH_QUALITY). Changing it rebuilds the scene.
    prism::BvhQuality bvhQuality = prism::defaults::FromEnvironment().bvhQuality;
    // The persistent caches (prism:device:cacheEnabled, default PRISM_CACHE). They
    // are on only while every renderer of the process asks for them
    // (docs/caches.md).
    bool cacheEnabled = prism::cache::EnabledByEnvironment();
    // The cache policy's budgets, ages, grace, floor and session cap
    // (prism:device:cacheBudgetGB etc., default their PRISM_* variables; only
    // the policy fields of Limits are used). Host settings only: a scene's
    // RenderSettings prim cannot set them. Process-wide.
    prism::Limits cachePolicy = prism::CachePolicyFromEnvironment();
    // Probabilistic NEE (see prism::device::NeeSettings; 0 always samples).
    float neeProbabilityMin = 0.0f;
    int neeFromDepth = 2;
    // Spatial light selection among analytic lights, and every light of small
    // tables at the first hit (prism:paths:lightSelection: all, spatial, power).
    bool spatialLights = true;
    bool allLights = true;
    // Light-guided random walks (prism:paths:mediumGuiding; NeeSettings::mediumGuiding).
    bool mediumGuiding = true;
    // Emissive analytic spheres in the light table (prism:paths:emissiveSphereNee).
    bool emissiveSphereNee = prism::defaults::kEmissiveSphereNee;
    // prism:paths:separateDome, rouletteMode (0 clamped, 1 unclamped), prism:sampling:sobolGroups
    // (NeeSettings).
    bool separateDome = prism::defaults::kSeparateDome;
    int rouletteMode = 0;
    int sobolGroups = 4;
    bool domeFolding = false; // prism:paths:domeFolding
    // prism:paths:mnee (default PRISM_MNEE).
    prism::MneeMode mnee = prism::defaults::FromEnvironment().mnee;
    // prism:paths:causticPass (default PRISM_CAUSTIC_PASS).
    prism::CausticPassMode causticPass = prism::defaults::FromEnvironment().causticPass;
    // prism:preview:enabled: false skips the reduced-resolution preview.
    bool previewEnabled = true;
    // Hydra's enableInteractive (HdRenderSettingsTokens): false, as batch
    // hosts set it, also skips the preview.
    bool enableInteractive = true;
    bool adaptivePreview = true;
    bool domeLightCameraVisibility = true;
    int previewTargetMs = 33;
    // 0: automatic (96 on the CPU; on GPU devices the full resolution with
    // adaptive previews, else 512).
    int previewMaxDimension = 0;
    int refinementDelayMs = 30;
    // prism:preview:mode: filtered (the default of interactive hosts;
    // enableInteractive false makes it pathTraced unless the host or a prim
    // sets it) or pathTraced.
    enum class PreviewMode { PathTraced, Filtered };
    PreviewMode previewMode = PreviewMode::Filtered;
    // prism:preview:minScale and prism:preview:holdSamples
    // (session::ProgressiveSettings). minScale is 0.1 in an interactive host
    // (the preview follows a camera move at a tenth of the view when it must)
    // and 0.5 with enableInteractive false, unless the host or a prim sets it.
    float previewMinScale = kInteractivePreviewMinScale;
    int previewHoldSamples = 0;
    // prism:preview:holdMs (0-2000, default PRISM_PREVIEW_HOLD_MS): how long
    // the full render may keep a filtered preview on display.
    // -1 while unset: half a second with previewHoldSamples, else none.
    int previewHoldMs = prism::defaults::FromEnvironment().previewHoldMs;
    // The CPU device's passes (prism:device:cpuReservedThreads and
    // cpuWorkerPriority, default PRISM_CPU_RESERVED_THREADS and
    // PRISM_CPU_WORKER_PRIORITY).
    int cpuReservedThreads = prism::defaults::FromEnvironment().cpuReservedThreads;
    prism::CpuWorkerPriority cpuWorkerPriority = prism::defaults::FromEnvironment().cpuWorkerPriority;
    // prism:hydra:keepPassScratch: the render's storage stays between camera
    // moves. On in an interactive host, off with enableInteractive false,
    // unless the host, a prim or PRISM_KEEP_PASS_SCRATCH sets it.
    bool keepPassScratch = prism::defaults::FromEnvironment().keepPassScratch != 0;
    // prism:hydra:hostThreadPriority (default PRISM_HYDRA_HOST_THREAD_PRIORITY):
    // the host thread that runs the render pass, while an interactive render
    // is unconverged (host_thread_priority.h).
    HostThreadPriority hostThreadPriority = HostThreadPriorityFromEnvironment();
    int resourceRevision = 0;
    bool sphereBatching = false;
    // Camera rays through the pixel centre (prism:sampling:pixelCenters; default
    // PRISM_PIXEL_CENTERS; PixelSampling::Center).
    bool pixelCenters = prism::defaults::FromEnvironment().pixelCenters;
    // prism:sampling:pixelFilter, default PRISM_PIXEL_FILTER.
    prism::PixelFilter pixelFilter = prism::defaults::FromEnvironment().pixelFilter;
    // USD doubleSided (prism:geometry:honorDoubleSided): back faces of single-sided,
    // non-transmissive meshes are not hit. Off by default.
    bool honorDoubleSided = false;
    // Soft target for converted geometry retained only by hidden prototypes.
    // Zero preserves unlimited retention; source data and Embree are excluded.
    int hiddenGeometryBudgetMiB = 0;
    prism::TextureFiltering textureFiltering =
        prism::TextureFiltering::Filtered;
    // GPU textures that do not fit the budget whole load the mip levels the
    // camera needs (prism:materials:textureStreaming). Offline renders
    // (prism:materials:textureStreamingPrepass) wait for the GPU and its
    // textures, load what they need of large ones that fit too, and show no
    // preview.
    bool textureStreaming = prism::defaults::FromEnvironment().textureStreaming;
    bool textureStreamingPrepass = false;
    enum class EnvironmentSampling { Mis, Bsdf } environmentSampling =
        EnvironmentSampling::Mis;
    // Requested render device (prism:device:type, default PRISM_DEVICE);
    // unavailable GPU devices fall back to the CPU.
    prism::device::DevicePreference device = prism::defaults::FromEnvironment().device;
    // Denoising (docs/denoising.md). prism:denoise:enabled shows the colour AOV
    // denoised every denoiseInterval passes and when the render converges or
    // pauses (its accumulation, which Map reads, stays raw); a bound
    // 'denoised' AOV is denoised whatever it says. On by default in the
    // viewport (defaults::kViewportDenoise) when the denoiser library loads.
    bool denoise = prism::defaults::ViewportDenoise();
    int denoiseInterval = 16;
    prism::device::DenoiseSettings denoiseSettings;
    // While a GPU device prepares the scene (kernel compile, upload), render
    // progressively on the CPU device and hand over when the GPU is ready.
    bool gpuPreparationPreview = true;
    // What the delegate's preparation worker may do while the host is quiet
    // (prism:device:backgroundPreparation; docs/hydra_internals.md, "Third-party hosts"):
    // Off, nothing (only Execute prepares); Publish (default), the steps that
    // read no host scene (the conversion job, publishing, starting the render)
    // once Execute has captured the scene; Full, also the capture, which reads
    // the host's scene index outside its calls (only for hosts that never edit
    // their stage concurrently).
    enum class BackgroundPreparation { Off, Publish, Full };
    BackgroundPreparation backgroundPreparation = BackgroundPreparation::Publish;
    // The preview is skipped for scenes whose Embree memory exceeds this
    // many MiB (0 never skips).
    int gpuPreparationPreviewMaxMiB = 8192;
    // prism:color:{ocioConfig,workingSpace,display,view}, and the
    // active render settings prim's renderingColorSpace (the working space
    // when workingSpace is empty); empty fields take the defaults
    // (docs/color_management.md). The colour AOV is
    // linear in the output space (below); display and view only record the
    // request. color.renderingColorSpace is the settings prim's.
    prism::color::Options color;
    // The renderingColorSpace render setting (SetRenderSetting, for hosts
    // that do not author into the stage): below the settings prim's.
    std::string renderingColorSpaceSetting;
    // prism:color:outputSpace (docs/color_management.md, "Output
    // space"): the colour space of the presented colour, denoised and light
    // AOVs. Empty or "working": the working space (the renderingColorSpace
    // when set, else linear Rec.709 by default).
    std::string outputSpace;
    // The active render settings prim's materialBindingPurposes: a prim's
    // material is its binding for the first of these purposes that it has
    // (the empty token is allPurpose). Process-wide, like the colour
    // management.
    pxr::TfTokenVector materialBindingPurposes{pxr::TfToken("full"), pxr::TfToken()};
    // Motion blur (docs/motion_blur.md): prism:geometry:motionBlur, and the active
    // render settings' products' disableMotionBlur. Off, a moving scene
    // renders the frame time's instant (the image as without motion data).
    // Studio backdrop (prism:geometry:backdrop, default PRISM_BACKDROP;
    // prism/backdrop.h): PrismBackdropSceneIndex adds its prims, and while it
    // is set the scene's own lights and domes are not built. The up axis
    // (prism:geometry:backdropUpAxis) is the host stage's; the azimuth
    // (prism:geometry:backdropAzimuth) turns it about that axis, in degrees.
    prism::BackdropStyle backdrop = prism::defaults::FromEnvironment().backdrop;
    prism::UpAxis backdropUpAxis = prism::UpAxis::Y;
    prism::BackdropShape backdropShape = prism::BackdropShape::Cyclorama;  // prism:geometry:backdropShape
    double backdropAzimuth = 0.0;
    prism::BackdropLightBounce backdropLightBounce = prism::BackdropOptions{}.lightBounce;
    bool motionBlur = prism::defaults::kMotionBlur;
    bool disableMotionBlur = false;
    bool MotionBlur() const { return motionBlur && !disableMotionBlur; }
    // Set by the bridge for its snapshot jobs: the shutter the captured scene
    // holds motion samples over (closed: none) and their times.
    double motionShutterOpen = 0.0, motionShutterClose = 0.0;
    std::vector<double> motionTimes;
    unsigned motionMinimumSteps = 2;  // 8: accelerations or angular velocities
};

enum class SceneDirtyKind : unsigned int {
    None = 0,
    Placement = 1u << 0,
    Prototype = 1u << 1,
    Material = 1u << 2,
    Environment = 1u << 3,
    Structure = 1u << 4,
    Unknown = 1u << 5
};

struct StructuralChange {
    enum class Operation { Add, Remove, Replace, Rename, Unknown };
    Operation operation = Operation::Unknown;
    pxr::SdfPath path;
    pxr::TfToken previousType;
    pxr::TfToken newType;
    bool previousHadChildren = false;
    pxr::SdfPath newPath; // Explicit destination for Rename; path is the source.
};

struct SceneDirtyNotice {
    SceneDirtyKind kind = SceneDirtyKind::Unknown;
    pxr::SdfPathVector paths;
    std::string reason;
    std::vector<StructuralChange> structuralChanges;
};

struct CameraState {
    pxr::GfMatrix4d worldToView{1.0};
    pxr::GfMatrix4d projection{1.0};
    float nearClip = 0.001f;
    float farClip = 1.0e30f;
    float fStop = 0.0f;
    float focalLength = 0.0f;
    float focusDistance = 1.0f;
    bool orthographic = false;
    float linearExposureScale = 1.0f;
    // The camera's shutter (HdCamera shutter:open/close) and prim; with motion
    // blur on and the shutter open, its cameraToWorld at uniform times over
    // the shutter when it moves (SceneBridge::Prepare; empty: still).
    double shutterOpen = 0.0, shutterClose = 0.0;
    pxr::SdfPath path;
    std::vector<std::pair<double, pxr::GfMatrix4d>> cameraToWorldSamples;
};

// True when both states hold exactly the same bits. The host's camera counts
// as changed only when its input changed, so a NaN or infinity (which never
// compares equal to itself) must not read as a new camera on every frame.
bool CameraStatesIdentical(CameraState const &a, CameraState const &b);

struct PickingTable {
    struct InstanceLevel {
        pxr::SdfPath instancerPath;
        std::vector<int> sourceIndicesByOrdinal;
        bool operator==(InstanceLevel const &) const = default;
    };
    std::vector<pxr::SdfPath> primPaths;
    std::vector<pxr::SdfPath> instancerPaths;
    std::vector<std::vector<InstanceLevel>> instanceTopologies;
    std::vector<std::size_t> logicalPlacementCountsByPrim;
    bool operator==(PickingTable const &) const = default;
};

struct PublishedFrame {
    uint64_t generation = 0;
    uint64_t cameraRevision = 0;
    std::shared_ptr<const PickingTable> picking;
    std::shared_ptr<const PublishedPickScene> pickScene;
    CameraState camera;
    unsigned int width = 0;
    unsigned int height = 0;
    // The same without pickScene: what a render buffer keeps for pixels that it may show again.
    std::shared_ptr<const PublishedFrame> withoutScene;
};

namespace test { struct PlacementCheck; }
class CardPresentation;

class SceneBridge final
{
public:
    // `drive`: the delegate's (render_drive.h), shared with its render
    // buffers; null: the bridge's own.
    SceneBridge(pxr::HdSceneIndexBaseRefPtr sceneIndex,
                pxr::HdRenderThread *renderThread,
                std::shared_ptr<RenderDrive> drive = nullptr);
    ~SceneBridge();

    SceneBridge(const SceneBridge &) = delete;
    SceneBridge &operator=(const SceneBridge &) = delete;

    void MarkSceneDirty();
    void MarkSceneDirty(SceneDirtyKind kind, pxr::SdfPath const &path = {});
    void MarkScenePathsDirty(SceneDirtyKind kind, pxr::SdfPathVector const &paths);
    void MarkSceneDirtyBatch(std::vector<SceneDirtyNotice> const &notices);
    // HdResourceRegistry::ReloadResource for a texture file: the file is read
    // again (also after an edit that kept its size and modification time) and
    // only the materials and lights that use it are prepared again. `path`:
    // the file's path in any spelling, or an asset path the scene's resolver
    // resolves. Call between frames from the host's sync thread. False when
    // nothing in the scene uses the file.
    bool ReloadResource(std::string const &path);
    void RestartAccumulation();
    void SetSettings(RenderSettings const &settings);
    RenderSettings GetSettings() const;
    // The OCIO name of the colour space the colour AOV is presented in.
    std::string GetOutputColorSpace() const;
    // The host's Execute: takes the frame's state and advances the scene's
    // preparation within a time budget. True when the render thread should
    // (re)start.
    bool Prepare(CameraState const &camera,
                 pxr::HdRenderPassAovBindingVector const &bindings,
                 pxr::TfTokenVector const &renderTags,
                 unsigned int width, unsigned int height);
    // The delegate's prism:hydra:gpuPresentation, before the render thread starts.
    void SetCardPresentation(std::shared_ptr<CardPresentation> presentation);
    // The host's Stop: stops the render thread, and the preparation worker
    // does not restart it until the host's next Execute or Restart.
    void Stop();
    // After the render pass's Execute, on the host's thread: raises that
    // thread while an interactive render is unconverged
    // (prism:hydra:hostThreadPriority, host_thread_priority.h).
    void NoteHostExecute();
    // On the host's thread, after the start of the render thread: if the last
    // Prepare changed only the camera and previews are quick, waits for the
    // preview of that camera, at most PreviewWaitPolicy::kLimit.
    void WaitForPreview();
    // Lowers the raised host thread back (the host's Pause).
    void RestoreHostThread();
    // Ends the preparation worker and cancels running preparation (scene
    // conversion, device jobs), so destruction does not wait for them.
    // Called by the destructor; idempotent.
    void Shutdown();
    void Render();
    // The render finished and the frame shown is of the current scene and
    // camera (displayedFrameCurrent), or no such frame can come: the render
    // failed, made no image (no scene, an output of zero size), or the edits
    // could not be prepared (snapshotError). A host that waits for
    // convergence therefore never saves a stale frame and never waits for
    // ever.
    bool IsConverged() const;
    pxr::SdfPath GetPrimPath(int primId) const;
    pxr::SdfPath GetInstancerPath(int primId) const;
    std::vector<pxr::PrismRenderBuffer *> GetRenderBuffers() const;
    void RemoveRenderBuffer(pxr::HdRenderBuffer *buffer);
    pxr::VtDictionary GetStats() const;
    // The prism* progress/status keys of GetStats, without taking the bridge
    // mutex or any other renderer lock.
    pxr::VtDictionary GetProgressStats() const;
    prism::Progress::Snapshot GetProgress() const;

private:
    friend struct test::PlacementCheck;
    class Impl;
    // Prepare's work. `background`: the preparation worker's step, which
    // takes the frame's state the host gave last (no camera, binding or
    // render buffer changes) and only advances the scene's preparation;
    // *advanced tells whether it did any.
    bool _Prepare(CameraState const *camera,
                  pxr::HdRenderPassAovBindingVector const *bindings,
                  pxr::TfTokenVector const *renderTags,
                  unsigned int width, unsigned int height,
                  bool background, bool *advanced);
    void _PreparationWorker();
    // Reloads (ReloadResource) the textures served from memory whose
    // resolver modification stamp changed since the last call: a texture
    // published again under the same name. Host sync thread, once per Prepare.
    void _CheckMemoryTextures();
    bool _BackgroundStep();
    std::unique_ptr<Impl> _impl;
    std::atomic<bool> _converged{false};
};

} // namespace prism::hydra
