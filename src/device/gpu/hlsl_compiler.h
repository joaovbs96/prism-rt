#pragma once

// Compiles the GPU kernel with DXC: to DXIL for the Metal device (followed by
// Metal shader converter) and to SPIR-V for the Vulkan device.

#include "core/internal_export.h"
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace prism::device::gpu {

// SpirvOptimized: SPIR-V with DXC's optimizer (-O3), for the Metal device's
// SPIRV-Cross path, whose MSL Metal compiles from source.
enum class HlslTarget { Dxil, Spirv, SpirvOptimized };

// The per-device shader cache directory (PRISM_CACHE_DIR or the platform
// cache location, plus `device`).
PRISM_INTERNAL_API std::filesystem::path ShaderCacheDirectory(std::string const& device);

// A stable digest of a source text, for cache file names.
PRISM_INTERNAL_API std::string SourceDigest(std::string const& text);

// What to compile: by default the compute entry point `main`. Library
// profiles (lib_6_x: ray tracing shaders) take no entry point.
struct HlslStage {
    std::string profile = "cs_6_6";
    std::string entry = "main";
    // More DXC options, after the target's (the build's shader check:
    // -fcgl, the front end and code generation without optimization).
    std::string options;
};

// Cost of one DXC run (Windows: peak memory of the process).
struct HlslCompileStats {
    double seconds = 0.0;
    uint64_t peakBytes = 0;
};

// Compiles `stage` of `source`. The source and the output pass through
// `workDirectory`. When `cancel` turns true, or a host exits, DXC is stopped
// (Windows, Linux) and the compile fails with an error HlslCancelled
// recognises; nothing is kept.
PRISM_INTERNAL_API bool CompileHlsl(std::string const& source, HlslTarget target, std::filesystem::path const& workDirectory,
                 std::vector<char>* binary, std::string* error, HlslStage const& stage = {},
                 HlslCompileStats* stats = nullptr, std::atomic<bool> const* cancel = nullptr);

// Whether a CompileHlsl error means it was cancelled.
PRISM_INTERNAL_API bool HlslCancelled(std::string const& error);

// The DXC executable, options and memory limit CompileHlsl uses for `target`
// and `stage`, for keys of results cached by callers.
PRISM_INTERNAL_API std::string HlslCompilerSignature(HlslTarget target, HlslStage const& stage = {});

// The key of a shader compiled ahead (shader_pack.h): the text CompileHlsl
// hands DXC and its options, on any machine. Carriage returns do not count.
PRISM_INTERNAL_API std::string HlslPackKey(std::string const& source, HlslTarget target, HlslStage const& stage = {});

// Whether a CompileHlsl error means DXC exceeded its memory limit (Windows).
bool HlslTooLarge(std::string const& error);

} // namespace prism::device::gpu
