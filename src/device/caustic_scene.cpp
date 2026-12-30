#include "device/caustic_scene.h"

#include "device/light_table.h"
#include "integrator/caustic.h"
#include "renderer/logger.h"
#include "scene/scene_manager.h"
#include "scene/volume_grid.h"

#include <cstdlib>
#include <string>
#include <string_view>

namespace prism::device {

namespace {

bool AnyEligibleLight(LightTable const& lights)
{
    for (LightRecord const& light : lights.records)
        if (causticLightEligible(light)) return true;
    return false;
}

} // namespace

namespace {

enum class MaterialsVerdict { Eligible, NoSmooth, NoSmoothButDispersive, DispersiveCrossed };

MaterialsVerdict CausticSceneMaterials(SceneManager const& scene)
{
    bool smooth = false;
    bool dispersive = false;
    auto check = [&](Material const* material) {
        if (!material) return true;
        if (material->dispersive() && (material->thinTransmissive() || !material->noCutout())) return false;
        smooth = smooth || material->smoothLobes();
        dispersive = dispersive || material->dispersive();
        return true;
    };
    for (auto const& [id, geometry] : scene.placements()) {
        auto const* binding = scene.binding(id);
        if (!binding || scene.disabled_placements.contains(id)) continue;
        if (!check(binding->fallback)) return MaterialsVerdict::DispersiveCrossed;
        for (size_t i = 0; i < binding->triangles.size(); ++i)
            if (!check(binding->triangles.at(i))) return MaterialsVerdict::DispersiveCrossed;
    }
    if (smooth) return MaterialsVerdict::Eligible;
    return dispersive ? MaterialsVerdict::NoSmoothButDispersive : MaterialsVerdict::NoSmooth;
}

} // namespace

bool CausticSceneMaterialsEligible(SceneManager const& scene)
{
    return CausticSceneMaterials(scene) == MaterialsVerdict::Eligible;
}

char const* CausticPassSceneBlocker(SceneManager const& scene, LightTable const* lights)
{
    if (scene.lightLinking) return "the scene uses light or shadow linking";
    // Light paths would show their caustics on the invisible surfaces.
    if (scene.shadowCatchers) return "the scene has a shadow catcher";
    // Light paths are traced without the volumes' tracking.
    if (prism::volume::HasVolumes(scene.volumes)) return "the scene has volumes";
    if (!lights) return "the scene has no light table";
    if (lights->lobes) return "a light has inputs:diffuse or inputs:specular other than 1";
    if (!AnyEligibleLight(*lights))
        return "no light it traces from (sphere, rect, disk, cylinder or point lights and emissive meshes of "
               "constant emission; dome and distant lights are not traced)";
    switch (CausticSceneMaterials(scene)) {
    case MaterialsVerdict::Eligible: return nullptr;
    case MaterialsVerdict::NoSmooth: return "no material is a smooth mirror or smooth glass";
    case MaterialsVerdict::NoSmoothButDispersive:
        return "no material is a smooth mirror or smooth glass; dispersive glass counts only when it is smooth and "
               "its index of refraction stays on one side of 1 from 400 to 700 nm";
    case MaterialsVerdict::DispersiveCrossed: return "a dispersive material is thin-walled or has a cutout";
    }
    return nullptr;
}

void WarnCausticPassUnused(SceneManager const& scene, char const* reason)
{
    // auto asks for the pass where it applies; on asks for it outright, so a
    // render it does not apply to says why.
    if (!reason || scene.causticPassMode != prism::CausticPassMode::On) return;
    prism::logging::Current().warnOnce("caustic", std::string("causticPass|") + reason,
                                       std::string("the caustic pass is on but not used: ") + reason + ".");
}

bool CausticPassSceneEnabled(SceneManager const& scene, LightTable const* lights)
{
    if (scene.causticPassMode == prism::CausticPassMode::Off) return false;
    char const* blocker = CausticPassSceneBlocker(scene, lights);
    WarnCausticPassUnused(scene, blocker);
    return blocker == nullptr;
}

char const* CausticFrameBlocker(bool environmentSampling, bool orthographic, bool motionBlur, bool pixelCenters,
                                bool lightAovs)
{
    if (lightAovs) return "the render has light AOVs";
    if (motionBlur) return "the render has motion blur";
    if (orthographic) return "the camera is orthographic";
    if (pixelCenters) return "pixel-centre sampling is on";
    if (!environmentSampling) return "environment sampling is off";
    return nullptr;
}

unsigned CausticDebugMode()
{
    static const unsigned mode = [] {
        const char* value = std::getenv("PRISM_CAUSTIC_DEBUG");
        if (!value) return 0u;
        const std::string_view text(value);
        if (text == "pt") return kCausticDebugPathTracer;
        if (text == "lt") return kCausticDebugLightTracer;
        return 0u;
    }();
    return mode;
}

unsigned CausticPassSeed(unsigned seed, unsigned firstPixel) { return tea64(seed, firstPixel ^ 0x2545f491u); }

bool BuildCausticAlias(LightTable& lights)
{
    lights.causticAlias.clear();
    lights.causticMass = 0.0f;
    std::vector<uint32_t> records;
    double mass = 0.0;
    for (size_t i = 0; i < lights.records.size(); ++i) {
        if (!causticLightEligible(lights.records[i])) continue;
        records.push_back(uint32_t(i));
        mass += double(lights.records[i].n.w);
    }
    if (records.empty() || !(mass > 0.0)) return false;
    std::vector<double> pmf(records.size());
    for (size_t k = 0; k < records.size(); ++k) pmf[k] = double(lights.records[records[k]].n.w) / mass;
    lights.causticAlias = BuildAliasTable(pmf);
    for (size_t k = 0; k < records.size(); ++k) lights.causticAlias[k].w = asfloat(records[k]);
    lights.causticMass = float(mass);
    return true;
}

} // namespace prism::device
