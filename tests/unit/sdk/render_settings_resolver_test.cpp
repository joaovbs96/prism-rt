// prism::usd::ResolveRenderSettings (prism/usd_render_settings.h), through
// the public headers only: a stage without settings resolves to nothing; an
// authored RenderSettings prim gives its view, products, purposes and prism:*
// values; ApplyTo writes the authored values and nothing else; unusable
// values, unknown attributes under strict and a path that is not a settings
// prim throw.
#include <prism/renderer.h>
#include <prism/usd.h>

#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>

#include <filesystem>
#include <iostream>
#include <string>

namespace {

int failures = 0;

void Check(bool condition, std::string const& message)
{
    if (!condition) {
        ++failures;
        std::cerr << "FAILED: " << message << '\n';
    }
}

pxr::UsdStageRefPtr Stage(std::string const& text)
{
    pxr::SdfLayerRefPtr layer = pxr::SdfLayer::CreateAnonymous(".usda");
    if (!layer->ImportFromString(text)) return nullptr;
    return pxr::UsdStage::Open(layer);
}

const char* kAuthored = R"(#usda 1.0
(
    renderSettingsPrimPath = "/Render/Settings"
)
def Camera "Camera"
{
    float horizontalAperture = 20
    float verticalAperture = 10
}
def Scope "Render"
{
    def RenderSettings "Settings"
    {
        rel camera = </Camera>
        uniform int2 resolution = (40, 20)
        uniform float4 dataWindowNDC = (0, 0, 0.5, 1)
        uniform token aspectRatioConformPolicy = "cropAperture"
        uniform bool disableMotionBlur = 1
        uniform token[] includedPurposes = ["default", "proxy"]
        uniform token[] materialBindingPurposes = ["preview", ""]
        uniform token renderingColorSpace = "lin_ap1_scene"
        rel products = [</Render/Image>, </Render/Points>]
        int prism:sampling:samples = 12
        int prism:sampling:seed = 7
        float prism:sampling:adaptiveThreshold = 0
        double prism:sampling:indirectClamp = 5
        int prism:paths:maxDepth = 9
        token prism:paths:lightSelection = "power"
        string prism:paths:environmentSampling = "bsdf"
        bool prism:paths:mnee = 0
        token prism:paths:causticPass = "on"
        int prism:sampling:sobolGroups = 2
        token prism:sampling:pixelFilter = "box"
        bool prism:geometry:honorDoubleSided = 1
        bool prism:domeLightCameraVisibility = 0
        bool prism:paths:transparentBackground = 1
        int prism:geometry:subdivisionLevel = 0
        token prism:geometry:sharedTangents = "on"
        token prism:geometry:curveAcceleration = "compact"
        token prism:geometry:backdrop = "dark"
        double prism:geometry:backdropAzimuth = 30
        token prism:geometry:backdropLightBounce = "neutral"
        bool prism:materials:sssFallback = 1
        token prism:materials:mediaUnits = "auto"
        token prism:materials:untaggedColors = "working"
        token prism:device:type = "cpu"
        bool prism:denoise:enabled = 1
        token prism:denoise:quality = "fast"
        string prism:color:view = "Un-tone-mapped"
        float prism:device:cacheBudgetGB = 3
    }
    def RenderProduct "Image"
    {
        token productName = "image.exr"
        rel orderedVars = [</Render/Vars/Color>, </Render/Vars/Normal>]
    }
    def RenderProduct "Points"
    {
        token productType = "deepRaster"
        token productName = "points.exr"
        rel orderedVars = </Render/Vars/Color>
    }
    def Scope "Vars"
    {
        def RenderVar "Color"
        {
            uniform string sourceName = "color"
            uniform token dataType = "color3f"
        }
        def RenderVar "Normal"
        {
            uniform string sourceName = "normal"
            uniform token dataType = "normal3f"
        }
    }
}
)";

const char* kSecond = R"(#usda 1.0
def Camera "Camera"
{
}
def RenderSettings "Other"
{
    rel camera = </Camera>
    int prism:sampling:samples = 3
    int prism:maxDepth = 4
}
def RenderSettings "Bad"
{
    token prism:paths:lightSelection = "every"
}
def Scope "NotSettings"
{
}
)";

template <class F>
bool Throws(F&& call, prism::ErrorCode code)
{
    try {
        call();
    } catch (prism::Error const& error) {
        return error.code() == code;
    }
    return false;
}

} // namespace

int main()
{
    using namespace prism;

    // No settings prim: nothing.
    {
        auto stage = Stage("#usda 1.0\ndef Camera \"Camera\"\n{\n}\n");
        const usd::ResolvedRenderSettings none = usd::ResolveRenderSettings(stage);
        Check(none.settingsPrim.empty() && none.products.empty() && !none.samples && none.includedPurposes.empty(),
              "a stage without settings resolves to nothing");
        SessionOptions options = SessionOptions::BuiltIn();
        const SessionOptions before = options;
        none.ApplyTo(options);
        Check(options.width == before.width && options.settings.samples == before.settings.samples &&
                  !options.dataWindow,
              "nothing resolved changes nothing");
    }

    auto stage = Stage(kAuthored);
    Check(bool(stage), "the authored stage opens");
    if (!stage) return 1;
    usd::ResolveRenderSettingsOptions resolveOptions;
    resolveOptions.outputDirectory = "out";
    const usd::ResolvedRenderSettings r = usd::ResolveRenderSettings(stage, resolveOptions);
    Check(r.settingsPrim == "/Render/Settings", "the stage's renderSettingsPrimPath");
    Check(r.view.camera == "/Camera" && r.view.width == 40 && r.view.height == 20, "the view's camera and size");
    Check(r.view.output.empty(), "the view names no file");
    Check(r.view.dataWindow && r.view.dataWindow->x == 0 && r.view.dataWindow->y == 0 &&
              r.view.dataWindow->width == 20 && r.view.dataWindow->height == 20,
          "the view's data window in pixels");
    Check(r.view.dataWindowNDC[2] == 0.5f, "the view's data window in NDC");
    Check(r.view.conformPolicy == ConformPolicy::CropAperture, "the conform policy");
    Check(r.view.disableMotionBlur, "disableMotionBlur");
    Check(r.products.size() == 1 && r.products[0].path == "/Render/Image", "raster products only");
    if (r.products.size() == 1) {
        auto const& product = r.products[0];
        Check(product.output == (std::filesystem::path("out") / "image.exr").string(),
              "product names resolve against the output directory");
        Check(product.vars.size() == 2 && product.vars[0].aov == Aov::Color && product.vars[0].components == 3 &&
                  product.vars[1].aov == Aov::Normal && product.vars[1].name == "Normal",
              "the product's vars");
    }
    bool warnedDeep = false;
    for (auto const& warning : r.warnings) warnedDeep |= warning.find("deepRaster") != std::string::npos;
    Check(warnedDeep, "an unsupported product is a warning");
    Check(r.includedPurposes == std::vector<std::string>{"default", "proxy"}, "includedPurposes");
    Check(r.materialBindingPurposes == std::vector<std::string>{"preview", ""}, "materialBindingPurposes");
    Check(r.renderingColorSpace == "lin_ap1_scene", "renderingColorSpace");
    Check(r.ignoredSettings == std::vector<std::string>{"prism:device:cacheBudgetGB"},
          "the cache policy is not a scene's");

    // The prism:* values, any numeric type, tokens or strings, bools for modes.
    Check(r.samples == 12 && r.seed == 7u && r.adaptiveThreshold == 0.0f && r.indirectClamp == 5.0f &&
              r.maxDepth == 9,
          "numbers");
    Check(r.lightSelection == std::string("power") && r.environmentMis == false, "path modes");
    Check(r.mnee == MneeMode::Off && r.causticPass == CausticPassMode::On, "MNEE and the caustic pass");
    Check(r.pixelFilter == PixelFilter::Box, "the pixel filter");
    Check(r.honorDoubleSided == true && r.domeCameraVisibility == false && r.transparentBackground == true, "booleans");
    Check(r.subdivisionLevel == 0 && r.sharedTangents == SharedTangents::On &&
              r.curveAcceleration == CurveAcceleration::Compact,
          "geometry");
    Check(r.backdrop == BackdropStyle::Dark && r.backdropAzimuth == 30.0 &&
              r.backdropLightBounce == BackdropLightBounce::Neutral,
          "the backdrop");
    Check(r.sssFallback == true && r.mediaUnits == std::string("auto") && r.untaggedColors == std::string("working"),
          "materials");
    Check(r.device == DevicePreference::Cpu && r.denoise == true && r.denoiseQuality == DenoiseQuality::Fast,
          "device and denoising");
    Check(r.colorView == std::string("Un-tone-mapped") && !r.colorDisplay, "colour");
    Check(!r.rouletteDepth && !r.timeLimitSeconds && !r.bvhQuality,
          "unauthored settings stay unset");

    // ApplyTo: the authored values over the options' own.
    {
        SessionOptions options = SessionOptions::BuiltIn();
        options.settings.rouletteDepth = 17;
        r.ApplyTo(options);
        Check(options.width == 40 && options.height == 20 && options.dataWindow &&
                  options.dataWindow->width == 20 && options.conformPolicy == ConformPolicy::CropAperture,
              "the session gets the view");
        Check(options.device == DevicePreference::Cpu, "the session's device");
        Check(options.settings.samples == 12 && options.settings.seed == 7u && options.settings.maxDepth == 9 &&
                  options.settings.adaptiveThreshold == 0.0f && options.settings.rouletteDepth == 17,
              "authored render settings, others kept");
        Check(!options.settings.nee.spatialLights && !options.settings.nee.allLights && !options.settings.environmentMis,
              "light selection power, BSDF environment sampling");
        Check(options.settings.nee.sobolGroups == 4, "at least 4 Sobol groups");
        Check(options.settings.honorDoubleSided && !options.settings.domeCameraVisibility &&
                  options.settings.transparentBackground,
              "booleans applied");
        Check(options.denoise && options.denoise->quality == DenoiseQuality::Fast && options.denoisedColor,
              "denoised colour");
    }
    {
        SceneOptions options = SceneOptions::BuiltIn();
        options.subdivisionLevel = 3;
        options.bvhQuality = BvhQuality::Low;
        r.ApplyTo(options);
        Check(options.subdivisionLevel == 0 && options.sharedTangents == SharedTangents::On &&
                  options.bvhQuality == BvhQuality::Low && options.curveAcceleration == CurveAcceleration::Compact,
              "scene options");
    }
    {
        RendererOptions options;
        options.color.display = "sRGB - Display";
        r.ApplyTo(options);
        Check(options.materials.sssFallback && options.materials.mediaUnits == "auto" &&
                  options.materials.untaggedColors == "working" && options.color.view == "Un-tone-mapped" &&
                  options.color.display == "sRGB - Display" && options.color.renderingColorSpace == "lin_ap1_scene",
              "renderer options");
    }
    {
        BackdropOptions options;
        r.ApplyTo(options);
        Check(options.style == BackdropStyle::Dark && options.azimuth == 30.0 &&
                  options.lightBounce == BackdropLightBounce::Neutral,
              "backdrop options");
        usd::LoadOptions load;
        r.ApplyTo(load);
        Check(load.includedPurposes.size() == 2 && load.bindingPurposes.size() == 2 &&
                  load.bindingPurposes[1].IsEmpty() && !load.cameraShutters,
              "load options: purposes, no motion with disableMotionBlur");
    }

    // Another prim; an unknown attribute warns, or throws when strict.
    auto second = Stage(kSecond);
    Check(bool(second), "the second stage opens");
    if (second) {
        Check(usd::ResolveRenderSettings(second).settingsPrim.empty(), "no renderSettingsPrimPath: nothing");
        usd::ResolveRenderSettingsOptions other;
        other.settingsPrim = "/Other";
        const usd::ResolvedRenderSettings resolved = usd::ResolveRenderSettings(second, other);
        Check(resolved.samples == 3 && resolved.view.camera == "/Camera", "a named settings prim");
        Check(resolved.includedPurposes == std::vector<std::string>{"default", "render"},
              "unauthored includedPurposes: the schema's fallback");
        Check(resolved.warnings.size() == 1 && resolved.warnings[0].find("prism:maxDepth") != std::string::npos,
              "an unknown attribute is a warning");
        other.strict = true;
        Check(Throws([&] { usd::ResolveRenderSettings(second, other); }, ErrorCode::InvalidArgument),
              "strict: an unknown attribute throws");
        other = {};
        other.settingsPrim = "/Bad";
        Check(Throws([&] { usd::ResolveRenderSettings(second, other); }, ErrorCode::InvalidArgument),
              "an unusable value throws");
        other.settingsPrim = "/NotSettings";
        Check(Throws([&] { usd::ResolveRenderSettings(second, other); }, ErrorCode::InvalidArgument),
              "a prim that is not a RenderSettings prim throws");
    }
    Check(Throws([] { usd::ResolveRenderSettings(std::string("no/such/file.usda")); }, ErrorCode::NotFound),
          "a missing file throws NotFound");

    // Data windows: pixel centres inside, cut to the image.
    Check(!usd::DataWindowPixels({0, 0, 1, 1}, 8, 4), "the full window is unset");
    auto window = usd::DataWindowPixels({0.25f, 0.5f, 0.75f, 1.0f}, 8, 4);
    Check(window && window->x == 2 && window->y == 0 && window->width == 4 && window->height == 2,
          "a window's pixels, top row first");
    window = usd::DataWindowPixels({-0.5f, 0.0f, 0.5f, 1.0f}, 8, 4);
    Check(window && window->x == 0 && window->width == 4, "overscan is cut to the image");

    if (failures) return 1;
    std::cout << "render settings resolver: ok\n";
    return 0;
}
