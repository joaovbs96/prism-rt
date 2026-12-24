// OIDN's CPU device behind the Denoiser interface (docs/denoising.md).

#include "denoiser.h"
#include "core/delay_load.h"

#if PRISM_HAS_OIDN
#include <OpenImageDenoise/oidn.hpp>
#endif
#if defined(__APPLE__)
#include <dlfcn.h>
#endif

#include <mutex>
#include <stdexcept>
#include <vector>

namespace prism::device {

const char* ToString(DenoiseQuality quality)
{
    switch (quality) {
    case DenoiseQuality::Fast: return "fast";
    case DenoiseQuality::Balanced: return "balanced";
    case DenoiseQuality::High: return "high";
    }
    return "high";
}

bool ParseDenoiseQuality(std::string_view text, DenoiseQuality* quality)
{
    for (DenoiseQuality candidate : {DenoiseQuality::Fast, DenoiseQuality::Balanced, DenoiseQuality::High})
        if (text == ToString(candidate)) {
            *quality = candidate;
            return true;
        }
    return false;
}

void DenoiseCoverage(Denoiser& denoiser, DenoiseRequest request, float* coverage, size_t stride)
{
    // The transmittance, zero where an object covers the pixel: its shadows
    // are what the network's low-dynamic-range filter is for.
    const size_t pixels = size_t(request.width) * request.height;
    std::vector<float> through(pixels * 3), output(pixels * 3);
    for (size_t p = 0; p < pixels; ++p)
        for (int c = 0; c < 3; ++c) through[3 * p + c] = std::clamp(1.0f - coverage[p * stride], 0.0f, 1.0f);
    request.color = {through.data(), 3};
    request.albedo = request.normal = {};
    request.output = output.data();
    request.outputStride = 3;
    request.settings.hdr = false;
    request.settings.prefilter = false;
    denoiser.Denoise(request);
    constexpr float kNothing = 1.0f / 255.0f;
    for (size_t p = 0; p < pixels; ++p) {
        float& value = coverage[p * stride];
        if (value >= 1.0f) continue;
        const float alpha = 1.0f - (output[3 * p] + output[3 * p + 1] + output[3 * p + 2]) / 3.0f;
        value = value <= 0.0f && alpha < kNothing ? 0.0f : std::clamp(alpha, 0.0f, 1.0f);
    }
}

#if PRISM_HAS_OIDN
namespace {

oidn::Quality OidnQuality(DenoiseQuality quality)
{
    switch (quality) {
    case DenoiseQuality::Fast: return oidn::Quality::Fast;
    case DenoiseQuality::Balanced: return oidn::Quality::Balanced;
    case DenoiseQuality::High: return oidn::Quality::High;
    }
    return oidn::Quality::High;
}

class OidnCpuDenoiser final : public Denoiser {
public:
    OidnCpuDenoiser()
    {
        m_device = oidn::newDevice(oidn::DeviceType::CPU);
        Check("cannot create OIDN's CPU device");
        m_device.commit();
        Check("cannot create OIDN's CPU device");
        m_color = m_device.newFilter("RT");
        Check("cannot create OIDN's RT filter");
    }

    std::string Name() const override { return "OIDN " OIDN_VERSION_STRING " CPU"; }

    void Denoise(DenoiseRequest const& request) override
    {
        std::lock_guard lock(m_mutex);
        const size_t width = request.width, height = request.height;
        if (!width || !height || !request.color.pixels || !request.output || request.color.stride < 3 ||
            request.outputStride < 3)
            throw std::runtime_error("denoise: empty or malformed images");
        // OIDN takes a normal only together with an albedo.
        const bool albedo = request.albedo.pixels != nullptr;
        const bool normal = albedo && request.normal.pixels != nullptr;
        const bool prefilter = request.settings.prefilter && albedo;
        if (request.cancel && request.cancel->load(std::memory_order_relaxed)) throw DenoiseCancelled();
        m_cancel = request.cancel;
        HostImage albedoImage = request.albedo, normalImage = request.normal;
        if (prefilter) {
            // The guides, denoised in place in packed copies (the inputs stay
            // untouched), are then noise-free for the colour filter.
            albedoImage = Prefilter("albedo", request.albedo, width, height, request.settings, &m_albedo);
            if (normal)
                normalImage = Prefilter("normal", request.normal, width, height, request.settings, &m_normal);
        }
        Bind(m_color, "color", request.color, width, height);
        if (albedo) Bind(m_color, "albedo", albedoImage, width, height);
        else m_color.unsetImage("albedo");
        if (normal) Bind(m_color, "normal", normalImage, width, height);
        else m_color.unsetImage("normal");
        m_color.setImage("output", request.output, oidn::Format::Float3, width, height, 0,
                         size_t(request.outputStride) * sizeof(float),
                         size_t(request.outputStride) * sizeof(float) * width);
        m_color.set("hdr", request.settings.hdr);
        m_color.set("cleanAux", prefilter);
        m_color.set("quality", OidnQuality(request.settings.quality));
        m_color.setProgressMonitorFunction(m_cancel ? &Continue : nullptr, this);
        m_color.commit();
        Check("denoise: cannot set up OIDN's filter");
        m_color.execute();
        Check("denoise: OIDN failed");
    }

private:
    // OIDN's progress monitor: false stops the filter (DenoiseRequest::cancel).
    static bool Continue(void* user, double)
    {
        std::atomic<bool> const* cancel = static_cast<OidnCpuDenoiser*>(user)->m_cancel;
        return !(cancel && cancel->load(std::memory_order_relaxed));
    }

    void Check(const char* what)
    {
        const char* message = nullptr;
        const oidn::Error error = m_device.getError(message);
        if (error == oidn::Error::Cancelled) throw DenoiseCancelled();
        if (error != oidn::Error::None)
            throw std::runtime_error(std::string(what) + ": " + (message ? message : "unknown error"));
    }

    static void Bind(oidn::FilterRef& filter, const char* name, HostImage image, size_t width, size_t height)
    {
        const size_t pixelBytes = size_t(image.stride) * sizeof(float);
        filter.setImage(name, const_cast<float*>(image.pixels), oidn::Format::Float3, width, height, 0,
                        pixelBytes, pixelBytes * width);
    }

    HostImage Prefilter(const char* name, HostImage image, size_t width, size_t height,
                        DenoiseSettings const& settings, std::vector<float>* scratch)
    {
        scratch->resize(width * height * 3);
        for (size_t p = 0; p < width * height; ++p)
            for (int c = 0; c < 3; ++c) (*scratch)[3 * p + c] = image.pixels[p * image.stride + c];
        oidn::FilterRef& filter = std::string_view(name) == "albedo" ? m_albedoFilter : m_normalFilter;
        if (!filter) filter = m_device.newFilter("RT");
        filter.setImage(name, scratch->data(), oidn::Format::Float3, width, height);
        filter.setImage("output", scratch->data(), oidn::Format::Float3, width, height);
        filter.set("quality", OidnQuality(settings.quality));
        filter.setProgressMonitorFunction(m_cancel ? &Continue : nullptr, this);
        filter.commit();
        Check("denoise: cannot set up OIDN's prefilter");
        filter.execute();
        Check("denoise: OIDN's prefilter failed");
        return {scratch->data(), 3};
    }

    std::mutex m_mutex;
    oidn::DeviceRef m_device;
    // Filters are kept between calls: committing one again for images of
    // the same size reuses its memory.
    oidn::FilterRef m_color = {}, m_albedoFilter = {}, m_normalFilter = {};
    std::vector<float> m_albedo, m_normal;
    std::atomic<bool> const* m_cancel = nullptr; // the current request's (under m_mutex)
};

} // namespace

namespace {

// OIDN's library as the platform names it, for the error of a missing one.
#if defined(_WIN32)
constexpr char kOidnLibrary[] = "OpenImageDenoise.dll";
#elif defined(__APPLE__)
constexpr char kOidnLibrary[] = "libOpenImageDenoise.2.dylib";
#else
constexpr char kOidnLibrary[] = "libOpenImageDenoise.so.2";
#endif

// Whether OIDN's library is loaded. Windows delay-loads it (this loads it);
// macOS links it weakly (cmake/PrismCore.cmake), so a process that started
// without it has null OIDN symbols, which the dynamic linker's lookup shows
// (a check of the address in code could be folded away by the compiler).
bool OidnLoaded()
{
#if defined(__APPLE__)
    return dlsym(RTLD_DEFAULT, "oidnNewDevice") != nullptr;
#else
    return prism::delay_load::Load(kOidnLibrary);
#endif
}

} // namespace

// The library can be absent (a package that ships it separately): checking
// here makes a session that asks for denoising fail at its creation with the
// reason (SharedCpuDenoiser), not at its first denoise.
bool DenoisingAvailable() { return OidnLoaded(); }

std::shared_ptr<Denoiser> SharedCpuDenoiser(std::string* error)
{
    static std::mutex mutex;
    // Never destroyed. A static destructor of this library runs in its
    // DLL_PROCESS_DETACH, after ExitProcess has killed every other thread:
    // releasing OIDN's device there terminates its oneTBB arena, which can
    // wait forever for a worker that was killed inside it (a hang at exit,
    // docs/denoising.md). The process's exit reclaims the device instead.
    static auto* const shared = new std::shared_ptr<Denoiser>();
    static std::string failure;
    std::lock_guard lock(mutex);
    if (!*shared && failure.empty()) {
        try {
            // Delay-loaded on Windows, weakly linked on macOS (OidnLoaded).
            if (!OidnLoaded()) throw std::runtime_error(std::string("cannot load ") + kOidnLibrary);
            *shared = std::make_shared<OidnCpuDenoiser>();
        } catch (std::exception const& e) {
            failure = e.what();
        }
    }
    if (!*shared && error) *error = failure;
    return *shared;
}

#else

bool DenoisingAvailable() { return false; }

std::shared_ptr<Denoiser> SharedCpuDenoiser(std::string* error)
{
    if (error) *error = "this build has no denoiser (configure with Open Image Denoise; PRISM_ENABLE_OIDN)";
    return nullptr;
}

#endif

bool HasGpuDenoiser(DeviceKind kind)
{
#if PRISM_HAS_VK_OIDN
    if (kind == DeviceKind::Vulkan) return true;
#endif
#if PRISM_HAS_METAL_OIDN
    if (kind == DeviceKind::Metal) return true;
#endif
    (void)kind;
    return false;
}

} // namespace prism::device
