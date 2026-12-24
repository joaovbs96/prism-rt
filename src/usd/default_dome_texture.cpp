// USD's default dome texture (hdx's StinsonBeach.hdr, usdview's default dome
// light), registered with the core when this module loads: scenes whose
// SceneOptions::defaultDomeTexture is empty use it (scene/default_dome.h).

#include "core/utf8_path.h"
#include "scene/default_dome.h"

#include <pxr/base/plug/plugin.h>
#include <pxr/base/plug/registry.h>

#include <filesystem>
#include <system_error>

namespace prism::usd {
namespace {

std::string HdxDefaultDomeTexture()
{
    pxr::PlugRegistry& registry = pxr::PlugRegistry::GetInstance();
    if (const pxr::PlugPluginPtr hdx = registry.GetPluginWithName("hdx"))
        return hdx->FindPluginResource("textures/StinsonBeach.hdr", true);
    // The wheels ship the texture without the hdx library: lib/usd/hdx, beside usdLux's resources.
    const pxr::PlugPluginPtr usdLux = registry.GetPluginWithName("usdLux");
    if (!usdLux) return {};
    const std::filesystem::path texture = Utf8Path(usdLux->GetResourcePath()).parent_path().parent_path() /
        "hdx" / "resources" / "textures" / "StinsonBeach.hdr";
    std::error_code error;
    return std::filesystem::is_regular_file(texture, error) ? Utf8(texture) : std::string();
}

const bool g_registered = [] {
    SetDefaultDomeTextureProvider(&HdxDefaultDomeTexture);
    return true;
}();

} // namespace
} // namespace prism::usd
