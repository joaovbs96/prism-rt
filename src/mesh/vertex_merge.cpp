// The tangent-frame handedness of mesh corners and the merge of vertices
// that share every attribute (mesh_conversion.h).
#include "mesh_conversion.h"

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace prism::mesh {

std::vector<uint8_t> CornerHandedness(Mesh const &mesh)
{
    std::vector<uint8_t> leftHanded(mesh.vertices.size(), 0);
    for (size_t t = 0; 3 * t + 2 < mesh.indices.size(); ++t) {
        const size_t i0 = mesh.indices[3 * t], i1 = mesh.indices[3 * t + 1], i2 = mesh.indices[3 * t + 2];
        const Float3 e1 = mesh.vertices[i1] - mesh.vertices[i0];
        const Float3 e2 = mesh.vertices[i2] - mesh.vertices[i0];
        const float du1 = mesh.texcoords[i1].u() - mesh.texcoords[i0].u();
        const float dv1 = mesh.texcoords[i1].v() - mesh.texcoords[i0].v();
        const float du2 = mesh.texcoords[i2].u() - mesh.texcoords[i0].u();
        const float dv2 = mesh.texcoords[i2].v() - mesh.texcoords[i0].v();
        const float det = du1 * dv2 - du2 * dv1;
        if (std::abs(det) < 1e-12f) continue;
        const Float3 tangent = (1.0f / det) * (dv2 * e1 - dv1 * e2);
        const Float3 bitangent = (1.0f / det) * (du1 * e2 - du2 * e1);
        if (dot(cross(cross(e1, e2), tangent), bitangent) < 0.0f)
            leftHanded[i0] = leftHanded[i1] = leftHanded[i2] = 1;
    }
    return leftHanded;
}

void SplitMirroredVertices(Mesh &mesh)
{
    const size_t triangles = mesh.indices.size() / 3;
    // The sign of the UV area is CornerHandedness' answer.
    std::vector<uint8_t> left(triangles, 0), sides(mesh.vertices.size(), 0);  // sides: 1 right, 2 left
    for (size_t t = 0; t < triangles; ++t) {
        const Float2 uv0 = mesh.texcoords[mesh.indices[3 * t]];
        const Float2 uv1 = mesh.texcoords[mesh.indices[3 * t + 1]], uv2 = mesh.texcoords[mesh.indices[3 * t + 2]];
        const float det = (uv1.u() - uv0.u()) * (uv2.v() - uv0.v()) - (uv2.u() - uv0.u()) * (uv1.v() - uv0.v());
        left[t] = det <= -1e-12f;
        for (size_t k = 0; k < 3; ++k) sides[mesh.indices[3 * t + k]] |= left[t] ? 2 : 1;
    }
    std::unordered_map<unsigned, unsigned> copies;  // vertex -> its left-handed copy
    for (size_t t = 0; t < triangles; ++t) {
        if (!left[t]) continue;
        for (size_t k = 0; k < 3; ++k) {
            unsigned &index = mesh.indices[3 * t + k];
            if (sides[index] != 3) continue;
            auto const [copy, added] = copies.emplace(index, unsigned(mesh.vertices.size()));
            if (added) {
                mesh.vertices.push_back(Float3(mesh.vertices[index]));
                mesh.normals.push_back(Float3(mesh.normals[index]));
                mesh.texcoords.push_back(Float2(mesh.texcoords[index]));
                for (int c = 0; c < mesh.primvarStride; ++c)
                    mesh.primvarValues.push_back(float(mesh.primvarValues[size_t(index) * mesh.primvarStride + c]));
            }
            index = copy->second;
        }
    }
}

void MergeVertices(Mesh &mesh, std::vector<unsigned> *points, size_t uniqueEstimate,
                   std::span<const uint8_t> leftHanded, std::span<const uint64_t> identities)
{
    const size_t count = mesh.vertices.size();
    // Named primvars take part in the merge through a 64-bit digest, checked
    // against the values on a match.
    const size_t extraCount = size_t(mesh.primvarStride);
    const bool shared = !leftHanded.empty();
    struct Key { uint32_t word[14]; };
    // Open addressing over the distinct keys, in first-seen order. A slot
    // holds the hash's upper half (compared before the key is) and the number
    // of an entry (a collision of digests with different values gives a vertex
    // of its own that is not an entry, as before).
    constexpr uint64_t kEmpty = ~uint64_t(0);
    const size_t estimate = std::min(count, std::max<size_t>(uniqueEstimate, 16));
    size_t capacity = 16;
    while (capacity < 2 * estimate) capacity <<= 1;
    size_t mask = capacity - 1;
    std::vector<uint64_t> table(capacity, kEmpty);
    std::vector<Key> keys;
    std::vector<uint64_t> hashes;       // of the entries, to grow the table
    std::vector<unsigned> entryVertex;  // the compact vertex of an entry
    keys.reserve(estimate);
    hashes.reserve(estimate);
    entryVertex.reserve(estimate);
    std::vector<float> compactExtras;
    compactExtras.reserve(extraCount * estimate);
    std::vector<Float3> compactPositions, compactNormals;
    std::vector<Float2> compactUvs;
    std::vector<float> compactTangents;
    std::vector<unsigned> compactPoints;
    compactPositions.reserve(estimate);
    compactNormals.reserve(estimate);
    compactUvs.reserve(estimate);
    compactTangents.reserve(4 * estimate);
    std::vector<unsigned> remap(count);
    // The key of a corner: its attributes' bits, and the digest of the primvars.
    auto buildKey = [&](size_t i, Key &key) {
        const Float3 &p = mesh.vertices[i];
        const Float3 &n = mesh.normals[i];
        const Float2 &uv = mesh.texcoords[i];
        // With shared tangents none exist yet: the key holds the handedness
        // of the corner's triangle instead.
        const float values[12] = {p.x(), p.y(), p.z(), n.x(), n.y(), n.z(), uv.u(), uv.v(),
                                  shared ? 0.0f : mesh.tangents[4 * i], shared ? 0.0f : mesh.tangents[4 * i + 1],
                                  shared ? 0.0f : mesh.tangents[4 * i + 2], shared ? 0.0f : mesh.tangents[4 * i + 3]};
        for (size_t c = 0; c < 12; ++c) key.word[c] = std::bit_cast<uint32_t>(values[c]);
        if (shared) key.word[8] = leftHanded[i];
        if (!identities.empty()) {
            key.word[0] = uint32_t(identities[i]);
            key.word[1] = uint32_t(identities[i] >> 32);
            key.word[2] = 0;
        }
        key.word[12] = key.word[13] = 0;
        if (extraCount) {
            float const *extra = mesh.primvarValues.data() + i * extraCount;
            uint64_t digest = 1469598103934665603ull;
            for (size_t c = 0; c < extraCount; ++c) digest = (digest ^ std::bit_cast<uint32_t>(extra[c])) * 1099511628211ull;
            key.word[12] = uint32_t(digest);
            key.word[13] = uint32_t(digest >> 32);
        }
    };
    // Seven independent products, then a finalizer.
    auto hashKey = [](Key const &key) {
        static constexpr uint64_t multiplier[7] = {
            0x9e3779b97f4a7c15ull, 0xff51afd7ed558ccdull, 0xc4ceb9fe1a85ec53ull, 0x87c37b91114253d5ull,
            0x4cf5ad432745937full, 0xd6e8feb86659fd93ull, 0xa0761d6478bd642full};
        uint64_t hash = 0;
        for (size_t k = 0; k < 7; ++k)
            hash += (uint64_t(key.word[2 * k]) | uint64_t(key.word[2 * k + 1]) << 32) * multiplier[k];
        hash ^= hash >> 32;
        hash *= 0xff51afd7ed558ccdull;
        hash ^= hash >> 29;
        return hash;
    };
    // Hashing needs no order: large meshes hash in parallel.
    std::vector<uint64_t> cornerHash(count);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, count, 1 << 15), [&](tbb::blocked_range<size_t> const &range) {
        Key key;
        for (size_t i = range.begin(); i < range.end(); ++i) {
            buildKey(i, key);
            cornerHash[i] = hashKey(key);
        }
    });
    for (size_t i = 0; i < count; ++i) {
        const Float3 &p = mesh.vertices[i];
        const Float3 &n = mesh.normals[i];
        const Float2 &uv = mesh.texcoords[i];
        Key key;
        buildKey(i, key);
        float const *extra = extraCount ? mesh.primvarValues.data() + i * extraCount : nullptr;
        const uint64_t hash = cornerHash[i];
        const uint64_t tag = hash >> 32 << 32;
        size_t slot = size_t(hash) & mask;
        bool fresh = false;
        unsigned compact = 0;
        while (true) {
            const uint64_t item = table[slot];
            if (item == kEmpty) {
                fresh = true;
                table[slot] = tag | uint64_t(keys.size());
                keys.push_back(key);
                hashes.push_back(hash);
                entryVertex.push_back(unsigned(compactPositions.size()));
                if (keys.size() * 2 > capacity) {
                    capacity <<= 1;
                    mask = capacity - 1;
                    table.assign(capacity, kEmpty);
                    for (size_t e = 0; e < hashes.size(); ++e) {
                        size_t at = size_t(hashes[e]) & mask;
                        while (table[at] != kEmpty) at = (at + 1) & mask;
                        table[at] = (hashes[e] >> 32 << 32) | uint64_t(e);
                    }
                }
                break;
            }
            if ((item & ~uint64_t(0xffffffffu)) == tag && std::memcmp(&keys[uint32_t(item)], &key, sizeof(Key)) == 0) {
                compact = entryVertex[uint32_t(item)];
                // Digest collision: keep the vertex apart.
                fresh = extra && !std::equal(extra, extra + extraCount, compactExtras.data() + size_t(compact) * extraCount);
                break;
            }
            slot = (slot + 1) & mask;
        }
        if (fresh) compact = unsigned(compactPositions.size());
        remap[i] = compact;
        if (fresh) {
            compactPositions.push_back(p); compactNormals.push_back(n); compactUvs.push_back(uv);
            if (!shared) compactTangents.insert(compactTangents.end(), mesh.tangents.begin() + 4 * i,
                                                mesh.tangents.begin() + 4 * i + 4);
            if (extra) compactExtras.insert(compactExtras.end(), extra, extra + extraCount);
            if (points) compactPoints.push_back((*points)[i]);
        }
    }
    for (auto &index : mesh.indices) index = remap[index];
    mesh.vertices = std::move(compactPositions); mesh.normals = std::move(compactNormals);
    mesh.texcoords = std::move(compactUvs); mesh.tangents = std::move(compactTangents);
    mesh.primvarValues = std::move(compactExtras);
    if (points) *points = std::move(compactPoints);
}

} // namespace prism::mesh
