#pragma once

// The input of the texture plan (texture_plan.h) from a scene: its placements,
// and where their materials read the device's images.

#include "core/internal_export.h"
#include "device/gpu/texture_plan.h"

#include <memory>
#include <vector>

class SceneManager;

namespace prism {
class TextureResource;
}

namespace prism::device::gpu {

struct ScenePlanInput {
    TexturePlanInput input; // its arrays belong to the scene and to `tables`
    std::vector<std::unique_ptr<std::vector<uint32_t>>> tables;
};

// `images`: the device's; `stored`: their sizes as the device stores them;
// `pinned`: those that something other than a material reads (domes, lights),
// which stay whole. Valid while the scene is unchanged.
PRISM_INTERNAL_API ScenePlanInput MakeScenePlanInput(
    SceneManager& scene, std::vector<std::shared_ptr<const prism::TextureResource>> const& images,
    std::vector<StreamedImage> const& stored, std::vector<bool> const& pinned);

} // namespace prism::device::gpu
