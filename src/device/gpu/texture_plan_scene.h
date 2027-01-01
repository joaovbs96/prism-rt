#pragma once

// The input of the texture plan (texture_plan.h) from a scene: its placements,
// and where their materials read the device's images.

#include "core/internal_export.h"
#include "device/gpu/texture_plan.h"
#include "texture/gpu_file.h"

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
// `pinned`: those that keep their resolution (domes). Images no material reads
// stay whole. Valid while the scene is unchanged.
PRISM_INTERNAL_API ScenePlanInput MakeScenePlanInput(
    SceneManager& scene, std::vector<std::shared_ptr<const prism::TextureResource>> const& images,
    std::vector<StreamedImage> const& stored, std::vector<bool> const& pinned);

// A device's images, one entry each: how it stores them, which keep their
// resolution, the finest level it may load (a largest texture side, a limit on
// their size; empty: 0) and the finest one it holds (kNoRequest: none; empty: none
// of any).
struct DeviceImages {
    std::vector<StreamedImage> stored;
    std::vector<bool> pinned;
    std::vector<uint32_t> limit;
    std::vector<uint32_t> loaded;
};

// The entry of `stored` for an image of `component` texels (three channels take
// four). Its tail is the finest level of at most 128 texels on a side.
PRISM_INTERNAL_API StreamedImage StoredImage(prism::TextureResource const& image, gpu_texture::Component component);

struct SceneTextureLevels {
    std::vector<uint32_t> finest; // per image: the finest level to load
    uint64_t bytes = 0;
    bool planned = false;   // from the camera
    uint32_t halved = 0;    // images halved for the budget, without a plan
    uint32_t belowNeed = 0; // planned coarser than the view needs (budget)
};

// The levels a device loads: every image whole when that fits `budget` bytes.
// Otherwise the levels `camera` needs, or without a camera or with the scene's
// textureStreaming off, whole images, the largest halved until they fit.
PRISM_INTERNAL_API SceneTextureLevels ChooseTextureLevels(
    SceneManager& scene, std::vector<std::shared_ptr<const prism::TextureResource>> const& images,
    DeviceImages const& device, PlanCamera const* camera, uint64_t budget);

} // namespace prism::device::gpu
