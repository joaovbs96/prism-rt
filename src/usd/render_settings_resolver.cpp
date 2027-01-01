// A RenderSettings prim's settings, read once for the command line and for
// prism::usd::ResolveRenderSettings (render_settings_resolver.h).
#include "render_settings_resolver.h"

#include "cache/policy.h"
#include "color/untagged_color.h"
#include "device/denoiser.h"
#include "device/device.h"
#include "material/materialx/media_units.h"
#include "renderer/render_defaults.h"
#include "renderer/render_setting_table.h"
#include "usd/open_stage.h"

#include <prism/types.h>

#include <pxr/usd/usdGeom/tokens.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <tuple>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::usd {
namespace detail {
namespace {

[[noreturn]] void Invalid(std::string const& message) { throw prism::Error(ErrorCode::InvalidArgument, message); }

} // namespace

RenderProductSpec PublicProduct(prism::output::RenderProductRequest const& request)
{
    RenderProductSpec product;
    product.path = request.path.GetString();
    product.output = request.output;
    product.camera = request.camera.IsEmpty() ? std::string() : request.camera.GetString();
    product.width = unsigned(std::max(request.width, 0));
    product.height = unsigned(std::max(request.height, 0));
    product.dataWindowNDC = {request.dataWindowNDC.GetMin()[0], request.dataWindowNDC.GetMin()[1],
                             request.dataWindowNDC.GetMax()[0], request.dataWindowNDC.GetMax()[1]};
    product.dataWindow = DataWindowPixels(product.dataWindowNDC, product.width, product.height);
    product.pixelAspectRatio = request.pixelAspectRatio;
    product.conformPolicy = prism::output::PublicConformPolicy(request.aspectRatioConformPolicy);
    product.disableMotionBlur = request.disableMotionBlur;
    for (auto const& source : request.vars) {
        RenderVarSpec var;
        var.path = source.path.GetString();
        var.name = source.name;
        var.sourceName = source.sourceName;
        // Sources only the Hydra delegate renders have no public AOV here.
        if (auto const* info = prism::output::FindAov(source.kind); info && info->standalone)
            var.aov = prism::output::PublicAov(source.kind);
        var.components = source.components;
        product.vars.push_back(std::move(var));
    }
    product.multiPart = request.multiPart;
    for (auto const& attribute : request.oiioAttributes) product.oiioAttributes[attribute.name] = attribute.value;
    return product;
}

// The order of the checks is the command line's: unknown attributes first,
// then each setting in turn.
void ReadRenderSettings(VtDictionary const& settings, bool strict, OverriddenSetting const& overridden,
                        ResolvedRenderSettings& out)
{
    namespace key = prism::settings::key;
    using prism::output::SettingText;
    for (auto const& [name, unused] : settings) {
        const std::string message = prism::settings::UnknownSettingMessage(name);
        if (message.empty()) continue;
        if (strict) Invalid(message);
        out.warnings.push_back(message);
    }
    // The cache policy is machine-wide: only the host and the environment
    // set it (docs/caches.md).
    for (auto const* setting : prism::cache::kPolicySettings)
        if (settings.find(setting->hydra) != settings.end()) out.ignoredSettings.push_back(setting->hydra);
    auto read = [&](const char* name) { return !overridden || !overridden(name); };
    auto value = [&](const char* name) -> VtValue const* {
        if (!read(name)) return nullptr;
        const auto found = settings.find(name);
        return found == settings.end() ? nullptr : &found->second;
    };
    // A number of any numeric type; a value the type cannot hold (out of
    // range, NaN for an integer) casts to an empty value and is ignored.
    auto number = [&]<class T>(const char* name, std::optional<T>* field) {
        auto const* v = value(name);
        if (!v) return;
        const VtValue cast = VtValue::Cast<T>(*v);
        if (cast.IsHolding<T>()) *field = cast.UncheckedGet<T>();
    };
    auto integer = [&]<class T>(const char* name, std::optional<T>* field) {
        std::optional<int> parsed;
        number(name, &parsed);
        if (parsed) *field = static_cast<T>(*parsed);
    };
    auto text = [&](const char* name) -> std::string {
        return read(name) ? SettingText(settings, name) : std::string();
    };
    auto boolean = [&](const char* name, std::optional<bool>* field) {
        if (auto const* v = value(name); v && v->IsHolding<bool>()) *field = v->UncheckedGet<bool>();
    };
    integer(key::samples, &out.samples);
    integer(key::maxDepth, &out.maxDepth);
    integer(key::rouletteDepth, &out.rouletteDepth);
    integer(key::maxVolumeDepth, &out.maxVolumeDepth);
    integer(key::seed, &out.seed);
    number(key::sampleClamp, &out.sampleClamp);
    if (number(key::exposure, &out.exposure); out.exposure && !std::isfinite(*out.exposure))
        Invalid(std::string(key::exposure) + " must be finite");
    number(key::indirectClamp, &out.indirectClamp);
    number(key::directClamp, &out.directClamp);
    number(key::adaptiveThreshold, &out.adaptiveThreshold);
    integer(key::adaptiveMinSamples, &out.adaptiveMinSamples);
    number(key::neeMinProbability, &out.neeMinProbability);
    number(key::metersPerUnit, &out.metersPerUnit);
    integer(key::neeFromDepth, &out.neeFromDepth);
    if (auto mode = text(key::lightSelection); !mode.empty()) {
        if (mode != "all" && mode != "spatial" && mode != "power")
            Invalid(std::string(key::lightSelection) + " takes all, spatial or power");
        out.lightSelection = mode;
    }
    if (auto mode = text(key::environmentSampling); !mode.empty()) {
        if (mode != "mis" && mode != "bsdf") Invalid(std::string(key::environmentSampling) + " takes mis or bsdf");
        out.environmentMis = mode == "mis";
    }
    if (auto mode = text(key::textureFiltering); !mode.empty()) {
        if (mode != "filtered" && mode != "bilinear")
            Invalid(std::string(key::textureFiltering) + " takes filtered or bilinear");
        out.textureFiltering = mode == "bilinear" ? TextureFiltering::Bilinear : TextureFiltering::Filtered;
    }
    boolean(key::honorDoubleSided, &out.honorDoubleSided);
    boolean(key::domeCameraVisibilityAttribute, &out.domeCameraVisibility);
    boolean(key::pixelCenters, &out.pixelCenters);
    if (auto name = text(key::pixelFilter); !name.empty()) {
        PixelFilter parsed;
        if (!prism::defaults::ParsePixelFilter(name, &parsed))
            Invalid(std::string(key::pixelFilter) + " takes blackmanHarris or box");
        out.pixelFilter = parsed;
    }
    boolean(key::denoiseEnabled, &out.denoise);
    if (auto quality = text(key::denoiseQuality); !quality.empty()) {
        DenoiseQuality parsed;
        if (!prism::device::ParseDenoiseQuality(quality, &parsed))
            Invalid(std::string(key::denoiseQuality) + " takes fast, balanced or high");
        out.denoiseQuality = parsed;
    }
    boolean(key::denoisePrefilter, &out.denoisePrefilter);
    integer(key::denoiseMemoryBudgetMiB, &out.denoiseMemoryBudgetMiB);
    if (out.denoiseMemoryBudgetMiB && *out.denoiseMemoryBudgetMiB < 0)
        Invalid(std::string(key::denoiseMemoryBudgetMiB) + " must be nonnegative (0: no limit)");
    number(key::timeLimitSeconds, &out.timeLimitSeconds);
    boolean(key::textureStreaming, &out.textureStreaming);
    integer(key::textureSizeLimit, &out.textureSizeLimit);
    if (out.textureSizeLimit && *out.textureSizeLimit < 0)
        Invalid(std::string(key::textureSizeLimit) + " must be nonnegative (0: no limit)");
    integer(key::gpuTextureBudgetMiB, &out.gpuTextureBudgetMiB);
    integer(key::gpuTexturePrecision, &out.gpuTexturePrecision);
    if (out.gpuTexturePrecision && !prism::defaults::ValidGpuTexturePrecision(*out.gpuTexturePrecision))
        Invalid(std::string(key::gpuTexturePrecision) + " must be 8 or 16");
    if (auto mode = text(key::gpuTextureFilter); !mode.empty()) {
        GpuTextureFilter filter;
        if (!prism::defaults::ParseGpuTextureFilter(mode, &filter))
            Invalid(std::string(key::gpuTextureFilter) + " must be hardware or reference");
        out.gpuTextureFilter = filter;
    }
    boolean(key::sssFallback, &out.sssFallback);
    if (auto repairs = text(key::materialxRepairs); !repairs.empty()) out.materialxRepairs = repairs;
    if (auto mode = text(key::compileMode); !mode.empty()) {
        MaterialOptions::CompileMode parsed;
        if (!prism::defaults::ParseCompileMode(mode, &parsed))
            Invalid(std::string(key::compileMode) + " takes auto, class or shared");
        out.compileMode = parsed;
    }
    if (auto policy = text(key::untaggedColors); !policy.empty()) {
        prism::color::UntaggedColorPolicy parsed;
        if (!prism::color::ParseUntaggedColorPolicy(policy, &parsed))
            Invalid(std::string(key::untaggedColors) + " takes lin_rec709 or working");
        out.untaggedColors = std::string(prism::color::UntaggedColorPolicyName(parsed));
    }
    if (auto units = text(key::mediaUnits); !units.empty()) {
        prism::materials::MediaUnits parsed;
        if (!prism::materials::ParseMediaUnits(units, &parsed))
            Invalid(std::string(key::mediaUnits) + " takes scene or auto");
        out.mediaUnits = std::string(prism::materials::MediaUnitsName(parsed));
    }
    if (read(key::sharedTangents)) {
        if (auto const* v = value(key::sharedTangents); v && v->IsHolding<bool>()) {
            out.sharedTangents = v->UncheckedGet<bool>() ? SharedTangents::On : SharedTangents::Off;
        } else if (auto mode = text(key::sharedTangents); !mode.empty()) {
            SharedTangents parsed;
            if (!ParseSharedTangents(mode, &parsed))
                Invalid(std::string(key::sharedTangents) + " takes off, auto or on");
            out.sharedTangents = parsed;
        }
    }
    if (auto quality = text(key::bvhQuality); !quality.empty()) {
        BvhQuality parsed;
        if (!ParseBvhQuality(quality, &parsed))
            Invalid(std::string(key::bvhQuality) + " takes auto, low, medium or high");
        out.bvhQuality = parsed;
    }
    if (auto style = text(key::backdrop); !style.empty()) {
        BackdropStyle parsed;
        if (!ParseBackdropStyle(style, &parsed)) Invalid(std::string(key::backdrop) + " takes none, light or dark");
        out.backdrop = parsed;
    }
    if (auto shape = text(key::backdropShape); !shape.empty()) {
        BackdropShape parsed;
        if (!ParseBackdropShape(shape, &parsed)) Invalid(std::string(key::backdropShape) + " takes cyclorama or wall");
        out.backdropShape = parsed;
    }
    if (auto bounce = text(key::backdropLightBounce); !bounce.empty()) {
        BackdropLightBounce parsed;
        if (!ParseBackdropLightBounce(bounce, &parsed))
            Invalid(std::string(key::backdropLightBounce) + " takes color or neutral");
        out.backdropLightBounce = parsed;
    }
    if (auto axis = text(key::backdropUpAxis); !axis.empty()) {
        UpAxis parsed;
        if (!ParseUpAxis(axis, &parsed)) Invalid(std::string(key::backdropUpAxis) + " takes y or z");
        out.backdropUpAxis = parsed;
    }
    if (auto const* v = value(key::backdropAzimuth); v && v->CanCast<double>()) {
        const double azimuth = VtValue::Cast<double>(*v).UncheckedGet<double>();
        if (!std::isfinite(azimuth)) Invalid(std::string(key::backdropAzimuth) + " takes a number of degrees");
        out.backdropAzimuth = azimuth;
    }
    boolean(key::mediumGuiding, &out.mediumGuiding);
    boolean(key::emissiveSphereNee, &out.emissiveSphereNee);
    boolean(key::separateDome, &out.separateDome);
    boolean(key::domeFolding, &out.domeFolding);
    if (auto const* v = value(key::mnee); v && v->IsHolding<bool>()) {
        out.mnee = v->UncheckedGet<bool>() ? MneeMode::On : MneeMode::Off;
    } else if (auto mode = text(key::mnee); !mode.empty()) {
        MneeMode parsed;
        if (!ParseMneeMode(mode, &parsed)) Invalid(std::string(key::mnee) + " takes auto, on or off");
        out.mnee = parsed;
    }
    if (auto const* v = value(key::causticPass); v && v->IsHolding<bool>()) {
        out.causticPass = v->UncheckedGet<bool>() ? CausticPassMode::On : CausticPassMode::Off;
    } else if (auto mode = text(key::causticPass); !mode.empty()) {
        CausticPassMode parsed;
        if (!ParseCausticPassMode(mode, &parsed)) Invalid(std::string(key::causticPass) + " takes auto, on or off");
        out.causticPass = parsed;
    }
    if (auto mode = text(key::rouletteMode); !mode.empty()) {
        if (mode != "clamped" && mode != "unclamped")
            Invalid(std::string(key::rouletteMode) + " takes clamped or unclamped");
        out.rouletteMode = mode == "unclamped" ? 1 : 0;
    }
    integer(key::sobolGroups, &out.sobolGroups);
    boolean(key::cacheEnabled, &out.cacheEnabled);
    integer(key::subdivisionLevel, &out.subdivisionLevel);
    integer(key::subdivisionMaxFaces, &out.subdivisionMaxFaces);
    integer(key::subdivisionBudgetFaces, &out.subdivisionBudgetFaces);
    integer(key::displacementLevel, &out.displacementLevel);
    integer(key::displacementMaxFaces, &out.displacementMaxFaces);
    number(key::defaultCurveWidth, &out.defaultCurveWidth);
    if (out.defaultCurveWidth && !prism::defaults::ValidCurveWidth(*out.defaultCurveWidth)) {
        out.warnings.push_back(std::string(key::defaultCurveWidth) + " must be positive; ignored");
        out.defaultCurveWidth.reset();
    }
    if (auto acceleration = text(key::curveAcceleration); !acceleration.empty()) {
        CurveAcceleration parsed;
        if (!ParseCurveAcceleration(acceleration, &parsed))
            Invalid(std::string(key::curveAcceleration) + " takes compact, balanced or fast");
        out.curveAcceleration = parsed;
    }
    if (auto name = text(key::deviceType); !name.empty()) {
        DevicePreference parsed;
        if (!prism::device::ParseDevicePreference(name, &parsed)) {
            const std::string removed = prism::device::RemovedDeviceMessage(name);
            Invalid(removed.empty() ? std::string(key::deviceType) + " must be auto, cpu, vulkan or metal"
                                    : std::string(key::deviceType) + ": " + removed);
        }
        out.device = parsed;
    }
    if (auto name = text(key::cpuWorkerPriority); !name.empty()) {
        CpuWorkerPriority parsed;
        if (!ParseCpuWorkerPriority(name, &parsed))
            Invalid(std::string(key::cpuWorkerPriority) + " takes normal or below");
        out.cpuWorkerPriority = parsed;
    }
    integer(key::cpuReservedThreads, &out.cpuReservedThreads);
    if (out.cpuReservedThreads && *out.cpuReservedThreads < 0)
        Invalid(std::string(key::cpuReservedThreads) + " must be 0 or more");
    for (auto [name, field] : {std::tuple{key::colorConfig, &out.colorConfig},
                               std::tuple{key::colorWorkingSpace, &out.colorWorkingSpace},
                               std::tuple{key::colorDisplay, &out.colorDisplay},
                               std::tuple{key::colorView, &out.colorView},
                               std::tuple{key::colorOutputSpace, &out.colorOutputSpace}}) {
        if (auto value = text(name); !value.empty()) *field = value;
    }
}

Resolution Resolve(UsdStageRefPtr const& stage, ResolveRenderSettingsOptions const& options, OverriddenSetting const& overridden)
{
    Resolution resolution;
    ResolvedRenderSettings& out = resolution.settings;
    resolution.job =
        prism::output::ResolveRenderJob(stage, options.settingsPrim, options.outputDirectory, &out.warnings);
    if (!resolution.job) return resolution;
    auto const& job = *resolution.job;
    out.settingsPrim = job.settings.GetString();
    out.view = PublicProduct(job.base);
    for (auto const& product : job.products) out.products.push_back(PublicProduct(product));
    // Default geometry always renders; an empty includedPurposes renders it
    // alone.
    for (auto const& purpose : job.includedPurposes) out.includedPurposes.push_back(purpose.GetString());
    if (out.includedPurposes.empty()) out.includedPurposes.push_back(UsdGeomTokens->default_.GetString());
    for (auto const& purpose : job.materialBindingPurposes) out.materialBindingPurposes.push_back(purpose.GetString());
    out.renderingColorSpace = job.renderingColorSpace;
    ReadRenderSettings(job.namespacedSettings, options.strict, overridden, out);
    return resolution;
}

} // namespace detail

std::optional<Window> DataWindowPixels(std::array<float, 4> const& ndc, unsigned width, unsigned height)
{
    int x = 0, y = 0, w = 0, h = 0;
    prism::output::DataWindowPixels(GfRange2f(GfVec2f(ndc[0], ndc[1]), GfVec2f(ndc[2], ndc[3])), int(width),
                                    int(height), &x, &y, &w, &h);
    const int x0 = std::clamp(x, 0, int(width)), y0 = std::clamp(y, 0, int(height));
    const int x1 = std::clamp(x + std::max(w, 0), x0, int(width)), y1 = std::clamp(y + std::max(h, 0), y0, int(height));
    if (x0 == 0 && y0 == 0 && x1 == int(width) && y1 == int(height)) return std::nullopt;
    return Window{unsigned(x0), unsigned(y0), unsigned(x1 - x0), unsigned(y1 - y0)};
}

ResolvedRenderSettings ResolveRenderSettings(UsdStageRefPtr const& stage, ResolveRenderSettingsOptions const& options)
{
    if (!stage) throw prism::Error(ErrorCode::InvalidArgument, "ResolveRenderSettings: no stage");
    try {
        return detail::Resolve(stage, options).settings;
    } catch (prism::Error const&) {
        throw;
    } catch (std::runtime_error const& error) {
        // ResolveRenderJob's: a settings path that is not a RenderSettings prim.
        throw prism::Error(ErrorCode::InvalidArgument, error.what());
    }
}

ResolvedRenderSettings ResolveRenderSettings(std::string const& path, ResolveRenderSettingsOptions const& options)
{
    const UsdStageRefPtr stage = OpenStage(path);
    if (!stage) throw prism::Error(ErrorCode::NotFound, "cannot open USD stage: " + path);
    return ResolveRenderSettings(stage, options);
}

void ResolvedRenderSettings::ApplyTo(RendererOptions& options) const
{
    if (!renderingColorSpace.empty()) options.color.renderingColorSpace = renderingColorSpace;
    if (colorConfig) options.color.config = *colorConfig;
    if (colorWorkingSpace) options.color.workingSpace = *colorWorkingSpace;
    if (colorDisplay) options.color.display = *colorDisplay;
    if (colorView) options.color.view = *colorView;
    if (colorOutputSpace) options.color.outputSpace = *colorOutputSpace;
    if (sssFallback) options.materials.sssFallback = *sssFallback;
    if (materialxRepairs) options.materials.materialxRepairs = *materialxRepairs;
    if (compileMode) options.materials.compileMode = *compileMode;
    if (untaggedColors) options.materials.untaggedColors = *untaggedColors;
    if (mediaUnits) options.materials.mediaUnits = *mediaUnits;
    if (cacheEnabled) options.cacheEnabled = *cacheEnabled;
}

void ResolvedRenderSettings::ApplyTo(SceneOptions& options) const
{
    if (subdivisionLevel) options.subdivisionLevel = prism::defaults::ClampSubdivisionLevel(*subdivisionLevel);
    if (subdivisionMaxFaces) options.subdivisionMaxFaces = uint64_t(prism::defaults::ClampFaces(*subdivisionMaxFaces));
    if (subdivisionBudgetFaces)
        options.subdivisionBudgetFaces = uint64_t(prism::defaults::ClampFaces(*subdivisionBudgetFaces));
    if (displacementLevel) options.displacementLevel = prism::defaults::ClampSubdivisionLevel(*displacementLevel);
    if (displacementMaxFaces)
        options.displacementMaxFaces = uint64_t(prism::defaults::ClampFaces(*displacementMaxFaces));
    if (sharedTangents) options.sharedTangents = *sharedTangents;
    if (bvhQuality) options.bvhQuality = *bvhQuality;
    if (metersPerUnit) options.metersPerUnit = double(*metersPerUnit);
    if (defaultCurveWidth) options.defaultCurveWidth = *defaultCurveWidth;
    if (curveAcceleration) options.curveAcceleration = *curveAcceleration;
}

void ResolvedRenderSettings::ApplyTo(RenderSettings& settings) const
{
    if (samples) settings.samples = *samples;
    if (seed) settings.seed = *seed;
    if (sampleClamp) settings.sampleClamp = *sampleClamp;
    if (exposure) settings.exposure = *exposure;
    if (indirectClamp) settings.indirectClamp = *indirectClamp;
    if (directClamp) settings.directClamp = *directClamp;
    if (adaptiveThreshold) settings.adaptiveThreshold = *adaptiveThreshold;
    if (adaptiveMinSamples) settings.adaptiveMinSamples = *adaptiveMinSamples;
    if (timeLimitSeconds) settings.timeLimitSeconds = *timeLimitSeconds;
    if (pixelCenters) settings.pixelSampling = *pixelCenters ? PixelSampling::Center : PixelSampling::Random;
    if (pixelFilter) settings.pixelFilter = *pixelFilter;
    if (maxDepth) settings.maxDepth = *maxDepth;
    if (rouletteDepth) settings.rouletteDepth = *rouletteDepth;
    if (maxVolumeDepth) settings.maxVolumeDepth = *maxVolumeDepth;
    if (environmentMis) settings.environmentMis = *environmentMis;
    if (domeCameraVisibility) settings.domeCameraVisibility = *domeCameraVisibility;
    if (honorDoubleSided) settings.honorDoubleSided = *honorDoubleSided;
    if (textureFiltering) settings.textureFiltering = *textureFiltering;
    if (textureStreaming) settings.textureStreaming = *textureStreaming;
    if (textureSizeLimit) settings.textureSizeLimit = *textureSizeLimit;
    if (gpuTextureBudgetMiB) settings.gpuTextureBudgetMiB = *gpuTextureBudgetMiB;
    if (gpuTexturePrecision) settings.gpuTexturePrecision = *gpuTexturePrecision;
    if (gpuTextureFilter) settings.gpuTextureFilter = *gpuTextureFilter;
    NeeSettings& nee = settings.nee;
    if (neeMinProbability) nee.probabilityMin = *neeMinProbability;
    if (neeFromDepth) nee.fromDepth = *neeFromDepth;
    if (lightSelection) {
        nee.spatialLights = *lightSelection != "power";
        nee.allLights = *lightSelection == "all";
    }
    if (mediumGuiding) nee.mediumGuiding = *mediumGuiding;
    if (emissiveSphereNee) nee.emissiveSphereNee = *emissiveSphereNee;
    if (separateDome) nee.separateDome = *separateDome;
    if (domeFolding) nee.domeFolding = *domeFolding;
    if (mnee) nee.mnee = *mnee;
    if (causticPass) nee.causticPass = *causticPass;
    if (rouletteMode) nee.rouletteMode = *rouletteMode;
    // As the command line: at least 4 groups.
    if (sobolGroups) nee.sobolGroups = std::max(4, *sobolGroups);
}

void ResolvedRenderSettings::ApplyTo(SessionOptions& options) const
{
    if (device) options.device = *device;
    if (cpuWorkerPriority) options.progressive.cpuWorkerPriority = *cpuWorkerPriority;
    if (cpuReservedThreads) options.progressive.cpuReservedThreads = *cpuReservedThreads;
    ApplyTo(options.settings);
    if (denoise) {
        if (*denoise && !options.denoise) options.denoise = DenoiseSettings{};
        if (!*denoise) options.denoise.reset();
        options.denoisedColor = *denoise;
    }
    if (options.denoise) {
        if (denoiseQuality) options.denoise->quality = *denoiseQuality;
        if (denoisePrefilter) options.denoise->prefilter = *denoisePrefilter;
        if (denoiseMemoryBudgetMiB) options.denoise->memoryBudgetMiB = *denoiseMemoryBudgetMiB;
    }
    if (settingsPrim.empty()) return;
    if (view.width > 0 && view.height > 0) {
        options.width = view.width;
        options.height = view.height;
    }
    options.dataWindow = view.dataWindow;
    options.pixelAspectRatio = view.pixelAspectRatio;
    options.conformPolicy = view.conformPolicy;
}

void ResolvedRenderSettings::ApplyTo(BackdropOptions& options) const
{
    if (backdrop && *backdrop != BackdropStyle::None) options.style = *backdrop;
    if (backdropShape) options.shape = *backdropShape;
    if (backdropUpAxis) options.upAxis = *backdropUpAxis;
    if (backdropAzimuth) options.azimuth = *backdropAzimuth;
    if (backdropLightBounce) options.lightBounce = *backdropLightBounce;
}

void ResolvedRenderSettings::ApplyTo(LoadOptions& options) const
{
    if (settingsPrim.empty()) return;
    options.includedPurposes.clear();
    for (auto const& purpose : includedPurposes) options.includedPurposes.emplace_back(purpose);
    options.bindingPurposes.clear();
    for (auto const& purpose : materialBindingPurposes) options.bindingPurposes.emplace_back(purpose);
    if (view.disableMotionBlur) {
        options.shutter = Shutter{};
        options.cameraShutters = false;
    }
}

} // namespace prism::usd
