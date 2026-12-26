#pragma once

// Whether a graphics driver copies the device's pictures (device/card_picture.h) into a viewport's
// textures: some import memory without an error, and then copy nothing or an earlier picture.

#include "device/card_picture.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <tuple>

namespace prism::hydra {

// The checks of one imported memory: its first two pictures, as a driver may keep the first.
class CardCopyCheck final {
public:
    bool Due() const { return _left > 0 && _looks < kMostLooks; }
    bool Fresh() const { return _looks == 0; }
    // A copy held its samples. One with the colour or the depth of the picture before does not
    // count, a few times over: it would look the same if the driver had kept that picture.
    void Passed(prism::device::CardSamples const &samples)
    {
        ++_looks;
        if (_last && (_last->colour == samples.colour || _last->depth == samples.depth)) return;
        --_left;
        _last = samples;
    }

    // What the textures hold before a checked copy: no picture has it at a sample.
    static constexpr float kNoColour = -1e30f;
    static float NoDepth(prism::device::CardSamples const &samples)
    {
        // Among one more candidate than there are samples, one is far from all of them.
        constexpr size_t candidates = std::tuple_size_v<decltype(samples.depth)> + 1;
        for (size_t i = 0;; ++i) {
            const float depth = (float(i) + 0.5f) / float(candidates);
            if (i + 1 == candidates || std::none_of(samples.depth.begin(), samples.depth.end(),
                    [&](float d) { return std::abs(d - depth) < 0.4f / float(candidates); })) return depth;
        }
    }
    // Whether the copied values are those of the picture; `depth`: OpenGL and Metal clamp it.
    static bool Holds(std::span<float const> picture, std::span<float const> copied, bool depth)
    {
        return std::equal(picture.begin(), picture.end(), copied.begin(), copied.end(), [&](float a, float b) {
            if (depth) a = std::clamp(a, 0.0f, 1.0f);
            return a == b || (std::isnan(a) && std::isnan(b)) || std::abs(a - b) <= 1e-6f * std::max(1.0f, std::abs(a));
        });
    }

private:
    static constexpr int kMostLooks = 8;
    int _left = 2, _looks = 0;
    std::optional<prism::device::CardSamples> _last;
};

} // namespace prism::hydra
