#pragma once

// How Prism reports the MDL SDK's messages (src/material/mdl/context.cpp's receiving
// logger and MaterialCompiler::print_context_messages), kept free of SDK
// includes so tests can check the rules directly.

#include "core/utf8_path.h"

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mdl {

// Compiler warnings about code MaterialX's MDL generator emits but does not
// use (an unused variable, parameter or let temporary). Every generated
// material has some and none affects rendering, so they are shown only as
// "mdl" debug output (PRISM_MDL_VERBOSE).
inline bool IsUnusedCodeMessage(std::string_view text)
{
    static constexpr std::array<std::string_view, 3> kCodes = {
        "C181 unused variable", "C183 unused parameter", "C350 unused let temporary"};
    for (std::string_view code : kCodes)
        if (text.find(code) != std::string_view::npos) return true;
    return false;
}

// Texture paths of a generated module the SDK resolves against its search
// paths rather than one absolute file: MaterialX writes a file name that is
// not absolute ("<hash>.exr", published next to the document in the material
// cache) as an absolute MDL path ("/<hash>.exr").
inline bool HasSearchPathTexture(std::vector<std::string> const& paths)
{
    for (std::string const& path : paths) {
        if (path.empty()) continue;
        if (path.front() == '/' || path.front() == '\\') return true;
        // A drive path ("C:/...") names one file on every host; std::filesystem
        // only sees a root name in it on Windows.
        const bool drive = path.size() >= 2 && path[1] == ':' &&
                           ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z'));
        if (drive) continue;
        if (!prism::Utf8Path(path).has_root_name() && !prism::Utf8Path(path).is_absolute()) return true;
    }
    return false;
}

// A texture file name MaterialX's MDL generator drops: its MdlFilenameTypeSyntax
// writes the empty texture (texture_2d()) for a value whose last segment has no
// extension, so the SDK never looks for the file and says nothing. A value that
// is empty or only a prefix (ending in a slash) is a legitimate empty texture.
inline bool IsDroppedTexturePath(std::string_view path)
{
    if (path.empty() || path == "/" || path.back() == '/') return false;
    const size_t slash = path.find_last_of('/');
    const size_t dot = path.find_last_of('.');
    return dot == std::string_view::npos || (slash != std::string_view::npos && slash > dot);
}

// A texture the SDK could not use, from one of its messages: a file it could
// not find ("C298 unable to resolve file path 'x'") or not read ("No image
// plugin found to handle "x""). Strict mode reports them (MaterialProblem).
struct ResourceProblem {
    std::string file, reason;
};

inline std::optional<ResourceProblem> ParseResourceProblem(std::string_view text)
{
    auto quoted = [&](std::string_view marker, char open, char close) -> std::optional<std::string> {
        const size_t at = text.find(marker);
        if (at == std::string_view::npos) return std::nullopt;
        const size_t begin = text.find(open, at + marker.size());
        if (begin == std::string_view::npos) return std::nullopt;
        const size_t end = text.find(close, begin + 1);
        if (end == std::string_view::npos) return std::nullopt;
        return std::string(text.substr(begin + 1, end - begin - 1));
    };
    if (auto file = quoted("unable to resolve file path", '\'', '\''))
        return ResourceProblem{*file, "texture file not found"};
    if (auto file = quoted("No image plugin found to handle", '"', '"'))
        return ResourceProblem{*file, "texture file cannot be read as an image"};
    return std::nullopt;
}

} // namespace mdl
