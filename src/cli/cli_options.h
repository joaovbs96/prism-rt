// The command-line options of PrismRT, their parsing and range checks, and
// the RenderSettings prim's prism:* settings the CLI honours under them.
#pragma once

#include <prism/backdrop.h>
#include <prism/scene.h>
#include <prism/session.h>
#include "renderer/render_defaults.h"
#include "device/device.h"
#include "color/color_management.h"
#include "cache_commands.h"
#include "io/image_writer.h"
#include "usd/render_settings_resolver.h"

#include <pxr/base/gf/range2f.h>
#include <pxr/base/vt/dictionary.h>

#include <optional>
#include <set>
#include <string>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace cli {

struct Options {
    std::string scene, camera, environment, output = "output.exr";
    // The material preview (--material, --material-name): a MaterialX
    // document or an MTL material on the built-in shaderball instead of a
    // scene. --export-mtlx: the MTL material's MaterialX document.
    std::string material, materialName, exportMtlx;
    std::string environmentSampling = "mis", textureFiltering = "filtered";
    // UsdRender settings prim (empty: the stage's renderSettingsPrimPath) and
    // the directory its relative product names resolve against.
    std::string renderSettings, outputDirectory;
    // --device, prism:device:type (default PRISM_DEVICE).
    prism::device::DevicePreference device = prism::defaults::FromEnvironment().device;
    // --cpu-worker-priority, prism:device:cpuWorkerPriority (default PRISM_CPU_WORKER_PRIORITY).
    prism::CpuWorkerPriority cpuWorkerPriority = prism::defaults::FromEnvironment().cpuWorkerPriority;
    // --cpu-reserved-threads, prism:device:cpuReservedThreads (default PRISM_CPU_RESERVED_THREADS).
    int cpuReservedThreads = prism::defaults::FromEnvironment().cpuReservedThreads;
    // One of the three names a count: without one, a render of the command line takes every thread.
    bool cpuReservedThreadsSet = prism::defaults::FromEnvironment().cpuReservedThreadsSet;
    // The count a render of the command line leaves free.
    int ReservedThreads() const { return cpuReservedThreadsSet ? cpuReservedThreads : 0; }
    std::optional<Float3> cameraPosition, cameraTarget;
    // --gltf-light-scale: multiplies the intensity of glTF punctual lights (docs/gltf.md).
    float gltfLightScale = 1.0f;
    // --gltf-variant: the KHR_materials_variants variant to draw (docs/gltf.md); empty: none.
    std::string gltfVariant;
    // --shadow-catcher (repeatable): prim paths (prism::usd::LoadOptions::shadowCatchers).
    std::vector<std::string> shadowCatchers;
    std::optional<Color3> environmentColor;
    // The studio backdrop (--backdrop, prism:geometry:backdrop; default
    // PRISM_BACKDROP), its up axis (--backdrop-up-axis,
    // prism:geometry:backdropUpAxis; unset: the file's) and the subject's
    // bounds (--backdrop-bounds; unset: the scene's), and its turn about the
    // up axis in degrees (--backdrop-azimuth, prism:geometry:backdropAzimuth).
    prism::BackdropStyle backdrop = prism::defaults::FromEnvironment().backdrop;
    std::optional<prism::UpAxis> backdropUpAxis;
    // Its form (--backdrop-shape, prism:geometry:backdropShape).
    prism::BackdropShape backdropShape = prism::BackdropShape::Cyclorama;
    double backdropAzimuth = 0.0;
    // --backdrop-light-bounce, prism:geometry:backdropLightBounce.
    prism::BackdropLightBounce backdropLightBounce = prism::BackdropOptions{}.lightBounce;
    std::optional<prism::Bounds> backdropBounds;
    Float3 cameraUp{0, 1, 0};
    float verticalFov = 40, focusDistance = 10, defocusAngle = 0;
    bool explicitLens = false, widthSet = false, heightSet = false;
    bool honorDoubleSided = false; // prism:geometry:honorDoubleSided
    bool domeCameraVisibility = true; // prism:domeLightCameraVisibility (Hydra's domeLightCameraVisibility)
    // Camera rays through the pixel centre (prism:sampling:pixelCenters; default PRISM_PIXEL_CENTERS).
    bool pixelCenters = prism::defaults::FromEnvironment().pixelCenters;
    // prism:sampling:pixelFilter, default PRISM_PIXEL_FILTER.
    prism::PixelFilter pixelFilter = prism::defaults::FromEnvironment().pixelFilter;
    bool defaultDome = prism::defaults::kDefaultDome; // light scenes without lights like usdview's default dome
    int width = int(prism::defaults::kWidth), height = int(prism::defaults::kHeight);
    int samples = prism::defaults::kSamplesPerPixel, depth = prism::defaults::kMaxDepth,
        roulette = prism::defaults::kRouletteDepth, volumeDepth = prism::defaults::kMaxVolumeDepth;
    unsigned seed = prism::defaults::kSeed;
    // Render exposure in stops (--exposure, prism:color:exposure); `exposure`
    // is the environment's (--env-exposure).
    float renderExposure = prism::defaults::kExposure;
    float exposure = prism::defaults::kExposure, clamp = prism::defaults::kSampleClamp;
    float indirectClamp = prism::defaults::kIndirectClamp, directClamp = prism::defaults::kDirectClamp;
    float adaptiveThreshold = prism::defaults::kAdaptiveThreshold;
    int adaptiveMinSamples = prism::defaults::kAdaptiveMinSamples;
    double timeLimit = prism::defaults::kTimeLimitSeconds;
    bool textureStreaming = prism::defaults::FromEnvironment().textureStreaming;
    // The most texels on a texture's larger side, 0: no limit (default PRISM_TEXTURE_SIZE_LIMIT).
    int textureSizeLimit = prism::defaults::FromEnvironment().textureSizeLimit;
    // Defaults from PRISM_GPU_TEXTURE_BUDGET_MIB, PRISM_GPU_TEXTURE_PRECISION and PRISM_SSS_FALLBACK.
    int gpuTextureBudgetMiB = prism::defaults::FromEnvironment().gpuTextureBudgetMiB;
    int gpuTexturePrecision = prism::defaults::FromEnvironment().gpuTexturePrecision;
    // hardware or reference (default PRISM_GPU_TEXTURE_FILTER).
    std::string gpuTextureFilter = prism::defaults::GpuTextureFilterName(prism::defaults::FromEnvironment().gpuTextureFilter);
    bool sssFallback = prism::defaults::FromEnvironment().sssFallback;
    // The MaterialX repairs (--materialx-repairs, prism:materials:materialxRepairs;
    // default PRISM_MATERIALX_REPAIRS): all, none or -name,+name; the renderer
    // parses it.
    std::string materialxRepairs = prism::defaults::FromEnvironment().materialxRepairs;
    // Material compilation (--compile-mode, prism:materials:compileMode; default
    // PRISM_MDL_COMPILE_MODE): auto folds class parameters, class keeps them.
    prism::MaterialOptions::CompileMode compileMode = prism::defaults::FromEnvironment().compileMode;
    // What untagged colours are read as (--untagged-colors,
    // prism:materials:untaggedColors; default PRISM_UNTAGGED_COLORS).
    prism::color::UntaggedColorPolicy untaggedColors = prism::defaults::FromEnvironment().untaggedColors;
    // How media lengths and coefficients are read (--media-units,
    // prism:materials:mediaUnits; default PRISM_MEDIA_UNITS).
    prism::materials::MediaUnits mediaUnits = prism::defaults::FromEnvironment().mediaUnits;
    // Mesh conversion shares one tangent among the corners of a vertex
    // (--shared-tangents, prism:geometry:sharedTangents; default PRISM_SHARED_TANGENTS).
    prism::SharedTangents sharedTangents = prism::defaults::FromEnvironment().sharedTangents;
    // CPU BVH build quality (--bvh-quality, prism:geometry:bvhQuality; default
    // PRISM_BVH_QUALITY).
    prism::BvhQuality bvhQuality = prism::defaults::FromEnvironment().bvhQuality;
    // Metres per scene unit of auto media units (--meters-per-unit,
    // prism:materials:metersPerUnit; 0: the scene's, SceneOptions::metersPerUnit).
    float metersPerUnit = 0.0f;
    // Subdivision surfaces and displacement (prism:geometry:subdivisionLevel etc.;
    // defaults from PRISM_SUBDIVISION_LEVEL etc.).
    int subdivisionLevel = prism::defaults::FromEnvironment().subdivisionLevel;
    int subdivisionMaxFaces = prism::defaults::FromEnvironment().subdivisionMaxFaces;
    int subdivisionBudgetFaces = prism::defaults::FromEnvironment().subdivisionBudgetFaces;
    int displacementLevel = prism::defaults::FromEnvironment().displacementLevel;
    int displacementMaxFaces = prism::defaults::FromEnvironment().displacementMaxFaces;
    // The diameter of curves without widths (--default-curve-width,
    // prism:geometry:defaultCurveWidth, PRISM_DEFAULT_CURVE_WIDTH).
    double defaultCurveWidth = prism::defaults::FromEnvironment().defaultCurveWidth;
    // How finely cubic curves are divided (--curve-acceleration, prism:geometry:curveAcceleration;
    // default PRISM_CURVE_ACCELERATION).
    prism::CurveAcceleration curveAcceleration = prism::defaults::FromEnvironment().curveAcceleration;
    // The USD time code scenes load at (--time; default: the default time).
    std::optional<double> time;
    // Motion blur (docs/motion_blur.md): --shutter OPEN,CLOSE overrides the
    // camera's; --motion-blur false (or the render settings'
    // disableMotionBlur) renders the frame time's instant.
    std::optional<prism::Shutter> shutter;
    bool motionBlur = prism::defaults::kMotionBlur;
    bool progress = true; // --no-progress
    bool profile = false; // --profile: print the [PrismProfile] line (also PRISM_PROFILE=1)
    bool banner = true;   // --no-banner: no version header on stderr
    // --threads N: the CPU threads for rendering and loading (default
    // $PRISM_THREADS, else all).
    std::optional<int> threads;
    // --data-window X0,Y0,X1,Y1: render only the pixels whose centres lie in
    // this NDC window (y up), as a RenderSettings dataWindowNDC; the flag
    // takes precedence over the render settings'.
    std::optional<GfRange2f> dataWindow;
    // --strict: a material that fails to load, or a texture that cannot be
    // found or read, ends the run with an error before it renders.
    bool strict = false;
    // The persistent caches (--no-cache, prism:device:cacheEnabled, PRISM_CACHE):
    // unset keeps the environment's choice.
    std::optional<bool> cacheEnabled;
    // --cache-dir and the cache policy flags (--cache-budget-gb etc.): they
    // override the environment; a scene's RenderSettings never set them.
    CacheFlags cacheFlags;
    // The cache settings a scene's RenderSettings authored, which are ignored
    // (reported at the debug level once the renderer exists).
    std::vector<std::string> ignoredCacheSettings;
    // --denoise: none, aov (the image also gets a denoised layer) or replace
    // (its colour is the denoised colour); prism:denoise:enabled true is replace.
    std::string denoise = "none";
    prism::device::DenoiseSettings denoiseSettings;
    unsigned contributions = 7;
    // nee.mnee: --mnee, prism:paths:mnee; default PRISM_MNEE. nee.causticPass:
    // --caustic-pass, prism:paths:causticPass; default PRISM_CAUSTIC_PASS.
    prism::device::NeeSettings nee = [] {
        prism::device::NeeSettings settings;
        settings.mnee = prism::defaults::FromEnvironment().mnee;
        settings.causticPass = prism::defaults::FromEnvironment().causticPass;
        return settings;
    }();
    prism::color::Options color;
    // Options given on the command line (they take precedence over prism:*
    // render settings).
    std::set<std::string> given;
    // --material-aov NAME[=SOURCE]: material outputs declared for every
    // material and written as EXR layers.
    std::vector<prism::MaterialOutputDesc> materialAovs;
    // --output-oiio-attrib NAME=VALUE: OpenImageIO attributes of every image
    // written, over a product's prism:output:oiioAttributes.
    std::vector<prism::output::OiioAttribute> oiioAttributes;
};

void help();
Options parse(int argc, char** argv);
void validate(Options const& o);
void applyRenderSettings(VtDictionary const& settings, Options& o);
// The render settings the given flags set: the resolver leaves them unread.
prism::usd::detail::OverriddenSetting flagOverrides(Options const& o);
// A resolved RenderSettings prim's values (prism::usd::ResolvedRenderSettings) into the options.
void applyResolvedSettings(prism::usd::ResolvedRenderSettings const& resolved, Options& o);

} // namespace cli
