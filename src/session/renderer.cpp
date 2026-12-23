// The renderer's methods that need devices and sessions: colour, devices,
// capabilities, statistics and session creation.

#include "session_impl.h"
#include "scene/volume_grid.h"

namespace prism {

using namespace session_detail;

Renderer::Renderer() : Renderer(RendererOptions::FromEnvironment()) {}
Renderer::Renderer(RendererOptions const& options) : Renderer(std::make_shared<RendererContext>(options)) {}
Renderer::Renderer(std::shared_ptr<RendererContext> context)
    : m_context(std::move(context)), m_prepared(std::make_shared<detail::PreparedDevice>())
{
    if (!m_context) Throw(ErrorCode::InvalidArgument, "a renderer needs a context");
}

RendererOptions const& Renderer::options() const { return m_context->options(); }

bool finishDeviceTeardowns() { return device::FinishTeardownsAtExit(); }

ColorInfo Renderer::color() const
{
    std::shared_ptr<const color::ColorManagement> color;
    try {
        color = m_context->colorManagement();
    } catch (std::exception const& error) {
        Throw(ErrorCode::InvalidArgument, error.what());
    }
    ColorInfo info;
    info.config = color->config();
    info.configName = color->configName();
    info.workingSpace = color->workingSpace();
    info.outputSpace = info.workingSpace;
    {
        std::string error;
        if (!color->ResolveOutputSpace(color->requested().outputSpace, nullptr, &info.outputSpace, &error))
            Throw(ErrorCode::InvalidArgument, "output space " + error);
    }
    info.display = color->display();
    info.view = color->view();
    return info;
}

std::vector<DeviceInfo> Renderer::devices() const
{
    return device::AvailableDevices(DeviceResources(m_context->options().devices));
}

Capabilities Renderer::capabilities() const
{
    Capabilities capabilities;
    capabilities.denoising = device::DenoisingAvailable();
    capabilities.motionBlur = true;  // the CPU device (always available) and Vulkan blur
    capabilities.volumes = volume::Supported();
    if (!capabilities.denoising) device::SharedCpuDenoiser(&capabilities.denoisingNote);
    return capabilities;
}

RendererStats Renderer::stats() const
{
    const auto textures = m_context->textures()->stats();
    RendererStats stats;
    stats.texturePrepareCalls = textures.prepareCalls;
    stats.textureMemoryCacheHits = textures.memoryCacheHits;
    stats.textureDiskCacheHits = textures.diskCacheHits;
    stats.textureSourceBytesHashed = textures.sourceBytesHashed;
    stats.texturePreparationNanoseconds = textures.preparationNanoseconds;
    stats.textureTileBytesRead = textures.tileBytesRead;
    stats.textureNativeTileBytesRead = textures.nativeTileBytesRead;
    return stats;
}

Session Renderer::createSession(Scene const& scene, SessionOptions const& options) const
{
    return detail::SessionAccess::createWithDevice(m_context, scene, options, [&](std::string* note) {
        if (auto prepared = m_prepared->take(options.device)) {
            *note = std::move(prepared->note);
            return std::move(prepared->device);
        }
        return std::shared_ptr<device::RenderDevice>(
            device::CreateDevice(options.device, m_context->deviceOptions(), note));
    });
}

void Renderer::prepareDevice(DevicePreference device, RenderSettings const& settings) const
{
    m_prepared->prepare(m_context, device, settings);
}

Session detail::SessionAccess::createWithDevice(
    std::shared_ptr<RendererContext> context, Scene const& scene, SessionOptions const& options,
    std::function<std::shared_ptr<device::RenderDevice>(std::string* note)> const& device)
{
    Check(&detail::SceneAccess::context(scene) == context.get(), "the scene belongs to another renderer");
    Validate(options.settings);
    for (Aov aov : options.aovs) KindOf(aov);
    auto impl = std::make_shared<Session::Impl>(context, scene, options);
    std::string note;
    impl->device = device(&note);
    impl->info = impl->device->Info();
    if (!options.allowFallback && options.device != DevicePreference::Auto && options.device != DevicePreference::Cpu)
        impl->device->RequireDevice();
    if (!note.empty() && !options.allowFallback && options.device != DevicePreference::Auto &&
        options.device != DevicePreference::Cpu)
    {
        // The note says the CPU device is used, which it is not here.
        constexpr std::string_view fallback = "; using the CPU device";
        if (note.ends_with(fallback)) note.resize(note.size() - fallback.size());
        Throw(ErrorCode::Unsupported, "the " + std::string(device::ToString(options.device)) +
                                          " device was requested: " + note);
    }
    if (!note.empty()) context->logger().warnOnce("device", "device-fallback:" + note, note);
    impl->note = std::move(note);
    return Session(std::move(impl));
}

} // namespace prism
