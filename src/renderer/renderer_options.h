#pragma once

// The renderer's options are public (include/prism/options.h); this header
// adds what the renderer context hands its devices besides them.

#include "core/internal_export.h"
#include "prism/options.h"
#include "color/color_management.h"
#include "logger.h"

#include <memory>

namespace prism {

// The cache policy's settings from the environment (cache::kPolicySettings;
// the other Limits fields stay at their defaults), read once: the defaults of
// the Hydra render settings, whose host values override them.
PRISM_INTERNAL_API Limits const& CachePolicyFromEnvironment();

class Progress;
class TextureService;
class VaryingEmitterSignal;
namespace material {
class ProgramEvents;
}

// DeviceOptions with the renderer's services (RendererContext::
// deviceOptions), for CreateDevice and AvailableDevices.
struct DeviceResources : DeviceOptions {
    DeviceResources() = default;
    // Implicit: callers with only the public options get no services.
    DeviceResources(DeviceOptions const& options) : DeviceOptions(options) {}

    // The renderer's texture service; null: the runtime's
    // (TextureService::Acquire()).
    std::shared_ptr<TextureService> textures;
    // The renderer's progress model and logger, and its notes of the scene
    // it loads (varying emitters, material traits, the scene's outlook: the
    // Vulkan device predicts its raygen shader from them); null: none, and
    // the calling thread's logger.
    Progress* progress = nullptr;
    Logger const* logger = nullptr;
    std::shared_ptr<VaryingEmitterSignal> varyingEmitters;
    // The renderer's program announcements (the Vulkan device's callable
    // speculation and raygen prediction listen); null: none.
    std::shared_ptr<material::ProgramEvents> programEvents;
    // Owns `progress` and `logger` (the renderer context): a GPU device that
    // finishes its destruction on a teardown thread (device_teardown.h)
    // holds it until then. Null: the device is destroyed where it is dropped.
    std::shared_ptr<const void> owner;
    // Whether a Vulkan device may be a software one
    // (device::TakesSoftwareVulkan, set by CreateDevice).
    bool softwareVulkan = true;
};

} // namespace prism
