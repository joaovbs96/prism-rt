#pragma once

// .gltf, .glb and .obj scene files have two loaders: the built-in ones and
// OpenUSD's file format plugins (docs/gltf.md, docs/obj.md). Which one opens a
// file is decided here for every front end, without OpenUSD.

#include "core/internal_export.h"
#include "core/utf8_path.h"

#include <prism/gltf.h>
#include <prism/types.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

namespace prism {

enum class SceneFileLoader {
    Native,           // the built-in loader
    Plugin,           // the plugin; an error when OpenUSD finds none
    InstalledPlugin,  // the plugin when OpenUSD finds one, else the built-in loader
};

// The loader without PRISM_SCENE_LOADER.
inline constexpr SceneFileLoader kDefaultSceneFileLoader = SceneFileLoader::InstalledPlugin;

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

// The plugins, for prism::gltf::Load and prism::obj::Load, which don't link
// OpenUSD: prism_usd sets them (prism/usd.h).
struct SceneFilePlugins {
    bool (*uses)(std::string const& extension);
    gltf::LoadResult (*load)(Scene& scene, std::filesystem::path const& path, gltf::LoadOptions const& options,
                             bool merge);
};
PRISM_INTERNAL_API void SetSceneFilePlugins(SceneFilePlugins const& plugins);

// Loads a file with one of the `extensions` through its plugin. Nothing where the built-in loader
// reads it, which one line of the output then says. Throws what ChosenSceneFileLoader and the plugin's loader
// throw, and Error(InvalidArgument) for PRISM_SCENE_LOADER=usd without prism_usd.
PRISM_INTERNAL_API std::optional<gltf::LoadResult> LoadThroughPlugin(
    Scene& scene, std::filesystem::path const& path, std::initializer_list<std::string_view> extensions,
    gltf::LoadOptions const& options = {});

} // namespace prism
