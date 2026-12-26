#pragma once

// Per-sample settings and results of the shared path tracer, and the limits of
// its light selection. Included by path_tracer.h, after PRISM_LIGHT_AOVS.

#include "types.h"

// Light contributions by the number of surface interactions before the
// light (noise analysis): environment or emission seen directly, light
// reaching the first hit, and everything that bounced more often.
static const uint kContributionVisible = 1u;
static const uint kContributionDirect = 2u;
static const uint kContributionIndirect = 4u;
static const uint kContributionAll = 7u;

inline float contributionWeight(uint contributions, int bounces)
{
    const uint kind = bounces == 0 ? kContributionVisible
                                   : (bounces == 1 ? kContributionDirect : kContributionIndirect);
    return (contributions & kind) != 0u ? 1.0f : 0.0f;
}

struct SampleSettings {
    // Radiance clamps (0 disables each). A contribution is light reaching
    // the camera along a path; its scattering events are the surface
    // vertices and the scattering events in media before the light (a light
    // seen by the camera has none; next-event estimation at the first hit and
    // light its BSDF sample reaches have one). Contributions of at most one
    // event are direct, the others indirect; each is scaled down so that its
    // brightest channel is at most directClamp or indirectClamp
    // (PathTracer::clampContribution). sampleClamp then limits the whole
    // sample the same way.
    float sampleClamp;
    float directClamp;
    float indirectClamp;
    float exposureScale;
    bool transparentEscapes;
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
    // The domes are no light where the camera sees them, directly or through
    // glass: the coverage is 1 minus what gets through to them
    // (PathState::clear).
    bool transparentBackground;
#endif
    uint contributions;     // kContribution* mask
    // Probabilistic NEE: from neeFromDepth on, NEE happens with probability
    // clamp(path weight, neeProbabilityMin, 1). 0 disables.
    float neeProbabilityMin;
    int neeFromDepth;
    // Spatial light selection (see PathTracer::pickLight); false: by power only.
    bool spatialLights;
    // Next-event estimation over every light of small tables at the first
    // hit (PathTracer::allLightsEntries); false: one light chosen.
    bool allLights;
    // Boundary probes from random walks in media behind sharp interfaces
    // (PathTracer::prepareProbes) and, with allLights, every light at the
    // walks' exits (exitLightsEntries); false: neither.
    bool mediumGuiding;
    // Luminance weights of the working space (light selection).
    float3 luminance;
    // The scale of media: the metres per scene unit in auto media units (MDL
    // volume coefficients per metre; the medium a path enters is scaled by it
    // once, PathTracer::crossInterface, and every distance travelled inside it
    // counts in metres), 1 in scene media units.
    float metersPerUnit;
    // Camera rays go through the pixel centre instead of a random point of
    // the pixel (PathTracer::cameraSample); every dimension is still drawn.
    bool pixelCenters;
    // How the camera rays are spread around their pixel (kPixelFilter*,
    // pixel_filter.h); without effect with pixelCenters.
    uint pixelFilter;
#if PRISM_FEATURE_SAMPLING_OPTIONS
    // Where next-event estimation chooses one light and the table holds a dome
    // and other lights: the dome is sampled at every such vertex and one other
    // light is chosen besides (PathTracer::beginVertex); false: one entry.
    bool separateDome;
    // Russian roulette (continuePath): 0 survival clamp(path weight, 0.05,
    // 0.95); 1 the same without the upper bound, so paths of weight 1 or more
    // always survive. Scattering in media and volumes has no upper bound in either
    // (walkSurvival).
    uint rouletteMode;
    // Sampler groups that are Sobol points (Sampler::sobolGroups).
    uint sobolGroups;
    // Dome samples below a reflection-only surface are folded above it
    // (PathTracer::foldedDomePdf); false: the dome's own distribution.
    bool domeFolding;
#endif
#if PRISM_FEATURE_CAUSTIC_PASS
    // The caustic pass (caustic.h): the light paths traced in this sample
    // index's round (0: none, and the path tracer runs as without the pass),
    // the total selection probability of the lights they start from
    // (LightTable::causticMass), and strategy isolation (kCausticDebug*; 0:
    // both strategies).
    uint causticPaths;
    float causticMass;
    uint causticDebug;
#endif
};

// Light tables with more entries pick between a column and its alias with
// the white noise (PathTracer::pickLight).
static const uint kPreciseLightPickEntries = 4096u;

// Next-event estimation over every light (PathTracer::allLightsEntries): for
// light tables of at most this many analytic lights, with or without a dome
// and without emissive triangles, at the first hit and at the vertices a
// chain of sharp scatterings reaches from it (PathState::sharpChain: each a
// delta event or a BSDF sample of at least kAllLightsSharpPdf, so what a
// mirror or a glass shows is lit like what the camera sees), before
// kAllLightsDepth. One light chosen per vertex keeps the camera's
// low-discrepancy points stratified over the whole pixel, not over the
// samples that chose a given light, so a textured gallery lit by two sphere
// lights was much noisier per sample than with both sampled, and so were the
// diffuse surfaces lit by a dome and a sphere light. Sampling all of them
// removes most of that error at a modest cost per sample. The image's mean
// error, which the caustics of those scenes set, gains little. Vertices after
// a rough scattering draw white noise and gain only the extra samples, at
// their full cost; larger tables cost more per vertex than they save.
static const uint kMaxAllLights = 3u;
static const int kAllLightsDepth = 8;
static const float kAllLightsSharpPdf = 100.0f;

// The approximate preview (PreviewRequest::approximate): the path's depth limit.
static const int kApproximateDepth = 5;

// Spatial light selection loops over the analytic lights: at most this many.
static const uint kMaxSpatialLights = 64u;

#if PRISM_FEATURE_SHADOW_CATCHER
// The objects a shadow ray meets (PathTracer::visible): all, the shadow
// catchers alone, or the others alone.
static const uint kBlockersAll = 0u;
static const uint kBlockersCatchers = 1u;
static const uint kBlockersObjects = 2u;
// The shadow on a catcher (PathTracer::catcherShadow): the light samples of
// the smallest groups, the probability of one more doubling, the most
// doublings, the draws one light sample is chosen from, and the sampler
// group of that choice. Beyond kMaxSpatialLights a light is drawn by its power
// alone, and one draw for kCatcherLightsPerDraw lights or fewer, up to the
// most, lets each group find the few that reach the point. kCatcherPathDraws
// is the most draws of the largest groups together.
static const uint kCatcherGroup = 4u;
static const float kCatcherContinue = 0.25f;
static const uint kCatcherLevels = 5u;
static const uint kCatcherDraws = 2u;
static const uint kCatcherLightsPerDraw = 4u;
static const uint kCatcherMostDraws = 256u;
static const uint kCatcherPathDraws = 4096u;
static const uint kCatcherChoiceGroup = 3u;
static const uint kCatcherSalt = 0x5c47c8e1u;
#endif

// Sums over the analytic lights at one shading point.
struct AnalyticLightSums {
    float importance;  // of lightImportance, for lights linked to the receiver
    float probability; // of the lights' table (power) selection probabilities
};

#if PRISM_LIGHT_AOVS
// The light AOVs of one sample (docs/hydra.md, "Light AOVs"), scaled as its
// colour (coverage, sample clamp, exposure) except the albedo:
//   albedo    the BSDF sample weight (an estimate of the directional albedo)
//             at the first vertex that is neither a cutout crossing nor a
//             sharp bounce (kAlbedoSharpPdf), times the weights of the sharp
//             bounces and crossings before it; 0 if the path ends first
//   emission  light reaching the camera before any scattering vertex:
//             emission, lights and the dome seen directly or through cutouts
//   diffuse   light whose first scattering vertex scattered it by a diffuse
//             lobe (MDL's bsdf_diffuse part, which includes diffuse
//             transmission) or into a scattering medium (subsurface)
//   specular  the rest: glossy and delta reflection and transmission
//   normal    the shading normal (world space, facing the ray) at the
//             albedo's vertex, or at the surface where the path ends before
//             one; 0 if the path leaves the scene first (the denoiser's
//             normal guide, docs/denoising.md)
// diffuse + specular + emission is the colour.
// The albedo AOV passes through BSDF samples that are delta or whose density
// is at least this (per steradian): MDL reports smooth glass and mirrors as
// glossy lobes of near-zero roughness. GGX reflection reaches it below a
// roughness of about 0.1.
static const float kAlbedoSharpPdf = 1000.0f;

struct LightAovSample {
    float3 albedo;
    float3 diffuse;
    float3 specular;
    float3 emission;
    float3 normal;
};
#endif

struct SampleResult {
    float3 color;
    float coverage;
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
    float3 through; // what gets through to the background, per channel
#endif
#if PRISM_LIGHT_AOVS
    LightAovSample aovs;
#endif
};

// Initial per-pixel random states of the render loops.
inline uint seedImage(uint x, uint y, uint width, uint seed) { return tea64((y * width) ^ seed, x); }
inline uint seedPass(uint x, uint y, uint width, uint seed) { return tea64((y * width) ^ seed, x); }
inline uint seedPreview(uint px, uint py, uint previewWidth, uint seed)
{
    return tea64(((py * previewWidth + px) ^ seed) ^ 0x9e3779b9u, (px + 0x85ebca6bu) ^ (py * 0xc2b2ae35u));
}
