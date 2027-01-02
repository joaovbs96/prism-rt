#include "renderer_context.h"

#include "cache/cache.h"
#include "cache/trim_engine.h"
#include "material/materialx/repairs/registry.h"
#include "material/program/program_events.h"
#include "texture/texture_service.h"

#include <embree4/rtcore.h>
#include <tbb/global_control.h>

#include <atomic>
#include <cstdlib>
#include <stdexcept>
#include <string_view>

namespace prism {

namespace {
// Renderer contexts alive in this process: the last one closing starts a
// background trim (src/cache/trim_engine.h).
std::atomic<int> gLiveContexts{0};
} // namespace

RendererContext::RendererContext(RendererOptions options)
    : m_options(std::move(options)), m_sssFallback(m_options.materials.sssFallback),
      m_logger(m_options.log, m_options.logLevel, m_options.debugCategories),
      m_programEvents(std::make_shared<material::ProgramEvents>())
{
    // Before the runtime and the caches start workers.
    if (m_options.limits.threads)
        m_threadLimit = std::make_shared<tbb::global_control>(tbb::global_control::max_allowed_parallelism,
                                                              m_options.limits.threads);
    Runtime::Instance().Configure(m_options);
    // The cache folders are left alone until the first cache use (cache.h,
    // "First use").
    if (!m_options.cacheEnabled) setCacheEnabled(false);
    setMaterialxRepairs(m_options.materials.materialxRepairs);
    if (!color::ParseUntaggedColorPolicy(m_options.materials.untaggedColors, &m_untaggedColors))
        m_logger.warning("materials", "untagged colours must be lin_rec709 or working, not '" +
                                          m_options.materials.untaggedColors + "'; using " +
                                          std::string(color::UntaggedColorPolicyName(m_untaggedColors)));
    if (!materials::ParseMediaUnits(m_options.materials.mediaUnits, &m_mediaUnits))
        m_logger.warning("materials", "media units must be scene or auto, not '" + m_options.materials.mediaUnits +
                                          "'; using " + std::string(materials::MediaUnitsName(m_mediaUnits)));
    gLiveContexts.fetch_add(1, std::memory_order_acq_rel);
}

RendererContext::~RendererContext()
{
    Runtime::Instance().SetCacheOff(this, false);
    if (m_embree) rtcReleaseDevice(m_embree);
    if (gLiveContexts.fetch_sub(1, std::memory_order_acq_rel) == 1) cache::LastRendererClosed();
}

RTCDevice& RendererContext::embreeDevice() const
{
    std::lock_guard lock(m_mutex);
    if (!m_embree) {
        m_embree = rtcNewDevice(nullptr);
        if (!m_embree) throw std::runtime_error("Cannot create Embree device");
    }
    return m_embree;
}

std::shared_ptr<const color::ColorManagement> RendererContext::colorManagement() const
{
    std::lock_guard lock(m_mutex);
    if (!m_color) m_color = color::ColorManagement::Create(m_options.color);
    return m_color;
}

std::shared_ptr<const color::ColorManagement> RendererContext::setColor(color::Options const& options, bool view)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_color && m_color->requested() == options) return m_color;
    }
    auto created = color::ColorManagement::Create(options, view);
    std::lock_guard lock(m_mutex);
    m_color = std::move(created);
    return m_color;
}

std::shared_ptr<const color::ColorManagement> RendererContext::setColorOrFallback(
    color::Options const& options, bool view, std::function<void(std::string const&)> const& warn,
    std::function<void(std::string const&)> const& info)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_color && m_color->requested() == options) return m_color;
    }
    auto created = color::ColorManagement::CreateOrFallback(options, view, warn, info);
    std::lock_guard lock(m_mutex);
    m_color = std::move(created);
    return m_color;
}

bool RendererContext::cacheEnabled() const
{
    std::lock_guard lock(m_mutex);
    return m_cacheEnabled;
}

void RendererContext::setCacheEnabled(bool enabled)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_cacheEnabled == enabled) return;
        m_cacheEnabled = enabled;
    }
    Runtime::Instance().SetCacheOff(this, !enabled);
    if (!enabled)
        m_logger.warning("cache", "the persistent caches are off: nothing is read from or written to them; this "
                                  "run's files go to a temporary folder that is removed at exit (docs/caches.md)");
}

bool RendererContext::sssFallback() const
{
    std::lock_guard lock(m_mutex);
    return m_sssFallback;
}

void RendererContext::setSssFallback(bool enabled)
{
    std::lock_guard lock(m_mutex);
    m_sssFallback = enabled;
}

std::string RendererContext::materialxRepairs() const
{
    std::lock_guard lock(m_mutex);
    return m_materialxRepairs;
}

std::string RendererContext::setMaterialxRepairs(std::string const& spec)
{
    std::vector<std::string> warnings;
    const std::string canonical = MaterialXRepairs::Parse(spec, &warnings).spec();
    for (auto const& warning : warnings) m_logger.warning("materials", warning);
    std::lock_guard lock(m_mutex);
    m_materialxRepairs = canonical;
    return canonical;
}

color::UntaggedColorPolicy RendererContext::untaggedColors() const
{
    std::lock_guard lock(m_mutex);
    return m_untaggedColors;
}

void RendererContext::setUntaggedColors(color::UntaggedColorPolicy policy)
{
    std::lock_guard lock(m_mutex);
    m_untaggedColors = policy;
}

materials::MediaUnits RendererContext::mediaUnits() const
{
    std::lock_guard lock(m_mutex);
    return m_mediaUnits;
}

void RendererContext::setMediaUnits(materials::MediaUnits units)
{
    std::lock_guard lock(m_mutex);
    m_mediaUnits = units;
}

std::shared_ptr<TextureService> RendererContext::textures() const
{
    std::lock_guard lock(m_mutex);
    if (!m_textures) m_textures = TextureService::Acquire(TextureServiceOptions::For(m_options));
    return m_textures;
}

DeviceResources RendererContext::deviceOptions() const
{
    DeviceResources devices(m_options.devices);
    devices.textures = textures();
    devices.progress = &m_progress;
    devices.logger = &m_logger;
    devices.varyingEmitters = m_varyingEmitters;
    devices.programEvents = m_programEvents;
    // Null for a context not owned by a shared_ptr.
    devices.owner = weak_from_this().lock();
    return devices;
}

MaterialSettings RendererContext::materialSettings() const
{
    MaterialSettings settings;
    settings.color = colorManagement();
    settings.cacheDirectory = cache::Root();
    settings.sssFallback = sssFallback();
    settings.materialxRepairs = materialxRepairs();
    settings.untaggedColors = untaggedColors();
    settings.mediaUnits = mediaUnits();
    settings.generationCache = m_options.materials.generationCache;
    settings.mdlResourceMode = m_options.materials.mdlResourceMode;
    settings.progress = &m_progress;
    settings.logger = &m_logger;
    settings.varyingEmitters = m_varyingEmitters;
    settings.programEvents = m_programEvents;
    return settings;
}

} // namespace prism
