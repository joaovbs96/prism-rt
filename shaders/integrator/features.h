#pragma once

// Kernel features: code that the
// GPU kernels and raygen shaders of a scene compile only when the scene may
// use it. Each switch is 1 (compiled in) unless the host defines it 0 before
// the shader source (src/device/gpu/kernel_features.h decides, from the
// scene, which are off; a feature that might be used stays on). Off, the
// code it guards is code the scene never runs, so images do not change. The
// CPU backend compiles everything.
//
// Adding one: a bit and its define in kernel_features.h, the scene test that
// clears it there, and #if PRISM_FEATURE_<NAME> around its code here.

// Analytic spheres (procedural primitives).
#ifndef PRISM_FEATURE_SPHERES
#define PRISM_FEATURE_SPHERES 1
#endif
// Round linear curves (procedural primitives).
#ifndef PRISM_FEATURE_CURVES
#define PRISM_FEATURE_CURVES 1
#endif
// Curves traced as cubic segments (round_cubic.h). Off unless the host defines
// it: only the kernels of scenes with such curves have it.
#ifndef PRISM_FEATURE_CUBIC_CURVES
#define PRISM_FEATURE_CUBIC_CURVES 0
#endif
// prism:geometry:honorDoubleSided back-face culling of triangles.
#ifndef PRISM_FEATURE_CULLING
#define PRISM_FEATURE_CULLING 1
#endif
// Shadow rays through geometry that may transmit them (cutouts, shadow links).
#ifndef PRISM_FEATURE_CUTOUTS
#define PRISM_FEATURE_CUTOUTS 1
#endif
// Light and shadow linking categories of instances.
#ifndef PRISM_FEATURE_LIGHT_LINKING
#define PRISM_FEATURE_LIGHT_LINKING 1
#endif
// UsdLux diffuse/specular light multipliers other than 1.
#ifndef PRISM_FEATURE_LIGHT_LOBES
#define PRISM_FEATURE_LIGHT_LOBES 1
#endif
// Analytic lights (UsdLux shapes, distant and point lights) in the light table.
#ifndef PRISM_FEATURE_ANALYTIC_LIGHTS
#define PRISM_FEATURE_ANALYTIC_LIGHTS 1
#endif
// The opt-in sampling settings (prism:paths:emissiveSphereNee, separateDome,
// rouletteMode, domeFolding, prism:sampling:sobolGroups): the GPU kernels of
// scenes rendered without any of them leave their code out, so their images
// stay those of the integrator before the settings.
#ifndef PRISM_FEATURE_SAMPLING_OPTIONS
#define PRISM_FEATURE_SAMPLING_OPTIONS 1
#endif
// UsdLuxShapingAPI (cone, focus, IES) on some light.
#ifndef PRISM_FEATURE_SHAPED_LIGHTS
#define PRISM_FEATURE_SHAPED_LIGHTS 1
#endif
// Textured analytic lights.
#ifndef PRISM_FEATURE_TEXTURED_LIGHTS
#define PRISM_FEATURE_TEXTURED_LIGHTS 1
#endif
// More than one dome.
#ifndef PRISM_FEATURE_MULTIPLE_DOMES
#define PRISM_FEATURE_MULTIPLE_DOMES 1
#endif
// Participating media behind surfaces (random walks: subsurface scattering,
// absorbing transmission).
#ifndef PRISM_FEATURE_MEDIA
#define PRISM_FEATURE_MEDIA 1
#endif
// Scattering media: random walks that scatter (a nonzero scattering
// coefficient). Without it, media only absorb along straight segments.
#ifndef PRISM_FEATURE_MEDIUM_SCATTERING
#define PRISM_FEATURE_MEDIUM_SCATTERING 1
#endif
// Next-event estimation from scattering media behind index-matched
// boundaries: of delta lights (distant lights of angle 0, point lights;
// PathTracer::matchedBoundaryLights) and, with medium guiding, of the other
// lights (PathTracer::mediumLights).
#ifndef PRISM_FEATURE_MATCHED_BOUNDARY
#define PRISM_FEATURE_MATCHED_BOUNDARY 1
#endif
// Phase functions of two lobes (phase.h): media whose MDL volume mixes VDFs
// or is a df::fog_vdf. Without it, every medium scatters with one
// Henyey-Greenstein lobe and paths carry its anisotropy alone.
#ifndef PRISM_FEATURE_PHASE_LOBES
#define PRISM_FEATURE_PHASE_LOBES 1
#endif
// Medium guiding (NeeSettings::mediumGuiding): the boundary probes of random
// walks and next-event estimation over every light where a walk leaves a
// scattering medium. The probes keep a second path state aside, live across
// every material call. Left out only on request where guiding cannot run
// (KeepMediumGuiding in kernel_features.h): the code is never run then, but
// the driver may round the rest of a raygen shader differently without it.
#ifndef PRISM_FEATURE_MEDIUM_GUIDING
#define PRISM_FEATURE_MEDIUM_GUIDING 1
#endif
// Heterogeneous volumes (volumes.h): delta and ratio tracking through density
// grids. Off unless the host defines it 1: the code needs the backend's volume
// buffers and NanoVDB's headers, which not every device and build has.
#ifndef PRISM_FEATURE_VOLUMES
#define PRISM_FEATURE_VOLUMES 0
#endif
// Volume materials: coefficient tables and emission. Off unless the host defines it 1.
#ifndef PRISM_FEATURE_VOLUME_MATERIALS
#define PRISM_FEATURE_VOLUME_MATERIALS 0
#endif
// Each needs the one before it.
#if !PRISM_FEATURE_MEDIA
#undef PRISM_FEATURE_MEDIUM_SCATTERING
#define PRISM_FEATURE_MEDIUM_SCATTERING 0
#endif
#if !PRISM_FEATURE_MEDIUM_SCATTERING
#undef PRISM_FEATURE_MATCHED_BOUNDARY
#define PRISM_FEATURE_MATCHED_BOUNDARY 0
#undef PRISM_FEATURE_PHASE_LOBES
#define PRISM_FEATURE_PHASE_LOBES 0
#undef PRISM_FEATURE_MEDIUM_GUIDING
#define PRISM_FEATURE_MEDIUM_GUIDING 0
#endif
// The reference texture filter (gpuTextureFilter reference): OpenImageIO's
// anisotropic lookup in software (gpu/accessors.hlsl). Kernels for the
// hardware sampler leave it out, so that setting costs them nothing.
#ifndef PRISM_FEATURE_REFERENCE_TEXTURES
#define PRISM_FEATURE_REFERENCE_TEXTURES 1
#endif
// Texture streaming feedback (Vulkan).
#ifndef PRISM_FEATURE_TEXTURE_FEEDBACK
#define PRISM_FEATURE_TEXTURE_FEEDBACK 1
#endif
// Motion blur: MDL's animation_time is the pass's instant (GpuFrame::motion);
// scenes without motion data keep the constant 0.
#ifndef PRISM_FEATURE_MOTION
#define PRISM_FEATURE_MOTION 1
#endif
// Dispersion (dispersion.h): materials whose IOR depends on the wavelength.
// A path that reaches one keeps a single wavelength from there on
// (PathTracer::beginDispersion).
#ifndef PRISM_FEATURE_DISPERSION
#define PRISM_FEATURE_DISPERSION 1
#endif
// Two light samples in one material call (programs called as separate
// shaders): scenes whose vertices sample several lights.
#ifndef PRISM_FEATURE_FUSED_LIGHTS
#define PRISM_FEATURE_FUSED_LIGHTS 1
#endif
// Shadow rays through thin walls whose transmission keeps the direction
// (Material::thinTransmissive: smooth thin glass), weighted by a sample of
// the wall's BSDF (PathTracer::crossesThinWall).
#ifndef PRISM_FEATURE_THIN_WALLS
#define PRISM_FEATURE_THIN_WALLS 1
#endif
// Manifold next-event estimation (mnee.h, PathTracer::mneeConnect): light
// reaching surfaces through smooth solid glass (Material::smoothGlassIor)
// from small lights, and the path tracer leaving those paths to it.
#ifndef PRISM_FEATURE_MNEE
#define PRISM_FEATURE_MNEE 1
#endif
// The caustic pass (caustic.h): light paths traced from small lights through
// smooth mirrors and glass, connected to the camera and weighed against the
// path tracer (the kernel's kModeCaustic dispatches on the GPU devices).
#ifndef PRISM_FEATURE_CAUSTIC_PASS
#define PRISM_FEATURE_CAUSTIC_PASS 1
#endif
// Aimed light paths of the caustic pass (caustic.h): directions towards the
// scene's smooth surfaces. In the C++ backends, and in the GPU kernels of
// scenes with the pass (kFeatureCausticAim), whose hosts define it.
#ifndef PRISM_FEATURE_CAUSTIC_AIM
#ifdef __HLSL_VERSION
#define PRISM_FEATURE_CAUSTIC_AIM 0
#else
#define PRISM_FEATURE_CAUSTIC_AIM 1
#endif
#endif
// Light paths of the caustic pass from distant lights (caustic.h). On in C++;
// GPU kernels have it only for scenes whose pass traces from one
// (kFeatureCausticSun), whose hosts define it. Their density is read with the
// aimed one's functions, so it brings those.
#ifndef PRISM_FEATURE_CAUSTIC_SUN
#ifdef __HLSL_VERSION
#define PRISM_FEATURE_CAUSTIC_SUN 0
#else
#define PRISM_FEATURE_CAUSTIC_SUN 1
#endif
#endif
#if PRISM_FEATURE_CAUSTIC_SUN
#undef PRISM_FEATURE_CAUSTIC_AIM
#define PRISM_FEATURE_CAUSTIC_AIM 1
#endif
#if !PRISM_FEATURE_CAUSTIC_PASS
#undef PRISM_FEATURE_CAUSTIC_AIM
#define PRISM_FEATURE_CAUSTIC_AIM 0
#undef PRISM_FEATURE_CAUSTIC_SUN
#define PRISM_FEATURE_CAUSTIC_SUN 0
#endif
// A backdrop that keeps light bounced to it neutral
// (PathTracer::neutralBounce).
#ifndef PRISM_FEATURE_NEUTRAL_BACKDROP
#define PRISM_FEATURE_NEUTRAL_BACKDROP 1
#endif
// Objects marked as shadow catchers (PathTracer::crossCatcher).
#ifndef PRISM_FEATURE_SHADOW_CATCHER
#define PRISM_FEATURE_SHADOW_CATCHER 1
#endif
// The background seen through glass as transparency
// (SampleSettings::transparentBackground).
#ifndef PRISM_FEATURE_TRANSPARENT_BACKGROUND
#define PRISM_FEATURE_TRANSPARENT_BACKGROUND 1
#endif
// Texture coordinate sets the GPU state fills (a count, 1 .. kMdlTextureSpaces,
// not a switch): the most any program of the scene reads (a callable: its
// program's). Sets beyond it are zero. Without a count, every set is filled.
#ifndef PRISM_FEATURE_TEXTURE_SPACES
#define PRISM_FEATURE_TEXTURE_SPACES 4
#endif
