#include "device.h"
#include "device/cpu/cpu_device.h"
#include "device/gpu/shader_failure.h"
#ifdef PRISM_HAS_METAL
#include "device/metal/metal_device.h"
#endif
#ifdef PRISM_HAS_VULKAN
#include "device/vulkan/vulkan_device.h"
#endif

#include "texture/texture_service.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <stdexcept>

namespace prism::device {

const char* ToString(DeviceKind kind)
{
    switch (kind) {
    case DeviceKind::Cpu: return "cpu";
    case DeviceKind::Vulkan: return "vulkan";
    case DeviceKind::Metal: return "metal";
    }
    return "unknown";
}

const char* ToString(DevicePreference preference)
{
    switch (preference) {
    case DevicePreference::Auto: return "auto";
    case DevicePreference::Cpu: return "cpu";
    case DevicePreference::Vulkan: return "vulkan";
    case DevicePreference::Metal: return "metal";
    }
    return "unknown";
}

bool ParseDevicePreference(std::string_view text, DevicePreference* preference)
{
    std::string lower(text);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower == "auto") *preference = DevicePreference::Auto;
    else if (lower == "cpu") *preference = DevicePreference::Cpu;
    else if (lower == "vulkan") *preference = DevicePreference::Vulkan;
    else if (lower == "metal") *preference = DevicePreference::Metal;
    else return false;
    return true;
}

std::string RemovedDeviceMessage(std::string_view text)
{
    std::string lower(text);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower == "cpu-reference") return "the cpu-reference device was removed; use cpu";
    return {};
}

std::shared_ptr<Denoiser> RenderDevice::CreateDenoiser(std::string* error)
{
    return SharedCpuDenoiser(error);
}

void DenoiseRenderedImage(RenderDevice& device, ImageRequest const& request,
                          std::vector<float> const& color, std::vector<LightAovPixel> const& aovs)
{
    if (!request.denoised) return;
    const auto start = std::chrono::steady_clock::now();
    std::string error;
    const auto denoiser = device.CreateDenoiser(&error);
    if (!denoiser) throw std::runtime_error("cannot denoise: " + error);
    const size_t count = size_t(request.width) * request.height;
    if (color.size() != 3 * count || aovs.size() != count)
        throw std::runtime_error("cannot denoise: the render has no guides");
    // LightAovPixel holds five RGB triples: albedo first, normal last.
    static_assert(sizeof(LightAovPixel) == 15 * sizeof(float));
    const auto* guides = reinterpret_cast<const float*>(aovs.data());
    request.denoised->assign(3 * count, 0.0f);
    DenoiseRequest denoise;
    denoise.width = request.width;
    denoise.height = request.height;
    denoise.color = {color.data(), 3};
    denoise.albedo = {guides + offsetof(LightAovPixel, albedo) / sizeof(float), 15};
    denoise.normal = {guides + offsetof(LightAovPixel, normal) / sizeof(float), 15};
    denoise.output = request.denoised->data();
    denoise.settings = request.denoise;
    denoiser->Denoise(denoise);
    if (request.denoiser) *request.denoiser = denoiser->Name();
    if (request.denoiseMilliseconds)
        *request.denoiseMilliseconds = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
}

bool ReportGpuPrograms(SceneManager& scene, std::ostream& out,
                       prism::VaryingEmitterSignal const* varyingEmitters)
{
#ifdef PRISM_HAS_VULKAN
    ReportVulkanPrograms(scene, out, varyingEmitters);
    return true;
#else
    (void)scene; (void)out; (void)varyingEmitters;
    return false;
#endif
}

namespace {

// Returns null (with a reason) if the device is unavailable.
std::unique_ptr<RenderDevice> TryCreate(DeviceKind kind, DeviceResources const& options, std::string* reason)
{
    switch (kind) {
    case DeviceKind::Cpu:
        return std::make_unique<CpuDevice>();
    case DeviceKind::Vulkan:
        if (options.disableVulkan) {
            if (reason) *reason = "disabled by PRISM_DISABLE_VULKAN";
            return nullptr;
        }
#ifdef PRISM_HAS_VULKAN
        return VulkanDevice::Create(options, reason);
#else
        if (reason) *reason = "the Vulkan device is not part of this build";
        return nullptr;
#endif
    case DeviceKind::Metal:
        if (options.disableMetal) {
            if (reason) *reason = "disabled by PRISM_DISABLE_METAL";
            return nullptr;
        }
#ifdef PRISM_HAS_METAL
        return MetalDevice::Create(std::make_unique<CpuDevice>(), reason);
#else
        if (reason) *reason = "the Metal device is not part of this build";
        return nullptr;
#endif
    }
    return nullptr;
}

// GPU kinds to try for Auto, in order of preference on this platform.
std::vector<DeviceKind> AutoOrder()
{
#ifdef __APPLE__
    return {DeviceKind::Metal, DeviceKind::Vulkan};
#else
    return {DeviceKind::Vulkan};
#endif
}

} // namespace

std::vector<DeviceInfo> AvailableDevices(DeviceResources const& options)
{
    std::vector<DeviceInfo> devices;
    for (DeviceKind kind : {DeviceKind::Metal, DeviceKind::Vulkan}) {
        if (auto device = TryCreate(kind, options, nullptr)) devices.push_back(device->Info());
    }
    devices.push_back(CpuDevice().Info());
    return devices;
}

namespace {
std::atomic<uint64_t> gCreationsRunning{0};
} // namespace

bool TakesSoftwareVulkan(DevicePreference preference)
{
    if (preference == DevicePreference::Vulkan) return true;
    if (preference != DevicePreference::Auto) return false;
    for (const char* name : {"VK_DRIVER_FILES", "VK_ICD_FILENAMES", "VK_LOADER_DRIVERS_SELECT"})
        if (const char* value = std::getenv(name); value && *value) return true;
    return false;
}

std::string VulkanRefusal(std::string const& best, bool software, bool takesSoftware,
                          std::string const& withoutRayQueries)
{
    if (best.empty())
        return withoutRayQueries.empty() ? "no Vulkan device"
                                         : "no Vulkan device supports ray queries (" + withoutRayQueries + ")";
    if (!software || takesSoftware) return {};
    // The machine's card first: it is what the user expects to render on.
    return (withoutRayQueries.empty() ? "" : "no GPU supports ray queries (" + withoutRayQueries + "); ") + best +
           " is a software device, not a GPU; name the vulkan device to use it";
}

uint64_t DeviceCreationsRunning() { return gCreationsRunning.load(); }

void RequestTextureCopiesFor(DevicePreference preference)
{
    std::vector<DeviceKind> order;
    if (preference == DevicePreference::Auto) order = AutoOrder();
    else if (preference == DevicePreference::Vulkan) order = {DeviceKind::Vulkan};
    else if (preference == DevicePreference::Metal) order = {DeviceKind::Metal};
    if (std::find(order.begin(), order.end(), DeviceKind::Vulkan) != order.end() ||
        std::find(order.begin(), order.end(), DeviceKind::Metal) != order.end())
        prism::TextureService::RequestGpuCopies();
}

std::unique_ptr<RenderDevice> CreateDevice(DevicePreference preference, DeviceResources const& options,
                                           std::string* note)
{
    ++gCreationsRunning;
    RequestTextureCopiesFor(preference);
    struct Running {
        ~Running() { --gCreationsRunning; }
    } running;
    std::vector<DeviceKind> order;
    switch (preference) {
    case DevicePreference::Auto: order = AutoOrder(); break;
    case DevicePreference::Cpu: break;
    case DevicePreference::Vulkan: order = {DeviceKind::Vulkan}; break;
    case DevicePreference::Metal: order = {DeviceKind::Metal}; break;
    }
    DeviceResources resources = options;
    resources.softwareVulkan = TakesSoftwareVulkan(preference);
    std::string reasons;
    // A device that was turned off (PRISM_DISABLE_VULKAN) or is not built in
    // is no failure, even in strict mode.
    bool failed = false;
    for (DeviceKind kind : order) {
        std::string reason;
        if (auto device = TryCreate(kind, resources, &reason)) return device;
        if (!reason.starts_with("disabled by ") && !reason.ends_with("is not part of this build")) failed = true;
        if (!reasons.empty()) reasons += "; ";
        reasons += std::string(ToString(kind)) + ": " + reason;
    }
    const std::string fallback =
        preference != DevicePreference::Cpu ? "no GPU device available (" + reasons + "); using the CPU device" : "";
    if (failed) gpu::StrictFallback(fallback);
    if (note) *note = fallback;
    return std::make_unique<CpuDevice>();
}

} // namespace prism::device
