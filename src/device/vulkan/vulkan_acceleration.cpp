// Vulkan acceleration structures: the instance split, the bottom and top
// levels, and the motion blur instants (setInstant).
#include "vulkan_device_impl.h"

#include "device/gpu/curve_boxes.h"
#include "scene/scene_manager.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <format>
#include <iostream>

namespace prism::device {

// PRISM_VULKAN_SPLIT_CUTOUTS=1: instances that mix blocking and cutout
// materials enter the top level as two parts (gpu/instance_split.h), so shadow
// rays end at their blocking triangles in the opaque query instead of walking
// them. Off by default: shadow rays through fractional cutouts in front of
// such triangles then draw fewer random numbers, which changes later samples
// (not their expected value).
bool SplitCutouts()
{
    static const bool enabled = [] {
        const char* value = std::getenv("PRISM_VULKAN_SPLIT_CUTOUTS");
        return value && *value == '1';
    }();
    return enabled;
}

// The Vulkan facing of a triangle: with the default instance flags, its front
// face is the one whose object-space normal cross(p1 - p0, p2 - p0) points
// toward the ray origin (dot(direction, normal) < 0), as gpu_intersect
// decides it for an unflipped instance; reversed instances flip it.
static VkGeometryInstanceFlagsKHR FacingFlags(bool reversed)
{
    return reversed ? VK_GEOMETRY_INSTANCE_TRIANGLE_FLIP_FACING_BIT_KHR : 0;
}

void VulkanDevice::Impl::planInstanceSplit(GpuSceneData const& d, bool motionMode)
{
    gpu::SplitOptions options;
    options.opacity = SplitCutouts();
    options.culling = vulkan::HardwareCullingSetting() && !motionMode;
    if (motionMode && motion.overlay)
        options.wholePrototypes.insert(motion.overlay->deformingPrototypes.begin(),
                                       motion.overlay->deformingPrototypes.end());
    instanceSplit = gpu::PlanInstanceSplit(d, options);
    if (gpu::GpuVerbose() && (options.opacity || options.culling)) {
        size_t hardware = 0, shader = 0;
        for (auto const& entry : instanceSplit.entries) {
            hardware += entry.culling == gpu::InstanceSplit::Culling::Hardware;
            shader += entry.culling == gpu::InstanceSplit::Culling::Shader;
        }
        std::cerr << std::format("PrismRT Vulkan: {} instances split into {} top-level entries ({} structures); "
                                 "back faces culled in hardware in {} entries, in the shader in {}\n",
                                 instanceSplit.splitRecords(), instanceSplit.entries.size(),
                                 instanceSplit.parts.size(), hardware, shader);
    }
}

void VulkanDevice::Impl::destroyStructure(AccelerationStructure& structure)
{
    if (structure.handle) destroyAccelerationStructure(device, structure.handle, nullptr);
    destroyBuffer(structure.storage);
    structure = {};
}

static VkDeviceSize AlignUp(VkDeviceSize v, VkDeviceSize a) { return (v + a - 1) / a * a; }

VkDeviceSize VulkanDevice::Impl::scratchAlignment() const
{
    return std::max<VkDeviceSize>(accelerationProperties.minAccelerationStructureScratchOffsetAlignment, 256);
}

VulkanDevice::Impl::StructureBuild VulkanDevice::Impl::prototypeBuild(GpuSceneData const& d, size_t p, bool refits,
                                                                      VkDeviceAddress boxes)
{
    GpuPrototype const& proto = d.prototypes[p];
    StructureBuild build;
    uint32_t primitives = proto.info.w;
    if (proto.info.x == kProtoSpheres || proto.info.x == kProtoCurves) {
        build.geometry.geometryType = VK_GEOMETRY_TYPE_AABBS_KHR;
        auto& aabbs = build.geometry.geometry.aabbs;
        aabbs.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR;
        aabbs.data.deviceAddress = boxes;
        aabbs.stride = sizeof(VkAabbPositionsKHR);
        build.geometry.flags = 0; // procedural hits are resolved by the ray query
    } else {
        uint32_t maxVertex = 0;
        for (size_t i = size_t(proto.info.z) * 3; i < size_t(proto.info.z + primitives) * 3; ++i)
            maxVertex = std::max(maxVertex, d.indices[i]);
        build.geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        auto& triangles = build.geometry.geometry.triangles;
        triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        triangles.vertexData.deviceAddress = buffers[kSlotPositions].address + VkDeviceSize(proto.info.y) * 12;
        triangles.vertexStride = 12;
        triangles.maxVertex = maxVertex;
        triangles.indexType = VK_INDEX_TYPE_UINT32;
        triangles.indexData.deviceAddress = buffers[kSlotIndices].address + VkDeviceSize(proto.info.z) * 12;
        build.geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    }
    build.info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    build.info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    if (refits) build.info.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    build.info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    build.info.geometryCount = 1;
    build.range.primitiveCount = primitives;
    build.info.pGeometries = &build.geometry;
    getBuildSizes(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build.info, &primitives, &build.sizes);
    build.info.pGeometries = nullptr; // set where the build is recorded (the struct is copied)
    return build;
}

VulkanDevice::Impl::StructureBuild VulkanDevice::Impl::partBuild(GpuSceneData const& d,
                                                                 gpu::InstanceSplit::Part const& part,
                                                                 uint32_t inactive, VkDeviceAddress partIndices)
{
    GpuPrototype const& proto = d.prototypes[part.prototype];
    StructureBuild build;
    uint32_t primitives = proto.info.w;
    build.geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    auto& triangles = build.geometry.geometry.triangles;
    triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    triangles.vertexData.deviceAddress = buffers[kSlotPositions].address + VkDeviceSize(proto.info.y) * 12;
    triangles.vertexStride = 12;
    triangles.maxVertex = inactive - proto.info.y;
    triangles.indexType = VK_INDEX_TYPE_UINT32;
    triangles.indexData.deviceAddress = partIndices;
    build.geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    build.info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    build.info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    build.info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    build.info.geometryCount = 1;
    build.range.primitiveCount = primitives;
    build.info.pGeometries = &build.geometry;
    getBuildSizes(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build.info, &primitives, &build.sizes);
    build.info.pGeometries = nullptr;
    return build;
}

VulkanDevice::Impl::StructureBuild VulkanDevice::Impl::topBuild(uint32_t entries, bool motionMode,
                                                                VkDeviceAddress instances)
{
    StructureBuild top;
    top.geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    top.geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    top.geometry.geometry.instances.data.deviceAddress = instances;
    top.info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    top.info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    // A blurring render updates the top level per pass: it keeps its
    // instances.
    if (motionMode) top.info.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    top.info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    top.info.geometryCount = 1;
    top.range.primitiveCount = entries;
    top.info.pGeometries = &top.geometry;
    getBuildSizes(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &top.info, &entries, &top.sizes);
    top.info.pGeometries = nullptr;
    return top;
}

gpu::AccelerationMemory VulkanDevice::Impl::accelerationMemory(GpuSceneData const& d, bool keepBottomLevel)
{
    const VkDeviceSize alignment = scratchAlignment();
    gpu::AccelerationMemory memory;
    std::vector<uint64_t> scratch, primitives;
    auto add = [&](StructureBuild const& build) {
        memory.storage += build.sizes.accelerationStructureSize;
        scratch.push_back(AlignUp(build.sizes.buildScratchSize, alignment));
        primitives.push_back(build.range.primitiveCount);
    };
    // A structure over the device's primitive limit is not counted: the build
    // fails with the error instead.
    auto fits = [&](uint32_t primitives) {
        return gpu::BottomLevelLimitError(primitives, accelerationProperties.maxPrimitiveCount).empty();
    };
    if (!keepBottomLevel) {
        // The structures of prototypes of the same key are kept.
        std::unordered_set<gpu::PrototypeKey, gpu::PrototypeKeyHash> kept;
        for (size_t i = 0; d.keyed && i < bottomLevel.size() && i < bottomKeys.size(); ++i)
            if (!bottomRefits[i] && bottomLevel[i].handle) kept.insert(bottomKeys[i]);
        for (size_t p = 0; p < d.prototypes.size(); ++p) {
            const uint32_t primitives = d.prototypes[p].info.w;
            if (primitives == 0 || !fits(primitives) || (d.keyed && kept.contains(d.prototypeKeys[p]))) continue;
            add(prototypeBuild(d, p, false, 0));
        }
    }
    if (!(keepBottomLevel && builtParts == instanceSplit.parts)) {
        const uint32_t inactive = uint32_t(d.positions.size() / 3);
        for (auto const& part : instanceSplit.parts)
            if (fits(d.prototypes[part.prototype].info.w)) add(partBuild(d, part, inactive, 0));
    }
    if (!gpu::TopLevelLimitError(instanceSplit.entries.size(), accelerationProperties.maxInstanceCount).empty())
        return memory;
    const uint32_t entries = uint32_t(instanceSplit.entries.size());
    const StructureBuild top = topBuild(entries, false, 0);
    memory.storage += top.sizes.accelerationStructureSize;
    // The chunks' shared scratch, as buildAccelerationStructures lays it out.
    uint64_t freeBytes = 0, heapBudget = 0;
    freeDeviceMemory(&freeBytes, &heapBudget);
    const auto chunks = gpu::ChunkBuilds(scratch, primitives, gpu::ScratchCap(heapBudget));
    memory.scratch = gpu::SharedScratch(chunks, top.sizes.buildScratchSize) + alignment;
    memory.instances = uint64_t(entries) * sizeof(VkAccelerationStructureInstanceKHR);
    return memory;
}

bool VulkanDevice::Impl::buildAccelerationStructures(bool keepBottomLevel, std::string* error, bool motionMode,
                                                     bool sameInstances)
{
    GpuSceneData const& d = *data;
    // A blurring render's deforming prototypes (refit per pass).
    std::unordered_set<uint32_t> deforming;
    if (motionMode && motion.overlay)
        deforming.insert(motion.overlay->deformingPrototypes.begin(), motion.overlay->deformingPrototypes.end());
    motion.refits.clear();
    motion.boxOffsets.clear();
    destroyBuffer(motion.instances);
    destroyBuffer(motion.boxes);
    destroyBuffer(motion.scratch);
    VkDeviceSize updateScratch = 0;
    // Without the whole bottom level kept, the structures of prototypes
    // whose geometry did not change (the same key: an edit of other meshes)
    // are still kept; the others are built. Structures a blurring render
    // refits are never kept: their geometry moved.
    std::vector<AccelerationStructure> previousLevel;
    std::unordered_map<gpu::PrototypeKey, uint32_t, gpu::PrototypeKeyHash> previousOf;
    if (!keepBottomLevel) {
        previousLevel = std::move(bottomLevel);
        bottomLevel.clear();
        for (uint32_t i = 0; i < previousLevel.size(); ++i)
            if (d.keyed && i < bottomKeys.size() && !bottomRefits[i] && previousLevel[i].handle)
                previousOf.emplace(bottomKeys[i], i);
        bottomKeys.clear();
        bottomRefits.clear();
    } else if (d.keyed) {
        // The same content under new keys (geometry converted again).
        for (size_t p = 0; p < d.prototypes.size() && p < structureOfPrototype.size(); ++p)
            if (structureOfPrototype[p] < bottomKeys.size()) bottomKeys[structureOfPrototype[p]] = d.prototypeKeys[p];
    }
    keptStructures = keepBottomLevel ? uint32_t(bottomLevel.size()) : 0u;
    builtStructures = 0;
    keptTopLevel = false;
    const VkDeviceSize alignment = scratchAlignment();

    // Kept bottom levels keep their prototype map (the prototypes are part
    // of the geometry SameGeometry compares).
    if (!keepBottomLevel) structureOfPrototype.assign(d.prototypes.size(), ~0u);
    std::vector<VkAabbPositionsKHR> boxes;
    std::vector<size_t> boxOffsets(d.prototypes.size(), 0);
    for (size_t p = 0; !keepBottomLevel && p < d.prototypes.size(); ++p) {
        GpuPrototype const& proto = d.prototypes[p];
        if ((proto.info.x != kProtoSpheres && proto.info.x != kProtoCurves) || proto.info.w == 0) continue;
        boxOffsets[p] = boxes.size();
        if (gpu::HasCubicBoxes(proto)) {
            for (uint32_t s = 0; s < proto.info.w; ++s) {
                const std::array<float, 6> b = gpu::CubicBox(d, proto, s);
                boxes.push_back({b[0], b[1], b[2], b[3], b[4], b[5]});
            }
            continue;
        }
        if (proto.info.x == kProtoCurves) {
            // Each piece within its end spheres, padded for the rounding of
            // the intersector's roots.
            const size_t first = proto.info.z, vertices = first + proto.info.w;
            for (uint32_t s = 0; s < proto.info.w; ++s) {
                const uint32_t a = std::bit_cast<uint32_t>(d.spheres[first + s].x);
                float4 const& v0 = d.spheres[vertices + a];
                float4 const& v1 = d.spheres[vertices + a + 1];
                const float r = std::max(std::abs(v0.w), std::abs(v1.w));
                const float lo[3] = {std::min(v0.x, v1.x), std::min(v0.y, v1.y), std::min(v0.z, v1.z)};
                const float hi[3] = {std::max(v0.x, v1.x), std::max(v0.y, v1.y), std::max(v0.z, v1.z)};
                float scale = 0.0f;
                for (int k = 0; k < 3; ++k) scale = std::max({scale, std::abs(lo[k]), std::abs(hi[k])});
                const float pad = 1.0001f * r + 1e-6f * scale;
                boxes.push_back({lo[0] - pad, lo[1] - pad, lo[2] - pad, hi[0] + pad, hi[1] + pad, hi[2] + pad});
            }
            continue;
        }
        for (uint32_t s = 0; s < proto.info.w; ++s) {
            float4 const& sphere = d.spheres[proto.info.z + s];
            const float r = std::abs(sphere.w);
            boxes.push_back({sphere.x - r, sphere.y - r, sphere.z - r, sphere.x + r, sphere.y + r, sphere.z + r});
        }
    }
    // A failed allocation (the device out of memory) fails the build, which
    // renders the scene on the CPU, instead of building from null buffers.
    Buffer boxBuffer, partIndexBuffer, instanceBuffer;
    auto failed = [&](const char* what) {
        destroyBuffer(boxBuffer);
        destroyBuffer(partIndexBuffer);
        destroyBuffer(instanceBuffer);
        // Nothing of a failed build is kept (some structures were created
        // but never built): the next build starts afresh.
        for (auto& structure : previousLevel) destroyStructure(structure);
        for (auto& structure : bottomLevel) destroyStructure(structure);
        for (auto& structure : partLevel) destroyStructure(structure);
        destroyStructure(topLevel);
        bottomLevel.clear();
        bottomKeys.clear();
        bottomRefits.clear();
        partLevel.clear();
        builtParts.clear();
        motion.refits.clear();
        if (error && what) *error = what;
        return false;
    };
    if (!createBuffer(boxes.size() * sizeof(VkAabbPositionsKHR),
                      VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, &boxBuffer))
        return failed("cannot allocate the spheres' bounding boxes");
    if (!boxes.empty()) std::memcpy(boxBuffer.mapped, boxes.data(), boxes.size() * sizeof(VkAabbPositionsKHR));
    // Deforming sphere prototypes keep their boxes, rewritten per pass.
    if (!deforming.empty()) {
        std::vector<VkAabbPositionsKHR> kept;
        for (size_t p = 0; p < d.prototypes.size(); ++p) {
            GpuPrototype const& proto = d.prototypes[p];
            if (proto.info.x != kProtoSpheres || proto.info.w == 0 || !deforming.contains(uint32_t(p))) continue;
            motion.boxOffsets[uint32_t(p)] = kept.size();
            kept.insert(kept.end(), boxes.begin() + ptrdiff_t(boxOffsets[p]),
                        boxes.begin() + ptrdiff_t(boxOffsets[p] + proto.info.w));
        }
        if (!kept.empty()) {
            if (!createBuffer(kept.size() * sizeof(VkAabbPositionsKHR),
                              VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, &motion.boxes))
                return failed("cannot allocate the moving spheres' bounding boxes");
            std::memcpy(motion.boxes.mapped, kept.data(), kept.size() * sizeof(VkAabbPositionsKHR));
        }
    }

    // The structures to build are described first and allocated once the
    // memory they need is known to fit. `targets`: each build's structure,
    // in partLevel (a split part) or bottomLevel.
    std::vector<StructureBuild> builds;
    std::vector<std::pair<bool, uint32_t>> targets;
    builds.reserve(d.prototypes.size());
    for (size_t p = 0; !keepBottomLevel && p < d.prototypes.size(); ++p) {
        GpuPrototype const& proto = d.prototypes[p];
        if (proto.info.w == 0) continue;
        const bool refits = deforming.contains(uint32_t(p));
        const gpu::PrototypeKey key = d.keyed ? d.prototypeKeys[p] : gpu::PrototypeKey{};
        if (!refits) {
            if (auto kept = previousOf.find(key); kept != previousOf.end()) {
                structureOfPrototype[p] = uint32_t(bottomLevel.size());
                bottomLevel.push_back(previousLevel[kept->second]);
                bottomKeys.push_back(key);
                bottomRefits.push_back(false);
                previousLevel[kept->second] = {};
                previousOf.erase(kept);
                ++keptStructures;
                continue;
            }
        }
        // Past the device's primitive limit a build reads out of bounds.
        const std::string tooLarge = gpu::BottomLevelLimitError(proto.info.w, accelerationProperties.maxPrimitiveCount);
        if (!tooLarge.empty()) return failed(tooLarge.c_str());
        VkDeviceAddress boxAddress = boxBuffer.address + boxOffsets[p] * sizeof(VkAabbPositionsKHR);
        if (auto kept = motion.boxOffsets.find(uint32_t(p)); kept != motion.boxOffsets.end())
            boxAddress = motion.boxes.address + kept->second * sizeof(VkAabbPositionsKHR);
        StructureBuild build = prototypeBuild(d, p, refits, boxAddress);
        if (refits) {
            Motion::Refit refit;
            refit.structure = uint32_t(bottomLevel.size());
            refit.geometry = build.geometry;
            refit.primitives = build.range.primitiveCount;
            refit.scratchOffset = updateScratch;
            updateScratch += AlignUp(build.sizes.updateScratchSize, alignment);
            motion.refits.push_back(refit);
        }
        structureOfPrototype[p] = uint32_t(bottomLevel.size());
        targets.push_back({false, uint32_t(bottomLevel.size())});
        bottomLevel.push_back({}); // allocated below
        bottomKeys.push_back(key);
        bottomRefits.push_back(refits);
        builds.push_back(build);
        ++builtStructures;
    }
    // Structures of prototypes the scene no longer has (or whose geometry
    // changed) go before the new ones are allocated: the peak is then the
    // new scene's structures, not both scenes'.
    for (auto& structure : previousLevel) destroyStructure(structure);

    // The parts of split instances (gpu/instance_split.h): every triangle of
    // the prototype in place, the other parts' on the inactive vertex after
    // the last position. Kept with the bottom level while the parts are the
    // same.
    auto const& opacitySplit = instanceSplit;
    const bool keepParts = keepBottomLevel && builtParts == opacitySplit.parts;
    if (!keepParts) {
        for (auto& structure : partLevel) destroyStructure(structure);
        partLevel.clear();
        builtParts.clear();
        std::vector<uint32_t> partIndices;
        std::vector<size_t> partOffsets;
        const uint32_t inactive = uint32_t(d.positions.size() / 3);
        for (auto const& part : opacitySplit.parts) {
            partOffsets.push_back(partIndices.size());
            gpu::AppendPartIndices(d, part, inactive - d.prototypes[part.prototype].info.y, partIndices);
        }
        if (!partIndices.empty()) {
            if (!createBuffer(partIndices.size() * sizeof(uint32_t),
                              VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, &partIndexBuffer))
                return failed("cannot allocate the split instances' indices");
            std::memcpy(partIndexBuffer.mapped, partIndices.data(), partIndices.size() * sizeof(uint32_t));
        }
        for (size_t i = 0; i < opacitySplit.parts.size(); ++i) {
            const std::string tooLarge = gpu::BottomLevelLimitError(
                d.prototypes[opacitySplit.parts[i].prototype].info.w, accelerationProperties.maxPrimitiveCount);
            if (!tooLarge.empty()) return failed(tooLarge.c_str());
            targets.push_back({true, uint32_t(partLevel.size())});
            partLevel.push_back({}); // allocated below
            builds.push_back(partBuild(d, opacitySplit.parts[i], inactive,
                                       partIndexBuffer.address + VkDeviceSize(partOffsets[i]) * 4));
        }
        builtParts = opacitySplit.parts;
    }

    // Top level: one instance per placement, in instance-table order, then
    // the other parts of split instances.
    // The device's instance limit, before the top level's sizes are asked
    // for (as the primitive limit is before each bottom level's).
    const std::string overLimit =
        gpu::TopLevelLimitError(instanceSplit.entries.size(), accelerationProperties.maxInstanceCount);
    if (!overLimit.empty()) return failed(overLimit.c_str());
    const uint32_t entries = uint32_t(instanceSplit.entries.size());
    // The instance records, over the bottom levels' addresses.
    auto writeInstanceRecords = [&](VkAccelerationStructureInstanceKHR* instances) {
        for (size_t i = 0; i < entries; ++i) {
            gpu::InstanceSplit::Entry const& entry = instanceSplit.entries[i];
            VkAccelerationStructureInstanceKHR instance{};
            std::memcpy(instance.transform.matrix, d.instanceTransforms[entry.record].data(),
                        sizeof(instance.transform.matrix));
            instance.instanceCustomIndex = uint32_t(i);
            instance.mask = entry.opaque ? kMaskOpaque : kMaskNonOpaque;
            if ((d.instances[entry.record].info.y & kInstanceShadowCatcher) != 0u) instance.mask *= kMaskCatchers;
            instance.instanceShaderBindingTableRecordOffset = 0;
            if (entry.culling == gpu::InstanceSplit::Culling::Hardware) {
                instance.flags = FacingFlags(entry.reversed);
            } else {
                instance.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
                // prism:geometry:honorDoubleSided in the shader: the trace skips
                // culled back faces itself (gpu_culled_triangle), so their
                // triangles must reach it.
                if (entry.culling == gpu::InstanceSplit::Culling::Shader)
                    instance.flags |= VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR;
            }
            instance.accelerationStructureReference = entry.part != gpu::InstanceSplit::kNone
                ? partLevel[entry.part].address
                : bottomLevel[structureOfPrototype[d.instances[entry.record].info.x]].address;
            instances[i] = instance;
        }
    };
    // The same instances over the same structures (an edit of lights only)
    // keep the top level: it would be built the same, and nothing is
    // allocated. Otherwise the old top level goes before the new
    // structures are counted and allocated.
    if (sameInstances && keepBottomLevel && keepParts && !motionMode && builds.empty() && topLevelMirrored &&
        topLevel.handle) {
        destroyBuffer(boxBuffer);
        destroyBuffer(partIndexBuffer);
        keptTopLevel = true;
        ++totalTopLevelKept;
        return true;
    }
    destroyStructure(topLevel);
    topLevelMirrored = false;
    StructureBuild top = topBuild(entries, motionMode, 0);
    uint64_t freeBytes = 0, heapBudget = 0;
    const bool budgetKnown = freeDeviceMemory(&freeBytes, &heapBudget);
    // The bottom levels build in chunks (gpu::ChunkBuilds), one submission
    // each: a chunk's builds share one scratch buffer of at most
    // gpu::ScratchCap, each at its own offset, and the next chunk, then the top
    // level in a submission of its own, reuse it. Short submissions and a small
    // scratch buffer, instead of every build's scratch in one long submission.
    std::vector<uint64_t> buildScratch, buildPrimitives;
    for (StructureBuild const& build : builds) {
        buildScratch.push_back(AlignUp(build.sizes.buildScratchSize, alignment));
        buildPrimitives.push_back(build.range.primitiveCount);
    }
    const std::vector<gpu::BuildChunk> chunks =
        gpu::ChunkBuilds(buildScratch, buildPrimitives, gpu::ScratchCap(heapBudget));
    for (gpu::BuildChunk const& chunk : chunks) {
        VkDeviceSize offset = 0;
        for (size_t i = chunk.begin; i < chunk.end; ++i) {
            builds[i].scratchOffset = offset;
            offset += buildScratch[i];
        }
    }
    top.scratchOffset = 0;
    const VkDeviceSize scratchSize = gpu::SharedScratch(chunks, top.sizes.buildScratchSize);
    const VkDeviceSize topUpdateScratch = updateScratch;
    if (motionMode) updateScratch += std::max(top.sizes.updateScratchSize, top.sizes.buildScratchSize);

    // What the build allocates in device-local memory, against what is free.
    gpu::AccelerationMemory need;
    for (StructureBuild const& build : builds) need.storage += build.sizes.accelerationStructureSize;
    need.storage += top.sizes.accelerationStructureSize;
    // Offsets are aligned relative to an aligned base inside the allocations.
    need.scratch = scratchSize + alignment + (motionMode ? updateScratch + alignment : 0);
    // Counted although the instance records are host-visible: on a device
    // whose host-visible memory is device-local (ReBAR) they take it too.
    need.instances = uint64_t(entries) * sizeof(VkAccelerationStructureInstanceKHR);
    if (gpu::GpuVerbose())
        std::cerr << std::format("PrismRT Vulkan: acceleration structures need {} ({} structures, {} scratch, "
                                 "{} instances), {} free; {} bottom-level builds in {} submissions, then the "
                                 "top level\n",
                                 gpu::MemorySize(need.total()), gpu::MemorySize(need.storage),
                                 gpu::MemorySize(need.scratch), gpu::MemorySize(need.instances),
                                 budgetKnown ? gpu::MemorySize(freeBytes) : std::string("unknown"), builds.size(),
                                 chunks.size());
    if (budgetKnown) {
        std::string tight;
        const bool fits = makeRoom([&] {
            (void)freeDeviceMemory(&freeBytes);
            tight = gpu::AccelerationMemoryError(need, freeBytes);
            return tight.empty();
        });
        if (!fits) return failed(tight.c_str());
    }

    auto allocate = [&](StructureBuild& build, VkAccelerationStructureTypeKHR type, AccelerationStructure& structure) {
        if (!createBuffer(build.sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR,
                          &structure.storage, false))
            return false;
        VkAccelerationStructureCreateInfoKHR create{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        create.buffer = structure.storage.buffer;
        create.size = build.sizes.accelerationStructureSize;
        create.type = type;
        createAccelerationStructure(device, &create, nullptr, &structure.handle);
        build.info.dstAccelerationStructure = structure.handle;
        return true;
    };
    for (size_t i = 0; i < builds.size(); ++i) {
        auto const [part, index] = targets[i];
        AccelerationStructure& structure = part ? partLevel[index] : bottomLevel[index];
        if (!allocate(builds[i], VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, structure))
            return failed("cannot allocate acceleration structure memory");
        VkAccelerationStructureDeviceAddressInfoKHR addressInfo{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        addressInfo.accelerationStructure = structure.handle;
        structure.address = getStructureAddress(device, &addressInfo);
    }
    if (!createBuffer(size_t(entries) * sizeof(VkAccelerationStructureInstanceKHR),
                      VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, &instanceBuffer))
        return failed("cannot allocate the acceleration structure's instances");
    writeInstanceRecords(static_cast<VkAccelerationStructureInstanceKHR*>(instanceBuffer.mapped));
    top.geometry.geometry.instances.data.deviceAddress = instanceBuffer.address;
    if (!allocate(top, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, topLevel))
        return failed("cannot allocate acceleration structure memory");
    if (motionMode) {
        motion.top = top.geometry;
        motion.topCount = entries;
        motion.topScratchOffset = topUpdateScratch;
        if (!createBuffer(updateScratch + alignment, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &motion.scratch, false))
            return failed("cannot allocate the acceleration structure update scratch memory");
    }

    Buffer scratch;
    // Offsets are aligned relative to an aligned base inside the allocation.
    if (!createBuffer(scratchSize + alignment, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &scratch, false))
        return failed("cannot allocate acceleration structure scratch memory");
    const VkDeviceAddress scratchBase = AlignUp(scratch.address, alignment);
    // Each submission starts after the builds submitted before: their writes
    // of the scratch it reuses, and of the bottom levels the top level reads.
    auto afterEarlierBuilds = [&](VkCommandBuffer commands) {
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        barrier.dstAccessMask =
            VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &barrier, 0, nullptr, 0,
                             nullptr);
    };
    bool ok = true;
    std::vector<VkAccelerationStructureBuildGeometryInfoKHR> infos;
    std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> ranges;
    for (size_t c = 0; ok && c < chunks.size(); ++c) {
        infos.clear();
        ranges.clear();
        for (size_t i = chunks[c].begin; i < chunks[c].end; ++i) {
            StructureBuild& build = builds[i];
            build.info.pGeometries = &build.geometry;
            build.info.scratchData.deviceAddress = scratchBase + build.scratchOffset;
            infos.push_back(build.info);
            ranges.push_back(&build.range);
        }
        VkCommandBuffer commands = beginCommands();
        afterEarlierBuilds(commands);
        cmdBuild(commands, uint32_t(infos.size()), infos.data(), ranges.data());
        ok = submit(commands, error);
    }
    if (ok) {
        VkCommandBuffer commands = beginCommands();
        afterEarlierBuilds(commands);
        top.info.pGeometries = &top.geometry;
        top.info.scratchData.deviceAddress = scratchBase + top.scratchOffset;
        const VkAccelerationStructureBuildRangeInfoKHR* topRange = &top.range;
        cmdBuild(commands, 1, &top.info, &topRange);
        ok = submit(commands, error);
    }
    // submit's error stays; after a fence timeout the submission may still
    // use the scratch and what failed() would free, which then stay allocated.
    if (!ok && hung.load()) return false;
    destroyBuffer(scratch);
    if (!ok) return failed(nullptr);
    if (motionMode) motion.instances = instanceBuffer;
    else destroyBuffer(instanceBuffer);
    destroyBuffer(boxBuffer);
    destroyBuffer(partIndexBuffer);
    VkAccelerationStructureDeviceAddressInfoKHR addressInfo{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
    addressInfo.accelerationStructure = topLevel.handle;
    topLevel.address = getStructureAddress(device, &addressInfo);
    ++totalTopLevelBuilt;
    // A blurring render updates its top level per pass: only a static one
    // can be kept by the next build.
    if (!motionMode) topLevelMirrored = true;
    return ok;
}

void VulkanDevice::Impl::releaseMotion()
{
    motion.overlay.reset();
    motion.bound = false;
    motion.placed = false;
    motion.updates = 0;
    motion.refits.clear();
    motion.boxOffsets.clear();
    destroyBuffer(motion.instances);
    destroyBuffer(motion.boxes);
    destroyBuffer(motion.scratch);
    destroyBuffer(motion.staging);
}

void VulkanDevice::Impl::writeEntries(int slot, VkDeviceSize offset, const void* bytes, size_t size,
                                      std::vector<std::pair<int, VkBufferCopy>>& copies, std::vector<uint8_t>& staged)
{
    if (!size) return;
    Buffer& buffer = buffers[slot];
    if (offset + size > buffer.size) return;
    if (buffer.mapped) {
        std::memcpy(static_cast<uint8_t*>(buffer.mapped) + offset, bytes, size);
        return;
    }
    const VkDeviceSize from = (VkDeviceSize(staged.size()) + 15) & ~VkDeviceSize(15);
    staged.resize(size_t(from) + size);
    std::memcpy(staged.data() + from, bytes, size);
    copies.push_back({slot, VkBufferCopy{from, offset, VkDeviceSize(size)}});
}

bool VulkanDevice::Impl::setInstant(SceneManager& scene, std::shared_ptr<const prism::motion::Layer> const& layer,
                                    double time, std::string* error)
{
    if (unusable(error)) return false;
    GpuSceneData const& d = *data;
    auto bindSlots = [&](std::vector<LightRecord> const& lights, std::vector<float4> const& alias,
                         std::vector<GpuMaterial> const& materials, std::vector<GpuInstance> const& instances,
                         std::vector<uint32_t> const& primitiveMaterials) {
        bool allocated = upload(kSlotLights, lights.data(), lights.size() * sizeof(LightRecord));
        allocated &= upload(kSlotLightAlias, alias.data(), alias.size() * sizeof(float4));
        allocated &= upload(kSlotMaterials, materials.data(), materials.size() * sizeof(GpuMaterial));
        allocated &= upload(kSlotInstances, instances.data(), instances.size() * sizeof(GpuInstance));
        allocated &= upload(kSlotPrimitiveMaterials, primitiveMaterials.data(),
                            primitiveMaterials.size() * sizeof(uint32_t));
        if (!allocated) {
            if (error) *error = "cannot allocate the scene's buffers";
            return false;
        }
        return flushUploads(error);
    };
    if (!layer) {
        // Motion blur off: the static scene again (its light data, the
        // deformed prototypes' geometry, structures without updates).
        if (!motion.bound) return true;
        // The instants wrote the buffers: the next scene build uploads them.
        buffersMirrored = false;
        std::vector<std::pair<int, VkBufferCopy>> copies;
        std::vector<uint8_t> staged;
        for (uint32_t p : motion.overlay->deformingPrototypes) {
            GpuPrototype const& proto = d.prototypes[p];
            if (proto.info.x == kProtoSpheres) {
                writeEntries(kSlotSpheres, VkDeviceSize(proto.info.z) * sizeof(float4), &d.spheres[proto.info.z],
                             proto.info.w * sizeof(float4), copies, staged);
                continue;
            }
            // The prototype's vertices, and the normals and tangents it stores.
            const size_t count = proto.attributes.w;
            writeEntries(kSlotPositions, VkDeviceSize(proto.info.y) * 12, &d.positions[3 * size_t(proto.info.y)],
                         count * 12, copies, staged);
            if (proto.attributes.x != kAttributeAbsent)
                writeEntries(kSlotNormals, VkDeviceSize(proto.attributes.x) * 12,
                             &d.normals[3 * size_t(proto.attributes.x)], count * 12, copies, staged);
            if (proto.attributes.z != kAttributeAbsent)
                writeEntries(kSlotTangents, VkDeviceSize(proto.attributes.z) * 16,
                             &d.tangents[4 * size_t(proto.attributes.z)], count * 16, copies, staged);
        }
        releaseMotion();
        if (!copies.empty()) {
            if (!createBuffer(staged.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &motion.staging)) {
                if (error) *error = "cannot allocate the motion staging buffer";
                return false;
            }
            std::memcpy(motion.staging.mapped, staged.data(), staged.size());
            VkCommandBuffer commands = beginCommands();
            for (auto const& [slot, region] : copies)
                vkCmdCopyBuffer(commands, motion.staging.buffer, buffers[slot].buffer, 1, &region);
            if (!submit(commands, error)) return false;
            destroyBuffer(motion.staging);
        }
        planInstanceSplit(d, false);
        if (!bindSlots(d.lights, d.lightAlias, d.materials, gpu::TracedInstances(d.instances, instanceSplit),
                       d.primitiveMaterials))
            return false;
        if (!buildAccelerationStructures(false, error)) return false;
        return writeDescriptors(error);
    }
    if (!motion.overlay || motion.overlay->layer() != layer) {
        if (motion.bound) {
            // Another shutter: back to the static scene first.
            if (!setInstant(scene, nullptr, 0.0, error)) return false;
        }
        auto const start = Clock::now();
        motion.overlay = std::make_unique<gpu::GpuMotion>(scene, d, layer);
        if (gpu::GpuVerbose())
            std::cerr << std::format("PrismRT Vulkan: motion blur overlay in {:.3f} s ({} deforming prototypes)\n",
                                     SecondsSince(start), motion.overlay->deformingPrototypes.size());
    }
    // The overlay's slots and instants write the buffers and the top level.
    buffersMirrored = false;
    topLevelMirrored = false;
    if (!motion.bound) {
        gpu::GpuMotion const& o = *motion.overlay;
        planInstanceSplit(d, true);
        if (!bindSlots(o.lights, o.lightAlias, o.materials, gpu::TracedInstances(o.instances, instanceSplit),
                       o.primitiveMaterials))
            return false;
        if (!buildAccelerationStructures(false, error, true)) return false;
        if (!writeDescriptors(error)) return false;
        motion.bound = true;
        motion.placed = false;
        motion.updates = 0;
    }
    if (motion.placed && motion.time == time) return true;
    gpu::GpuInstant instant;
    motion.overlay->at(time, instant);
    std::vector<std::pair<int, VkBufferCopy>> copies;
    std::vector<uint8_t> staged;
    for (auto const& entry : instant.instances) {
        // A split instance's other top-level entries move with it.
        if (entry.index >= instanceSplit.extraCount.size()) continue;
        const uint32_t count = 1u + instanceSplit.extraCount[entry.index];
        for (uint32_t k = 0; k < count; ++k) {
            const uint32_t index = k == 0 ? uint32_t(entry.index) : instanceSplit.extraFirst[entry.index] + k - 1u;
            const GpuInstance record = gpu::TracedRecord(entry.record, instanceSplit.entries[index]);
            writeEntries(kSlotInstances, VkDeviceSize(index) * sizeof(GpuInstance), &record, sizeof(GpuInstance),
                         copies, staged);
            auto* top = static_cast<VkAccelerationStructureInstanceKHR*>(motion.instances.mapped);
            if (top && index < motion.topCount)
                std::memcpy(top[index].transform.matrix, entry.transform.data(), sizeof(top[index].transform.matrix));
        }
    }
    for (auto const& [index, record] : instant.lights)
        writeEntries(kSlotLights, VkDeviceSize(index) * sizeof(LightRecord), &record, sizeof(LightRecord), copies, staged);
    for (auto const& [index, entry] : instant.lightAlias)
        writeEntries(kSlotLightAlias, VkDeviceSize(index) * sizeof(float4), &entry, sizeof(float4), copies, staged);
    for (auto const& run : instant.densities)
        writeEntries(kSlotPrimitiveMaterials, VkDeviceSize(run.first) * 4, run.values.data(), run.values.size() * 4,
                     copies, staged);
    for (auto const& v : instant.vertices) {
        writeEntries(kSlotPositions, VkDeviceSize(v.first) * 12, v.positions.data(), v.positions.size() * 4, copies, staged);
        // Normals and tangents where the prototype stores them, at most its vertices'.
        GpuPrototype const& proto = d.prototypes[v.prototype];
        if (proto.attributes.x != kAttributeAbsent)
            writeEntries(kSlotNormals, VkDeviceSize(proto.attributes.x) * 12, v.normals.data(),
                         std::min<size_t>(v.normals.size(), 3 * size_t(proto.attributes.w)) * 4, copies, staged);
        if (proto.attributes.z != kAttributeAbsent)
            writeEntries(kSlotTangents, VkDeviceSize(proto.attributes.z) * 16, v.tangents.data(),
                         std::min<size_t>(v.tangents.size(), 4 * size_t(proto.attributes.w)) * 4, copies, staged);
    }
    for (auto const& s : instant.spheres) {
        writeEntries(kSlotSpheres, VkDeviceSize(s.first) * sizeof(float4), s.spheres.data(),
                     s.spheres.size() * sizeof(float4), copies, staged);
        auto offset = motion.boxOffsets.find(s.prototype);
        if (offset == motion.boxOffsets.end() || !motion.boxes.mapped) continue;
        auto* boxes = static_cast<VkAabbPositionsKHR*>(motion.boxes.mapped) + offset->second;
        for (size_t i = 0; i < s.spheres.size(); ++i) {
            float4 const& c = s.spheres[i];
            const float r = std::abs(c.w);
            boxes[i] = {c.x - r, c.y - r, c.z - r, c.x + r, c.y + r, c.z + r};
        }
    }
    VkCommandBuffer commands = beginCommands();
    if (!copies.empty()) {
        if (motion.staging.size < staged.size()) {
            destroyBuffer(motion.staging);
            if (!createBuffer(staged.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &motion.staging)) {
                vkFreeCommandBuffers(device, commandPool, 1, &commands);
                if (error) *error = "cannot allocate the motion staging buffer";
                return false;
            }
        }
        std::memcpy(motion.staging.mapped, staged.data(), staged.size());
        for (auto const& [slot, region] : copies)
            vkCmdCopyBuffer(commands, motion.staging.buffer, buffers[slot].buffer, 1, &region);
    }
    // The copies (and the host writes) before the refits and the kernels.
    VkMemoryBarrier written{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    written.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT;
    written.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                         1, &written, 0, nullptr, 0, nullptr);
    const VkDeviceSize scratchAlignment =
        std::max<VkDeviceSize>(accelerationProperties.minAccelerationStructureScratchOffsetAlignment, 256);
    const VkDeviceSize scratchBase = (motion.scratch.address + scratchAlignment - 1) / scratchAlignment * scratchAlignment;
    const bool deforms = !instant.vertices.empty() || !instant.spheres.empty();
    if (deforms && !motion.refits.empty()) {
        std::vector<VkAccelerationStructureBuildGeometryInfoKHR> infos(motion.refits.size(),
            VkAccelerationStructureBuildGeometryInfoKHR{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR});
        std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges(motion.refits.size());
        std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> rangePointers(motion.refits.size());
        for (size_t i = 0; i < motion.refits.size(); ++i) {
            Motion::Refit const& refit = motion.refits[i];
            VkAccelerationStructureBuildGeometryInfoKHR& info = infos[i];
            info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
            info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
                         VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
            info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
            info.srcAccelerationStructure = bottomLevel[refit.structure].handle;
            info.dstAccelerationStructure = bottomLevel[refit.structure].handle;
            info.geometryCount = 1;
            info.pGeometries = &refit.geometry;
            info.scratchData.deviceAddress = scratchBase + refit.scratchOffset;
            ranges[i] = {};
            ranges[i].primitiveCount = refit.primitives;
            rangePointers[i] = &ranges[i];
        }
        cmdBuild(commands, uint32_t(infos.size()), infos.data(), rangePointers.data());
        VkMemoryBarrier refitted{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        refitted.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        refitted.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &refitted, 0, nullptr, 0,
                             nullptr);
    }
    if (deforms || !instant.instances.empty()) {
        // The top level: updated, or rebuilt every kTopLevelRebuild passes
        // (updates keep the first build's hierarchy, which degrades as
        // instances travel).
        const bool rebuild = ++motion.updates >= kTopLevelRebuild;
        if (rebuild) motion.updates = 0;
        VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
                     VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
        info.mode = rebuild ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR : VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
        info.srcAccelerationStructure = rebuild ? VK_NULL_HANDLE : topLevel.handle;
        info.dstAccelerationStructure = topLevel.handle;
        info.geometryCount = 1;
        info.pGeometries = &motion.top;
        info.scratchData.deviceAddress = scratchBase + motion.topScratchOffset;
        VkAccelerationStructureBuildRangeInfoKHR range{};
        range.primitiveCount = motion.topCount;
        const VkAccelerationStructureBuildRangeInfoKHR* rangePointer = &range;
        cmdBuild(commands, 1, &info, &rangePointer);
    }
    VkMemoryBarrier built{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    built.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_TRANSFER_WRITE_BIT;
    built.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &built, 0, nullptr, 0, nullptr);
    if (!submit(commands, error)) return false;
    motion.time = time;
    motion.placed = true;
    return true;
}

} // namespace prism::device
