#include "shader_failure.h"

#include "core/exit_guard.h"
#include "core/progress.h"
#include "renderer/logger.h"
#include "material/program/gpu_program_code.h"

#include <cstdio>
#include <cstdlib>
#include <format>
#include <mutex>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace prism::device::gpu {

namespace {

// Ends the process at once: the failure may be found on any thread (a
// compile worker, a driver thread), where an exception would be caught and
// turned into a fallback, and exiting normally would run static destructors
// while other threads still compile.
[[noreturn]] void EndProcess(std::string_view message)
{
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    std::fprintf(stderr, "PrismRT: PRISM_GPU_STRICT: %.*s\nPrismRT: PRISM_GPU_STRICT: ending the process (exit code %d)\n",
                 int(message.size()), message.data(), kStrictExitCode);
    std::fflush(stderr);
    std::fflush(stdout);
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), UINT(kStrictExitCode));
#endif
    std::_Exit(kStrictExitCode);
}

} // namespace

bool GpuStrict()
{
    const char* value = std::getenv("PRISM_GPU_STRICT");
    return value && *value && std::string_view(value) != "0";
}

std::string FirstLine(std::string_view text, size_t limit)
{
    while (!text.empty() && (text.front() == '\n' || text.front() == '\r')) text.remove_prefix(1);
    std::string line(text.substr(0, text.find_first_of("\r\n")));
    if (line.size() > limit) line = line.substr(0, limit - 3) + "...";
    return line;
}

void ReportShaderFailure(std::string_view message, ShaderFailureEffect effect, Logger const* logger,
                         Progress* progress)
{
    // The exit of a host stops compiles: that is no failure (core/exit_guard.h).
    if (exit_guard::HostExiting()) return;
    if (GpuStrict()) EndProcess(message);
    // A failure found again (every pass of a render that asks for the
    // variant) is reported and counted once.
    Logger const& log = logger ? *logger : logging::Current();
    if (!log.once("gpu-shader-failure|" + std::string(message))) return;
    // Device messages start with "PrismRT Vulkan: " for the console; log
    // sinks add their own "PrismRT: " prefix.
    if (message.starts_with("PrismRT ")) message.remove_prefix(8);
    log.log(effect == ShaderFailureEffect::Recovered ? LogLevel::Warning : LogLevel::Error, "gpu", message);
    if (!progress) progress = Progress::Current();
    if (progress) progress->NoteGpuShaderFailure(FirstLine(message));
}

void ReportMaterialCodeFailures(std::string_view prefix, prism::material::MdlShaderCode const& code,
                                Logger const* logger, Progress* progress)
{
    if (code.materials.empty()) return;
    if (!code.success) {
        ReportShaderFailure(std::format("{}the GPU code of the scene's {} MDL materials failed; they render as invalid "
                                        "(magenta) on the GPU: {}",
                                        prefix, code.materials.size(), code.error),
                            ShaderFailureEffect::Degraded, logger, progress);
        return;
    }
    size_t invalid = 0;
    std::string errors;
    for (size_t i = 0; i < code.materials.size(); ++i) {
        auto const& record = code.materials[i];
        // A material that failed itself renders as invalid on the CPU too.
        if (record.valid || record.error == prism::material::kInvalidMdlMaterialError) continue;
        ++invalid;
        errors += std::format("\n  material {}: {}", i, record.error.empty() ? "no program code" : record.error);
    }
    if (invalid == 0) return;
    ReportShaderFailure(std::format("{}the GPU code of {} of {} MDL materials failed; they render as invalid (magenta) "
                                    "on the GPU:{}",
                                    prefix, invalid, code.materials.size(), errors),
                        ShaderFailureEffect::Degraded, logger, progress);
}

void StrictFallback(std::string_view message)
{
    if (GpuStrict()) EndProcess(message);
}

} // namespace prism::device::gpu
