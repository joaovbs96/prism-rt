// Metal device resources on the SPIRV-Cross path (PRISM_METAL_SHADER_PATH=
// spirv-cross): descriptor set 0 as on Vulkan, translated by SPIRV-Cross into
// one Metal argument buffer whose [[id]]s are the bindings (metal_spirv_cross.cpp).
// The samplers precede the unsized image array, which must come last.
// Unlike shaders/gpu/vulkan/resources.hlsl there is no texture streaming and no
// normalize correction, matching the Metal shader converter path.

#pragma once

// Rays leaving long, thin triangles start further off them (gpu_hit.hlsl).
#define PRISM_SLIVER_RAY_OFFSET 1

[[vk::binding(kSlotFrame, 0)]] StructuredBuffer<GpuFrame> g_frame;
[[vk::binding(kSlotPositions, 0)]] StructuredBuffer<float> g_positions;
[[vk::binding(kSlotNormals, 0)]] StructuredBuffer<float> g_normals;
[[vk::binding(kSlotTexcoords, 0)]] StructuredBuffer<float> g_texcoords;
[[vk::binding(kSlotTangents, 0)]] StructuredBuffer<float> g_tangents;
[[vk::binding(kSlotIndices, 0)]] StructuredBuffer<uint> g_indices;
[[vk::binding(kSlotPrototypes, 0)]] StructuredBuffer<GpuPrototype> g_prototypes;
[[vk::binding(kSlotInstances, 0)]] StructuredBuffer<GpuInstance> g_instances;
[[vk::binding(kSlotPrimitiveMaterials, 0)]] StructuredBuffer<uint> g_primitiveMaterials;
[[vk::binding(kSlotMaterials, 0)]] StructuredBuffer<GpuMaterial> g_materials;
[[vk::binding(kSlotLegacyTextures, 0)]] StructuredBuffer<GpuLegacyTexture> g_legacyTextures;
[[vk::binding(kSlotSpheres, 0)]] StructuredBuffer<float4> g_spheres;
[[vk::binding(kSlotEnvironment, 0)]] StructuredBuffer<GpuEnvironment> g_environment;
[[vk::binding(kSlotEnvTexelPdf, 0)]] StructuredBuffer<float> g_envTexelPdf;
[[vk::binding(kSlotEnvRowStart, 0)]] StructuredBuffer<uint> g_envRowStart;
[[vk::binding(kSlotEnvColumnStart, 0)]] StructuredBuffer<uint> g_envColumnStart;
[[vk::binding(kSlotLights, 0)]] StructuredBuffer<LightRecord> g_lights;
[[vk::binding(kSlotLightAlias, 0)]] StructuredBuffer<float4> g_lightAlias;
[[vk::binding(kSlotPrimvarValues, 0)]] StructuredBuffer<float> g_primvarValues;
[[vk::binding(kSlotPrimvarDirectory, 0)]] StructuredBuffer<GpuPrimvar> g_primvarDirectory;
[[vk::binding(kSlotArgumentBlocks, 0)]] StructuredBuffer<uint> g_argumentBlocks;
[[vk::binding(kSlotRoData, 0)]] StructuredBuffer<uint> g_roData;
[[vk::binding(kSlotMdlTextures, 0)]] StructuredBuffer<GpuMdlTexture> g_mdlTextures;
[[vk::binding(kSlotMdlTiles, 0)]] StructuredBuffer<uint> g_mdlTiles;
[[vk::binding(kSlotBsdfData, 0)]] StructuredBuffer<float> g_bsdfData;
[[vk::binding(kSlotImages, 0)]] StructuredBuffer<GpuImage> g_images;
[[vk::binding(kSlotPixels, 0)]] StructuredBuffer<uint> g_pixels;
[[vk::binding(kSlotRng, 0)]] RWStructuredBuffer<uint> g_rng;
[[vk::binding(kSlotOutput, 0)]] RWStructuredBuffer<float4> g_output;
[[vk::binding(kSlotAccumulation, 0)]] RWStructuredBuffer<float4> g_accumulation;
[[vk::binding(kSlotAccel, 0)]] RaytracingAccelerationStructure g_scene;
[[vk::binding(kSlotImageBase, 0)]] SamplerState g_samplers[kSamplerCount];
[[vk::binding(kSlotImageBase + kSamplerCount, 0)]] Texture2D<float4> g_textures[];
// PRISM_VOLUME_GRID (kernels with volumes only): the volume buffer, twice, at Vulkan's binding (SpirvVolumeSlot() in the argument buffer).
[[vk::binding(kSlotImageBase + 1, 0)]] StructuredBuffer<uint> g_volumes; // PRISM_VOLUME_GRID
[[vk::binding(kSlotImageBase + 1, 0)]] RWStructuredBuffer<uint> g_volumeCounters; // PRISM_VOLUME_GRID
StructuredBuffer<uint> volumesBuffer() { return g_volumes; } // PRISM_VOLUME_GRID
RWStructuredBuffer<uint> volumeCountersBuffer() { return g_volumeCounters; } // PRISM_VOLUME_GRID

StructuredBuffer<GpuFrame> frameBuffer() { return g_frame; }
StructuredBuffer<float> positionsBuffer() { return g_positions; }
StructuredBuffer<float> normalsBuffer() { return g_normals; }
StructuredBuffer<float> texcoordsBuffer() { return g_texcoords; }
StructuredBuffer<float> tangentsBuffer() { return g_tangents; }
StructuredBuffer<uint> indicesBuffer() { return g_indices; }
StructuredBuffer<GpuPrototype> prototypesBuffer() { return g_prototypes; }
StructuredBuffer<GpuInstance> instancesBuffer() { return g_instances; }
StructuredBuffer<uint> primitiveMaterialsBuffer() { return g_primitiveMaterials; }
StructuredBuffer<GpuMaterial> materialsBuffer() { return g_materials; }
StructuredBuffer<GpuLegacyTexture> legacyTexturesBuffer() { return g_legacyTextures; }
StructuredBuffer<float4> spheresBuffer() { return g_spheres; }
StructuredBuffer<GpuEnvironment> environmentBuffer() { return g_environment; }
StructuredBuffer<float> envTexelPdfBuffer() { return g_envTexelPdf; }
StructuredBuffer<uint> envRowStartBuffer() { return g_envRowStart; }
StructuredBuffer<uint> envColumnStartBuffer() { return g_envColumnStart; }
StructuredBuffer<LightRecord> lightsBuffer() { return g_lights; }
StructuredBuffer<float4> lightAliasBuffer() { return g_lightAlias; }
StructuredBuffer<float> primvarValuesBuffer() { return g_primvarValues; }
StructuredBuffer<GpuPrimvar> primvarDirectoryBuffer() { return g_primvarDirectory; }
StructuredBuffer<uint> argumentBlocksBuffer() { return g_argumentBlocks; }
StructuredBuffer<uint> roDataBuffer() { return g_roData; }
StructuredBuffer<GpuMdlTexture> mdlTexturesBuffer() { return g_mdlTextures; }
StructuredBuffer<uint> mdlTilesBuffer() { return g_mdlTiles; }
StructuredBuffer<float> bsdfDataBuffer() { return g_bsdfData; }
StructuredBuffer<GpuImage> imagesBuffer() { return g_images; }
StructuredBuffer<uint> pixelsBuffer() { return g_pixels; }
RWStructuredBuffer<uint> rngBuffer() { return g_rng; }
RWStructuredBuffer<float4> outputBuffer() { return g_output; }
RWStructuredBuffer<float4> accumulationBuffer() { return g_accumulation; }
RaytracingAccelerationStructure sceneStructure() { return g_scene; }
Texture2D<float4> imageTexture(uint image) { return g_textures[NonUniformResourceIndex(image)]; }
SamplerState imageSampler(uint index) { return g_samplers[NonUniformResourceIndex(index)]; }

// Unconditional: the shader assembly inlines each file once at its first
// #include whatever the #if around it (shader_sources.cpp), so a conditional
// include here would drop it from the material functions' sources too.
#include "gpu/material/material_call.hlsl"

#ifdef PRISM_MATERIAL_FUNCTIONS
// Material programs are Metal visible functions (material_function.hlsl),
// called through a visible function table at argument buffer entry
// kSlotTextureFeedback (no texture streaming on Metal). SPIRV-Cross has no
// callable shaders: the call is this function, kept out of line ([noinline]),
// whose MSL body the host replaces with the table call
// (metal_spirv_cross.cpp MaterialFunctionKernelMsl). Two slots per program
// as on Vulkan: Metal compiles programs whole, so both slots of a program shade.
[noinline] void prism_material_function(uint slot, inout MaterialCall call)
{
    call.flags ^= slot; // replaced: any body that reads and writes the call
}
#define prism_call_material(program, call) prism_material_function(2u * (program), call)
#define prism_call_material_slot(slot, call) prism_material_function(slot, call)
#endif
