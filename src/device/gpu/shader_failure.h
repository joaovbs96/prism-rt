#pragma once

// GPU shader and pipeline failures. GPU devices compile their shaders when
// they prepare a scene (DXC, then the driver or Metal), so a shader that does
// not compile is found at run time, not when PrismRT is built. Every place
// where a GPU device fails to compile or create a shader or pipeline reports
// it here, so that none of them is silent:
//
// - an error on the logger (category "gpu"; the CLI's standard error, the
//   Hydra delegate's warnings, the SDK's and Python's log sink), once per
//   message and renderer;
// - a count and the latest message on the renderer's progress model, which
//   the Hydra delegate publishes as the render stats prismGpuShaderFailures
//   and prismGpuShaderFailure;
// - in strict mode (PRISM_GPU_STRICT=1) the process ends with exit code
//   kStrictExitCode after the message, whatever thread found the failure.
//
// Strict mode also ends the process when a GPU device renders a scene on the
// CPU device instead (StrictFallback), whatever the reason, and when the
// GPU device that was asked for cannot be created. It is for tests and
// automated runs, in which a silent fallback would pass; hosts leave it off.

#include "core/internal_export.h"

#include <string>
#include <string_view>

namespace prism {
class Logger;
class Progress;
}
namespace prism::material { struct MdlShaderCode; }

namespace prism::device::gpu {

inline constexpr int kStrictExitCode = 3;

// PRISM_GPU_STRICT set to a value other than "" or "0" (read at every call:
// tests change it between renders of one process).
PRISM_INTERNAL_API bool GpuStrict();

enum class ShaderFailureEffect {
    // The scene renders on the CPU device instead of the GPU.
    CpuFallback,
    // The GPU renders, but part of the output is missing or wrong (a
    // material renders as invalid, the light AOVs are not written).
    Degraded,
    // Another shader of the same result replaced it; the image is unchanged.
    // A warning rather than an error, but still counted and still fatal in
    // strict mode: it is a shader that does not compile.
    Recovered,
};

// Reports a GPU shader or pipeline failure. `message` says what failed and
// why ("Vulkan: the light AOV kernel failed to compile: <DXC output>"). The
// logger and progress model default to the calling thread's (logging::Current,
// Progress::Current).
PRISM_INTERNAL_API void ReportShaderFailure(std::string_view message, ShaderFailureEffect effect,
                                            Logger const* logger = nullptr, Progress* progress = nullptr);

// A GPU device's scene renders on the CPU device, or the GPU device asked
// for is not available (`message` says why): in strict mode this ends the
// process; otherwise it does nothing (the caller reports the fallback).
PRISM_INTERNAL_API void StrictFallback(std::string_view message);

// The materials whose GPU code failed (MdlShaderCode::success, the
// records' valid): they render as invalid (magenta) on the GPU while the CPU
// device renders them, so each set reports them (Degraded), with `prefix`
// ("PrismRT Vulkan: ") before the message.
PRISM_INTERNAL_API void ReportMaterialCodeFailures(std::string_view prefix, prism::material::MdlShaderCode const& code,
                                                   Logger const* logger = nullptr, Progress* progress = nullptr);

// The first line of `text`, at most `limit` characters (status lines).
PRISM_INTERNAL_API std::string FirstLine(std::string_view text, size_t limit = 160);

} // namespace prism::device::gpu
