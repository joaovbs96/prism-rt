// UsdImaging's colour-space adapters (src/hydra/light_color_space_adapter.cpp,
// mtlx_color_space_adapter.cpp) live in hdPrismImaging, a library that links
// only OpenUSD. This process images a stage as any Hydra host does, whatever
// its renderer (the UsdImaging scene indices, no render delegate): the light
// adapter publishes a light's colour-space tags, and hdPrismImaging is the only
// PrismRT library that loads, not hdPrism nor the renderer's core.
//
// prism_hydra_imaging_adapters_test (needs hdPrismImaging on PXR_PLUGINPATH_NAME)

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#undef interface
#endif

#include "usd/light_color_space.h"

#include <pxr/base/plug/plugin.h>
#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/type.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>

#include <iostream>
#include <string>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {
int failures = 0;

void Expect(bool condition, std::string const& what)
{
    if (condition) return;
    std::cerr << "FAILED: " << what << "\n";
    ++failures;
}

constexpr char const* kStage = R"(#usda 1.0
def RectLight "Key"
{
    color3f inputs:color = (1, 0.5, 0.25) (
        colorSpace = "srgb_rec709_scene"
    )
}
def Xform "Untagged"
{
}
)";

std::string PluginOf(char const* typeName)
{
    const TfType type = TfType::FindByName(typeName);
    if (type.IsUnknown()) return "(unknown type)";
    PlugPluginPtr plugin = PlugRegistry::GetInstance().GetPluginForType(type);
    return plugin ? plugin->GetName() : "(no plugin)";
}

bool IsLoaded(char const* pluginName)
{
    PlugPluginPtr plugin = PlugRegistry::GetInstance().GetPluginWithName(pluginName);
    return plugin && plugin->IsLoaded();
}
} // namespace

int main()
{
    Expect(bool(PlugRegistry::GetInstance().GetPluginWithName("hdPrismImaging")),
           "hdPrismImaging is registered (PXR_PLUGINPATH_NAME?)");
    Expect(PluginOf("PrismLightColorSpaceAdapter") == "hdPrismImaging",
           "PrismLightColorSpaceAdapter comes from " + PluginOf("PrismLightColorSpaceAdapter"));
    Expect(PluginOf("PrismMtlxColorSpaceAdapter") == "hdPrismImaging",
           "PrismMtlxColorSpaceAdapter comes from " + PluginOf("PrismMtlxColorSpaceAdapter"));

    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous(".usda");
    Expect(layer->ImportFromString(kStage), "the test stage parses");
    UsdStageRefPtr stage = UsdStage::Open(layer);
    UsdImagingCreateSceneIndicesInfo info;
    info.stage = stage;
    UsdImagingSceneIndices indices = UsdImagingCreateSceneIndices(info);

    const HdContainerDataSourceHandle light = indices.finalSceneIndex->GetPrim(SdfPath("/Key")).dataSource;
    Expect(bool(light), "the light has a prim data source");
    const prism::usd::LightColorSpaces spaces = prism::usd::LightColorSpacesFrom(light);
    Expect(spaces.color == TfToken("srgb_rec709_scene"),
           "the light's colour is tagged '" + spaces.color.GetString() + "', not srgb_rec709_scene");
    const HdContainerDataSourceHandle untagged =
        indices.finalSceneIndex->GetPrim(SdfPath("/Untagged")).dataSource;
    Expect(!untagged || !untagged->Get(prism::usd::LightColorSpacesToken()),
           "a prim that is not a light has no light colour spaces");

    Expect(IsLoaded("hdPrismImaging"), "imaging the stage loaded hdPrismImaging");
    Expect(!IsLoaded("hdPrism"), "imaging the stage loaded hdPrism, the render delegate");
#ifdef _WIN32
    Expect(GetModuleHandleW(L"hdPrism.dll") == nullptr, "hdPrism.dll is in the process");
    Expect(GetModuleHandleW(L"prism.dll") == nullptr, "prism.dll, the renderer's core, is in the process");
    Expect(GetModuleHandleW(L"prism_usd.dll") == nullptr, "prism_usd.dll is in the process");
#endif

    if (failures) return 1;
    std::cout << "PASSED: the light's colour is tagged " << spaces.color
              << "; only hdPrismImaging loaded\n";
    return 0;
}
