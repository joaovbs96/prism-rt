// The delegate's render settings: their descriptors (the prism:* settings
// table), Get/SetRenderSetting and the settings authored on the active
// RenderSettings prim (docs/hydra.md).
#include "task_delegate.h"

#include "render_buffer.h"
#include "render_drive.h"
#include "render_pass.h"
#include "scene_bridge.h"
#include "selection_settings.h"
#include "native_tasks.h"
#include "transport_filter.h"
#include "backdrop_scene_index.h"
#include "output/aov.h"
#include "core/load_profile.h"
#include "renderer/render_setting_table.h"
#include "renderer/logger.h"

#include "pxr/imaging/hd/camera.h"
#include "pxr/imaging/hd/instancer.h"
#include "pxr/imaging/hd/instancedBySchema.h"
#include "pxr/imaging/hd/instancerTopologySchema.h"
#include "pxr/imaging/hd/rprim.h"
#include "pxr/imaging/hd/material.h"
#include "pxr/imaging/hd/renderThread.h"
#include "pxr/imaging/hd/resourceRegistry.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/hd/legacyTaskSchema.h"
#include "pxr/imaging/hd/lightSchema.h"
#include "pxr/imaging/hd/renderProductSchema.h"
#include "pxr/imaging/hd/renderSettingsSchema.h"
#include "pxr/imaging/hd/sceneGlobalsSchema.h"
#include "pxr/imaging/hd/utils.h"
#include "pxr/imaging/hd/selectionsSchema.h"
#include "pxr/base/tf/diagnostic.h"
#include "pxr/usd/sdf/assetPath.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cmath>
#include <optional>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <mutex>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>

PXR_NAMESPACE_OPEN_SCOPE
namespace {
TfToken const _samples(prism::settings::key::samples);
TfToken const _maxDepth(prism::settings::key::maxDepth);
TfToken const _rouletteDepth(prism::settings::key::rouletteDepth);
TfToken const _maxVolumeDepth(prism::settings::key::maxVolumeDepth);
TfToken const _seed(prism::settings::key::seed);
TfToken const _sampleClamp(prism::settings::key::sampleClamp);
TfToken const _indirectClamp(prism::settings::key::indirectClamp);
TfToken const _directClamp(prism::settings::key::directClamp);
TfToken const _adaptiveThreshold(prism::settings::key::adaptiveThreshold);
TfToken const _adaptiveMinSamples(prism::settings::key::adaptiveMinSamples);
TfToken const _timeLimitSeconds(prism::settings::key::timeLimitSeconds);
TfToken const _subdivisionLevel(prism::settings::key::subdivisionLevel);
TfToken const _subdivisionMaxFaces(prism::settings::key::subdivisionMaxFaces);
TfToken const _subdivisionBudgetFaces(prism::settings::key::subdivisionBudgetFaces);
TfToken const _displacementLevel(prism::settings::key::displacementLevel);
TfToken const _displacementMaxFaces(prism::settings::key::displacementMaxFaces);
TfToken const _defaultCurveWidth(prism::settings::key::defaultCurveWidth);
TfToken const _curveAcceleration(prism::settings::key::curveAcceleration);
TfToken const _textureSizeLimit(prism::settings::key::textureSizeLimit);
TfToken const _viewportTextureSizeLimit(prism::settings::key::viewportTextureSizeLimit);
TfToken const _gpuTextureBudgetMiB(prism::settings::key::gpuTextureBudgetMiB);
TfToken const _gpuTexturePrecision(prism::settings::key::gpuTexturePrecision);
TfToken const _gpuTextureFilter(prism::settings::key::gpuTextureFilter);
TfToken const _sssFallback(prism::settings::key::sssFallback);
TfToken const _materialxRepairs(prism::settings::key::materialxRepairs);
TfToken const _untaggedColors(prism::settings::key::untaggedColors);
TfToken const _mnee(prism::settings::key::mnee);
TfToken const _causticPass(prism::settings::key::causticPass);
TfToken const _sharedTangents(prism::settings::key::sharedTangents);
TfToken const _bvhQuality(prism::settings::key::bvhQuality);
TfToken const _compileMode(prism::settings::key::compileMode);
TfToken const _cacheEnabled(prism::settings::key::cacheEnabled);
TfToken const _cacheBudgetGB(prism::settings::key::cacheBudgetGB);
TfToken const _shaderCacheBudgetGB(prism::settings::key::shaderCacheBudgetGB);
TfToken const _sessionCacheGB(prism::settings::key::sessionCacheGB);
TfToken const _cacheMaxAgeDays(prism::settings::key::cacheMaxAgeDays);
TfToken const _shaderCacheMaxAgeDays(prism::settings::key::shaderCacheMaxAgeDays);
TfToken const _cacheRecentUseHours(prism::settings::key::cacheRecentUseHours);
TfToken const _cacheMinFreeGB(prism::settings::key::cacheMinFreeGB);
TfToken const _adaptivePreview(prism::settings::key::adaptivePreview);
TfToken const _previewEnabled(prism::settings::key::previewEnabled);
TfToken const _neeProbabilityMin(prism::settings::key::neeMinProbability);
TfToken const _neeFromDepth(prism::settings::key::neeFromDepth);
TfToken const _lightSelection(prism::settings::key::lightSelection);
TfToken const _mediumGuiding(prism::settings::key::mediumGuiding);
TfToken const _emissiveSphereNee(prism::settings::key::emissiveSphereNee);
TfToken const _separateDome(prism::settings::key::separateDome);
TfToken const _domeFolding(prism::settings::key::domeFolding);
TfToken const _rouletteMode(prism::settings::key::rouletteMode);
TfToken const _sobolGroups(prism::settings::key::sobolGroups);
TfToken const _domeCameraVisibility(prism::settings::key::domeCameraVisibility);
TfToken const _sphereBatching(prism::settings::key::sphereBatching);
TfToken const _honorDoubleSided(prism::settings::key::honorDoubleSided);
TfToken const _pixelCenters(prism::settings::key::pixelCenters);
TfToken const _pixelFilter(prism::settings::key::pixelFilter);
TfToken const _motionBlur(prism::settings::key::motionBlur);
TfToken const _backdrop(prism::settings::key::backdrop);
TfToken const _backdropShape(prism::settings::key::backdropShape);
TfToken const _backdropLightBounce(prism::settings::key::backdropLightBounce);
TfToken const _backdropUpAxis(prism::settings::key::backdropUpAxis);
TfToken const _backdropAzimuth(prism::settings::key::backdropAzimuth);
TfToken const _hiddenGeometryBudget(prism::settings::key::hiddenGeometryBudgetMiB);
TfToken const _previewTargetMs(prism::settings::key::previewTargetMs);
TfToken const _previewMaxDimension(prism::settings::key::previewMaxDimension);
TfToken const _refinementDelayMs(prism::settings::key::refinementDelayMs);
TfToken const _previewMode(prism::settings::key::previewMode);
TfToken const _previewMinScale(prism::settings::key::previewMinScale);
TfToken const _previewHoldSamples(prism::settings::key::previewHoldSamples);
TfToken const _previewHoldMs(prism::settings::key::previewHoldMs);
TfToken const _cpuWorkerPriority(prism::settings::key::cpuWorkerPriority);
TfToken const _cpuReservedThreads(prism::settings::key::cpuReservedThreads);
TfToken const _hostThreadPriority(prism::settings::key::hostThreadPriority);
TfToken const _keepPassScratch(prism::settings::key::keepPassScratch);
TfToken const _environmentSampling(prism::settings::key::environmentSampling);
TfToken const _textureFiltering(prism::settings::key::textureFiltering);
TfToken const _textureStreaming(prism::settings::key::textureStreaming);
TfToken const _textureStreamingPrepass(prism::settings::key::textureStreamingPrepass);
TfToken const _mediaUnits(prism::settings::key::mediaUnits);
TfToken const _metersPerUnit(prism::settings::key::metersPerUnit);
TfToken const _device(prism::settings::key::deviceType);
TfToken const _denoise(prism::settings::key::denoiseEnabled);
TfToken const _denoiseInterval(prism::settings::key::denoiseInterval);
TfToken const _denoiseQuality(prism::settings::key::denoiseQuality);
TfToken const _denoisePrefilter(prism::settings::key::denoisePrefilter);
TfToken const _denoiseMemoryBudgetMiB(prism::settings::key::denoiseMemoryBudgetMiB);
TfToken const _gpuPreparationPreview(prism::settings::key::gpuPreparationPreview);
TfToken const _refoldDelay(prism::settings::key::refoldDelay);
TfToken const _gpuPreparationPreviewMaxMiB(prism::settings::key::gpuPreparationPreviewMaxMiB);
TfToken const _backgroundPreparation(prism::settings::key::backgroundPreparation);
TfToken const _resourceRevision(prism::settings::key::resourceRevision);
TfToken const _selectionOutline(prism::settings::key::selectionOutline);
TfToken const _selectionOutlineRadius(prism::settings::key::selectionOutlineRadius);
TfToken const _selectionUseHostSettings(prism::settings::key::selectionUseHostSettings);
TfToken const _nativeTasks(prism::settings::key::nativeTasks);
TfToken const _gpuPresentation(prism::settings::key::gpuPresentation);
TfToken const _usdviewSelection(prism::settings::key::usdviewSelection);
TfToken const _colorConfig(prism::settings::key::colorConfig);
TfToken const _colorWorkingSpace(prism::settings::key::colorWorkingSpace);
TfToken const _colorDisplay(prism::settings::key::colorDisplay);
TfToken const _colorView(prism::settings::key::colorView);
TfToken const _colorOutputSpace(prism::settings::key::colorOutputSpace);
TfToken const _exposure(prism::settings::key::exposure);
TfToken const _renderingColorSpace(prism::settings::key::renderingColorSpace);
// Read-only: the OCIO name of the colour space the colour AOV is in.
TfToken const _colorAovSpace(prism::settings::key::aovColorSpace);
TfToken const _settingDescriptors(prism::settings::key::settingDescriptors);
TfToken const _imageRevision(prism::settings::key::imageRevision);

// A number of any numeric type (authored attributes may be float, double or
// int64), as the CLI reads the RenderSettings prim. A value the type cannot
// hold (out of range, NaN for an integer) casts to an empty value and keeps
// the fallback.
template<class T>
T _Number(VtValue const &v, T fallback)
{
    if (v.IsHolding<T>()) return v.UncheckedGet<T>();
    const VtValue cast = VtValue::Cast<T>(v);
    return cast.IsHolding<T>() ? cast.UncheckedGet<T>() : fallback;
}

// A setting of type T: booleans and strings exactly, numbers of any numeric
// type (_Number).
template<class T>
T _Get(VtValue const &v, T fallback)
{
    if constexpr (std::is_arithmetic_v<T> && !std::is_same_v<T, bool>) return _Number(v, fallback);
    else return v.IsHolding<T>() ? v.UncheckedGet<T>() : fallback;
}

// prism:preview:holdMs's value for "unset" (_DefaultSetting): the host's or
// a prim's numbers are clamped to 0-2000 and never mean it.
constexpr int kUnsetHoldMs = std::numeric_limits<int>::min() + 1;

// prism:hydra:keepPassScratch's default: PRISM_KEEP_PASS_SCRATCH, else on in
// an interactive host and off in a batch one.
bool _KeepPassScratchDefault(bool interactive)
{
    const int environment = prism::defaults::FromEnvironment().keepPassScratch;
    return environment >= 0 ? environment != 0 : interactive;
}

// Whether `key` is one of the cache policy's settings (cache::kPolicySettings).
bool _IsCachePolicySetting(std::string_view key)
{
    for (auto const *setting : prism::cache::kPolicySettings)
        if (key == setting->hydra) return true;
    return false;
}

// A cache size in GiB: a finite number of at least 0; anything else warns and
// keeps the current value.
double _CacheSize(VtValue const &v, double fallback, TfToken const &key)
{
    const double size = _Number(v, std::numeric_limits<double>::quiet_NaN());
    if (std::isfinite(size) && size >= 0.0) return std::min(size, 1048576.0);
    TF_WARN("PrismRT: %s takes a number of at least 0; retaining the previous value", key.GetText());
    return fallback;
}

// A count of days or hours: a whole number of at least `minimum` (-1: the
// default, 0: none); anything else warns and keeps the current value.
int _CacheCount(VtValue const &v, int fallback, TfToken const &key)
{
    const double count = _Number(v, std::numeric_limits<double>::quiet_NaN());
    if (std::isfinite(count) && count >= -1.0 && count == std::floor(count))
        return int(std::min(count, 36500.0));
    TF_WARN("PrismRT: %s takes a whole number of at least -1 (-1: the default, 0: none); retaining the previous "
            "value", key.GetText());
    return fallback;
}

// A value `key` cannot take (a curve width that is not positive, reserved
// threads outside the range); warned once per value.
bool _IsBadValue(TfToken const &key, VtValue const &value)
{
    const double number = _Number(value, std::numeric_limits<double>::quiet_NaN());
    char const *takes = nullptr;
    if (key == _defaultCurveWidth && !prism::defaults::ValidCurveWidth(number))
        takes = "a width above 0; retaining the previous width";
    else if (key == _cpuReservedThreads && !(number >= 0.0 && number <= prism::defaults::kMaxCpuReservedThreads))
        takes = "a count of 0 to 1024; retaining the previous count";
    if (!takes) return false;
    static std::mutex warnedMutex;
    static std::set<std::string> warned;
    std::lock_guard<std::mutex> lock(warnedMutex);
    if (warned.insert(key.GetString() + TfStringify(value)).second)
        TF_WARN("PrismRT: %s takes %s", key.GetText(), takes);
    return true;
}

// prism:preview:mode: the text filtered or pathTraced; anything else is not a
// mode.
using PreviewMode = prism::hydra::RenderSettings::PreviewMode;

std::optional<PreviewMode> _PreviewModeFrom(VtValue const &v)
{
    std::string text;
    if (v.IsHolding<std::string>()) text = v.UncheckedGet<std::string>();
    else if (v.IsHolding<TfToken>()) text = v.UncheckedGet<TfToken>().GetString();
    else return std::nullopt;
    if (text == "filtered") return PreviewMode::Filtered;
    if (text == "pathTraced") return PreviewMode::PathTraced;
    return std::nullopt;
}

char const *_PreviewModeName(PreviewMode mode)
{
    return mode == PreviewMode::Filtered ? "filtered" : "pathTraced";
}

// prism:paths:mnee: a bool (true is on) or the text off, auto or on.
prism::MneeMode _MneeFrom(VtValue const &v, prism::MneeMode fallback)
{
    if (v.IsHolding<bool>()) return v.UncheckedGet<bool>() ? prism::MneeMode::On : prism::MneeMode::Off;
    std::string text;
    if (v.IsHolding<std::string>()) text = v.UncheckedGet<std::string>();
    else if (v.IsHolding<TfToken>()) text = v.UncheckedGet<TfToken>().GetString();
    else return fallback;
    prism::MneeMode mode;
    return prism::ParseMneeMode(text, &mode) ? mode : fallback;
}

// prism:paths:causticPass: a bool (true is on) or the text off, auto or on.
prism::CausticPassMode _CausticPassFrom(VtValue const &v, prism::CausticPassMode fallback)
{
    if (v.IsHolding<bool>()) return v.UncheckedGet<bool>() ? prism::CausticPassMode::On : prism::CausticPassMode::Off;
    std::string text;
    if (v.IsHolding<std::string>()) text = v.UncheckedGet<std::string>();
    else if (v.IsHolding<TfToken>()) text = v.UncheckedGet<TfToken>().GetString();
    else return fallback;
    prism::CausticPassMode mode;
    return prism::ParseCausticPassMode(text, &mode) ? mode : fallback;
}

// prism:geometry:sharedTangents: a bool (true is on) or the text off, auto or on.
prism::SharedTangents _SharedTangentsFrom(VtValue const &v, prism::SharedTangents fallback)
{
    if (v.IsHolding<bool>()) return v.UncheckedGet<bool>() ? prism::SharedTangents::On : prism::SharedTangents::Off;
    std::string text;
    if (v.IsHolding<std::string>()) text = v.UncheckedGet<std::string>();
    else if (v.IsHolding<TfToken>()) text = v.UncheckedGet<TfToken>().GetString();
    else return fallback;
    prism::SharedTangents mode;
    return prism::ParseSharedTangents(text, &mode) ? mode : fallback;
}

// prism:materials:mediaUnits: the text scene or auto.
prism::materials::MediaUnits _MediaUnitsFrom(VtValue const &v, prism::materials::MediaUnits fallback)
{
    std::string text;
    if (v.IsHolding<std::string>()) text = v.UncheckedGet<std::string>();
    else if (v.IsHolding<TfToken>()) text = v.UncheckedGet<TfToken>().GetString();
    else return fallback;
    prism::materials::MediaUnits units = fallback;
    if (!prism::materials::ParseMediaUnits(text, &units))
        TF_WARN("PrismRT: %s takes scene or auto, not '%s'", prism::settings::key::mediaUnits, text.c_str());
    return units;
}

// prism:materials:untaggedColors: the text lin_rec709 or working.
prism::color::UntaggedColorPolicy _UntaggedColorsFrom(VtValue const &v, prism::color::UntaggedColorPolicy fallback)
{
    std::string text;
    if (v.IsHolding<std::string>()) text = v.UncheckedGet<std::string>();
    else if (v.IsHolding<TfToken>()) text = v.UncheckedGet<TfToken>().GetString();
    else return fallback;
    prism::color::UntaggedColorPolicy policy = fallback;
    if (!prism::color::ParseUntaggedColorPolicy(text, &policy))
        TF_WARN("PrismRT: %s takes lin_rec709 or working, not '%s'", prism::settings::key::untaggedColors,
                text.c_str());
    return policy;
}

std::string _JsonString(std::string_view text)
{
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') out += '\\', out += c;
        else if (static_cast<unsigned char>(c) < 0x20) {
            char escaped[8];
            std::snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned char>(c));
            out += escaped;
        } else out += c;
    }
    return out + "\"";
}

// A descriptor's default as JSON, and its type: bool, int, float or string.
std::string _JsonValue(VtValue const &value, std::string *type)
{
    if (value.IsHolding<bool>()) {
        *type = "bool";
        return value.UncheckedGet<bool>() ? "true" : "false";
    }
    if (value.IsHolding<int>()) {
        *type = "int";
        return std::to_string(value.UncheckedGet<int>());
    }
    if (value.IsHolding<float>()) {
        *type = "float";
        const float f = value.UncheckedGet<float>();
        if (!std::isfinite(f)) return "null";
        char text[32];
        const auto end = std::to_chars(text, text + sizeof(text), f).ptr;
        return std::string(text, end);
    }
    *type = "string";
    return _JsonString(value.IsHolding<std::string>() ? value.UncheckedGet<std::string>() : std::string());
}

// A range bound as JSON in the type of its setting (a whole number for int).
std::string _JsonBound(double bound, std::string const &type)
{
    char text[32];
    if (type == "int") {
        const auto end = std::to_chars(text, text + sizeof(text), static_cast<long long>(bound)).ptr;
        return std::string(text, end);
    }
    const auto end = std::to_chars(text, text + sizeof(text), static_cast<float>(bound)).ptr;
    return std::string(text, end);
}

// The optional range keys of a numeric descriptor, each only when it has the
// bound: ', "min": ..., "max": ..., "softMin": ..., "softMax": ..., "step": ...'.
std::string _JsonRange(prism::settings::Range const *range, std::string const &type)
{
    if (!range || (type != "int" && type != "float")) return {};
    std::string json;
    const auto add = [&](const char *name, double bound) {
        if (!std::isnan(bound)) json += std::string(", \"") + name + "\": " + _JsonBound(bound, type);
    };
    add("min", range->min);
    add("max", range->max);
    add("softMin", range->softMin);
    add("softMax", range->softMax);
    add("step", range->step);
    return json;
}
}

// Every setting of the table, in its order: what hosts listing all settings
// (the usdview extension's settings window), the resets and the contract read.
HdRenderSettingDescriptorList PrismTaskDelegate::AllRenderSettingDescriptors() const
{
    // Defaults shared with the CLI (render_defaults.h); those with an
    // environment variable take its value. The keys, labels and order come
    // from the settings table (render_setting_table.h).
    const prism::hydra::RenderSettings d;
    const std::map<TfToken, VtValue> defaults = {
        {_samples, VtValue(d.samples)},
        {_seed, VtValue(d.seed)},
        {_indirectClamp, VtValue(d.indirectClamp)},
        {_directClamp, VtValue(d.directClamp)},
        {_sampleClamp, VtValue(d.sampleClamp)},
        {_adaptiveThreshold, VtValue(d.adaptiveThreshold)},
        {_adaptiveMinSamples, VtValue(d.adaptiveMinSamples)},
        // float: usdview's settings panel has no editor for double.
        {_timeLimitSeconds, VtValue(float(d.timeLimitSeconds))},
        {_pixelCenters, VtValue(d.pixelCenters)},
        {_pixelFilter, VtValue(std::string(prism::defaults::PixelFilterName(d.pixelFilter)))},
        {_sobolGroups, VtValue(4)},
        {_maxDepth, VtValue(d.maxDepth)},
        {_rouletteDepth, VtValue(d.rouletteDepth)},
        {_maxVolumeDepth, VtValue(d.maxVolumeDepth)},
        {_neeProbabilityMin, VtValue(0.0f)},
        {_neeFromDepth, VtValue(2)},
        {_lightSelection, VtValue(std::string("all"))},
        {_environmentSampling, VtValue(std::string("mis"))},
        {_mediumGuiding, VtValue(true)},
        {_emissiveSphereNee, VtValue(d.emissiveSphereNee)},
        {_separateDome, VtValue(d.separateDome)},
        {_domeFolding, VtValue(false)},
        {_mnee, VtValue(std::string(prism::MneeModeName(d.mnee)))},
        {_causticPass, VtValue(std::string(prism::CausticPassModeName(d.causticPass)))},
        {_rouletteMode, VtValue(std::string("clamped"))},
        {_domeCameraVisibility, VtValue(true)},
        {_subdivisionLevel, VtValue(d.subdivisionLevel)},
        {_subdivisionMaxFaces, VtValue(d.subdivisionMaxFaces)},
        {_subdivisionBudgetFaces, VtValue(d.subdivisionBudgetFaces)},
        {_displacementLevel, VtValue(d.displacementLevel)},
        {_displacementMaxFaces, VtValue(d.displacementMaxFaces)},
        {_defaultCurveWidth, VtValue(float(d.defaultCurveWidth))},
        {_curveAcceleration, VtValue(std::string(prism::CurveAccelerationName(d.curveAcceleration)))},
        {_sharedTangents, VtValue(std::string(prism::SharedTangentsName(d.sharedTangents)))},
        {_bvhQuality, VtValue(std::string(prism::BvhQualityName(d.bvhQuality)))},
        {_honorDoubleSided, VtValue(d.honorDoubleSided)},
        {_sphereBatching, VtValue(false)},
        {_hiddenGeometryBudget, VtValue(0)},
        {_motionBlur, VtValue(d.motionBlur)},
        {_backdrop, VtValue(std::string(prism::BackdropStyleName(d.backdrop)))},
        {_backdropShape, VtValue(std::string(prism::BackdropShapeName(d.backdropShape)))},
        {_backdropLightBounce, VtValue(std::string(prism::BackdropLightBounceName(d.backdropLightBounce)))},
        {_backdropUpAxis, VtValue(std::string(prism::UpAxisName(d.backdropUpAxis)))},
        // float: usdview's settings panel has no editor for double.
        {_backdropAzimuth, VtValue(float(d.backdropAzimuth))},
        {_textureFiltering, VtValue(std::string("filtered"))},
        {_sssFallback, VtValue(d.sssFallback)},
        {_materialxRepairs, VtValue(d.materialxRepairs)},
        {_untaggedColors, VtValue(std::string(prism::color::UntaggedColorPolicyName(d.untaggedColors)))},
        {_compileMode, VtValue(std::string(prism::defaults::CompileModeName(d.compileMode)))},
        {_refoldDelay, VtValue(d.materialRefoldDelay)},
        {_textureSizeLimit, VtValue(d.textureSizeLimit)},
        {_viewportTextureSizeLimit, VtValue(d.viewportTextureSizeLimit)},
        {_gpuTextureBudgetMiB, VtValue(d.gpuTextureBudgetMiB)},
        {_gpuTexturePrecision, VtValue(d.gpuTexturePrecision)},
        {_gpuTextureFilter, VtValue(std::string(prism::defaults::GpuTextureFilterName(d.gpuTextureFilter)))},
        {_textureStreaming, VtValue(d.textureStreaming)},
        {_textureStreamingPrepass, VtValue(false)},
        {_mediaUnits, VtValue(std::string(prism::materials::MediaUnitsName(d.mediaUnits)))},
        {_metersPerUnit, VtValue(d.metersPerUnit)},
        {_device, VtValue(std::string(prism::device::ToString(d.device)))},
        {_cacheEnabled, VtValue(d.cacheEnabled)},
        // The cache policy: 0 (sizes) and -1 (ages, grace) are the built-in
        // defaults (volume-scaled for the budgets and the floor); floats, as
        // usdview's settings panel has no editor for double.
        {_cacheBudgetGB, VtValue(float(d.cachePolicy.diskCacheGiB))},
        {_shaderCacheBudgetGB, VtValue(float(d.cachePolicy.shaderCacheGiB))},
        {_sessionCacheGB, VtValue(float(d.cachePolicy.sessionCacheGiB))},
        {_cacheMaxAgeDays, VtValue(d.cachePolicy.cacheMaxAgeDays)},
        {_shaderCacheMaxAgeDays, VtValue(d.cachePolicy.shaderCacheMaxAgeDays)},
        {_cacheRecentUseHours, VtValue(d.cachePolicy.cacheRecentUseHours)},
        {_cacheMinFreeGB, VtValue(float(d.cachePolicy.cacheMinFreeGiB))},
        {_backgroundPreparation, VtValue(std::string("publish"))},
        {_gpuPreparationPreview, VtValue(true)},
        {_gpuPreparationPreviewMaxMiB, VtValue(8192)},
        {_cpuWorkerPriority, VtValue(std::string(prism::CpuWorkerPriorityName(d.cpuWorkerPriority)))},
        {_cpuReservedThreads, VtValue(d.cpuReservedThreads)},
        {_denoise, VtValue(d.denoise)},
        {_denoiseInterval, VtValue(d.denoiseInterval)},
        {_denoiseQuality, VtValue(std::string(prism::device::ToString(d.denoiseSettings.quality)))},
        {_denoisePrefilter, VtValue(d.denoiseSettings.prefilter)},
        {_denoiseMemoryBudgetMiB, VtValue(d.denoiseSettings.memoryBudgetMiB)},
        {_previewEnabled, VtValue(true)},
        {_adaptivePreview, VtValue(true)},
        {_previewTargetMs, VtValue(33)},
        {_previewMaxDimension, VtValue(0)},
        {_refinementDelayMs, VtValue(d.refinementDelayMs)},
        {_previewMode, VtValue(std::string(_PreviewModeName(d.previewMode)))},
        {_previewMinScale, VtValue(d.previewMinScale)},
        {_previewHoldSamples, VtValue(d.previewHoldSamples)},
        // Unset (-1) reads as 0 (holdSamples alone then holds half a second).
        {_previewHoldMs, VtValue(std::max(0, d.previewHoldMs))},
        {_selectionOutline, VtValue(true)},
        {_selectionOutlineRadius, VtValue(2)},
        {_selectionUseHostSettings, VtValue(false)},
        {_nativeTasks, VtValue(prism::hydra::NativeTasksDefault())},
        {_gpuPresentation, VtValue(prism::hydra::CardPresentation::Default())},
        {_hostThreadPriority, VtValue(std::string(prism::hydra::HostThreadPriorityName(d.hostThreadPriority)))},
        {_keepPassScratch, VtValue(d.keepPassScratch)},
        {_colorConfig, VtValue(std::string())},
        {_colorWorkingSpace, VtValue(std::string())},
        {_colorDisplay, VtValue(std::string())},
        {_colorView, VtValue(std::string())},
        {_colorOutputSpace, VtValue(std::string())},
        {_exposure, VtValue(d.exposure)},
        {_renderingColorSpace, VtValue(std::string())},
        {_resourceRevision, VtValue(0)}};
    HdRenderSettingDescriptorList list;
    list.reserve(prism::settings::kTableSize);
    for (prism::settings::Entry const &entry : prism::settings::kTable) {
        const TfToken key(entry.key);
        const auto found = defaults.find(key);
        if (found == defaults.end()) {
            TF_CODING_ERROR("PrismRT: render setting %s has no default", entry.key);
            continue;
        }
        list.push_back({prism::settings::Label(entry), key, found->second});
    }
    return list;
}

// The descriptors hosts build their settings UI from: every setting by
// default; PRISM_HYDRA_SETTINGS=basic lists only the everyday ones
// (List::everyday), for hosts such as usdview whose settings dialog has no
// scroll bar. The other settings keep working through SetRenderSetting,
// RenderSettings prims and AllRenderSettingDescriptors either way.
HdRenderSettingDescriptorList PrismTaskDelegate::GetRenderSettingDescriptors() const
{
    const char *selection = std::getenv("PRISM_HYDRA_SETTINGS");
    bool basic = false;
    if (selection && *selection) {
        std::string value(selection);
        std::transform(value.begin(), value.end(), value.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (value == "basic") {
            basic = true;
        } else if (value != "all") {
            static std::once_flag warned;
            std::call_once(warned, [&] {
                TF_WARN("PrismRT: PRISM_HYDRA_SETTINGS=%s is not 'all' or 'basic'; listing every setting", selection);
            });
        }
    }
    if (!basic) return AllRenderSettingDescriptors();
    HdRenderSettingDescriptorList list;
    for (HdRenderSettingDescriptor &descriptor : AllRenderSettingDescriptors()) {
        const prism::settings::Entry *entry = prism::settings::Find(descriptor.key.GetString());
        if (entry && entry->list == prism::settings::List::everyday) list.push_back(std::move(descriptor));
    }
    return list;
}

std::string PrismTaskDelegate::SettingDescriptorsJson() const
{
    std::string json = "[";
    bool first = true;
    for (HdRenderSettingDescriptor const &descriptor : AllRenderSettingDescriptors()) {
        const prism::settings::Entry *entry = prism::settings::Find(descriptor.key.GetString());
        if (!entry) continue;
        std::string type;
        const std::string value = _JsonValue(descriptor.defaultValue, &type);
        json += first ? "\n" : ",\n";
        first = false;
        json += "{\"key\": " + _JsonString(entry->key) + ", \"group\": " +
                _JsonString(prism::settings::kGroups[entry->group].title) + ", \"label\": " +
                _JsonString(entry->label) + ", \"type\": " + _JsonString(type) + ", \"default\": " + value +
                ", \"everyday\": " + (entry->list == prism::settings::List::everyday ? "true" : "false") +
                ", \"choices\": [";
        if (entry->choices) {
            std::string_view rest(entry->choices);
            bool firstChoice = true;
            while (!rest.empty()) {
                const size_t comma = rest.find(',');
                json += (firstChoice ? "" : ", ") + _JsonString(rest.substr(0, comma));
                firstChoice = false;
                rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);
            }
        }
        json += "]" + _JsonRange(prism::settings::FindRange(entry->key), type) + "}";
    }
    return json + "\n]";
}

VtValue PrismTaskDelegate::GetRenderSetting(TfToken const &key) const
{
    // Hosts poll it: no bridge lock and no copy of the settings.
    if (key == _imageRevision) return VtValue(static_cast<int64_t>(_drive->ImageRevision()));
    prism::hydra::RenderSettings s = _CurrentSettings();
    if (key == _samples) return VtValue(s.samples);
    if (key == _maxDepth) return VtValue(s.maxDepth);
    if (key == _rouletteDepth) return VtValue(s.rouletteDepth);
    if (key == _maxVolumeDepth) return VtValue(s.maxVolumeDepth);
    if (key == _seed) return VtValue(s.seed);
    if (key == _sampleClamp) return VtValue(s.sampleClamp);
    if (key == _indirectClamp) return VtValue(s.indirectClamp);
    if (key == _directClamp) return VtValue(s.directClamp);
    if (key == _adaptiveThreshold) return VtValue(s.adaptiveThreshold);
    if (key == _adaptiveMinSamples) return VtValue(s.adaptiveMinSamples);
    if (key == _timeLimitSeconds) return VtValue(float(s.timeLimitSeconds));
    if (key == _subdivisionLevel) return VtValue(s.subdivisionLevel);
    if (key == _subdivisionMaxFaces) return VtValue(s.subdivisionMaxFaces);
    if (key == _subdivisionBudgetFaces) return VtValue(s.subdivisionBudgetFaces);
    if (key == _displacementLevel) return VtValue(s.displacementLevel);
    if (key == _displacementMaxFaces) return VtValue(s.displacementMaxFaces);
    if (key == _defaultCurveWidth) return VtValue(float(s.defaultCurveWidth));
    if (key == _curveAcceleration) return VtValue(std::string(prism::CurveAccelerationName(s.curveAcceleration)));
    if (key == _textureSizeLimit) return VtValue(s.textureSizeLimit);
    if (key == _viewportTextureSizeLimit) return VtValue(s.viewportTextureSizeLimit);
    if (key == _gpuTextureBudgetMiB) return VtValue(s.gpuTextureBudgetMiB);
    if (key == _gpuTexturePrecision) return VtValue(s.gpuTexturePrecision);
    if (key == _gpuTextureFilter) return VtValue(std::string(prism::defaults::GpuTextureFilterName(s.gpuTextureFilter)));
    if (key == _sssFallback) return VtValue(s.sssFallback);
    if (key == _materialxRepairs) return VtValue(s.materialxRepairs);
    if (key == _untaggedColors) return VtValue(std::string(prism::color::UntaggedColorPolicyName(s.untaggedColors)));
    if (key == _compileMode) return VtValue(std::string(prism::defaults::CompileModeName(s.compileMode)));
    if (key == _sharedTangents) return VtValue(std::string(prism::SharedTangentsName(s.sharedTangents)));
    if (key == _bvhQuality) return VtValue(std::string(prism::BvhQualityName(s.bvhQuality)));
    if (key == _mediumGuiding) return VtValue(s.mediumGuiding);
    if (key == _emissiveSphereNee) return VtValue(s.emissiveSphereNee);
    if (key == _separateDome) return VtValue(s.separateDome);
    if (key == _domeFolding) return VtValue(s.domeFolding);
    if (key == _mnee) return VtValue(std::string(prism::MneeModeName(s.mnee)));
    if (key == _causticPass) return VtValue(std::string(prism::CausticPassModeName(s.causticPass)));
    if (key == _rouletteMode) return VtValue(std::string(s.rouletteMode == 1 ? "unclamped" : "clamped"));
    if (key == _sobolGroups) return VtValue(s.sobolGroups);
    if (key == _cacheEnabled) return VtValue(s.cacheEnabled);
    if (key == _cacheBudgetGB) return VtValue(float(s.cachePolicy.diskCacheGiB));
    if (key == _shaderCacheBudgetGB) return VtValue(float(s.cachePolicy.shaderCacheGiB));
    if (key == _sessionCacheGB) return VtValue(float(s.cachePolicy.sessionCacheGiB));
    if (key == _cacheMaxAgeDays) return VtValue(s.cachePolicy.cacheMaxAgeDays);
    if (key == _shaderCacheMaxAgeDays) return VtValue(s.cachePolicy.shaderCacheMaxAgeDays);
    if (key == _cacheRecentUseHours) return VtValue(s.cachePolicy.cacheRecentUseHours);
    if (key == _cacheMinFreeGB) return VtValue(float(s.cachePolicy.cacheMinFreeGiB));
    if (key == _adaptivePreview) return VtValue(s.adaptivePreview);
    if (key == _previewEnabled) return VtValue(s.previewEnabled);
    if (key == HdRenderSettingsTokens->enableInteractive) return VtValue(s.enableInteractive);
    if (key == _neeProbabilityMin) return VtValue(s.neeProbabilityMin);
    if (key == _neeFromDepth) return VtValue(s.neeFromDepth);
    if (key == _lightSelection)
        return VtValue(std::string(s.allLights ? "all" : (s.spatialLights ? "spatial" : "power")));
    if (key == _domeCameraVisibility) return VtValue(s.domeLightCameraVisibility);
    if (key == _sphereBatching) return VtValue(s.sphereBatching);
    if (key == _honorDoubleSided) return VtValue(s.honorDoubleSided);
    if (key == _pixelCenters) return VtValue(s.pixelCenters);
    if (key == _pixelFilter) return VtValue(std::string(prism::defaults::PixelFilterName(s.pixelFilter)));
    if (key == _motionBlur) return VtValue(s.motionBlur);
    if (key == _backdrop) return VtValue(std::string(prism::BackdropStyleName(s.backdrop)));
    if (key == _backdropShape) return VtValue(std::string(prism::BackdropShapeName(s.backdropShape)));
    if (key == _backdropLightBounce)
        return VtValue(std::string(prism::BackdropLightBounceName(s.backdropLightBounce)));
    if (key == _backdropUpAxis) return VtValue(std::string(prism::UpAxisName(s.backdropUpAxis)));
    if (key == _backdropAzimuth) return VtValue(float(s.backdropAzimuth));
    if (key == _hiddenGeometryBudget) return VtValue(s.hiddenGeometryBudgetMiB);
    if (key == _previewTargetMs) return VtValue(s.previewTargetMs);
    if (key == _previewMaxDimension) return VtValue(s.previewMaxDimension);
    if (key == _refinementDelayMs) return VtValue(s.refinementDelayMs);
    if (key == _previewMode) return VtValue(std::string(_PreviewModeName(s.previewMode)));
    if (key == _previewMinScale) return VtValue(s.previewMinScale);
    if (key == _previewHoldSamples) return VtValue(s.previewHoldSamples);
    if (key == _previewHoldMs) return VtValue(std::max(0, s.previewHoldMs));
    if (key == _cpuWorkerPriority) return VtValue(std::string(prism::CpuWorkerPriorityName(s.cpuWorkerPriority)));
    if (key == _cpuReservedThreads) return VtValue(s.cpuReservedThreads);
    if (key == _hostThreadPriority)
        return VtValue(std::string(prism::hydra::HostThreadPriorityName(s.hostThreadPriority)));
    if (key == _keepPassScratch) return VtValue(s.keepPassScratch);
    if (key == _environmentSampling) return VtValue(std::string(
        s.environmentSampling == prism::hydra::RenderSettings::EnvironmentSampling::Mis
            ? "mis" : "bsdf"));
    if (key == _textureFiltering) return VtValue(std::string(
        s.textureFiltering == prism::TextureFiltering::Filtered
            ? "filtered" : "bilinear"));
    if (key == _textureStreaming) return VtValue(s.textureStreaming);
    if (key == _textureStreamingPrepass) return VtValue(s.textureStreamingPrepass);
    if (key == _mediaUnits) return VtValue(std::string(prism::materials::MediaUnitsName(s.mediaUnits)));
    if (key == _metersPerUnit) return VtValue(s.metersPerUnit);
    if (key == _gpuPreparationPreview) return VtValue(s.gpuPreparationPreview);
    if (key == _backgroundPreparation)
        return VtValue(std::string(s.backgroundPreparation == prism::hydra::RenderSettings::BackgroundPreparation::Off
            ? "off" : s.backgroundPreparation == prism::hydra::RenderSettings::BackgroundPreparation::Full
            ? "full" : "publish"));
    if (key == _refoldDelay) return VtValue(s.materialRefoldDelay);
    if (key == _gpuPreparationPreviewMaxMiB) return VtValue(s.gpuPreparationPreviewMaxMiB);
    if (key == _resourceRevision) return VtValue(s.resourceRevision);
    if (key == _device) return VtValue(std::string(prism::device::ToString(s.device)));
    if (key == _denoise) return VtValue(s.denoise);
    if (key == _denoiseInterval) return VtValue(s.denoiseInterval);
    if (key == _denoiseQuality)
        return VtValue(std::string(prism::device::ToString(s.denoiseSettings.quality)));
    if (key == _denoisePrefilter) return VtValue(s.denoiseSettings.prefilter);
    if (key == _denoiseMemoryBudgetMiB) return VtValue(s.denoiseSettings.memoryBudgetMiB);
    if (key == _colorConfig) return VtValue(s.color.config);
    if (key == _colorWorkingSpace) return VtValue(s.color.workingSpace);
    if (key == _colorDisplay) return VtValue(s.color.display);
    if (key == _colorView) return VtValue(s.color.view);
    if (key == _colorOutputSpace) return VtValue(s.outputSpace);
    if (key == _exposure) return VtValue(s.exposure);
    if (key == _renderingColorSpace)
        return VtValue(s.renderingColorSpaceSetting);
    if (key == _settingDescriptors) return VtValue(SettingDescriptorsJson());
    if (key == _colorAovSpace)
        return VtValue(_bridge ? _bridge->GetOutputColorSpace() : std::string());
    if (key == _selectionOutline)
        return VtValue(_selectionSettings->enableOutline.load());
    if (key == _selectionOutlineRadius)
        return VtValue(_selectionSettings->outlineRadius.load());
    if (key == _selectionUseHostSettings)
        return VtValue(!_selectionSettings->overrideTaskSettings.load());
    if (key == _nativeTasks) return VtValue(_taskContext->nativeTasks.load());
    if (key == _gpuPresentation) return VtValue(_taskContext->cardPresentation->Enabled());
    if (key == _usdviewSelection) {
        std::lock_guard<std::mutex> lock(_selectionSettings->usdviewMutex);
        if (!_selectionSettings->usdviewSelectionActive) return {};
        return VtValue(_selectionSettings->usdviewSelectionPayload);
    }
    return {};
}

void PrismTaskDelegate::SetRenderSetting(TfToken const &key, VtValue const &value)
{
    // Read only. It changes by itself, which is no change of a setting.
    if (key == _imageRevision) return;
    // A host's value is explicit: it stays over the active render settings
    // prim, whether the prim changes later or another prim becomes active.
    // An empty value is the one reset Hydra can express: the setting then
    // follows the prim again (else its default). The host's setting that
    // equals the default is still explicit when it differs from the current
    // value, as nothing marks a reset. GetRenderSettingsVersion moves with
    // every change of a setting's value.
    const VtValue before = GetRenderSetting(key);
    const auto noteChange = [&] { if (GetRenderSetting(key) != before) ++_settingsVersion; };
    const std::string name = key.GetString();
    // Hydra's interactive switch is not a prism: setting (no prim authors
    // it): an empty value restores its default.
    if (key == HdRenderSettingsTokens->enableInteractive && value.IsEmpty()) {
        _SetSetting(key, VtValue(true));
        noteChange();
        return;
    }
    if (value.IsEmpty()) {
        if (_hostSettings.erase(name)) {
            const auto authored = _authoredSettings.find(name);
            if (authored != _authoredSettings.end() && !_IsBadValue(key, authored->second))
                _SetSetting(key, authored->second);
            else if (const VtValue fallback = _DefaultSetting(key); !fallback.IsEmpty())
                _SetSetting(key, fallback);
        }
        noteChange();
        return;
    }
    // Only keys a prim can author are tracked (not the selection state). A
    // value equal to the current one changes nothing: usdview's "More
    // renderer settings" Apply sends every widget, pre-filled with the
    // current values.
    // prism:denoise:enabled and prism:preview:mode from the host are explicit
    // even at their current values: they must then stay when
    // enableInteractive changes their defaults. A preview mode that is not
    // one is ignored and stays implicit.
    if (key == _previewMode && !_PreviewModeFrom(value)) {
        TF_WARN("PrismRT: prism:preview:mode takes filtered or pathTraced; retaining the previous value");
        return;
    }
    if (_IsBadValue(key, value)) return;  // nor is it an explicit value
    if (name.rfind("prism:", 0) == 0 && name.rfind("prism:selection:", 0) != 0 &&
        !_hostSettings.count(name) &&
        (GetRenderSetting(key) != value || key == _denoise || key == _previewMode))
        _hostSettings.insert(name);
    _SetSetting(key, value);
    noteChange();
}

void PrismTaskDelegate::_SetSetting(TfToken const &key, VtValue const &value)
{
    if (key == _usdviewSelection) {
        if (!value.IsHolding<VtStringArray>()) return;
        const auto payload = value.UncheckedGet<VtStringArray>();
        std::map<SdfPath, std::set<int>> parsed;
        for (const std::string &record : payload) {
            const size_t tab = record.find('\t');
            if (tab == std::string::npos) continue;
            const SdfPath path(record.substr(0, tab));
            if (!path.IsAbsolutePath() || path == SdfPath::AbsoluteRootPath())
                continue;
            std::set<int> indices;
            size_t begin = tab + 1;
            while (begin <= record.size()) {
                const size_t end = record.find(',', begin);
                const std::string text = record.substr(
                    begin, end == std::string::npos ? end : end - begin);
                try {
                    size_t consumed = 0;
                    const int index = std::stoi(text, &consumed);
                    if (consumed == text.size() && index >= -1)
                        indices.insert(index);
                } catch (...) {
                }
                if (end == std::string::npos) break;
                begin = end + 1;
            }
            if (!indices.empty())
                parsed[path].insert(indices.begin(), indices.end());
        }
        {
            std::lock_guard<std::mutex> lock(_selectionSettings->usdviewMutex);
            _selectionSettings->usdviewSelectionActive = true;
            _selectionSettings->usdviewSelection = std::move(parsed);
            _selectionSettings->usdviewSelectionPayload = payload;
        }
        _selectionSettings->revision.fetch_add(1);
        return;
    }
    if (key == _selectionOutline || key == _selectionOutlineRadius ||
        key == _selectionUseHostSettings) {
        if (key == _selectionOutline && value.IsHolding<bool>())
            _selectionSettings->enableOutline.store(value.UncheckedGet<bool>());
        else if (key == _selectionOutlineRadius && value.IsHolding<int>())
            _selectionSettings->outlineRadius.store(
                std::clamp(value.UncheckedGet<int>(), 0, 16));
        else if (key == _selectionUseHostSettings && value.IsHolding<bool>())
            _selectionSettings->overrideTaskSettings.store(
                !value.UncheckedGet<bool>());
        else return;
        _selectionSettings->revision.fetch_add(1);
        return;
    }
    // The task switch (native_tasks.cpp) reads it at every Prepare: no restart.
    if (key == _nativeTasks) {
        if (value.IsHolding<bool>()) _taskContext->nativeTasks.store(value.UncheckedGet<bool>());
        return;
    }
    // The next preview reads it: no restart.
    if (key == _gpuPresentation) {
        if (value.IsHolding<bool>()) _taskContext->cardPresentation->Enable(value.UncheckedGet<bool>());
        return;
    }
    prism::hydra::RenderSettings s = _CurrentSettings();
    if (key == _samples) s.samples = std::max(1, _Get(value, s.samples));
    else if (key == _maxDepth) s.maxDepth = std::max(1, _Get(value, s.maxDepth));
    else if (key == _rouletteDepth) s.rouletteDepth = std::max(0, _Get(value, s.rouletteDepth));
    else if (key == _maxVolumeDepth) {
        const int depth = _Get(value, s.maxVolumeDepth);
        s.maxVolumeDepth = std::clamp(depth, 0, prism::defaults::kMaxVolumeDepth);
        static std::once_flag warned;
        if (s.maxVolumeDepth != depth)
            std::call_once(warned, [&] {
                TF_WARN("PrismRT: %s takes 0 to %d, not %d; using %d", key.GetText(),
                        prism::defaults::kMaxVolumeDepth, depth, s.maxVolumeDepth);
            });
    }
    else if (key == _seed) s.seed = _Get(value, s.seed);
    else if (key == _exposure) {
        const float stops = _Get(value, s.exposure);
        if (std::isfinite(stops)) s.exposure = stops;
    }
    else if (key == _sampleClamp) s.sampleClamp = std::max(0.0f, _Get(value, s.sampleClamp));
    else if (key == _indirectClamp) s.indirectClamp = std::max(0.0f, _Get(value, s.indirectClamp));
    else if (key == _directClamp) s.directClamp = std::max(0.0f, _Get(value, s.directClamp));
    else if (key == _adaptiveThreshold)
        s.adaptiveThreshold = std::max(0.0f, _Number(value, s.adaptiveThreshold));
    else if (key == _adaptiveMinSamples)
        s.adaptiveMinSamples = std::max(1, _Get(value, s.adaptiveMinSamples));
    else if (key == _timeLimitSeconds) {
        const double seconds = _Number(value, s.timeLimitSeconds);
        s.timeLimitSeconds = std::isfinite(seconds) ? std::max(0.0, seconds) : s.timeLimitSeconds;
    }
    else if (key == _subdivisionLevel)
        s.subdivisionLevel = prism::defaults::ClampSubdivisionLevel(_Number(value, s.subdivisionLevel));
    else if (key == _subdivisionMaxFaces)
        s.subdivisionMaxFaces = prism::defaults::ClampFaces(_Number<int64_t>(value, s.subdivisionMaxFaces));
    else if (key == _subdivisionBudgetFaces)
        s.subdivisionBudgetFaces = prism::defaults::ClampFaces(_Number<int64_t>(value, s.subdivisionBudgetFaces));
    else if (key == _displacementLevel)
        s.displacementLevel = prism::defaults::ClampSubdivisionLevel(_Number(value, s.displacementLevel));
    else if (key == _displacementMaxFaces)
        s.displacementMaxFaces = prism::defaults::ClampFaces(_Number<int64_t>(value, s.displacementMaxFaces));
    else if (key == _defaultCurveWidth) {
        if (!_IsBadValue(key, value)) s.defaultCurveWidth = _Number(value, s.defaultCurveWidth);
    }
    else if (key == _textureSizeLimit || key == _viewportTextureSizeLimit) {
        int &limit = key == _textureSizeLimit ? s.textureSizeLimit : s.viewportTextureSizeLimit;
        const int64_t texels = _Number<int64_t>(value, limit);
        if (texels < 0) {
            TF_WARN("PrismRT: %s must be nonnegative (0: %s); retaining the previous value", key.GetText(),
                    key == _textureSizeLimit ? "no limit" : "as prism:materials:textureSizeLimit");
            return;
        }
        limit = prism::defaults::ClampTextureSizeLimit(texels);
    }
    else if (key == _gpuTextureBudgetMiB)
        s.gpuTextureBudgetMiB = prism::defaults::ClampGpuTextureBudgetMiB(_Number<int64_t>(value, s.gpuTextureBudgetMiB));
    else if (key == _gpuTexturePrecision) {
        // 8 or 16; other values keep the current precision.
        const int64_t bits = _Number<int64_t>(value, s.gpuTexturePrecision);
        if (prism::defaults::ValidGpuTexturePrecision(bits)) s.gpuTexturePrecision = int(bits);
    }
    else if (key == _sssFallback)
        s.sssFallback = _Get(value, s.sssFallback);
    else if (key == _materialxRepairs && value.IsHolding<std::string>())
        s.materialxRepairs = value.UncheckedGet<std::string>();
    else if (key == _materialxRepairs && value.IsHolding<TfToken>())
        s.materialxRepairs = value.UncheckedGet<TfToken>().GetString();
    else if (key == _untaggedColors)
        s.untaggedColors = _UntaggedColorsFrom(value, s.untaggedColors);
    else if (key == _compileMode && (value.IsHolding<std::string>() || value.IsHolding<TfToken>())) {
        const std::string text = value.IsHolding<std::string>() ? value.UncheckedGet<std::string>()
                                                                 : value.UncheckedGet<TfToken>().GetString();
        if (!prism::defaults::ParseCompileMode(text, &s.compileMode))
            TF_WARN("PrismRT: %s takes auto, class or shared, not '%s'; retaining the previous mode",
                    prism::settings::key::compileMode, text.c_str());
    }
    else if (key == _sharedTangents)
        s.sharedTangents = _SharedTangentsFrom(value, s.sharedTangents);
    else if (key == _bvhQuality) {
        std::string text;
        if (value.IsHolding<std::string>()) text = value.UncheckedGet<std::string>();
        else if (value.IsHolding<TfToken>()) text = value.UncheckedGet<TfToken>().GetString();
        prism::BvhQuality quality;
        if (prism::ParseBvhQuality(text, &quality)) s.bvhQuality = quality;
        else
            TF_WARN("PrismRT: %s takes auto, low, medium or high, not '%s'; retaining the previous quality",
                    prism::settings::key::bvhQuality, text.c_str());
    }
    else if (key == _curveAcceleration) {
        std::string text;
        if (value.IsHolding<std::string>()) text = value.UncheckedGet<std::string>();
        else if (value.IsHolding<TfToken>()) text = value.UncheckedGet<TfToken>().GetString();
        if (!prism::ParseCurveAcceleration(text, &s.curveAcceleration))
            TF_WARN("PrismRT: %s takes compact, balanced or fast, not '%s'; retaining the previous value",
                    prism::settings::key::curveAcceleration, text.c_str());
    }
    else if (key == _mediumGuiding)
        s.mediumGuiding = _Get(value, s.mediumGuiding);
    else if (key == _emissiveSphereNee)
        s.emissiveSphereNee = _Get(value, s.emissiveSphereNee);
    else if (key == _separateDome)
        s.separateDome = _Get(value, s.separateDome);
    else if (key == _domeFolding)
        s.domeFolding = _Get(value, s.domeFolding);
    else if (key == _mnee)
        s.mnee = _MneeFrom(value, s.mnee);
    else if (key == _causticPass)
        s.causticPass = _CausticPassFrom(value, s.causticPass);
    else if (key == _rouletteMode && value.IsHolding<std::string>())
        s.rouletteMode = value.UncheckedGet<std::string>() == "unclamped" ? 1 : 0;
    else if (key == _rouletteMode && value.IsHolding<TfToken>())
        s.rouletteMode = value.UncheckedGet<TfToken>() == TfToken("unclamped") ? 1 : 0;
    else if (key == _sobolGroups)
        s.sobolGroups = std::max(4, _Get(value, s.sobolGroups));
    else if (key == _cacheEnabled)
        s.cacheEnabled = _Get(value, s.cacheEnabled);
    else if (key == _cacheBudgetGB)
        s.cachePolicy.diskCacheGiB = _CacheSize(value, s.cachePolicy.diskCacheGiB, key);
    else if (key == _shaderCacheBudgetGB)
        s.cachePolicy.shaderCacheGiB = _CacheSize(value, s.cachePolicy.shaderCacheGiB, key);
    else if (key == _sessionCacheGB)
        s.cachePolicy.sessionCacheGiB = _CacheSize(value, s.cachePolicy.sessionCacheGiB, key);
    else if (key == _cacheMinFreeGB)
        s.cachePolicy.cacheMinFreeGiB = _CacheSize(value, s.cachePolicy.cacheMinFreeGiB, key);
    else if (key == _cacheMaxAgeDays)
        s.cachePolicy.cacheMaxAgeDays = _CacheCount(value, s.cachePolicy.cacheMaxAgeDays, key);
    else if (key == _shaderCacheMaxAgeDays)
        s.cachePolicy.shaderCacheMaxAgeDays = _CacheCount(value, s.cachePolicy.shaderCacheMaxAgeDays, key);
    else if (key == _cacheRecentUseHours)
        s.cachePolicy.cacheRecentUseHours = _CacheCount(value, s.cachePolicy.cacheRecentUseHours, key);
    else if (key == _neeProbabilityMin)
        s.neeProbabilityMin = std::clamp(_Get(value, s.neeProbabilityMin), 0.0f, 1.0f);
    else if (key == _neeFromDepth)
        s.neeFromDepth = std::max(0, _Get(value, s.neeFromDepth));
    else if (key == _adaptivePreview)
        s.adaptivePreview = _Get(value, s.adaptivePreview);
    else if (key == _previewEnabled)
        s.previewEnabled = _Get(value, s.previewEnabled);
    else if (key == HdRenderSettingsTokens->enableInteractive) {
        s.enableInteractive = _Get(value, s.enableInteractive);
        // Without an explicit prism:denoise:enabled (host or prim), a batch
        // host gets the raw colour, as the CLI and the SDK give by default.
        const std::string denoiseKey = _denoise.GetString();
        if (!_hostSettings.count(denoiseKey) && !_authoredSettings.count(denoiseKey))
            s.denoise = s.enableInteractive && prism::defaults::ViewportDenoise();
        // The same for prism:preview:mode: filtered in an interactive host. (A
        // batch host has no preview; the mode only reports what it would be.)
        const std::string modeKey = _previewMode.GetString();
        const auto authoredMode = _authoredSettings.find(modeKey);
        const bool explicitMode = _hostSettings.count(modeKey) ||
            (authoredMode != _authoredSettings.end() && _PreviewModeFrom(authoredMode->second));
        if (!explicitMode) s.previewMode = s.enableInteractive ? PreviewMode::Filtered : PreviewMode::PathTraced;
        // And prism:preview:minScale.
        const std::string scaleKey = _previewMinScale.GetString();
        if (!_hostSettings.count(scaleKey) && !_authoredSettings.count(scaleKey))
            s.previewMinScale = s.enableInteractive ? prism::hydra::kInteractivePreviewMinScale
                                                    : prism::hydra::kBatchPreviewMinScale;
        // And prism:hydra:keepPassScratch, unless PRISM_KEEP_PASS_SCRATCH sets it.
        const std::string scratchKey = _keepPassScratch.GetString();
        if (!_hostSettings.count(scratchKey) && !_authoredSettings.count(scratchKey))
            s.keepPassScratch = _KeepPassScratchDefault(s.enableInteractive);
    }
    else if (key == _previewMode) {
        const std::optional<PreviewMode> mode = _PreviewModeFrom(value);
        if (!mode) return;
        s.previewMode = *mode;
    }
    else if (key == _previewMinScale) {
        const float scale = _Get(value, s.previewMinScale);
        s.previewMinScale = std::isfinite(scale) ? std::clamp(scale, 0.1f, 1.0f) : s.previewMinScale;
    }
    else if (key == _previewHoldSamples)
        s.previewHoldSamples = std::max(0, _Get(value, s.previewHoldSamples));
    else if (key == _previewHoldMs) {
        // Unset (a reset with no prim value, _DefaultSetting): -1, or
        // PRISM_PREVIEW_HOLD_MS. Other values are clamped.
        const int ms = _Number(value, std::numeric_limits<int>::min());
        if (ms == std::numeric_limits<int>::min()) return;
        s.previewHoldMs = ms == kUnsetHoldMs ? prism::defaults::FromEnvironment().previewHoldMs
                                             : std::clamp(ms, 0, 2000);
    }
    else if (key == _cpuWorkerPriority) {
        std::string text;
        if (value.IsHolding<std::string>()) text = value.UncheckedGet<std::string>();
        else if (value.IsHolding<TfToken>()) text = value.UncheckedGet<TfToken>().GetString();
        if (!prism::ParseCpuWorkerPriority(text, &s.cpuWorkerPriority)) {
            TF_WARN("PrismRT: %s takes normal or below, not '%s'; retaining the previous priority",
                    prism::settings::key::cpuWorkerPriority, text.c_str());
            return;
        }
    }
    else if (key == _cpuReservedThreads) {
        if (!_IsBadValue(key, value)) s.cpuReservedThreads = int(_Number(value, double(s.cpuReservedThreads)));
    }
    else if (key == _hostThreadPriority) {
        std::string text;
        if (value.IsHolding<std::string>()) text = value.UncheckedGet<std::string>();
        else if (value.IsHolding<TfToken>()) text = value.UncheckedGet<TfToken>().GetString();
        if (!prism::hydra::ParseHostThreadPriority(text, &s.hostThreadPriority)) {
            TF_WARN("PrismRT: %s takes auto, above, highest or normal, not '%s'; retaining the previous priority",
                    prism::settings::key::hostThreadPriority, text.c_str());
            return;
        }
    }
    else if (key == _keepPassScratch)
        s.keepPassScratch = _Get(value, s.keepPassScratch);
    else if (key == _domeCameraVisibility)
        s.domeLightCameraVisibility = _Get(value, s.domeLightCameraVisibility);
    else if (key == _sphereBatching)
        s.sphereBatching = _Get(value, s.sphereBatching);
    else if (key == _honorDoubleSided)
        s.honorDoubleSided = _Get(value, s.honorDoubleSided);
    else if (key == _pixelCenters)
        s.pixelCenters = _Get(value, s.pixelCenters);
    else if (key == _pixelFilter) {
        std::string text;
        if (value.IsHolding<std::string>()) text = value.UncheckedGet<std::string>();
        else if (value.IsHolding<TfToken>()) text = value.UncheckedGet<TfToken>().GetString();
        if (!prism::defaults::ParsePixelFilter(text, &s.pixelFilter)) {
            TF_WARN("PrismRT: %s takes blackmanHarris or box, not '%s'; retaining the previous filter",
                    prism::settings::key::pixelFilter, text.c_str());
            return;
        }
    }
    else if (key == _motionBlur)
        s.motionBlur = _Get(value, s.motionBlur);
    else if (key == _backdropAzimuth) {
        const double azimuth = _Number(value, std::numeric_limits<double>::quiet_NaN());
        if (std::isfinite(azimuth)) s.backdropAzimuth = azimuth;
        else
            TF_WARN("PrismRT: %s takes a number of degrees; retaining the previous azimuth",
                    prism::settings::key::backdropAzimuth);
    }
    else if (key == _backdrop || key == _backdropUpAxis || key == _backdropShape || key == _backdropLightBounce) {
        std::string text;
        if (value.IsHolding<std::string>()) text = value.UncheckedGet<std::string>();
        else if (value.IsHolding<TfToken>()) text = value.UncheckedGet<TfToken>().GetString();
        if (key == _backdrop) {
            if (!prism::ParseBackdropStyle(text, &s.backdrop))
                TF_WARN("PrismRT: %s takes none, light or dark, not '%s'; retaining the previous style",
                        prism::settings::key::backdrop, text.c_str());
        } else if (key == _backdropShape) {
            if (!prism::ParseBackdropShape(text, &s.backdropShape))
                TF_WARN("PrismRT: %s takes cyclorama or wall, not '%s'; retaining the previous shape",
                        prism::settings::key::backdropShape, text.c_str());
        } else if (key == _backdropLightBounce) {
            if (!prism::ParseBackdropLightBounce(text, &s.backdropLightBounce))
                TF_WARN("PrismRT: %s takes color or neutral, not '%s'; retaining the previous value",
                        prism::settings::key::backdropLightBounce, text.c_str());
        } else {
            if (!prism::ParseUpAxis(text, &s.backdropUpAxis))
                TF_WARN("PrismRT: %s takes y or z, not '%s'; retaining the previous axis",
                        prism::settings::key::backdropUpAxis, text.c_str());
        }
    }
    else if (key == _hiddenGeometryBudget) {
        if (!value.IsHolding<int>() || value.UncheckedGet<int>() < 0) {
            TF_WARN("PrismRT: prism:geometry:hiddenGeometryBudgetMiB requires a non-negative integer; retaining the previous value");
            return;
        }
        s.hiddenGeometryBudgetMiB = value.UncheckedGet<int>();
    }
    else if (key == _previewTargetMs)
        s.previewTargetMs = std::clamp(_Get(value, s.previewTargetMs), 1, 1000);
    else if (key == _previewMaxDimension)
        s.previewMaxDimension = _Get(value, s.previewMaxDimension) <= 0
            ? 0 : std::clamp(_Get(value, s.previewMaxDimension), 16, 1024);
    else if (key == _refinementDelayMs)
        s.refinementDelayMs = std::clamp(_Get(value, s.refinementDelayMs), 0, 2000);
    else if (key == _lightSelection &&
             (value.IsHolding<std::string>() || value.IsHolding<TfToken>())) {
        const std::string mode = value.IsHolding<std::string>()
            ? value.UncheckedGet<std::string>()
            : value.UncheckedGet<TfToken>().GetString();
        if (mode == "all") s.spatialLights = s.allLights = true;
        else if (mode == "spatial") s.spatialLights = true, s.allLights = false;
        else if (mode == "power") s.spatialLights = s.allLights = false;
        else return;
    }
    else if (key == _environmentSampling &&
             (value.IsHolding<std::string>() || value.IsHolding<TfToken>())) {
        const std::string mode = value.IsHolding<std::string>()
            ? value.UncheckedGet<std::string>()
            : value.UncheckedGet<TfToken>().GetString();
        if (mode == "mis")
            s.environmentSampling = prism::hydra::RenderSettings::EnvironmentSampling::Mis;
        else if (mode == "bsdf")
            s.environmentSampling = prism::hydra::RenderSettings::EnvironmentSampling::Bsdf;
        else return;
    }
    else if (key == _textureFiltering &&
             (value.IsHolding<std::string>() || value.IsHolding<TfToken>())) {
        const std::string mode = value.IsHolding<std::string>()
            ? value.UncheckedGet<std::string>()
            : value.UncheckedGet<TfToken>().GetString();
        if (mode == "filtered")
            s.textureFiltering = prism::TextureFiltering::Filtered;
        else if (mode == "bilinear")
            s.textureFiltering = prism::TextureFiltering::Bilinear;
        else return;
    }
    else if (key == _gpuTextureFilter &&
             (value.IsHolding<std::string>() || value.IsHolding<TfToken>())) {
        // hardware or reference; other names keep the current filter.
        const std::string mode = value.IsHolding<std::string>()
            ? value.UncheckedGet<std::string>()
            : value.UncheckedGet<TfToken>().GetString();
        prism::defaults::ParseGpuTextureFilter(mode, &s.gpuTextureFilter);
    }
    else if (key == _textureStreaming)
        s.textureStreaming = _Get(value, s.textureStreaming);
    else if (key == _textureStreamingPrepass)
        s.textureStreamingPrepass = _Get(value, s.textureStreamingPrepass);
    else if (key == _mediaUnits)
        s.mediaUnits = _MediaUnitsFrom(value, s.mediaUnits);
    else if (key == _metersPerUnit) {
        // Authored attributes may be double (USD's own metersPerUnit is).
        const float m = _Number(value, s.metersPerUnit);
        s.metersPerUnit = m >= 0.0f && std::isfinite(m) ? m : 0.0f;
    }
    else if (key == _gpuPreparationPreview)
        s.gpuPreparationPreview = _Get(value, s.gpuPreparationPreview);
    else if (key == _backgroundPreparation) {
        // off | publish | full (a bool: false off, true full).
        using Mode = prism::hydra::RenderSettings::BackgroundPreparation;
        if (value.IsHolding<bool>()) {
            s.backgroundPreparation = value.UncheckedGet<bool>() ? Mode::Full : Mode::Off;
        } else if (value.IsHolding<std::string>() || value.IsHolding<TfToken>()) {
            const std::string name = value.IsHolding<std::string>()
                ? value.UncheckedGet<std::string>()
                : value.UncheckedGet<TfToken>().GetString();
            if (name == "off") s.backgroundPreparation = Mode::Off;
            else if (name == "publish") s.backgroundPreparation = Mode::Publish;
            else if (name == "full") s.backgroundPreparation = Mode::Full;
            else {
                TF_WARN("PrismRT: prism:device:backgroundPreparation must be off, publish or full; retaining the previous value");
                return;
            }
        } else return;
    }
    else if (key == _refoldDelay)
        s.materialRefoldDelay = std::max(0.0f, _Get(value, s.materialRefoldDelay));
    else if (key == _gpuPreparationPreviewMaxMiB)
        s.gpuPreparationPreviewMaxMiB = std::max(0, _Get(value, s.gpuPreparationPreviewMaxMiB));
    else if (key == _resourceRevision)
        s.resourceRevision = _Get(value, s.resourceRevision);
    else if (key == _denoise) {
        if (!value.IsHolding<bool>()) {
            TF_WARN("PrismRT: prism:denoise:enabled must be a bool; retaining the previous value");
            return;
        }
        s.denoise = value.UncheckedGet<bool>();
    }
    else if (key == _denoiseInterval)
        s.denoiseInterval = std::max(1, _Number(value, s.denoiseInterval));
    else if (key == _denoisePrefilter)
        s.denoiseSettings.prefilter = _Get(value, s.denoiseSettings.prefilter);
    else if (key == _denoiseMemoryBudgetMiB) {
        const int64_t limit = _Number<int64_t>(value, s.denoiseSettings.memoryBudgetMiB);
        if (limit < 0) {
            TF_WARN("PrismRT: prism:denoise:memoryBudgetMiB must be nonnegative (0: no limit); retaining the previous value");
            return;
        }
        s.denoiseSettings.memoryBudgetMiB = prism::defaults::ClampDenoiseMemoryBudgetMiB(limit);
    }
    else if (key == _denoiseQuality &&
             (value.IsHolding<std::string>() || value.IsHolding<TfToken>())) {
        const std::string name = value.IsHolding<std::string>()
            ? value.UncheckedGet<std::string>()
            : value.UncheckedGet<TfToken>().GetString();
        if (!prism::device::ParseDenoiseQuality(name, &s.denoiseSettings.quality)) {
            TF_WARN("PrismRT: prism:denoise:quality must be fast, balanced or high; retaining the previous quality");
            return;
        }
    }
    else if (key == _device &&
             (value.IsHolding<std::string>() || value.IsHolding<TfToken>())) {
        const std::string name = value.IsHolding<std::string>()
            ? value.UncheckedGet<std::string>()
            : value.UncheckedGet<TfToken>().GetString();
        if (!prism::device::ParseDevicePreference(name, &s.device)) {
            const std::string removed = prism::device::RemovedDeviceMessage(name);
            if (!removed.empty())
                TF_WARN("PrismRT: prism:device:type: %s; retaining the previous device", removed.c_str());
            else
                TF_WARN("PrismRT: prism:device:type must be auto, cpu, vulkan or metal; retaining the previous device");
            return;
        }
    }
    else if ((key == _colorConfig || key == _colorWorkingSpace || key == _colorDisplay ||
              key == _colorView || key == _colorOutputSpace ||
              key == _renderingColorSpace) &&
             (value.IsHolding<std::string>() || value.IsHolding<TfToken>() ||
              value.IsHolding<SdfAssetPath>())) {
        std::string text;
        if (value.IsHolding<std::string>()) text = value.UncheckedGet<std::string>();
        else if (value.IsHolding<TfToken>()) text = value.UncheckedGet<TfToken>().GetString();
        else {
            const auto &asset = value.UncheckedGet<SdfAssetPath>();
            text = asset.GetResolvedPath().empty() ? asset.GetAssetPath() : asset.GetResolvedPath();
        }
        if (key == _colorConfig) s.color.config = text;
        else if (key == _colorWorkingSpace) s.color.workingSpace = text;
        else if (key == _colorDisplay) s.color.display = text;
        else if (key == _colorOutputSpace) s.outputSpace = text;
        else if (key == _renderingColorSpace) s.renderingColorSpaceSetting = text;
        else s.color.view = text;
    }
    else return;
    // A host may set settings before its render index exists (no bridge
    // yet); they apply when the bridge is created.
    if (_bridge) {
        // The backdrop's prims first: the bridge's rebuild then finds them.
        _SyncBackdrop(s);
        _bridge->SetSettings(s);
    }
    else _pendingSettings = std::make_unique<prism::hydra::RenderSettings>(s);
}

VtValue PrismTaskDelegate::_DefaultSetting(TfToken const &key) const
{
    if (key == _denoise)
        return VtValue(_CurrentSettings().enableInteractive && prism::defaults::ViewportDenoise());
    if (key == _previewMode)
        return VtValue(std::string(_CurrentSettings().enableInteractive ? "filtered" : "pathTraced"));
    if (key == _previewMinScale)
        return VtValue(_CurrentSettings().enableInteractive ? prism::hydra::kInteractivePreviewMinScale
                                                            : prism::hydra::kBatchPreviewMinScale);
    if (key == _keepPassScratch) return VtValue(_KeepPassScratchDefault(_CurrentSettings().enableInteractive));
    // Unset again: holdSamples alone holds the preview half a second.
    if (key == _previewHoldMs) return VtValue(kUnsetHoldMs);
    for (const auto &descriptor : AllRenderSettingDescriptors())
        if (descriptor.key == key) return descriptor.defaultValue;
    return {};
}

void PrismTaskDelegate::_SyncBackdrop(prism::hydra::RenderSettings const &s)
{
    PrismBackdropSceneIndex *filter = get_pointer(_backdropFilter);
    if (!filter) return;
    if (_updating) {
        _backdropPending = true;
        return;
    }
    // The delegate does not see the stage: hosts pass its upAxis (the usdview
    // plugin does, from the stage). No warning while it is unset: hosts set
    // it after the style, and Y, the default, is right for most stages.
    filter->SetBackdrop(s.backdrop, s.backdropUpAxis, s.backdropAzimuth, s.backdropShape, s.defaultCurveWidth);
}

void PrismTaskDelegate::_SyncAuthoredSettings()
{
    if (!_authoredSettingsDirty || !_sourceSceneIndex || !_bridge) return;
    _authoredSettingsDirty = false;
    VtDictionary authored;
    // The active render settings prim: the scene globals' path (the stage's
    // renderSettingsPrimPath, usdview's render settings menu, or the batch
    // renderer's choice), else the first prim flagged active.
    // HdsiRenderSettingsFilteringSceneIndex (plugin.cpp) computes the flag
    // and keeps only prism:* namespaced settings. The host owns the camera,
    // resolution, framing and purposes; prism_hydra_render reads those from
    // the same prim itself (src/usd/render_products.h).
    SdfPath activePath;
    HdRenderSettingsSchema active{nullptr};
    if (HdUtils::HasActiveRenderSettingsPrim(_sourceSceneIndex, &activePath)) {
        active = HdRenderSettingsSchema::GetFromParent(
            _sourceSceneIndex->GetPrim(activePath).dataSource);
    } else {
        activePath = SdfPath();
        for (const SdfPath &path : _renderSettingsPaths) {
            const auto prim = _sourceSceneIndex->GetPrim(path);
            if (prim.primType != HdPrimTypeTokens->renderSettings) continue;
            const auto settings = HdRenderSettingsSchema::GetFromParent(prim.dataSource);
            const auto flag = settings.GetActive();
            if (flag && flag->GetTypedValue(0)) {
                active = settings;
                activePath = path;
                break;
            }
        }
    }
    _activeRenderSettings = active ? activePath : SdfPath();
    TfTokenVector bindingPurposes = prism::hydra::RenderSettings{}.materialBindingPurposes;
    std::string renderingColorSpace;
    // A product of the active settings with disableMotionBlur renders the
    // frame time's instant (docs/motion_blur.md).
    bool disableMotionBlur = false;
    if (active) {
        if (HdRenderProductVectorSchema products = active.GetRenderProducts())
            for (size_t i = 0; i < products.GetNumElements(); ++i)
                if (auto flag = products.GetElement(i).GetDisableMotionBlur())
                    disableMotionBlur = disableMotionBlur || flag->GetTypedValue(0);
    }
    if (active) {
        if (const auto space = active.GetRenderingColorSpace())
            renderingColorSpace = space->GetTypedValue(0).GetString();
        const auto namespaced = active.GetNamespacedSettings();
        for (const auto& name : namespaced.GetNames()) {
            if (name.GetString().rfind("prism:", 0) == 0)
                if (const auto value = namespaced.Get(name)) {
                    // Kept by the setting it sets (prism:domeLightCameraVisibility
                    // sets Hydra's domeLightCameraVisibility).
                    const std::string setting(prism::settings::SettingOfAttribute(name.GetString()));
                    // The cache policy is machine-wide: a scene cannot set
                    // it, only the host and the environment (docs/caches.md).
                    if (_IsCachePolicySetting(setting)) {
                        static std::mutex noted_mutex;
                        static std::set<std::string> noted;
                        std::lock_guard<std::mutex> noted_lock(noted_mutex);
                        if (noted.insert(activePath.GetString() + setting).second)
                            TF_STATUS("PrismRT: %s: %s sets the machine-wide cache policy, which a scene cannot "
                                      "set; ignored", activePath.GetText(), setting.c_str());
                        continue;
                    }
                    // An attribute no setting uses (an old name): said once
                    // when it appears, then ignored.
                    if (!_authoredSettings.count(setting)) {
                        const std::string message =
                            prism::settings::UnknownSettingMessage(name.GetString());
                        if (!message.empty())
                            TF_WARN("PrismRT: %s: %s", activePath.GetText(), message.c_str());
                    }
                    authored[setting] = value->GetValue(0);
                }
        }
        if (const auto purposes = active.GetMaterialBindingPurposes()) {
            const VtArray<TfToken> value = purposes->GetTypedValue(0);
            bindingPurposes.assign(value.begin(), value.end());
        }
    }
    {
        prism::hydra::RenderSettings s = _bridge->GetSettings();
        // renderingColorSpace is the working space unless
        // prism:color:workingSpace names one (SetRenderSetting).
        if (s.materialBindingPurposes != bindingPurposes ||
            s.color.renderingColorSpace != renderingColorSpace ||
            s.disableMotionBlur != disableMotionBlur) {
            s.materialBindingPurposes = bindingPurposes;
            s.color.renderingColorSpace = renderingColorSpace;
            s.disableMotionBlur = disableMotionBlur;
            _bridge->SetSettings(s);
        }
    }
    for (const auto& descriptor : AllRenderSettingDescriptors()) {
        const auto key = descriptor.key.GetString();
        if (_authoredSettings.count(key) && !authored.count(key) && !_hostSettings.count(key))
            _SetSetting(descriptor.key, _DefaultSetting(descriptor.key));
    }
    for (const auto& [name, value] : authored) {
        const auto old = _authoredSettings.find(name);
        if (_hostSettings.count(name)) continue;
        if (old == _authoredSettings.end() || old->second != value)
            _SetSetting(TfToken(name), value);
    }
    _authoredSettings = std::move(authored);
}

PXR_NAMESPACE_CLOSE_SCOPE
