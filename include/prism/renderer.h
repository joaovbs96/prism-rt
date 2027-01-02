#pragma once

// The public renderer context (docs/sdk.md): colour
// management, the material system, textures, the Embree device, logging and
// progress of one renderer. Several renderers per process are allowed; the
// MDL SDK and content-addressed caches are shared by the process.

#include "options.h"
#include "scene.h"
#include "session.h"
#include "settings.h"

#include <memory>
#include <string>
#include <vector>

namespace prism {

class RendererContext;

namespace detail { class PreparedDevice; }

// The colour management everything this renderer loads converts into.
struct ColorInfo {
    std::string config;        // the OCIO config loaded (path or URI)
    std::string configName;
    std::string workingSpace;  // OCIO name of the working space
    std::string display, view; // of 8-bit outputs
    std::string outputSpace;   // OCIO name of the EXR output space (the working space when none is asked)
};

struct Capabilities {
    // The build has a denoiser (OIDN); otherwise denoisingNote says why not.
    bool denoising = false;
    std::string denoisingNote;
    // Some device of this renderer renders motion blur (the CPU device;
    // DeviceInfo::motionBlur says which).
    bool motionBlur = false;
    // The build reads volume grids (OpenVDB files, dense grids) and some
    // device of this renderer renders them (the CPU device;
    // DeviceInfo::volumes says which); otherwise a volume is an Error
    // diagnostic at commit and is not rendered.
    bool volumes = false;
};

// Texture counters of the renderer's texture service.
struct RendererStats {
    uint64_t texturePrepareCalls = 0;
    uint64_t textureMemoryCacheHits = 0;
    uint64_t textureDiskCacheHits = 0;
    uint64_t textureSourceBytesHashed = 0;
    uint64_t texturePreparationNanoseconds = 0;  // summed over workers
    // Texel bytes of prepared-texture tiles read for lookups (as decoded),
    // and the native sampler's part of them (TextureOptions::nativeSampler).
    uint64_t textureTileBytesRead = 0;
    uint64_t textureNativeTileBytesRead = 0;
};

class PRISM_API Renderer {
public:
    // The front ends' defaults: options from the environment (OCIO, PRISM_*).
    Renderer();
    explicit Renderer(RendererOptions const& options);
    // A renderer around an existing internal context (front ends in this
    // repository that create one themselves).
    explicit Renderer(std::shared_ptr<RendererContext> context);

    RendererOptions const& options() const;
    // Throws Error(InvalidArgument) when the colour options are unusable.
    ColorInfo color() const;
    // Devices this build and machine can create (not disabled by the
    // options), the CPU last.
    std::vector<DeviceInfo> devices() const;
    Capabilities capabilities() const;
    RendererStats stats() const;

    // A scene of this renderer; it keeps the renderer alive.
    Scene createScene(SceneOptions const& options = {}) const;
    // A session rendering `scene` (of this renderer); it creates the device
    // and keeps the scene and the renderer alive.
    Session createSession(Scene const& scene, SessionOptions const& options = {}) const;
    // Starts creating the device of a later session, and returns at once.
    // Called before the scene loads, it lets a GPU device compile shaders
    // while the materials load; images are unchanged. The next createSession
    // with the same device preference takes it (errors and fallbacks are
    // reported there), once; another preference replaces it. `settings`: the
    // session's, a hint of the shaders it needs. The CPU device needs no
    // preparation: the call then only drops an unused device.
    void prepareDevice(DevicePreference device, RenderSettings const& settings = {}) const;

    std::shared_ptr<RendererContext> const& context() const noexcept { return m_context; }

private:
    std::shared_ptr<RendererContext> m_context;
    // Shared by the copies of the renderer.
    std::shared_ptr<detail::PreparedDevice> m_prepared;
};

// GPU devices finish their destruction on a thread of their own, so dropping
// a Session (or a Renderer) never waits for the GPU or a driver compile.
// A program calls this before
// it exits: later destructions run where they happen, and running ones are
// waited for (at most PRISM_GPU_TEARDOWN_EXIT_SECONDS, default 60). False
// when one still runs; it then ends with the process.
PRISM_API bool finishDeviceTeardowns();

} // namespace prism
