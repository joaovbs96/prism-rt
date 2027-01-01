#pragma once

// Render sessions (docs/sdk.md): a device, render
// settings and a camera that render committed revisions of one scene into
// images (the colour and the requested AOVs). Two paths:
// - batch: render() renders the whole image to completion (samples, adaptive
//   sampling, time limit) and returns it, as the CLI does;
// - progressive: start() renders passes on the session's own thread (a
//   low-resolution preview, then full-resolution passes with adaptive
//   sampling and periodic denoising), the loop the Hydra delegate runs;
//   aov() and pick() read the last published pass while it runs, pause(),
//   resume(), cancel() and restart() control it, status() and wait() report.
//
// Errors are exceptions (prism::Error): InvalidArgument for misuse (no
// committed scene, no camera, invalid settings), Unsupported for a device or
// denoiser the build or machine lacks (with allowFallback false), Cancelled
// when the progress callback or cancel() stopped a render.
//
// A progressive session's methods may be called from any thread while it
// renders. The sessions of one scene render one at a time (their render
// settings live on the scene's committed revision): a progressive session
// yields to another session's render, and to Scene::commit, at its next
// pass boundary, and takes a new revision there (its accumulation restarts).

#include "defaults.h"
#include "environment_defaults.h"
#include "scene.h"
#include "settings.h"
#include "types.h"

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace prism {

class Renderer;

// The AOVs a session renders (src/output/aov.h). Their names are the Hydra
// AOV tokens (AovName).
enum class Aov {
    Color,        // "color": linear radiance in the working space and its coverage (RGBA, premultiplied)
    Depth,        // "depth": NDC depth in [0, 1], 1 on a miss (1 float)
    CameraDepth,  // "cameraDepth": distance along -Z in eye space, +inf on a miss
    Normal,       // "normal": world-space shading normal at the pixel centre (3 floats)
    Neye,         // "Neye": eye-space normal
    Peye,         // "Peye": eye-space position (0 on a miss)
    Pworld,       // "Pworld": world-space position (0 on a miss)
    St,           // "primvars:st": the hit's texture coordinates (the mesh's uvs, 2 floats)
    PrimId,       // "primId": InstanceDesc::primId, -1 on a miss (1 Int32)
    ElementId,    // "elementId": the mesh's face, -1 on a miss (1 Int32)
    InstanceId,   // "instanceId": InstanceDesc::instanceId, -1 on a miss (1 Int32)
    Albedo,       // "albedo": the first non-delta vertex's albedo, over the colour's samples (3 floats)
    Diffuse,      // "diffuse": the diffuse share of the colour
    Specular,     // "specular": the specular share of the colour
    Emission,     // "emission": emission seen directly
    Denoised,     // "denoised": the colour, denoised (RGBA, the colour's coverage)
};

// The Hydra AOV token of an AOV ("color", "primvars:st", "primId", ...).
PRISM_API std::string_view AovName(Aov aov);
// The AOV of a Hydra AOV token ("P" is Pworld); nullopt for an unknown name.
PRISM_API std::optional<Aov> AovFromName(std::string_view name);

// Where in its pixel a camera sample goes.
enum class PixelSampling {
    Random,  // a random point drawn from the pixel filter (pixelFilter): anti-aliased, the default
    Center,  // the pixel centre for every sample: no anti-aliasing, texel-exact
};

struct RenderSettings {
    // Samples per pixel; with adaptive sampling the per-pixel maximum.
    int samples = defaults::kSamplesPerPixel;
    // Adaptive sampling: a pixel stops once its error estimate is below the
    // threshold (0 disables: every pixel gets `samples`), checked from
    // adaptiveMinSamples on.
    float adaptiveThreshold = defaults::kAdaptiveThreshold;
    int adaptiveMinSamples = defaults::kAdaptiveMinSamples;
    // Wall-clock limit of the sampling in seconds, without scene and device
    // preparation (0: none). Every pixel gets at least one sample.
    double timeLimitSeconds = defaults::kTimeLimitSeconds;
    int maxDepth = defaults::kMaxDepth, rouletteDepth = defaults::kRouletteDepth;
    // Scattering events in volumes (density grids) per path, besides
    // maxDepth (0: volumes only attenuate; 1: single scattering); at most 1024.
    int maxVolumeDepth = defaults::kMaxVolumeDepth;
    uint32_t seed = defaults::kSeed;
    // Radiance clamps (0: off). Each light contribution reaching the camera
    // after two or more scattering events (indirect: through a bounce) or at
    // most one (direct: lights seen by the camera and light reaching the
    // first hit) is scaled down so that its brightest channel is at most
    // indirectClamp or directClamp; sampleClamp limits the whole camera
    // sample. All three are 0 by default: a clamp loses energy.
    float indirectClamp = defaults::kIndirectClamp;
    float directClamp = defaults::kDirectClamp;
    float sampleClamp = defaults::kSampleClamp;
    // Where camera rays cross the pixel. Center puts every sample at the
    // pixel centre (more samples then only average the other dimensions: the
    // lens, lights and bounces); with adaptive sampling pin
    // adaptiveThreshold to 0 for exact values. Geometric AOVs always use the
    // centre.
    PixelSampling pixelSampling = EnvironmentDefaults().pixelCenters ? PixelSampling::Center : PixelSampling::Random;
    // How the samples of PixelSampling::Random are spread around the pixel.
    PixelFilter pixelFilter = EnvironmentDefaults().pixelFilter;
    // Exposure in stops, on top of the camera's exposureScale; scales the
    // colour, the denoised colour and the radiance AOVs (not the albedo).
    float exposure = defaults::kExposure;
    // Environment lighting: multiple importance sampling (true) or BSDF
    // sampling only.
    bool environmentMis = true;
    // Domes seen by camera rays (Hydra's domeLightCameraVisibility); false:
    // camera rays that escape the scene give transparent black (alpha 0), as
    // in a scene without an environment, while the domes still light it. Glass
    // is then see-through too: the alpha holds what it hides of the background.
    bool domeCameraVisibility = true;
    TextureFiltering textureFiltering = TextureFiltering::Filtered;
    // USD doubleSided: back faces of single-sided meshes are not hit, unless
    // their material transmits.
    bool honorDoubleSided = false;
    // nee.mnee starts from PRISM_MNEE, nee.causticPass from PRISM_CAUSTIC_PASS.
    NeeSettings nee = [] {
        NeeSettings settings;
        settings.mnee = EnvironmentDefaults().mnee;
        settings.causticPass = EnvironmentDefaults().causticPass;
        return settings;
    }();
    // GPU devices: textures that do not fit the budget, and in render() also more
    // than 256 MiB of textures that fit, load the mip levels that the camera needs;
    // false loads textures that fit whole and halves the largest ones until they fit.
    // Default: true unless PRISM_GPU_TEXTURE_STREAMING=0.
    bool textureStreaming = EnvironmentDefaults().textureStreaming;
    // GPU texture budget in MiB (0: 45% of device memory).
    int gpuTextureBudgetMiB = EnvironmentDefaults().gpuTextureBudgetMiB;
    // Bits per component (8 or 16) of the GPU images whose texels are all
    // k/255 and that have mip levels: 8 rounds their filtered levels to
    // k/255, 16 keeps them as the CPU filters them at twice the memory.
    int gpuTexturePrecision = EnvironmentDefaults().gpuTexturePrecision;
    // How GPU devices filter texture lookups: the hardware sampler, or the
    // CPU's filter in software (Reference: matches the CPU, slower; for tests
    // and comparisons).
    GpuTextureFilter gpuTextureFilter = EnvironmentDefaults().gpuTextureFilter;
    // Noise analysis: the light contributions kept (1 visible, 2 direct,
    // 4 indirect; 7 all).
    unsigned debugContributions = 7;
    // The shutter (docs/motion_blur.md); a camera's own (CameraDesc::shutter)
    // overrides it. Closed (the default [0, 0]): no motion blur, the frame
    // time's instant renders.
    Shutter shutter;
    // The most texels on the larger side of a material's textures (0: no
    // limit): the mip levels above it are left out, on every device. Domes,
    // light textures and displacement keep their full size. A program with a
    // viewport can set a smaller limit in the viewport's session.
    int textureSizeLimit = EnvironmentDefaults().textureSizeLimit;

    // pixelSampling, pixelFilter, nee.mnee, nee.causticPass, gpuTextureBudgetMiB, gpuTexturePrecision,
    // gpuTextureFilter and textureSizeLimit start from the environment variables every front end reads (PRISM_PIXEL_CENTERS,
    // PRISM_PIXEL_FILTER, PRISM_MNEE, PRISM_CAUSTIC_PASS, PRISM_GPU_TEXTURE_BUDGET_MIB, PRISM_GPU_TEXTURE_PRECISION,
    // PRISM_GPU_TEXTURE_FILTER, PRISM_TEXTURE_SIZE_LIMIT; environment_defaults.h,
    // docs/sdk.md, "Defaults"); an invalid value keeps the default, with a
    // message on standard error. FromEnvironment() is the default-constructed
    // settings; BuiltIn() the built-in defaults alone.
    PRISM_API static RenderSettings FromEnvironment();
    PRISM_API static RenderSettings BuiltIn();
};

// A rectangle of pixels, top row first.
struct Window {
    unsigned x = 0, y = 0, width = 0, height = 0;
    bool operator==(Window const&) const = default;
};

// The progressive path (start()): the delegate's interactive loop.
struct ProgressiveOptions {
    // A one-sample preview at reduced resolution first: about
    // previewTargetMs long (adaptivePreview, measured on the previous one)
    // and at most previewMaxDimension pixels on its long edge (0: 96 on the
    // CPU, 256 for the CPU preview that covers a GPU's preparation; on GPU
    // devices the full resolution with adaptivePreview, else 512). Adaptive
    // previews keep at least a quarter of the view on a GPU (up to 480
    // pixels) and 48 pixels on the CPU, never more than the maximum.
    bool adaptivePreview = true;
    int previewTargetMs = 33;
    int previewMaxDimension = 0;
    // The wait between the preview and the full-resolution passes (the
    // delegate's prism:preview:refinementDelayMs lets camera input settle).
    int refinementDelayMs = 0;
    // With denoising: the Denoised AOV (and with denoisedColor the colour)
    // updates every denoiseInterval passes and at the end.
    int denoiseInterval = 16;
    // While a GPU device prepares the scene (kernel compilation, upload), the
    // CPU renders and hands over when the GPU is ready; not for scenes whose
    // geometry takes more than gpuPreparationPreviewMaxMiB (0: any size).
    bool gpuPreparationPreview = true;
    int gpuPreparationPreviewMaxMiB = 8192;
    // false: no preview; the first image is the first full-resolution pass
    // (prism:preview:enabled).
    bool previewEnabled = true;
    // Hardware threads the CPU passes leave free, and their threads' priority
    // (prism:device:cpuReservedThreads, prism:device:cpuWorkerPriority).
    // For start() only: render() uses every thread that Limits::threads allows.
    int cpuReservedThreads = EnvironmentDefaults().cpuReservedThreads;
    CpuWorkerPriority cpuWorkerPriority = EnvironmentDefaults().cpuWorkerPriority;
    // Keeps the pass storage between accumulations of the same size
    // (prism:hydra:keepPassScratch); images are unchanged.
    bool keepPassScratch = EnvironmentDefaults().keepPassScratch;
};

// A film of surface points instead of a camera (texture baking,
// docs/sdk.md): pixel (x, y) is the texel centre
// u = uvMin.u + (x + 0.5) / width * (uvMax.u - uvMin.u),
// v = uvMin.v + (height - y - 0.5) / height * (uvMax.v - uvMin.v)
// (row 0 is the top, high v, as image files), computed in double and
// rounded once to float. Geometric AOVs and material AOVs are evaluated on
// the host at the exact point, seen from the front; St is the texel centre
// (the mesh's uvs) bit for bit. Colour, light AOVs and denoising (lighting
// bakes) are not built yet and throw Error(InvalidArgument), as do the
// camera-only AOVs (Depth, CameraDepth, Peye, Neye), an open shutter and
// progressive sessions (start()).
struct UvLayout {
    // The instance whose converted mesh (after subdivision, displacement
    // and vertex merging: the triangles that render) is rasterised in UV
    // space: a texel is covered when its centre is inside a triangle, with a
    // top-left rule on edges, so a centre on an edge shared by two triangles
    // belongs to exactly one. Where triangles overlap in UV space the lowest
    // triangle wins (RenderResult::overlappedTexels counts those texels).
    // Uncovered texels are misses: ElementId -1, the other AOVs 0. No
    // padding. Spheres have no layout.
    // Empty: the UV plane, a flat surface with no geometry: position
    // (u, v, 0), normal +Z, tangent +X, every texel covered (ElementId 0,
    // PrimId and InstanceId -1), shaded with `material`.
    InstanceId instance;
    // The UV plane's material (required without an instance; must be empty
    // with one).
    MaterialId material;
    // Empty: the mesh's uvs (MeshDesc::uvs). Otherwise a primvar of the mesh
    // with at least two components: the texels are laid out in it, while
    // texture coordinate 0 (and St) stay the mesh's uvs, interpolated at the
    // point.
    std::string uvSet;
    // The UV rectangle the image covers (a UDIM tile: its unit square, e.g.
    // 1012 is (1, 1) to (2, 2)). width x height is the texel grid and
    // SessionOptions::dataWindow a tile of it.
    Float2 uvMin{0.0f, 0.0f}, uvMax{1.0f, 1.0f};
};

struct SessionOptions {
    DevicePreference device = EnvironmentDefaults().device;  // PRISM_DEVICE, else Auto
    // Auto without a GPU device renders on the CPU device (with a warning and
    // a note, deviceNote()); a software Vulkan device is no GPU. A device
    // chosen explicitly, here or by PRISM_DEVICE, that cannot be created is
    // Error(Unsupported) unless this allows the CPU device instead.
    bool allowFallback = false;
    // The display window; dataWindow (inside it) is the part rendered (a
    // crop); empty: all of it.
    unsigned width = defaults::kWidth, height = defaults::kHeight;
    std::optional<Window> dataWindow;
    float pixelAspectRatio = 1.0f;
    ConformPolicy conformPolicy = ConformPolicy::ExpandAperture;
    // The camera: a camera of the scene, or a description (camera, if set,
    // wins). Its exposureScale scales the radiance outputs.
    CameraId camera;
    std::optional<CameraDesc> cameraDesc;
    std::vector<Aov> aovs{Aov::Color};
    // Material AOVs by MaterialOutputDesc::name (MaterialDesc::outputs or
    // SceneOptions::materialOutputs): evaluated once at the pixel-centre
    // primary hit, whatever the samples, pixel sampling, exposure, clamp or
    // denoising (a progressive render: once per accumulation, before its
    // first pass); Float32 images with the output's channels. Pixels that
    // miss, or whose material does not declare the name, are 0; an output
    // that failed is NaN. `aovs` may be empty when this is not. A name may
    // not also be a requested AOV's (AovName).
    std::vector<std::string> materialAovs;
    RenderSettings settings;
    // Denoising (docs/denoising.md): with these settings the colour is
    // denoised (the Denoised AOV); asking for the Denoised AOV denoises with
    // the default settings. denoisedColor: the Color AOV is the denoised
    // colour (requires denoising).
    std::optional<DenoiseSettings> denoise;
    bool denoisedColor = false;
    ProgressiveOptions progressive;
    // Set: render() renders this UV layout instead of a camera view (camera,
    // cameraDesc, the pixel aspect ratio, the conform policy and the pixel
    // sampling are ignored).
    std::optional<UvLayout> uvLayout;

    // The default-constructed options, which start from the environment
    // variables every front end reads (the device, PRISM_DEVICE, and
    // RenderSettings'). BuiltIn(): the built-in defaults alone.
    PRISM_API static SessionOptions FromEnvironment();
    PRISM_API static SessionOptions BuiltIn();
};

// Host pixels with shared ownership (copies share them): width x height
// pixels of `channels` scalars, row-major, top row first.
class PRISM_API Image {
public:
    Image() = default;
    // Zero-filled pixels.
    Image(unsigned width, unsigned height, unsigned channels, DataType type = DataType::Float32);

    unsigned width() const noexcept { return m_width; }
    unsigned height() const noexcept { return m_height; }
    unsigned channels() const noexcept { return m_channels; }
    DataType type() const noexcept { return m_type; }  // Float32, or Int32 for id AOVs
    bool empty() const noexcept { return !m_data; }
    size_t pixelCount() const noexcept { return size_t(m_width) * m_height; }
    size_t valueCount() const noexcept { return pixelCount() * m_channels; }

    const void* data() const noexcept { return m_data.get(); }
    void* data() noexcept { return m_data.get(); }
    // Typed access; throws Error(InvalidArgument) for the other type.
    float const* floats() const;
    float* floats();
    int32_t const* ints() const;
    // Keeps the pixels alive (zero-copy wrappers).
    std::shared_ptr<const void> owner() const { return m_data; }

private:
    unsigned m_width = 0, m_height = 0, m_channels = 0;
    DataType m_type = DataType::Float32;
    std::shared_ptr<void> m_data;
};

struct PRISM_API RenderResult {
    // The requested AOVs, dataWindow-sized.
    std::map<Aov, Image> aovs;
    // The display window and the part of it these pixels are.
    unsigned width = 0, height = 0;
    Window dataWindow;
    // Whether this render path traced (colour, light AOVs or denoising were
    // asked for); the statistics below are of that render.
    bool traced = false;
    double meanSamples = 0.0, fractionAtMaxSamples = 0.0;
    bool timeLimitReached = false;
    double renderSeconds = 0.0;      // tracing and geometric AOVs
    double denoiseMilliseconds = 0.0;
    std::string denoiser;            // the denoiser's name, when one ran
    // The requested material AOVs (SessionOptions::materialAovs) by name,
    // dataWindow-sized, and their MaterialX types ("float", "color3", ...;
    // empty when the declaring materials disagree on it).
    std::map<std::string, Image> materialAovs;
    std::map<std::string, std::string> materialAovTypes;
    // A UV layout's render (SessionOptions::uvLayout): the texels of the
    // data window with a surface, and of them those more than one triangle
    // covers.
    uint64_t coveredTexels = 0, overlappedTexels = 0;

    bool has(Aov aov) const { return aovs.count(aov) != 0; }
    // Throws Error(NotFound) when the AOV was not rendered.
    Image const& aov(Aov aov) const;
    bool hasMaterialAov(std::string const& name) const { return materialAovs.count(name) != 0; }
    Image const& materialAov(std::string const& name) const;
};

// What a pixel centre sees (Session::pick): the instance and its ids, the
// surface point and normal in world space, and the NDC depth.
struct Pick {
    bool hit = false;
    InstanceId instance;
    int32_t primId = -1, instanceId = -1, elementId = -1;
    uint64_t userData = 0;
    Float3 position{0.0f}, normal{0.0f};
    float depth = 1.0f;
};

enum class SessionState {
    Idle,       // no progressive render yet
    Running,    // preparing the device, previewing or refining
    Paused,
    Converged,  // the accumulation is complete (samples, adaptive, time limit)
    Cancelled,
    Failed,     // SessionStatus::error says why; wait() rethrows it
};

// How the session's device planned the scene's materials (GPU devices; `planned`
// is false before the first plan and on the CPU device).
struct MaterialPlanStatus {
    bool planned = false;
    // kernel (one compute kernel) or callables.
    std::string layout;
    // Materials of the planned set, and its programs.
    uint32_t materials = 0;
    uint32_t programs = 0;
    // Sets planned on the device, and plans that differed from what the
    // device had started early.
    uint64_t sets = 0, speculationMisses = 0;
};

struct SessionStatus {
    SessionState state = SessionState::Idle;
    // Completed full-resolution passes of the current accumulation and the
    // target (adaptive sampling stops converged pixels earlier).
    uint64_t samples = 0;
    int targetSamples = 0;
    // Overall progress in [0, 1] (1 when converged): pixels adaptive sampling
    // stopped count as done; with a time limit, at least its elapsed share.
    double fraction = 0.0;
    double activeFraction = 1.0;
    bool timeLimitReached = false;
    // Render progress timing of the current accumulation: the time spent
    // rendering it since it (re)started (the preview and the passes; scene
    // loading and device preparation excluded), the pixel-samples per second
    // over the last few passes, and the estimated seconds until it completes:
    // the remaining pixel-samples ((target - completed) passes over the
    // pixels adaptive sampling still traces) at that rate, at most the time
    // limit's remainder; -1 while unknown (preparing, or before two passes),
    // 0 once complete.
    double elapsedSeconds = 0.0;
    double samplesPerSecond = 0.0;
    double estimatedSecondsRemaining = -1.0;
    // Accumulations started (each restart counts) and the scene revision the
    // current one renders.
    uint64_t accumulations = 0;
    uint64_t revision = 0;
    MaterialPlanStatus materialPlan;
    std::string error;
    // Bytes of render storage held between runs (ProgressiveOptions::
    // keepPassScratch); 0 when it is not kept.
    uint64_t passScratchBytes = 0;
    // Running, but the device still prepares the scene or compiles a shader
    // its passes need. The CPU may render samples meanwhile
    // (ProgressiveOptions::gpuPreparationPreview).
    bool preparing = false;
};

namespace detail { struct SessionAccess; }

class PRISM_API Session {
public:
    // Sessions come from Renderer::createSession. Copies share the session.
    Session(Session const&) = default;
    Session& operator=(Session const&) = default;
    Session(Session&&) noexcept = default;
    Session& operator=(Session&&) noexcept = default;
    ~Session();

    // The device it renders on, and why it is not the preferred one (empty
    // when it is).
    DeviceInfo device() const;
    std::string deviceNote() const;

    // A copy: the setters below may change the options from other threads.
    SessionOptions options() const;
    // Changes take effect at the next render; a progressive render restarts
    // its accumulation with them. A setDenoise that changes only the memory
    // limit keeps the accumulation: the next denoise uses it.
    void setSettings(RenderSettings const& settings);
    void setCamera(CameraId camera);
    void setCamera(CameraDesc const& camera);
    void resize(unsigned width, unsigned height, std::optional<Window> dataWindow = {},
                float pixelAspectRatio = 1.0f, ConformPolicy policy = ConformPolicy::ExpandAperture);
    void setAovs(std::vector<Aov> const& aovs);
    void setMaterialAovs(std::vector<std::string> const& names);
    // Renders a UV layout instead of the camera (SessionOptions::uvLayout);
    // nullopt: the camera again.
    void setUvLayout(std::optional<UvLayout> const& layout);
    void setDenoise(std::optional<DenoiseSettings> const& denoise, bool denoisedColor = false);

    // Device setup for the scene's committed revision (kernel compilation,
    // upload, light tables). Optional: render() does it. Textures that fit are
    // loaded whole, as start() shows them; render() keeps what its view needs.
    void prepare();

    // Renders the scene's last committed revision to completion. Blocking;
    // the callback runs on an internal thread. The sessions of one scene
    // render one at a time: a render (or prepare()) waits for another
    // session's on the same scene to finish (the render settings still live
    // on the scene's revision). Throws Error(Cancelled) when
    // the callback returned false or cancel() was called.
    RenderResult render(ProgressCallback const& progress = {});

    // Stops the running render (from any thread) at its next sample
    // boundary (a CPU render also between rows); render() then throws
    // Error(Cancelled). A progressive render stops at its next tile (state
    // Cancelled). Without a running render it does nothing.
    void cancel();

    // Progressive rendering on the session's own thread (render() throws
    // Error(InvalidArgument) while it is running or paused, until cancel()
    // and wait()).
    // Renders the scene's last committed revision: a preview, then
    // full-resolution passes until the accumulation converges. A new
    // commit, a setting change or restart() starts a new accumulation, also
    // after one converged. The callback runs on the session's thread at pass
    // boundaries (at most ten times a second) and once when an accumulation
    // completes; returning false cancels. On a running session start() only
    // replaces the callback; on a paused one it resumes; after a cancel or a
    // failure it starts over. Invalid options throw here; errors while
    // rendering set Failed.
    void start(ProgressCallback const& progress = {});
    // pause() stops at the next tile and keeps the accumulation; resume()
    // continues it.
    void pause();
    void resume();
    // A new accumulation from sample 0.
    void restart();
    // Waits until the progressive render is not running (converged, paused,
    // cancelled, failed or idle) or the timeout passed (negative: none), and
    // rethrows the error of a failed render.
    SessionStatus wait(double timeoutSeconds = -1.0) const;
    SessionStatus status() const;
    // The progressive render's last published pass of an AOV (before the
    // first pass, its preview, upscaled), dataWindow-sized; empty before
    // anything was published. The image shares nothing the render writes
    // later. Throws Error(NotFound) for an AOV the session does not render.
    Image aov(Aov aov) const;
    // The progressive render's material AOV (SessionOptions::materialAovs),
    // evaluated once for the current accumulation, dataWindow-sized; empty
    // before it was. Throws Error(NotFound) for a name the session does not
    // render.
    Image materialAov(std::string const& name) const;
    // What the pixel centre (x, y) of the progressive render's camera sees
    // in the scene revision it renders (top row first, data window
    // coordinates). Throws Error(InvalidArgument) before start() or outside
    // the image.
    Pick pick(unsigned x, unsigned y) const;

    struct Impl;

private:
    friend class Renderer;
    friend struct detail::SessionAccess;
    explicit Session(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> m_impl;
};

} // namespace prism
