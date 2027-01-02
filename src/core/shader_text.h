#pragma once

// The shader sources (the shaders/ directory, embedded at build time) by
// path: devices assemble kernels from them.

#include "core/internal_export.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace prism::shaders {

struct EmbeddedShader {
    const char* path;          // relative to shaders/
    const char* const* chunks;
    size_t chunkCount;
};

std::span<const EmbeddedShader> EmbeddedShaders();

// A shader file by its path relative to shaders/. PRISM_SHADER_DIR, if set,
// takes precedence over the embedded copy (shader development).
PRISM_INTERNAL_API bool LoadShaderSource(std::string_view path, std::string* source);

} // namespace prism::shaders
