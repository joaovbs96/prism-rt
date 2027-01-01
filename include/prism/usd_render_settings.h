#pragma once

// What a USD stage's UsdRenderSettings prim asks for, as the command line
// applies it (module prism_usd; docs/sdk.md, "Render settings of a USD
// file"). prism::usd::Load never reads render settings: hosts that want the
// file's settings resolve them with prism::usd::ResolveRenderSettings
// (prism/usd.h) and apply them to their options. Standard library and prism
// types only, so that bindings without OpenUSD's headers can use it.
//
// Precedence, as on the command line: the host's own choices (the CLI's
// flags) > the RenderSettings prim > the environment (FromEnvironment) > the
// built-in defaults. Start from FromEnvironment() options, call ApplyTo, then
// set what the host chooses itself.

#include "backdrop.h"
#include "export.h"
#include "io.h"
#include "options.h"
#include "scene.h"
#include "session.h"
#include "settings.h"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace prism::usd {

struct LoadOptions;  // prism/usd.h

// A RenderVar of a product that PrismRT renders.
struct RenderVarSpec {
    std::string path;          // the RenderVar prim
    std::string name;          // the image layer's name: the prim's name
    std::string sourceName;    // its sourceName
    // The AOV it reads; unset for a source only the Hydra delegate renders.
    std::optional<Aov> aov;
    int components = 0;        // channels written (color3f: 3, color4f: 4, ...)
};

// One image: a RenderProduct, or the settings prim's own view.
struct RenderProductSpec {
    std::string path;          // the RenderProduct prim (the view: the settings prim)
    // The productName, relative names against the output directory; the
    // view's is empty (the host names its file).
    std::string output;
    std::string camera;        // the camera prim's path; empty: none
    unsigned width = 0, height = 0;
    // dataWindowNDC (xmin, ymin, xmax, ymax; y up) and the pixels whose
    // centres lie inside it, cut to the image (DataWindowPixels); unset: the
    // whole image. An empty window has width or height 0.
    std::array<float, 4> dataWindowNDC{0.0f, 0.0f, 1.0f, 1.0f};
    std::optional<Window> dataWindow;
    float pixelAspectRatio = 1.0f;
    ConformPolicy conformPolicy = ConformPolicy::ExpandAperture;
    // disableMotionBlur: the image is the frame time's instant.
    bool disableMotionBlur = false;
    // Its vars; unsupported ones are left out with a warning.
    std::vector<RenderVarSpec> vars;
    // prism:output:exrMultiPart: an EXR with a part per var instead of one
    // part with every layer.
    bool multiPart = false;
    // prism:output:oiioAttributes ("name=value" strings) by name: OpenImageIO
    // attributes of the file (io::WriteOptions::oiioAttributes).
    std::map<std::string, io::OiioAttributeValue> oiioAttributes;
};

// The settings prim's values. The optional fields are set only where the
// prim authors a usable value (an unusable one throws); ApplyTo writes only
// those, so unset fields keep the options' own (environment or default)
// values. Each field names its prism:* key (docs/hydra_settings.md).
struct ResolvedRenderSettings {
    // The RenderSettings prim; empty when the stage has none, and then
    // nothing below is set.
    std::string settingsPrim;
    // The prim's own camera, resolution, data window, pixel aspect ratio and
    // conform policy: the image the command line renders when it writes one
    // file (--output) instead of the products.
    RenderProductSpec view;
    // Its raster RenderProducts (the command line's outputs without --output).
    std::vector<RenderProductSpec> products;
    // UsdRenderSettings includedPurposes (default always renders; an empty
    // list renders default geometry only) and materialBindingPurposes, as
    // LoadOptions takes them.
    std::vector<std::string> includedPurposes, materialBindingPurposes;
    // UsdRenderSettings renderingColorSpace; empty when not authored.
    std::string renderingColorSpace;

    // Session: RenderSettings.
    std::optional<int> samples;                          // prism:sampling:samples
    std::optional<uint32_t> seed;                        // prism:sampling:seed
    std::optional<float> sampleClamp;                    // prism:sampling:sampleClamp
    std::optional<float> exposure;                       // prism:color:exposure (stops)
    std::optional<float> indirectClamp;                  // prism:sampling:indirectClamp
    std::optional<float> directClamp;                    // prism:sampling:directClamp
    std::optional<float> adaptiveThreshold;              // prism:sampling:adaptiveThreshold
    std::optional<int> adaptiveMinSamples;               // prism:sampling:adaptiveMinSamples
    std::optional<double> timeLimitSeconds;              // prism:sampling:timeLimitSeconds
    std::optional<bool> pixelCenters;                    // prism:sampling:pixelCenters
    std::optional<PixelFilter> pixelFilter;              // prism:sampling:pixelFilter
    std::optional<int> sobolGroups;                      // prism:sampling:sobolGroups (at least 4 applied)
    std::optional<int> maxDepth;                         // prism:paths:maxDepth
    std::optional<int> rouletteDepth;                    // prism:paths:rouletteDepth
    std::optional<int> maxVolumeDepth;                   // prism:paths:maxVolumeDepth
    std::optional<float> neeMinProbability;              // prism:paths:neeMinProbability
    std::optional<int> neeFromDepth;                     // prism:paths:neeFromDepth
    std::optional<std::string> lightSelection;           // prism:paths:lightSelection: all, spatial, power
    std::optional<bool> environmentMis;                  // prism:paths:environmentSampling: mis (true), bsdf
    std::optional<bool> mediumGuiding;                   // prism:paths:mediumGuiding
    std::optional<bool> emissiveSphereNee;               // prism:paths:emissiveSphereNee
    std::optional<bool> separateDome;                    // prism:paths:separateDome
    std::optional<bool> domeFolding;                     // prism:paths:domeFolding
    std::optional<MneeMode> mnee;                        // prism:paths:mnee
    std::optional<CausticPassMode> causticPass;          // prism:paths:causticPass
    std::optional<int> rouletteMode;                     // prism:paths:rouletteMode: clamped (0), unclamped (1)
    std::optional<bool> domeCameraVisibility;            // prism:domeLightCameraVisibility
    std::optional<bool> honorDoubleSided;                // prism:geometry:honorDoubleSided
    std::optional<TextureFiltering> textureFiltering;    // prism:materials:textureFiltering
    std::optional<bool> textureStreaming;                // prism:materials:textureStreaming
    std::optional<int> gpuTextureBudgetMiB;              // prism:materials:gpuTextureBudgetMiB
    std::optional<int> gpuTexturePrecision;              // prism:materials:gpuTexturePrecision
    std::optional<GpuTextureFilter> gpuTextureFilter;    // prism:materials:gpuTextureFilter

    // Session: the device and denoising.
    std::optional<DevicePreference> device;              // prism:device:type
    std::optional<bool> denoise;                         // prism:denoise:enabled: the colour is denoised
    std::optional<DenoiseQuality> denoiseQuality;        // prism:denoise:quality
    std::optional<bool> denoisePrefilter;                // prism:denoise:prefilter
    std::optional<int> denoiseMemoryBudgetMiB;           // prism:denoise:memoryBudgetMiB
    std::optional<CpuWorkerPriority> cpuWorkerPriority;  // prism:device:cpuWorkerPriority
    std::optional<int> cpuReservedThreads;               // prism:device:cpuReservedThreads

    // Scene: SceneOptions.
    std::optional<int> subdivisionLevel;                 // prism:geometry:subdivisionLevel
    std::optional<int> subdivisionMaxFaces;              // prism:geometry:subdivisionMaxFaces
    std::optional<int> subdivisionBudgetFaces;           // prism:geometry:subdivisionBudgetFaces
    std::optional<int> displacementLevel;                // prism:geometry:displacementLevel
    std::optional<int> displacementMaxFaces;             // prism:geometry:displacementMaxFaces
    std::optional<SharedTangents> sharedTangents;        // prism:geometry:sharedTangents
    std::optional<BvhQuality> bvhQuality;                // prism:geometry:bvhQuality
    std::optional<float> metersPerUnit;                  // prism:materials:metersPerUnit

    // Renderer: RendererOptions.
    std::optional<bool> sssFallback;                     // prism:materials:sssFallback
    std::optional<std::string> materialxRepairs;         // prism:materials:materialxRepairs
    std::optional<MaterialOptions::CompileMode> compileMode;  // prism:materials:compileMode
    std::optional<std::string> untaggedColors;           // prism:materials:untaggedColors: lin_rec709, working
    std::optional<std::string> mediaUnits;               // prism:materials:mediaUnits: scene, auto
    std::optional<bool> cacheEnabled;                    // prism:device:cacheEnabled
    std::optional<std::string> colorConfig;              // prism:color:config
    std::optional<std::string> colorWorkingSpace;        // prism:color:workingSpace
    std::optional<std::string> colorDisplay;             // prism:color:display
    std::optional<std::string> colorView;                // prism:color:view
    std::optional<std::string> colorOutputSpace;         // prism:color:outputSpace

    // The studio backdrop (AddBackdrop when backdrop is Light or Dark).
    std::optional<BackdropStyle> backdrop;               // prism:geometry:backdrop
    std::optional<BackdropShape> backdropShape;          // prism:geometry:backdropShape
    std::optional<UpAxis> backdropUpAxis;                // prism:geometry:backdropUpAxis
    std::optional<double> backdropAzimuth;               // prism:geometry:backdropAzimuth
    std::optional<BackdropLightBounce> backdropLightBounce;  // prism:geometry:backdropLightBounce

    // Authored cache policy settings, which a scene cannot set (the cache
    // policy is the host's; docs/caches.md): ignored.
    std::vector<std::string> ignoredSettings;
    // Unsupported products and vars, and attributes no setting uses (old
    // names); with ResolveRenderSettingsOptions::strict the latter throw instead.
    std::vector<std::string> warnings;

    // Scene: SceneOptions (last: the fields above keep their offsets).
    std::optional<double> defaultCurveWidth;             // prism:geometry:defaultCurveWidth
    std::optional<CurveAcceleration> curveAcceleration;  // prism:geometry:curveAcceleration

    // Session: RenderSettings.
    std::optional<int> textureSizeLimit;                 // prism:materials:textureSizeLimit

    // Writes the set fields into the options. RendererOptions: colour
    // (renderingColorSpace when authored), materials and cacheEnabled.
    // SceneOptions: subdivision, displacement, tangents, BVH quality and
    // metersPerUnit (clamped as the command line clamps them).
    // RenderSettings: the sampling, path, texture and NEE fields.
    // SessionOptions: the device, the RenderSettings above, denoising
    // (denoise true: the colour is the denoised colour, with denoiseQuality
    // and denoisePrefilter) and the view's resolution, data window, pixel
    // aspect ratio and conform policy (not its camera: load it with
    // LoadCamera(stage, view.camera)). BackdropOptions: shape, up axis, azimuth
    // and light bounce (style too, but backdrop None means no backdrop at all).
    // LoadOptions (prism/usd.h): the purposes, and with the view's
    // disableMotionBlur no motion (a closed shutter, no camera shutters).
    PRISM_USD_API void ApplyTo(RendererOptions& options) const;
    PRISM_USD_API void ApplyTo(SceneOptions& options) const;
    PRISM_USD_API void ApplyTo(RenderSettings& settings) const;
    PRISM_USD_API void ApplyTo(SessionOptions& options) const;
    PRISM_USD_API void ApplyTo(BackdropOptions& options) const;
    PRISM_USD_API void ApplyTo(LoadOptions& options) const;
};

// ResolveRenderSettings' choices.
struct ResolveRenderSettingsOptions {
    // The RenderSettings prim; empty: the stage's renderSettingsPrimPath.
    std::string settingsPrim;
    // The directory relative productNames resolve against; empty: as written.
    std::string outputDirectory;
    // An authored attribute that no setting uses (an old name) throws
    // Error(InvalidArgument) instead of a warning.
    bool strict = false;
};

// WriteProduct's choices.
struct WriteProductOptions {
    // Material AOVs (RenderResult::materialAovs) by name, written as layers
    // after the vars' (the CLI's --material-aov); formats without layers get
    // none, with a warning.
    std::vector<std::string> materialAovs;
};

// Writes a product of a render of its view, as the command line writes its
// products (prism_io): a layer per var, named after it (the first colour var
// is the beauty; a colour var of 4 components from an RGB render gets alpha
// 1), in one part or, with multiPart, a part per var; the product's
// oiioAttributes on the file; the result's data window. Vars whose AOV the
// result lacks are left out with a message in *warnings; when none was
// rendered nothing is written and it returns false. Throws Error(Internal)
// when the file cannot be written.
PRISM_USD_API bool WriteProduct(RenderProductSpec const& product, RenderResult const& result,
                                Renderer const& renderer, WriteProductOptions const& options = {},
                                std::vector<std::string>* warnings = nullptr);

// UsdRenderSettings dataWindowNDC (xmin, ymin, xmax, ymax; y up) as pixels
// of a width x height image: those whose centres lie inside it, top row
// first, cut to the image (overscan is not rendered). Unset: the whole image.
PRISM_USD_API std::optional<Window> DataWindowPixels(std::array<float, 4> const& dataWindowNDC, unsigned width,
                                                     unsigned height);

} // namespace prism::usd
