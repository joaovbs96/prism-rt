#pragma once

// The internal renderer context: what used to
// be process-wide state of one renderer. Creating one configures the process
// runtime (runtime.h) with its options. The front ends create one (the CLI
// per run, the Hydra delegate per render delegate) and pass it, or what they
// need of it, to the loaders, services and devices. It is the implementation
// behind the public prism::Renderer.

#include "core/internal_export.h"
#include "core/progress.h"
#include "scene/varying_emitter_signal.h"
#include "logger.h"
#include "material_settings.h"
#include "renderer_options.h"
#include "runtime.h"

#include <embree4/rtcore_device.h>

#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace prism {

class PRISM_INTERNAL_API RendererContext : public std::enable_shared_from_this<RendererContext> {
public:
    explicit RendererContext(RendererOptions options);
    ~RendererContext();
    RendererContext(RendererContext const&) = delete;
    RendererContext& operator=(RendererContext const&) = delete;

    RendererOptions const& options() const noexcept { return m_options; }

    // The colour management everything this renderer loads converts into,
    // created from options().color on first use. Scenes keep the one they
    // were loaded with (SceneManager::colorManagement).
    std::shared_ptr<const color::ColorManagement> colorManagement() const;
    // Makes the colour management of `options` current, unless the current
    // one was made from the same options, and returns it. What was loaded
    // before keeps its colour management: callers reload it (the Hydra
    // delegate rebuilds its scene). Throws std::runtime_error for unusable
    // options and keeps the current one. Without `view` no view processor
    // is built (ColorManagement::Create).
    std::shared_ptr<const color::ColorManagement> setColor(color::Options const& options, bool view = true);
    // Like setColor, but never throws: unusable options warn through `warn`
    // and fall back, and what is no failure goes to `info`
    // (ColorManagement::CreateOrFallback). For hosts an exception must not
    // reach (the Hydra delegate).
    std::shared_ptr<const color::ColorManagement> setColorOrFallback(
        color::Options const& options, bool view, std::function<void(std::string const&)> const& warn,
        std::function<void(std::string const&)> const& info = {});

    // Whether subsurface scattering renders its diffuse lobe (initially
    // options().materials.sssFallback; the Hydra delegate's prism:materials:sssFallback
    // changes it). Materials compiled before keep theirs.
    bool sssFallback() const;
    void setSssFallback(bool enabled);

    // The MaterialX repairs materials compile with, as a canonical spec
    // (MaterialXRepairs::spec; initially options().materials.materialxRepairs,
    // the Hydra delegate's prism:materials:materialxRepairs changes it).
    // setMaterialxRepairs parses `spec` and warns about unknown names; it
    // returns the canonical spec. Materials compiled before keep theirs.
    std::string materialxRepairs() const;
    std::string setMaterialxRepairs(std::string const& spec);

    // What untagged colours are read as (initially
    // options().materials.untaggedColors, parsed: an unknown value warns and
    // takes the default; the Hydra delegate's prism:materials:untaggedColors
    // changes it). Materials and display colours read before keep theirs.
    color::UntaggedColorPolicy untaggedColors() const;
    void setUntaggedColors(color::UntaggedColorPolicy policy);

    // How media lengths and coefficients are read (initially
    // options().materials.mediaUnits, parsed: an unknown value warns and takes
    // the default; the Hydra delegate's prism:materials:mediaUnits changes
    // it). Materials compiled before keep theirs; scenes apply the scene's
    // metres per unit at their next commit only in auto mode.
    materials::MediaUnits mediaUnits() const;
    void setMediaUnits(materials::MediaUnits units);

    // Whether this renderer uses the persistent caches (initially
    // options().cacheEnabled; the Hydra delegate's prism:device:cacheEnabled
    // changes it). The caches are on only while every renderer of the
    // process asks for them (Runtime::SetCacheOff); turning them off warns
    // once.
    bool cacheEnabled() const;
    void setCacheEnabled(bool enabled);

    // The current colour management and material options, for loaders and
    // the material service.
    MaterialSettings materialSettings() const;

    // This renderer's texture service (TextureService::Acquire of its
    // options: renderers with the same options share one), created on first
    // use and held while the context lives.
    std::shared_ptr<TextureService> textures() const;
    // options().devices with the texture service, the progress model, the
    // logger and the varying-emission note, for CreateDevice.
    DeviceResources deviceOptions() const;

    // The renderer's diagnostics (options().log, logLevel, debugCategories):
    // its warnings deduplicate per renderer. Bind it (logging::Bind) on the
    // threads that work for the renderer.
    Logger const& logger() const noexcept { return m_logger; }
    // The renderer's load and preparation progress (services and devices
    // report to it; hosts poll it).
    Progress& progress() noexcept { return m_progress; }
    // Notes of materials of varying emission (MaterialSettings, DeviceOptions).
    std::shared_ptr<VaryingEmitterSignal> const& varyingEmitters() const noexcept { return m_varyingEmitters; }
    // Announcements of the GPU programs this renderer's materials will use
    // (MaterialSettings, DeviceOptions).
    std::shared_ptr<material::ProgramEvents> const& programEvents() const noexcept { return m_programEvents; }
    // The renderer's Embree device, created on first use (its scenes'
    // acceleration structures). Throws std::runtime_error if Embree fails.
    RTCDevice& embreeDevice() const;

private:
    RendererOptions m_options;
    mutable std::mutex m_mutex;
    mutable std::shared_ptr<const color::ColorManagement> m_color;
    mutable std::shared_ptr<TextureService> m_textures;
    bool m_sssFallback = false;
    std::string m_materialxRepairs = "all";
    color::UntaggedColorPolicy m_untaggedColors = color::kDefaultUntaggedColorPolicy;
    materials::MediaUnits m_mediaUnits = materials::kDefaultMediaUnits;
    bool m_cacheEnabled = true;
    Logger m_logger;
    mutable Progress m_progress;
    std::shared_ptr<VaryingEmitterSignal> m_varyingEmitters = std::make_shared<VaryingEmitterSignal>();
    std::shared_ptr<material::ProgramEvents> m_programEvents;
    mutable RTCDevice m_embree = nullptr;
    // Limits::threads: a tbb::global_control for this renderer's lifetime.
    std::shared_ptr<void> m_threadLimit;
};

} // namespace prism
