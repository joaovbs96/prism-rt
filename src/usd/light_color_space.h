#pragma once

// The colour-space tags of a UsdLux light's colour inputs.
//
// USD names the space of a colour or a texture file with the attribute's
// colorSpace metadata, else with UsdColorSpaceAPI on the prim or an ancestor
// (UsdColorSpaceAPI::ComputeColorSpaceName); material and display colours
// follow the same rule. The Hydra delegate's light data sources carry no
// such metadata, so the standalone loader and hdPrismImaging's API schema adapter
// read the tags from the UsdPrim the same way (this header), and publish them
// for the delegate as the prim data source `prismLightColorSpaces`
// (src/hydra/light_color_space_adapter.cpp). A tag the colour management
// does not know is read as an untagged colour (color::TaggedOrUntaggedColorSpace).

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/usd/usd/colorSpaceAPI.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usdLux/tokens.h>

namespace prism::usd {

// Colour-space names of a light's inputs; empty: untagged.
struct LightColorSpaces {
    PXR_NS::TfToken color;      // inputs:color
    PXR_NS::TfToken focusTint;  // inputs:shaping:focusTint
    PXR_NS::TfToken texture;    // inputs:texture:file
};

inline PXR_NS::TfToken const& LightColorSpacesToken()
{
    static const PXR_NS::TfToken token("prismLightColorSpaces");
    return token;
}

// The tags of `prim`'s inputs: colorSpace metadata on the attribute, else
// UsdColorSpaceAPI on the prim or an ancestor.
inline LightColorSpaces ComputeLightColorSpaces(PXR_NS::UsdPrim const& prim)
{
    using namespace PXR_NS;
    LightColorSpaces spaces;
    if (!prim) return spaces;
    auto tag = [&](TfToken const& input) {
        const UsdAttribute attribute = prim.GetAttribute(input);
        return attribute ? UsdColorSpaceAPI::ComputeColorSpaceName(attribute) : TfToken();
    };
    spaces.color = tag(UsdLuxTokens->inputsColor);
    spaces.focusTint = tag(UsdLuxTokens->inputsShapingFocusTint);
    spaces.texture = tag(UsdLuxTokens->inputsTextureFile);
    return spaces;
}

inline PXR_NS::TfToken const& LightColorToken() { static const PXR_NS::TfToken t("color"); return t; }
inline PXR_NS::TfToken const& LightFocusTintToken() { static const PXR_NS::TfToken t("focusTint"); return t; }
inline PXR_NS::TfToken const& LightTextureToken() { static const PXR_NS::TfToken t("texture"); return t; }

// The data source of the tags (the value of the prim's `prismLightColorSpaces`);
// null when there are none.
inline PXR_NS::HdContainerDataSourceHandle LightColorSpacesDataSource(LightColorSpaces const& spaces)
{
    using namespace PXR_NS;
    TfToken names[3];
    HdDataSourceBaseHandle values[3];
    size_t count = 0;
    auto add = [&](TfToken const& name, TfToken const& space) {
        if (space.IsEmpty()) return;
        names[count] = name;
        values[count++] = HdRetainedTypedSampledDataSource<TfToken>::New(space);
    };
    add(LightColorToken(), spaces.color);
    add(LightFocusTintToken(), spaces.focusTint);
    add(LightTextureToken(), spaces.texture);
    if (count == 0) return nullptr;
    return HdRetainedContainerDataSource::New(count, names, values);
}

// The tags a light prim's data source carries (empty ones: untagged).
inline LightColorSpaces LightColorSpacesFrom(PXR_NS::HdContainerDataSourceHandle const& prim)
{
    using namespace PXR_NS;
    LightColorSpaces spaces;
    if (!prim) return spaces;
    const auto container = HdContainerDataSource::Cast(prim->Get(LightColorSpacesToken()));
    if (!container) return spaces;
    auto read = [&](TfToken const& name) {
        const auto value = HdTypedSampledDataSource<TfToken>::Cast(container->Get(name));
        return value ? value->GetTypedValue(0.0f) : TfToken();
    };
    spaces.color = read(LightColorToken());
    spaces.focusTint = read(LightFocusTintToken());
    spaces.texture = read(LightTextureToken());
    return spaces;
}

} // namespace prism::usd
