// Load-time displacement of converted meshes by their materials, and
// ConvertMesh, which displaces only by materials with displacement: a whole
// mesh, or some of its faces (geometry subsets) next to others that stay.
#include "mesh_conversion.h"

#include "material/builtin_materials.h"
#include "core/ray.h"

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace prism::mesh {
namespace {

// Positions, and edges between two of them, as hash keys (both zeros alike).
template <size_t N>
using Bits = std::array<uint32_t, N>;

struct BitsHash {
    size_t operator()(Bits<3> const &p) const {
        return (size_t(p[0]) * 73856093u) ^ (size_t(p[1]) * 19349663u) ^ (size_t(p[2]) * 83492791u);
    }
    size_t operator()(Bits<6> const &e) const {
        return (*this)(Bits<3>{e[0], e[1], e[2]}) * 31 + (*this)(Bits<3>{e[3], e[4], e[5]});
    }
};

Bits<3> PositionBits(Float3 const &p)
{
    auto bits = [](float value) { return value == 0.0f ? 0u : std::bit_cast<uint32_t>(value); };
    return {bits(p.x()), bits(p.y()), bits(p.z())};
}

Bits<6> EdgeBits(Float3 const &from, Float3 const &to)
{
    Bits<3> a = PositionBits(from), b = PositionBits(to);
    if (b < a) std::swap(a, b);
    return {a[0], a[1], a[2], b[0], b[1], b[2]};
}

// An edge of a displaced face that a face without displacement has too.
struct BorderEdge {
    int displaced = 0, kept = 0;  // the corner each face's edge starts at
    bool reversed = false;        // the kept face's edge runs the other way
    Float3 ends[2];               // from the displaced face's corner on
};

// Whether a mesh refines without displacement; polygon meshes do not.
bool IsSubdivisionSurface(MeshSource const &source)
{
    return RefinementScheme(source.subdivisionScheme, false) != "none";
}

// The authored point of a mesh as the conversion reads it.
Float3 PointOf(MeshSource const &source, int index)
{
    const size_t i = 3 * size_t(index);
    if (source.points.type == PrimvarView::Type::Float) {
        float const *p = source.points.floats() + i;
        return Float3(p[0], p[1], p[2]);
    }
    double const *p = source.points.doubles() + i;
    return Float3(float(p[0]), float(p[1]), float(p[2]));
}

// Calls visit(face, first corner) for each face the conversion does not skip
// (malformed ones and holes, as in MalformedFaceCount).
template <class Visit>
void ForEachFace(MeshSource const &source, Visit &&visit)
{
    const std::unordered_set<int> holes(source.holeIndices.begin(), source.holeIndices.end());
    size_t corner = 0;
    for (size_t face = 0; face < source.faceVertexCounts.size(); ++face) {
        const size_t count = size_t(std::max(0, source.faceVertexCounts[face]));
        if (count >= 3 && corner + count <= source.faceVertexIndices.size() && !holes.contains(int(face)) &&
            std::all_of(source.faceVertexIndices.begin() + corner, source.faceVertexIndices.begin() + corner + count,
                        [&](int index) { return index >= 0 && size_t(index) < source.points.size; }))
            visit(face, corner);
        corner += count;
    }
}

// The border between the displaced faces and the others, by position: meshes
// may repeat the points of a seam.
std::vector<BorderEdge> BorderEdges(MeshSource const &source, std::span<const int> displacers)
{
    if (!source.points.floatArray(3) && !source.points.doubleArray(3)) return {};  // converts to no mesh
    auto forEachEdge = [&](bool displaced, auto &&visit) {
        ForEachFace(source, [&](size_t face, size_t corner) {
            if ((displacers[face] >= 0) != displaced) return;
            const size_t count = size_t(source.faceVertexCounts[face]);
            for (size_t k = 0; k < count; ++k)
                visit(int(corner + k), PointOf(source, source.faceVertexIndices[corner + k]),
                      PointOf(source, source.faceVertexIndices[corner + (k + 1) % count]));
        });
    };
    std::unordered_map<Bits<6>, int, BitsHash> keptCorner;  // of each displaced edge; -1: no kept face has it
    forEachEdge(true, [&](int, Float3 const &a, Float3 const &b) { keptCorner.emplace(EdgeBits(a, b), -1); });
    forEachEdge(false, [&](int corner, Float3 const &a, Float3 const &b) {
        auto const edge = keptCorner.find(EdgeBits(a, b));
        if (edge != keptCorner.end() && edge->second < 0) edge->second = corner;
    });
    std::vector<BorderEdge> border;
    forEachEdge(true, [&](int corner, Float3 const &a, Float3 const &b) {
        const int kept = keptCorner.at(EdgeBits(a, b));
        if (kept < 0) return;
        const Float3 start = PointOf(source, source.faceVertexIndices[size_t(kept)]);
        border.push_back({corner, kept, PositionBits(start) != PositionBits(a), {a, b}});
    });
    return border;
}

// Moves the border of the displaced part onto the kept faces' edges, whose
// segments may be coarser. Returns a flag per vertex: on the border.
std::vector<uint8_t> PinBorder(MeshConversion &displaced, MeshConversion const &kept,
                               std::vector<BorderEdge> const &border)
{
    auto segments = [&](MeshConversion const &part) {
        return part.edgePoints.empty() ? size_t(1) : part.edgePoints.size() / border.size() - 1;
    };
    const size_t fine = segments(displaced), coarse = segments(kept), step = std::max<size_t>(1, fine / coarse);
    std::unordered_map<Bits<3>, Float3, BitsHash> pins;
    for (size_t e = 0; e < border.size(); ++e) {
        BorderEdge const &edge = border[e];
        auto from = [&](size_t i) {
            return displaced.edgePoints.empty() ? edge.ends[i] : displaced.edgePoints[e * (fine + 1) + i];
        };
        auto onto = [&](size_t i) {
            return kept.edgePoints.empty() ? edge.ends[i]
                                           : kept.edgePoints[e * (coarse + 1) + (edge.reversed ? coarse - i : i)];
        };
        for (size_t i = 0; i <= fine; ++i) {
            const float t = float(i % step) / float(step);
            pins.emplace(PositionBits(from(i)), t == 0.0f ? onto(i / step)
                                                          : (1.0f - t) * onto(i / step) + t * onto(i / step + 1));
        }
    }
    std::vector<Float3> &vertices = displaced.mesh->vertices;
    std::vector<uint8_t> pinned(vertices.size(), 0);
    for (size_t v = 0; v < vertices.size(); ++v) {
        auto const pin = pins.find(PositionBits(vertices[v]));
        if (pin == pins.end()) continue;
        vertices[v] = pin->second;
        pinned[v] = 1;
    }
    return pinned;
}

// The displaced faces of a mesh as a mesh source of their own (over the same
// points), and the authored face and corner of each of its.
struct DisplacedPart {
    MeshSource source;
    std::vector<int> faces, corners;

    DisplacedPart(MeshSource const &whole, std::span<const int> displacers) : source(whole)
    {
        source.deforms = false;
        if (IsSubdivisionSurface(whole)) {
            // The surface depends on the faces around: they stay, as holes.
            holes.assign(whole.holeIndices.begin(), whole.holeIndices.end());
            for (size_t f = 0; f < displacers.size(); ++f)
                if (displacers[f] < 0) holes.push_back(int(f));
            source.holeIndices = holes;
            return;
        }
        ForEachFace(whole, [&](size_t face, size_t corner) {
            if (displacers[face] < 0) return;
            faces.push_back(int(face));
            counts.push_back(whole.faceVertexCounts[face]);
            for (int k = 0; k < counts.back(); ++k) {
                corners.push_back(int(corner) + k);
                indices.push_back(whole.faceVertexIndices[corner + size_t(k)]);
            }
        });
        source.faceVertexCounts = counts;
        source.faceVertexIndices = indices;
        source.holeIndices = {};
        source.normals = gather(whole, whole.normals);
        source.uvs = gather(whole, whole.uvs);
        for (auto &[name, primvar] : source.primvars) primvar = gather(whole, primvar);
    }
    // The part's corner of an authored one.
    int corner(int authored) const
    {
        if (corners.empty()) return authored;
        return int(std::lower_bound(corners.begin(), corners.end(), authored) - corners.begin());
    }

private:
    PrimvarView gather(MeshSource const &whole, PrimvarView view)
    {
        const bool perFace = view.interpolation == Interpolation::Uniform;
        if ((!perFace && view.interpolation != Interpolation::FaceVarying) || !view.data) return view;
        // As the conversion, which ignores values that do not fit.
        if (view.size != (perFace ? whole.faceVertexCounts.size() : whole.faceVertexIndices.size())) return {};
        std::vector<int> const &from = perFace ? faces : corners;
        const size_t bytes = size_t(view.components) *
            (view.type == PrimvarView::Type::Double ? sizeof(double) : sizeof(float));
        std::vector<std::byte> &to = values.emplace_back(from.size() * bytes);
        for (size_t i = 0; i < from.size(); ++i)
            std::memcpy(to.data() + i * bytes, static_cast<std::byte const *>(view.data) + size_t(from[i]) * bytes, bytes);
        view.data = to.data();
        view.size = from.size();
        return view;
    }

    std::vector<int> counts, indices, holes;
    std::vector<std::vector<std::byte>> values;
};

// Puts the displaced part in the place of its faces' triangles in `whole`.
void ReplaceFaces(MeshConversion &whole, std::span<const int> displacers, MeshConversion const &part)
{
    Mesh &mesh = *whole.mesh;
    std::vector<unsigned> indices;
    std::vector<int> coarseFaces;
    std::vector<unsigned> position(mesh.vertices.size(), 0);
    for (size_t t = 0; t < whole.info.coarseFaces.size(); ++t) {
        if (displacers[size_t(whole.info.coarseFaces[t])] >= 0) continue;
        coarseFaces.push_back(whole.info.coarseFaces[t]);
        for (int k = 0; k < 3; ++k) {
            indices.push_back(mesh.indices[3 * t + size_t(k)]);
            position[indices.back()] = 1;
        }
    }
    // The vertices the other faces use, in their order, then the part's.
    const size_t stride = size_t(mesh.primvarStride);
    unsigned count = 0;
    for (size_t v = 0; v < position.size(); ++v) {
        if (!position[v]) continue;
        position[v] = count;
        if (count != v) {
            mesh.vertices[count] = mesh.vertices[v];
            mesh.normals[count] = mesh.normals[v];
            mesh.texcoords[count] = mesh.texcoords[v];
            std::copy_n(mesh.tangents.begin() + 4 * v, 4, mesh.tangents.begin() + 4 * size_t(count));
            std::copy_n(mesh.primvarValues.begin() + v * stride, stride, mesh.primvarValues.begin() + count * stride);
        }
        ++count;
    }
    for (unsigned &index : indices) index = position[index];
    Mesh const &added = *part.mesh;
    auto append = [&](auto &to, auto const &from, size_t perVertex) {
        to.resize(count * perVertex);
        to.insert(to.end(), from.begin(), from.end());
    };
    append(mesh.vertices, added.vertices, 1);
    append(mesh.normals, added.normals, 1);
    append(mesh.texcoords, added.texcoords, 1);
    append(mesh.tangents, added.tangents, 4);
    append(mesh.primvarValues, added.primvarValues, stride);
    for (unsigned index : added.indices) indices.push_back(count + index);
    for (size_t t = 0; t < part.info.coarseFaces.size(); ++t) coarseFaces.push_back(part.info.coarseFaces[t]);
    mesh.indices = std::move(indices);
    whole.info.coarseFaces = SharedFaceTable(std::move(coarseFaces));
}

// ConvertMesh of a mesh of which some faces only are displaced: the
// undisplaced mesh, with the displaced faces diced and displaced on their own.
// They keep the edges they share with the others.
MeshConversion ConvertPartlyDisplaced(MeshSource const &source, SubdivisionSettings const &subdivision,
                                      Displacers const &displacers, int levelCap, bool tangentIndependent)
{
    MeshSource plain = source;
    if (IsSubdivisionSurface(source)) plain.deforms = false;  // Reevaluate takes one refinement
    DisplacedPart part(source, displacers.faces);
    const std::vector<BorderEdge> border = BorderEdges(source, displacers.faces);
    std::vector<int> keptEdges, displacedEdges;
    for (BorderEdge const &edge : border) {
        keptEdges.push_back(edge.kept);
        displacedEdges.push_back(part.corner(edge.displaced));
    }
    MeshConversion result = PrepareMesh(plain, subdivision, false, levelCap, tangentIndependent, keptEdges);
    SubdivisionSettings diced = subdivision;
    diced.displacementLevel = int(RefinementFaces(source.faceVertexCounts, source.subdivisionScheme, true, subdivision,
                                                  displacers.faces).size()) - 1;
    diced.displacementMaxFaces = size_t(-1);
    MeshConversion displaced = PrepareMesh(part.source, diced, true, levelCap, tangentIndependent, displacedEdges);
    if (result.mesh && displaced.mesh) {
        if (!part.faces.empty()) {
            std::vector<int> faces(displaced.info.coarseFaces.size());
            for (size_t t = 0; t < faces.size(); ++t) faces[t] = part.faces[size_t(displaced.info.coarseFaces[t])];
            displaced.info.coarseFaces = SharedFaceTable(std::move(faces));
        }
        const std::vector<uint8_t> pinned = PinBorder(displaced, result, border);
        Displace(*displaced.mesh, displacers, displaced.info.coarseFaces, pinned);
        ReplaceFaces(result, displacers.faces, displaced);
        result.info.subdivisionLevel = displaced.info.subdivisionLevel;
        result.info.subdivisionControlHull |= displaced.info.subdivisionControlHull;
        result.info.invalidSubdivisionTopology |= displaced.info.invalidSubdivisionTopology;
    }
    result.edgePoints.clear();
    FinishMesh(result, {});
    return result;
}

} // namespace

Displacers::Displacers(Material const *material)
{
    if (material && material->hasDisplacement()) materials.push_back(material);
}

Displacers::Displacers(std::span<Material const *const> faceMaterials)
{
    faces.reserve(faceMaterials.size());
    for (Material const *material : faceMaterials) {
        if (!material || !material->hasDisplacement()) {
            faces.push_back(-1);
            continue;
        }
        const auto found = std::find(materials.begin(), materials.end(), material);
        faces.push_back(int(found - materials.begin()));
        if (found == materials.end()) materials.push_back(material);
    }
    const bool everyFace = std::find(faces.begin(), faces.end(), -1) == faces.end();
    if (materials.empty() || (materials.size() == 1 && everyFace)) faces.clear();
}

void Displace(Mesh &mesh, Displacers const &displacers, SharedFaceTable const &coarseFaces,
              std::span<const uint8_t> fixed)
{
    const size_t count = mesh.vertices.size();
    if (!count) return;
    std::unordered_map<Bits<3>, unsigned, BitsHash> groupOf;
    std::vector<unsigned> group(count);
    for (size_t i = 0; i < count; ++i)
        group[i] = groupOf.emplace(PositionBits(mesh.vertices[i]), unsigned(groupOf.size())).first->second;
    // Per position: the sum of its materials' mean offsets, and their number.
    std::vector<Float3> moved(groupOf.size(), Float3(0.0f));
    std::vector<int> movers(groupOf.size(), 0);
    std::vector<Float3> offsets(count);
    for (size_t m = 0; m < displacers.materials.size(); ++m) {
        Material const &material = *displacers.materials[m];
        // A triangle and corner per vertex, for primvar lookups at the vertex.
        std::vector<std::pair<unsigned, int>> corner(count, {0u, -1});
        for (size_t t = 0; t * 3 + 2 < mesh.indices.size(); ++t) {
            if (!displacers.faces.empty() && displacers.faces[size_t(coarseFaces[t])] != int(m)) continue;
            for (int k = 0; k < 3; ++k)
                if (corner[mesh.indices[3 * t + k]].second < 0) corner[mesh.indices[3 * t + k]] = {unsigned(t), k};
        }
        tbb::parallel_for(size_t(0), count, [&](size_t i) {
            if (corner[i].second < 0) return;
            RTCRayHit miss{};
            miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
            RayHit hit(miss);
            hit.p = mesh.vertices[i];
            hit.n = hit.n_g = mesh.normals[i].is_zero() ? Float3(0.0f, 0.0f, 1.0f) : mesh.normals[i].normalize();
            hit.o = hit.p + hit.n;
            hit.d = -hit.n;
            hit.front_face = true;
            hit.u = mesh.texcoords.size() == count ? mesh.texcoords[i].u() : 0.0f;
            hit.v = mesh.texcoords.size() == count ? mesh.texcoords[i].v() : 0.0f;
            if (mesh.tangents.size() == 4 * count) {
                hit.tangent = Float3(mesh.tangents[4 * i], mesh.tangents[4 * i + 1], mesh.tangents[4 * i + 2]);
                hit.bitangent_sign = mesh.tangents[4 * i + 3] < 0.0f ? -1.0f : 1.0f;
            }
            hit.primvarMesh = &mesh;
            hit.primid = int(corner[i].first);
            hit.bary_u = corner[i].second == 1 ? 1.0f : 0.0f;
            hit.bary_v = corner[i].second == 2 ? 1.0f : 0.0f;
            offsets[i] = material.displacement(hit);
        });
        std::vector<Float3> sum(groupOf.size(), Float3(0.0f));
        std::vector<int> members(groupOf.size(), 0);
        for (size_t i = 0; i < count; ++i) {
            if (corner[i].second < 0) continue;
            sum[group[i]] += offsets[i];
            ++members[group[i]];
        }
        for (size_t g = 0; g < sum.size(); ++g) {
            if (!members[g]) continue;
            moved[g] += sum[g] / float(members[g]);
            ++movers[g];
        }
    }
    for (size_t i = 0; i < fixed.size(); ++i)
        if (fixed[i]) movers[group[i]] = 0;
    for (size_t i = 0; i < count; ++i)
        if (movers[group[i]]) mesh.vertices[i] += moved[group[i]] / float(movers[group[i]]);
    // Smooth area-weighted normals per position (the winding faces outward
    // after the conversion's orientation handling).
    std::vector<Float3> normals(moved.size(), Float3(0.0f));
    for (size_t t = 0; t * 3 + 2 < mesh.indices.size(); ++t) {
        const unsigned *tri = &mesh.indices[3 * t];
        const Float3 n = cross(mesh.vertices[tri[1]] - mesh.vertices[tri[0]],
                               mesh.vertices[tri[2]] - mesh.vertices[tri[0]]);
        for (int k = 0; k < 3; ++k) normals[group[tri[k]]] += n;
    }
    for (size_t i = 0; i < count; ++i) {
        const Float3 n = normals[group[i]];
        if (n.length() > 0.0f) {
            Float3 unit = n.normalize();
            // Keep the side of the original normal.
            if (dot(unit, mesh.normals[i]) < 0.0f) unit = -unit;
            mesh.normals[i] = unit;
        }
    }
    mesh.tangents.clear();
    mesh.ensureTangents();
}

MeshConversion ConvertMesh(MeshSource const &source, SubdivisionSettings const &subdivision,
                           Displacers const &displacers, int levelCap, bool tangentIndependent)
{
    if (std::find(displacers.faces.begin(), displacers.faces.end(), -1) != displacers.faces.end())
        return ConvertPartlyDisplaced(source, subdivision, displacers, levelCap, tangentIndependent);
    MeshConversion result = PrepareMesh(source, subdivision, !displacers.empty(), levelCap, tangentIndependent);
    FinishMesh(result, displacers);
    return result;
}

} // namespace prism::mesh
