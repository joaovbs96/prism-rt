#pragma once
// Whether an Execute with a new camera waits for that camera's preview
// (SceneBridge::WaitForPreview), decided from how long previews take.

#include <algorithm>
#include <chrono>

namespace prism::hydra {

class PreviewWaitPolicy {
public:
    using Milliseconds = std::chrono::duration<double, std::milli>;

    // The longest wait, and the slowest previews waited for.
    static constexpr std::chrono::milliseconds kLimit{50};
    // Under this, the host draws the preview before last soon enough, and a
    // wait only costs pictures.
    static constexpr Milliseconds kLowerBound{25.0};
    // How far inside the bounds the time must come before waits begin. They
    // end at the bounds themselves.
    static constexpr Milliseconds kGap{3.0};
    // The longest time that is kept, so that after one far longer preview a few
    // quick ones bring the waits back.
    static constexpr Milliseconds kLongest{60.0};

    // A preview took `time` from the start of its render to its publication.
    void Measured(Milliseconds time)
    {
        time = std::min(time, kLongest);
        // A time over the limit counts at once: waiting for it is in vain.
        _time = !_known || time > kLimit ? time : _time + (time - _time) * kWeight;
        _known = true;
        const Milliseconds inside = _waits ? Milliseconds(0.0) : kGap;
        _waits = _time >= kLowerBound + inside && _time <= kLimit - inside;
    }
    // A wait reached the limit: none until the next measurement.
    void TimedOut()
    {
        _known = false;
        _waits = false;
    }
    bool Waits() const { return _waits; }

private:
    // The share of a new measurement in the smoothed time.
    static constexpr double kWeight = 0.25;
    Milliseconds _time{0.0};
    bool _known = false;
    bool _waits = false;
};

} // namespace prism::hydra
