#pragma once

// Render devices created on a thread of their own: a session's, and the one
// Renderer::prepareDevice starts before the scene loads.

#include <prism/session.h>

#include "core/internal_export.h"
#include "device/device.h"
#include "renderer/renderer_context.h"

#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace prism::detail {

struct CreatedDevice {
    std::shared_ptr<device::RenderDevice> device;
    std::string note; // why it is not the preferred one
};

// Creates the device on another thread. reportPhase: it ends the progress phase its caller began.
std::future<CreatedDevice> StartDeviceCreation(std::shared_ptr<RendererContext> context,
                                               device::DevicePreference preference, bool reportPhase = false);
// Drops a creation no session takes, without waiting for it: one still
// running (driver calls such as vkCreateDevice that cannot be stopped) ends
// on a teardown thread. cancel: its device's own compiles stop first.
void ReleaseDeviceCreation(std::future<CreatedDevice> creation, bool cancel);

class PRISM_INTERNAL_API PreparedDevice {
public:
    ~PreparedDevice();
    void prepare(std::shared_ptr<RendererContext> const& context, device::DevicePreference preference,
                 RenderSettings const& settings);
    // The prepared device of `preference`, waited for; none when there is
    // none. Throws what its creation threw.
    std::optional<CreatedDevice> take(device::DevicePreference preference);

private:
    std::mutex m_mutex;
    std::future<CreatedDevice> m_creation;
    device::DevicePreference m_preference = device::DevicePreference::Auto;
};

} // namespace prism::detail
