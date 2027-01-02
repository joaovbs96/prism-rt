#include "core/scene_file_loader.h"

#include <atomic>
#include <iostream>

namespace prism {

namespace {
std::atomic<SceneFilePlugins const*> s_plugins{nullptr};
}

void SetSceneFilePlugins(SceneFilePlugins const& plugins)
{
    s_plugins = &plugins;
}

std::optional<gltf::LoadResult> LoadThroughPlugin(Scene& scene, std::filesystem::path const& path,
                                                  std::initializer_list<std::string_view> extensions,
                                                  gltf::LoadOptions const& options)
{
    const std::string extension = SceneFileExtension(path);
    if (std::find(extensions.begin(), extensions.end(), extension) == extensions.end()) return std::nullopt;
    const SceneFileLoader loader = ChosenSceneFileLoader();
    SceneFilePlugins const* plugins = s_plugins;
    if (loader == SceneFileLoader::Plugin && !plugins)
        throw Error(ErrorCode::InvalidArgument, "PRISM_SCENE_LOADER is usd, but the program does not use prism_usd");
    if (loader != SceneFileLoader::Native && plugins && plugins->uses(extension))
        return plugins->load(scene, path, options, true);
    std::cout << (extension == ".obj" ? "OBJ" : "glTF") << ": opened with the built-in loader\n";
    return std::nullopt;
}

} // namespace prism
