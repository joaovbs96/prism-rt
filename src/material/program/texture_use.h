#pragma once

// How a material reads one of its images, for a device that chooses how much
// of it to load before rendering (device/gpu/texture_plan.h).

#include <array>
#include <memory>

namespace prism {

class TextureResource;

struct TextureUse {
    enum class Kind {
        Mapped,   // at a fixed linear map of the texture coordinates, filtered by the footprint
        Finest,   // read at its finest level: a cutout, a single texel
        Unknown,  // at other coordinates
        Unseen,   // by none of the probes: a default its material replaced, or read under a condition
    };
    std::shared_ptr<const TextureResource> image;
    Kind kind = Kind::Unknown;
    // Mapped: s = map[0] u + map[1] v + map[2], t = map[3] u + map[4] v + map[5].
    // An image read through several maps has a use for each.
    std::array<float, 6> map{1, 0, 0, 0, 1, 0};
    // A UDIM tile: read where floor(s), floor(t) are these.
    bool tiled = false;
    int tileU = 0, tileV = 0;
};

} // namespace prism
