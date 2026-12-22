#pragma once

// Common types of the public PrismRT API (docs/sdk.md).
// Standard library and PrismRT types only.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "export.h"

// The renderer's own math types (std-only).
#include "prism/math/float2.h"
#include "prism/math/float3.h"
#include "prism/math/float4.h"
#include "prism/math/matrix4d.h"

namespace prism {

// Float2, Float3, Float4, Color3 and Color4 are declared in prism/math/.

// prism::Matrix4d (prism/math/matrix4d.h) follows USD's GfMatrix4d: row vectors
// (p' = p * M), m[row][column], translation in row 3. Transforms in the API
// are local-to-world matrices in that layout.

// Errors of the API (errors are exceptions).
enum class ErrorCode { InvalidArgument, InvalidHandle, NotFound, Unsupported, DeviceLost, OutOfMemory, Cancelled, Internal };

// Exported with its vtable and type information (the out-of-line destructor
// anchors them in the core), so a client's catch (prism::Error const&)
// matches what the library throws.
class PRISM_API Error : public std::runtime_error {
public:
    Error(ErrorCode code, std::string const& message) : std::runtime_error(message), m_code(code) {}
    Error(Error const&) = default;
    Error& operator=(Error const&) = default;
    ~Error() override;
    ErrorCode code() const noexcept { return m_code; }

private:
    ErrorCode m_code;
};

// A typed view of caller memory: `count` elements of `components` scalars of
// `type`. With `owner` set, the scene keeps a reference to it until it is
// replaced or the scene goes; without one (or with a stride other than the
// packed one) the scene copies the elements when they are given. The scene
// reads them at commit() (mesh data is copied at commit).
enum class DataType : uint8_t { Float32, Float64, Int32, UInt32, UInt8 };

inline size_t DataTypeSize(DataType type)
{
    switch (type) {
    case DataType::Float64: return 8;
    case DataType::UInt8: return 1;
    default: return 4;
    }
}

struct BufferView {
    const void* data = nullptr;
    size_t count = 0;             // elements
    uint32_t components = 1;      // scalars per element (3 for points)
    DataType type = DataType::Float32;
    size_t strideBytes = 0;       // 0: packed
    std::shared_ptr<const void> owner;  // optional keep-alive

    bool empty() const { return count == 0; }
    size_t elementBytes() const { return size_t(components) * DataTypeSize(type); }

    // Views of std::vectors. With a shared vector the view keeps it alive.
    template <class T>
    static BufferView Of(std::vector<T> const& values, uint32_t components, DataType type)
    {
        BufferView view;
        view.data = values.data();
        view.count = components ? values.size() * sizeof(T) / (size_t(components) * DataTypeSize(type)) : 0;
        view.components = components;
        view.type = type;
        return view;
    }
    template <class T>
    static BufferView Of(std::shared_ptr<const std::vector<T>> const& values, uint32_t components, DataType type)
    {
        BufferView view = Of(*values, components, type);
        view.owner = values;
        return view;
    }
};

// Time samples (docs/motion_blur.md): one sample is not animated. Times are
// offsets from the frame time in time codes, sorted and distinct. With the
// shutter closed (or a device without motion blur) the sample nearest to
// time 0, the frame time, renders; with it open the CPU device blurs between
// the samples (held before the first and after the last).
template <class T>
struct TimeSample {
    double time = 0.0;
    T value{};
};
template <class T>
using Sampled = std::vector<TimeSample<T>>;

template <class T>
Sampled<T> Constant(T value)
{
    return Sampled<T>{TimeSample<T>{0.0, std::move(value)}};
}

// The shutter interval in time codes around the frame time
// (RenderSettings::shutter, CameraDesc::shutter). It blurs when close is
// after open; [0, 0], USD's default, renders the frame time's instant.
struct Shutter {
    double open = 0.0, close = 0.0;
    bool operator==(Shutter const&) const = default;
};

// Progress of a commit or a render, passed to a ProgressCallback.
struct ProgressInfo {
    // "materials", "geometry", "lights", "acceleration" (commit);
    // "device" (preparing it: the scene, its shaders), "rendering",
    // "denoising", "aovs", "done" (render).
    std::string phase;
    std::string detail;
    // Overall progress of the phase in [0, 1].
    double fraction = 0.0;
    // Commit phases: items done of total (0 total: not counted).
    size_t done = 0, total = 0;
    // Rendering: samples traced per still-active pixel (0 while the device
    // prepares), the per-pixel target, and the fraction of pixels adaptive
    // sampling still traces.
    double samples = 0.0;
    int targetSamples = 0;
    double activeFraction = 1.0;
    // Seconds since the commit or render started; for a progressive session,
    // the time spent rendering the current accumulation (device preparation
    // excluded).
    double elapsedSeconds = 0.0;
    // Progressive sessions (SessionStatus has the same): pixel-samples per
    // second over the last few passes, and the estimated seconds until the
    // accumulation completes (the remaining passes over the pixels adaptive
    // sampling still traces, at that rate, at most the time limit's rest):
    // -1 while unknown (preparing, before two passes, and in batch renders),
    // 0 once complete.
    double samplesPerSecond = 0.0;
    double estimatedSecondsRemaining = -1.0;
};

// Called with progress; returning false cancels (the blocking call then
// throws Error(Cancelled)). Renders call it on an internal thread about ten
// times a second and once at the end; commits on the committing thread at
// each phase and material.
using ProgressCallback = std::function<bool(ProgressInfo const&)>;

} // namespace prism
