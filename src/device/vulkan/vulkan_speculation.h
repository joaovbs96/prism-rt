// The Vulkan device's speculation while a scene's materials compile: the
// raygen prediction (the raygen shader variant a scene will likely need) and
// the callables compiled for programs announced early (CallableSpeculation).
// Defined in vulkan_speculation.cpp; VulkanDevice::Create makes the device's one.
#pragma once

#include "vulkan_material_calls.h"

#include "core/internal_export.h"
#include "device/gpu/kernel_features.h"
#include "device/gpu/link_unit.h"
#include "material/program/planner.h"
#include "material/program/program_events.h"
#include "scene/varying_emitter_signal.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace prism::device {

// The raygen prediction: the
// raygen shader variant a scene will likely need, decided from what is known
// while its materials load: the programs translated so far (their number,
// media and images) and the renderer's notes (varying_emitter_signal.h:
// varying emitters, material traits, the front end's scene outlook).
struct RaygenPrediction {
    vulkan::ReorderMode reorder = vulkan::ReorderMode::Off;
    uint32_t programs = 0;
    bool varyingEmitters = false, nestedDielectrics = false;
    uint32_t kernelFeatures = gpu::kAllKernelFeatures;
    bool operator==(RaygenPrediction const&) const = default;
};

PRISM_INTERNAL_API RaygenPrediction PredictRaygen(prism::VaryingEmitterSignal::Outlook const& notes, uint32_t programs,
                                                  bool media, bool scattering, bool minLevel, bool reorderSupported);
std::string DescribePrediction(RaygenPrediction const& p);

// Callables compiled while the scene's materials still compile: every program
// announced early (the renderer's ProgramEvents) gets its callable compiled in
// the background once the material set is known to use callables. Shared
// with the listener, which may still run while the device is destroyed.
struct CallableSpeculation {
    std::mutex mutex;
    vulkan::MaterialCallShaders* shaders = nullptr; // null once the device is gone
    prism::material::DeviceMaterialCaps caps;       // the planner's view of the device and settings
    prism::material::PlannerPolicy policy;
    gpu::LinkUnitEstimate estimate;                 // of the programs since the last scene
    std::vector<std::shared_ptr<const gpu::MdlProgramCode>> pending;
    bool active = false;                            // callables are certain: compile as programs come
    std::vector<prism::material::ProgramKey> started; // the programs whose callables were started
    // The raygen prediction (RaygenPrediction): from the programs translated
    // since the device was made and the renderer's notes, compiled once
    // callables are certain and again whenever it changes, until the first
    // scene's preparation (reset) ends it. PRISM_VULKAN_PREDICT_RAYGEN=0
    // turns it off: the raygen shader then compiles with the scene's pipeline.
    std::shared_ptr<prism::VaryingEmitterSignal> notes;
    bool reorderSupported = false;
    bool minLevel = false; // the device's sampler takes a finest level (kFeatureMinLevel)
    bool predicting = true;
    std::unordered_set<std::string> digests;
    bool programMedia = false, programScattering = false;
    // Programs that sample images (of digests).
    size_t imagePrograms = 0;
    std::optional<RaygenPrediction> predicted;

    // Under `mutex`.
    void predict();
    // Under `mutex`: queues the callables of `start` (prefetch only queues the
    // work, so the device cannot go away meanwhile).
    void startCallables(std::vector<std::shared_ptr<const gpu::MdlProgramCode>> const& start);
    void program(std::shared_ptr<const gpu::MdlProgramCode> const& code);
    // The renderer noted something (varying_emitter_signal.h: a varying
    // emitter, a material trait, the scene's outlook): the prediction may change.
    void notesChanged();
    // A scene's preparation starts: later programs belong to the next one,
    // and the prediction ends (the preparation knows the raygen shader).
    // Returns what was speculated for this scene.
    prism::material::SpeculatedSet reset();
};

} // namespace prism::device
