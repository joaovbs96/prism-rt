#pragma once

// Records when each stage of an interactive picture ran (PRISM_FRAME_TIMELINE=<file>), on the clock
// Python reads with time.perf_counter_ns(). Off, a stamp costs one cached flag test.

#include "internal_export.h"

#include <cstdint>

namespace prism::frame_timeline {

// The stages (docs/hydra_internals.md). Values are bytes, pixels (width in the
// upper half, height in the lower) or a sample index.
enum class Event : uint16_t {
    Camera,    // instant: the camera changed (value: pixels)
    Stop,      // the scene update waits for the render to stop
    Preview,   // a reduced picture, traced and published (value: its pixels)
    Pass,      // a full-resolution pass, until its publication (value: sample index)
    Trace,     // the device traces (card: the card's own time)
    Readback,  // the traced picture is copied to host memory (value: bytes)
    Filter,    // the preview's edge-aware filter
    Denoise,   // the denoiser
    Film,      // a pass is added to the accumulated picture
    Publish,   // pixels are stored in the render buffers (value: bytes)
    Tiles,     // a part of a pass is offered to the viewport (value: tiles)
    Execute,   // the delegate's render pass inside the host's draw
    Wait,      // a map waits for the buffer
    Upload,    // from the mapped pixels to their copy on the host's card (value: bytes)
    Served,    // instant: the host drew this picture (value: components)
    Input,     // instant, recorded by a host: a new camera (value: its index)
    Draw,      // recorded by a host: its draw call
    Shown,     // instant, recorded by a host: the draw reached the screen
    Count
};

// What a thread works on: a picture (one per preview, pass and denoise job;
// 0: none) and the camera revision it shows (0: unknown).
struct Labels {
    uint32_t picture = 0;
    uint32_t view = 0;
};

PRISM_INTERNAL_API bool Enabled();
// Nanoseconds: QueryPerformanceCounter, CLOCK_MONOTONIC, mach_absolute_time.
PRISM_INTERNAL_API int64_t Now();
// A raw value of that clock, in nanoseconds.
PRISM_INTERNAL_API int64_t FromTicks(uint64_t ticks);
PRISM_INTERNAL_API uint32_t NewPicture();
PRISM_INTERNAL_API Labels Current();
PRISM_INTERNAL_API void SetCurrent(Labels labels);
// One stage from `start` to `end`, under the thread's labels.
PRISM_INTERNAL_API void Record(Event event, int64_t start, int64_t end, uint64_t value = 0);
PRISM_INTERNAL_API void Record(Event event, int64_t start, int64_t end, uint64_t value, Labels labels);
// The card's own time of a stage: `error` bounds how far `start` may be off.
PRISM_INTERNAL_API void RecordCard(Event event, int64_t start, int64_t duration, int64_t error);
// Appends what the threads recorded to the file.
PRISM_INTERNAL_API void Flush();

inline void Mark(Event event, uint64_t value, Labels labels)
{
    if (!Enabled()) return;
    const int64_t now = Now();
    Record(event, now, now, value, labels);
}

inline uint64_t Pixels(uint32_t width, uint32_t height) { return uint64_t(width) << 32 | height; }

// Sets the thread's labels for a scope.
class LabelScope {
public:
    explicit LabelScope(Labels labels) : m_enabled(Enabled())
    {
        if (!m_enabled) return;
        m_previous = Current();
        SetCurrent(labels);
    }
    ~LabelScope() { if (m_enabled) SetCurrent(m_previous); }
    LabelScope(LabelScope const&) = delete;
    LabelScope& operator=(LabelScope const&) = delete;

private:
    bool m_enabled;
    Labels m_previous;
};

// A new picture of the thread's current view.
class PictureScope : public LabelScope {
public:
    PictureScope() : LabelScope(Enabled() ? Labels{NewPicture(), Current().view} : Labels{}) {}
};

// One stage, from the construction to Finish or the destruction.
class Scope {
public:
    explicit Scope(Event event, uint64_t value = 0)
        : m_event(event), m_active(Enabled()), m_value(value), m_start(m_active ? Now() : 0) {}
    ~Scope() { Finish(); }
    bool Active() const { return m_active; }
    void SetValue(uint64_t value) { m_value = value; }
    void Add(uint64_t value) { m_value += value; }
    void Finish()
    {
        if (m_active) Record(m_event, m_start, Now(), m_value);
        m_active = false;
    }
    // Leaves the stage out.
    void Cancel() { m_active = false; }
    Scope(Scope const&) = delete;
    Scope& operator=(Scope const&) = delete;

private:
    Event m_event;
    bool m_active;
    uint64_t m_value;
    int64_t m_start;
};

} // namespace prism::frame_timeline
