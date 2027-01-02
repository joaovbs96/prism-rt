#pragma once

// What a scene's lights and environments tell the renderer's devices before
// its materials compile (varying_emitter_signal.h, SceneOutlook): the
// scene-level inputs of the GPU kernel features, as the light table and the
// GPU scene derive them from the commit. Shared by the USD loader and the
// scene's own commit.

#include <prism/scene.h>

#include "varying_emitter_signal.h"

namespace prism {

// An environment (a dome, a lat-long map or a constant colour): each is one
// of the GPU scene's environments.
inline void AddEnvironmentOutlook(SceneOutlook& outlook, EnvironmentDesc const& environment)
{
    ++outlook.domes;
    // A black dome gets no light table entry (no table of its own beside other lights).
    Color3 const& color = environment.color;
    const bool black = (color.x() <= 0.0f && color.y() <= 0.0f && color.z() <= 0.0f) || environment.intensity == 0.0f;
    if (black) ++outlook.blackDomes;
    outlook.lightLobes |= environment.diffuse != 1.0f || environment.specular != 1.0f;
    outlook.textures |= !environment.texture.empty();
}

inline void AddLightOutlook(SceneOutlook& outlook, LightDesc const& light)
{
    outlook.analyticLights = true;
    Color3 const& color = light.color;
    if (light.intensity > 0.0f && (color.x() > 0.0f || color.y() > 0.0f || color.z() > 0.0f)) ++outlook.litLights;
    outlook.lightLobes |= light.diffuse != 1.0f || light.specular != 1.0f;
    outlook.shapedLights |= light.shaping.active && light.shape != LightDesc::Shape::Distant;
    const bool textured = light.shape == LightDesc::Shape::Rect && !light.texture.empty();
    outlook.texturedLights |= textured;
    outlook.areaLights |= !textured && (light.shape == LightDesc::Shape::Rect || light.shape == LightDesc::Shape::Disk ||
                                        (light.shape == LightDesc::Shape::Sphere && !light.treatAsPoint));
    outlook.textures |= textured;
    outlook.lightLinking |= !light.lightLinkCategory.empty() || !light.shadowLinkCategory.empty();
    outlook.shadowLinks |= !light.shadowLinkCategory.empty();
}

} // namespace prism
