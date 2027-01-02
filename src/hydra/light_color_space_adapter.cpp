// Publishes the colour-space tags of UsdLux lights (src/usd/light_color_space.h)
// on their prims. The delegate's light data sources hold the attribute values
// without their colorSpace metadata, and UsdColorSpaceAPI on an ancestor is
// not visible to it at all, so this adapter, which sees each prim with its
// UsdPrim, reads them. It has no API schema name of its own because the
// built-in LightAPI already has an adapter: it runs for every prim (a
// "keyless" adapter) and answers for lights only. Being keyless, it loads in
// every session that images a stage, whatever the renderer: it is built into
// hdPrismImaging, which links only OpenUSD (src/hydra/CMakeLists.txt).

#include "usd/light_color_space.h"

#include <pxr/usd/usdLux/lightAPI.h>
#include <pxr/usdImaging/usdImaging/apiSchemaAdapter.h>

PXR_NAMESPACE_OPEN_SCOPE

class PrismLightColorSpaceAdapter : public UsdImagingAPISchemaAdapter
{
public:
    HdContainerDataSourceHandle GetImagingSubprimData(
        UsdPrim const& prim, TfToken const& subprim, TfToken const&,
        UsdImagingDataSourceStageGlobals const&) override
    {
        if (!subprim.IsEmpty() || !prim.HasAPI<UsdLuxLightAPI>()) return nullptr;
        const HdContainerDataSourceHandle spaces =
            prism::usd::LightColorSpacesDataSource(prism::usd::ComputeLightColorSpaces(prim));
        if (!spaces) return nullptr;
        return HdRetainedContainerDataSource::New(prism::usd::LightColorSpacesToken(), spaces);
    }

    // A change to the light's inputs, or to the colour-space metadata or API
    // of the light or an ancestor, resyncs or dirties the light's prim.
    HdDataSourceLocatorSet InvalidateImagingSubprim(
        UsdPrim const& prim, TfToken const& subprim, TfToken const&, TfTokenVector const& properties,
        UsdImagingPropertyInvalidationType) override
    {
        if (!subprim.IsEmpty() || properties.empty() || !prim.HasAPI<UsdLuxLightAPI>()) return {};
        return HdDataSourceLocatorSet(HdDataSourceLocator(prism::usd::LightColorSpacesToken()));
    }
};

TF_REGISTRY_FUNCTION(TfType)
{
    using Adapter = PrismLightColorSpaceAdapter;
    TfType type = TfType::Define<Adapter, TfType::Bases<UsdImagingAPISchemaAdapter>>();
    type.SetFactory<UsdImagingAPISchemaAdapterFactory<Adapter>>();
}

PXR_NAMESPACE_CLOSE_SCOPE
