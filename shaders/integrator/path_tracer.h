#pragma once

// The Prism path tracer, shared by every render device: compiled as C++ for
// the CPU device and as HLSL for the GPU devices (see types.h for the common
// subset of the two languages this file keeps to).
//
// PathTracer<Backend, Hit, Shading> traces with a device backend:
//
//   Hit      backend.intersect(PathRay)        prepared closest hit; hit.surface.valid
//   Shading  backend.prepare(Hit)              Material::prepare
//   MaterialResult backend.shade(Shading, MaterialQuery)   the material, once per vertex:
//                                               sample: the BSDF sampled at query.xi (materials
//                                                 without a sample point draw from backend.rng)
//                                               light: the BSDF towards query.lightWi, when
//                                                 evaluatesLight(query, sample)
//                                               medium: the medium behind the front face, when
//                                                 entersMedium(sample, front face) (valid
//                                                 false: none, or thin-walled), and
//                                                 whether it bounds an interior with
//                                                 its IOR; the BSDF refracts against
//                                                 query.outsideIor (nested dielectrics)
//   uint     backend.mediumObject(Hit)           the object of a hit (mediumObjectId)
//   bool     backend.supportsNee(Shading)
//   bool     backend.provenOpaque(Hit)
//   float    backend.cutoutOpacity(Hit)
//   bool     backend.thinTransmissive(Hit)     the material is a thin wall whose transmission
//                                                 may keep its direction (Material::thinTransmissive)
//   BsdfSample backend.thinSample(Hit, float4 xi)  such a material's BSDF sampled towards
//                                                 -hit.surface.d at xi (cutouts as null events
//                                                 from backend.rng), the hit as a shadow ray
//                                                 meets it (not prepared)
//   bool     backend.occludedByOpaque(PathRay)   any hit on always-opaque geometry
//                                                 (may conservatively return false)
//   bool     backend.mayHaveCutouts()             false: occludedByOpaque is exact
//   Hit      backend.intersectNonOpaque(PathRay)  closest hit on geometry that may
//                                                 transmit (may include opaque geometry)
//   float3   backend.environmentRadiance(float3 direction, float angularRadius)
//   EnvironmentLightSample backend.sampleEnvironment(float4 u, float angularRadius)
//   float    backend.environmentPdf(float3 direction)
//   uint     backend.lightCount()                 records of the light table (lights.h)
//   uint     backend.analyticLightCount()         the first records: analytic shapes
//   LightRecord backend.light(uint i)
//   float4   backend.lightAlias(uint i)           alias table over lightCount() + 1 entries
//                                                 (the last one: the dome)
//   float3   backend.lightTexture(uint texture, float2 st)
//   uint     backend.lightLinkMask(Hit)           categories of the hit for light linking
//   uint     backend.shadowLinkMask(Hit)          categories of the hit for shadow linking
//                                                 (both ~0u without linking)
//   bool     backend.neutralBackdrop(Hit)         the hit is on a backdrop that keeps light bounced
//                                                 to it neutral (with PRISM_FEATURE_NEUTRAL_BACKDROP)
//   bool     backend.shadowCatcher(Hit)           the hit is on a shadow catcher; backend.blockers
//                                                 picks the objects the shadow queries meet
//                                                 (kBlockers*; with PRISM_FEATURE_SHADOW_CATCHER)
//   bool     backend.onCurve(Hit)                the hit is on a curve (with PRISM_FEATURE_TRANSPARENT_BACKGROUND)
//   float    backend.emitterPdfArea(Hit)          selection density per unit area of a hit
//                                                 emissive triangle (0: not a light)
//   uint     backend.emitterSphere(Hit)           the kLightGeometric record of a hit emissive
//                                                 analytic sphere (kNoEmitterSphere: none)
//   bool     backend.varyingEmitters()            the light table may hold kLightVaryingEmission
//                                                 triangles (GPU: a compile-time constant, so
//                                                 kernels without them keep their code)
//   float3   backend.emitterRadiance(LightRecord, float2 barycentrics, PathRay ray, float distance)
//                                                 a kLightVaryingEmission triangle's emission at
//                                                 the point with these barycentrics, as `ray`
//                                                 reaching it at `distance` sees it (its
//                                                 footprint filters the textures), expected
//                                                 over cutouts
//   int      backend.maxDepth(), backend.rouletteDepth()
//   bool     backend.environmentMis()
//   bool     backend.lightLobes()             some light or dome has UsdLux diffuse or specular
//                                                 multipliers other than 1
//   EnvironmentLobes backend.environmentLobes(float3 direction, float angularRadius)
//   Rng      backend.rng                          white noise for materials and cutouts
//   bool     backend.dispersive(Hit)              the hit's material disperses (dispersion.h;
//                                                 with PRISM_FEATURE_DISPERSION)
//   void     backend.setDispersionWavelength(float) the wavelength (micrometres) the next
//                                                 materials shaded refract with; 0: none
//   float    backend.causticIor(Hit)              the IOR smooth transmissions of the hit's material
//                                                 refract with (Material::smoothRefractionIor;
//                                                 with PRISM_FEATURE_CAUSTIC_PASS); 0: none are
//                                                 smooth
//   float    backend.causticIorAt(Hit, float)     the same at a wavelength (micrometres; 0: none),
//                                                 with PRISM_FEATURE_DISPERSION
//   uint     backend.causticAimTargets(), float4 backend.causticAimEntry(uint)
//                                                 where light paths are aimed at (caustic.h,
//                                                 with PRISM_FEATURE_CAUSTIC_AIM); 0 targets: nowhere
//   uint     backend.causticSunList()             the entry where the discs of distant lights start
//                                                 (with PRISM_FEATURE_CAUSTIC_SUN); 0: none
//
// The integrator's own dimensions (pixel, lens, BSDF, light and roulette
// samples) come from the low-discrepancy `path.sampler`, set up per pixel and
// sample by the device; the decisions are those of the original recursive
// CPU integrator (since removed), in one loop.
//
// The path is explicit state (PathState) advanced by step functions in the
// order of the original single loop; see "The steps of a path" below.
//
// GPU compilers inline every call, and each material call expands to the code
// of every material in the scene: keep exactly one call site per backend
// material function (prepare, shade, cutoutOpacity).

#include "types.h"
#include "lights.h"
#if PRISM_FEATURE_DISPERSION
#include "dispersion.h"
#endif

// Light AOVs (albedo, diffuse, specular, emission; LightAovSample):
// compiled in with PRISM_LIGHT_AOVS 1 (the CPU backend always, the GPU
// kernels in a variant built when a render asks for them) and gathered when
// PathTracer::aovs is set. Without them the path tracer is the code it was
// before (the GPU kernels compile at -O0: the same source structure keeps
// their SPIR-V, and so the driver's code, unchanged).
#ifndef PRISM_LIGHT_AOVS
#define PRISM_LIGHT_AOVS 0
#endif

// The CPU backend's render profile (src/core/render_profile.h) times a stage from
// here to the end of the enclosing block; it expands to nothing elsewhere, so
// the GPU kernels' source is unchanged after preprocessing.
#ifndef PRISM_PROFILE
#define PRISM_PROFILE(stage)
#endif

// The Vulkan cost profile's statements (PRISM_COST_*, shaders/gpu/vulkan/cost_profile.hlsl):
// nothing elsewhere. Every PRISM_COST line is left out of other GPU kernels (gpu::AssembleShader).
#ifndef PRISM_COST_START // PRISM_COST
#define PRISM_COST_START(name) // PRISM_COST
#define PRISM_COST_ADD(stage, name) // PRISM_COST
#define PRISM_COST_COUNT(counter) // PRISM_COST
#define PRISM_COST_TRACE(name) // PRISM_COST
#define PRISM_COST_SURFACE_BEGIN() // PRISM_COST
#define PRISM_COST_SURFACE_SHADED(nullEvent) // PRISM_COST
#define PRISM_COST_EXTEND_BEGIN(name) // PRISM_COST
#define PRISM_COST_EXTEND_END(name, inMedium) // PRISM_COST
#define PRISM_COST_PATH_END_IF(ended) // PRISM_COST
#endif // PRISM_COST
// Light reaching the camera (PathTracer::gather, gatherDirect); `clean`: the
// same light without the objects on its way (PathTracer::neutralBounce).
#if PRISM_FEATURE_NEUTRAL_BACKDROP
#define PRISM_GATHER(c, clean) gather(c, clean)
#define PRISM_GATHER_DIRECT(c, diffuse, clean) gatherDirect(c, diffuse, clean)
#else
#define PRISM_GATHER(c, clean) gather(c)
#define PRISM_GATHER_DIRECT(c, diffuse, clean) gatherDirect(c, diffuse)
#endif

// A thin wall's transmission keeps the ray's direction (crossesThinWall)
// when the cosine between them is at least 1 - kThinWallStraight (under a
// degree). The tiny roughness MDL keeps for smooth glass deflects far less;
// rough thin walls deflect far more and keep blocking shadow rays.
static const float kThinWallStraight = 1e-4f;

// Direction wi continues the ray direction d straight through a thin wall
// (kThinWallStraight; unnormalised vectors).
inline bool thinWallStraight(float3 d, float3 wi)
{
    const float length = sqrt(dot(d, d) * dot(wi, wi));
    return length > 0.0f && dot(d, wi) >= (1.0f - kThinWallStraight) * length;
}
// Decorrelates thinWallPoint's hash from the generator's other uses.
static const uint kThinWallSalt = 0x9e3779b9u;

inline float powerHeuristic(float a, float b)
{
    const float scale = max(a, b);
    if (!(scale > 0.0f) || !isfinite(scale)) return 0.0f;
    a /= scale;
    b /= scale;
    const float aa = a * a;
    const float bb = b * b;
    return aa + bb > 0.0f ? aa / (aa + bb) : 0.0f;
}

// A ray's origin moved off the surface it leaves, to the side of
// `direction`: along the geometric normal by 256 float steps of each
// coordinate (Waechter and Binder, "A Fast and Robust Method for Avoiding
// Self-Intersection", Ray Tracing Gems, ch. 6), plus the rounding error of
// the hit point itself (o + t d: a few steps of |o| + t) and of an analytic
// sphere's intersection (a few steps of its radius). The ray then starts
// at t = 0. A fixed tnear (1 mm in metre scenes) skipped surfaces closer than
// that: rays passed through objects touching another (eggs in a clear plastic
// tray) and through shells thinner than that.
inline float offsetCoordinate(float p, float n)
{
    const int steps = int(256.0f * n);
    const float moved = asfloat(uint(int(asuint(p)) + (p < 0.0f ? -steps : steps)));
    return abs(p) < 1.0f / 32.0f ? p + n * (1.0f / 65536.0f) : moved;
}

inline float3 offsetRayOrigin(SurfaceHit hit, float3 direction)
{
    float3 n = isZero(hit.n_g) ? hit.n : hit.n_g;
    if (dot(n, direction) < 0.0f) n = -n;
    const float3 p = float3(offsetCoordinate(hit.p.x, n.x), offsetCoordinate(hit.p.y, n.y),
                            offsetCoordinate(hit.p.z, n.z));
    return p + n * hit.offsetError;
}

// SceneManager::spawnRay
inline PathRay spawnRay(SurfaceHit hit, float3 direction, bool nullEvent)
{
    PathRay result;
    result.ray = makeRay(offsetRayOrigin(hit, direction), direction);
    result.ray.tnear = 0.0f;
    result.footprint = emptyFootprint();
    result.footprint.width = max(length(hit.dpdx), length(hit.dpdy));
    result.footprint.spread = hit.ray_footprint.spread;
    if (nullEvent && hit.ray_footprint.exact) {
        result.footprint = hit.ray_footprint;
        result.footprint.dOdx = hit.dpdx;
        result.footprint.dOdy = hit.dpdy;
        result.footprint.width = max(length(hit.dpdx), length(hit.dpdy));
    } else {
        result.footprint.exact = false;
    }
    return result;
}

#if PRISM_FEATURE_CAUSTIC_SUN
// Where the line through y along the unit d meets the plane of a wall that a
// ray near this line hit: beside the hit, as far as the ray started off its
// surface.
inline float3 causticCrossing(SurfaceHit hit, float3 y, float3 d)
{
    const float3 n = isZero(hit.n_g) ? hit.n : hit.n_g;
    const float slope = dot(d, n);
    return abs(slope) > 1e-6f ? y + d * (dot(hit.p - y, n) / slope) : y;
}
#endif

// A shadow ray from `hit` towards the point at `distance` along `direction`
// (infinity: along the direction; nullEvent as in spawnRay). It aims from the
// spawned origin, which sits off the surface, at that point and ends just
// short of it. Measured from the surface point instead, the ray missed the
// point by the origin's offset: at an emitter seen at a grazing angle, or
// close to one, it met the emitter's own surface before its end and the
// light was shadowed by itself.
inline PathRay spawnShadowRay(SurfaceHit hit, float3 direction, float distance, bool nullEvent)
{
    PathRay result = spawnRay(hit, direction, nullEvent);
    if (!isfinite(distance)) return result;
    const float3 toLight = hit.p + direction * distance - result.ray.origin;
    const float length2 = dot(toLight, toLight);
    if (!(length2 > 0.0f)) {
        result.ray.tfar = 0.0f;
        return result;
    }
    const float reach = sqrt(length2);
    result.ray.direction = toLight / reach;
    result.ray.tfar = reach * (1.0f - 1e-4f);
    return result;
}

// What is left of `distance` past `travelled`. Infinity stays as it is: a
// Vulkan driver may assume that no arithmetic sees one, and the shadow ray
// then got a NaN direction and met no occluder.
inline float distanceLeft(float distance, float travelled)
{
    return isfinite(distance) ? distance - travelled : distance;
}

// The angular footprint of a direction (environment lookups).
inline float angularRadius(RayFootprint footprint) { return max(0.0f, footprint.spread); }

#include "camera.h"
#include "pixel_filter.h"
#include "sample_types.h"
#include "media.h"
#if PRISM_FEATURE_VOLUMES
#include "volumes.h"
#endif
#if PRISM_FEATURE_MNEE
#include "mnee.h"
#endif
#if PRISM_FEATURE_CAUSTIC_PASS
#include "caustic.h"
#endif

struct TraceResult {
    Spectrum radiance; // the film's working-space RGB
    uint outcome;      // kPrimary*
};

#if PRISM_FEATURE_NEUTRAL_BACKDROP
// Bits of PathState::backdrop: the path first scattered on a neutral backdrop;
// something else has scattered it.
static const uint kBackdropFirst = 1u;
static const uint kBackdropNot = 2u;
#endif

// Everything a path carries from one bounce to the next. The step functions
// of PathTracer read and update it; a wavefront integrator would keep it in
// memory between its kernels. (The white-noise state the materials draw from
// is backend.rng; it would travel with this state.)
struct PathState {
    PathRay ray;               // the next segment to trace
    Sampler sampler;           // the path's low-discrepancy dimensions
    Spectrum radiance;         // gathered so far
    Spectrum weight;           // product of the scattering weights so far
    Spectrum throughput;       // roulette state, as in the recursive form
#if PRISM_FEATURE_DISPERSION
    // The wavelength (micrometres) dispersive materials refract the path
    // with since its first dispersive vertex, from where on it carries the
    // channels with that wavelength's weights (beginDispersion); 0 before.
    float dispersionWavelength;
#endif
    // The last scattering vertex, for MIS against next-event estimation of
    // the light the next segment may hit.
    float3 previousPosition;
    float previousPdf;         // BSDF density of the segment's direction
    // With light lobes: per channel, the diffuse part of the BSDF that sampled
    // the segment (MaterialResult::sampleDiffuse); 0 for camera rays.
    float3 previousDiffuse;
    float previousNeeProbability;
    bool previousNee;          // that vertex sampled lights: weight hits with MIS
    bool previousAllLights;    // ... every light, each with selection probability 1
#if PRISM_FEATURE_SAMPLING_OPTIONS
    bool previousSeparate;     // ... the dome with probability 1 and one other light (SurfaceVertex::separate)
    // ... sampled the dome folded (SurfaceVertex::fold) about its geometric
    // and shading normals (foldedDomePdf).
    bool previousFold;
    float3 previousNg;
    float3 previousNs;
#endif
    bool sharpChain;           // every scattering so far was sharp (kAllLightsSharpPdf)
    uint receiver;             // light-link categories of the last surface
    int depth;                 // scattering vertices so far
    int nullCrossings;         // cutout crossings in a row (environment MIS)
    int volumeEvents;          // scattering events inside media
#if PRISM_FEATURE_VOLUMES
    int volumeScatters;        // of which in heterogeneous volumes (maxVolumeDepth)
    float3 volumeGlow;         // the volumes' emission while `tracking` (renderSample)
#endif
    // The medium the path travels in (entered through a front face), traced
    // as a random walk with spectral (hero channel) MIS: the innermost
    // interior's (activateMedium).
    bool inMedium;
    MediumCoefficients medium;
#if PRISM_FEATURE_MATCHED_BOUNDARY
    // The path entered that medium through an index-matched boundary: a
    // smooth transmission that kept its direction and weight (no reflection,
    // no tint). Next-event estimation from its scattering events crosses
    // that boundary (matchedBoundaryLights, mediumLights).
    bool matchedBoundary;
    // The last scattering event sampled lights (mediumLights): the previous*
    // fields hold its MIS state, which a straight exit through the boundary
    // keeps for the light the segment after it meets (continuePath).
    bool mediumNee;
#endif
#if PRISM_FEATURE_MEDIUM_GUIDING
    // Boundary probes (kGuideSharpPdf): the IOR inside over the IOR outside
    // the sharp interface the path entered the medium through; 0: none.
    float guideEta;
    // The cones of the probes the walk's last scattering event could fork
    // (kMaxProbeLights; their probabilities, 0: none), the phase density of
    // the walk's direction and the direction it scattered from.
    float3 guideAxis0;
    float3 guideAxis1;
    float3 guideAxis2;
    float3 guideOneMinusCos;
    float3 guideProbability;
    float guidePhase;
    float3 guideForward;
    uint probesPending;        // probes still to run from the walk (bits)
    // The walk's weight of the analytic lights crossed after its exit vertex
    // (1: all of it).
    float lightMis;
    // This path is a probe (PathTracer::walk holds the walk it forked from),
    // past its exit vertex (probeExited); the phase density of its direction
    // and the probes' density of it.
    bool probe;
    bool probeExited;
    float probePhase;
    float probeDensity;
#endif
#if PRISM_NESTED_DIELECTRICS
    // The interiors the path is in (kMediumStackSize): their objects
    // (mediumObjectId) and IORs, innermost last, and the medium of the one
    // around the innermost.
    uint mediumCount;
    uint mediumObject0;
    uint mediumObject1;
    uint mediumObject2;
    float mediumIor0;
    float mediumIor1;
    float mediumIor2;
    MediumCoefficients outerMedium;
#endif
#if PRISM_FEATURE_MNEE
    // Manifold next-event estimation (mneeAdvance): -1 none; 0 the path left
    // a vertex x where it may connect through smooth glass; 1 .. kMneeMaxVertices
    // the transmissions through smooth glass since (front face, then back
    // face). With x's ray origin, the path's first direction from it, x's
    // depth and whether it sampled every light.
    int mneeCount;
    float3 mneeOriginP;
    float3 mneeOriginNg;
    float3 mneeOriginN;
    float mneeOriginError;
    float3 mneeFirst;
    int mneeDepth;
    bool mneeAllLights;
    // x's BSDF density of mneeFirst (0: a delta lobe, which MNEE leaves to
    // the path tracer), and the weight and dome split of its light selection
    // (mneeLightDensity).
    float mneePdf;
    float mneeNeeProbability;
    bool mneeSeparate;
#endif
#if PRISM_FEATURE_CAUSTIC_PASS
    // The caustic pass (caustic.h, PathTracer::causticAdvance): the path may
    // be one the pass weighs (its first vertex z a rough reflection outside
    // every interior, every vertex since smooth); z's density P_E; the smooth
    // vertices since z; the interiors since (CausticInterior).
    bool causticCandidate;
    float causticDensity;
    int causticChain;
    int causticInterior;
    uint causticObject;
#if PRISM_FEATURE_CAUSTIC_SUN
    // A point of the line the next segment is on: the vertex it left, or where
    // a thin wall since turned the line. Not the ray's origin, which lies off
    // the surface: far from the origin of the scene by more than the size of
    // small glass.
    float3 causticLine;
#endif
#endif
#if PRISM_FEATURE_NEUTRAL_BACKDROP
    uint backdrop;             // kBackdrop*
    float3 backdropWeight;     // weight where the path last left the backdrop (kBackdropFirst)
#endif
#if PRISM_FEATURE_SHADOW_CATCHER
    // The first shadow catcher the camera path crossed (crossCatcher): its
    // shadow s, which scales the light found behind it, and the light found
    // before it (with light AOVs all of it emission).
    bool caught;
    float shadow;
    Spectrum shadowFront;
#if PRISM_FEATURE_VOLUMES
    float3 shadowFrontGlow;
#endif
#endif
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
    // The camera sees through all the path crossed (transparentBackground):
    // cutouts and transmissions that are not diffuse. A light visible to the
    // camera covers what lies behind it. What gets through to the background.
    bool clear;
    bool covered;
    float3 background;
#endif
    uint outcome;              // kPrimary*
    bool tracking;             // primary outcome still unresolved
    bool active;               // false: the path has ended
#if PRISM_LIGHT_AOVS
    // Light AOVs (PathTracer::aovs; LightAovSample).
    LightAovSample aov;
    bool aovPrimary;           // no scattering vertex yet (cutout crossings do not count)
    float3 firstDiffuse;       // per channel: the diffuse part of the first vertex's continuation
    bool albedoOpen;           // the albedo's vertex is still ahead
    float3 albedoWeight;       // delta, crossing and roulette weights before it
#endif
};

// Next-event estimation at one surface vertex: the light sample, drawn
// before the material runs so that one material invocation (backend.shade)
// both samples the BSDF and evaluates it towards the light.
struct LightConnection {
    float3 wi;
    float3 radiance;           // with light lobes: as diffuse lobes see it
    float3 radianceSpecular;   // with light lobes: as glossy lobes see it
    float distance;            // infinity: the dome or a distant light
    float pdf;                 // neeProbability * selection * light density
    uint shadowBit;            // shadow-link category of the light (0: all)
    bool delta;
    bool valid;                // the BSDF is evaluated and a shadow ray traced
#if PRISM_FEATURE_MNEE
    // The sample may connect through smooth glass (mneeConnect): a light
    // MNEE handles (mneeLight), picked with a nonzero probability, a
    // geometrically valid point on it, from a vertex where MNEE runs.
    bool mneeCandidate;
    uint mneeRecord;
#endif
#if PRISM_FEATURE_CAUSTIC_PASS
    // The light is one the caustic pass traces from (causticLightEligible).
    bool causticLight;
#endif
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
    // The dome through a surface the camera sees through: the background,
    // which the path finds by its own ray (extend), but for diffuse lobes.
    bool background;
#endif
};

// What the steps of one surface bounce share.
struct SurfaceVertex {
    uint receiver;             // light-link categories of the surface
    bool canNee;
    float neeProbability;      // next-event estimation is a strategy with this weight
    // The sampler position after the BSDF's sample point: a cutout crossing
    // uses no light sample, so it rewinds to here.
    uint samplerDimension;
    bool doNee;                // a light sample is drawn (vertexLight)
    LightPick pick;            // the light chosen and its selection probability
    // Next-event estimation over every light (PathTracer::allLightsEntries):
    // one connection per entry (lights), with selection probability 1, their
    // samples from one sampler group (lightGroup) with their own scrambles.
    bool allLights;
    uint lights;
    uint lightGroup;
#if PRISM_FEATURE_SAMPLING_OPTIONS
    // The dome sampled on its own (SampleSettings::separateDome): connection 0 the
    // dome with selection probability 1, connection 1 the light `pick` chosen
    // among the other entries (pick.pmf conditioned on not choosing the dome).
    bool separate;
    // Dome samples are folded about the surface (foldedDomePdf): the material
    // only reflects (SampleSettings::domeFolding).
    bool fold;
#endif
};

template <typename Backend, typename Hit, typename Shading>
struct PathTracer {
    Backend backend;
    PathState path;
#if PRISM_FEATURE_MEDIUM_GUIDING
    PathState walk;            // the walk probes fork from (path.probe)
#endif
    // Constant over a path (set by beginPath).
    SampleSettings settings;
    bool mis;                  // environment MIS and next-event estimation
    int maxDepth;
    int rouletteDepth;
    bool spatial;              // spatial light selection
    uint allLightEntries;      // next-event estimation over every light: the entries (0: one chosen)
#if PRISM_FEATURE_SAMPLING_OPTIONS
    // The dome sampled at every vertex besides one other light (SampleSettings::separateDome): the
    // probability with which the table would choose a light other than the dome (0: off).
    float nonDomeProbability;
#endif
#if PRISM_FEATURE_MEDIUM_GUIDING
    uint exitLightEntries;     // ... where a walk leaves a scattering medium (exitLightsEntries)
#endif
    bool lobes;                // UsdLux diffuse / specular light multipliers (backend.lightLobes)
#if PRISM_FEATURE_MNEE
    // Manifold next-event estimation runs (backend.mneeEnabled, with MIS).
    bool mneeOn;
    // connectLight left the light sample to MNEE (its contribution was zero
    // or its shadow ray blocked).
    bool mneeSeed;
    // The path tracer's weight at the emitter the last segment hit
    // (crossedLights); 1 where MNEE does not estimate it.
    float mneeHitWeight;
    // The path M found (mneeSolve): its glass hits, their IORs and frames,
    // and the solved direction leaving each.
    Hit mneeHit0;
    Hit mneeHit1;
    float3 mneeOut0;
    float3 mneeOut1;
    // A connection found at the vertex (mneeConnect), its BSDF still to be
    // evaluated: the direction from x, the rest of the contribution and
    // the chain's length.
    bool mneePending;
    float3 mneeWi;
    float3 mneeLight;
    int mneeChain;
    float mneeGeometry;  // |d omega_x / dA_y| of the connection
    float mneeDensity;   // the light sample's density per unit area at y
#if PRISM_FEATURE_NEUTRAL_BACKDROP
    float3 mneeRadiance; // the light's radiance, without the glass
#endif
#ifdef PRISM_FUSED_LIGHTS
    // The second light sample's (one call evaluates both).
    bool mneePending2;
    float3 mneeWi2;
    float3 mneeLight2;
    int mneeChain2;
    float mneeGeometry2;
    float mneeDensity2;
#if PRISM_FEATURE_NEUTRAL_BACKDROP
    float3 mneeRadiance2;
#endif
#endif
#endif
#if PRISM_FEATURE_NEUTRAL_BACKDROP
    // The surface being shaded is a neutral backdrop the camera sees, directly
    // or by way of the backdrop alone.
    bool backdropVertex;
#endif
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
    // The segment crossed a light visible to the camera (crossedLights).
    bool crossedVisible;
#endif
#if PRISM_LIGHT_AOVS
    bool aovs;                 // gather the light AOVs (set by the caller; beginPath keeps it)
#endif
#if PRISM_FEATURE_VOLUMES
    // The segment crossedLights weighs overlaps a volume: each light it
    // crosses is seen through that volume's transmittance (volumeLightTransmittance).
    bool crossVolumes;
#endif
#if PRISM_FEATURE_CAUSTIC_PASS
    // The caustic pass runs this round (SampleSettings::causticPaths, with
    // MIS); the camera as it projects (set by renderSample and
    // traceCausticPath); the camera ray's origin, or the light path's lens
    // point (world, and on the lens disk).
    bool causticRound;
    CausticView causticView;
    float3 causticEyePoint;
    float2 causticLens;
    // A light path's hit as the camera sees it (causticSees): the hit, its
    // pixel and the weight that goes with it (pickFilteredPixel), the distance
    // to the eye point, the near clip's distance there and the direction to
    // the eye.
    Hit causticSeen;
    uint causticPixel;
    float causticPixelWeight;
    float causticDistance;
    float causticNear;
    float3 causticToEye;
#endif

    // The transmittance of a shadow ray: stochastic transmission through
    // cutouts, and through thin walls whose transmission keeps the direction
    // (smooth thin glass: no refraction, so the straight ray stays the light
    // path), weighted by a sample of the wall's BSDF (crossesThinWall).
    // Opaque geometry anywhere on the ray blocks it whatever cutouts lie in
    // front, so a cheap any-hit query on opaque geometry comes first.
    // Shadow rays end at shadow.ray.tfar (lights at a finite distance).
    // Surfaces outside a light's shadow-link category (shadowBit, 0: all
    // surfaces) let its light through. 0: blocked.
    float3 visible(PathRay shadow, uint shadowBit)
    {
        PRISM_PROFILE(ShadowRay);
        PRISM_COST_COUNT(kCountShadowRays);
        if (backend.occludedByOpaque(shadow)) return (float3)0.0f;
#if PRISM_FEATURE_VOLUMES
        // The volumes along the ray (ratio tracking; one stream drawn only
        // where the ray meets a volume's box).
        float3 transmittance = (float3)1.0f;
#if PRISM_FEATURE_SHADOW_CATCHER
        const bool meetsVolumes = backend.volumeCount() > 0u && backend.blockers != kBlockersCatchers;
#else
        const bool meetsVolumes = backend.volumeCount() > 0u;
#endif
        if (meetsVolumes &&
            volumesOverlap(backend, shadow.ray.origin, shadow.ray.direction, shadow.ray.tnear, shadow.ray.tfar)) {
            bool capped = false;
            transmittance = volumeTransmittance(backend, shadow.ray.origin, shadow.ray.direction, shadow.ray.tnear,
                                                shadow.ray.tfar, volumeSeed(), capped);
            if (capped) backend.volumeStepCap();
            if (!(maxComponent(transmittance) > 0.0f)) return (float3)0.0f;
        }
        if (!backend.mayHaveCutouts()) return transmittance;
#else
        if (!backend.mayHaveCutouts()) return (float3)1.0f;
#endif
        const float3 direction = shadow.ray.direction;
        float remaining = shadow.ray.tfar;
        // Where a ray to a light at a finite distance ends: each segment after
        // a crossing aims at it from its own origin (as spawnShadowRay does).
        // That origin sits off the crossed surface, so a segment continued
        // along the direction ran beside the first one and met an emitter seen
        // at a grazing angle before its end: the CPU, whose crossing query
        // also finds opaque geometry, shadowed lights behind cutouts by
        // themselves.
        const bool bounded = isfinite(shadow.ray.tfar);
        const float3 end = shadow.ray.origin + direction * (bounded ? shadow.ray.tfar : 0.0f);
#if !PRISM_FEATURE_VOLUMES
        float3 transmittance = (float3)1.0f;
#endif
        for (int crossings = 0; crossings < 64; ++crossings) {
            PRISM_COST_START(costShadow);
            const Hit hit = backend.intersectNonOpaque(shadow);
            PRISM_COST_ADD(kCostShadowTrace, costShadow);
            PRISM_COST_COUNT(kCountShadowTraces);
            if (!hit.surface.valid) return transmittance;
            const bool casts = shadowBit == 0u || (backend.shadowLinkMask(hit) & shadowBit) != 0u;
#if PRISM_FEATURE_THIN_WALLS
            if (casts && backend.thinTransmissive(hit)) {
                // The sample decides the wall's cutout too (a null event).
                const BsdfSample s = backend.thinSample(hit, thinWallPoint());
                if (!crossesThinWall(s, direction)) return (float3)0.0f;
                transmittance *= s.color;
                if (!(maxComponent(transmittance) > 0.0f)) return (float3)0.0f;
            } else
#endif
            if (casts) {
                if (backend.provenOpaque(hit)) return (float3)0.0f;
                PRISM_COST_START(costOpacity);
                const float opacity = saturate(backend.cutoutOpacity(hit));
                PRISM_COST_ADD(kCostCutoutOpacity, costOpacity);
                PRISM_COST_COUNT(kCountCutoutCalls);
                if (opacity >= 1.0f || (opacity > 0.0f && backend.rng.next() < opacity)) return (float3)0.0f;
            }
            remaining -= hit.surface.t;
            shadow = spawnRay(hit.surface, direction, true);
            if (bounded) {
                const float3 toEnd = end - shadow.ray.origin;
                remaining = dot(toEnd, direction) > 0.0f ? length(toEnd) : 0.0f;
                if (remaining > 0.0f) shadow.ray.direction = toEnd / remaining;
            }
            shadow.ray.tfar = remaining;
            if (!(remaining > shadow.ray.tnear)) return transmittance;
        }
        return (float3)0.0f;
    }

#if PRISM_FEATURE_THIN_WALLS || PRISM_FEATURE_MNEE
    // A white-noise sample point for a shadow ray's thin wall: hashed from
    // the generator's next state, since consecutive values of the generator
    // (a 24-bit LCG) are correlated across the point's four dimensions.
    float4 thinWallPoint()
    {
        backend.rng.next();
        uint h = hashUint(backend.rng.state ^ kThinWallSalt);
        const float x = uintToUnit(h);
        h = hashUint(h);
        const float y = uintToUnit(h);
        h = hashUint(h);
        const float z = uintToUnit(h);
        h = hashUint(h);
        return float4(x, y, z, uintToUnit(h));
    }
#endif
#if PRISM_FEATURE_THIN_WALLS

    // Whether a BSDF sample at a thin wall (Material::thinTransmissive) keeps
    // the ray's direction `d`: a cutout's null event, or a transmission whose
    // direction is d's within kThinWallStraight. Smooth MaterialX glass is a
    // glossy lobe of tiny roughness in MDL (roughness clamped above zero), so
    // its transmission is not a delta event and its evaluation is zero:
    // sampling is what finds it. The sample weight is an unbiased estimate of
    // the wall's straight transmission. Shadow rays cross such walls with it
    // (visible), and a path that crosses one this way keeps the MIS state of
    // the vertex before (continuePath), whose light samples now reach lights
    // behind the wall.
    bool crossesThinWall(BsdfSample s, float3 d)
    {
        if (!s.scattered) return false;
        if (s.null_event) return true;
        if (!s.transmitted) return false;
        const float length = sqrt(dot(s.wi, s.wi));
        return length > 0.0f && dot(s.wi, normalize(d)) >= (1.0f - kThinWallStraight) * length;
    }
#endif

    // The light table entry for the selection number u (lightCount() > 0).
    // Small tables take the column and the choice between it and its alias
    // from u alone. Sample numbers lie on a 24-bit grid, so above
    // kPreciseLightPickEntries entries u reaches each column only a few
    // times (18 at a million entries) and the fraction left in it is that
    // coarse: entries came out with other probabilities than the table's,
    // which MIS assumes (a dome lit a desk too
    // brightly). Large tables draw the column (uniformly, by rejection) and
    // the choice from the white noise instead. Another dimension of the same
    // sample point is no good: at the column's scale it is nearly a function
    // of u.
#if PRISM_FEATURE_SAMPLING_OPTIONS
    LightPick pickLight(float u) { return pickFrom(u, 0u, backend.lightCount() + 1u); }

    // pickLight over the alias table of `entries` entries at `base` of the
    // alias buffer (separateDome: the records without the dome, whose
    // probabilities are conditioned on not choosing it).
    LightPick pickFrom(float u, uint base, uint entries)
#else
    LightPick pickLight(float u)
#endif
    {
#if !PRISM_FEATURE_SAMPLING_OPTIONS
        const uint entries = backend.lightCount() + 1u;
#endif
        uint column;
        float choice;
        if (entries > kPreciseLightPickEntries) {
            const uint limit = (16777216u / entries) * entries;
            uint bits = 0u;
            for (int attempt = 0; attempt < 8; ++attempt) {
                bits = uint(backend.rng.next() * 16777216.0f);
                if (bits < limit) break;
            }
            column = bits % entries;
            choice = backend.rng.next();
        } else {
            const float scaled = u * float(entries);
            column = min(uint(scaled), entries - 1u);
            choice = scaled - float(column);
        }
#if PRISM_FEATURE_SAMPLING_OPTIONS
        const float4 entry = backend.lightAlias(base + column);
#else
        const float4 entry = backend.lightAlias(column);
#endif
        LightPick pick;
        pick.index = choice < entry.x ? column : asuint(entry.y);
#if PRISM_FEATURE_SAMPLING_OPTIONS
        pick.pmf = backend.lightAlias(base + pick.index).z;
#else
        pick.pmf = backend.lightAlias(pick.index).z;
#endif
        return pick;
    }

    // Spatial light selection, when enabled and the scene has 2 to
    // kMaxSpatialLights analytic lights: an analytic light picked by the
    // alias table is picked again among the analytic lights in proportion to
    // lightImportance at the shading point (lights it cannot reach are never
    // picked). The analytic lights keep their total probability; emissive
    // triangles and the dome keep theirs. A mixture with power selection was
    // measured worse: the importance is zero only where a light cannot reach.
    bool spatialSelection(bool enabled)
    {
        const uint count = backend.analyticLightCount();
        return enabled && count > 1u && count <= kMaxSpatialLights;
    }

    float linkedImportance(LightRecord light, float3 p, uint receiver)
    {
        if (light.info.w != 0u && (receiver & light.info.w) == 0u) return 0.0f;
        const float importance = lightImportance(light, p, settings.luminance);
#if PRISM_FEATURE_SHAPED_LIGHTS
        if ((light.info.y & kLightShaped) == 0u || !(importance > 0.0f)) return importance;
        const LightShaping s = lightShaping(light);
        const float radius = lightBoundingRadius(light);
        const float shaped = importance * shapingImportance(s, p, xyz(light.p0), radius);
        return s.profileSize != 0u && shaped > 0.0f ? shaped * iesImportance(s, p, xyz(light.p0), radius) : shaped;
#else
        return importance;
#endif
    }

    // A bound on the IES factor toward p of a light of bounding radius
    // `radius` around `center`: the largest row maximum of its grid over the
    // theta range the light subtends (the scale alone over wide ranges).
    float iesImportance(LightShaping s, float3 p, float3 center, float radius)
    {
        const float3 d = p - center;
        const float dist = length(d);
        if (!(dist > radius)) return s.iesScale;
        const float theta = acos(clamp(dot(s.axis, d / dist), -1.0f, 1.0f));
        const float spread = lightSpread(radius, dist);
        const float lo = max(0.0f, iesTheta(s, max(0.0f, theta - spread)));
        const float hi = min(kPi, iesTheta(s, min(kPi, theta + spread)));
        if (lo > kPi || hi < 0.0f) return 0.0f;
        const uint width = s.profileSize & 0xffffu;
        const uint height = s.profileSize >> 16u;
        const float step = kPi / float(height - 1u);
        const uint j0 = min(height - 1u, uint(lo / step));
        const uint j1 = min(height - 1u, uint(ceil(hi / step)));
        if (j1 > j0 + 32u) return s.iesScale;
        float bound = 0.0f;
        for (uint j = j0; j <= j1; ++j) bound = max(bound, iesTexel(s.profile, width * height + j));
        return bound * s.iesScale;
    }

    // UsdLuxShapingAPI (light_shaping.h, LightShaping): the shaping block of a
    // kLightShaped light, and its factor along e (unit, leaving the light).
    LightShaping lightShaping(LightRecord light)
    {
        const uint base = backend.lightCount() + 1u + 4u * asuint(light.lobes.z);
        return lightShapingFrom(backend.lightAlias(base), backend.lightAlias(base + 1u),
                                backend.lightAlias(base + 2u), backend.lightAlias(base + 3u));
    }

    float iesTexel(uint profile, uint index)
    {
        const float4 q = backend.lightAlias(backend.lightCount() + 1u + profile + index / 4u);
        const uint c = index & 3u;
        return c == 0u ? q.x : (c == 1u ? q.y : (c == 2u ? q.z : q.w));
    }

    float3 shapingFactor(LightRecord light, float3 e)
    {
        const LightShaping s = lightShaping(light);
        float3 factor = shapingConeFocus(s, e);
        if (s.profileSize != 0u && maxComponent(factor) > 0.0f) {
            const float2 angles = iesAngles(s, e);
            const uint width = s.profileSize & 0xffffu;
            const IesLookup l = iesGridLookup(angles.x, angles.y, width, s.profileSize >> 16u);
            float ies = 0.0f;
            if (l.valid) {
                const uint row0 = l.j0 * width;
                const uint row1 = row0 + width;
                const float top = lerpScalar(iesTexel(s.profile, row0 + l.i0), iesTexel(s.profile, row0 + l.i1), l.tx);
                const float bottom =
                    lerpScalar(iesTexel(s.profile, row1 + l.i0), iesTexel(s.profile, row1 + l.i1), l.tx);
                ies = lerpScalar(top, bottom, l.ty);
            }
            factor = factor * (ies * s.iesScale);
        }
        return factor;
    }

    AnalyticLightSums analyticSums(float3 p, uint receiver)
    {
        AnalyticLightSums sums = {0.0f, 0.0f};
        const uint count = backend.analyticLightCount();
        for (uint i = 0u; i < count; ++i) {
            const LightRecord light = backend.light(i);
            sums.importance += linkedImportance(light, p, receiver);
            sums.probability += light.n.w;
        }
        return sums;
    }

    // Selection probability of an analytic light at p (spatial selection).
    float analyticPmf(LightRecord light, float3 p, uint receiver, AnalyticLightSums sums)
    {
        if (!(sums.importance > 0.0f)) return light.n.w;
        return sums.probability * linkedImportance(light, p, receiver) / sums.importance;
    }

    uint pickAnalytic(float3 p, uint receiver, AnalyticLightSums sums, float u)
    {
        const uint count = backend.analyticLightCount();
        float remaining = u * sums.importance;
        uint chosen = 0u;
        for (uint i = 0u; i < count; ++i) {
            const float w = linkedImportance(backend.light(i), p, receiver);
            if (w > 0.0f) {
                chosen = i;
                if (remaining < w) break;
                remaining -= w;
            }
        }
        return chosen;
    }

#if PRISM_FEATURE_SAMPLING_OPTIONS
    // The density with which next-event estimation at the path's last
    // scattering vertex samples a direction towards emissive sphere `record`
    // (kLightGeometric): its selection probability as that vertex chose
    // lights times the sphere's cone density (sampleLight).
    float emitterSpherePdf(uint record)
    {
        const LightRecord light = backend.light(record);
        const float3 d = xyz(light.p0) - path.previousPosition;
        const float d2 = dot(d, d);
        const float r = light.p0.w;
        if (!(d2 > r * r)) return 0.0f;
        // Many spheres follow the analytic lights as their own block, selected
        // by the table alone (LightTable: kMaxAnalyticEmitterSpheres).
        float pmf = light.n.w;
        if (path.previousAllLights) {
            pmf = 1.0f;
        } else if (spatial && record < backend.analyticLightCount()) {
            const AnalyticLightSums sums = analyticSums(path.previousPosition, path.receiver);
            pmf = analyticPmf(light, path.previousPosition, path.receiver, sums);
        }
        if (path.previousSeparate) pmf /= nonDomeProbability;
        return pmf * conePdf(sphereOneMinusCos(r, d2));
    }

    // Dome folding (prism:paths:domeFolding): at a surface whose material only
    // reflects, a dome sample below both its geometric normal ng and its
    // shading normal ns (both facing the ray; the BSDF is zero there whichever
    // of the two it is defined by) is mirrored about the geometric plane, so a
    // dome lighting an opaque surface spends no samples behind it. The
    // density of a direction is the dome's there unless it lies below both
    // normals, plus the dome's at its mirror image if that one does.
    float3 foldNormal(SurfaceHit s) { return isZero(s.n_g) ? normalize(s.n) : normalize(s.n_g); }
    bool belowSurface(float3 w, float3 ng, float3 ns) { return dot(w, ng) < 0.0f && dot(w, ns) < 0.0f; }
    float3 mirrorAbout(float3 w, float3 ng) { return w - ng * (2.0f * dot(w, ng)); }
    float foldedDomePdf(float3 w, float3 ng, float3 ns)
    {
        float pdf = belowSurface(w, ng, ns) ? 0.0f : backend.environmentPdf(w);
        const float3 m = mirrorAbout(w, ng);
        if (belowSurface(m, ng, ns)) pdf += backend.environmentPdf(m);
        return pdf;
    }

    // The alias table of the records without the dome, conditioned on not
    // choosing it (LightTable: its offset in the dome's entry; 0: none).
    uint separateDomeTable()
    {
        const uint count = backend.lightCount();
        return count == 0u ? 0u : asuint(backend.lightAlias(count).w);
    }

#endif
    float domeSelectionProbability()
    {
        const uint count = backend.lightCount();
        return count == 0u ? 1.0f : backend.lightAlias(count).z;
    }

    // Next-event estimation over every light: tables of at most maxEntries
    // analytic lights, and the dome if there is one, but no emissive
    // triangles; two entries or more, each sampled with selection probability
    // 1 at the vertices of a sharp chain before kAllLightsDepth. 0: one light
    // chosen per vertex.
    uint allLightsEntries(uint maxEntries)
    {
        const uint count = backend.lightCount();
        if (count == 0u || count > maxEntries || count != backend.analyticLightCount()) return 0u;
        uint entries = count;
        if (domeSelectionProbability() > 0.0f) entries += 1u;
        return entries >= 2u ? entries : 0u;
    }

#if PRISM_FEATURE_MEDIUM_GUIDING
    // Next-event estimation over every light where a random walk leaves a
    // scattering medium (the exit vertex of subsurface scattering): tables of
    // at most maxEntries analytic lights, and the dome if there is one, but
    // no emissive triangles. One light chosen per vertex lights an exit
    // vertex by one of the dome and two sphere lights, which made the
    // noise of a rough subsurface cube much larger than the sum of its
    // lights' own. 0: one light chosen.
    uint exitLightsEntries(uint maxEntries)
    {
        const uint count = backend.lightCount();
        if (count == 0u || count > maxEntries || count != backend.analyticLightCount()) return 0u;
        uint entries = count;
        if (domeSelectionProbability() > 0.0f) entries += 1u;
        return entries >= 2u ? entries : 0u;
    }
#endif

    // The camera ray's own segment: no surface vertex and, with volumes, no
    // scattering in one before it (volume events do not count as depth).
#if PRISM_FEATURE_VOLUMES
#define PRISM_CAMERA_SEGMENT (path.depth == 0 && path.volumeEvents == 0)
#else
#define PRISM_CAMERA_SEGMENT path.depth == 0
#endif

    // Emission of the first `count` analytic lights a ray segment passes
    // through, and of distant lights for escaped rays (tmax infinite),
    // weighted against NEE. With hitQuery, also the path tracer's weight at
    // the emitter the segment hit (mneeHitWeight): MNEE's share of both is
    // asked in one place (mneeOwnsAt), so the GPU compilers inline M's
    // solve once for them.
    float3 crossedLights(PathRay ray, float tmax, bool escaped, bool cameraRay, bool weighted,
                         float bsdfPdf, float neeProbability, uint receiver, float3 from, bool spatial,
                         uint count, PRISM_IN(Hit) hit, bool hitQuery)
    {
        float3 sum = (float3)0.0f;
        AnalyticLightSums sums = {0.0f, 0.0f};
        if (count > 0u && weighted && spatial && !path.previousAllLights) sums = analyticSums(from, receiver);
        for (uint i = 0u; i <= count; ++i) {
#if PRISM_FEATURE_MNEE
            // The light point y the path reached and its normal, for MNEE's
            // share (mneeOwnsAt); ownLight: the light record whose sampler
            // density weighs it (mneeLightDensity), or ~0u for an emissive
            // triangle (ownDensity).
            bool ownQuery = false;
            float3 ownY = (float3)0.0f;
            float3 ownN = (float3)0.0f;
            float ownGap = 0.0f;
            float ownDensity = 0.0f;
            bool ownTwoSided = false;
            bool ownPickable = false;
            uint ownLight = ~0u;
#endif
            LightRecord light;
            LightHit crossing;
            if (i == count) {
#if PRISM_FEATURE_MNEE
                if (!hitQuery) break;
                // An emitter behind smooth glass that MNEE also connects: an
                // emissive triangle of the light table or one of its
                // emissive spheres.
                float pdfArea = backend.emitterPdfArea(hit);
                if (pdfArea > 0.0f) {
                    if (!backend.emitterMnee(hit)) break;
                    const float3 front = hit.surface.front_face ? hit.surface.n_g : -hit.surface.n_g;
#if PRISM_FEATURE_SAMPLING_OPTIONS
                    if (path.mneeSeparate) pdfArea /= nonDomeProbability;
#endif
                    ownQuery = true;
                    ownY = hit.surface.p;
                    ownN = normalize(front);
                    ownTwoSided = backend.emitterTwoSided(hit);
                    ownPickable = true;
                    ownDensity = path.mneeNeeProbability * pdfArea;
                }
#if PRISM_FEATURE_SAMPLING_OPTIONS && PRISM_FEATURE_ANALYTIC_LIGHTS
                else if (hit.surface.front_face) {
                    const uint record = backend.emitterSphere(hit);
                    if (record == kNoEmitterSphere) break;
                    light = backend.light(record);
                    if (!mneeEligible(light)) break;
                    ownQuery = true;
                    ownLight = record;
                    ownY = hit.surface.p;
                }
#endif
#else
                break;
#endif
            } else {
                light = backend.light(i);
#if PRISM_FEATURE_SAMPLING_OPTIONS
                // Emissive spheres of the geometry: the ray hits the surface itself.
                if ((light.info.y & kLightGeometric) != 0u) continue;
#endif
                if (cameraRay && (light.info.y & kLightCameraVisible) == 0u) continue;
                // Light linking: only the surfaces of its category see the light.
                if (!cameraRay && light.info.w != 0u && (receiver & light.info.w) == 0u) continue;
                if (light.info.x == kLightDistant) {
                    if (!escaped) continue;
                    crossing = escapedDistantLight(light, ray.ray.direction);
                } else {
                    const LightHitTextured textured = intersectLight(light, ray.ray, tmax, from);
                    crossing = textured.hit;
#if PRISM_FEATURE_TEXTURED_LIGHTS
                    if (crossing.hit && (light.info.y & kLightTextured) != 0u)
                        crossing.radiance *= backend.lightTexture(light.info.z, textured.texcoord);
#endif
#if PRISM_FEATURE_SHAPED_LIGHTS
                    if (crossing.hit && (light.info.y & kLightShaped) != 0u)
                        crossing.radiance *= shapingFactor(light, -normalize(ray.ray.direction));
#endif
                }
                if (!crossing.hit) continue;
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
                if ((light.info.y & kLightCameraVisible) != 0u && maxComponent(crossing.radiance) > 0.0f)
                    crossedVisible = true;
#endif
#if PRISM_FEATURE_VOLUMES
                if (crossVolumes) {
                    crossing.radiance *= volumeLightTransmittance(ray, crossing.t);
                    if (!(maxComponent(crossing.radiance) > 0.0f)) continue;
                }
#endif
#if PRISM_FEATURE_CAUSTIC_PASS
                // A path the caustic pass weighs (causticLightWeight).
                if (causticRound) {
#if PRISM_FEATURE_CAUSTIC_SUN
                    // A distant light has no point that the segment reaches:
                    // any point of the segment's line stands for it.
                    float3 y = path.causticLine;
                    if (light.info.x != kLightDistant) y = ray.ray.origin + ray.ray.direction * crossing.t;
                    const float caustic = causticLightWeight(i, light, y, -normalize(ray.ray.direction));
#elif PRISM_FEATURE_CAUSTIC_AIM
                    const float caustic = causticLightWeight(i, light, ray.ray.origin + ray.ray.direction * crossing.t,
                                                             -normalize(ray.ray.direction));
#else
                    const float caustic = causticLightWeight(i, light, ray.ray.origin + ray.ray.direction * crossing.t);
#endif
                    if (caustic >= 0.0f) {
                        sum += crossing.radiance * caustic;
                        continue;
                    }
                }
#endif
#if PRISM_FEATURE_MNEE
                // A light behind smooth glass that MNEE also connects.
                if (mneeOn && path.mneeCount >= 1 && mneeEligible(light)) {
                    ownQuery = true;
                    ownLight = i;
                    ownY = ray.ray.origin + ray.ray.direction * crossing.t;
                }
#endif
            }
            float misWeight = 1.0f;
#if PRISM_FEATURE_MNEE
            if (ownQuery) {
                if (ownLight != ~0u) {
                    ownTwoSided = light.info.x != kLightSphere && (light.info.y & kLightTwoSided) != 0u;
                    ownN = mneeLightNormal(light, ownY);
                    ownGap = mneeGap(light);
                    ownPickable = mneePickable(ownLight, light);
                }
                const float geometry = mneeOwnsAt(ownY, ownN, ownGap, ownTwoSided, ownPickable);
                if (geometry > 0.0f) {
                    if (ownLight != ~0u) ownDensity = mneeLightDensity(ownLight, light, ownY, ownN);
                    misWeight = mneeMisWeight(geometry, ownDensity);
                }
            }
            if (i == count) {
                mneeHitWeight = misWeight;
                break;
            }
            if (!(misWeight > 0.0f)) continue;
#endif
            if (weighted) {
#if PRISM_FEATURE_SAMPLING_OPTIONS
                float pmf = path.previousAllLights ? 1.0f
                                                   : (spatial ? analyticPmf(light, from, receiver, sums) : light.n.w);
                if (path.previousSeparate) pmf /= nonDomeProbability;
#else
                const float pmf = path.previousAllLights ? 1.0f
                                                         : (spatial ? analyticPmf(light, from, receiver, sums) : light.n.w);
#endif
                misWeight *= powerHeuristic(bsdfPdf, neeProbability * pmf * crossing.pdf);
            }
            if (lobes && !cameraRay)
                sum += crossing.radiance * lobeScale(light.lobes.x, light.lobes.y) * misWeight;
            else
                sum += crossing.radiance * misWeight;
        }
        return sum;
    }

    // UsdLux diffuse (kd) and specular (ks) light multipliers for a light the
    // path's last BSDF sample reached: the BSDF's diffuse part sees kd, the
    // rest ks (with light lobes).
    float3 lobeScale(float kd, float ks) { return (float3)ks + (kd - ks) * path.previousDiffuse; }

    // The scattering events before the light of a contribution gathered now
    // (SampleSettings): the path's surface vertices and its scattering events
    // in media, and with `nee` the vertex whose
    // next-event estimation samples the light. Cutout crossings are not
    // events where they are not bounces (with environment MIS).
    int lightEvents(bool nee) { return path.depth + path.volumeEvents + (nee ? 1 : 0); }

    // The scale of a contribution c with `events` scattering events
    // (SampleSettings): direct contributions (at most one event) are clamped
    // to directClamp, the others to indirectClamp, by their brightest
    // channel. Both strategies of a light path (the BSDF sample that reaches
    // a light, next-event estimation at the same vertex) count the same
    // events, so multiple importance sampling stays consistent.
    float clampContribution(float3 c, int events)
    {
        const float limit = events <= 1 ? settings.directClamp : settings.indirectClamp;
        if (!(limit > 0.0f)) return 1.0f;
        const float peak = maxComponent(c);
        return peak > limit ? limit / peak : 1.0f;
    }

#if PRISM_FEATURE_NEUTRAL_BACKDROP
    // Light on a neutral backdrop (BackdropLightBounce::Neutral): c takes the
    // colour of `clean`, the same light without the objects on its way, at its
    // own luminance. Every strategy that finds a path gives it the same colour.
    float3 neutralBounce(float3 c, float3 clean)
    {
        if (!backdropVertex && (path.backdrop & kBackdropFirst) == 0u) return c;
        const float luminance = dot(clean, settings.luminance);
        if (!(luminance > 0.0f)) return c;
        return clean * (dot(c, settings.luminance) / luminance);
    }

#endif
    // Light reaching the camera along the path (weighted; PRISM_GATHER),
    // clamped: the colour, and with light AOVs the emission before the first
    // scattering vertex, after it diffuse and specular by that vertex's lobes.
#if PRISM_FEATURE_NEUTRAL_BACKDROP
    void gather(float3 c, float3 clean)
#else
    void gather(float3 c)
#endif
    {
        c *= clampContribution(c, lightEvents(false));
#if PRISM_FEATURE_NEUTRAL_BACKDROP
        c = neutralBounce(c, clean);
#endif
        path.radiance += c;
#if PRISM_LIGHT_AOVS
        if (aovs) {
            if (path.aovPrimary) {
                path.aov.emission += c;
            } else {
                const float3 d = c * path.firstDiffuse;
                path.aov.diffuse += d;
                path.aov.specular += c - d;
            }
        }
#endif
    }

    // Next-event estimation's contribution c at a vertex, clamped; at the
    // first one diffuse is the BSDF's own diffuse part (as diffuse lobes see
    // the light, with light lobes), clamped with c.
#if PRISM_FEATURE_NEUTRAL_BACKDROP
    void gatherDirect(float3 c, float3 firstVertexDiffuse, float3 clean)
#else
    void gatherDirect(float3 c, float3 firstVertexDiffuse)
#endif
    {
        const float scale = clampContribution(c, lightEvents(true));
        c *= scale;
#if PRISM_FEATURE_NEUTRAL_BACKDROP
        c = neutralBounce(c, clean);
#endif
        path.radiance += c;
#if PRISM_LIGHT_AOVS
        if (!aovs) return;
        float3 d = path.aovPrimary ? min(firstVertexDiffuse * scale, c) : c * path.firstDiffuse;
#if PRISM_FEATURE_NEUTRAL_BACKDROP
        if (backdropVertex) d = c; // a backdrop is matte
#endif
        path.aov.diffuse += d;
        path.aov.specular += c - d;
#endif
    }

#if PRISM_LIGHT_AOVS
    // The albedo AOV at a surface vertex (LightAovSample): sharp bounces and
    // cutout crossings hand it on to the next vertex. The normal guide is
    // that vertex's shading normal.
    void resolveAlbedo(BsdfSample bs, float3 normal)
    {
        if (bs.null_event || (bs.scattered && (bs.delta || bs.pdf >= kAlbedoSharpPdf))) {
            path.albedoWeight *= bs.color;
            return;
        }
        path.albedoOpen = false;
        path.aov.normal = normal;
        if (bs.scattered) path.aov.albedo = path.albedoWeight * bs.color;
    }
#endif

#if PRISM_FEATURE_MNEE
    // -----------------------------------------------------------------------
    // Manifold next-event estimation (mnee.h). Light that reaches a vertex x
    // through smooth solid glass (Material::smoothGlassIor) from a small
    // light is found by a deterministic map M(x, y) from a point y on the
    // light to at most one path x -> v1 [-> v2] -> y that refracts at every
    // glass vertex (mneeSolve). The paths M returns belong to MNEE alone:
    // mneeConnect estimates them at x's light samples, and the path tracer
    // finds them too where its own path reaches the light (crossedLights). Both
    // weigh them by the power heuristic of their densities per unit area at
    // y: the light sample's, and x's BSDF density times |d omega_x / dA_y|
    // (mneeMisWeight). Near a caustic's focus the latter is large and the
    // path tracer, which samples the focus well, takes most of the light;
    // a path x left by a delta lobe is the path tracer's alone. The densities
    // leave out the choices both strategies share (the transmissions at the
    // glass vertices). Everything else (more glass,
    // reflections, rough or thin glass, other lights, solutions M does not
    // find) stays with the path tracer, and a later light-tracing pass may
    // take any part of that complement.
    // -----------------------------------------------------------------------

    // A light MNEE connects to: sphere, disk and rect lights (also the light
    // table's emissive spheres) and emissive triangles, untextured, unlinked
    // (triangles' category ~0u reaches every receiver), of constant emission
    // or of varying emission through a diffuse EDF. Not the dome, distant,
    // point or cylinder lights.
    bool mneeEligible(LightRecord light)
    {
        const uint type = light.info.x;
        if (type != kLightSphere && type != kLightDisk && type != kLightRect && type != kLightTriangle) return false;
        if ((light.info.y & kLightTextured) != 0u || (light.info.w != 0u && light.info.w != ~0u)) return false;
        return (light.info.y & kLightVaryingEmission) == 0u || (light.info.y & kLightDiffuseEmission) != 0u;
    }

    // Whether the path is outside every interior (x's medium state).
    bool mneeOutside()
    {
#if PRISM_NESTED_DIELECTRICS
        return path.mediumCount == 0u;
#else
        return !path.inMedium;
#endif
    }

    // A vertex x where MNEE runs: next-event estimation, outside every
    // interior, not on glass itself, not a guiding probe.
    bool mneeVertex(PRISM_IN(Hit) hit, bool canNee)
    {
#if PRISM_FEATURE_MEDIUM_GUIDING
        if (path.probe) return false;
#endif
        return mneeOn && canNee && mneeOutside() && !(backend.smoothGlassIor(hit) > 0.0f);
    }

    // A glass vertex of an open chain does no next-event estimation: its
    // light paths are MNEE's or the path tracer's, and its BSDF is sharp.
    bool mneeGlassVertex(PRISM_IN(Hit) hit)
    {
        return mneeOn && path.mneeCount >= 0 && path.mneeCount < kMneeMaxVertices &&
               backend.smoothGlassIor(hit) > 0.0f;
    }

    // The chain state after a vertex's BSDF sample (PathState::mneeCount).
    void mneeAdvance(PRISM_IN(Hit) hit, SurfaceVertex vertex, BsdfSample bs)
    {
        int next = -1;
        if (!bs.null_event) {
            if (mneeVertex(hit, vertex.canNee)) {
                next = 0;
                path.mneeOriginP = hit.surface.p;
                path.mneeOriginNg = hit.surface.n_g;
                path.mneeOriginN = hit.surface.n;
                path.mneeOriginError = hit.surface.offsetError;
                path.mneeFirst = normalize(bs.wi);
                path.mneeDepth = path.depth;
                path.mneeAllLights = vertex.allLights;
                path.mneePdf = bs.delta ? 0.0f : bs.pdf;
                path.mneeNeeProbability = vertex.neeProbability;
#if PRISM_FEATURE_SAMPLING_OPTIONS
                path.mneeSeparate = vertex.separate;
#else
                path.mneeSeparate = false;
#endif
            } else if (path.mneeCount >= 0 && path.mneeCount < kMneeMaxVertices && bs.transmitted &&
                       backend.smoothGlassIor(hit) > 0.0f && hit.surface.front_face == (path.mneeCount == 0)) {
                next = path.mneeCount + 1;
            }
        }
        path.mneeCount = next;
    }

    // A ray from `from` (a glass hit) towards `to`, on the side of `to`.
    PathRay mneeRayTowards(SurfaceHit from, float3 to)
    {
        PathRay r = spawnRay(from, normalize(to - from.p), false);
        r.ray.direction = normalize(to - r.ray.origin);
        return r;
    }

    PathRay mneeRayFromOrigin(MneeOrigin x, float3 to)
    {
        PathRay r;
        r.ray = makeRay(mneeRayOrigin(x, normalize(to - x.p)), (float3)0.0f);
        r.ray.direction = normalize(to - r.ray.origin);
        r.ray.tnear = 0.0f;
        r.footprint = emptyFootprint();
        return r;
    }

    // The ray's end just short of y (by `gap` more: the light table's
    // emissive spheres, as their shadow rays).
    PathRay mneeEndAt(PathRay r, float3 y, float gap)
    {
        const float3 d = y - r.ray.origin;
        r.ray.tfar = max(0.0f, sqrt(dot(d, d)) * (1.0f - 1e-4f) - gap);
        return r;
    }

    // A glass hit the solver may use: a front (entering) or back face of a
    // qualifying material with a frame. Its IOR, or 0.
    float mneeGlass(PRISM_IN(Hit) h, bool front)
    {
        if (!h.surface.valid || h.surface.front_face != front) return 0.0f;
        return backend.smoothGlassIor(h);
    }

    // The constraints of the chain at its current vertices.
    MneeConstraint mneeFirstConstraint(float3 x, float3 y, int count, float ior0, MneeFrame f0, MneeFrame f1,
                                       float3 p0, float3 p1)
    {
        const float3 next = count == 2 ? p1 : y;
        return mneeConstraint(x - p0, next - p0, 1.0f, ior0, f0, (float3)0.0f, (float3)0.0f,
                              count == 2 ? f1.dpdu : (float3)0.0f, count == 2 ? f1.dpdv : (float3)0.0f);
    }

    MneeConstraint mneeSecondConstraint(float3 y, float ior1, MneeFrame f0, MneeFrame f1, float3 p0, float3 p1)
    {
        return mneeConstraint(p0 - p1, y - p1, ior1, 1.0f, f1, f0.dpdu, f0.dpdv, (float3)0.0f,
                              (float3)0.0f);
    }

    // M(x, y): the specular path from x through smooth glass to y on a light
    // (normal ny, `gap` as mneeEndAt), x at path depth `depth`. Deterministic:
    // the seed is the straight segment x -> y, whose first surface must be
    // glass entered through its front; straight on, either nothing before y
    // (y inside the glass) or a glass back face and then nothing before y.
    // Newton's method on the vertices' surface coordinates, each step
    // projected back onto the surfaces by rays from the vertex before. Fills
    // mneeHit0/1 and mneeOut0/1.
    MneeResult mneeSolve(MneeOrigin x, float3 y, float3 ny, float gap, int depth)
    {
        MneeResult result = noMneeResult();
        // Seed.
        PathRay seed = mneeRayFromOrigin(x, y);
        seed = mneeEndAt(seed, y, gap);
        // The first vertex is the segment's first hit, so a segment that
        // meets no glass has no path (the backend may know it cheaply).
        if (!backend.mneeMayMeetGlass(seed)) return result;
        mneeHit0 = backend.intersect(seed);
        float ior0 = mneeGlass(mneeHit0, true);
        if (!(ior0 > 0.0f)) return result;
        PathRay on = spawnRay(mneeHit0.surface, seed.ray.direction, false);
        on = mneeEndAt(on, y, gap);
        mneeHit1 = backend.intersect(on);
        int count = 1;
        float ior1 = 0.0f;
        if (mneeHit1.surface.valid) {
            ior1 = mneeGlass(mneeHit1, false);
            if (!(ior1 > 0.0f)) return result;
            count = 2;
            PathRay beyond = spawnRay(mneeHit1.surface, seed.ray.direction, false);
            beyond = mneeEndAt(beyond, y, gap);
            if (backend.intersect(beyond).surface.valid) return result;
        }
        if (depth + 1 + count >= maxDepth) return result;
        MneeFrame f0 = backend.surfaceFrame(mneeHit0);
        MneeFrame f1 = invalidMneeFrame();
        if (count == 2) f1 = backend.surfaceFrame(mneeHit1);
        if (!f0.valid || (count == 2 && !f1.valid)) return result;

        // The iterations carry the vertices' positions and the points the
        // last accepted step aimed at, not the hits: those are traced again
        // after the iterations (the same rays, so the same hits).
        float3 v0 = mneeHit0.surface.p;
        float3 v1 = count == 2 ? mneeHit1.surface.p : v0;
        float3 aim0 = (float3)0.0f;
        float3 aim1 = (float3)0.0f;
        bool stepped = false;
        MneeConstraint c0 = mneeFirstConstraint(x.p, y, count, ior0, f0, f1, v0, v1);
        MneeConstraint c1 = c0;
        if (count == 2) c1 = mneeSecondConstraint(y, ior1, f0, f1, v0, v1);
        float error = mneeError(c0.c);
        if (count == 2) error = max(error, mneeError(c1.c));
        float beta = 1.0f;
        bool converged = false;
        for (int iteration = 0; iteration < kMneeIterations; ++iteration) {
            if (!c0.valid || !c1.valid) return result;
            const float3 p0 = v0;
            const float3 last = count == 2 ? v1 : p0;
            const float reach = max(max(mneeReach(x.p), mneeReach(y)), max(mneeReach(p0), mneeReach(last)));
            float segment = min(length(p0 - x.p), length(y - last));
            if (count == 2) segment = min(segment, length(last - p0));
            if (error < max(kMneeTolerance, mneeRoundingAngle(reach, segment))) {
                converged = true;
                break;
            }
            // The Newton step dX = -J^-1 C, J block tridiagonal (2x2 blocks).
            const MneeInverse inv0 = mneeInverse(c0.dSelf);
            if (!inv0.valid) return result;
            float2 d0;
            float2 d1 = float2(0.0f, 0.0f);
            if (count == 1) {
                d0 = float2(0.0f, 0.0f) - mneeMul(inv0.m, c0.c);
            } else {
                const MneeMat2 a = mneeMulM(c1.dPrev, inv0.m);
                const MneeInverse schur = mneeInverse(mneeSub(c1.dSelf, mneeMulM(a, c0.dNext)));
                if (!schur.valid) return result;
                d1 = mneeMul(schur.m, mneeMul(a, c0.c) - c1.c);
                d0 = float2(0.0f, 0.0f) - mneeMul(inv0.m, c0.c + mneeMul(c0.dNext, d1));
            }
            // Project the moved vertices; halve the step until the error falls.
            // The moved vertices replace the chain's only when accepted.
            bool moved = false;
            const float3 q0 = p0 + (f0.dpdu * d0.x + f0.dpdv * d0.y) * beta;
            const Hit h0 = backend.intersect(mneeRayFromOrigin(x, q0));
            const float n0 = mneeGlass(h0, true);
            if (n0 > 0.0f) {
                Hit h1 = h0;
                bool ok = true;
                float n1 = 0.0f;
                const float3 q1 = last + (f1.dpdu * d1.x + f1.dpdv * d1.y) * beta;
                if (count == 2) {
                    h1 = backend.intersect(mneeRayTowards(h0.surface, q1));
                    n1 = mneeGlass(h1, false);
                    ok = n1 > 0.0f;
                }
                const MneeFrame g0 = backend.surfaceFrame(h0);
                MneeFrame g1 = invalidMneeFrame();
                if (count == 2 && ok) g1 = backend.surfaceFrame(h1);
                if (ok && g0.valid && (count == 1 || g1.valid)) {
                    const MneeConstraint e0 =
                        mneeFirstConstraint(x.p, y, count, n0, g0, g1, h0.surface.p, h1.surface.p);
                    MneeConstraint e1 = e0;
                    if (count == 2) e1 = mneeSecondConstraint(y, n1, g0, g1, h0.surface.p, h1.surface.p);
                    float e = mneeError(e0.c);
                    if (count == 2) e = max(e, mneeError(e1.c));
                    if (e0.valid && e1.valid && e < error) {
                        moved = true;
                        v0 = h0.surface.p;
                        if (count == 2) v1 = h1.surface.p;
                        aim0 = q0;
                        aim1 = q1;
                        stepped = true;
                        error = e;
                        c0 = e0;
                        c1 = e1;
                        f0 = g0;
                        f1 = g1;
                        ior0 = n0;
                        ior1 = n1;
                        beta = min(1.0f, beta * 2.0f);
                    }
                }
            }
            if (!moved) {
                beta *= 0.5f;
                if (beta < 1.0f / 64.0f) return result;
            }
        }
        if (!converged) return result;
        // The solution's hits, traced again along the rays that found them:
        // the seed's (computed again) or the last accepted step's.
        PathRay to0 = mneeEndAt(mneeRayFromOrigin(x, y), y, gap);
        if (stepped) to0 = mneeRayFromOrigin(x, aim0);
        mneeHit0 = backend.intersect(to0);
        if (count == 2) {
            PathRay to1 = mneeEndAt(spawnRay(mneeHit0.surface, to0.ray.direction, false), y, gap);
            if (stepped) to1 = mneeRayTowards(mneeHit0.surface, aim1);
            mneeHit1 = backend.intersect(to1);
        }

        // Validity: every vertex refracts, the last segment reaches y.
        const float3 p0 = mneeHit0.surface.p;
        const float3 last = count == 2 ? mneeHit1.surface.p : p0;
        const float3 in0 = normalize(x.p - p0);
        mneeOut0 = normalize((count == 2 ? last : y) - p0);
        if (!(dot(in0, mneeHit0.surface.n_g) > 0.0f) || !(dot(mneeOut0, mneeHit0.surface.n_g) < 0.0f)) return result;
        if (count == 2) {
            mneeOut1 = normalize(y - last);
            if (!(dot(-mneeOut0, mneeHit1.surface.n_g) > 0.0f) || !(dot(mneeOut1, mneeHit1.surface.n_g) < 0.0f))
                return result;
        }
        PathRay tail;
        if (count == 2) tail = mneeRayTowards(mneeHit1.surface, y);
        else tail = mneeRayTowards(mneeHit0.surface, y);
        tail = mneeEndAt(tail, y, gap);
        if (backend.intersect(tail).surface.valid) return result;

        // The geometry term: dX/dy from J dX = -(dC/dy) dy, where only the
        // last constraint depends on y; then the first vertex's move and the
        // direction at x per unit area at y.
        const Frame frameY = frameAround(normalize(ny));
        MneeMat2 dy;
        if (count == 1) {
            MneeMat2 b;
            b.c0 = mneeNextDerivative(c0, frameY.t);
            b.c1 = mneeNextDerivative(c0, frameY.b);
            const MneeInverse inv0 = mneeInverse(c0.dSelf);
            if (!inv0.valid) return result;
            dy = mneeMulM(inv0.m, b);
            dy.c0 = float2(0.0f, 0.0f) - dy.c0;
            dy.c1 = float2(0.0f, 0.0f) - dy.c1;
        } else {
            MneeMat2 b;
            b.c0 = mneeNextDerivative(c1, frameY.t);
            b.c1 = mneeNextDerivative(c1, frameY.b);
            const MneeInverse inv0 = mneeInverse(c0.dSelf);
            if (!inv0.valid) return result;
            const MneeMat2 a = mneeMulM(c1.dPrev, inv0.m);
            const MneeInverse schur = mneeInverse(mneeSub(c1.dSelf, mneeMulM(a, c0.dNext)));
            if (!schur.valid) return result;
            dy = mneeMulM(inv0.m, mneeMulM(c0.dNext, mneeMulM(schur.m, b)));
        }
        const float3 toFirst = p0 - x.p;
        const float distance = length(toFirst);
        const float3 omega = toFirst / distance;
        const float3 m0 = f0.dpdu * dy.c0.x + f0.dpdv * dy.c0.y;
        const float3 m1 = f0.dpdu * dy.c1.x + f0.dpdv * dy.c1.y;
        const float3 w0 = (m0 - omega * dot(omega, m0)) / distance;
        const float3 w1 = (m1 - omega * dot(omega, m1)) / distance;
        const float geometry = length(cross(w0, w1));
        const float3 xy = y - x.p;
        if (!(geometry > 0.0f) || !isfinite(geometry) || geometry * dot(xy, xy) > kMneeMaxAmplification) return result;
        result.valid = true;
        result.count = count;
        result.first = omega;
        result.toVertex = normalize(last - y);
        result.geometry = geometry;
        return result;
    }

    // A point y of light `light` and its normal there (spheres: projected
    // onto the sphere; the emitting normal of planar lights).
    float3 mneeLightNormal(LightRecord light, float3 y)
    {
        if (light.info.x == kLightSphere) return normalize(y - xyz(light.p0));
        return normalize(xyz(light.n));
    }

    // The weights of a triangle light's second and third vertex at its point
    // y (sampleLight's texcoord).
    float2 mneeTriangleWeights(LightRecord light, float3 y)
    {
        const float3 e1 = xyz(light.u) - xyz(light.p0);
        const float3 e2 = xyz(light.v) - xyz(light.p0);
        const float3 w = y - xyz(light.p0);
        const float d00 = dot(e1, e1);
        const float d01 = dot(e1, e2);
        const float d11 = dot(e2, e2);
        const float d20 = dot(w, e1);
        const float d21 = dot(w, e2);
        const float det = d00 * d11 - d01 * d01;
        if (!(det > 0.0f)) return float2(0.0f, 0.0f);
        return float2((d11 * d20 - d01 * d21) / det, (d00 * d21 - d01 * d20) / det);
    }

    // Whether y's emitting side faces direction e (unit).
    bool mneeEmitsTowards(LightRecord light, float3 ny, float3 e)
    {
        float c = dot(ny, e);
        if (light.info.x != kLightSphere && (light.info.y & kLightTwoSided) != 0u) c = abs(c);
        return c > 0.0f;
    }

    float mneeGap(LightRecord light)
    {
#if PRISM_FEATURE_SAMPLING_OPTIONS
        if ((light.info.y & kLightGeometric) != 0u) return kMneeSphereGap * light.p0.w;
#endif
        return 0.0f;
    }

    // The light sample `light` at x (connectLight left it, mneeSeed): M's path
    // to its point, weighted, pending the BSDF at x towards it (mneePending).
    void mneeConnect(PRISM_IN(Hit) hit, LightConnection light)
    {
        if (!light.mneeCandidate || !(light.pdf > 0.0f)) return;
        const LightRecord record = backend.light(light.mneeRecord);
        float3 y = hit.surface.p + light.wi * light.distance;
        if (record.info.x == kLightSphere) y = xyz(record.p0) + normalize(y - xyz(record.p0)) * record.p0.w;
        const float3 ny = mneeLightNormal(record, y);
        const MneeResult m = mneeSolve(mneeOriginOf(hit.surface), y, ny, mneeGap(record), path.depth);
        if (!m.valid || !mneeEmitsTowards(record, ny, m.toVertex)) return;
        float3 radiance = xyz(record.radiance);
        // Varying emission (a diffuse EDF, mneeEligible): the material's
        // emission at y as the path tracer's path would see it, arriving along
        // the last segment with the footprint of x's ray over the path's
        // length (light samples and BSDF hits filter textures alike, so the
        // light the path tracer leaves to MNEE is the light MNEE adds).
        if (backend.varyingEmitters() && (record.info.y & kLightVaryingEmission) != 0u) {
            Hit lastHit = mneeHit0;
            if (m.count == 2) lastHit = mneeHit1;
            float pathLength = length(mneeHit0.surface.p - hit.surface.p) + length(y - lastHit.surface.p);
            if (m.count == 2) pathLength += length(mneeHit1.surface.p - mneeHit0.surface.p);
            PathRay arriving = spawnRay(hit.surface, m.first, false);
            arriving.ray.direction = normalize(y - lastHit.surface.p);
            arriving.ray.origin = y - arriving.ray.direction * pathLength;
            radiance = backend.emitterRadiance(record, primitiveBarycentrics(record, mneeTriangleWeights(record, y)),
                                               arriving, pathLength);
        }
#if PRISM_FEATURE_SHAPED_LIGHTS
        if ((record.info.y & kLightShaped) != 0u) radiance *= shapingFactor(record, m.toVertex);
#endif
        // As the path tracer sees a light behind glass: through a glossy lobe.
        if (lobes) radiance *= record.lobes.y;
        if (!(maxComponent(radiance) > 0.0f)) return;
        // The chain's transmission, sampled as the path tracer samples it.
        float3 transmission = (float3)1.0f;
        for (int i = 0; i < m.count; ++i) {
            Hit vertexHit = mneeHit0;
            if (i == 1) vertexHit = mneeHit1;
            const float3 outgoing = i == 0 ? mneeOut0 : mneeOut1;
            const BsdfSample s = backend.thinSample(vertexHit, thinWallPoint());
            const float l = sqrt(dot(s.wi, s.wi));
            if (!s.scattered || s.null_event || !s.transmitted || !(l > 0.0f) ||
                dot(s.wi, outgoing) < (1.0f - kMneeAccept) * l)
                return;
            transmission *= s.color;
        }
        // The light sample's density per unit area at y.
        const float3 toX = hit.surface.p - y;
        const float d2 = dot(toX, toX);
        const float cosY = abs(dot(ny, toX)) / sqrt(d2);
        if (!(cosY > kMneeMinFacing)) return;
        const float pdfArea = light.pdf * cosY / d2;
        if (!(pdfArea > 0.0f) || !isfinite(pdfArea)) return;
        mneeLight = radiance * transmission * (m.geometry / pdfArea);
        if (!(maxComponent(mneeLight) > 0.0f) || !isfinite(maxComponent(mneeLight))) return;
        mneeWi = m.first;
#if PRISM_FEATURE_NEUTRAL_BACKDROP
        mneeRadiance = radiance;
#endif
        mneeChain = m.count;
        mneeGeometry = m.geometry;
        mneeDensity = pdfArea;
        mneePending = true;
    }

#ifdef PRISM_FUSED_LIGHTS
    void mneeSwapSlots()
    {
        const bool pending = mneePending;
        const float3 wi = mneeWi;
        const float3 light = mneeLight;
        const int chain = mneeChain;
        const float geometry = mneeGeometry;
        const float density = mneeDensity;
        mneePending = mneePending2;
        mneeWi = mneeWi2;
        mneeLight = mneeLight2;
        mneeChain = mneeChain2;
        mneeGeometry = mneeGeometry2;
        mneeDensity = mneeDensity2;
        mneePending2 = pending;
        mneeWi2 = wi;
        mneeLight2 = light;
        mneeChain2 = chain;
        mneeGeometry2 = geometry;
        mneeDensity2 = density;
#if PRISM_FEATURE_NEUTRAL_BACKDROP
        const float3 radiance = mneeRadiance;
        mneeRadiance = mneeRadiance2;
        mneeRadiance2 = radiance;
#endif
    }
#endif

    // The pending connection as a light sample of the vertex's material loop:
    // evaluated without a density (no MIS).
    LightConnection mneeConnection()
    {
        LightConnection c;
        c.wi = mneeWi;
        c.radiance = mneeLight;
        c.radianceSpecular = mneeLight;
        c.distance = infinity();
        c.pdf = 1.0f;
        c.shadowBit = 0u;
        c.delta = true;
        c.valid = true;
        c.mneeCandidate = false;
        c.mneeRecord = 0u;
#if PRISM_FEATURE_CAUSTIC_PASS
        c.causticLight = false;
#endif
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
        c.background = false;
#endif
        return c;
    }

    // The pending connection's light with the BSDF at x towards it, counted
    // with the path tracer's events for the same path (x, the glass
    // vertices, the light), and weighted against the path tracer's density
    // of the path (mneeMisWeight).
    void mneeGather(BsdfEvaluation f)
    {
        if (!f.valid) return;
        const int bounces = path.depth + 1 + mneeChain;
        const float weight = f.pdf > 0.0f ? powerHeuristic(mneeDensity, f.pdf * mneeGeometry) : 1.0f;
        float3 c = path.weight * f.value * mneeLight * (weight * contributionWeight(settings.contributions, bounces));
        const float scale = clampContribution(c, lightEvents(true) + mneeChain);
        c *= scale;
#if PRISM_FEATURE_NEUTRAL_BACKDROP
        float3 clean = path.backdropWeight * mneeRadiance;
        if (backdropVertex) clean = path.weight * f.value * mneeRadiance;
        c = neutralBounce(c, clean);
#endif
        path.radiance += c;
#if PRISM_LIGHT_AOVS
        if (!aovs) return;
        float3 d = path.aovPrimary
                       ? min(path.weight * f.diffuse * mneeLight *
                                 (contributionWeight(settings.contributions, bounces) * scale),
                             c)
                       : c * path.firstDiffuse;
#if PRISM_FEATURE_NEUTRAL_BACKDROP
        if (backdropVertex) d = c;
#endif
        path.aov.diffuse += d;
        path.aov.specular += c - d;
#endif
    }

    // The origin x of the path's chain.
    MneeOrigin mneeOrigin()
    {
        const MneeOrigin o = {path.mneeOriginP, path.mneeOriginNg, path.mneeOriginN, path.mneeOriginError};
        return o;
    }

    // The path's chain (MneeChain).
    MneeChain mneePathChain()
    {
        const MneeChain c = {mneeOrigin(), path.mneeFirst, path.mneeCount, path.mneeDepth, path.mneeAllLights};
        return c;
    }

    // Whether the next-event estimation of a chain's x picks light `index`
    // with a nonzero probability (as beginVertex picks it).
    bool mneePickableFrom(MneeChain chain, uint index, LightRecord light)
    {
        if (chain.allLights) return true;
        if (spatial && index < backend.analyticLightCount()) {
            const AnalyticLightSums sums = analyticSums(chain.origin.p, ~0u);
            return analyticPmf(light, chain.origin.p, ~0u, sums) > 0.0f;
        }
        return light.n.w > 0.0f;
    }

    bool mneePickable(uint index, LightRecord light) { return mneePickableFrom(mneePathChain(), index, light); }

    // A chain's path from x through chain.count glass vertices reached y on
    // a light (normal ny): whether M returns it, so MNEE counted it. Its
    // conditions are those of mneeConnect's samples: the light, the pick, y's
    // emitting side facing x (the light samplers' support), M's path with as
    // many vertices, leaving x the same way. |d omega_x / dA_y| of M's path,
    // or 0 where M does not return it.
    float mneeOwnsChain(MneeChain chain, float3 y, float3 ny, float gap, bool twoSided, bool pickable)
    {
        if (!pickable) return 0.0f;
        const float3 toX = chain.origin.p - y;
        float facing = dot(ny, toX);
        if (twoSided) facing = abs(facing);
        if (!(facing > kMneeMinFacing * sqrt(dot(toX, toX)))) return 0.0f;
        const MneeResult m = mneeSolve(chain.origin, y, ny, gap, chain.depth);
        if (!m.valid || m.count != chain.count) return 0.0f;
        const float3 d = m.first - chain.first;
        if (!(dot(d, d) < kMneeSameDirection)) return 0.0f;
        return m.geometry;
    }

    // The path's own chain (mneeOwnsChain).
    float mneeOwnsAt(float3 y, float3 ny, float gap, bool twoSided, bool pickable)
    {
        return mneeOwnsChain(mneePathChain(), y, ny, gap, twoSided, pickable);
    }

    // The path tracer's share of a path MNEE also estimates (geometry > 0):
    // the power heuristic of x's BSDF density per unit area at y against the
    // light sample's (density, as mneeConnect's pdfArea). 1 elsewhere.
    float mneeMisWeight(float geometry, float density)
    {
        if (!(geometry > 0.0f) || !(path.mneePdf > 0.0f)) return 1.0f;
        return powerHeuristic(path.mneePdf * geometry, density);
    }

    // x's light sample's density per unit area at y on an analytic light (or
    // an emissive sphere of the light table): its selection as beginVertex
    // makes it, the sampler's density per solid angle towards y, and the
    // solid angle per unit area at y.
    float mneeLightDensity(uint index, LightRecord light, float3 y, float3 ny)
    {
        const float3 x = path.mneeOriginP;
        float pmf = light.n.w;
        if (path.mneeAllLights) {
            pmf = 1.0f;
        } else if (spatial && index < backend.analyticLightCount()) {
            const AnalyticLightSums sums = analyticSums(x, ~0u);
            pmf = analyticPmf(light, x, ~0u, sums);
        }
#if PRISM_FEATURE_SAMPLING_OPTIONS
        if (path.mneeSeparate) pmf /= nonDomeProbability;
#endif
        const float3 toY = y - x;
        const float d2 = dot(toY, toY);
        Ray ray = makeRay(x, toY / sqrt(d2));
        ray.tnear = 0.0f;
        // A finite end (y is on the light at sqrt(d2)): the GPU compiler may
        // assume comparisons with infinity away.
        const LightHitTextured crossing = intersectLight(light, ray, 2.0f * sqrt(d2), x);
        if (!crossing.hit.hit) return 0.0f;
        const float cosY = abs(dot(ny, toY)) / sqrt(d2);
        return path.mneeNeeProbability * pmf * crossing.hit.pdf * cosY / d2;
    }
#endif

#if PRISM_FEATURE_CAUSTIC_PASS
    // -----------------------------------------------------------------------
    // The caustic pass (caustic.h), the path tracer's side. A path whose
    // first vertex z is a rough reflection outside every interior becomes a
    // candidate with z's density P_E (causticAdvance); it stays one through
    // smooth events whose interiors close again. Its hit on a light the pass
    // traces from weighs against light tracing (causticLightWeight,
    // causticEmitterWeight) instead of next-event estimation, which gets no
    // weight on these paths (causticNeeExcluded). Paths MNEE owns keep their
    // weights.
    // -----------------------------------------------------------------------

    // Whether a (unit) is on the front side of the hit's surface.
    bool causticFront(PRISM_IN(Hit) hit, float3 a)
    {
        const float3 front = hit.surface.front_face ? hit.surface.n_g : -hit.surface.n_g;
        return dot(front, a) > 0.0f;
    }

    // A smooth event at the hit (causticSmooth): a towards the camera's side,
    // b towards the light's. Dispersive materials refract with the IOR of the
    // path's wavelength, which a path from either end has drawn when it shades
    // them.
    bool causticVertexSmooth(PRISM_IN(Hit) hit, float3 a, float3 b)
    {
#if PRISM_FEATURE_DISPERSION
        return causticSmooth(backend.causticSmoothLobes(hit), backend.causticIorAt(hit, path.dispersionWavelength),
                             hit.surface.n, a, b, causticFront(hit, a));
#else
        return causticSmooth(backend.causticSmoothLobes(hit), backend.causticIor(hit), hit.surface.n, a, b,
                             causticFront(hit, a));
#endif
    }

    // The interiors after an event at the hit (a, b as causticVertexSmooth),
    // walked from the camera (fromCamera) or from the light.
    CausticInterior causticStep(PRISM_IN(Hit) hit, CausticInterior s, float3 a, float3 b, bool fromCamera)
    {
        const float3 ng = hit.surface.n_g;
        if (!(dot(ng, a) * dot(ng, b) < 0.0f)) return s; // a reflection
        const bool aFront = causticFront(hit, a);
        return causticInteriorStep(s, fromCamera ? aFront : !aFront, backend.mediumObject(hit));
    }

    CausticInterior causticPathInterior()
    {
        const CausticInterior s = {path.causticInterior, path.causticObject};
        return s;
    }

    // The path's state after a vertex's BSDF sample (continuePath; not at
    // cutout and thin-wall crossings, which are no vertices).
    void causticAdvance(PRISM_IN(Hit) hit, BsdfSample bs)
    {
        const float3 a = -normalize(hit.surface.d);
        const float3 b = normalize(bs.wi);
        if (path.depth == 0) {
            path.causticCandidate = false;
            path.causticChain = 0;
            path.causticInterior = 0;
#if PRISM_NESTED_DIELECTRICS
            if (path.mediumCount != 0u) return;
#endif
#if PRISM_FEATURE_DISPERSION
            if (path.dispersionWavelength > 0.0f) return;
#endif
            if (path.inMedium || !causticView.valid || bs.null_event || bs.delta || !(bs.pdf > 0.0f)) return;
            if (backend.dispersive(hit) || !backend.causticNoCutout(hit)) return;
            const float3 ng = normalize(hit.surface.n_g);
            const float cosK = dot(ng, b);
            if (!(dot(ng, a) * cosK > 0.0f) || causticVertexSmooth(hit, a, b)) return;
            const float density =
                causticEyeDensity(causticView, causticEyePoint, hit.surface.p, ng) * bs.pdf / abs(cosK);
            path.causticDensity = density;
            path.causticCandidate = density > 0.0f && isfinite(density);
            return;
        }
        if (!path.causticCandidate) return;
        const CausticInterior s = causticStep(hit, causticPathInterior(), a, b, true);
        if (s.count < 0 || !causticVertexSmooth(hit, a, b)) {
            path.causticCandidate = false;
            return;
        }
        path.causticInterior = s.count;
        path.causticObject = s.object;
        path.causticChain += 1;
    }

    // The path is in C2 up to its light: a candidate with a smooth vertex,
    // outside every interior.
    bool causticReaches() { return path.causticCandidate && path.causticChain >= 1 && path.causticInterior == 0; }

    // The path tracer's weight of a hit on a light the pass traces from:
    // its density P_E against the light paths' (lightDensity, per path).
    float causticHitWeight(float lightDensity)
    {
        if (settings.causticDebug == kCausticDebugPathTracer) return 1.0f;
        if (settings.causticDebug == kCausticDebugLightTracer) return 0.0f;
        return powerHeuristic(path.causticDensity, float(settings.causticPaths) * lightDensity);
    }

    // An analytic light the path's segment crossed at y: the hit's weight if
    // the caustic pass weighs the path; -1 otherwise. w: the direction in
    // which a light path leaves y along the segment (crossings without a
    // vertex keep it). Distant lights: y is any point of the segment's line.
#if PRISM_FEATURE_CAUSTIC_AIM
    float causticLightWeight(uint index, LightRecord light, float3 y, float3 w)
#else
    float causticLightWeight(uint index, LightRecord light, float3 y)
#endif
    {
        if (!causticReaches() || !causticLightEligible(light)) return -1.0f;
#if PRISM_FEATURE_MNEE
        if (mneeOn && path.mneeCount >= 1 && mneeEligible(light)) {
            const bool twoSided = light.info.x != kLightSphere && (light.info.y & kLightTwoSided) != 0u;
            if (mneeOwnsAt(y, mneeLightNormal(light, y), mneeGap(light), twoSided, mneePickable(index, light)) > 0.0f)
                return -1.0f;
        }
#endif
#if PRISM_FEATURE_CAUSTIC_SUN
        if (light.info.x == kLightDistant) {
            const float across = causticSunDensity(backend, light, y, w);
            return causticHitWeight(
                causticAimLightDensity(light, settings.causticMass, causticSunPathDensity(backend, light, across)));
        }
#endif
#if PRISM_FEATURE_CAUSTIC_AIM
        const float3 p = causticOnLight(light, y, w);
        const float direction = causticAimDensity(backend, causticEmits(light), causticAimLight(light, index), p,
                                                  causticEmitNormal(light, p), w);
        return causticHitWeight(causticAimLightDensity(light, settings.causticMass, direction));
#else
        return causticHitWeight(causticLightDensity(light, settings.causticMass));
#endif
    }

    // An emitter the path hit: the hit's weight if it is an emissive
    // triangle of constant emission and the caustic pass weighs the path;
    // -1 otherwise. w: as causticLightWeight's.
#if PRISM_FEATURE_CAUSTIC_AIM
    float causticEmitterWeight(PRISM_IN(Hit) hit, float3 w)
#else
    float causticEmitterWeight(PRISM_IN(Hit) hit)
#endif
    {
        if (!causticReaches()) return -1.0f;
        const float pdfArea = backend.emitterPdfArea(hit);
        if (!(pdfArea > 0.0f) || !backend.emitterCaustic(hit)) return -1.0f;
#if PRISM_FEATURE_MNEE
        if (mneeOn && path.mneeCount >= 1 && backend.emitterMnee(hit)) {
            const float3 front = hit.surface.front_face ? hit.surface.n_g : -hit.surface.n_g;
            if (mneeOwnsAt(hit.surface.p, normalize(front), 0.0f, backend.emitterTwoSided(hit), true) > 0.0f)
                return -1.0f;
        }
#endif
#if PRISM_FEATURE_CAUSTIC_AIM
        const float3 normal = normalize(hit.surface.front_face ? hit.surface.n_g : -hit.surface.n_g);
        uint emits = kCausticEmitsFront;
        if (backend.emitterTwoSided(hit)) emits = kCausticEmitsBoth;
        const float projected = causticAimDensity(backend, emits, kCausticAimNoLight, hit.surface.p, normal, w);
#else
        float projected = 1.0f / kPi;
        if (backend.emitterTwoSided(hit)) projected = 0.5f / kPi;
#endif
        return causticHitWeight(pdfArea / settings.causticMass * projected);
    }

    // Next-event estimation at the hit towards wi reaches a light the pass
    // traces from along a path it weighs (C2: the hit is its last smooth
    // vertex). MNEE never owns such a path: next-event estimation does not
    // run at the glass vertices of an open chain (mneeGlassVertex).
    bool causticNeeExcluded(PRISM_IN(Hit) hit, float3 wi)
    {
        if (!causticRound || !path.causticCandidate || path.depth < 1) return false;
        const float3 a = -normalize(hit.surface.d);
        const float3 b = normalize(wi);
        if (!causticVertexSmooth(hit, a, b)) return false;
        return causticStep(hit, causticPathInterior(), a, b, true).count == 0;
    }
#endif

    // -----------------------------------------------------------------------
    // The steps of a path. A bounce is extend (trace the segment, media,
    // lights it crosses or the environment it escapes to), then at a surface
    // vertexLight (the NEE light sample), backend.shade (the material,
    // once), arrive (emission and cutout crossings), connectLight (the shadow
    // ray) and continuePath (roulette and the next segment). Random numbers
    // are drawn in the order of the original single loop.
    //
    // With environment MIS: BSDF sampling and next-event estimation with the
    // power heuristic; cutout null events do not count as bounces (at most 64
    // in a row). Without: BSDF sampling only, and null events are bounces.
    // Both use Russian roulette from the roulette depth on.
    // -----------------------------------------------------------------------

    void beginPath(PathRay ray, SampleSettings sampleSettings)
    {
        settings = sampleSettings;
        mis = backend.environmentMis();
        lobes = backend.lightLobes();
#if PRISM_FEATURE_MNEE
        mneeOn = mis && backend.mneeEnabled();
        mneePending = false;
        path.mneeCount = -1;
        path.mneeOriginP = (float3)0.0f;
        path.mneeOriginNg = (float3)0.0f;
        path.mneeOriginN = (float3)0.0f;
        path.mneeOriginError = 0.0f;
        path.mneeFirst = (float3)0.0f;
        path.mneeDepth = 0;
        path.mneeAllLights = false;
        path.mneePdf = 0.0f;
        path.mneeNeeProbability = 0.0f;
        path.mneeSeparate = false;
#endif
#if PRISM_FEATURE_CAUSTIC_PASS
        causticRound = mis && settings.causticPaths > 0u;
        causticEyePoint = ray.ray.origin;
        path.causticCandidate = false;
        path.causticDensity = 0.0f;
        path.causticChain = 0;
        path.causticInterior = 0;
        path.causticObject = 0u;
#if PRISM_FEATURE_CAUSTIC_SUN
        path.causticLine = ray.ray.origin;
#endif
#endif
#if PRISM_FEATURE_NEUTRAL_BACKDROP
        backdropVertex = false;
        path.backdrop = 0u;
        path.backdropWeight = (float3)0.0f;
#endif
#if PRISM_FEATURE_SHADOW_CATCHER
        backend.blockers = kBlockersAll;
        path.caught = false;
        path.shadow = 1.0f;
        path.shadowFront = (float3)0.0f;
#if PRISM_FEATURE_VOLUMES
        path.shadowFrontGlow = (float3)0.0f;
#endif
#endif
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
        crossedVisible = false;
        path.clear = settings.transparentBackground;
        path.covered = false;
        path.background = (float3)0.0f;
#endif
        maxDepth = backend.maxDepth();
        rouletteDepth = backend.rouletteDepth();
        spatial = spatialSelection(settings.spatialLights);
        allLightEntries = settings.allLights ? allLightsEntries(kMaxAllLights) : 0u;
#if PRISM_FEATURE_SAMPLING_OPTIONS
        nonDomeProbability = 0.0f;
        if (settings.separateDome && backend.lightCount() > 0u) {
            const float dome = domeSelectionProbability();
            if (dome > 0.0f && dome < 1.0f && separateDomeTable() != 0u) nonDomeProbability = 1.0f - dome;
        }
#endif
#if PRISM_FEATURE_MEDIUM_GUIDING
        exitLightEntries = settings.allLights && settings.mediumGuiding ? exitLightsEntries(kMaxAllLights) : 0u;
#endif
        path.ray = ray;
        path.radiance = (float3)0.0f;
        path.weight = (float3)1.0f;
        path.throughput = (float3)1.0f;
#if PRISM_FEATURE_DISPERSION
        path.dispersionWavelength = 0.0f;
#endif
        path.previousPosition = ray.ray.origin;
        path.previousPdf = 0.0f;
        path.previousNeeProbability = 1.0f;
        path.previousNee = false;
        path.previousAllLights = false;
#if PRISM_FEATURE_SAMPLING_OPTIONS
        path.previousSeparate = false;
        path.previousFold = false;
        path.previousNg = (float3)0.0f;
        path.previousNs = (float3)0.0f;
#endif
        path.sharpChain = true;
        path.previousDiffuse = (float3)0.0f;
        path.receiver = ~0u;
        path.depth = 0;
        path.nullCrossings = 0;
        path.volumeEvents = 0;
#if PRISM_FEATURE_VOLUMES
        path.volumeScatters = 0;
        path.volumeGlow = (float3)0.0f;
        crossVolumes = false;
#endif
#if PRISM_FEATURE_MATCHED_BOUNDARY
        path.matchedBoundary = false;
        path.mediumNee = false;
#endif
#if PRISM_FEATURE_MEDIUM_GUIDING
        path.guideEta = 0.0f;
        path.guideAxis0 = (float3)0.0f;
        path.guideAxis1 = (float3)0.0f;
        path.guideAxis2 = (float3)0.0f;
        path.guideOneMinusCos = (float3)0.0f;
        path.guideProbability = (float3)0.0f;
        path.guidePhase = 0.0f;
        path.guideForward = (float3)0.0f;
        path.probesPending = 0u;
        path.lightMis = 1.0f;
        path.probe = false;
        path.probeExited = false;
        path.probePhase = 0.0f;
        path.probeDensity = 0.0f;
#endif
        path.inMedium = false;
        path.medium = noMedium();
#if PRISM_NESTED_DIELECTRICS
        path.mediumCount = 0u;
        path.mediumObject0 = 0u;
        path.mediumObject1 = 0u;
        path.mediumObject2 = 0u;
        path.mediumIor0 = 1.0f;
        path.mediumIor1 = 1.0f;
        path.mediumIor2 = 1.0f;
        path.outerMedium = noMedium();
#endif
        path.outcome = kPrimaryUnresolved;
        path.tracking = true;
        path.active = true;
#if PRISM_LIGHT_AOVS
        path.aov.albedo = (float3)0.0f;
        path.aov.diffuse = (float3)0.0f;
        path.aov.specular = (float3)0.0f;
        path.aov.emission = (float3)0.0f;
        path.aov.normal = (float3)0.0f;
        path.aovPrimary = true;
        path.firstDiffuse = (float3)0.0f;
        path.albedoOpen = true;
        path.albedoWeight = (float3)1.0f;
#endif
    }

    // A material's medium in scene units. In auto media units MDL volume
    // coefficients are per metre (MDL spec: "per meter in world space"), so
    // they are scaled by the metres per scene unit once, as the path enters
    // the medium: every free-flight distance, transmittance and exit then
    // counts the distance in metres. Scene media units (coefficients per
    // scene unit) and scenes in metres pass 1 and skip the multiply.
    MediumCoefficients mediumInSceneUnits(MediumCoefficients medium)
    {
        if (settings.metersPerUnit != 1.0f) {
            medium.sigmaA *= settings.metersPerUnit;
            medium.sigmaS *= settings.metersPerUnit;
        }
        return medium;
    }

#if PRISM_NESTED_DIELECTRICS
    // -----------------------------------------------------------------------
    // Nested dielectrics: the interiors the path is in (PathState::medium*).
    // Without nesting the stack holds at most the one object the path is in,
    // and every decision below is the one the single medium made before.
    // While the stack is not empty, path.medium is the innermost interior's.
    // -----------------------------------------------------------------------

    uint mediumObjectAt(uint i)
    {
        if (i == 0u) return path.mediumObject0;
        if (i == 1u) return path.mediumObject1;
        return path.mediumObject2;
    }

    float mediumIorAt(uint i)
    {
        if (i == 0u) return path.mediumIor0;
        if (i == 1u) return path.mediumIor1;
        return path.mediumIor2;
    }

    void setMediumAt(uint i, uint object, float ior)
    {
        if (i == 0u) {
            path.mediumObject0 = object;
            path.mediumIor0 = ior;
        } else if (i == 1u) {
            path.mediumObject1 = object;
            path.mediumIor1 = ior;
        } else {
            path.mediumObject2 = object;
            path.mediumIor2 = ior;
        }
    }

    // The entry of `object`, or kMediumStackSize if the path is not in it.
    uint findMedium(uint object)
    {
        uint found = kMediumStackSize;
        for (uint i = 0u; i < kMediumStackSize; ++i)
            if (i < path.mediumCount && mediumObjectAt(i) == object) found = i;
        return found;
    }

    void removeMedium(uint index)
    {
        if (index >= path.mediumCount) return;
        if (index + 1u == path.mediumCount) {
            path.medium = path.outerMedium; // back in the interior around it
            path.outerMedium = noMedium();
        } else if (index + 2u == path.mediumCount) {
            path.outerMedium = noMedium();
        }
        for (uint i = 0u; i + 1u < kMediumStackSize; ++i)
            if (i >= index && i + 1u < path.mediumCount) setMediumAt(i, mediumObjectAt(i + 1u), mediumIorAt(i + 1u));
        --path.mediumCount;
    }

    void pushMedium(uint object, float ior, MediumCoefficients medium)
    {
        if (path.mediumCount >= kMediumStackSize) removeMedium(0u);
        if (path.mediumCount > 0u) path.outerMedium = path.medium;
        path.medium = medium;
        setMediumAt(path.mediumCount, object, ior);
        ++path.mediumCount;
    }

    // The path travels in the innermost interior's medium.
    void activateMedium()
    {
        path.inMedium = path.mediumCount > 0u && path.medium.valid &&
                        (maxComponent(path.medium.sigmaA) > 0.0f || mediumScatters(path.medium));
    }

    // The IOR beyond a surface from its material's side (MaterialQuery::
    // outsideIor): at a front face, the innermost interior other than the
    // object's own (a missed exit can leave it on the stack); at the back
    // face of the innermost interior, the interior around it. Otherwise 1:
    // outside everything, or a back face of an object the path did not enter
    // through its front (it started inside), as before nesting.
    float outsideIor(PRISM_IN(Hit) hit)
    {
        // Outside everything, or leaving the one interior: 1 (the common case).
        if (path.mediumCount == 0u || (path.mediumCount == 1u && !hit.surface.front_face)) return 1.0f;
        const uint object = backend.mediumObject(hit);
        float ior = 1.0f;
        if (hit.surface.front_face) {
            for (uint i = 0u; i < kMediumStackSize; ++i)
                if (i < path.mediumCount && mediumObjectAt(i) != object) ior = mediumIorAt(i);
        } else {
            const uint index = findMedium(object);
            if (index + 1u == path.mediumCount && index > 0u) ior = mediumIorAt(index - 1u);
        }
        return ior;
    }

    // A back face of an interior that encloses the innermost one (the two
    // overlap): no interface. The path crosses it unchanged, as a cutout
    // crossing, and leaves that interior. True: crossed (or ended).
    bool crossFalseInterface(PRISM_IN(Hit) hit)
    {
        if (path.mediumCount < 2u || hit.surface.front_face) return false;
        const uint index = findMedium(backend.mediumObject(hit));
        if (index + 1u >= path.mediumCount) return false; // the innermost, or not entered
        removeMedium(index);
#if PRISM_FEATURE_MNEE
        path.mneeCount = -1;
#endif
        if (path.nullCrossings >= 64) {
            path.active = false;
            return true;
        }
        path.ray = spawnRay(hit.surface, hit.surface.d, true);
        ++path.nullCrossings;
        return true;
    }

    // A transmission through the surface (not a cutout crossing). Entering
    // an interior pushes it; a thin wall leaves every medium and the back
    // face of anything but the innermost interior every interior, as the
    // single medium did.
    void crossInterface(PRISM_IN(Hit) hit, MaterialResult material)
    {
        material.medium = mediumInSceneUnits(material.medium);
        // The common cases first, without looking up the object: entering
        // from outside everything, and any back face with at most one
        // interior (it is the innermost, or the path was not in it: either
        // way the path ends outside everything).
        if (hit.surface.front_face && material.interior && path.mediumCount == 0u) {
            path.medium = material.medium;
            path.mediumObject0 = backend.mediumObject(hit);
            path.mediumIor0 = material.ior;
            path.mediumCount = 1u;
            activateMedium();
            return;
        }
        if (!hit.surface.front_face && path.mediumCount <= 1u) {
            path.mediumCount = 0u;
            path.inMedium = false;
            return;
        }
        if (hit.surface.front_face) {
            if (material.interior) {
                const uint object = backend.mediumObject(hit);
                const uint index = findMedium(object);
                if (index < kMediumStackSize) removeMedium(index);
                pushMedium(object, material.ior, material.medium);
            } else {
                path.mediumCount = 0u;
                path.medium = material.medium;
            }
        } else if (path.mediumCount > 0u && findMedium(backend.mediumObject(hit)) + 1u == path.mediumCount) {
            removeMedium(path.mediumCount - 1u);
        } else {
            path.mediumCount = 0u;
        }
        activateMedium();
    }

    // A cutout hole crossed from the inside leaves the object, and with it
    // the medium entered by refraction; staying in it absorbed the rest of
    // the path and lost every path that then escaped to the environment.
    void leaveThroughCutout(PRISM_IN(Hit) hit)
    {
        if (path.mediumCount <= 1u) { // the one interior or none: outside everything
            path.mediumCount = 0u;
            path.inMedium = false;
            return;
        }
        if (path.mediumCount > 0u) {
            const uint index = findMedium(backend.mediumObject(hit));
            if (index < kMediumStackSize) removeMedium(index);
            else path.mediumCount = 0u;
        }
        activateMedium();
    }
#else
    // The single medium (PRISM_NESTED_DIELECTRICS 0): entered through a front
    // face, left through any back face, the IOR outside always 1.
    float outsideIor(PRISM_IN(Hit) hit) { return 1.0f; }

    bool crossFalseInterface(PRISM_IN(Hit) hit) { return false; }

    void crossInterface(PRISM_IN(Hit) hit, MaterialResult material)
    {
        if (hit.surface.front_face) {
            path.medium = mediumInSceneUnits(material.medium);
            path.inMedium = path.medium.valid && (maxComponent(path.medium.sigmaA) > 0.0f ||
                                                  mediumScatters(path.medium));
        } else {
            path.inMedium = false;
        }
    }

    void leaveThroughCutout(PRISM_IN(Hit) hit) { path.inMedium = false; }
#endif

#if PRISM_FEATURE_MEDIUM_GUIDING
    // The path is in one interior only (probes leave nested ones alone).
    bool singleInterior()
    {
#if PRISM_NESTED_DIELECTRICS
        return path.mediumCount <= 1u;
#else
        return true;
#endif
    }

    // The cone of walk directions from x that refract into analytic light
    // `index` (kGuideSharpPdf). One ray towards the light finds the boundary
    // point and its normal; the direction refracting there into the light is
    // refined on the plane of that point. Invalid where that ray meets no
    // back face or the light is behind the boundary.
    MediumGuide mediumGuide(float3 x, uint index)
    {
        MediumGuide guide;
        guide.axis = (float3)0.0f;
        guide.oneMinusCos = 0.0f;
        guide.reach = 0.0f;
        guide.valid = false;
        const LightRecord light = backend.light(index);
#if PRISM_FEATURE_SAMPLING_OPTIONS
        // Probes gather analytic lights as they cross them; an emissive
        // sphere is geometry, which they do not collect.
        if ((light.info.y & kLightGeometric) != 0u) return guide;
#endif
        const bool distant = light.info.x == kLightDistant;
        const float3 center = xyz(light.p0);
        const float radius = lightBoundingRadius(light);
        const float3 toLight = distant ? -normalize(xyz(light.n)) : normalize(center - x);
        if (!distant && !(dot(center - x, center - x) > radius * radius)) return guide;
        PathRay ray;
        ray.ray = makeRay(x, toLight);
        ray.ray.tnear = 0.0f;
        ray.footprint = path.ray.footprint;
        ray.footprint.exact = false;
        const Hit hit = backend.intersect(ray);
        if (!hit.surface.valid || hit.surface.front_face) return guide;
        const float3 outward = -hit.surface.n; // normals face the ray
        const float eta = path.guideEta;
        float3 y = hit.surface.p;
        float3 axis = toLight;
        float sinOut = distant ? sqrt(max(0.0f, light.u.x * (2.0f - light.u.x))) : 0.0f;
        float cosOut = 1.0f;
        float cosIn = 1.0f;
        float travel = hit.surface.t;
        for (int iteration = 0; iteration < 3; ++iteration) {
            float3 wo = toLight;
            if (!distant) {
                const float3 e = center - y;
                const float distance = length(e);
                if (!(distance > radius)) return guide;
                wo = e / distance;
                sinOut = radius / distance;
            }
            cosOut = dot(wo, outward);
            if (!(cosOut > 0.0f)) return guide;
            cosIn = sqrt(max(0.0f, 1.0f - (1.0f - cosOut * cosOut) / (eta * eta)));
            if (!(cosIn > 0.0f)) return guide;
            // The inside direction that refracts into wo (Snell's law, IOR
            // ratio eta inside over outside).
            axis = normalize(wo / eta + outward * (cosIn - cosOut / eta));
            const float along = dot(axis, outward);
            const float s = dot(y - x, outward) / along;
            if (!(along > 0.0f) || !(s > 0.0f)) return guide;
            y = x + axis * s;
            travel = s;
        }
        // Half angle of the light's bounding sphere refracted inside: 1/eta
        // across the plane of incidence, cosOut / (eta cosIn) in it.
        const float angleOut = asin(min(1.0f, sinOut));
        const float angleIn = angleOut * max(1.0f, cosOut / cosIn) / eta;
        const float angle = min(kGuideMaxAngle, angleIn * kGuideAngleScale + kGuideMinAngle);
        const float s = sin(0.5f * angle);
        guide.axis = axis;
        guide.oneMinusCos = 2.0f * s * s;
        guide.reach = channelMean(exp(-(path.medium.sigmaA + path.medium.sigmaS) * travel), channelShares(path.weight));
        guide.valid = true;
        return guide;
    }

    // Probe k's cone (prepareProbes).
    float3 guideAxisAt(uint k)
    {
        if (k == 0u) return path.guideAxis0;
        if (k == 1u) return path.guideAxis1;
        return path.guideAxis2;
    }

    // The density of direction d over the probes of the last scattering
    // event: each probe's probability times its cone's density.
    float probesDensity(float3 d)
    {
        float density = 0.0f;
        for (uint k = 0u; k < kMaxProbeLights; ++k) {
            const float probability = component(path.guideProbability, k);
            const float oneMinusCos = component(path.guideOneMinusCos, k);
            if (probability > 0.0f && dot(d, guideAxisAt(k)) >= 1.0f - oneMinusCos)
                density += probability * conePdf(oneMinusCos);
        }
        return density;
    }

    // At a scattering event at `position` (the walk already continues in
    // `direction`, sampled around `forward`): the cones of the boundary
    // probes towards each analytic light (with more than kMaxProbeLights, one
    // picked by uLight in proportion to lightImportance at the event), each
    // drawn with probability reach x kProbeScale; then the probes drawn run
    // one after the other, the walk kept aside (walk) until the last ends.
    void prepareProbes(float3 position, float3 forward, float3 direction, float uLight)
    {
        const uint count = backend.analyticLightCount();
        if (count == 0u) return;
        const uint probes = count > kMaxProbeLights ? 1u : count;
        uint picked = 0u;
        if (count > kMaxProbeLights) {
            float total = 0.0f;
            for (uint i = 0u; i < min(count, kMaxSpatialLights); ++i)
                total += lightImportance(backend.light(i), position, settings.luminance);
            if (!(total > 0.0f)) return;
            float remaining = uLight * total;
            for (uint i = 0u; i < min(count, kMaxSpatialLights); ++i) {
                const float w = lightImportance(backend.light(i), position, settings.luminance);
                if (w > 0.0f) {
                    picked = i;
                    if (remaining < w) break;
                    remaining -= w;
                }
            }
        }
        const uint group = path.sampler.dimension + kProbeDimensions;
        const float4 v = path.sampler.pointAt(group, 0u);
        uint pending = 0u;
        float3 probability = (float3)0.0f;
        float3 oneMinusCos = (float3)0.0f;
        for (uint k = 0u; k < kMaxProbeLights; ++k) {
            if (k >= probes) break;
            const MediumGuide guide = mediumGuide(position, count > kMaxProbeLights ? picked : k);
            if (!guide.valid) continue;
            const float p = min(1.0f, guide.reach * kProbeScale);
            if (!(p > 0.0f)) continue;
            if (k == 0u) path.guideAxis0 = guide.axis;
            else if (k == 1u) path.guideAxis1 = guide.axis;
            else path.guideAxis2 = guide.axis;
            if (k == 0u) {
                probability.x = p;
                oneMinusCos.x = guide.oneMinusCos;
                if (v.x < p) pending |= 1u;
            } else if (k == 1u) {
                probability.y = p;
                oneMinusCos.y = guide.oneMinusCos;
                if (v.y < p) pending |= 2u;
            } else {
                probability.z = p;
                oneMinusCos.z = guide.oneMinusCos;
                if (v.z < p) pending |= 4u;
            }
        }
        path.guideProbability = probability;
        path.guideOneMinusCos = oneMinusCos;
        path.guidePhase = mediumPhasePdf(path.medium, dot(forward, direction));
        path.guideForward = forward;
        if (pending == 0u) return;
        path.probesPending = pending;
        walk = path;
        nextProbe();
    }

    // The walk kept aside, as the path again. Its sampler's pixel and
    // scrambles are the probe's; a walk is never a probe, so its probe
    // state is that of beginPath: neither is kept in `walk`.
    void restoreWalk()
    {
        const Sampler sampler = path.sampler;
        const float3 radiance = path.radiance;
#if PRISM_LIGHT_AOVS
        const LightAovSample aov = path.aov;
#endif
        path = walk;
        path.sampler.index = sampler.index;
        path.sampler.seed = sampler.seed;
#if PRISM_FEATURE_SAMPLING_OPTIONS
        path.sampler.sobolGroups = sampler.sobolGroups;
#endif
        path.radiance = radiance;
#if PRISM_LIGHT_AOVS
        path.aov = aov;
#endif
        path.probe = false;
        path.probeExited = false;
        path.probePhase = 0.0f;
        path.probeDensity = 0.0f;
    }

    // The next pending probe of the walk (walk.probesPending), from the
    // walk's scattering event.
    void nextProbe()
    {
        const uint pending = walk.probesPending;
        const uint k = (pending & 1u) != 0u ? 0u : ((pending & 2u) != 0u ? 1u : 2u);
        walk.probesPending = pending & ~(1u << k);
        restoreWalk();
        path.probesPending = 0u;
        path.probe = true;
        path.probeExited = false;
        path.sampler.dimension += kProbeDimensions * (k + 2u);
        const float4 v = path.sampler.next4();
        const float oneMinusCos = component(path.guideOneMinusCos, k);
        const float3 d = sampleCone(guideAxisAt(k), 1.0f - oneMinusCos, float2(v.x, v.y));
        path.probePhase = mediumPhasePdf(path.medium, dot(path.guideForward, d));
        path.probeDensity = probesDensity(d);
        path.guideProbability = (float3)0.0f;
        path.ray.ray = makeRay(path.ray.ray.origin, d);
        path.ray.ray.tnear = 0.0f;
    }

    // A probe ends: the next one, or back to the walk with the light the
    // probes found.
    void endProbe()
    {
        if (walk.probesPending != 0u) {
            nextProbe();
            return;
        }
        restoreWalk();
        path.probesPending = 0u;
    }
#endif

#if PRISM_FEATURE_SAMPLING_OPTIONS
    // Russian roulette's survival probability at a surface for the path's
    // weight (SampleSettings::rouletteMode); 1: the path always goes on.
    float rouletteSurvival()
    {
        return clamp(maxComponent(path.throughput), 0.05f, settings.rouletteMode == 1u ? 1.0f : 0.95f);
    }

#endif
#if PRISM_FEATURE_MATCHED_BOUNDARY
    // Delta lights (a distant light of angle 0, a point light) at a
    // scattering event in a medium the path entered through an index-matched
    // boundary (matchedBoundary). No sampled direction reaches a delta light,
    // and such a boundary is no interface for light (it neither deflects,
    // reflects nor tints), so a shadow ray through it is their only way into
    // the medium: without one, a scattering medium inside an IOR 1 surface
    // stayed dark under a distant light. Each delta analytic light (one
    // picked uniformly by white noise above kMaxMatchedBoundaryLights) is
    // connected with selection probability 1, weighted by the phase function
    // and the transmittance to the boundary, which the shadow ray must meet
    // as the back face of the medium's object before it goes on as any shadow
    // ray. Other lights stay with phase sampling (and the boundary probes):
    // nothing is counted twice, so no MIS weight.
    void matchedBoundaryLights(float3 position, float3 forward)
    {
#if PRISM_NESTED_DIELECTRICS
        if (path.mediumCount != 1u) return;
#endif
        const uint count = backend.analyticLightCount();
        if (count == 0u) return;
        uint first = 0u;
        uint last = count;
        float selection = 1.0f;
        if (count > kMaxMatchedBoundaryLights) {
            first = min(uint(backend.rng.next() * float(count)), count - 1u);
            last = first + 1u;
            selection = 1.0f / float(count);
        }
        const float3 sigmaT = mediumExtinction(path.medium);
        for (uint i = first; i < last; ++i) {
            const LightRecord record = backend.light(i);
#if PRISM_FEATURE_SAMPLING_OPTIONS
            if ((record.info.y & kLightGeometric) != 0u) continue;
#endif
            if (record.info.w != 0u && (path.receiver & record.info.w) == 0u) continue;
            LightSample light = sampleLight(record, position, float2(0.5f, 0.5f)).sample;
            if (!light.valid || !light.delta || !(light.pdf > 0.0f)) continue;
#if PRISM_FEATURE_SHAPED_LIGHTS
            if ((record.info.y & kLightShaped) != 0u) light.radiance *= shapingFactor(record, -light.wi);
#endif
            if (!(maxComponent(light.radiance) > 0.0f)) continue;
            PathRay ray;
            ray.ray = makeRay(position, light.wi);
            ray.ray.tnear = 0.0f;
            ray.footprint = path.ray.footprint;
            ray.footprint.exact = false;
            const Hit hit = backend.intersect(ray);
            float travel = light.distance;
            float3 visibleLight = (float3)1.0f;
            if (!hit.surface.valid) {
                if (!isfinite(light.distance)) continue; // open surface: no boundary towards the light
            } else if (hit.surface.t < light.distance) {
                // The light is beyond the boundary: the first surface must be
                // the back face of the medium's own object.
                if (hit.surface.front_face) continue;
#if PRISM_NESTED_DIELECTRICS
                if (backend.mediumObject(hit) != path.mediumObject0) continue;
#endif
                travel = hit.surface.t;
                PathRay shadow = spawnShadowRay(hit.surface, light.wi, distanceLeft(light.distance, travel), true);
                if (shadow.ray.tfar > shadow.ray.tnear) visibleLight = visible(shadow, shadowLinkBit(record));
            }
#if PRISM_FEATURE_VOLUMES
            visibleLight *= volumeLightTransmittance(ray, travel);
#endif
            if (!(maxComponent(visibleLight) > 0.0f)) continue;
            const float phase = mediumPhasePdf(path.medium, dot(forward, light.wi));
            const float3 contribution = path.weight * light.radiance * visibleLight * exp(-sigmaT * travel) *
                                        (phase / (selection * light.pdf));
            PRISM_GATHER_DIRECT(contribution * contributionWeight(settings.contributions, path.depth + 1), contribution,
                                path.backdropWeight * light.radiance);
        }
    }

    // Whether a transmission through a boundary between IORs `ior` and
    // `outside` is index-matched: smooth, straight along the ray's direction
    // d, and untinted (matchedBoundary).
    bool matchedCrossing(BsdfSample bs, float ior, float outside, float3 d)
    {
        return abs(ior - outside) <= kMatchedBoundaryIor && (bs.delta || bs.pdf >= kMatchedBoundarySharpPdf) &&
               dot(normalize(bs.wi), normalize(d)) >= 1.0f - kMatchedBoundaryDeflection &&
               abs(bs.color.x - 1.0f) <= 1e-3f && abs(bs.color.y - 1.0f) <= 1e-3f && abs(bs.color.z - 1.0f) <= 1e-3f;
    }

    // The walk meets the boundary of its medium on the segment straight from
    // a scattering event that sampled lights (mediumNee): the light samples
    // of that event reach the lights behind the boundary along such segments,
    // so the vertex there samples none itself, and a straight crossing keeps
    // the event's MIS state (continuePath).
    bool mediumNeeExit(PRISM_IN(Hit) hit)
    {
        if (!path.mediumNee || hit.surface.front_face) return false;
        const float3 from = hit.surface.o - path.previousPosition;
        if (dot(from, from) != 0.0f) return false; // a cutout or a thin wall came between
#if PRISM_NESTED_DIELECTRICS
        if (backend.mediumObject(hit) != path.mediumObject0) return false;
#endif
        return true;
    }

    // One light sample of mediumLights: the light `pick` from `position`
    // seen by a medium (as diffuse lobes see it), connected through the
    // boundary when the light is behind it and phase sampling reaches it too
    // (not a delta light), weighted against phase sampling by the power
    // heuristic.
    void mediumLight(float3 position, float3 forward, LightPick pick, float4 u, float neeProbability)
    {
        float3 wi;
        float3 radiance;
        float distance = infinity();
        float pdf;
        uint shadowBit = 0u;
        if (pick.index >= backend.lightCount()) {
            const EnvironmentLightSample dome = backend.sampleEnvironment(u, domeFootprint());
            if (!(dome.pdf > 0.0f && isfinite(dome.pdf))) return;
            wi = dome.wi;
            radiance = lobes ? backend.environmentLobes(dome.wi, domeFootprint()).diffuse : dome.radiance;
            pdf = dome.pdf;
        } else {
            const LightRecord record = backend.light(pick.index);
            if (record.info.w != 0u && (path.receiver & record.info.w) == 0u) return;
            const LightSampleTextured sampled = sampleLight(record, position, float2(u.x, u.y));
            const LightSample light = sampled.sample;
            if (!light.valid || light.delta || !(light.pdf > 0.0f)) return; // delta: matchedBoundaryLights
            wi = light.wi;
            radiance = light.radiance;
            distance = light.distance;
            pdf = light.pdf;
#if PRISM_FEATURE_SAMPLING_OPTIONS
            // An emissive sphere of the geometry (vertexLight).
            if ((record.info.y & kLightGeometric) != 0u) distance = max(0.0f, distance - 0.01f * record.p0.w);
#endif
            shadowBit = shadowLinkBit(record);
            if (backend.varyingEmitters() && (record.info.y & kLightVaryingEmission) != 0u) {
                PathRay lookup;
                lookup.ray = makeRay(position, wi);
                lookup.ray.tnear = 0.0f;
                lookup.footprint = path.ray.footprint;
                lookup.footprint.exact = false;
                radiance = backend.emitterRadiance(record, primitiveBarycentrics(record, sampled.texcoord), lookup,
                                                   distance);
            }
#if PRISM_FEATURE_TEXTURED_LIGHTS
            if ((record.info.y & kLightTextured) != 0u) radiance *= backend.lightTexture(record.info.z, sampled.texcoord);
#endif
#if PRISM_FEATURE_SHAPED_LIGHTS
            if ((record.info.y & kLightShaped) != 0u) radiance *= shapingFactor(record, -wi);
#endif
            if (lobes) radiance *= record.lobes.x;
        }
        pdf *= neeProbability * pick.pmf;
        if (!(pdf > 0.0f) || !(maxComponent(radiance) > 0.0f)) return;
        // The boundary: the back face of the medium's own object, in front of
        // the light (a light inside the medium is phase sampling's alone:
        // segments in a medium cross no light).
        PathRay ray;
        ray.ray = makeRay(position, wi);
        ray.ray.tnear = 0.0f;
        ray.footprint = path.ray.footprint;
        ray.footprint.exact = false;
        const Hit hit = backend.intersect(ray);
        if (!hit.surface.valid || hit.surface.front_face || !(hit.surface.t < distance * (1.0f - 1e-4f))) return;
#if PRISM_NESTED_DIELECTRICS
        if (backend.mediumObject(hit) != path.mediumObject0) return;
#endif
        // The medium is homogeneous along the segment (its coefficients are
        // those of the walk), so the transmittance is exp(-sigma_t t): what
        // ratio tracking against a majorant of sigma_t gives, without noise.
        const float phase = mediumPhasePdf(path.medium, dot(forward, wi));
        const float3 contribution = path.weight * radiance * exp(-mediumExtinction(path.medium) * hit.surface.t) *
                                    (phase * powerHeuristic(pdf, phase) / pdf);
        if (!(maxComponent(contribution) > 0.0f)) return;
        PathRay shadow = spawnShadowRay(hit.surface, wi, distanceLeft(distance, hit.surface.t), true);
        float3 visibleLight = (float3)1.0f;
        if (shadow.ray.tfar > shadow.ray.tnear) visibleLight = visible(shadow, shadowBit);
#if PRISM_FEATURE_VOLUMES
        visibleLight *= volumeLightTransmittance(ray, hit.surface.t);
#endif
        if (!(maxComponent(visibleLight) > 0.0f)) return;
        PRISM_GATHER_DIRECT(contribution * visibleLight * contributionWeight(settings.contributions, path.depth + 1),
                            contribution * visibleLight, path.backdropWeight * radiance);
    }

    // Next-event estimation at a scattering event in a medium entered
    // through an index-matched boundary (prism:paths:mediumGuiding): one light
    // chosen as at a surface (beginVertex: the selection, the dome with
    // probability 1 beside it with separateDome, the spatial choice of
    // analytic lights, the sampling probability), connected through the
    // boundary (mediumLight). The phase sample `direction` gets the event's
    // MIS state: the light the walk meets after a straight exit through the
    // boundary is weighted against these light samples (continuePath).
    void mediumLights(float3 position, float3 forward, float3 direction)
    {
        if (!settings.mediumGuiding || !mis || path.depth + 1 >= maxDepth) return;
#if PRISM_NESTED_DIELECTRICS
        if (path.mediumCount != 1u) return;
#endif
        float neeProbability = 1.0f;
        if (settings.neeProbabilityMin > 0.0f && path.depth >= settings.neeFromDepth)
            neeProbability = clamp(maxComponent(path.weight), settings.neeProbabilityMin, 1.0f);
        const uint lightCount = backend.lightCount();
        path.mediumNee = true;
        path.previousPdf = mediumPhasePdf(path.medium, dot(forward, direction));
        path.previousNeeProbability = neeProbability;
        path.previousPosition = position;
        path.previousAllLights = false;
#if PRISM_FEATURE_SAMPLING_OPTIONS
        const bool separate = lightCount > 0u && nonDomeProbability > 0.0f;
        path.previousSeparate = separate;
        path.previousFold = false;
#endif
        if (neeProbability < 1.0f && path.sampler.next1() >= neeProbability) return;
        LightPick pick;
        pick.index = 0u;
        pick.pmf = 1.0f;
        if (lightCount > 0u) {
            const float4 u = path.sampler.next4();
#if PRISM_FEATURE_SAMPLING_OPTIONS
            if (separate) pick = pickFrom(u.x, separateDomeTable(), lightCount);
            else pick = pickLight(u.x);
#else
            pick = pickLight(u.x);
#endif
            if (spatial && pick.index < backend.analyticLightCount()) {
                const AnalyticLightSums sums = analyticSums(position, path.receiver);
                if (sums.importance > 0.0f) pick.index = pickAnalytic(position, path.receiver, sums, u.y);
                pick.pmf = analyticPmf(backend.light(pick.index), position, path.receiver, sums);
#if PRISM_FEATURE_SAMPLING_OPTIONS
                if (separate) pick.pmf /= nonDomeProbability;
#endif
            }
        }
#if PRISM_FEATURE_SAMPLING_OPTIONS
        if (separate) {
            LightPick dome;
            dome.index = lightCount;
            dome.pmf = 1.0f;
            mediumLight(position, forward, dome, path.sampler.next4(), neeProbability);
        }
#endif
        mediumLight(position, forward, pick, path.sampler.next4(), neeProbability);
    }
#endif

    // A scattering event inside the medium, scatterDistance along the ray;
    // shares: the channels' in the choice of the one that sampled it.
    void scatterInMedium(float scatterDistance, float3 sigmaT, float3 shares)
    {
        const float3 transmittance = exp(-sigmaT * scatterDistance);
        const float pdf = channelMean(sigmaT * transmittance, shares);
        if (!(pdf > 0.0f)) {
            path.active = false;
            return;
        }
        const float3 factor = path.medium.sigmaS * transmittance / pdf;
        path.weight *= factor;
        path.throughput *= factor;
        path.sharpChain = false;
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
        path.clear = false;
#endif
#if PRISM_FEATURE_MNEE
        path.mneeCount = -1;
#endif
#if PRISM_FEATURE_CAUSTIC_PASS
        path.causticCandidate = false;
#endif
        if (++path.volumeEvents > kMaxMediumEvents) {
            path.active = false;
            return;
        }
        if (path.volumeEvents > 8) {
            // Drawn for a survival of 1 too: rounding of a weight near 1 must not shift the random numbers.
            const float q = walkSurvival(path.weight, path.volumeEvents);
            if (path.sampler.next1() >= q) {
                path.active = false;
                return;
            }
            path.weight *= 1.0f / q;
            path.throughput *= 1.0f / q;
        }
        const float3 position = path.ray.ray.origin + path.ray.ray.direction * scatterDistance;
        const float4 u = path.sampler.next4();
        const float3 forward = path.ray.ray.direction;
#if PRISM_FEATURE_PHASE_LOBES
        const float3 direction = sampleMediumPhase(path.medium, forward, float3(u.x, u.y, u.z));
#else
        const float3 direction = sampleHenyeyGreenstein(forward, path.medium.g, float2(u.x, u.y));
#endif
        const RayFootprint footprint = path.ray.footprint;
        path.ray.ray = makeRay(position, direction);
        path.ray.ray.tnear = 0.0f;
        path.ray.footprint = footprint;
        path.ray.footprint.exact = false;
        path.previousNee = false;
        path.previousDiffuse = (float3)1.0f; // lights see scattering in media as diffuse
#if PRISM_FEATURE_MATCHED_BOUNDARY
        path.mediumNee = false;
        if (path.matchedBoundary) {
            matchedBoundaryLights(position, forward);
            mediumLights(position, forward, direction);
        }
#endif
#if PRISM_FEATURE_MEDIUM_GUIDING
        path.guideProbability = (float3)0.0f;
        // Light samples through a matched boundary replace the probes.
#if PRISM_FEATURE_MATCHED_BOUNDARY
        const bool probes = !path.mediumNee;
#else
        const bool probes = true;
#endif
        if (probes && settings.mediumGuiding && path.guideEta > 0.0f && path.volumeEvents <= kGuideMaxEvents &&
            singleInterior())
            prepareProbes(position, forward, direction, u.w);
#endif
    }

#if PRISM_FEATURE_VOLUMES
    // -----------------------------------------------------------------------
    // Heterogeneous volumes (volumes.h). A segment that meets a volume's box
    // tracks it: delta tracking for the path's free flight (extend), ratio
    // tracking for shadow rays (visible) and for the analytic lights a
    // segment crosses (volumeLightTransmittance). The tracking draws from
    // white-noise streams hashed from one draw of backend.rng per segment that
    // meets a box, so scenes and segments without volumes draw nothing more.
    // -----------------------------------------------------------------------

    // The seed of one segment's tracking streams.
    uint volumeSeed()
    {
        backend.rng.next();
        return hashUint(backend.rng.state ^ 0x5bd1e995u);
    }

    // The transmittance through the volumes from the ray's origin to a light
    // it crosses at distance t: an estimate of its own, so the light is seen
    // whatever the path's free flight does on the segment.
    float3 volumeLightTransmittance(PathRay ray, float t)
    {
        if (!volumesOverlap(backend, ray.ray.origin, ray.ray.direction, ray.ray.tnear, t)) return (float3)1.0f;
        bool capped = false;
        const float3 transmittance =
            volumeTransmittance(backend, ray.ray.origin, ray.ray.direction, ray.ray.tnear, t, volumeSeed(), capped);
        if (capped) backend.volumeStepCap();
        return transmittance;
    }

    // The volumes' emission on the path's segment up to the hit (or the ray's
    // end), whatever the free flight does there. No light sample or boundary
    // probe reaches it, so it has no MIS weight.
    void gatherVolumeEmission(PRISM_IN(Hit) hit, bool inMedium)
    {
        const float tEnd = hit.surface.valid ? hit.surface.t : path.ray.ray.tfar;
        const float3 origin = path.ray.ray.origin;
        const float3 direction = path.ray.ray.direction;
        if (!volumeEmissionOverlaps(backend, origin, direction, path.ray.ray.tnear, tEnd)) return;
        float3 mediumSigmaT = (float3)0.0f;
        float3 mediumShares = (float3)0.0f;
        if (inMedium) {
            mediumSigmaT = mediumExtinction(path.medium);
#if PRISM_FEATURE_MEDIUM_SCATTERING
            if (maxComponent(path.medium.sigmaS) > 0.0f) mediumShares = channelShares(path.weight);
#endif
        }
        bool capped = false;
        const float3 radiance = volumeEmission(backend, origin, direction, path.ray.ray.tnear, tEnd, volumeSeed(),
                                               mediumSigmaT, mediumShares, capped);
        if (capped) backend.volumeStepCap();
        const float3 light = path.weight * radiance * contributionWeight(settings.contributions, path.depth);
        if (path.tracking) path.volumeGlow += light * clampContribution(light, lightEvents(false));
        PRISM_GATHER(light, path.backdropWeight * radiance);
    }

    // One light sample at a scattering event in a volume: the light `pick`
    // from `position`, weighted against phase sampling by the power heuristic
    // (delta lights: weight one). The shadow ray sees every volume and surface
    // on the way (visible).
    void volumeLight(float3 position, float3 forward, float g, LightPick pick, float4 u, float neeProbability)
    {
        float3 wi;
        float3 radiance;
        float distance = infinity();
        float pdf;
        bool delta = false;
        uint shadowBit = 0u;
        if (pick.index >= backend.lightCount()) {
            const EnvironmentLightSample dome = backend.sampleEnvironment(u, domeFootprint());
            if (!(dome.pdf > 0.0f && isfinite(dome.pdf))) return;
            wi = dome.wi;
            radiance = lobes ? backend.environmentLobes(dome.wi, domeFootprint()).diffuse : dome.radiance;
            pdf = dome.pdf;
        } else {
            const LightRecord record = backend.light(pick.index);
            if (record.info.w != 0u && (path.receiver & record.info.w) == 0u) return;
            const LightSampleTextured sampled = sampleLight(record, position, float2(u.x, u.y));
            const LightSample light = sampled.sample;
            if (!light.valid || !(light.pdf > 0.0f)) return;
            wi = light.wi;
            radiance = light.radiance;
            distance = light.distance;
            pdf = light.pdf;
            delta = light.delta;
#if PRISM_FEATURE_SAMPLING_OPTIONS
            // An emissive sphere of the geometry (vertexLight).
            if ((record.info.y & kLightGeometric) != 0u) distance = max(0.0f, distance - 0.01f * record.p0.w);
#endif
            shadowBit = shadowLinkBit(record);
            if (backend.varyingEmitters() && (record.info.y & kLightVaryingEmission) != 0u) {
                PathRay lookup;
                lookup.ray = makeRay(position, wi);
                lookup.ray.tnear = 0.0f;
                lookup.footprint = path.ray.footprint;
                lookup.footprint.exact = false;
                radiance = backend.emitterRadiance(record, primitiveBarycentrics(record, sampled.texcoord), lookup,
                                                   distance);
            }
#if PRISM_FEATURE_TEXTURED_LIGHTS
            if ((record.info.y & kLightTextured) != 0u) radiance *= backend.lightTexture(record.info.z, sampled.texcoord);
#endif
#if PRISM_FEATURE_SHAPED_LIGHTS
            if ((record.info.y & kLightShaped) != 0u) radiance *= shapingFactor(record, -wi);
#endif
            if (lobes) radiance *= record.lobes.x;
        }
        pdf *= neeProbability * pick.pmf;
        if (!(pdf > 0.0f) || !(maxComponent(radiance) > 0.0f)) return;
        const float phase = henyeyGreensteinPdf(dot(forward, wi), g);
        const float misWeight = delta ? 1.0f : powerHeuristic(pdf, phase);
        const float3 contribution = path.weight * radiance * (phase * misWeight / pdf);
        if (!(maxComponent(contribution) > 0.0f)) return;
        PathRay shadow;
        shadow.ray = makeRay(position, wi);
        shadow.ray.tnear = 0.0f;
        if (isfinite(distance)) shadow.ray.tfar = distance * (1.0f - 1e-4f);
        shadow.footprint = path.ray.footprint;
        shadow.footprint.exact = false;
        const float3 visibleLight = visible(shadow, shadowBit);
        if (!(maxComponent(visibleLight) > 0.0f)) return;
        // path.volumeEvents counts this event already, as for light that phase sampling finds.
        PRISM_GATHER(contribution * visibleLight * contributionWeight(settings.contributions, path.depth),
                     path.backdropWeight * radiance);
    }

    // A real collision in volume `index`, its field `value`, at distance t along the path's ray
    // (the weight already holds the tracking's): the path ends past the
    // volume depth (backend.maxVolumeDepth(), scattering events in volumes;
    // counted at its largest value: volumeEventCap); Russian roulette
    // on the path's weight, in either rouletteMode without an upper bound (0.95
    // per event raises the weights of a white volume's long paths without
    // limit, and few of them then carry the light); next-event
    // estimation (one light chosen as at a surface; in an interior only a
    // scattering medium behind an index-matched boundary, mediumLights: no
    // shadow ray leaves the others), then a Henyey-Greenstein direction whose
    // MIS state the next segment's lights are weighted with.
    void scatterInVolume(float t, uint index, float value)
    {
        const VolumeRecord v = volumeAt(backend, index, value);
        path.sharpChain = false;
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
        path.clear = false;
#endif
#if PRISM_FEATURE_MNEE
        path.mneeCount = -1;
#endif
#if PRISM_FEATURE_CAUSTIC_PASS
        path.causticCandidate = false;
#endif
#if PRISM_FEATURE_NEUTRAL_BACKDROP
        path.backdrop |= kBackdropNot;
#endif
        if (path.tracking) {
            path.outcome = kPrimaryAccepted;
            path.tracking = false;
        }
#if PRISM_LIGHT_AOVS
        // The first scattering vertex: albedo the single-scattering albedo, no normal.
        if (aovs) {
            if (path.albedoOpen) {
                path.albedoOpen = false;
                path.aov.normal = (float3)0.0f;
                const float3 extinction = volumeExtinction(v);
                path.aov.albedo = path.albedoWeight * float3(extinction.x > 0.0f ? v.sigmaS.x / extinction.x : 0.0f,
                                                             extinction.y > 0.0f ? v.sigmaS.y / extinction.y : 0.0f,
                                                             extinction.z > 0.0f ? v.sigmaS.z / extinction.z : 0.0f);
            }
            if (path.aovPrimary) {
                path.aovPrimary = false;
                path.firstDiffuse = (float3)1.0f;
            }
        }
#endif
        ++path.volumeEvents;
        if (++path.volumeScatters > backend.maxVolumeDepth()) {
            if (path.volumeScatters > kMaxVolumeScatters) backend.volumeEventCap();
            path.active = false;
            return;
        }
        if (path.volumeEvents > 8) {
            // Drawn for a survival of 1 too: rounding of a weight near 1 must not shift the random numbers.
            const float q = walkSurvival(path.weight, path.volumeEvents);
            if (path.sampler.next1() >= q) {
                path.active = false;
                return;
            }
            path.weight *= 1.0f / q;
            path.throughput *= 1.0f / q;
        }
        const float3 forward = normalize(path.ray.ray.direction);
        const float3 position = path.ray.ray.origin + path.ray.ray.direction * t;
        const float4 u = path.sampler.next4();
        const float3 direction = sampleHenyeyGreenstein(forward, v.g, float2(u.x, u.y));
        path.receiver = ~0u;
        // Next-event estimation (mediumLights' choice of the light).
        const bool nee = mis && !path.inMedium;
        float neeProbability = 1.0f;
        if (settings.neeProbabilityMin > 0.0f && path.depth >= settings.neeFromDepth)
            neeProbability = clamp(maxComponent(path.weight), settings.neeProbabilityMin, 1.0f);
        const uint lightCount = backend.lightCount();
#if PRISM_FEATURE_SAMPLING_OPTIONS
        const bool separate = lightCount > 0u && nonDomeProbability > 0.0f;
#endif
        if (nee && !(neeProbability < 1.0f && path.sampler.next1() >= neeProbability)) {
            LightPick pick;
            pick.index = 0u;
            pick.pmf = 1.0f;
            if (lightCount > 0u) {
                const float4 l = path.sampler.next4();
#if PRISM_FEATURE_SAMPLING_OPTIONS
                if (separate) pick = pickFrom(l.x, separateDomeTable(), lightCount);
                else pick = pickLight(l.x);
#else
                pick = pickLight(l.x);
#endif
                if (spatial && pick.index < backend.analyticLightCount()) {
                    const AnalyticLightSums sums = analyticSums(position, path.receiver);
                    if (sums.importance > 0.0f) pick.index = pickAnalytic(position, path.receiver, sums, l.y);
                    pick.pmf = analyticPmf(backend.light(pick.index), position, path.receiver, sums);
#if PRISM_FEATURE_SAMPLING_OPTIONS
                    if (separate) pick.pmf /= nonDomeProbability;
#endif
                }
            }
#if PRISM_FEATURE_SAMPLING_OPTIONS
            if (separate) {
                LightPick dome;
                dome.index = lightCount;
                dome.pmf = 1.0f;
                volumeLight(position, forward, v.g, dome, path.sampler.next4(), neeProbability);
            }
#endif
            volumeLight(position, forward, v.g, pick, path.sampler.next4(), neeProbability);
        }
        const RayFootprint footprint = path.ray.footprint;
        path.ray.ray = makeRay(position, direction);
        path.ray.ray.tnear = 0.0f;
        path.ray.footprint = footprint;
        path.ray.footprint.exact = false;
        path.previousNee = nee;
        path.previousPdf = henyeyGreensteinPdf(dot(forward, direction), v.g);
        path.previousNeeProbability = neeProbability;
        path.previousPosition = position;
        path.previousAllLights = false;
#if PRISM_FEATURE_SAMPLING_OPTIONS
        path.previousSeparate = separate;
        path.previousFold = false;
#endif
        path.previousDiffuse = (float3)1.0f; // lights see scattering in volumes as diffuse
#if PRISM_FEATURE_MATCHED_BOUNDARY
        path.mediumNee = false;
        if (path.inMedium && path.matchedBoundary && mediumScatters(path.medium)) {
            // The light samples of the medium's own events, with the volume's phase function.
            const MediumCoefficients medium = path.medium;
            path.medium.g = v.g;
#if PRISM_FEATURE_PHASE_LOBES
            path.medium.weight1 = 0.0f;
#endif
            matchedBoundaryLights(position, forward);
            mediumLights(position, forward, direction);
            path.medium = medium;
        }
#endif
#if PRISM_FEATURE_MEDIUM_GUIDING
        path.guideProbability = (float3)0.0f;
#endif
    }
#endif

    // Traces the path's next segment. Returns the surface the path goes on
    // at (surface.valid), or an invalid hit when the path scattered inside a
    // medium (still active) or ended (escaped, absorbed or lost).
    Hit extend()
    {
        PRISM_COST_EXTEND_BEGIN(costExtend);
        float scatterDistance = infinity();
        float3 shares = (float3)1.0f; // of the channels in the choice of the one that samples it
#if PRISM_FEATURE_MEDIA
        const bool inMedium = path.inMedium;
#else
        const bool inMedium = false; // no material has a medium: paths never enter one
#endif
#if PRISM_FEATURE_MEDIUM_GUIDING
        // The light the walk's exit vertex weights (lightMis) lasts until here.
        const float lightMis = path.lightMis;
        path.lightMis = 1.0f;
        const bool probe = path.probe;
#else
        const bool probe = false;
#endif
        if (inMedium) {
            path.ray.ray.direction = normalize(path.ray.ray.direction);
#if PRISM_FEATURE_MEDIUM_SCATTERING
            shares = channelShares(path.weight);
            if (maxComponent(path.medium.sigmaS) > 0.0f && !probe) {
                const float4 u = path.sampler.next4();
                const float sigmaT = component(path.medium.sigmaA + path.medium.sigmaS, pickChannel(shares, u.x));
                if (sigmaT > 0.0f) scatterDistance = -log(1.0f - u.y) / sigmaT;
                path.ray.ray.tfar = min(path.ray.ray.tfar, scatterDistance);
            }
#endif
        }
        PRISM_COST_START(costTrace);
        Hit hit = backend.intersect(path.ray);
        PRISM_COST_TRACE(costTrace);
#if PRISM_FEATURE_MEDIUM_GUIDING
        if (inMedium && probe) {
            // A probe reaches the boundary (a back face) without scattering,
            // weighted by the transmittance and the balance heuristic.
            if (!hit.surface.valid || hit.surface.front_face) {
                path.active = false;
                hit.surface.valid = false;
                PRISM_COST_EXTEND_END(costExtend, inMedium);
                return hit;
            }
            const float3 transmittance = exp(-(path.medium.sigmaA + path.medium.sigmaS) * hit.surface.t);
            const float factor =
                path.probePhase / (path.probePhase * channelMean(transmittance, shares) + path.probeDensity);
#if PRISM_FEATURE_VOLUMES
            const float3 volumes = volumeLightTransmittance(path.ray, hit.surface.t);
            path.weight *= volumes;
            path.throughput *= volumes;
#endif
            path.weight *= transmittance * factor;
            path.throughput *= transmittance * factor;
            PRISM_COST_EXTEND_END(costExtend, inMedium);
            return hit;
        }
#endif
#if PRISM_FEATURE_VOLUMES
        // Volumes on the segment, up to the surface (or the medium's
        // scattering distance): delta tracking. A real collision scatters
        // there; otherwise the path goes on with the tracking's weight, which
        // multiplies in after the lights the segment crosses (those see the
        // volumes through their own estimate, volumeLightTransmittance).
        if (!probe && backend.volumeEmissionCount() > 0u) gatherVolumeEmission(hit, inMedium);
        bool volumeSegment = false;
        float3 volumeWeight = (float3)1.0f;
        if (!probe && backend.volumeCount() > 0u) {
            const float tEnd = hit.surface.valid ? hit.surface.t : path.ray.ray.tfar;
            if (volumesOverlap(backend, path.ray.ray.origin, path.ray.ray.direction, path.ray.ray.tnear, tEnd)) {
                volumeSegment = true;
                const VolumeFlight flight = volumeFlight(backend, path.ray.ray.origin, path.ray.ray.direction,
                                                         path.ray.ray.tnear, tEnd, volumeSeed(), path.weight);
                if (flight.capped) {
                    backend.volumeStepCap();
                    path.active = false;
                    hit.surface.valid = false;
                    PRISM_COST_EXTEND_END(costExtend, inMedium);
                    return hit;
                }
                volumeWeight = flight.weight;
                if (flight.collided) {
                    if (inMedium) {
                        // The medium's free flight had no collision before t
                        // (its sampled distance bounds the segment).
                        const float3 transmittance = exp(-mediumExtinction(path.medium) * flight.t);
#if PRISM_FEATURE_MEDIUM_SCATTERING
                        if (maxComponent(path.medium.sigmaS) > 0.0f) {
                            const float pdf = channelMean(transmittance, shares);
                            if (!(pdf > 0.0f)) {
                                path.active = false;
                                hit.surface.valid = false;
                                PRISM_COST_EXTEND_END(costExtend, inMedium);
                                return hit;
                            }
                            path.weight *= transmittance / pdf;
                            path.throughput *= transmittance / pdf;
                        } else
#endif
                        {
                            path.weight *= transmittance;
                            path.throughput *= transmittance;
                        }
                    } else if (backend.analyticLightCount() > 0u) {
                        crossVolumes = true;
                        const float3 crossed =
                            crossedLights(path.ray, tEnd, !hit.surface.valid, PRISM_CAMERA_SEGMENT, mis && path.previousNee,
                                          path.previousPdf, path.previousNeeProbability, path.receiver,
                                          path.previousPosition, spatial, backend.analyticLightCount(), hit, false);
                        crossVolumes = false;
#if PRISM_FEATURE_MEDIUM_GUIDING
                        PRISM_GATHER(path.weight * crossed *
                                         (lightMis * contributionWeight(settings.contributions, path.depth)),
                                     path.backdropWeight * crossed);
#else
                        PRISM_GATHER(path.weight * crossed * contributionWeight(settings.contributions, path.depth),
                                     path.backdropWeight * crossed);
#endif
                    }
                    path.weight *= volumeWeight;
                    path.throughput *= volumeWeight;
                    scatterInVolume(flight.t, flight.volume, flight.value);
                    hit.surface.valid = false;
                    PRISM_COST_EXTEND_END(costExtend, inMedium);
                    return hit;
                }
                if (inMedium) {
                    path.weight *= volumeWeight;
                    path.throughput *= volumeWeight;
                }
            }
        }
#endif
        if (inMedium) {
            const float3 sigmaT = mediumExtinction(path.medium);
            if (!hit.surface.valid && !isfinite(scatterDistance)) { // open surface: lost inside
                path.active = false;
                PRISM_COST_EXTEND_END(costExtend, inMedium);
                return hit;
            }
            // Also without scattering media (no scattering distance): GPU
            // compilers need not keep infinities, so the test above can miss
            // a path lost inside, and this call then decides it. Compiled
            // out, it left a few such paths to be decided otherwise.
            if (!hit.surface.valid) {
                scatterInMedium(scatterDistance, sigmaT, shares);
                PRISM_COST_EXTEND_END(costExtend, inMedium);
                return hit;
            }
            // Reached the boundary (or another surface) without scattering.
            const float3 transmittance = exp(-sigmaT * hit.surface.t);
#if PRISM_FEATURE_MEDIUM_SCATTERING
            if (maxComponent(path.medium.sigmaS) > 0.0f) {
                const float pdf = channelMean(transmittance, shares);
                if (!(pdf > 0.0f)) {
                    path.active = false;
                    hit.surface.valid = false;
                    PRISM_COST_EXTEND_END(costExtend, inMedium);
                    return hit;
                }
                path.weight *= transmittance / pdf;
                path.throughput *= transmittance / pdf;
#if PRISM_FEATURE_MEDIUM_GUIDING
                // Reached the boundary from an event with probes: the walk's
                // share of the light crossed after the exit vertex.
                if (maxComponent(path.guideProbability) > 0.0f && !hit.surface.front_face) {
                    const float density = probesDensity(path.ray.ray.direction);
                    const float own = path.guidePhase * pdf;
                    path.lightMis = own > 0.0f ? own / (own + density) : 0.0f;
                }
                path.guideProbability = (float3)0.0f;
#endif
            } else
#endif
            {
                path.weight *= transmittance;
                path.throughput *= transmittance;
            }
        }
        const bool weighted = mis && path.previousNee;
#if PRISM_FEATURE_MNEE
        mneeHitWeight = 1.0f;
        const bool hitQuery = mneeOn && path.mneeCount >= 1 && hit.surface.valid;
#else
        const bool hitQuery = false;
#endif
        const uint crossable = inMedium ? 0u : backend.analyticLightCount();
        float3 crossed = (float3)0.0f;
        if (crossable > 0u || hitQuery) {
#if PRISM_FEATURE_VOLUMES
            crossVolumes = volumeSegment || probe; // a probe has no free flight
#endif
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
            crossedVisible = false;
#endif
            crossed = crossedLights(path.ray, hit.surface.valid ? hit.surface.t : path.ray.ray.tfar,
                                                 !hit.surface.valid, PRISM_CAMERA_SEGMENT, weighted, path.previousPdf,
                                                 path.previousNeeProbability, path.receiver, path.previousPosition,
                                                 spatial, crossable, hit, hitQuery);
#if PRISM_FEATURE_VOLUMES
            crossVolumes = false;
#endif
        }
        if (crossable > 0u) {
#if PRISM_FEATURE_MEDIUM_GUIDING
            PRISM_GATHER(path.weight * crossed * (lightMis * contributionWeight(settings.contributions, path.depth)),
                         path.backdropWeight * crossed);
#else
            PRISM_GATHER(path.weight * crossed * contributionWeight(settings.contributions, path.depth),
                         path.backdropWeight * crossed);
#endif
            // A camera ray that sees a light visible to the camera covers its pixel.
            if (PRISM_CAMERA_SEGMENT && maxComponent(crossed) > 0.0f) path.outcome = kPrimaryAccepted;
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
            path.covered = path.covered || crossedVisible;
#endif
        }
#if PRISM_FEATURE_VOLUMES
        if (volumeSegment && !inMedium) {
            path.weight *= volumeWeight;
            path.throughput *= volumeWeight;
        }
#endif
#if PRISM_FEATURE_MEDIUM_GUIDING
        if (!hit.surface.valid && probe) { // the environment is the walk's
            path.active = false;
            PRISM_COST_EXTEND_END(costExtend, inMedium);
            return hit;
        }
#endif
        if (!hit.surface.valid) {
            PRISM_COST_START(costEnvironment);
            if (path.tracking && path.outcome != kPrimaryAccepted) path.outcome = kPrimaryEscaped;
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
            if (path.clear) {
                // The background: no light, but what gets through to it. Only
                // this ray counts it (LightConnection::background).
                if (!path.covered) path.background = path.weight;
                path.active = false;
                PRISM_COST_EXTEND_END(costExtend, inMedium);
                return hit;
            }
#endif
            const float3 direction = normalize(path.ray.ray.direction);
            // Weighed against next-event estimation: the dome unfiltered, as
            // the light sample sees it (domeFootprint).
            const float angular = weighted ? domeFootprint() : angularRadius(path.ray.footprint);
            float3 li;
#if PRISM_FEATURE_VOLUMES
            if (lobes && !PRISM_CAMERA_SEGMENT) {
#else
            if (lobes && path.depth > 0) {
#endif
                const EnvironmentLobes l = backend.environmentLobes(direction, angular);
                li = l.specular + (l.diffuse - l.specular) * path.previousDiffuse;
            } else {
                li = backend.environmentRadiance(direction, angular);
            }
            float misWeight = 1.0f;
            if (weighted) {
#if PRISM_FEATURE_SAMPLING_OPTIONS
                const float selection =
                    path.previousAllLights || path.previousSeparate ? 1.0f : domeSelectionProbability();
                const float domePdf = path.previousFold
                                          ? foldedDomePdf(direction, path.previousNg, path.previousNs)
                                          : backend.environmentPdf(direction);
                misWeight = powerHeuristic(path.previousPdf, path.previousNeeProbability * selection * domePdf);
#else
                const float selection = path.previousAllLights ? 1.0f : domeSelectionProbability();
                misWeight = powerHeuristic(path.previousPdf, path.previousNeeProbability * selection *
                                                                 backend.environmentPdf(direction));
#endif
            }
            PRISM_GATHER(path.weight * li * (misWeight * contributionWeight(settings.contributions, path.depth)),
                         path.backdropWeight * li);
            PRISM_COST_ADD(kCostEnvironment, costEnvironment);
            path.active = false;
        }
        PRISM_COST_EXTEND_END(costExtend, inMedium);
        return hit;
    }

    // The angular footprint of the dome lookups of next-event estimation and
    // of the BSDF samples weighed against it: none. The dome's sampling
    // density follows its unfiltered (bilinear) lookup exactly, so a light
    // sample's radiance over its density is the same wherever it lands; a
    // lookup filtered over the pixel's footprint blurs a small sun by a
    // fraction of a texel, and that difference alone left the direct light of
    // a dome-lit scene noisier per sample.
    // Both strategies see the same dome, as multiple importance sampling
    // needs. Camera rays and the rays after a delta scattering, which no
    // light sample covers, keep the pixel's footprint.
    float domeFootprint() { return 0.0f; }

    // Sets up next-event estimation at a surface: whether it happens, and
    // the light chosen by the selection number or, over every light
    // (allLightEntries), the sampler group of the light samples. Needs
    // nothing from the material but whether it supports NEE (canNee).
    SurfaceVertex beginVertex(PRISM_IN(Hit) hit, bool canNee)
    {
        PRISM_PROFILE(LightChoice);
        SurfaceVertex vertex;
        vertex.receiver = backend.lightLinkMask(hit);
        vertex.samplerDimension = path.sampler.dimension;
        vertex.canNee = canNee;
        vertex.allLights = allLightEntries > 0u && path.sharpChain && path.depth < kAllLightsDepth;
        uint entries = allLightEntries;
#if PRISM_FEATURE_MEDIUM_GUIDING
        // Where a walk leaves a scattering medium: every light (exitLightsEntries).
        if (!vertex.allLights && exitLightEntries > 0u && path.inMedium && !hit.surface.front_face &&
            maxComponent(path.medium.sigmaS) > 0.0f) {
            vertex.allLights = true;
            entries = exitLightEntries;
        }
#endif
        vertex.lights = 1u;
        vertex.lightGroup = 0u;
#if PRISM_FEATURE_SAMPLING_OPTIONS
        vertex.separate = false;
        vertex.fold = false;
#endif
        vertex.pick.index = 0u;
        vertex.pick.pmf = 1.0f;
        // Light sampling is a strategy with density neeProbability * light pdf.
        vertex.neeProbability = 1.0f;
        if (vertex.canNee && settings.neeProbabilityMin > 0.0f && path.depth >= settings.neeFromDepth)
            vertex.neeProbability = clamp(maxComponent(path.weight), settings.neeProbabilityMin, 1.0f);
        vertex.doNee =
            vertex.canNee && (vertex.neeProbability >= 1.0f || path.sampler.next1() < vertex.neeProbability);
        if (!vertex.doNee) return vertex;
        if (vertex.allLights) {
            vertex.lights = entries;
            vertex.lightGroup = path.sampler.dimension;
            path.sampler.dimension += 1u;
            return vertex;
        }
        // Without other lights the dome is the only entry (no selection number).
        if (backend.lightCount() > 0u) {
            const float4 u = path.sampler.next4();
#if PRISM_FEATURE_SAMPLING_OPTIONS
            vertex.separate = nonDomeProbability > 0.0f;
            if (vertex.separate) vertex.pick = pickFrom(u.x, separateDomeTable(), backend.lightCount());
            else vertex.pick = pickLight(u.x);
#else
            vertex.pick = pickLight(u.x);
#endif
            if (spatial && vertex.pick.index < backend.analyticLightCount()) {
                const AnalyticLightSums sums = analyticSums(hit.surface.p, vertex.receiver);
                if (sums.importance > 0.0f)
                    vertex.pick.index = pickAnalytic(hit.surface.p, vertex.receiver, sums, u.y);
                vertex.pick.pmf = analyticPmf(backend.light(vertex.pick.index), hit.surface.p, vertex.receiver, sums);
#if PRISM_FEATURE_SAMPLING_OPTIONS
                if (vertex.separate) vertex.pick.pmf /= nonDomeProbability;
            }
            if (vertex.separate) {
                vertex.lights = 2u;
                vertex.lightGroup = path.sampler.dimension;
                path.sampler.dimension += 1u;
#endif
            }
        }
        return vertex;
    }

    // The light sample of connection k at a vertex (beginVertex): the chosen
    // light, or over every light the analytic light k with selection
    // probability 1, from the vertex's sampler group with scramble k.
    LightConnection vertexLight(PRISM_IN(Hit) hit, SurfaceVertex vertex, uint k)
    {
        PRISM_PROFILE(LightChoice);
        LightConnection connection;
        connection.wi = (float3)0.0f;
        connection.radiance = (float3)0.0f;
        connection.radianceSpecular = (float3)0.0f;
        connection.distance = infinity();
        connection.pdf = 0.0f;
        connection.shadowBit = 0u;
        connection.delta = false;
        connection.valid = false;
#if PRISM_FEATURE_MNEE
        connection.mneeCandidate = false;
        connection.mneeRecord = 0u;
#endif
#if PRISM_FEATURE_CAUSTIC_PASS
        connection.causticLight = false;
#endif
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
        connection.background = false;
#endif
        if (!vertex.doNee) return connection;
#if PRISM_FEATURE_MEDIUM_GUIDING
        if (path.probe) return connection; // next-event estimation is the walk's
#endif
        LightPick pick = vertex.pick;
        float4 u;
        if (vertex.allLights) {
            pick.index = k;
            pick.pmf = 1.0f;
            u = path.sampler.pointAt(vertex.lightGroup, k);
#if PRISM_FEATURE_SAMPLING_OPTIONS
        } else if (vertex.separate) {
            if (k == 0u) {
                pick.index = backend.lightCount(); // the dome
                pick.pmf = 1.0f;
            }
            u = path.sampler.pointAt(vertex.lightGroup, k);
#endif
        } else {
            u = path.sampler.next4();
        }
        const uint lightCount = backend.lightCount();
        LightSample light = invalidLightSample();
        // With light lobes: the light as glossy lobes see it (light.radiance:
        // as diffuse lobes see it).
        float3 specular = (float3)0.0f;
        if (pick.index >= lightCount) {
#if PRISM_FEATURE_SAMPLING_OPTIONS
            EnvironmentLightSample dome = backend.sampleEnvironment(u, domeFootprint());
            if (vertex.fold && dome.pdf > 0.0f) {
                const float3 ng = foldNormal(hit.surface);
                const float3 ns = normalize(hit.surface.n);
                if (belowSurface(dome.wi, ng, ns)) {
                    dome.wi = mirrorAbout(dome.wi, ng);
                    dome.radiance = backend.environmentRadiance(dome.wi, domeFootprint());
                }
                dome.pdf = foldedDomePdf(dome.wi, ng, ns);
            }
#else
            const EnvironmentLightSample dome = backend.sampleEnvironment(u, domeFootprint());
#endif
            light.wi = dome.wi;
            light.radiance = dome.radiance;
            light.pdf = dome.pdf;
            light.distance = infinity();
            light.delta = false;
            light.valid = dome.pdf > 0.0f && isfinite(dome.pdf);
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
            connection.background = path.clear && seesThrough(hit, dome.wi);
#endif
            if (lobes && light.valid) {
                const EnvironmentLobes l = backend.environmentLobes(dome.wi, domeFootprint());
                light.radiance = l.diffuse;
                specular = l.specular;
            }
        } else {
            const LightRecord record = backend.light(pick.index);
            const LightSampleTextured sampled = sampleLight(record, hit.surface.p, float2(u.x, u.y));
            light = sampled.sample;
#if PRISM_FEATURE_MNEE
            // Before shaping, textures and linking: the point alone decides.
            connection.mneeCandidate = light.valid && pick.pmf > 0.0f && mneeVertex(hit, vertex.canNee) &&
                                       mneeEligible(record);
            connection.mneeRecord = pick.index;
#endif
#if PRISM_FEATURE_CAUSTIC_PASS
            connection.causticLight = causticRound && causticLightEligible(record);
#endif
#if PRISM_FEATURE_SAMPLING_OPTIONS
            // An emissive sphere of the geometry: the shadow ray stops short of
            // the sphere's own surface by a hundredth of its radius. A ray that
            // grazes it meets the intersected sphere up to about sqrt(radius x
            // rounding error) before the sampled point; ending only 1e-4 of the
            // distance short, such rays were shadowed by the sphere itself and
            // the surfaces beside small emissive spheres came out too dark.
            if ((record.info.y & kLightGeometric) != 0u) light.distance = max(0.0f, light.distance - 0.01f * record.p0.w);
#endif
            connection.shadowBit = shadowLinkBit(record);
            if (record.info.w != 0u && (vertex.receiver & record.info.w) == 0u) light.valid = false;
            // Varying emission: the material's emission at the sampled point,
            // looked up as a BSDF ray along wi would (with its footprint): MIS
            // needs both strategies to see the same filtered textures.
            if (backend.varyingEmitters() && light.valid && (record.info.y & kLightVaryingEmission) != 0u) {
                light.radiance = backend.emitterRadiance(record, primitiveBarycentrics(record, sampled.texcoord),
                                                         spawnRay(hit.surface, light.wi, false), light.distance);
                light.valid = maxComponent(light.radiance) > 0.0f;
            }
#if PRISM_FEATURE_TEXTURED_LIGHTS
            if (light.valid && (record.info.y & kLightTextured) != 0u)
                light.radiance *= backend.lightTexture(record.info.z, sampled.texcoord);
#endif
#if PRISM_FEATURE_SHAPED_LIGHTS
            // Shaping: no shadow ray where it leaves nothing.
            if (light.valid && (record.info.y & kLightShaped) != 0u) {
                light.radiance *= shapingFactor(record, -light.wi);
                light.valid = maxComponent(light.radiance) > 0.0f;
            }
#endif
            if (lobes) {
                specular = light.radiance * record.lobes.y;
                light.radiance *= record.lobes.x;
            }
        }
        connection.valid = light.valid && pick.pmf > 0.0f;
        connection.wi = light.wi;
        connection.radiance = light.radiance;
        connection.radianceSpecular = specular;
        connection.distance = light.distance;
        connection.delta = light.delta;
        connection.pdf = vertex.neeProbability * pick.pmf * light.pdf;
        return connection;
    }

#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
    // Whether direction wi goes on through the surface: the camera then sees
    // through it, but for diffuse transmission (continuePath). Not through
    // hair and other curves, whose transmission scatters, and not where wi
    // crosses the triangle only: a reflection off smooth normals can.
    bool seesThrough(PRISM_IN(Hit) hit, float3 wi)
    {
        return dot(hit.surface.n_g, hit.surface.d) * dot(hit.surface.n_g, wi) > 0.0f &&
               dot(hit.surface.n, hit.surface.d) * dot(hit.surface.n, wi) > 0.0f && !backend.onCurve(hit);
    }
#endif

    // Emission at the surface and cutout crossings. False: the bounce ends
    // here (the path crossed a cutout or ended).
    bool arrive(PRISM_IN(Hit) hit, SurfaceVertex vertex, BsdfSample bs)
    {
        const bool weighted = mis && path.previousNee;
        float emissionWeight = 1.0f;
        if (weighted && !isZero(bs.emission)) {
            // Emissive triangles are also sampled by NEE: area to solid angle.
#if PRISM_FEATURE_SAMPLING_OPTIONS
            float pdfArea = backend.emitterPdfArea(hit);
            if (path.previousSeparate) pdfArea /= nonDomeProbability;
#else
            const float pdfArea = backend.emitterPdfArea(hit);
#endif
            const float cosLight = abs(dot(hit.surface.n_g, normalize(path.ray.ray.direction)));
            const float distance = length(hit.surface.p - path.previousPosition);
            if (pdfArea > 0.0f && cosLight > 0.0f)
                emissionWeight = powerHeuristic(path.previousPdf, path.previousNeeProbability * pdfArea *
                                                                      distance * distance / cosLight);
#if PRISM_FEATURE_SAMPLING_OPTIONS
#if PRISM_FEATURE_ANALYTIC_LIGHTS
            // An emissive sphere of the light table, reached from outside
            // (next-event estimation samples it from outside only).
            if (!(pdfArea > 0.0f) && hit.surface.front_face) {
                const uint record = backend.emitterSphere(hit);
                if (record != kNoEmitterSphere)
                    emissionWeight = powerHeuristic(path.previousPdf,
                                                    path.previousNeeProbability * emitterSpherePdf(record));
            }
#endif
#endif
        }
#if PRISM_FEATURE_MEDIUM_GUIDING
        // The exit vertex's own emission is the walk's alone; a probe ends at
        // a cutout, and so does the walk's share of the light after it.
        if (path.probe) {
            emissionWeight = 0.0f;
            if (bs.null_event) {
                path.active = false;
                return false;
            }
        }
        if (bs.null_event) path.lightMis = 1.0f;
#endif
#if PRISM_FEATURE_MNEE
        // An emitter behind smooth glass that MNEE also connects (mneeHitWeight).
        if (path.mneeCount >= 1 && !isZero(bs.emission)) emissionWeight *= mneeHitWeight;
        if (bs.null_event) path.mneeCount = -1;
#endif
#if PRISM_FEATURE_CAUSTIC_PASS
        // An emitter the caustic pass traces from (causticEmitterWeight).
        if (causticRound && !bs.null_event && !isZero(bs.emission)) {
#if PRISM_FEATURE_CAUSTIC_AIM
            const float caustic = causticEmitterWeight(hit, -normalize(hit.surface.d));
#else
            const float caustic = causticEmitterWeight(hit);
#endif
            if (caustic >= 0.0f) emissionWeight = caustic;
        }
#endif
        PRISM_GATHER(path.weight * bs.emission *
                         (emissionWeight * contributionWeight(settings.contributions, path.depth)),
                     path.backdropWeight * bs.emission);
        if (bs.null_event && !hit.surface.front_face) leaveThroughCutout(hit);
        if (mis && bs.null_event) {
            path.sampler.dimension = vertex.samplerDimension; // the light sample goes unused
            if (!bs.scattered) path.tracking = false;
            if (path.nullCrossings >= 64) {
                path.active = false;
                return false;
            }
            path.weight *= bs.color;
            path.throughput *= bs.color;
            path.ray = spawnRay(hit.surface, bs.wi, true);
            ++path.nullCrossings;
            return false;
        }
        if (!bs.null_event && path.tracking) {
            path.outcome = kPrimaryAccepted;
            path.tracking = false;
        }
        return true;
    }

    // Whether a reflection inside an interior leaves through the triangle: wi
    // lies between the interpolated and the triangle's surface, where nothing
    // blocks the shadow ray (grey specks at the edges of subsurface shadows).
    bool reflectsOut(PRISM_IN(Hit) hit, float3 wi)
    {
#if PRISM_NESTED_DIELECTRICS
        const bool inside = path.mediumCount > 0u;
#else
        const bool inside = path.inMedium;
#endif
        return inside && !hit.surface.front_face &&
               dot(hit.surface.n, hit.surface.d) * dot(hit.surface.n, wi) < 0.0f &&
               dot(hit.surface.n_g, hit.surface.d) * dot(hit.surface.n_g, wi) > 0.0f;
    }

    // Next-event estimation: the light sample weighted against BSDF
    // sampling, if the shadow ray reaches the light.
    void connectLight(PRISM_IN(Hit) hit, LightConnection light, BsdfEvaluation f)
    {
#if PRISM_FEATURE_MNEE
        // Unless its straight shadow ray reaches the light, MNEE may connect it.
        mneeSeed = light.mneeCandidate;
#endif
        if (!light.valid || reflectsOut(hit, light.wi)) return;
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
        if (light.background) f.value = f.diffuse;
#endif
#if PRISM_FEATURE_CAUSTIC_PASS
        // The caustic pass weighs this path between the path tracer's hit and
        // light tracing (causticNeeExcluded).
        if (light.causticLight && causticNeeExcluded(hit, light.wi)) return;
#endif
        // The shadow ray is traced only for a nonzero contribution.
        if (!(f.valid && f.pdf >= 0.0f && isfinite(f.pdf))) return;
        const float lightPdf = light.pdf;
        const float misWeight = light.delta ? 1.0f : powerHeuristic(lightPdf, f.pdf);
        float3 contribution;
        if (lobes)
            contribution = path.weight *
                (f.diffuse * light.radiance + (f.value - f.diffuse) * light.radianceSpecular) *
                (misWeight / lightPdf);
        else
            contribution = path.weight * f.value * light.radiance * (misWeight / lightPdf);
        if (!(maxComponent(contribution) > 0.0f)) return;
        PathRay shadow = spawnShadowRay(hit.surface, light.wi, light.distance, false);
        const float3 transmittance = visible(shadow, light.shadowBit);
        if (!(maxComponent(transmittance) > 0.0f)) return;
#if PRISM_FEATURE_MNEE
        mneeSeed = false;
#endif
#if PRISM_FEATURE_THIN_WALLS
        // A light straight behind a thin wall the path has reached: the
        // vertex before reaches it through the wall (visible, and its BSDF
        // samples that cross the wall, continuePath), so this vertex's light
        // sample would count those light paths a second time, without weight.
        // A smooth wall's lobe is so narrow that it showed as single samples of
        // about 1e12 where a sample lands on its peak (the vertex before
        // sampling the exact direction of a delta light).
        if (backend.thinTransmissive(hit) && thinWallStraight(hit.surface.d, light.wi)) return;
#endif
#if PRISM_FEATURE_NEUTRAL_BACKDROP
        float3 clean = contribution;
        if (!backdropVertex) {
            clean = path.backdropWeight * light.radiance;
            if (lobes) clean += path.backdropWeight * light.radianceSpecular;
        }
#endif
#if PRISM_LIGHT_AOVS
        PRISM_GATHER_DIRECT(contribution * transmittance * contributionWeight(settings.contributions, path.depth + 1),
                            path.weight * f.diffuse * light.radiance * transmittance * (misWeight / lightPdf) *
                                contributionWeight(settings.contributions, path.depth + 1),
                            clean);
#else
        PRISM_GATHER_DIRECT(contribution * transmittance * contributionWeight(settings.contributions, path.depth + 1),
                            (float3)0.0f, clean);
#endif
    }

    // Absorption, media, Russian roulette and the next segment.
    void continuePath(PRISM_IN(Hit) hit, SurfaceVertex vertex, MaterialResult material)
    {
        BsdfSample bs = material.sample;
        if (!bs.scattered) {
            path.active = false;
            return;
        }
        // It stays inside, mirrored at the triangle: absorbing it darkens coarse glass.
        const bool mirrored = !bs.transmitted && !bs.null_event && reflectsOut(hit, bs.wi);
        if (mirrored) {
            const float3 ng = normalize(hit.surface.n_g);
            bs.wi = bs.wi - ng * (2.0f * dot(ng, bs.wi));
        }
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
        if (path.clear && !bs.null_event) {
            // Diffuse transmission shows light, not the background. Where the
            // BSDF has both kinds in the direction, a draw takes one of them.
            path.clear = bs.transmitted && seesThrough(hit, bs.wi);
            const float3 diffuse = material.sampleDiffuse;
            const float share = (diffuse.x + diffuse.y + diffuse.z) / 3.0f;
            if (path.clear && share > 0.0f) {
                if (share < 1.0f && backend.rng.next() >= share) {
                    bs.color *= ((float3)1.0f - diffuse) / (1.0f - share);
                    material.sampleDiffuse = (float3)0.0f;
                } else {
                    path.clear = false;
                    bs.color *= diffuse / share;
                    material.sampleDiffuse = (float3)1.0f;
                }
            }
        }
#endif
#if PRISM_FEATURE_MNEE
        if (mneeOn) mneeAdvance(hit, vertex, bs);
#endif
#if PRISM_FEATURE_MEDIUM_GUIDING
        // A probe goes on only through the interface, out of the medium.
        if (path.probe && !(bs.transmitted && !bs.null_event && !hit.surface.front_face)) {
            path.active = false;
            return;
        }
        path.probeExited = path.probe;
#endif
#if PRISM_FEATURE_THIN_WALLS
        // Straight through a thin wall, as shadow rays cross it (visible). Like
        // a cutout crossing it is no bounce (no depth, no roulette, at most 64
        // in a row with the cutout crossings) and keeps the medium the path is
        // in (a thin wall has no interior). The light behind is weighted
        // against the light samples of the vertex before, from its position,
        // density and light-link categories. The transmission is a null event:
        // it neither increments the depth nor stops the shadow rays. Counting
        // it as a bounce would change only the paths at the depth limit.
#if PRISM_FEATURE_MEDIUM_GUIDING
        // A boundary probe leaves through its exit vertex (probeExited), whatever the surface.
        const bool keepVertex = mis && !path.probe && bs.transmitted && !bs.null_event &&
                                backend.thinTransmissive(hit) && crossesThinWall(bs, hit.surface.d);
#else
        const bool keepVertex = mis && bs.transmitted && !bs.null_event && backend.thinTransmissive(hit) &&
                                crossesThinWall(bs, hit.surface.d);
#endif
#else
        const bool keepVertex = false;
#endif
        if (keepVertex) {
            path.weight *= bs.color;
            path.throughput *= bs.color;
            if (path.nullCrossings >= 64) {
                path.active = false;
                return;
            }
            path.ray = spawnRay(hit.surface, bs.wi, false);
            ++path.nullCrossings;
#if PRISM_FEATURE_CAUSTIC_SUN
            path.causticLine = causticCrossing(hit.surface, path.causticLine, normalize(hit.surface.d));
#endif
            return;
        }
#if PRISM_FEATURE_CAUSTIC_PASS
        if (causticRound) causticAdvance(hit, bs);
#endif
#if PRISM_FEATURE_MATCHED_BOUNDARY
        // A straight exit from a scattering event that sampled lights
        // (mediumNeeExit) keeps that event's MIS state, as a thin wall keeps
        // the vertex before it; everything else about the bounce stays.
        bool keepMediumVertex = false;
        const float mediumPdf = path.previousPdf;
        const float mediumNeeProbability = path.previousNeeProbability;
        const float3 mediumPosition = path.previousPosition;
#if PRISM_FEATURE_SAMPLING_OPTIONS
        const bool mediumSeparate = path.previousSeparate;
#endif
#endif
        if (bs.transmitted && !bs.null_event) {
#if PRISM_FEATURE_MEDIUM_GUIDING || PRISM_FEATURE_MATCHED_BOUNDARY
            const float outside = outsideIor(hit);
#endif
#if PRISM_FEATURE_MATCHED_BOUNDARY
            keepMediumVertex = mediumNeeExit(hit) && matchedCrossing(bs, material.ior, outside, hit.surface.d);
#endif
            crossInterface(hit, material);
#if PRISM_FEATURE_MATCHED_BOUNDARY
            path.matchedBoundary = hit.surface.front_face && path.inMedium &&
                                   matchedCrossing(bs, material.ior, outside, hit.surface.d);
#endif
#if PRISM_FEATURE_MEDIUM_GUIDING
            // Boundary probes after a sharp interface (kGuideSharpPdf).
            path.guideEta = 0.0f;
            if (hit.surface.front_face && path.inMedium && maxComponent(path.medium.sigmaS) > 0.0f &&
                (bs.delta || bs.pdf >= kGuideSharpPdf) && material.ior > 0.0f && outside > 0.0f)
                path.guideEta = material.ior / outside;
#endif
        }
#if PRISM_LIGHT_AOVS
        if (aovs && path.aovPrimary && !bs.null_event) {
            // The first scattering vertex classifies the rest of the path: its
            // diffuse part, or all of it into a scattering medium (subsurface).
            path.aovPrimary = false;
            path.firstDiffuse = material.sampleDiffuse;
            if (path.inMedium && mediumScatters(path.medium)) path.firstDiffuse = (float3)1.0f;
        }
#endif
        path.throughput *= bs.color;
        float rouletteWeight = 1.0f;
#if PRISM_FEATURE_SAMPLING_OPTIONS
        const float q = rouletteSurvival();
        if (path.depth >= rouletteDepth && q < 1.0f) {
#else
        if (path.depth >= rouletteDepth) {
            const float q = clamp(maxComponent(path.throughput), 0.05f, 0.95f);
#endif
            if (path.sampler.next1() >= q) {
                path.active = false;
                return;
            }
            rouletteWeight = 1.0f / q;
            path.throughput *= rouletteWeight;
#if PRISM_LIGHT_AOVS
            if (aovs && path.albedoOpen) path.albedoWeight *= rouletteWeight;
#endif
        }
        // No light sample stands for a mirrored direction.
        path.previousNee = vertex.canNee && !bs.delta && !bs.null_event && !mirrored && bs.pdf > 0.0f;
        path.previousAllLights = vertex.allLights;
#if PRISM_FEATURE_SAMPLING_OPTIONS
        path.previousSeparate = vertex.separate;
        path.previousFold = vertex.fold;
        if (vertex.fold) {
            path.previousNg = foldNormal(hit.surface);
            path.previousNs = normalize(hit.surface.n);
        }
#endif
        if (!bs.null_event) path.sharpChain = path.sharpChain && (bs.delta || bs.pdf >= kAllLightsSharpPdf);
        path.receiver = vertex.receiver;
        path.previousPdf = bs.pdf;
        path.previousNeeProbability = vertex.neeProbability;
        path.previousPosition = hit.surface.p;
        path.previousDiffuse = material.sampleDiffuse;
#if PRISM_FEATURE_MATCHED_BOUNDARY
        if (keepMediumVertex) {
            path.previousNee = true;
            path.previousAllLights = false;
#if PRISM_FEATURE_SAMPLING_OPTIONS
            path.previousSeparate = mediumSeparate;
            path.previousFold = false;
#endif
            path.previousPdf = mediumPdf;
            path.previousNeeProbability = mediumNeeProbability;
            path.previousPosition = mediumPosition;
            path.previousDiffuse = (float3)1.0f;
        }
        path.mediumNee = false;
#endif
        path.weight *= bs.color * rouletteWeight;
#if PRISM_FEATURE_NEUTRAL_BACKDROP
        if (backdropVertex) {
            path.backdrop = kBackdropFirst;
            path.backdropWeight = path.weight;
        } else if (!bs.null_event) {
            path.backdrop |= kBackdropNot;
        }
#endif
        path.ray = spawnRay(hit.surface, bs.wi, bs.null_event);
#if PRISM_FEATURE_CAUSTIC_SUN
        path.causticLine = hit.surface.p;
#endif
        ++path.depth;
        path.nullCrossings = 0;
    }

#if PRISM_FEATURE_SHADOW_CATCHER
    // -----------------------------------------------------------------------
    // Shadow catchers (InstanceDesc::shadowCatcher). Where the camera sees
    // one, directly or through cutouts, it is invisible but for its shadow s:
    // what lies behind it is multiplied by s, and the coverage is
    // 1 - s (1 - the coverage behind). s is the luminance of the light the
    // surface receives on the camera's side, by its cosine, over that of the
    // light it would receive if only the catchers blocked any, so that a
    // catcher's own shading and shadows cancel out. To every other ray it is
    // an ordinary object.
    // -----------------------------------------------------------------------

    // The draws one light sample is chosen from. A power of two: every group then
    // takes an equally even part of the sequence, and the corrections of the
    // levels cancel (catcherShadow).
    uint catcherDraws()
    {
        uint draws = kCatcherDraws;
        const uint analytic = backend.analyticLightCount();
        if (analytic > kMaxSpatialLights)
            while (draws < kCatcherMostDraws && draws * kCatcherLightsPerDraw < analytic) draws *= 2u;
        return draws;
    }

    // Light sample `number` of an estimate at a catcher: the luminance it brings
    // past every object (x) and past the catchers (y). Each light sample is one
    // of `draws`, chosen by its unshadowed luminance and weighted by their
    // mean, which leaves little but the visibility to chance.
    float2 catcherLight(PRISM_IN(Hit) hit, Sampler sampler, uint number, uint draws)
    {
        float2 light = float2(0.0f, 0.0f);
        const float3 n = normalize(hit.surface.n);
        const float3 side = isZero(hit.surface.n_g) ? n : hit.surface.n_g;
        uint lights = 1u;
        for (uint k = 0u; k < lights; ++k) {
            sampler.index = number;
            float u = sampler.pointAt(kCatcherChoiceGroup, k).x;
            float3 received = (float3)0.0f;
            float3 wi = n;
            float distance = 0.0f;
            uint shadowBit = 0u;
            float chosen = 0.0f; // the chosen draw's luminance
            float sum = 0.0f;
            for (uint draw = 0u; draw < draws; ++draw) {
                path.sampler = sampler;
                path.sampler.index = number * draws + draw;
                path.sampler.dimension = 0u;
                const SurfaceVertex vertex = beginVertex(hit, true);
                lights = vertex.lights;
                const LightConnection sampled = vertexLight(hit, vertex, k);
                if (!sampled.valid || !(sampled.pdf > 0.0f) || !(dot(sampled.wi, side) > 0.0f)) continue;
                const float3 unshadowed = sampled.radiance * (dot(n, normalize(sampled.wi)) / sampled.pdf);
                const float luminance = dot(unshadowed, settings.luminance);
                if (!(luminance > 0.0f) || !isfinite(luminance)) continue;
                sum += luminance;
                const float share = luminance / sum;
                if (u < share) {
                    u /= share;
                    received = unshadowed;
                    wi = sampled.wi;
                    distance = sampled.distance;
                    shadowBit = sampled.shadowBit;
                    chosen = luminance;
                } else {
                    u = (u - share) / (1.0f - share);
                }
            }
            if (!(chosen > 0.0f)) continue;
            received *= sum / (chosen * float(draws));
            const PathRay ray = spawnShadowRay(hit.surface, wi, distance, false);
            // The catchers first; the other objects only where light is left.
            for (uint blockers = kBlockersCatchers; blockers <= kBlockersObjects; ++blockers) {
                backend.blockers = blockers;
                received *= visible(ray, shadowBit);
                const float left = dot(received, settings.luminance);
                if (!(left > 0.0f)) break;
                if (blockers == kBlockersCatchers) light.y += left;
                else light.x += left;
            }
            backend.blockers = kBlockersAll;
        }
        return light;
    }

    // The unshadowed share of the light sums `light` (catcherLight). Exactly 1
    // where nothing blocks: a GPU's quotient of equal numbers may be off by a bit.
    float catcherRatio(float2 light) { return light.x < light.y ? light.x / light.y : 1.0f; }

    // An estimate of s: the ratio of two integrals, so the ratio of a few
    // samples' sums is off on average. The mean of the ratios over groups of
    // kCatcherGroup samples is corrected by a random level's difference
    // between the ratio over a larger group and the mean of its halves', over
    // the level's probability: the corrections of all levels add up to the
    // ratio over the largest group. Single estimates may leave [0, 1].
    float catcherShadow(PRISM_IN(Hit) hit)
    {
        const Sampler sampler = path.sampler;
        const float u = path.sampler.pointAt(sampler.dimension, kCatcherSalt).x;
        // A GPU cannot divide a path: with many draws a sample, fewer doublings.
        const uint draws = catcherDraws();
        uint levels = kCatcherLevels;
        while (((2u * kCatcherGroup) << levels) * draws > kCatcherPathDraws) --levels;
        uint level = 0u;
        float reached = 1.0f; // the probability of this level or a higher one
        while (level < levels && u < reached * kCatcherContinue) {
            reached *= kCatcherContinue;
            ++level;
        }
        const float probability = level < levels ? reached * (1.0f - kCatcherContinue) : reached;
        const uint halved = kCatcherGroup << level;
        // The light samples of an estimate are a block of the pixel's one
        // sequence, so they spread evenly over the lights. The levels share the
        // sequence: a level's correction only cancels the error of the level
        // below in this pixel if both average over the same groups.
        Sampler points = sampler;
        points.seed = hashUint(hashCombine(sampler.seed, kCatcherSalt));
        const uint start = sampler.index * 2u * halved;
        float mean = 0.0f;
        float2 group = float2(0.0f, 0.0f);
        float2 first = float2(0.0f, 0.0f);
        float2 second = float2(0.0f, 0.0f);
        for (uint i = 0u; i < 2u * halved; ++i) {
            const float2 light = catcherLight(hit, points, start + i, draws);
            group = group + light;
            if (i < halved) first = first + light;
            else second = second + light;
            if ((i + 1u) % kCatcherGroup == 0u) {
                mean += catcherRatio(group);
                group = float2(0.0f, 0.0f);
            }
        }
        path.sampler = sampler;
        mean *= float(kCatcherGroup) / float(2u * halved);
        const float larger = catcherRatio(first + second) - 0.5f * (catcherRatio(first) + catcherRatio(second));
        return mean + larger / probability;
    }

    // The camera path meets a catcher: it goes on through it, as through a
    // cutout. The first one it crosses gives the shadow; to the camera it
    // stands for a surface that hides those behind it. With a transparent
    // background also behind glass, whose light samples the catcher blocks:
    // the path alone finds the light behind it.
    void crossCatcher(PRISM_IN(Hit) hit, SurfaceVertex vertex)
    {
        path.sampler.dimension = vertex.samplerDimension;
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
        path.previousNee = false;
#if PRISM_FEATURE_MNEE
        path.mneeCount = -1;
#endif
#endif
        if (!path.caught) {
            path.caught = true;
            path.shadow = catcherShadow(hit);
            path.shadowFront = path.radiance;
            path.radiance = (float3)0.0f;
#if PRISM_LIGHT_AOVS
            path.aov.emission = (float3)0.0f;
#endif
#if PRISM_FEATURE_VOLUMES
            path.shadowFrontGlow = path.volumeGlow;
            path.volumeGlow = (float3)0.0f;
#endif
        }
        if (path.nullCrossings >= 64) {
            path.active = false;
            return;
        }
        path.ray = spawnRay(hit.surface, hit.surface.d, true);
        ++path.nullCrossings;
    }

    // Scales the light found behind the first catcher by its shadow.
    void applyShadow()
    {
        if (!path.caught) return;
        path.radiance = path.shadowFront + path.radiance * path.shadow;
#if PRISM_LIGHT_AOVS
        path.aov.diffuse *= path.shadow;
        path.aov.specular *= path.shadow;
        path.aov.emission = path.shadowFront + path.aov.emission * path.shadow;
#endif
#if PRISM_FEATURE_VOLUMES
        path.volumeGlow = path.shadowFrontGlow + path.volumeGlow * path.shadow;
#endif
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
        path.background *= path.shadow;
#endif
    }

#endif
    // One bounce at a surface. The material runs once (backend.shade): it
    // samples the BSDF and evaluates it towards the light sample. With
    // next-event estimation over every light it runs again for each further
    // light, evaluating only (one call site in a loop: GPU compilers inline
    // the material's code once).
#if PRISM_FEATURE_DISPERSION
    // Dispersion (dispersion.h): at its first dispersive vertex the path draws
    // a wavelength from the mixture of the channel bands (a channel
    // uniformly, then the wavelength from its band) and from then on weighs
    // each channel by that band's share of the mixture at the wavelength (the
    // light gathered before keeps its three channels). Every dispersive
    // vertex is shaded with that wavelength; before prepare, which may already
    // evaluate the material.
    // Every evaluation of a dispersive material's IOR happens in this vertex's
    // prepare and shade (the BSDF sample, every light's evaluation, the
    // medium and interior IOR, the light AOVs). Its other evaluations do not
    // read the wavelength and keep the default: cutout opacity (shadow rays
    // through cutouts; glass itself blocks them), the emission of light
    // samples, and outputs evaluated outside a path (material outputs, the
    // shaderball preview renders through this same path).
    void beginDispersion(PRISM_IN(Hit) hit)
    {
        if (!backend.dispersive(hit)) return;
        if (!(path.dispersionWavelength > 0.0f)) {
            const float3 w = drawDispersion();
            path.weight *= w;
            path.throughput *= w;
        }
        backend.setDispersionWavelength(path.dispersionWavelength);
    }

    // Draws the path's wavelength (path.dispersionWavelength) and returns the
    // channel weights the path carries from there on.
    float3 drawDispersion()
    {
        const float4 u = path.sampler.pointAt(0u, kDispersionSalt);
        const uint channel = dispersionChannel(u.x);
        path.dispersionWavelength = dispersionWavelength(channel, u.y);
        return dispersionWeights(channel, path.dispersionWavelength);
    }
#endif

    void scatterAtSurface(PRISM_IN(Hit) hit)
    {
        PRISM_COST_SURFACE_BEGIN();
#if PRISM_FEATURE_NEUTRAL_BACKDROP
        backdropVertex = (path.backdrop & kBackdropNot) == 0u && backend.neutralBackdrop(hit);
        // Crossing a cutout or a thin wall after the backdrop leaves it too.
        if (!backdropVertex && path.backdrop == kBackdropFirst) path.backdrop |= kBackdropNot;
#endif
#if PRISM_FEATURE_DISPERSION
        beginDispersion(hit);
#endif
        const Shading shading = backend.prepare(hit);
        MaterialQuery query;
        query.xi = bsdfPoint(path.sampler.next4());
        // At the depth boundary the competing continuation is truncated too.
        bool canNee = mis && path.depth + 1 < maxDepth && backend.supportsNee(shading);
#if PRISM_FEATURE_MATCHED_BOUNDARY
        // Not where a walk's light samples already reach (mediumNeeExit).
        canNee = canNee && !mediumNeeExit(hit);
#endif
#if PRISM_FEATURE_MNEE
        canNee = canNee && !mneeGlassVertex(hit);
#endif

        PRISM_COST_START(costVertex);
#if PRISM_FEATURE_SAMPLING_OPTIONS
        SurfaceVertex vertex = beginVertex(hit, canNee);
        vertex.fold = settings.domeFolding && vertex.doNee && backend.reflectionOnly(shading);
#else
        const SurfaceVertex vertex = beginVertex(hit, canNee);
#endif
        PRISM_COST_ADD(kCostLight, costVertex);
        query.evaluateOnly = false;
        query.lobes = lobes;
        query.outsideIor = outsideIor(hit);
#if PRISM_LIGHT_AOVS
        // The first vertex's lobes split diffuse from specular.
        if (aovs && path.aovPrimary) query.lobes = true;
#endif
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
        // They also tell diffuse transmission from a view through the surface.
        if (path.clear) query.lobes = true;
#endif
        backend.pathWeight(path.throughput); // texture streaming feedback (GPU)
        // Initialized although the first call always sets it: undefined, Metal
        // (DXIL via the shader converter) kept the last, evaluate-only call's
        // result whenever a second light was evaluated, ending the path.
#ifdef PRISM_FUSED_LIGHTS
        MaterialResult material = {noBsdfSample(), invalidBsdfEvaluation(), invalidBsdfEvaluation(), noMedium(),
                                   false, 1.0f, (float3)0.0f};
        // Each call evaluates two light samples. The second one's numbers are
        // points of the vertex's sampler group (vertexLight), so drawing it
        // before the call changes no other number.
#if PRISM_FEATURE_MNEE
        // A light sample MNEE connects (mneeConnect) takes one more call that
        // evaluates the BSDF towards its path, before the next light sample:
        // a turn of the loop with mneeTurn (both samples' paths at once).
        bool mneeTurn = false;
        mneePending = false;
        mneePending2 = false;
        for (uint k = 0u;;) {
#else
        for (uint k = 0u;; k += 2u) {
#endif
            PRISM_COST_START(costSecond);
            LightConnection second;
            second.valid = false;
            second.delta = false;
            second.wi = (float3)0.0f;
            second.radiance = (float3)0.0f;
            second.radianceSpecular = (float3)0.0f;
            second.distance = infinity();
            second.pdf = 0.0f;
            second.shadowBit = 0u;
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
            second.background = false;
#endif
#if PRISM_FEATURE_MNEE
            second.mneeCandidate = false;
            second.mneeRecord = 0u;
#if PRISM_FEATURE_CAUSTIC_PASS
            second.causticLight = false;
#endif
            if (mneeTurn) {
                if (mneePending2) {
                    mneeSwapSlots();
                    second = mneeConnection();
                    mneeSwapSlots();
                }
            } else if (k + 1u < vertex.lights) {
                second = vertexLight(hit, vertex, k + 1u);
            }
#else
            if (k + 1u < vertex.lights) second = vertexLight(hit, vertex, k + 1u);
#endif
            PRISM_COST_ADD(kCostLight, costSecond);
            query.secondWi = second.wi;
            query.evaluateSecond = second.valid;
            query.secondPdf = second.valid && !second.delta;
#else
        MaterialResult material = {noBsdfSample(), invalidBsdfEvaluation(), noMedium(), false, 1.0f, (float3)0.0f};
#if PRISM_FEATURE_MNEE
        // A light sample MNEE connects (mneeConnect) takes one more call that
        // evaluates the BSDF towards its path, before the next light sample:
        // a turn of the loop with mneeTurn.
        bool mneeTurn = false;
        mneePending = false;
        for (uint k = 0u;;) {
#else
        for (uint k = 0u;; ++k) {
#endif
#endif
            PRISM_COST_START(costLight);
#if PRISM_FEATURE_MNEE
            LightConnection light;
            if (mneeTurn) light = mneeConnection();
            else light = vertexLight(hit, vertex, k);
#else
            const LightConnection light = vertexLight(hit, vertex, k);
#endif
            PRISM_COST_ADD(kCostLight, costLight);
            query.lightWi = light.wi;
            query.evaluateLight = light.valid;
            query.lightPdf = light.valid && !light.delta;
#ifdef PRISM_FUSED_LIGHTS
            const bool call = k == 0u || light.valid || second.valid;
            if (call) {
#else
            if (k == 0u || light.valid) {
#endif
                PRISM_COST_COUNT(kCountMaterialCalls);
                const MaterialResult result = backend.shade(shading, query);
#if PRISM_FEATURE_MNEE
                if (k == 0u && !mneeTurn) {
#else
                if (k == 0u) {
#endif
                    material = result;
                    PRISM_COST_SURFACE_SHADED(material.sample.null_event);
#if PRISM_FEATURE_SHADOW_CATCHER
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
                    const bool seen = path.tracking || path.clear;
#else
                    const bool seen = path.tracking;
#endif
                    if (seen && !material.sample.null_event && backend.shadowCatcher(hit)) {
                        crossCatcher(hit, vertex);
                        return;
                    }
#endif
#if PRISM_LIGHT_AOVS
#if PRISM_FEATURE_MEDIUM_GUIDING
                    if (aovs && path.albedoOpen && !path.probe) resolveAlbedo(material.sample, hit.surface.n);
#else
                    if (aovs && path.albedoOpen) resolveAlbedo(material.sample, hit.surface.n);
#endif
#endif
                    if (!arrive(hit, vertex, material.sample)) return;
                }
#if PRISM_FEATURE_MNEE
                if (mneeTurn) {
                    mneeGather(result.light);
#ifdef PRISM_FUSED_LIGHTS
                    if (mneePending2) {
                        mneeSwapSlots();
                        mneeGather(result.second);
                        mneeSwapSlots();
                    }
#endif
                } else {
                    connectLight(hit, light, result.light);
                    if (mneeSeed) mneeConnect(hit, light);
#ifdef PRISM_FUSED_LIGHTS
                    connectLight(hit, second, result.second);
                    if (mneeSeed) {
                        // Into the first slot if it is free, else the second.
                        if (mneePending) mneeSwapSlots();
                        mneeConnect(hit, second);
                        if (mneePending2) mneeSwapSlots();
                    }
#endif
                }
#else
                connectLight(hit, light, result.light);
#ifdef PRISM_FUSED_LIGHTS
                connectLight(hit, second, result.second);
#endif
#endif
            }
#if PRISM_FEATURE_MNEE
            query.evaluateOnly = true;
            if (mneePending && !mneeTurn) {
                mneeTurn = true;
                continue;
            }
            mneeTurn = false;
            mneePending = false;
#ifdef PRISM_FUSED_LIGHTS
            mneePending2 = false;
            if (k + 2u >= vertex.lights) break;
            k += 2u;
#else
            if (k + 1u >= vertex.lights) break;
            ++k;
#endif
#else
#ifdef PRISM_FUSED_LIGHTS
            if (k + 2u >= vertex.lights) break;
#else
            if (k + 1u >= vertex.lights) break;
#endif
            query.evaluateOnly = true;
#endif
        }
        continuePath(hit, vertex, material);
    }

    TraceResult trace(PathRay ray, SampleSettings sampleSettings)
    {
        beginPath(ray, sampleSettings);
        // Leave the loop as soon as a step ends the path. Testing path.active
        // only at the top of the loop sends every escaped path back through
        // it, which made the GPU kernels much slower on rays that
        // leave the scene (and slower overall).
        for (;;) {
#if PRISM_FEATURE_MEDIUM_GUIDING
            // A probe that ends (or reaches the depth limit) hands over to the
            // next one or to its walk.
            if (path.probe && (!path.active || path.depth >= maxDepth)) {
                endProbe();
                continue;
            }
#endif
            PRISM_COST_PATH_END_IF(path.depth >= maxDepth);
            if (path.depth >= maxDepth) break;
            const Hit hit = extend();
#if PRISM_FEATURE_MEDIUM_GUIDING
            // A probe ends with the segment after its exit vertex.
            if (path.probe && (!path.active || path.probeExited)) {
                endProbe();
                continue;
            }
#endif
            PRISM_COST_PATH_END_IF(!path.active);
            if (!path.active) break;
            if (!hit.surface.valid) continue; // scattered inside a medium
            if (crossFalseInterface(hit)) {
                PRISM_COST_PATH_END_IF(!path.active);
                if (!path.active) break;
                continue;
            }
            scatterAtSurface(hit);
#if PRISM_FEATURE_MEDIUM_GUIDING
            if (path.probe && !path.active) continue;
#endif
            PRISM_COST_PATH_END_IF(!path.active);
            if (!path.active) break;
        }
#if PRISM_FEATURE_DISPERSION
        // Materials shaded outside a path (none dispersive reads it, but a
        // thread's next work may be no path at all) see no wavelength.
        if (path.dispersionWavelength > 0.0f) backend.setDispersionWavelength(0.0f);
#endif
#if PRISM_FEATURE_SHADOW_CATCHER
        applyShadow();
#endif
        TraceResult result = {path.radiance, path.outcome};
        return result;
    }

    // GenerateCameraRays: jittered sample ray with exact pixel differentials.
    // The position comes from the pixel filter (kPixelFilter*).
    // With `pixelCenters` the ray goes through the pixel centre; the sampler
    // dimensions are drawn all the same (the lens and everything after stay
    // as they are), and only the lens keeps jittering.
    PathRay cameraSample(CameraParams camera, uint x, uint y, uint width, uint height, bool pixelCenters,
                         uint pixelFilter)
    {
        const float4 u = path.sampler.next4();
        const float sx = pixelCenters ? float(x) + 0.5f : pixelSamplePosition(pixelFilter, x, u.x);
        const float sy = pixelCenters ? float(y) + 0.5f : pixelSamplePosition(pixelFilter, y, u.y);
        float2 lens = 0.0f;
        const bool useLens = hasLens(camera);
        if (useLens) {
            // random_in_unit_disk
            const float a = u.z * (2.0f * kPi);
            const float r = sqrt(u.w);
            lens = float2(sin(a) * r, cos(a) * r);
        }
        PathRay result;
        result.ray = cameraRay(camera, sx, sy, width, height, useLens, lens);
        const Ray rx = cameraRay(camera, sx + 1.0f, sy, width, height, useLens, lens);
        const Ray ry = cameraRay(camera, sx, sy + 1.0f, width, height, useLens, lens);
        result.footprint = emptyFootprint();
        result.footprint.dOdx = rx.origin - result.ray.origin;
        result.footprint.dOdy = ry.origin - result.ray.origin;
        result.footprint.dDdx = rx.direction - result.ray.direction;
        result.footprint.dDdy = ry.direction - result.ray.direction;
        result.footprint.spread = max(length(result.footprint.dDdx), length(result.footprint.dDdy));
        result.footprint.width = max(length(result.footprint.dOdx), length(result.footprint.dOdy));
        result.footprint.exact = true;
        return result;
    }

    // One sample of one pixel, post-processed as in every render loop.
    SampleResult renderSample(CameraParams camera, uint x, uint y, uint width, uint height,
                              SampleSettings sampleSettings)
    {
#if PRISM_FEATURE_SAMPLING_OPTIONS
        path.sampler.sobolGroups = sampleSettings.sobolGroups;
#endif
#if PRISM_FEATURE_CAUSTIC_PASS
        if (sampleSettings.causticPaths > 0u) causticView = causticViewOf(camera, width, height);
#endif
        const TraceResult traced = trace(cameraSample(camera, x, y, width, height, sampleSettings.pixelCenters,
                                                      sampleSettings.pixelFilter),
                                         sampleSettings);
        SampleResult result;
        result.coverage = sampleSettings.transparentEscapes && traced.outcome == kPrimaryEscaped ? 0.0f : 1.0f;
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
        // The path gathered no light of the background: its colour stands.
        if (sampleSettings.transparentBackground) result.coverage = 1.0f;
#endif
        float3 color = result.coverage == 0.0f ? (float3)0.0f : traced.radiance;
        if (sampleSettings.sampleClamp > 0.0f) {
            const float peak = maxComponent(color);
            if (peak > sampleSettings.sampleClamp) color *= sampleSettings.sampleClamp / peak;
        }
        result.color = color * sampleSettings.exposureScale;
#if PRISM_LIGHT_AOVS
        result.aovs.albedo = (float3)0.0f;
        result.aovs.diffuse = (float3)0.0f;
        result.aovs.specular = (float3)0.0f;
        result.aovs.emission = (float3)0.0f;
        result.aovs.normal = (float3)0.0f;
        if (aovs && result.coverage != 0.0f) {
            // The colour's scale: sample clamp and exposure (the contributions
            // were clamped as they were gathered).
            float scale = sampleSettings.exposureScale;
            if (sampleSettings.sampleClamp > 0.0f) {
                const float peak = maxComponent(traced.radiance);
                if (peak > sampleSettings.sampleClamp) scale *= sampleSettings.sampleClamp / peak;
            }
            result.aovs.albedo = path.aov.albedo;
            result.aovs.normal = path.aov.normal;
            result.aovs.diffuse = path.aov.diffuse * scale;
            result.aovs.specular = path.aov.specular * scale;
            result.aovs.emission = path.aov.emission * scale;
        }
#endif
#if PRISM_FEATURE_VOLUMES
        if (result.coverage == 0.0f) {
            // A camera ray that leaves the scene still shows the emission of the volumes it crossed.
            float scale = sampleSettings.exposureScale;
            const float peak = maxComponent(path.volumeGlow);
            if (sampleSettings.sampleClamp > 0.0f && peak > sampleSettings.sampleClamp)
                scale *= sampleSettings.sampleClamp / peak;
            result.color = path.volumeGlow * scale;
#if PRISM_LIGHT_AOVS
            if (aovs) result.aovs.emission = result.color;
#endif
        }
#endif
#if PRISM_FEATURE_SHADOW_CATCHER
        // Without a background behind it, the catcher's shadow is all there is.
        if (result.coverage == 0.0f) result.coverage = 1.0f - path.shadow;
#endif
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
        const float3 through = path.background;
        if (sampleSettings.transparentBackground)
            result.coverage = 1.0f - (through.x == through.y && through.y == through.z
                                          ? through.x : dot(through, sampleSettings.luminance));
        result.through = through;
#endif
        return result;
    }
#if PRISM_FEATURE_CAUSTIC_PASS
    // -----------------------------------------------------------------------
    // The caustic pass's light paths (caustic.h). A light path starts on a
    // light the pass traces from (the light table's caustic alias table),
    // follows smooth events, and at every surface it reaches after one or
    // more is connected to the camera: the surface z as a camera ray sees it
    // (causticSees) is shaded towards the light path, weighed against the
    // path tracer's hit on the light, and splatted into the pixel there
    // (backend.causticSplat). Cutout and thin-wall crossings are no vertices,
    // as for the path tracer. No Russian roulette: the smooth chains are as
    // short as the depth limit.
    // -----------------------------------------------------------------------

    // The camera's view of a light path's hit (toLight: unit, towards the
    // light's side): whether a camera ray of a pixel traced this round meets
    // it within the camera's clip range (with a filter wider than a pixel one
    // of the pixels whose rays do is picked), and that hit as the ray finds it
    // (causticSeen: its side, normals and footprint as the path tracer shades
    // z). Cutouts and thin walls in front of it are the shadow ray's
    // (visible).
    bool causticSees(CameraParams camera, uint width, uint height, PRISM_IN(Hit) hit, float3 toLight)
    {
        const float3 p = hit.surface.p;
        const float3 ng = hit.surface.n_g;
        const float3 toEye = causticEyePoint - p;
        const float d = length(toEye);
        if (!(d > 0.0f)) return false;
        const float3 wE = toEye / d;
        if (!(dot(ng, wE) * dot(ng, toLight) > 0.0f)) return false;
        const float3 lensPoint = float3(causticLens.x * camera.apertureRadius, causticLens.y * camera.apertureRadius, 0.0f);
        const CausticPixel pixel =
            causticProject(causticView, camera, hasLens(camera) ? lensPoint : (float3)0.0f, p, width, height);
        // A position in the pixel the light goes to: the point's own with the
        // box; the centre of the one picked otherwise, for points just outside
        // the image too.
        float px = pixel.sx;
        float py = pixel.sy;
        causticPixelWeight = 1.0f;
        if (settings.pixelFilter == kPixelFilterBlackmanHarris) {
            const FilteredPixel column = pickFilteredPixel(pixel.sx, backend.rng.next());
            const FilteredPixel row = pickFilteredPixel(pixel.sy, backend.rng.next());
            px = column.centre;
            py = row.centre;
            causticPixelWeight = column.weight * row.weight;
        }
        if (!pixel.valid || !(px >= 0.0f) || !(py >= 0.0f) || !(px < float(width)) || !(py < float(height)))
            return false;
        const uint index = min(uint(py), height - 1u) * width + min(uint(px), width - 1u);
        if (!backend.causticTraced(index)) return false;
        // The camera ray's clip range (cameraRay).
        const float dz = max(1e-8f, -normalize(causticToCamera(causticView, -wE)).z);
        const float nearT = max(0.0f, camera.nearClip) / dz;
        if (!(d > nearT) || !(d < camera.farClip / dz)) return false;
        // A window of a few rounding errors around the point: a surface
        // closer to the eye is the shadow ray's to cross or not.
        const float window = max(16.0f * hit.surface.offsetError, 1e-5f * d);
        const bool useLens = hasLens(camera);
        const Ray r0 = cameraRay(camera, pixel.sx, pixel.sy, width, height, useLens, causticLens);
        const Ray rx = cameraRay(camera, pixel.sx + 1.0f, pixel.sy, width, height, useLens, causticLens);
        const Ray ry = cameraRay(camera, pixel.sx, pixel.sy + 1.0f, width, height, useLens, causticLens);
        PathRay r;
        r.ray = makeRay(causticEyePoint, -wE);
        r.ray.tnear = max(nearT, d - window);
        r.ray.tfar = d + window;
        r.footprint = emptyFootprint();
        r.footprint.dOdx = rx.origin - r0.origin;
        r.footprint.dOdy = ry.origin - r0.origin;
        r.footprint.dDdx = rx.direction - r0.direction;
        r.footprint.dDdy = ry.direction - r0.direction;
        r.footprint.spread = max(length(r.footprint.dDdx), length(r.footprint.dDdy));
        r.footprint.width = max(length(r.footprint.dOdx), length(r.footprint.dOdy));
        r.footprint.exact = true;
        const Hit seen = backend.intersect(r);
        if (!seen.surface.valid || seen.surface.instance != hit.surface.instance ||
            seen.surface.primitive != hit.surface.primitive || !(abs(seen.surface.t - d) <= window))
            return false;
        causticSeen = seen;
        causticPixel = index;
        causticDistance = d;
        causticNear = nearT;
        causticToEye = wE;
        return true;
    }

    // The light path's start off the light's surface (offsetRayOrigin).
    float3 causticLightOrigin(CausticEmission e)
    {
        if (e.delta) return e.p;
        const float3 n = e.n;
        const float3 p = float3(offsetCoordinate(e.p.x, n.x), offsetCoordinate(e.p.y, n.y), offsetCoordinate(e.p.z, n.z));
        return p + n * hitOffsetError(e.p, 0.0f, e.extent);
    }

    // One light path, the sampler and white noise set up by the device for
    // the round (path.sampler, backend.rng).
    void traceCausticPath(CameraParams camera, uint width, uint height, SampleSettings sampleSettings)
    {
        PathRay start;
        start.ray = makeRay((float3)0.0f, float3(0.0f, 0.0f, 1.0f));
        start.footprint = emptyFootprint();
        beginPath(start, sampleSettings);
#if PRISM_FEATURE_DISPERSION
        // No wavelength yet: the one before may have left its own on the
        // backend at any of the returns below.
        backend.setDispersionWavelength(0.0f);
#endif
        const uint lights = backend.causticLightCount();
        if (!causticRound || lights == 0u || !(settings.causticMass > 0.0f)) return;
        causticView = causticViewOf(camera, width, height);
        if (!causticView.valid) return;
        // The light: the eligible lights' alias table (pickFrom's choice).
        const float4 u0 = path.sampler.next4();
        uint column;
        float choice;
        if (lights > kPreciseLightPickEntries) {
            column = min(uint(backend.rng.next() * float(lights)), lights - 1u);
            choice = backend.rng.next();
        } else {
            const float scaled = u0.x * float(lights);
            column = min(uint(scaled), lights - 1u);
            choice = scaled - float(column);
        }
        const float4 entry = backend.causticAlias(column);
        const float4 picked = backend.causticAlias(choice < entry.x ? column : asuint(entry.y));
        const uint index = asuint(picked.w);
        const float pmf = picked.z;
        const LightRecord light = backend.light(index);
        // The lens point (cameraSample's).
        causticLens = float2(0.0f, 0.0f);
        if (hasLens(camera)) {
            const float angle = u0.z * (2.0f * kPi);
            const float radius = sqrt(u0.w);
            causticLens = float2(sin(angle) * radius, cos(angle) * radius);
        }
        const float3 lensPoint = hasLens(camera)
                                     ? float3(causticLens.x * camera.apertureRadius,
                                              causticLens.y * camera.apertureRadius, 0.0f)
                                     : (float3)0.0f;
        const float4 eye = transformRows(float4(lensPoint, 1.0f), camera.cameraToWorld[0], camera.cameraToWorld[1],
                                         camera.cameraToWorld[2], camera.cameraToWorld[3]);
        causticEyePoint = float3(eye.x, eye.y, eye.z);
        // The emission.
        const float4 u1 = path.sampler.next4();
#if PRISM_FEATURE_CAUSTIC_AIM
        const CausticEmission emission =
            sampleCausticAimed(backend, light, index, float2(u1.x, u1.y), float2(u1.z, u1.w), u0.y);
#else
        const CausticEmission emission =
            sampleCausticEmission(light, float2(u1.x, u1.y), float2(u1.z, u1.w), u0.y);
#endif
        if (!emission.valid || !(pmf > 0.0f)) return;
        float3 beta = emission.weight / pmf;
#if PRISM_FEATURE_TEXTURED_LIGHTS
        if ((light.info.y & kLightTextured) != 0u) beta *= backend.lightTexture(light.info.z, emission.texcoord);
#endif
#if PRISM_FEATURE_SHAPED_LIGHTS
        if ((light.info.y & kLightShaped) != 0u) beta *= shapingFactor(light, emission.w);
#endif
        if (!(maxComponent(beta) > 0.0f)) return;
#if PRISM_FEATURE_NEUTRAL_BACKDROP
        const float3 emitted = beta;
#endif
        // N_L P_L: the light paths' density of the path (point and parallel
        // lights: the path tracer cannot sample it).
#if PRISM_FEATURE_CAUSTIC_AIM
        const float lightDensity =
            float(settings.causticPaths) * causticAimLightDensity(light, settings.causticMass, emission.density);
#else
        const float lightDensity = float(settings.causticPaths) * causticLightDensity(light, settings.causticMass);
#endif
        PathRay ray;
#if PRISM_FEATURE_CAUSTIC_SUN
        bool delta = emission.delta;
        float lineDensity = lightDensity;    // of the line as the path tracer meets the light
        float3 aside = (float3)0.0f;         // that line's place beside the light path's
        float3 origin = causticLightOrigin(emission);
        CausticSunStart entrance;
        entrance.origin = origin;
        entrance.along = 0.0f;
        entrance.valid = false;
        if (light.info.x == kLightDistant) {
            // So narrow a cone that the density of all light paths is out of
            // reach: as a parallel light. The path tracer's end weighs 0 then.
            delta = delta || !(lightDensity < kCausticSunParallel);
            entrance = causticSunStart(light, emission.p, emission.w);
            if (!entrance.valid) return; // the line passes the scene
            origin = entrance.origin;
        }
        ray.ray = makeRay(origin, emission.w);
#else
        ray.ray = makeRay(causticLightOrigin(emission), emission.w);
#endif
        ray.ray.tnear = 0.0f;
        ray.footprint = emptyFootprint();
        // The light path's smooth vertices so far (k at the next surface) and
        // its interiors, walked from the light.
        int chain = 0;
        CausticInterior interior = causticOutside();
        int crossings = 0;
#if PRISM_FEATURE_MNEE
        // The path tracer's MNEE chain replayed from the light (mneeAdvance
        // walked backwards): the glass transmissions next to the light (their
        // faces as the path tracer meets them: front, then back), then the
        // vertex x the path tracer's chain starts from. mneeScan: 0 still
        // reading the glass, 1 x found, -1 MNEE does not own the path.
        int mneeScan = mneeOn ? 0 : -1;
        int mneeRun = 0;
        bool mneeOpen = false;    // a back face (to the path tracer) still has to follow
        MneeOrigin mneeX = {(float3)0.0f, (float3)0.0f, (float3)0.0f, 0.0f};
        float3 mneeXFirst = (float3)0.0f;
        int mneeXChain = 0;       // the smooth vertices from the light to x, x included
#endif
        Hit hit = backend.intersect(ray);
#if PRISM_FEATURE_CAUSTIC_SUN
        if (entrance.valid && emission.extent > 0.0f && hit.surface.valid &&
            hit.surface.t > kCausticSunFar * emission.extent) {
            ray.ray.origin = causticSunAgain(entrance, emission.p, emission.w, hit.surface.t);
            hit = backend.intersect(ray);
        }
#endif
        bool connect = true;
        for (int turn = 0; turn < 4 * 64; ++turn) {
            if (!hit.surface.valid) return;
            const float3 toLight = -normalize(ray.ray.direction);
            bool evaluate = false;
            if (connect) {
                connect = false;
                evaluate = chain >= 1 && interior.count == 0 && !backend.dispersive(hit) &&
                           backend.causticNoCutout(hit) && causticSees(camera, width, height, hit, toLight);
                if (evaluate) {
                    const float3 ng = causticSeen.surface.n_g;
                    evaluate = dot(ng, causticToEye) * dot(ng, toLight) > 0.0f &&
                               !causticVertexSmooth(causticSeen, causticToEye, toLight);
                }
            }
            bool passable = backend.causticSmoothLobes(hit) || !backend.causticNoCutout(hit);
#if PRISM_FEATURE_THIN_WALLS
            passable = passable || backend.thinTransmissive(hit);
#endif
            if (!evaluate && !passable) return; // nothing smooth or transparent to go on through
            // (HLSL has no conditional of structures.)
            Hit target = hit;
            if (evaluate) target = causticSeen;
#if PRISM_FEATURE_DISPERSION
            // As the path tracer (beginDispersion): one wavelength per light
            // path, drawn at its first dispersive hit whatever the event is, so
            // both ends weigh the same paths. The surface connected to the
            // camera is never dispersive.
            if (backend.dispersive(hit)) {
                if (!(path.dispersionWavelength > 0.0f)) beta *= drawDispersion();
                backend.setDispersionWavelength(path.dispersionWavelength);
            }
#endif
            const Shading shading = backend.prepare(target);
            MaterialQuery query;
            query.xi = (float4)0.0f;
            if (!evaluate) query.xi = bsdfPoint(path.sampler.next4());
            query.lightWi = toLight;
            query.evaluateLight = evaluate;
            query.lightPdf = evaluate;
#ifdef PRISM_FUSED_LIGHTS
            query.secondWi = (float3)0.0f;
            query.evaluateSecond = false;
            query.secondPdf = false;
#endif
            query.evaluateOnly = evaluate;
            query.lobes = false;
            query.outsideIor = 1.0f;
            const MaterialResult result = backend.shade(shading, query);
            if (evaluate) {
                // The connection to the camera at z.
                const BsdfEvaluation f = result.light;
                if (!f.valid || !(f.pdf > 0.0f) || !isfinite(f.pdf) || !(maxComponent(f.value) > 0.0f)) continue;
                const float3 ng = normalize(causticSeen.surface.n_g);
                const float cosK = abs(dot(ng, toLight));
                const float eye = causticEyeDensity(causticView, causticEyePoint, causticSeen.surface.p, ng);
                const float density = eye * f.pdf / cosK;
#if PRISM_FEATURE_MNEE
                // Paths MNEE owns stay with it and the path tracer.
                if (mneeScan >= 0) {
                    bool owner = false;
                    MneeChain x;
                    bool xNee = false;
                    if (mneeScan == 1) {
                        x.origin = mneeX;
                        x.first = mneeXFirst;
                        x.count = mneeRun;
                        x.depth = chain - mneeXChain + 1;
                        x.allLights = allLightEntries > 0u && x.depth < kAllLightsDepth &&
                                      f.pdf >= kAllLightsSharpPdf;
                        xNee = true;
                    } else if (mneeRun >= 1 && !mneeOpen) {
                        x.origin = mneeOriginOf(causticSeen.surface);
                        x.first = toLight;
                        x.count = mneeRun;
                        x.depth = 0;
                        x.allLights = allLightEntries > 0u;
                        xNee = backend.supportsNee(shading) && !(backend.smoothGlassIor(causticSeen) > 0.0f);
                    }
                    if (xNee && x.depth + 1 < maxDepth) owner = causticMneeOwns(x, index, light, emission);
                    if (owner) continue;
                }
#endif
#if PRISM_FEATURE_CAUSTIC_SUN
                float weight = delta ? 1.0f : powerHeuristic(lineDensity, density);
#else
                float weight = emission.delta ? 1.0f : powerHeuristic(lightDensity, density);
#endif
                if (settings.causticDebug == kCausticDebugPathTracer) weight = 0.0f;
                if (settings.causticDebug == kCausticDebugLightTracer) weight = 1.0f;
                float3 c = beta * f.value *
                           (weight / float(settings.causticPaths) * eye / cosK *
                            contributionWeight(settings.contributions, chain + 1));
                if (!(maxComponent(c) > 0.0f) || !isfinite(maxComponent(c))) continue;
                c *= clampContribution(c, chain + 1);
                const float3 transmittance = visible(
                    spawnShadowRay(causticSeen.surface, causticToEye, causticDistance - causticNear, false), 0u);
                if (!(maxComponent(transmittance) > 0.0f)) continue;
                c *= transmittance;
#if PRISM_FEATURE_NEUTRAL_BACKDROP
                backdropVertex = backend.neutralBackdrop(causticSeen);
                c = neutralBounce(c, emitted * f.value * transmittance);
#endif
                backend.causticSplat(causticPixel, c * (settings.exposureScale * causticPixelWeight));
                continue;
            }
            // The light path goes on through the hit.
            const BsdfSample bs = result.sample;
            if (!bs.scattered) return;
            const float3 toCamera = normalize(bs.wi);
#if PRISM_FEATURE_THIN_WALLS
            const bool straight = mis && bs.transmitted && !bs.null_event && backend.thinTransmissive(hit) &&
                                  crossesThinWall(bs, hit.surface.d);
#else
            const bool straight = false; // no thin walls in the scene
#endif
            if (bs.null_event || straight) {
                // A cutout or a thin wall: no vertex.
                if (++crossings > 64) return;
                beta *= bs.color;
#if PRISM_FEATURE_MNEE
                if (mneeScan == 0) {
                    mneeScan = -1;
                    // A thin wall may be the path tracer's x (mneeVertex).
                    if (!bs.null_event && mneeRun >= 1 && !mneeOpen && interior.count == 0 &&
                        backend.supportsNee(shading) && !(backend.smoothGlassIor(hit) > 0.0f)) {
                        mneeScan = 1;
                        mneeX = mneeOriginOf(hit.surface);
                        mneeXFirst = toLight;
                        mneeXChain = chain;
                    }
                }
#endif
                ray = spawnRay(hit.surface, bs.wi, bs.null_event);
#if PRISM_FEATURE_CAUSTIC_SUN
                if (chain == 0) aside += causticCrossing(hit.surface, ray.ray.origin, toCamera) - hit.surface.p;
#endif
                hit = backend.intersect(ray);
                connect = true;
                continue;
            }
            // A smooth vertex, walked from the light: b towards it, a the sample.
            if (!causticVertexSmooth(hit, toCamera, toLight)) return;
            interior = causticStep(hit, interior, toCamera, toLight, false);
            if (interior.count < 0 || chain + 2 >= maxDepth) return;
            const float3 ns = normalize(hit.surface.n);
            const float3 ng = normalize(hit.surface.n_g);
            const float correction = abs(dot(ns, toLight)) * abs(dot(ng, toCamera)) /
                                     (abs(dot(ng, toLight)) * abs(dot(ns, toCamera)));
            beta *= bs.color * correction;
            if (!(maxComponent(beta) > 0.0f) || !isfinite(maxComponent(beta))) return;
            ++chain;
#if PRISM_FEATURE_CAUSTIC_SUN
            if (chain == 1 && crossings > 0 && light.info.x == kLightDistant) {
                // The path tracer comes back along the last ray and meets the
                // light beside the line that this path was drawn on. Weights
                // may take any density that both ends agree on: that of its line.
                const float across = causticSunDensity(backend, light, emission.p + aside, emission.w);
                lineDensity = float(settings.causticPaths) *
                              causticAimLightDensity(light, settings.causticMass, causticSunPathDensity(backend, light, across));
                delta = !(light.u.x > 0.0f) || !(lineDensity < kCausticSunParallel);
            }
#endif
#if PRISM_FEATURE_MNEE
            if (mneeScan == 0) {
                const bool glass = bs.transmitted && backend.smoothGlassIor(hit) > 0.0f;
                if (glass && mneeRun == 0 && !mneeOpen) {
                    // The path tracer's first glass vertex (its front face) or its second (a back face).
                    if (hit.surface.front_face) mneeOpen = true;
                    else mneeRun = 1;
                } else if (glass && mneeOpen && !hit.surface.front_face) {
                    mneeOpen = false;
                    mneeRun = 2;
                } else if (!glass && mneeRun >= 1 && !mneeOpen && interior.count == 0 &&
                           backend.supportsNee(shading) && !(backend.smoothGlassIor(hit) > 0.0f)) {
                    mneeScan = 1;
                    mneeX = mneeOriginOf(hit.surface);
                    mneeXFirst = toLight;
                    mneeXChain = chain;
                } else {
                    mneeScan = -1;
                }
            }
#endif
            crossings = 0;
            ray = spawnRay(hit.surface, bs.wi, false);
            hit = backend.intersect(ray);
            connect = true;
        }
    }

#if PRISM_FEATURE_MNEE
    // Whether M returns the light path's path from the chain's x (as
    // crossedLights asks, for its point y on the light).
    bool causticMneeOwns(MneeChain x, uint index, LightRecord light, CausticEmission emission)
    {
        const float3 y = emission.p;
        if (light.info.x == kLightTriangle)
            return mneeOwnsChain(x, y, normalize(xyz(light.n)), 0.0f, (light.info.y & kLightTwoSided) != 0u, true) >
                   0.0f;
        if (!mneeEligible(light)) return false;
        const bool twoSided = light.info.x != kLightSphere && (light.info.y & kLightTwoSided) != 0u;
        return mneeOwnsChain(x, y, mneeLightNormal(light, y), mneeGap(light), twoSided,
                             mneePickableFrom(x, index, light)) > 0.0f;
    }
#endif
#endif
};
