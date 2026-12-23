#include "mesh_conversion.h"

#include "subdivision.h"
#include "triangulation.h"
#include "prism/math/matrix4d.h"
#include "core/ray.h"

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <queue>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace prism::mesh {
namespace {

prism::subdivision::Scheme SchemeKind(std::string_view scheme)
{
    return scheme == "loop" ? prism::subdivision::Scheme::Loop
        : scheme == "bilinear" ? prism::subdivision::Scheme::Bilinear
                               : prism::subdivision::Scheme::CatmullClark;
}

// A point or normal as a double vector: floats widened, doubles rounded to
// float first (as GfVec3d(GfVec3f(...)) did in the Vt-based conversion).
Vec3d WidenedPoint(PrimvarView const &view, size_t i)
{
    if (view.type == PrimvarView::Type::Float) {
        float const *p = view.floats() + 3 * i;
        return Vec3d(double(p[0]), double(p[1]), double(p[2]));
    }
    double const *p = view.doubles() + 3 * i;
    return Vec3d(double(float(p[0])), double(float(p[1])), double(float(p[2])));
}

} // namespace

// What Reevaluate needs of a deforming subdivision surface's conversion.
class Reevaluation {
public:
    std::shared_ptr<const prism::subdivision::Refinement> refinement;
    // The refined faces (the generated normals' fallback, as ConvertMesh).
    std::vector<int> faceCounts, faceIndices;
    std::vector<unsigned> points;  // per mesh vertex: its refined point
    bool flip = false;             // leftHanded
    bool sharedTangents = false;   // SubdivisionSettings::sharedTangents
    Displacers displacers;
    SharedFaceTable coarseFaces;
};

bool Reevaluate(Reevaluation const &reevaluation, Mesh const &mesh, std::span<const float> points,
                std::vector<Float3> &vertices, std::vector<Float3> &normals, std::vector<float> &tangents)
{
    if (!reevaluation.refinement || reevaluation.points.size() != mesh.vertices.size()) return false;
    std::vector<float> limit, limitNormals;
    if (!prism::subdivision::EvaluateLimit(*reevaluation.refinement, points, limit, limitNormals)) return false;
    const size_t pointCount = limit.size() / 3;
    auto pointAt = [&](size_t i) { return Vec3d(limit[3 * i], limit[3 * i + 1], limit[3 * i + 2]); };
    // ConvertMesh's normals: the limit normals, or the faces' around a point
    // where the limit has none.
    std::vector<Vec3d> generated(pointCount, Vec3d(0.0));
    size_t corner = 0;
    for (int count : reevaluation.faceCounts) {
        if (count < 3 || corner + size_t(count) > reevaluation.faceIndices.size()) {
            corner += size_t(std::max(0, count));
            continue;
        }
        bool valid = true;
        for (int k = 0; k < count; ++k) {
            const int p = reevaluation.faceIndices[corner + size_t(k)];
            valid = valid && p >= 0 && size_t(p) < pointCount;
        }
        if (valid) {
            const int p0 = reevaluation.faceIndices[corner], p1 = reevaluation.faceIndices[corner + 1],
                      p2 = reevaluation.faceIndices[corner + 2];
            Vec3d contribution = cross(pointAt(size_t(p1)) - pointAt(size_t(p0)), pointAt(size_t(p2)) - pointAt(size_t(p0)));
            if (reevaluation.flip) contribution = -contribution;
            for (int k = 0; k < count; ++k) generated[size_t(reevaluation.faceIndices[corner + size_t(k)])] += contribution;
        }
        corner += size_t(count);
    }
    for (size_t i = 0; i < pointCount; ++i) {
        const Vec3d n(limitNormals[3 * i], limitNormals[3 * i + 1], limitNormals[3 * i + 2]);
        if (n.lengthSq() > 1e-20) generated[i] = reevaluation.flip ? -n : n;
    }
    const size_t count = mesh.vertices.size();
    vertices.resize(count);
    normals.resize(count);
    for (size_t v = 0; v < count; ++v) {
        const unsigned p = reevaluation.points[v];
        if (p >= pointCount) return false;
        vertices[v] = Float3(limit[3 * p], limit[3 * p + 1], limit[3 * p + 2]);
        Vec3d const &g = generated[p];
        if (g.lengthSq() > 1e-20 && std::isfinite(g.lengthSq())) {
            const Vec3d n = g.normalized();
            normals[v] = Float3(float(n[0]), float(n[1]), float(n[2]));
        } else {
            normals[v] = v < mesh.normals.size() ? mesh.normals[v] : Float3(0.0f, 0.0f, 1.0f);
        }
    }
    // The tangents ConvertMesh keeps: each vertex's from the first triangle
    // that uses it (they are derived before its corners merge).
    tangents.assign(4 * count, 0.0f);
    std::vector<char> assigned(count, 0);
    // Shared tangents: ConvertMesh merged the corners first, so each vertex
    // accumulates its triangles' tangents (the mesh's own derivation).
    if (reevaluation.sharedTangents) Mesh::buildTangents(vertices, mesh.texcoords, mesh.indices, tangents);
    else if (mesh.texcoords.size() == count) {
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const unsigned i0 = mesh.indices[i], i1 = mesh.indices[i + 1], i2 = mesh.indices[i + 2];
            if (i0 >= count || i1 >= count || i2 >= count) continue;
            if (assigned[i0] && assigned[i1] && assigned[i2]) continue;
            const Float3 e1 = vertices[i1] - vertices[i0];
            const Float3 e2 = vertices[i2] - vertices[i0];
            const float du1 = mesh.texcoords[i1].u() - mesh.texcoords[i0].u();
            const float dv1 = mesh.texcoords[i1].v() - mesh.texcoords[i0].v();
            const float du2 = mesh.texcoords[i2].u() - mesh.texcoords[i0].u();
            const float dv2 = mesh.texcoords[i2].v() - mesh.texcoords[i0].v();
            const float det = du1 * dv2 - du2 * dv1;
            float t4[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            if (std::abs(det) >= 1e-12f) {
                const Float3 t = (1.0f / det) * (dv2 * e1 - dv1 * e2);
                const Float3 b = (1.0f / det) * (du1 * e2 - du2 * e1);
                const float s = dot(cross(cross(e1, e2), t), b) < 0.0f ? -1.0f : 1.0f;
                if (dot(t, t) > 1e-12f) {
                    const Float3 unit = t.normalize();
                    t4[0] = unit.x();
                    t4[1] = unit.y();
                    t4[2] = unit.z();
                }
                t4[3] = s;
            }
            for (unsigned v : {i0, i1, i2}) {
                if (assigned[v]) continue;
                assigned[v] = 1;
                std::copy(t4, t4 + 4, tangents.begin() + 4 * size_t(v));
            }
        }
    }
    if (!reevaluation.displacers.empty()) {
        Mesh displaced;
        displaced.vertices = std::move(vertices);
        displaced.normals = std::move(normals);
        displaced.tangents = std::move(tangents);
        displaced.texcoords = mesh.texcoords;
        displaced.indices = mesh.indices;
        displaced.primvars = mesh.primvars;
        displaced.primvarStride = mesh.primvarStride;
        displaced.primvarValues = mesh.primvarValues;
        Displace(displaced, reevaluation.displacers, reevaluation.coarseFaces);
        vertices = std::move(displaced.vertices);
        normals = std::move(displaced.normals);
        tangents = std::move(displaced.tangents);
    }
    return true;
}

std::string_view RefinementScheme(std::string_view authored, bool displaced)
{
    std::string_view scheme = authored.empty() ? std::string_view("none") : authored;
    if (displaced && scheme == "none") scheme = "bilinear";
    return scheme;
}

std::vector<size_t> RefinementFaces(std::span<const int> counts, std::string_view authored,
                                    bool displaced, SubdivisionSettings const &subdivision,
                                    std::span<const int> faceDisplacers)
{
    const std::string_view scheme = RefinementScheme(authored, displaced);
    const auto kind = SchemeKind(scheme);
    if (displaced && !faceDisplacers.empty()) {
        std::vector<int> kept, moved;
        for (size_t f = 0; f < counts.size(); ++f) (faceDisplacers[f] < 0 ? kept : moved).push_back(counts[f]);
        if (!kept.empty()) {
            // A polygon mesh refines its displaced faces alone; a subdivision surface refines as a whole.
            const bool alone = RefinementScheme(authored, false) == "none";
            const size_t keptLevel = RefinementFaces(counts, authored, false, subdivision).size() - 1;
            const size_t top = std::max(keptLevel, RefinementFaces(alone ? moved : counts, authored, true,
                                                                   subdivision).size() - 1);
            std::vector<size_t> faces;
            for (size_t level = 0; level <= top; ++level)
                faces.push_back(prism::subdivision::RefinedFaceCount(kept, kind, int(std::min(level, keptLevel))) +
                                prism::subdivision::RefinedFaceCount(moved, kind, int(level)));
            return faces;
        }
    }
    std::vector<size_t> faces{counts.size()};
    if (scheme == "none") return faces;
    const int top = displaced ? subdivision.displacementLevel : subdivision.level;
    const size_t maxFaces = displaced ? subdivision.displacementMaxFaces : subdivision.maxFaces;
    for (int level = 1; level <= top; ++level) {
        const size_t refined = prism::subdivision::RefinedFaceCount(counts, kind, level);
        if (refined > maxFaces) break;
        faces.push_back(refined);
    }
    return faces;
}

std::vector<int> BudgetSubdivisionLevels(std::vector<std::vector<size_t>> const &faces,
                                         std::vector<bool> const &fixed, size_t budget,
                                         size_t *plannedFaces, size_t *requestedFaces)
{
    std::vector<int> levels(faces.size(), 0);
    size_t total = 0;
    std::priority_queue<std::pair<size_t, size_t>> largest;
    for (size_t i = 0; i < faces.size(); ++i) {
        if (faces[i].empty()) continue;
        levels[i] = int(faces[i].size()) - 1;
        total += faces[i].back();
        if (!fixed[i] && levels[i] > 0) largest.emplace(faces[i].back(), i);
    }
    if (requestedFaces) *requestedFaces = total;
    while (total > budget && !largest.empty()) {
        const size_t i = largest.top().second;
        largest.pop();
        total -= faces[i][levels[i]];
        --levels[i];
        total += faces[i][levels[i]];
        if (levels[i] > 0) largest.emplace(faces[i][levels[i]], i);
    }
    if (plannedFaces) *plannedFaces = total;
    return levels;
}

MeshConversion PrepareMesh(MeshSource const &source, SubdivisionSettings const &subdivision,
                           bool displaced, int levelCap, bool tangentIndependent, std::span<const int> edges)
{
    MeshConversion result;
    MeshConversionInfo &info = result.info;
    info.motionBlur = source.motionBlur;

    PrimvarView points = source.points;
    if (!points.floatArray(3) && !points.doubleArray(3)) {
        info.missingPoints = points.empty();
        info.unsupportedPoints = !points.empty();
        return result;
    }
    size_t pointCount = points.size;
    auto pointAt = [&](size_t i) -> Vec3d { return WidenedPoint(points, i); };
    std::span<const int> const coarseCounts = source.faceVertexCounts;
    std::span<const int> const coarseIndices = source.faceVertexIndices;
    std::span<const int> const coarseHoles = source.holeIndices;
    if (pointCount == 0) {
        info.missingPoints = true;
        return result;
    }
    info.topologyRead = true;
    info.faceCount = coarseCounts.size();

    PrimvarView normalPv = source.normals;
    PrimvarView uvPv = source.uvs;
    info.multipleUvSets = source.multipleUvSets;
    std::vector<NamedPrimvar> extras = NamedPrimvars(source, pointCount, coarseCounts.size(),
                                                     coarseIndices.size());
    int extraStride = 0;
    int pointDataStride = 0;
    std::vector<int> extraOffsets, extraPointOffsets;
    for (auto const &extra : extras) {
        extraOffsets.push_back(extraStride);
        extraStride += extra.components;
        const bool perPoint = extra.interpolation == Interpolation::Vertex ||
            extra.interpolation == Interpolation::Varying;
        extraPointOffsets.push_back(perPoint ? pointDataStride : -1);
        if (perPoint) pointDataStride += extra.components;
    }

    // Subdivision surfaces become their limit surface at a uniform level;
    // their normals come from the limit (authored ones do not apply).
    // UsdImaging always provides the scheme (USD's fallback is catmullClark);
    // scene indices that omit it describe polygon meshes.
    prism::subdivision::Output refined;
    // Per extra: its channel in refined.faceVaryingData, kAsUvs when it repeats the
    // texture coordinates, kNone when it is not a blendable face-varying primvar.
    constexpr int kNone = -1, kAsUvs = -2;
    std::vector<int> faceVaryingChannel(extras.size(), kNone);
    // Displaced surfaces are diced finer; polygon meshes then refine bilinearly.
    const std::string_view scheme = RefinementScheme(source.subdivisionScheme, displaced);
    if (scheme != "none") {
        prism::subdivision::Input input;
        input.scheme = SchemeKind(scheme);
        input.level = displaced ? subdivision.displacementLevel : subdivision.level;
        const size_t maxFaces = displaced ? subdivision.displacementMaxFaces : subdivision.maxFaces;
        std::span<const int> countSpan = coarseCounts;
        while (input.level > 0 &&
               prism::subdivision::RefinedFaceCount(countSpan, input.scheme, input.level) > maxFaces)
            --input.level;
        if (levelCap >= 0) input.level = std::min(input.level, levelCap);
        info.subdivisionLevel = input.level;
        if (input.level > 0) {
            std::vector<float> points(pointCount * 3);
            for (size_t i = 0; i < pointCount; ++i) {
                const Vec3d p = pointAt(i);
                points[3 * i] = float(p[0]); points[3 * i + 1] = float(p[1]); points[3 * i + 2] = float(p[2]);
            }
            input.points = points;
            input.faceVertexCounts = countSpan;
            input.faceVertexIndices = coarseIndices;
            input.holes = coarseHoles;
            {
                std::string_view const value = source.interpolateBoundary;
                if (value == "none") input.boundary = prism::subdivision::BoundaryInterpolation::None;
                else if (value == "edgeOnly")
                    input.boundary = prism::subdivision::BoundaryInterpolation::EdgeOnly;
            }
            {
                using F = prism::subdivision::FaceVaryingInterpolation;
                std::string_view const value = source.faceVaryingLinearInterpolation;
                if (value == "none") input.faceVarying = F::None;
                else if (value == "cornersOnly") input.faceVarying = F::CornersOnly;
                else if (value == "cornersPlus2") input.faceVarying = F::CornersPlus2;
                else if (value == "boundaries") input.faceVarying = F::Boundaries;
                else if (value == "all") input.faceVarying = F::All;
            }
            if (!source.triangleSubdivisionRule.empty())
                input.smoothTriangles = source.triangleSubdivisionRule == "smooth";
            input.creaseIndices = source.creaseIndices;
            input.creaseLengths = source.creaseLengths;
            input.creaseSharpnesses = source.creaseSharpnesses;
            input.cornerIndices = source.cornerIndices;
            input.cornerSharpnesses = source.cornerSharpnesses;
            std::vector<float> uvs;
            const bool faceVaryingUvs = uvPv.interpolation == Interpolation::FaceVarying;
            const bool vertexUvs = uvPv.interpolation == Interpolation::Vertex ||
                uvPv.interpolation == Interpolation::Varying;
            auto appendUvs = [&](auto const *values, size_t expected) {
                if (uvPv.size != expected) return;
                uvs.reserve(expected * 2);
                for (size_t i = 0; i < expected; ++i) {
                    uvs.push_back(float(values[2 * i]));
                    uvs.push_back(float(values[2 * i + 1]));
                }
            };
            if (faceVaryingUvs || vertexUvs) {
                const size_t expected = faceVaryingUvs ? coarseIndices.size() : pointCount;
                if (uvPv.floatArray(2)) appendUvs(uvPv.floats(), expected);
                else if (uvPv.doubleArray(2)) appendUvs(uvPv.doubles(), expected);
            }
            input.uvs = uvs;
            input.uvPerPoint = vertexUvs;
            std::vector<prism::subdivision::FaceVaryingData> faceVaryingData;
            for (size_t e = 0; e < extras.size(); ++e) {
                NamedPrimvar const &extra = extras[e];
                if (extra.interpolation != Interpolation::FaceVarying || !extra.interpolable) continue;
                if (faceVaryingUvs && extra.components == 2 && extra.values == uvs) {
                    faceVaryingChannel[e] = kAsUvs;
                } else {
                    faceVaryingChannel[e] = int(faceVaryingData.size());
                    faceVaryingData.push_back({extra.values, extra.components});
                }
            }
            input.faceVaryingData = faceVaryingData;
            std::vector<float> pointData;
            if (pointDataStride) {
                pointData.resize(pointCount * size_t(pointDataStride));
                for (size_t e = 0; e < extras.size(); ++e) {
                    if (extraPointOffsets[e] < 0) continue;
                    const int n = extras[e].components;
                    for (size_t p = 0; p < pointCount; ++p)
                        for (int c = 0; c < n; ++c)
                            pointData[p * pointDataStride + extraPointOffsets[e] + c] = extras[e].values[p * n + c];
                }
                input.pointData = pointData;
                input.pointDataStride = pointDataStride;
            }
            input.keepRefinement = source.deforms;
            input.edges = edges;
            if (prism::subdivision::ValidTopology(input, pointCount)) refined = prism::subdivision::Refine(input);
            else info.invalidSubdivisionTopology = true;
        }
        if (refined.valid) {
            for (int p : refined.edgePoints)
                result.edgePoints.emplace_back(refined.points[3 * p], refined.points[3 * p + 1], refined.points[3 * p + 2]);
            points.type = PrimvarView::Type::Float;
            points.data = refined.points.data();
            points.size = refined.points.size() / 3;
            pointCount = points.size;
            normalPv = PrimvarView();
            if (!refined.uvs.empty()) {
                uvPv.type = PrimvarView::Type::Float;
                uvPv.components = 2;
                uvPv.array = true;
                uvPv.data = refined.uvs.data();
                uvPv.size = refined.uvs.size() / 2;
                uvPv.interpolation = Interpolation::FaceVarying;
            } else if (uvPv.interpolation != Interpolation::Constant) {
                uvPv = PrimvarView();
            }
        } else {
            info.subdivisionControlHull = true;
        }
    }
    // The points that decide each face's triangles: MeshSource::cutPoints, refined as the faces are.
    PrimvarView cutPoints = points;
    std::vector<float> cutCoarse, cutLimit, cutNormals;
    if ((source.cutPoints.floatArray(3) || source.cutPoints.doubleArray(3)) &&
        source.cutPoints.size == source.points.size) {
        int components = 0;
        if (!refined.valid) cutPoints = source.cutPoints;
        else if (refined.refinement && PrimvarFloats(source.cutPoints, &cutCoarse, &components) &&
                 prism::subdivision::EvaluateLimit(*refined.refinement, cutCoarse, cutLimit, cutNormals))
            cutPoints.data = cutLimit.data();
    }
    std::span<const int> const counts =
        refined.valid ? std::span<const int>(refined.faceVertexCounts) : coarseCounts;
    std::span<const int> const indices =
        refined.valid ? std::span<const int>(refined.faceVertexIndices) : coarseIndices;
    std::span<const int> const holes = refined.valid ? std::span<const int>() : coarseHoles;
    // The authored face of a (refined) face.
    auto coarseFace = [&](size_t face) {
        return refined.valid ? size_t(refined.coarseFaces[face]) : face;
    };
    // Face-varying integers of refined meshes are not blended: each authored
    // face keeps the value of its first corner.
    std::vector<size_t> firstCorners;
    if (refined.valid) {
        size_t corner = 0;
        for (int count : coarseCounts) {
            firstCorners.push_back(corner);
            corner += size_t(count);
        }
    }
    // Values of every extra primvar at one corner of a (refined) face.
    auto appendExtras = [&](std::vector<float> &out, size_t point, size_t cornerIndex, size_t face) {
        for (size_t e = 0; e < extras.size(); ++e) {
            auto const &extra = extras[e];
            const int n = extra.components;
            const float *values = nullptr;
            if (extraPointOffsets[e] >= 0) {
                values = refined.valid
                    ? refined.pointData.data() + point * pointDataStride + extraPointOffsets[e]
                    : extra.values.data() + point * n;
            } else if (extra.interpolation == Interpolation::FaceVarying) {
                const int channel = faceVaryingChannel[e];
                if (!refined.valid) values = extra.values.data() + cornerIndex * n;
                else if (channel == kAsUvs) values = refined.uvs.data() + cornerIndex * n;
                else if (channel >= 0) values = refined.faceVaryingData[channel].data() + cornerIndex * n;
                else values = extra.values.data() + firstCorners[coarseFace(face)] * n;
            } else if (extra.interpolation == Interpolation::Uniform) {
                values = extra.values.data() + coarseFace(face) * n;
            } else {
                values = extra.values.data();
            }
            out.insert(out.end(), values, values + n);
        }
    };
    const bool normalsAuthored = normalPv.floatArray(3) || normalPv.doubleArray(3);
    const size_t authoredNormalCount = normalsAuthored ? normalPv.size : 0;
    auto authoredNormalAt = [&](size_t i) -> Vec3d { return WidenedPoint(normalPv, i); };
    float const *authoredUvsFloat = uvPv.floatArray(2) ? uvPv.floats() : nullptr;
    double const *authoredUvsDouble = uvPv.doubleArray(2) ? uvPv.doubles() : nullptr;
    const size_t authoredUvCount = (authoredUvsFloat || authoredUvsDouble) ? uvPv.size : 0;

    const bool flip = source.orientation == "leftHanded";
    const Matrix4d geometryTransform(1.0);
    const bool mirrored = geometryTransform.determinant() < 0.0;
    const Matrix4d normalMatrix = geometryTransform.inverse().transpose();
    std::unordered_set<int> holeSet(holes.begin(), holes.end());

    // A polygon mesh (scheme none, or bilinear left unrefined) without normals
    // is faceted, as UsdGeomMesh specifies ("it should be treated and rendered
    // as faceted, with no attempt to compute smooth normals") and Storm renders
    // it: its corners keep their triangle's geometric normal. Other meshes left
    // unrefined accumulate one area-weighted coarse-face normal at each
    // referenced point where normals are missing, zero, or only partially
    // authored. Keep this in prototype space; placement applies the inverse
    // transpose later.
    const bool faceted = !refined.valid && (scheme == "none" || scheme == "bilinear");
    std::vector<Vec3d> generatedNormals(pointCount, Vec3d(0.0));
    size_t generatedCorner = 0;
    size_t triangleEstimate = 0;
    for (size_t face = 0; face < counts.size(); ++face) {
        const int count = counts[face];
        if (count < 3 || generatedCorner + count > indices.size()) {
            generatedCorner += std::max(0, count);
            continue;
        }
        // Counted only once its corners are present: a count beyond the
        // indices (corrupt topology) must not size the reservations below.
        triangleEstimate += count - 2;
        if (holeSet.count(static_cast<int>(face))) {
            generatedCorner += count;
            continue;
        }
        bool valid = true;
        for (int k = 0; k < count; ++k) {
            const int pi = indices[generatedCorner + k];
            valid &= pi >= 0 && static_cast<size_t>(pi) < pointCount;
        }
        if (valid) {
            const int p0 = indices[generatedCorner];
            const int p1 = indices[generatedCorner + 1];
            const int p2 = indices[generatedCorner + 2];
            Vec3d contribution = cross(
                pointAt(p1) - pointAt(p0), pointAt(p2) - pointAt(p0));
            if (flip) contribution = -contribution;
            for (int k = 0; k < count; ++k)
                generatedNormals[indices[generatedCorner + k]] += contribution;
        }
        generatedCorner += count;
    }
    if (refined.valid) {
        // Limit normals follow the winding of the authored faces.
        for (size_t i = 0; i < pointCount && 3 * i + 2 < refined.normals.size(); ++i) {
            Vec3d n(refined.normals[3 * i], refined.normals[3 * i + 1], refined.normals[3 * i + 2]);
            if (n.lengthSq() > 1e-20) generatedNormals[i] = flip ? -n : n;
        }
    }

    std::unique_ptr<Mesh, ConvertedMeshDeleter> mesh(new Mesh());
    mesh->primvarStride = extraStride;
    // USD doubleSided (default false), for prism:geometry:honorDoubleSided.
    mesh->single_sided_all = source.doubleSided ? !*source.doubleSided : true;
    for (size_t e = 0; e < extras.size(); ++e)
        mesh->primvars.push_back({extras[e].name, extras[e].components, extraOffsets[e], extras[e].texcoordSet});
    mesh->vertices.reserve(3 * triangleEstimate);
    mesh->normals.reserve(3 * triangleEstimate);
    mesh->texcoords.reserve(3 * triangleEstimate);
    mesh->indices.reserve(3 * triangleEstimate);
    std::vector<int> coarseFaces;
    coarseFaces.reserve(triangleEstimate);
    // A deforming refined surface: each vertex's refined point (Reevaluate).
    const bool reevaluated = refined.valid && refined.refinement;
    std::vector<unsigned> expandedPoints;
    // A deforming polygon mesh: MergeVertices' identities, each vertex's point, or a
    // value of its own where the normal is its triangle's.
    const bool byPoint = source.deforms && !reevaluated;
    std::vector<uint64_t> identities;
    // Reused across faces so ordinary faces allocate nothing.
    std::vector<Vec3d> facePoints;
    std::vector<std::array<int, 3>> triangles;
    size_t corner = 0;
    for (size_t face = 0; face < counts.size(); ++face) {
        const int count = counts[face];
        if (count < 3 || corner + count > indices.size()) {
            ++info.malformedFaceCount;
            corner += std::max(0, count);
            continue;
        }
        if (holeSet.count(static_cast<int>(face))) { corner += count; continue; }
        facePoints.clear();
        bool validFace = true;
        for (int k = 0; k < count; ++k) {
            int const pi = indices[corner + k];
            if (pi < 0 || static_cast<size_t>(pi) >= pointCount) {
                validFace = false;
                break;
            }
            facePoints.emplace_back(WidenedPoint(cutPoints, size_t(pi)));
        }
        if (!validFace) {
            ++info.malformedFaceCount;
            corner += count;
            continue;
        }
        triangles.resize(count - 2);
        size_t const triangleCount = TriangulatePolygon(
            facePoints.data(), facePoints.size(), triangles.data());
        if (triangleCount == 0) {
            ++info.degenerateFaceCount;
            corner += count;
            continue;
        }
        for (size_t t = 0; t < triangleCount; ++t) {
            std::array<int, 3> const &triangle = triangles[t];
            int local[3] = {triangle[0], triangle[1], triangle[2]};
            if (flip) std::swap(local[1], local[2]);
            Vec3d wp[3];
            size_t first = mesh->vertices.size();
            for (int v = 0; v < 3; ++v) {
                const size_t ci = corner + local[v];
                const int pi = indices[ci];
                wp[v] = geometryTransform.transform(pointAt(pi));
                mesh->vertices.emplace_back(static_cast<float>(wp[v][0]),
                                            static_cast<float>(wp[v][1]),
                                            static_cast<float>(wp[v][2]));
                if (reevaluated) expandedPoints.push_back(unsigned(pi));
                const size_t ui = PrimvarIndex(uvPv.interpolation, pi, ci, coarseFace(face));
                if (ui < authoredUvCount) {
                    if (authoredUvsFloat) {
                        mesh->texcoords.emplace_back(authoredUvsFloat[2 * ui],
                                                     authoredUvsFloat[2 * ui + 1]);
                    } else {
                        mesh->texcoords.emplace_back(
                            static_cast<float>(authoredUvsDouble[2 * ui]),
                            static_cast<float>(authoredUvsDouble[2 * ui + 1]));
                    }
                }
                else mesh->texcoords.emplace_back(0.0f, 0.0f);
                if (extraStride) appendExtras(mesh->primvarValues, size_t(pi), ci, face);
            }
            const Vec3d geometric = cross(wp[1] - wp[0], wp[2] - wp[0]).normalized();
            for (int v = 0; v < 3; ++v) {
                const size_t ci = corner + local[v];
                const int pi = indices[ci];
                const size_t ni = PrimvarIndex(normalPv.interpolation, pi, ci, coarseFace(face));
                Vec3d n = geometric;
                bool ownNormal = faceted;
                if (ni < authoredNormalCount) {
                    Vec3d authored = authoredNormalAt(ni);
                    if (authored.lengthSq() > 1e-20 &&
                        std::isfinite(authored.lengthSq())) {
                        n = normalMatrix.transformDir(authored).normalized();
                        if (flip != mirrored) n = -n;
                        ownNormal = false;
                    } else if (!faceted && generatedNormals[pi].lengthSq() > 1e-20 &&
                               std::isfinite(generatedNormals[pi].lengthSq())) {
                        n = generatedNormals[pi].normalized();
                    }
                } else if (!faceted && generatedNormals[pi].lengthSq() > 1e-20 &&
                           std::isfinite(generatedNormals[pi].lengthSq())) {
                    n = generatedNormals[pi].normalized();
                }
                mesh->normals.emplace_back(static_cast<float>(n[0]),
                                           static_cast<float>(n[1]),
                                           static_cast<float>(n[2]));
                if (byPoint) identities.push_back(ownNormal ? ~uint64_t(first + v) : uint64_t(pi));
            }
            mesh->indices.push_back(static_cast<unsigned int>(first));
            mesh->indices.push_back(static_cast<unsigned int>(first + 1));
            mesh->indices.push_back(static_cast<unsigned int>(first + 2));
            coarseFaces.push_back(static_cast<int>(coarseFace(face)));
        }
        corner += count;
    }
    if (mesh->indices.empty()) return result;

    // Merge only identical complete attribute tuples after tangent generation.
    // Keeping tangent sign in the key preserves mirrored UV seams and avoids
    // changing interpolated frames when positions/normals happen to match.
    //
    // Shared tangents (SubdivisionSettings::sharedTangents) merge first and
    // derive the tangents afterwards: the key then holds the handedness of the
    // corner's triangle UVs instead of its tangent, so mirrored UV seams still
    // split, and each merged vertex accumulates the tangents of its triangles.
    // Triangles with degenerate UVs count as right-handed (they add nothing to
    // a tangent; a vertex of only such triangles keeps the "no tangent" frame).
    const bool sharedTangents = SharesTangents(subdivision, tangentIndependent);
    std::vector<uint8_t> leftHanded;
    if (sharedTangents) leftHanded = CornerHandedness(*mesh);
    else mesh->ensureTangents();
    // Shared corners usually make the compact arrays far smaller than the
    // expanded ones; the authored point count is the closest cheap guess.
    // Tangents of their own depend on the points: those of a deforming mesh stay apart.
    if (sharedTangents || !byPoint)
        MergeVertices(*mesh, reevaluated ? &expandedPoints : nullptr, std::min(mesh->vertices.size(), pointCount),
                      leftHanded, identities);
    if (reevaluated) {
        auto reevaluation = std::make_shared<Reevaluation>();
        reevaluation->refinement = refined.refinement;
        reevaluation->faceCounts = refined.faceVertexCounts;
        reevaluation->faceIndices = refined.faceVertexIndices;
        reevaluation->points = std::move(expandedPoints);
        reevaluation->flip = flip;
        reevaluation->sharedTangents = sharedTangents;
        info.reevaluation = std::move(reevaluation);
    }
    if (sharedTangents) mesh->ensureTangents();  // tangents is empty: one per merged vertex
    info.coarseFaces = SharedFaceTable(std::move(coarseFaces));
    result.mesh = std::move(mesh);
    return result;
}

void FinishMesh(MeshConversion &result, Displacers const &displacers)
{
    if (!result.mesh) return;
    Mesh *const mesh = result.mesh.get();
    if (!displacers.empty()) {
        Displace(*mesh, displacers, result.info.coarseFaces);
        // Only this conversion owns the reevaluation so far.
        if (result.info.reevaluation) {
            auto reevaluation = std::const_pointer_cast<Reevaluation>(result.info.reevaluation);
            reevaluation->displacers = displacers;
            reevaluation->coarseFaces = result.info.coarseFaces;
        }
    }
    auto combine = [](size_t &seed, size_t valueHash) {
        seed ^= valueHash + size_t{0x9e3779b9} + (seed << 6) + (seed >> 2);
    };
    auto hashCombine = [&](size_t &seed, auto const &value) {
        using Value = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Value, float>) {
            // The bits, mixed: libstdc++ hashes a float's bytes through a
            // function call, which dominated the hash of a large mesh. Equal
            // values keep equal hashes (both zeros hash alike).
            const uint64_t bits = value == 0.0f ? 0u : std::bit_cast<uint32_t>(value);
            const uint64_t mixed = bits * uint64_t{0x9e3779b97f4a7c15};
            combine(seed, size_t(mixed ^ (mixed >> 32)));
        } else {
            combine(seed, std::hash<Value>{}(value));
        }
    };
    size_t geometryHash = 0;
    hashCombine(geometryHash, mesh->vertices.size());
    hashCombine(geometryHash, mesh->normals.size());
    hashCombine(geometryHash, mesh->texcoords.size());
    hashCombine(geometryHash, mesh->tangents.size());
    hashCombine(geometryHash, mesh->indices.size());
    for (Float3 const &v : mesh->vertices) {
        hashCombine(geometryHash, v.x()); hashCombine(geometryHash, v.y());
        hashCombine(geometryHash, v.z());
    }
    for (Float3 const &n : mesh->normals) {
        hashCombine(geometryHash, n.x()); hashCombine(geometryHash, n.y());
        hashCombine(geometryHash, n.z());
    }
    for (Float2 const &uv : mesh->texcoords) {
        hashCombine(geometryHash, uv.u()); hashCombine(geometryHash, uv.v());
    }
    for (float const value : mesh->tangents) hashCombine(geometryHash, value);
    for (auto const &primvar : mesh->primvars) {
        hashCombine(geometryHash, primvar.name);
        hashCombine(geometryHash, primvar.texcoordSet);
    }
    hashCombine(geometryHash, mesh->single_sided_all);
    for (float const value : mesh->primvarValues) hashCombine(geometryHash, value);
    for (unsigned int const index : mesh->indices) hashCombine(geometryHash, index);
    result.info.geometryHash = geometryHash;
}

size_t MalformedFaceCount(std::span<const int> faceVertexCounts, std::span<const int> faceVertexIndices,
                          std::span<const int> holes, size_t pointCount)
{
    // ConvertMesh's polygon loop: the same checks in the same order.
    const std::unordered_set<int> holeSet(holes.begin(), holes.end());
    size_t malformed = 0, corner = 0;
    for (size_t face = 0; face < faceVertexCounts.size(); ++face) {
        const int count = faceVertexCounts[face];
        if (count < 3 || corner + count > faceVertexIndices.size()) {
            ++malformed;
            corner += std::max(0, count);
            continue;
        }
        if (!holeSet.count(static_cast<int>(face)) &&
            !std::all_of(faceVertexIndices.begin() + corner, faceVertexIndices.begin() + corner + count,
                         [&](int index) { return index >= 0 && static_cast<size_t>(index) < pointCount; }))
            ++malformed;
        corner += count;
    }
    return malformed;
}

std::string InvalidSubdivisionTopologyWarning(std::string_view path)
{
    return std::format("PrismRT: mesh <{}> has invalid subdivision topology (face vertex counts, indices or holes "
                       "do not match its points); rendered unrefined", path);
}

std::string MalformedFacesWarning(std::string_view path, size_t count)
{
    return std::format("PrismRT: mesh <{}> skipped {} malformed faces", path, count);
}

} // namespace prism::mesh
