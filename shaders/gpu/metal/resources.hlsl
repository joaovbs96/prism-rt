// Metal device resources: SM 6.6 descriptor heaps, bound by Metal shader
// converter at kIRDescriptorHeapBindPoint and kIRSamplerHeapBindPoint.

#pragma once

// Rays leaving long, thin triangles start further off them (gpu_hit.hlsl).
#define PRISM_SLIVER_RAY_OFFSET 1

StructuredBuffer<GpuFrame> frameBuffer() { return ResourceDescriptorHeap[kSlotFrame]; }
StructuredBuffer<float> positionsBuffer() { return ResourceDescriptorHeap[kSlotPositions]; }
StructuredBuffer<float> normalsBuffer() { return ResourceDescriptorHeap[kSlotNormals]; }
StructuredBuffer<float> texcoordsBuffer() { return ResourceDescriptorHeap[kSlotTexcoords]; }
StructuredBuffer<float> tangentsBuffer() { return ResourceDescriptorHeap[kSlotTangents]; }
StructuredBuffer<uint> indicesBuffer() { return ResourceDescriptorHeap[kSlotIndices]; }
StructuredBuffer<GpuPrototype> prototypesBuffer() { return ResourceDescriptorHeap[kSlotPrototypes]; }
StructuredBuffer<GpuInstance> instancesBuffer() { return ResourceDescriptorHeap[kSlotInstances]; }
StructuredBuffer<uint> primitiveMaterialsBuffer() { return ResourceDescriptorHeap[kSlotPrimitiveMaterials]; }
StructuredBuffer<GpuMaterial> materialsBuffer() { return ResourceDescriptorHeap[kSlotMaterials]; }
StructuredBuffer<GpuLegacyTexture> legacyTexturesBuffer() { return ResourceDescriptorHeap[kSlotLegacyTextures]; }
StructuredBuffer<float4> spheresBuffer() { return ResourceDescriptorHeap[kSlotSpheres]; }
StructuredBuffer<GpuEnvironment> environmentBuffer() { return ResourceDescriptorHeap[kSlotEnvironment]; }
StructuredBuffer<float> envTexelPdfBuffer() { return ResourceDescriptorHeap[kSlotEnvTexelPdf]; }
StructuredBuffer<uint> envRowStartBuffer() { return ResourceDescriptorHeap[kSlotEnvRowStart]; }
StructuredBuffer<uint> envColumnStartBuffer() { return ResourceDescriptorHeap[kSlotEnvColumnStart]; }
StructuredBuffer<LightRecord> lightsBuffer() { return ResourceDescriptorHeap[kSlotLights]; }
StructuredBuffer<float4> lightAliasBuffer() { return ResourceDescriptorHeap[kSlotLightAlias]; }
StructuredBuffer<float> primvarValuesBuffer() { return ResourceDescriptorHeap[kSlotPrimvarValues]; }
StructuredBuffer<GpuPrimvar> primvarDirectoryBuffer() { return ResourceDescriptorHeap[kSlotPrimvarDirectory]; }
StructuredBuffer<uint> argumentBlocksBuffer() { return ResourceDescriptorHeap[kSlotArgumentBlocks]; }
StructuredBuffer<uint> roDataBuffer() { return ResourceDescriptorHeap[kSlotRoData]; }
StructuredBuffer<GpuMdlTexture> mdlTexturesBuffer() { return ResourceDescriptorHeap[kSlotMdlTextures]; }
StructuredBuffer<uint> mdlTilesBuffer() { return ResourceDescriptorHeap[kSlotMdlTiles]; }
StructuredBuffer<float> bsdfDataBuffer() { return ResourceDescriptorHeap[kSlotBsdfData]; }
StructuredBuffer<GpuImage> imagesBuffer() { return ResourceDescriptorHeap[kSlotImages]; }
StructuredBuffer<uint> pixelsBuffer() { return ResourceDescriptorHeap[kSlotPixels]; }
RWStructuredBuffer<uint> rngBuffer() { return ResourceDescriptorHeap[kSlotRng]; }
RWStructuredBuffer<float4> outputBuffer() { return ResourceDescriptorHeap[kSlotOutput]; }
RWStructuredBuffer<float4> accumulationBuffer() { return ResourceDescriptorHeap[kSlotAccumulation]; }
RaytracingAccelerationStructure sceneStructure() { return ResourceDescriptorHeap[kSlotAccel]; }
Texture2D<float4> imageTexture(uint image) { return ResourceDescriptorHeap[NonUniformResourceIndex(kSlotImageBase + image)]; }
SamplerState imageSampler(uint index) { return SamplerDescriptorHeap[index]; }
// PRISM_VOLUME_GRID (kernels with volumes only): the volume buffer at the heap entry after the images, frame.dispatch.w.
StructuredBuffer<uint> volumesBuffer() { return ResourceDescriptorHeap[frameBuffer()[0].dispatch.w]; } // PRISM_VOLUME_GRID
RWStructuredBuffer<uint> volumeCountersBuffer() { return ResourceDescriptorHeap[frameBuffer()[0].dispatch.w]; } // PRISM_VOLUME_GRID

#ifdef PRISM_CALL_MATERIALS
// Material programs are callable shaders (visible functions linked into the
// raygen kernel by metal_device.mm), two slots per program as on Vulkan:
// Metal compiles programs whole, so both slots of a program shade.
#define prism_call_material(program, call) CallShader(2u * (program), call)
#define prism_call_material_slot(slot, call) CallShader(slot, call)
#endif
