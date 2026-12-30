// Records shared by the GPU host code (C++, after shaders/integrator/cpp/hlsl_math.h)
// and the GPU kernels (HLSL). Every record is built from 16-byte float4/uint4
// members only, so the C++ layout matches HLSL structured buffers on Metal
// and Vulkan without padding rules. Scalar data lives in separate buffers.

#pragma once


// Prototype (BLAS) types.
static const uint kProtoTriangles = 0u;
// 1 was quads (the former analytic Quad and Box shapes).
static const uint kProtoSpheres = 2u;
// Round linear curves, in the spheres' float4 array from info.z: per piece (first
// vertex bits, neighbour flags, curve length), then per vertex (centre, radius),
// (tangent, curve u) and (frame).
static const uint kProtoCurves = 3u;
// Curves traced as cubic segments (attributes.z set) have a primitive per box of a
// segment, and from info.z: per segment (first control point bits, neighbour flags,
// curve length), then per box end (centre, reach: roundCubicNear), per segment end
// (frame, curve u), and the Bezier control points (centre, radius). A curve has a
// value more than its segments or boxes of each, as in CubicCurves.
static const uint kCubicBoxBits = 0xffu;           // attributes.z: log2 of the boxes per segment
static const uint kCubicQuadraticPrimvars = 0x100u;  // CubicCurves::halves is 2
static const uint kCurveLeft = 1u;   // the previous piece ends at this one's first vertex
static const uint kCurveRight = 2u;  // the next piece starts at this one's last vertex

// Instance flags.
static const uint kInstancePlacement = 1u;   // has a placement transform (normal/tangent matrices)
static const uint kInstanceFlip = 2u;        // orientation flip of the geometric and shading normals
static const uint kInstanceMirrored = 4u;    // reflection: negates the bitangent sign
static const uint kInstanceOpaque = 8u;      // every material always blocks shadow rays
static const uint kInstanceCullBackFaces = 16u; // some primitive has kPrimitiveCullBackFace (non-opaque in the
                                                // acceleration structure, so the trace can skip its back faces)
// Kernels without PRISM_FEATURE_NEUTRAL_BACKDROP leave it out, as kMaterialSmoothGlass below.
#if !defined(__HLSL_VERSION) || !defined(PRISM_FEATURE_NEUTRAL_BACKDROP) || PRISM_FEATURE_NEUTRAL_BACKDROP
static const uint kInstanceNeutralBackdrop = 32u; // the studio backdrop, light bounced to it neutral
#endif
#if !defined(__HLSL_VERSION) || !defined(PRISM_FEATURE_SHADOW_CATCHER) || PRISM_FEATURE_SHADOW_CATCHER
static const uint kInstanceShadowCatcher = 64u; // InstanceDesc::shadowCatcher
#endif

// Per-primitive material table entries: the material index, and the
// prism:geometry:honorDoubleSided cull bit of single-sided, non-transmissive triangles.
static const uint kPrimitiveMaterialMask = 0x7fffffffu;
static const uint kPrimitiveCullBackFace = 0x80000000u;

// Instance masks of the acceleration structure: shadow rays first query the
// opaque instances for any hit, then walk the others for cutouts.
static const uint kMaskOpaque = 1u;
static const uint kMaskNonOpaque = 2u;
static const uint kMaskAll = 0xFFu;
// Shadow catchers have bits of their own, these times the two above, so that
// a shadow ray can ask for them alone or for the other objects alone.
#if !defined(__HLSL_VERSION) || !defined(PRISM_FEATURE_SHADOW_CATCHER) || PRISM_FEATURE_SHADOW_CATCHER
static const uint kMaskCatchers = 4u;
#endif

// Material kinds, mirroring the CPU Material classes.
static const uint kMaterialInvalid = 0u;     // magenta emission, no scattering
static const uint kMaterialMdl = 1u;
static const uint kMaterialDiffuse = 2u;
static const uint kMaterialEmissive = 4u;
// 3 and 5 to 10 were the former Metal, Glass, Dispersive and glTF materials.
static const uint kMaterialFallback = 11u;   // hydra::FallbackMaterial (Diffuse with an opacity)

// Material flags.
static const uint kMaterialConstantCutout = 1u;
// 2 was kMaterialNormalTexture (the former glTF normal textures).
// Fallback materials: the hit prototype's displayColor / displayOpacity
// primvar (kPrimvarDisplay*) replaces the constant colour / opacity.
static const uint kMaterialPrimvarColor = 4u;
static const uint kMaterialPrimvarOpacity = 8u;
// Fallback materials whose displayColor primvar converts into the working
// space through GpuMaterial::matrix0-2 (FallbackMaterial::primvarMatrix).
static const uint kMaterialPrimvarColorMatrix = 32u;
// MDL programs whose BSDF only reflects (Material::reflectionOnly).
static const uint kMaterialReflectionOnly = 16u;
// MDL programs whose IOR disperses (Material::dispersive).
static const uint kMaterialDispersive = 64u;
// MDL materials that are thin walls whose transmission may keep the direction
// (Material::thinTransmissive): shadow rays sample them.
static const uint kMaterialThinWall = 128u;
// MDL programs whose BSDFs take a normal other than the state's (a normal
// map): gpu_mdl_shading_geometry records it before the BSDF calls.
static const uint kMaterialSetsNormals = 4096u;
// MDL programs whose BSDF transmits by refraction alone:
// gpu_mdl_refraction_scale applies to its density too.
static const uint kMaterialRefractionOnly = 8192u;
// MDL materials with a medium behind a boundary that may be index-matched
// (Material::mayMatchIndex): PRISM_FEATURE_MATCHED_BOUNDARY.
static const uint kMaterialMayMatchIndex = 256u;
// Kernels without PRISM_FEATURE_MNEE leave the constant out (unused
// constants change their -O0 SPIR-V).
// MDL materials of smooth solid glass (Material::smoothGlassIor), their IOR
// in GpuMaterial::textures2.x (float bits): manifold next-event estimation
// refracts through them, and shadow rays sample them like thin walls.
#if !defined(__HLSL_VERSION) || !defined(PRISM_FEATURE_MNEE) || PRISM_FEATURE_MNEE
static const uint kMaterialSmoothGlass = 512u;
// MDL materials of varying emission through a diffuse EDF
// (Material::diffuseEmission): manifold next-event estimation connects to
// their emissive triangles.
static const uint kMaterialDiffuseEmission = 1024u;
#endif
// The caustic pass (shaders/integrator/caustic.h; kernels without
// PRISM_FEATURE_CAUSTIC_PASS leave these constants out): MDL materials with
// smooth lobes (Material::smoothLobes), their smooth refraction IOR in
// GpuMaterial::textures2.y (float bits; 0: none) and its dispersion
// (Material::smoothRefractionDispersion) in textures2.z. Set only in scenes
// that run the pass.
#if !defined(__HLSL_VERSION) || !defined(PRISM_FEATURE_CAUSTIC_PASS) || PRISM_FEATURE_CAUSTIC_PASS
static const uint kMaterialSmoothLobes = 2048u;
#endif

// Legacy texture kinds (Texture<T> classes).
static const uint kTextureValue = 0u;
static const uint kTextureImage = 1u;
static const uint kTextureImageMix = 2u;
static const uint kTextureNone = 0xffffffffu;

// MDL texture kinds.
static const uint kMdlTextureInvalid = 0u;
static const uint kMdlTextureImage = 1u;
static const uint kMdlTextureBsdfData = 2u;

// Environment kinds.
static const uint kEnvConstant = 0u;
static const uint kEnvGradient = 1u;
static const uint kEnvLatlong = 2u;
static const uint kEnvCylindrical = 3u;
static const uint kEnvTransformed = 1u;      // flag in GpuEnvironment.info.w

// Frame flags (GpuFrame::settings.z): one distinct bit each, checked by the
// static_assert over kFrameBits in src/device/gpu/kernel_features.cpp.
static const uint kFrameOrthographic = 1u;
static const uint kFrameEnvironmentMis = 2u;
static const uint kFrameTransparentEscapes = 4u;
static const uint kFrameFiltered = 8u;
static const uint kFrameSeedRng = 16u;
static const uint kFrameLens = 32u;
static const uint kFrameCutouts = 64u;       // some instances are not opaque
static const uint kFramePrimaryHits = 128u;  // preview, pass: also store each pixel's center-ray hit
static const uint kFrameLightLinking = 256u; // instances carry light/shadow-link categories
static const uint kFrameSpatialLights = 512u; // spatial light selection (SampleSettings::spatialLights)
static const uint kFrameTextureFeedback = 1024u; // record requested texture levels (Vulkan texture streaming)
static const uint kFrameLightLobes = 2048u;   // UsdLux diffuse/specular light multipliers (LightTable::lobes)
static const uint kFrameAllLights = 16384u;   // NEE over every light of small tables (SampleSettings::allLights)
static const uint kFrameMediumGuiding = 32768u; // light-guided random walks (SampleSettings::mediumGuiding)
static const uint kFramePixelCenters = 65536u;  // camera rays through pixel centers (SampleSettings::pixelCenters)
static const uint kFrameSeparateDome = 131072u; // the dome sampled besides one other light (SampleSettings::separateDome)
static const uint kFrameRouletteUnclamped = 262144u; // Russian roulette keeps paths of weight 1 or more (SampleSettings::rouletteMode)
static const uint kFrameDomeFolding = 524288u; // dome samples folded above reflection-only surfaces (SampleSettings::domeFolding)
static const uint kFrameBlackmanHarris = 16777216u; // camera rays spread by the Blackman-Harris pixel filter (SampleSettings::pixelFilter)
// Material textures filtered in software as on the CPU (GpuTextureFilter::Reference);
// only in kernels with the reference filter, so the others are unchanged.
#if !defined(__HLSL_VERSION) || !defined(PRISM_FEATURE_REFERENCE_TEXTURES) || PRISM_FEATURE_REFERENCE_TEXTURES
static const uint kFrameReferenceTextures = 8388608u;
#endif
#if !defined(__HLSL_VERSION) || !defined(PRISM_FEATURE_TRANSPARENT_BACKGROUND) || PRISM_FEATURE_TRANSPARENT_BACKGROUND
static const uint kFrameTransparentBackground = 33554432u; // the background seen through glass (SampleSettings::transparentBackground)
#endif
#if !defined(__HLSL_VERSION) || !defined(PRISM_FEATURE_MNEE) || PRISM_FEATURE_MNEE
static const uint kFrameMnee = 1048576u;       // manifold next-event estimation (MneeSceneEnabled)
#endif
// The caustic pass's strategy isolation (PRISM_CAUSTIC_DEBUG; SampleSettings::causticDebug).
#if !defined(__HLSL_VERSION) || !defined(PRISM_FEATURE_CAUSTIC_PASS) || PRISM_FEATURE_CAUSTIC_PASS
static const uint kFrameCausticPathTracer = 2097152u;
static const uint kFrameCausticLightTracer = 4194304u;
#endif
// The kernel's light AOV variant (PRISM_LIGHT_AOVS) renders this frame: the
// output and accumulation buffers also hold the AOVs (kernel.hlsl). Host
// only (the devices pick the variant by it): an unused constant would still
// change the -O0 SPIR-V of every kernel.
#ifndef __HLSL_VERSION
static const uint kFrameLightAovs = 4096u;
#endif
// With kFrameLightAovs: only the denoising guides (albedo, normal) are
// stored, in two planes of one entry per slot instead of four entries per
// slot (accessors.hlsl). Defined
// only for the light AOV variant, so the other kernels stay unchanged.
#if !defined(__HLSL_VERSION) || PRISM_LIGHT_AOVS
static const uint kFrameGuidesOnly = 8192u;
#endif

// Work modes.
static const uint kModePass = 0u;      // one sample per listed pixel
static const uint kModePreview = 1u;   // one sample per preview pixel
static const uint kModePrimary = 3u;   // only the pixel-center hits of the listed pixels
static const uint kModeImage = 2u;     // one sample per listed pixel, accumulated (standalone)
#if !defined(__HLSL_VERSION) || !defined(PRISM_FEATURE_CAUSTIC_PASS) || PRISM_FEATURE_CAUSTIC_PASS
// The caustic pass: one light path per thread (PathTracer::traceCausticPath),
// splatted into the film after the pixels' random states (gpu_caustic_splat).
static const uint kModeCaustic = 4u;
// The caustic film's resolve: thread t adds listed pixel t's film into its
// accumulated sums (kModeImage's layout) and clears it (gpu_caustic_resolve).
static const uint kModeCausticResolve = 5u;
#endif

// Resource slots: descriptor-heap indices (Metal shader converter) and set-0
// bindings (Vulkan, SPIRV-Cross).
static const uint kSlotFrame = 0;
static const uint kSlotAccel = 1;
static const uint kSlotPositions = 2;
static const uint kSlotNormals = 3;
static const uint kSlotTexcoords = 4;
static const uint kSlotTangents = 5;
static const uint kSlotIndices = 6;
static const uint kSlotPrototypes = 7;
static const uint kSlotInstances = 8;
static const uint kSlotPrimitiveMaterials = 9;
static const uint kSlotMaterials = 10;
static const uint kSlotLegacyTextures = 11;
static const uint kSlotSpheres = 12;
static const uint kSlotEnvironment = 13;
static const uint kSlotEnvTexelPdf = 14;
static const uint kSlotEnvRowStart = 15;
static const uint kSlotEnvColumnStart = 16;
static const uint kSlotArgumentBlocks = 17;
static const uint kSlotRoData = 18;
static const uint kSlotMdlTextures = 19;
static const uint kSlotMdlTiles = 20;
static const uint kSlotBsdfData = 21;
static const uint kSlotImages = 22;
static const uint kSlotPixels = 23;   // pixel indices of the pass or image threads
static const uint kSlotRng = 24;
static const uint kSlotOutput = 25;
static const uint kSlotAccumulation = 26;
static const uint kSlotLights = 27;        // LightRecord (shaders/integrator/lights.h)
static const uint kSlotLightAlias = 28;    // float4 alias table over the lights and the dome
static const uint kSlotPrimvarValues = 29;     // float, named primvars per vertex
static const uint kSlotPrimvarDirectory = 30;  // uint4 per named primvar of a prototype
static const uint kSlotTextureFeedback = 31;   // uint per image and level (16): weighted requests
static const uint kSlotCount = 32;
// Metal shader converter's heap: the images from kSlotImageBase, then the volume buffer.
// SPIRV-Cross (Metal): the samplers from kSlotImageBase, the volume buffer, the images.
// Vulkan: the samplers at 32, volumes 33, cost profile 34, images 35 (the last: their count varies).
static const uint kSlotImageBase = 32;

// Sampler slots: anisotropic, mipmapped; index = wrapS * 3 + wrapT with
// wrap 0: clamp, 1: repeat, 2: mirrored repeat.
static const uint kSamplerCount = 9;

static const uint kImageNone = 0xffffffffu;
static const uint kTileMissing = 0xffffffffu;

// A triangle prototype's normals are stored per vertex, beside its positions.
// Its texture coordinates and tangents are stored only when they carry
// something (a mesh without texture coordinates has zero ones and zero-length
// tangents): GpuPrototype.attributes holds where each starts in its array (in
// vertices), or kAttributeAbsent, and an absent attribute reads as zero.
static const uint kAttributeAbsent = 0xffffffffu;

struct GpuPrototype {
    uint4 info;   // x: type, y: first vertex, z: first triangle (or sphere), w: primitive count
    uint4 info2;  // x: has per-vertex texture coordinates, y: first primvar directory entry,
                  // z: primvar count, w: first primvar value
    uint4 attributes; // first normal (the first vertex), texture coordinate and tangent
                      // (kAttributeAbsent: none),
                      // w: vertex count
                      // Curves: y the st primvar's offset (kAttributeAbsent: none), z the settings of
                      // cubic segments (kCubicBoxBits; kAttributeAbsent: round linear pieces), w vertex
                      // count (cubic segments: curves)
};

// One named primvar of a prototype: x: scene data id (string constant of the
// MDL link unit, 0: unused), y: components (kPrimvarComponents) and role
// (kPrimvarDisplay*), z: offset in a vertex's values, w: values per vertex.
static const uint kPrimvarComponents = 0xffu;
static const uint kPrimvarDisplayColor = 0x100u;   // USD displayColor (fallback materials)
static const uint kPrimvarDisplayOpacity = 0x200u; // USD displayOpacity
static const uint kPrimvarRoles = 0xff00u;
// The texture coordinate set 1 .. 3 a primvar feeds (Mesh::Primvar::texcoordSet;
// 0: none), in y >> kPrimvarTexcoordSetShift.
static const uint kPrimvarTexcoordSetShift = 16u;
static const uint kPrimvarTexcoordSetMask = 0x3u;

struct GpuPrimvar {
    uint4 info;
};

struct GpuInstance {
    // Columns of the row-vector 3x3 placement matrices: v' = (dot(v,c0), dot(v,c1), dot(v,c2)).
    // w: the translations of the placement transform (tangentColumns, row 3 of the
    // row-vector matrix) and of its inverse (normalColumns), for object space
    // (gpu_object_transforms).
    float4 normalColumns[3];
    float4 tangentColumns[3];
    uint4 info;   // x: prototype, y: flags, z: first primitive material, w: placement id
    uint4 links;  // x: light-link categories, y: shadow-link categories (~0u without linking),
                  // z: first per-instance primvar directory entry, w: their count
    uint4 emitters; // x: first entry of the instance's per-primitive emitter densities in the primitive
                    // material table (float bits; negative: front face only; 0: not sampled), or
                    // kInstanceNoEmitters (LightTable::varyingEmitters)
                    // y: geometry flattened into world space: the first of 24 primvar values holding
                    // its object space (rows 0-2 of object to world, then of world to object, for
                    // column vectors, before the placement transform), or kInstanceNoObject
};

static const uint kInstanceNoObject = 0xffffffffu;

static const uint kInstanceNoEmitters = 0xffffffffu;

struct GpuMaterial {
    uint4 info;      // x: kind, y: MDL program, z: MDL argument block offset, w: flags
    uint4 textures;  // legacy texture records (kind dependent); MDL programs translated alone
                     // (callables): x read-only data offset (bytes), y texture table, z string
                     // table (32-bit word indices into the read-only data)
    uint4 textures2; // x: smooth-glass IOR (kMaterialSmoothGlass), y: smooth-lobe refraction IOR, z: how
                     // far it disperses (kMaterialSmoothLobes; float bits)
    float4 params;   // kind dependent scalars; params.w: constant cutout opacity
    float4 emitter;  // x: selection density per unit area of its emissive triangles (0: none),
                     // y: 1 if both faces emit
    float4 matrix0;  // kMaterialFallback with kMaterialPrimvarColorMatrix: the rows (xyz) of the
    float4 matrix1;  // matrix that converts its displayColor primvar into the working space;
    float4 matrix2;  // zero otherwise
};

struct GpuLegacyTexture {
    uint4 info;      // x: kind, y: image, z: channels of the template type, w: unused
    float4 value;    // constant value (VALUE) or multiplier (IMAGE_MIX)
};

struct GpuImage {
    uint4 info;      // x: width, y: height, z: source channels, w: finest resident mip level
                     // (Vulkan texture streaming: the image holds levels w and coarser; else 0)
};

struct GpuMdlTexture {
    uint4 info;      // x: kind, y: first tile slot / data offset, z: u min / width, w: v min / height
    uint4 info2;     // x: u count / depth, y: v count / components
};

struct GpuEnvironment {
    uint4 info;        // x: kind, y: image (or kImageNone), z: distribution width (0: uniform), w: flags
    uint4 info2;       // x: distribution height
    float4 color0;     // constant / gradient start / value texture
    float4 color1;     // gradient end
    float4 multiplier; // xyz: lat-long multiplier, w: transform determinant
    float4 toLocal[3]; // rows of the world-to-environment matrix
    float4 toWorld[3]; // rows of its inverse
    float4 selection;  // x: probability of sampling this dome among the domes, y: UsdLux diffuse
                       // multiplier, z: specular multiplier
    uint4 info3;       // x: offset of its texel tables (texel densities, column starts), y: of its row starts
};

struct GpuFrame {
    float4 inverseProjection[4]; // rows, row-vector convention (p' = p * M)
    float4 cameraToWorld[4];     // rows, row-vector convention
    float4 camera;               // x: near clip, y: far clip, z: aperture radius, w: focus distance
    float4 shading;              // x: sample clamp, y: exposure scale, z: minimum NEE probability,
                                 // w: depth from which NEE is probabilistic
    uint4 size;                  // x: width, y: height, z: preview width, w: preview height
    uint4 settings;              // x: max depth, y: roulette depth, z: flags, w: seed
    uint4 work;                  // x: thread count, y: image mode: pixels traced in parallel
                                 // (0: one sample per listed pixel); preview: not 0: its pixels are
                                 // listed; caustic pass: the first light path, z: mode, w: image mode:
                                 // samples of each pixel traced one after the other (0, 1: one)
    uint4 counts;                // x: MDL texture count, y: debug view, z: sample number,
                                 // w: light contribution mask (0: all)
    uint4 lights;                // x: light records, y: analytic lights, z: domes, w: Sobol groups (0: kSobolGroups)
    uint4 streaming;             // texture feedback (kFrameTextureFeedback): x: image count, y: LOD margin
                                 // (1/16 levels), z: phase,
                                 // w: pixel stride (one pixel of each stride x stride block records)
    float4 color;                // xyz: luminance weights of the working space (light selection),
                                 // w: metres per scene unit (SampleSettings::metersPerUnit)
    // Appended (docs/motion_blur.md): the pass's instant of a
    // blurring render (the GPU devices trace a pass at one time; the host
    // places the camera, instances, deformed vertices and moving lights).
    float4 motion;               // x: MDL animation_time (seconds from the frame time); the caustic
                                 // pass (uint bits): y its alias table's offset in kSlotLightAlias, z its
                                 // entries, w its film's offset in kSlotRng (6 words per pixel)
    float4 clamps;               // x: direct, y: indirect contribution clamp (0: off), z: the caustic
                                 // pass's light-path mass (LightTable::causticMass), w: its light paths
                                 // per round (uint bits; 0: no pass)
    uint4 mnee;                  // the boxes around MNEE's glass (MneeGlassBoxes): x their offset in
                                 // kSlotLightAlias (a min and a max entry each), y their count, z 1 when
                                 // they are known (0: every seed segment may meet glass);
                                 // w the caustic pass's targets in kSlotLightAlias (caustic.h; 0: none)
    uint4 dispatch;              // x: threads per row of a compute dispatch whose groups exceed the
                                 // device's group count in x (the kernel's thread is id.x + id.y * x;
                                 // one-row dispatches have id.y = 0); scenes with volumes: y, z the
                                 // first thread and the end of the submission's range, w the volume
                                 // buffer's heap entry (Metal shader converter)
};



