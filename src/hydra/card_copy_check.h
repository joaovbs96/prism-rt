#pragma once

// Whether a graphics driver copies the device's pictures (device/card_picture.h) into a viewport's
// textures: some import memory without an error, and then copy nothing or an earlier picture.

#include "device/card_picture.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <span>
#include <tuple>

namespace prism::hydra {

// The checks of one imported memory: its first two pictures, as a driver may keep the first, and
// while those have the same colour or depth, the next one in it that differs.
class CardCopyCheck final {
public:
    // Before a copy: whether to check it. `depth`: whether it copies the depth too.
    bool Due(prism::device::CardSamples const &samples, bool depth) const
    {
        return _colour.Due(samples.colour, false) || (depth && _depth.Due(samples.depth, true));
    }
    bool Fresh() const { return _colour.looks == 0; }
    // The checked copy held its samples.
    void Passed(prism::device::CardSamples const &samples, bool depth)
    {
        _colour.Passed(samples.colour, false);
        if (depth) _depth.Passed(samples.depth, true);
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
    // Whether two pictures have the same values; `depth`: OpenGL and Metal may clamp it.
    static bool Holds(std::span<float const> picture, std::span<float const> copied, bool depth)
    {
        return std::equal(picture.begin(), picture.end(), copied.begin(), copied.end(), [&](float a, float b) {
            if (depth) a = std::clamp(a, 0.0f, 1.0f), b = std::clamp(b, 0.0f, 1.0f);
            return a == b || (std::isnan(a) && std::isnan(b)) || std::abs(a - b) <= 1e-6f * std::max(1.0f, std::abs(a));
        });
    }

private:
    template <typename Values>
    struct Part {
        Values last{};
        int looks = 0;
        bool changed = false; // a checked picture differed from the one before it in this memory
        bool Due(Values const &now, bool depth) const { return looks < 2 || (!changed && !Holds(last, now, depth)); }
        void Passed(Values const &now, bool depth)
        {
            changed = changed || (looks++ > 0 && !Holds(last, now, depth));
            last = now;
        }
    };
    Part<decltype(prism::device::CardSamples::colour)> _colour;
    Part<decltype(prism::device::CardSamples::depth)> _depth;
};

// Checked copies that the card had not ended in time. One says nothing about the driver: the card
// may be busy with another program. Several in a row would hold the viewport up again and again.
class LateCopies final {
public:
    // How long a viewport waits for a checked copy.
    static constexpr std::chrono::milliseconds kLimit{100};
    static constexpr int kInARow = 3;
    // Notes a late copy; true when it is the last one to try.
    bool Late() { return ++_count >= kInARow; }
    void InTime() { _count = 0; }

private:
    int _count = 0;
};

} // namespace prism::hydra
