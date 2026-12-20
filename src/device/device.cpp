#include "device.h"
#include "device/cpu/cpu_device.h"
#include "device/gpu/shader_failure.h"
#ifdef PRISM_HAS_METAL
#include "device/metal/metal_device.h"
#endif
#ifdef PRISM_HAS_VULKAN
#include "device/vulkan/vulkan_device.h"
#endif

#include "pixel_center_hit.h"
#include "texture/texture_service.h"

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <cctype>
#include <chrono>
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

void TracePrimaryGuides(SceneManager& scene, PrimaryGuidesRequest const& request, bool culling)
{
    if (!request.guides || request.width == 0 || request.height == 0) return;
    // Octahedral normal (unit, facing the camera: RayHit flips it).
    auto pack = [](float v) {
        return static_cast<int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
    };
    tbb::parallel_for(tbb::blocked_range<unsigned>(0u, request.height, 4u),
        [&](tbb::blocked_range<unsigned> const& rows) {
            for (unsigned y = rows.begin(); y != rows.end(); ++y)
                for (unsigned x = 0; x < request.width; ++x) {
                    const RayHit hit = PixelCenterHit(scene, request.camera, x, y, request.width, request.height,
                                                      culling);
                    PrimaryGuide& guide = request.guides[size_t(y) * request.width + x];
                    // A miss, or a hit without a usable position or normal,
                    // is a pixel without a surface.
                    if (hit.geomid == RTC_INVALID_GEOMETRY_ID || !std::isfinite(hit.p.x()) ||
                        !std::isfinite(hit.p.y()) || !std::isfinite(hit.p.z()) || !std::isfinite(hit.n.x()) ||
                        !std::isfinite(hit.n.y()) || !std::isfinite(hit.n.z())) {
                        guide = PrimaryGuide{};
                        continue;
                    }
                    guide.position[0] = hit.p.x(); guide.position[1] = hit.p.y(); guide.position[2] = hit.p.z();
                    const float sum = std::abs(hit.n.x()) + std::abs(hit.n.y()) + std::abs(hit.n.z());
                    float u = sum > 0.0f ? hit.n.x() / sum : 0.0f, v = sum > 0.0f ? hit.n.y() / sum : 0.0f;
                    if (hit.n.z() < 0.0f) {
                        const float fu = (1.0f - std::abs(v)) * (u >= 0.0f ? 1.0f : -1.0f);
                        const float fv = (1.0f - std::abs(u)) * (v >= 0.0f ? 1.0f : -1.0f);
                        u = fu; v = fv;
                    }
                    guide.normal[0] = pack(u);
                    guide.normal[1] = pack(v);
                    guide.id = hit.instid != RTC_INVALID_GEOMETRY_ID ? hit.instid : hit.geomid;
                }
        });
}

void RenderDevice::RenderPrimaryGuides(SceneManager& scene, PrimaryGuidesRequest const& request)
{
    TracePrimaryGuides(scene, request, scene.cullsBackFaces());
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
    std::string reasons;
    // A device that was turned off (PRISM_DISABLE_VULKAN) or is not built in
    // is no failure, even in strict mode.
    bool failed = false;
    for (DeviceKind kind : order) {
        std::string reason;
        if (auto device = TryCreate(kind, options, &reason)) return device;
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
