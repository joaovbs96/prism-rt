// The environment defaults the public structs start from (include/prism/
// environment_defaults.h): the variables the CLI and the Hydra delegate read
// (render_defaults.h), and the structs' FromEnvironment() and BuiltIn().

#include <prism/environment_defaults.h>
#include <prism/scene.h>
#include <prism/session.h>

#include "color/untagged_color.h"
#include "core/utf8_path.h"
#include "renderer/render_defaults.h"
#include "scene/default_dome.h"

#include <atomic>
#include <filesystem>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace prism {

EnvironmentDefaultValues const& EnvironmentDefaults()
{
    static const EnvironmentDefaultValues values = [] {
        defaults::EnvironmentSettings const& environment = defaults::FromEnvironment();
        EnvironmentDefaultValues result;
        result.subdivisionLevel = environment.subdivisionLevel;
        result.subdivisionMaxFaces = uint64_t(environment.subdivisionMaxFaces);
        result.subdivisionBudgetFaces = uint64_t(environment.subdivisionBudgetFaces);
        result.displacementLevel = environment.displacementLevel;
        result.displacementMaxFaces = uint64_t(environment.displacementMaxFaces);
        result.sharedTangents = environment.sharedTangents;
        result.bvhQuality = environment.bvhQuality;
        result.mnee = environment.mnee;
        result.causticPass = environment.causticPass;
        result.pixelCenters = environment.pixelCenters;
        result.pixelFilter = environment.pixelFilter;
        result.gpuTextureBudgetMiB = environment.gpuTextureBudgetMiB;
        result.gpuTexturePrecision = environment.gpuTexturePrecision;
        result.gpuTextureFilter = environment.gpuTextureFilter;
        result.device = environment.device;
        result.textureStreaming = environment.textureStreaming;
        result.cpuWorkerPriority = environment.cpuWorkerPriority;
        result.cpuReservedThreads = environment.cpuReservedThreads;
        result.keepPassScratch = environment.keepPassScratch == 1;
        result.defaultCurveWidth = environment.defaultCurveWidth;
        result.curveAcceleration = environment.curveAcceleration;
        result.denoiseMemoryBudgetMiB = environment.denoiseMemoryBudgetMiB;
        result.textureSizeLimit = environment.textureSizeLimit;
        return result;
    }();
    return values;
}

int DefaultDenoiseMemoryBudgetMiB() { return EnvironmentDefaults().denoiseMemoryBudgetMiB; }

RenderSettings RenderSettings::FromEnvironment() { return RenderSettings(); }

RenderSettings RenderSettings::BuiltIn()
{
    RenderSettings settings;
    settings.pixelSampling = defaults::kPixelCenters ? PixelSampling::Center : PixelSampling::Random;
    settings.pixelFilter = defaults::kBuiltInPixelFilter;
    settings.gpuTextureBudgetMiB = defaults::kGpuTextureBudgetMiB;
    settings.gpuTexturePrecision = defaults::kGpuTexturePrecision;
    settings.gpuTextureFilter = GpuTextureFilter::Hardware;
    settings.textureStreaming = defaults::kTextureStreaming;
    settings.textureSizeLimit = defaults::kTextureSizeLimit;
    return settings;
}

SessionOptions SessionOptions::FromEnvironment() { return SessionOptions(); }

SessionOptions SessionOptions::BuiltIn()
{
    SessionOptions options;
    options.device = DevicePreference::Auto;
    options.settings = RenderSettings::BuiltIn();
    options.progressive.cpuReservedThreads = defaults::kCpuReservedThreads;
    options.progressive.cpuWorkerPriority = CpuWorkerPriority::Normal;
    options.progressive.keepPassScratch = false;
    return options;
}

SceneOptions SceneOptions::FromEnvironment() { return SceneOptions(); }

SceneOptions SceneOptions::BuiltIn()
{
    SceneOptions options;
    options.subdivisionLevel = defaults::kSubdivisionLevel;
    options.subdivisionMaxFaces = uint64_t(defaults::kSubdivisionMaxFaces);
    options.subdivisionBudgetFaces = uint64_t(defaults::kSubdivisionBudgetFaces);
    options.displacementLevel = defaults::kDisplacementLevel;
    options.displacementMaxFaces = uint64_t(defaults::kDisplacementMaxFaces);
    options.sharedTangents = SharedTangents::Auto;
    options.bvhQuality = BvhQuality::Auto;
    options.defaultCurveWidth = defaults::kDefaultCurveWidth;
    options.curveAcceleration = CurveAcceleration::Balanced;
    return options;
}

namespace {
std::atomic<DefaultDomeTextureProvider> g_defaultDomeProvider{nullptr};

// The directory of the core library (prism.dll, libprism.so).
std::filesystem::path CoreDirectory()
{
#ifdef _WIN32
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&CoreDirectory), &module))
        return {};
    std::wstring path(1024, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(module, path.data(), DWORD(path.size()));
        if (length == 0) return {};
        if (length < path.size()) {
            path.resize(length);
            break;
        }
        path.resize(path.size() * 2);
    }
    return std::filesystem::path(path).parent_path();
#else
    Dl_info info{};
    if (!dladdr(reinterpret_cast<void*>(&CoreDirectory), &info) || !info.dli_fname) return {};
    return std::filesystem::path(info.dli_fname).parent_path();
#endif
}

// PrismRT's own default dome texture (resources/default_dome, a procedural
// sky): beside the core library (build trees, installs) or one directory up
// (the Python package); empty when it is not installed.
std::string BuiltInDomeTexture()
{
    static const std::string path = [] {
        const std::filesystem::path directory = CoreDirectory();
        if (directory.empty()) return std::string();
        for (std::filesystem::path const& root : {directory, directory.parent_path()}) {
            const std::filesystem::path candidate = root / "resources" / "default_dome" / "default_dome.hdr";
            std::error_code error;
            if (std::filesystem::is_regular_file(candidate, error)) return Utf8(candidate);
        }
        return std::string();
    }();
    return path;
}
}

void SetDefaultDomeTextureProvider(DefaultDomeTextureProvider provider)
{
    g_defaultDomeProvider.store(provider);
}

std::string DefaultDomeTexture()
{
    // USD's (hdx's StinsonBeach.hdr, as usdview's) once the USD module is
    // loaded and has it; otherwise PrismRT's own.
    const DefaultDomeTextureProvider provider = g_defaultDomeProvider.load();
    std::string texture = provider ? provider() : std::string();
    return texture.empty() ? BuiltInDomeTexture() : texture;
}

EnvironmentDesc EnvironmentFromFile(std::string const& path, float exposure)
{
    std::error_code error;
    if (path.empty() || !std::filesystem::exists(Utf8Path(path), error))
        throw Error(ErrorCode::NotFound, "Environment does not exist: " + path);
    EnvironmentDesc environment;
    environment.kind = EnvironmentDesc::Kind::LatLong;
    environment.texture = path;
    environment.textureColorSpace =
        std::string(color::UntaggedColorSpace(color::UntaggedColorInput::LightTexture));
    environment.colorSpace.clear(); // the multiplier 1, in the working space
    environment.exposure = exposure;
    return environment;
}

EnvironmentDesc ConstantEnvironment(Color3 const& color, float exposure)
{
    EnvironmentDesc environment;
    environment.kind = EnvironmentDesc::Kind::Constant;
    environment.color = color;
    environment.exposure = exposure;
    return environment;
}

} // namespace prism
