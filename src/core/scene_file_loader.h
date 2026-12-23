#pragma once

// .gltf, .glb and .obj scene files have two loaders: the built-in ones and
// OpenUSD's file format plugins (docs/gltf.md, docs/obj.md). Which one opens a
// file in the command line and in Python is decided here, without OpenUSD.

#include "core/utf8_path.h"

#include <prism/types.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>

namespace prism {

enum class SceneFileLoader {
    Native,           // the built-in loader
    Plugin,           // the plugin; an error when OpenUSD finds none
    InstalledPlugin,  // the plugin when OpenUSD finds one, else the built-in loader
};

// The loader without PRISM_SCENE_LOADER.
inline constexpr SceneFileLoader kDefaultSceneFileLoader = SceneFileLoader::Native;

// What PRISM_SCENE_LOADER (native, usd) names, or the default. Throws
// Error(InvalidArgument) for another value.
inline SceneFileLoader ChosenSceneFileLoader()
{
    const char* value = std::getenv("PRISM_SCENE_LOADER");
    const std::string_view name = value ? value : "";
    if (name.empty()) return kDefaultSceneFileLoader;
    if (name == "native") return SceneFileLoader::Native;
    if (name == "usd") return SceneFileLoader::Plugin;
    throw Error(ErrorCode::InvalidArgument, "PRISM_SCENE_LOADER must be native or usd");
}

// A scene file's extension in lower case, with its dot.
inline std::string SceneFileExtension(std::filesystem::path const& path)
{
    std::string extension = Utf8(path.extension());
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; });
    return extension;
}

} // namespace prism
