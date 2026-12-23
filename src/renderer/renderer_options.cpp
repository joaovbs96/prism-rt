#include "renderer_options.h"

#include "cache/cache.h"
#include "cache/policy.h"
#include "render_defaults.h"
#include "core/environment_variables.h"
#include "core/numeric_locale.h"
#include "core/utf8_path.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <iostream>
#include <string_view>
#include <thread>

namespace prism {

namespace {

const char* Text(const char* name)
{
    const char* value = Utf8Getenv(name);
    return value && *value ? value : nullptr;
}

// A positive integer of at most `maximum`; 0 (the built-in default) when the
// variable is unset or invalid (reported).
uint64_t PositiveLimit(const char* name, uint64_t maximum)
{
    const char* text = Text(name);
    if (!text) return 0;
    char* end = nullptr;
    const auto value = std::strtoull(text, &end, 10);
    if (*text == '-' || end == text || *end || value == 0 || value > maximum) {
        std::cerr << "PrismRT: ignoring invalid " << name << '\n';
        return 0;
    }
    return value;
}

// A non-negative decimal number of at most `maximum` from the environment
// variable `name`; false (after one message) when it is invalid, true with
// `*value` untouched when it is unset.
bool CacheSettingNumber(const char* name, double maximum, double* value)
{
    const char* text = Text(name);
    if (!text) return true;
    try {
        size_t consumed = 0;
        prism::ScopedCNumericLocale numericLocale;
        const double parsed = std::stod(text, &consumed);
        if (consumed == std::string_view(text).size() && parsed >= 0 && std::isfinite(parsed)) {
            *value = std::min(parsed, maximum);
            return true;
        }
    } catch (...) {}
    std::cerr << "PrismRT: ignoring invalid " << name << " (a number of at least 0 is expected); using the default\n";
    return false;
}

// The cache policy's settings (cache::kPolicySettings): invalid values warn
// and take the default (0 for the sizes, -1 for the ages and the grace).
void ReadCachePolicy(Limits& limits)
{
    double value = 0.0;
    auto size = [&](cache::SettingName const& setting, double* target) {
        value = *target;
        if (CacheSettingNumber(setting.env, 1048576.0, &value)) *target = value;
    };
    auto count = [&](cache::SettingName const& setting, int* target) {
        value = double(*target);
        if (!CacheSettingNumber(setting.env, 36500.0, &value)) return;
        if (value != std::floor(value)) {
            std::cerr << "PrismRT: ignoring invalid " << setting.env << " (a whole number is expected); using the default\n";
            return;
        }
        *target = int(value);
    };
    size(cache::kSceneBudgetSetting, &limits.diskCacheGiB);
    size(cache::kInstallationBudgetSetting, &limits.shaderCacheGiB);
    size(cache::kSessionCapSetting, &limits.sessionCacheGiB);
    count(cache::kSceneMaxAgeSetting, &limits.cacheMaxAgeDays);
    count(cache::kInstallationMaxAgeSetting, &limits.shaderCacheMaxAgeDays);
    count(cache::kRecentUseSetting, &limits.cacheRecentUseHours);
    size(cache::kMinFreeSetting, &limits.cacheMinFreeGiB);
}

unsigned DefaultWorkers(unsigned threads)
{
    const unsigned workers = std::max(1u, std::min(8u, std::thread::hardware_concurrency() / 2));
    return threads ? std::min(workers, threads) : workers;
}

} // namespace

Limits const& CachePolicyFromEnvironment()
{
    static const Limits limits = [] {
        Limits value;
        ReadCachePolicy(value);
        return value;
    }();
    return limits;
}

unsigned Limits::MaterialWorkers() const
{
    return materialThreads ? materialThreads : DefaultWorkers(threads);
}

unsigned Limits::TexturePreparationThreads() const
{
    return textureThreads ? textureThreads : DefaultWorkers(threads);
}

std::filesystem::path DefaultCacheDirectory()
{
    return cache::PlatformCacheDirectory(Utf8Getenv, [] { return std::filesystem::temp_directory_path(); });
}

std::filesystem::path RendererOptions::CacheRoot() const
{
    return cacheDirectory.empty() ? DefaultCacheDirectory() : cacheDirectory;
}

RendererOptions RendererOptions::FromEnvironment()
{
    environment::WarnUnsupportedOverrides();
    RendererOptions options;
    if (const char* value = Text("OCIO")) options.color.config = value;
    // The default of the working space options (flags and prism:color:workingSpace
    // override it; it takes precedence over renderingColorSpace).
    if (const char* value = Text("PRISM_WORKING_SPACE")) options.color.workingSpace = value;

    auto& materials = options.materials;
    if (const char* value = Utf8Getenv("PRISM_MATERIALX_LIBRARY_PATH")) materials.materialxLibraries = value;
    if (const char* value = Utf8Getenv("PRISM_MATERIALX_MDL")) materials.materialxMdlPath = value;
    materials.sssFallback = defaults::FromEnvironment().sssFallback;
    materials.materialxRepairs = defaults::FromEnvironment().materialxRepairs;
    materials.untaggedColors = std::string(color::UntaggedColorPolicyName(defaults::FromEnvironment().untaggedColors));
    materials.mediaUnits = std::string(prism::materials::MediaUnitsName(defaults::FromEnvironment().mediaUnits));
    materials.compileMode = defaults::FromEnvironment().compileMode;
    if (const char* value = std::getenv("PRISM_MATERIAL_PREWARM"))
        materials.prewarm = std::string_view(value) != "0";
    if (const char* value = std::getenv("PRISM_TEXTURE_PREPARE")) {
        const std::string_view mode(value);
        if (mode == "serial") materials.parallelTexturePreparation = false;
        else if (!mode.empty() && mode != "parallel")
            std::cerr << "PrismRT: PRISM_TEXTURE_PREPARE must be parallel or serial; using parallel\n";
    }

    // Only its presence counts (as before: a measurement switch).
    if (std::getenv("PRISM_DISABLE_GENERATION_CACHE")) materials.generationCache = false;
    if (const char* value = std::getenv("PRISM_MDL_RESOURCE_MODE")) materials.mdlResourceMode = value;

    auto& limits = options.limits;
    limits.threads = unsigned(PositiveLimit("PRISM_THREADS", 4096));
    limits.materialThreads = unsigned(PositiveLimit("PRISM_MATERIAL_THREADS", 64));
    limits.textureThreads = unsigned(PositiveLimit("PRISM_TEXTURE_THREADS", 64));
    limits.materialCacheMiB = PositiveLimit("PRISM_MATERIAL_CACHE_MB", 1048576);
    limits.preparationMiB = PositiveLimit("PRISM_PREPARATION_MB", 1048576);
    limits.texturePrepareMiB = PositiveLimit("PRISM_TEXTURE_PREPARE_MB", 1u << 20);
    limits.textureCacheMiB = PositiveLimit("PRISM_TEXTURE_CACHE_MB", 65536);
    limits.textureOpenFiles = unsigned(PositiveLimit("PRISM_TEXTURE_OPEN_FILES", 8192));
    limits.textureWriterThreads = unsigned(PositiveLimit("PRISM_TEXTURE_WRITER_THREADS", 256));
    ReadCachePolicy(limits);

    if (const char* value = Text("PRISM_TEXTURE_COMPRESSION")) options.textures.compression = value;
    if (const char* value = std::getenv("PRISM_TEXTURE_BACKGROUND_WRITES"))
        options.textures.backgroundWrites = std::string_view(value) != "0";
    if (const char* value = Text("PRISM_TEXTURE_SAMPLER"))
        options.textures.nativeSampler = std::string_view(value) != "oiio";

    auto disabled = [](const char* name) {
        const char* value = Text(name);
        return value && *value != '0';
    };
    options.devices.disableVulkan = disabled("PRISM_DISABLE_VULKAN");
    options.devices.disableMetal = disabled("PRISM_DISABLE_METAL");
    options.devices.initialTextureBudgetMiB = defaults::FromEnvironment().gpuTextureBudgetMiB;
    options.devices.initialTexturePrecision = defaults::FromEnvironment().gpuTexturePrecision;

    auto on = [](const char* name) {
        const char* value = Text(name);
        return value && std::string_view(value) != "0";
    };
    if (on("PRISM_MDL_VERBOSE")) options.debugCategories.push_back("mdl");
    if (on("PRISM_GPU_VERBOSE")) options.debugCategories.push_back("gpu");
    if (on("PRISM_VERBOSE_LIGHTS")) options.debugCategories.push_back("lights");
    // The cache trims and the settings a scene tried to set (docs/caches.md).
    if (on("PRISM_CACHE_VERBOSE")) options.debugCategories.push_back("cache");

    if (const char* value = Text("PRISM_CACHE_DIR")) options.cacheDirectory = Utf8Path(value);
    options.cacheEnabled = cache::EnabledByEnvironment();
    return options;
}

} // namespace prism
