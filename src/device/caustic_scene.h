#pragma once

// Whether a scene renders with the caustic pass (prism:paths:causticPass;
// shaders/integrator/caustic.h), and the light table's alias table over the
// lights it traces from. Shared by the CPU device and the GPU scene
// (gpu_scene.cpp), so every device decides alike.

#include "core/internal_export.h"
#include "integrator/cpp/hlsl_math.h"
#include "integrator/lights.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

class SceneManager;

namespace prism::device {

struct LightTable;

// Some enabled placement's material has smooth lobes (Material::smoothLobes)
// and none is dispersive and crossed without a vertex (thin-walled
// transmission or a cutout): a camera path that crosses one before its first
// vertex already has a wavelength there and leaves the pass, which the light
// path connected through it cannot know.
PRISM_INTERNAL_API bool CausticSceneMaterialsEligible(SceneManager const& scene);

// For devices whose kernels trace no light paths from distant lights
// (PRISM_FEATURE_CAUSTIC_SUN): takes the scene's box out of those lights'
// records, so that no part of the pass counts them, and marks the table for
// the messages below. Camera paths alone then find their light.
PRISM_INTERNAL_API void RefuseCausticSuns(LightTable& lights);

// Why the scene's state keeps the caustic pass out, whatever its setting
// (null: nothing does): light or shadow linking, light lobes, no light of
// the table the pass traces from (causticLightEligible) or materials that
// do not allow it.
PRISM_INTERNAL_API char const* CausticPassSceneBlocker(SceneManager const& scene, LightTable const* lights);

// The scene's setting is not off and nothing keeps the pass out
// (CausticPassSceneBlocker). auto and on decide alike; on also warns, once
// per logger and reason, when the pass is not used, or leaves out the distant
// lights (RefuseCausticSuns).
PRISM_INTERNAL_API bool CausticPassSceneEnabled(SceneManager const& scene, LightTable const* lights);

// Warns once per logger and reason that the caustic pass is not used, when
// the scene's setting is on (auto: silent; null reason: nothing to say).
PRISM_INTERNAL_API void WarnCausticPassUnused(SceneManager const& scene, char const* reason);

// Why a frame of a scene that takes the pass renders without it (null: it
// renders with it). Light paths add to the colour only, so light AOVs would
// miss their share of the caustics.
PRISM_INTERNAL_API char const* CausticFrameBlocker(bool environmentSampling, bool orthographic, bool motionBlur,
                                                   bool pixelCenters, bool lightAovs);

// PRISM_CAUSTIC_DEBUG (diagnostics): `pt` keeps the caustic pass's paths
// with the path tracer's hits alone, `lt` with the light paths alone (the
// other strategy weighs 0; SampleSettings::causticDebug); either renders the
// same image as both. 0: both.
PRISM_INTERNAL_API unsigned CausticDebugMode();

// PRISM_CAUSTIC_AIM (diagnostics): `off` leaves light paths unaimed
// (CausticTargets not used), `cones` aims them without its cells; either
// renders the same image with other noise.
enum class CausticAim { Off, Cones, Cells };
PRISM_INTERNAL_API CausticAim CausticAimMode();

// The light paths' seed of a RenderPass call whose first tile starts at
// pixel `firstPixel`: a sample index may be split between calls over
// different tiles, which then trace different light paths.
PRISM_INTERNAL_API unsigned CausticPassSeed(unsigned seed, unsigned firstPixel);

// The choice of a light path's light among the eligible records: an alias
// table (LightTable::causticAlias) and the mass it is made of, by the records'
// selection probabilities n.w. `aim`: the list of CausticTargets (or empty),
// whose share for the distant lights (causticSunShare) scales theirs; the lamps
// keep their shares among each other. Empty: no record is eligible.
struct CausticChoice {
    std::vector<float4> alias;
    float mass = 0.0f;
};
PRISM_INTERNAL_API CausticChoice ChooseCausticLights(std::vector<LightRecord> const& lights, std::vector<float4> const& aim);

// The light paths of a round per camera sample, for lights whose paths are
// aimed with the list `aim`: an aimed path costs more than one that leaves the
// scene, so fewer are traced (causticAimPaths). From the lights and the list
// alone, never from a clock: the same scene gives the same image. The paths of
// distant lights count as unaimed.
PRISM_INTERNAL_API float CausticPathsPerSample(std::vector<LightRecord> const& lights, std::vector<float4> const& aim);

// The light paths of a round that traces `pixels` pixels, at least one. Both
// ends of a path weigh with this number (SampleSettings::causticPaths).
PRISM_INTERNAL_API size_t CausticPathCount(size_t pixels, float perSample);

// Fills lights.causticAlias and causticMass from the eligible records, for
// light paths without a list (ChooseCausticLights); false (and both empty):
// there are none.
PRISM_INTERNAL_API bool BuildCausticAlias(LightTable& lights);

// Where the pass's light paths are aimed at, the list of
// shaders/integrator/caustic.h: the scene's smooth surfaces as at most
// kCausticAimTargets spheres (the materials with Material::smoothLobes, at the
// frame's pose). A surface too wide to aim at from every light of the pass is
// left out and marked in the header. The result depends on the spheres alone,
// not on the placements' ids or order, so every front end gives the same list.
// Empty: nothing to aim at. With distant lights that the pass traces from, the
// list ends with the discs their paths start on, made from the same surfaces
// (none is too wide for a disc); the lamps' part is the one without them.
// `cells`: the pairs of an analytic light and a target with the most light
// also get cells, filled with rays through the scene, which must be committed.
// lights: the records of the scene's light table.
// `stop` (null: never) is asked now and then, by several threads. Once it is
// true it must stay true: the result is then incomplete, and the caller, which
// asks again afterwards, drops it.
constexpr size_t kCausticAimTargets = 32;
using CausticStop = std::function<bool()>;
PRISM_INTERNAL_API std::vector<float4> CausticTargets(SceneManager& scene, std::vector<LightRecord> const& lights,
                                                      bool cells = true, CausticStop const& stop = {});
// The same for a device, as PRISM_CAUSTIC_AIM says. Every device calls it for
// the first frame of a scene's state that traces light paths, with that
// frame's stop, and keeps the result for the state's later frames: other
// frames (CausticFrameBlocker, previews) cost no targets. Nothing when `stop`
// was true once.
PRISM_INTERNAL_API std::optional<std::vector<float4>> FrameCausticTargets(SceneManager& scene,
                                                                          std::vector<LightRecord> const& lights,
                                                                          CausticStop const& stop);

// In this process (tests): the calls of CausticTargets, and how often they
// looked at a smooth surface while splitting them into groups.
PRISM_INTERNAL_API uint64_t CausticTargetBuilds();
PRISM_INTERNAL_API uint64_t CausticGroupVisits();

} // namespace prism::device
