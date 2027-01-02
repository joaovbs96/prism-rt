#pragma once

// The top-level entries of the GPU instances, which may split an instance by
// the class of its triangles:
// - opacity: triangles whose materials always block shadow rays go in the
//   opaque instance mask (a shadow ray ends at its first hit there), the
//   others (cutouts) in the non-opaque mask (the shadow walk tests their
//   opacity). Otherwise an instance with one cutout material is non-opaque as
//   a whole and every shadow ray that reaches it walks its hits.
// - culling (prism:geometry:honorDoubleSided): triangles that cull their back faces
//   are culled by the traversal hardware, the others are not. Otherwise an
//   instance with one culled triangle sends every candidate triangle to the
//   shader, which culls them itself.
// Every entry traces a copy of the same instance record, with the shader's
// culling flag cleared where the hardware culls or nothing is culled.
//
// A part's bottom-level structure keeps every triangle of the prototype at its
// index; the other parts' triangles are made inactive (all three corners on a
// vertex whose coordinates are NaN, which acceleration structure builds
// skip). Primitive indices, the per-primitive material tables and the
// shader's view of the prototype stay those of the whole mesh.
//
// Pure host code over GpuSceneData, so the plan is testable without a device.

#include "gpu_scene.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

namespace prism::device::gpu {

// Whether a material always blocks shadow rays (thin walls let them through
// weighted by their transmission).
inline bool AlwaysBlocksShadows(GpuMaterial const& m)
{
    if (m.info.x == kMaterialMdl)
        return (m.info.w & kMaterialConstantCutout) != 0u && m.params.w >= 1.0f &&
               (m.info.w & kMaterialThinWall) == 0u;
    if (m.info.x == kMaterialFallback) return m.params.x >= 1.0f && (m.info.w & kMaterialPrimvarOpacity) == 0u;
    return true; // built-in materials and invalid MDL materials are opaque
}

// How the shader decides a triangle's front face, against the object-space
// test the traversal hardware applies. The shader takes the geometric normal
// cross(p1 - p0, p2 - p0) through the instance's normal matrix (and its
// orientation flip) and compares it with the world ray direction: that is the
// object-space comparison times one factor when the normal matrix is the
// inverse transpose of the instance transform up to a scale. Returns whether
// the factor is negative (the shader's front face is the object-space back
// face), or nothing when the two tests are not equivalent.
inline std::optional<bool> ShaderFacingReversed(GpuSceneData const& d, uint32_t record)
{
    GpuInstance const& instance = d.instances[record];
    auto const& t = d.instanceTransforms[record]; // row-major 3x4, object to world
    double q[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    double sign = 1.0;
    if ((instance.info.y & kInstancePlacement) != 0u) {
        for (int k = 0; k < 3; ++k) {
            q[k][0] = instance.normalColumns[k].x;
            q[k][1] = instance.normalColumns[k].y;
            q[k][2] = instance.normalColumns[k].z;
        }
        if ((instance.info.y & kInstanceFlip) != 0u) sign = -1.0;
    }
    // b = sign * L^T Q, with L the transform's linear part and Q the matrix
    // the shader applies to the normal.
    double b[3][3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            double sum = 0.0;
            for (int k = 0; k < 3; ++k) sum += double(t[size_t(k * 4 + i)]) * q[k][j];
            b[i][j] = sign * sum;
        }
    const double c = (b[0][0] + b[1][1] + b[2][2]) / 3.0;
    if (!(std::abs(c) > 1e-12)) return std::nullopt;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            if (std::abs(b[i][j] - (i == j ? c : 0.0)) > 1e-3 * std::abs(c)) return std::nullopt;
    return c < 0.0;
}

struct SplitOptions {
    bool opacity = false;   // split by opacity class
    bool culling = false;   // cull back faces in hardware, split by cull class
    // Prototypes whose bottom-level structures are refitted in place: their
    // instances stay whole.
    std::unordered_set<uint32_t> wholePrototypes;
};

struct InstanceSplit {
    static constexpr uint32_t kNone = ~0u;
    // A bottom-level structure over some triangles of a prototype.
    struct Part {
        uint32_t prototype = 0;
        std::vector<uint8_t> active; // per triangle of the prototype: 1 when it belongs to the part
        bool operator==(Part const&) const = default;
    };
    enum class Culling : uint8_t {
        None,      // no triangle culls its back faces
        Hardware,  // every triangle does, culled by the traversal
        Shader,    // some do: every candidate goes to the shader (gpu_culled_triangle)
    };
    struct Entry {
        uint32_t record = 0;
        uint32_t part = kNone;       // kNone: the prototype's whole structure
        bool opaque = false;         // in the opaque instance mask
        Culling culling = Culling::None;
        bool reversed = false;       // Hardware: the shader's front face is the object-space back face
        bool operator==(Entry const&) const = default;
    };
    // Distinct parts (instances with equal materials share them).
    std::vector<Part> parts;
    // Top-level entries: one per instance record, in record order, then the
    // other parts of split records (a record's extra entries are adjacent).
    std::vector<Entry> entries;
    // Per record: the index of its first extra entry (kNone: none) and their count.
    std::vector<uint32_t> extraFirst, extraCount;

    size_t splitRecords() const
    {
        size_t count = 0;
        for (uint32_t extra : extraCount) count += extra != 0;
        return count;
    }
};

inline InstanceSplit PlanInstanceSplit(GpuSceneData const& d, SplitOptions const& options)
{
    using Culling = InstanceSplit::Culling;
    InstanceSplit split;
    const size_t records = d.instances.size();
    split.entries.resize(records);
    split.extraFirst.assign(records, InstanceSplit::kNone);
    split.extraCount.assign(records, 0);
    std::vector<InstanceSplit::Entry> extras;
    std::map<std::pair<uint32_t, std::vector<uint8_t>>, uint32_t> known;
    auto part = [&](uint32_t prototype, std::vector<uint8_t> const& active) {
        auto [found, inserted] = known.emplace(std::make_pair(prototype, active), uint32_t(split.parts.size()));
        if (inserted) split.parts.push_back({prototype, active});
        return found->second;
    };
    // The triangle classes of an instance depend only on its prototype, its
    // material table and which tests split it: records of equal keys (a
    // prototype's instances with the same materials) classify once.
    struct Classes {
        uint32_t present = 0;             // bit c: some triangle has class c
        std::array<uint32_t, 4> parts{};  // per class, when several are present
    };
    std::map<std::tuple<uint32_t, uint32_t, bool, bool>, Classes> classified;
    std::vector<uint8_t> classes, active;
    for (uint32_t i = 0; i < records; ++i) {
        GpuInstance const& instance = d.instances[i];
        const bool opaque = (instance.info.y & kInstanceOpaque) != 0u;
        const bool culls = (instance.info.y & kInstanceCullBackFaces) != 0u;
        const InstanceSplit::Entry whole{i, InstanceSplit::kNone, opaque, culls ? Culling::Shader : Culling::None,
                                         false};
        split.entries[i] = whole;
        GpuPrototype const& prototype = d.prototypes[instance.info.x];
        const uint32_t triangles = prototype.info.w;
        if (prototype.info.x != kProtoTriangles || triangles == 0 ||
            options.wholePrototypes.contains(instance.info.x))
            continue;
        const bool byOpacity = options.opacity && !opaque && !(d.shadowLinks && instance.links.y != ~0u);
        std::optional<bool> reversed;
        if (options.culling && culls) reversed = ShaderFacingReversed(d, i);
        const bool byCulling = reversed.has_value();
        if (!byOpacity && !byCulling) continue;
        // Class bits: 1 blocks shadow rays, 2 culls back faces.
        auto [known, fresh] =
            classified.try_emplace(std::make_tuple(instance.info.x, instance.info.z, byOpacity, byCulling));
        Classes& kind = known->second;
        if (fresh) {
            classes.assign(triangles, 0);
            for (uint32_t p = 0; p < triangles; ++p) {
                const uint32_t entry = d.primitiveMaterials[instance.info.z + p];
                uint8_t c = 0;
                if (byOpacity && AlwaysBlocksShadows(d.materials[entry & kPrimitiveMaterialMask])) c |= 1;
                if (byCulling && (entry & kPrimitiveCullBackFace) != 0u) c |= 2;
                classes[p] = c;
                kind.present |= 1u << c;
            }
            if ((kind.present & (kind.present - 1)) != 0)
                for (uint8_t c : {uint8_t(1), uint8_t(0), uint8_t(3), uint8_t(2)}) {
                    if ((kind.present & (1u << c)) == 0) continue;
                    active.assign(triangles, 0);
                    for (uint32_t p = 0; p < triangles; ++p) active[p] = classes[p] == c ? 1 : 0;
                    kind.parts[c] = part(instance.info.x, active);
                }
        }
        const uint32_t present = kind.present;
        auto entryOf = [&](uint8_t c) {
            const bool hardware = byCulling && (c & 2) != 0;
            return InstanceSplit::Entry{i, InstanceSplit::kNone, byOpacity ? (c & 1) != 0 : opaque,
                                        byCulling ? (hardware ? Culling::Hardware : Culling::None) : whole.culling,
                                        hardware && *reversed};
        };
        // One class: the whole structure, with that class's mask and culling.
        if ((present & (present - 1)) == 0) {
            for (uint8_t c = 0; c < 4; ++c)
                if (present == 1u << c) split.entries[i] = entryOf(c);
            continue;
        }
        // Blocking classes first: the record's own entry is a blocking part.
        bool first = true;
        for (uint8_t c : {uint8_t(1), uint8_t(0), uint8_t(3), uint8_t(2)}) {
            if ((present & (1u << c)) == 0) continue;
            InstanceSplit::Entry e = entryOf(c);
            e.part = kind.parts[c];
            if (first) {
                split.entries[i] = e;
                first = false;
                continue;
            }
            if (split.extraCount[i] == 0) split.extraFirst[i] = uint32_t(records + extras.size());
            ++split.extraCount[i];
            extras.push_back(e);
        }
    }
    split.entries.insert(split.entries.end(), extras.begin(), extras.end());
    return split;
}

// The instance record an entry traces: a copy of its record, without the
// shader's culling flag unless the shader culls it.
inline GpuInstance TracedRecord(GpuInstance record, InstanceSplit::Entry const& entry)
{
    if (entry.culling != InstanceSplit::Culling::Shader) record.info.y &= ~kInstanceCullBackFaces;
    return record;
}

// Whether the entries trace the records as they are, in their order.
inline bool TracesRecords(std::vector<GpuInstance> const& records, InstanceSplit const& split)
{
    if (split.entries.size() != records.size()) return false;
    for (size_t i = 0; i < records.size(); ++i)
        if (split.entries[i].culling != InstanceSplit::Culling::Shader &&
            (records[i].info.y & kInstanceCullBackFaces) != 0u)
            return false;
    return true;
}

// The instance records of every top-level entry.
inline std::vector<GpuInstance> TracedInstances(std::vector<GpuInstance> const& records, InstanceSplit const& split)
{
    std::vector<GpuInstance> traced;
    traced.reserve(split.entries.size());
    for (auto const& entry : split.entries) traced.push_back(TracedRecord(records[entry.record], entry));
    return traced;
}

// The index buffer of `part`: the prototype's triangles (indices relative to
// its first vertex), those outside the part on `inactiveVertex`.
inline void AppendPartIndices(GpuSceneData const& d, InstanceSplit::Part const& part, uint32_t inactiveVertex,
                              std::vector<uint32_t>& out)
{
    GpuPrototype const& prototype = d.prototypes[part.prototype];
    const size_t first = size_t(prototype.info.z) * 3;
    for (uint32_t p = 0; p < prototype.info.w; ++p)
        for (uint32_t c = 0; c < 3; ++c)
            out.push_back(part.active[p] ? d.indices[first + 3 * p + c] : inactiveVertex);
}

} // namespace prism::device::gpu
