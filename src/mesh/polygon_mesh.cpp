#include "polygon_mesh.h"
#include "triangulation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <unordered_set>

namespace prism::mesh {
namespace {

// GfVec3f's arithmetic: float components; division by a double reciprocal.
struct Vec3f {
    float v[3] = {0.f, 0.f, 0.f};
    Vec3f() = default;
    Vec3f(float x, float y, float z) : v{x, y, z} {}
    float operator[](size_t i) const { return v[i]; }
    Vec3f operator-(Vec3f const& o) const { return Vec3f(v[0] - o[0], v[1] - o[1], v[2] - o[2]); }
    Vec3f operator-() const { return Vec3f(-v[0], -v[1], -v[2]); }
    Vec3f& operator+=(Vec3f const& o)
    {
        v[0] += o[0]; v[1] += o[1]; v[2] += o[2];
        return *this;
    }
    float lengthSq() const { return v[0] * v[0] + v[1] * v[1] + v[2] * v[2]; }
    float length() const { return std::sqrt(lengthSq()); }
    // GfVec3f::operator/(double): *this * (1.0 / s), each component through
    // float *= double.
    Vec3f operator/(double s) const
    {
        const double r = 1.0 / s;
        Vec3f result(*this);
        result.v[0] *= r; result.v[1] *= r; result.v[2] *= r;
        return result;
    }
};

// GfCross.
Vec3f Cross(Vec3f const& a, Vec3f const& b)
{
    return Vec3f(a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]);
}

// A float or double array of `n` components as floats (GfVecNf(GfVecNd));
// empty for anything else.
std::vector<float> FloatArray(PrimvarView const& view, int n)
{
    std::vector<float> result;
    if (view.floatArray(n)) {
        result.assign(view.floats(), view.floats() + view.size * size_t(n));
    } else if (view.doubleArray(n)) {
        result.resize(view.size * size_t(n));
        for (size_t i = 0; i < result.size(); ++i) result[i] = static_cast<float>(view.doubles()[i]);
    }
    return result;
}

// Transform and normalize a normal (in double, as GfMatrix4d::TransformDir).
Float3 TransformNormal(Vec3f const& n, Matrix4d const& normalMatrix)
{
    Vec3d tn = normalMatrix.transformDir(Vec3d(n[0], n[1], n[2]));
    const double len = tn.length();
    if (len > 0.0) tn /= len;
    return Float3(static_cast<float>(tn[0]), static_cast<float>(tn[1]), static_cast<float>(tn[2]));
}

// The triangles of one face, as positions among its corners: ears clipped as the Hydra conversion
// clips them, so a concave face is not filled outside its outline. A face that cannot be cut (no
// area, self-intersecting) keeps the fan, as a triangle does. `reverse` swaps the winding.
void Triangulate(std::vector<std::array<int, 3>>& out, std::vector<Vec3d> const& points, bool reverse)
{
    const size_t count = points.size();
    out.resize(count - 2);
    size_t written = count > 3 ? TriangulatePolygon(points.data(), count, out.data()) : 0;
    if (written == 0)
        for (int i = 1; i + 1 < static_cast<int>(count); ++i) out[written++] = {0, i, i + 1};
    out.resize(written);
    if (reverse)
        for (auto& triangle : out) std::swap(triangle[1], triangle[2]);
}

} // namespace

bool BuildPolygonMesh(MeshSource const& source, Matrix4d const& world, Mesh& out, std::vector<int>& coarseFaces,
                      bool mergeCorners, PrimvarView const* cutPoints, bool mergePoints)
{
    const std::vector<float> pointData = FloatArray(source.points, 3);
    const size_t pointCount = pointData.size() / 3;
    auto pointAt = [&](size_t i) { return Vec3f(pointData[3 * i], pointData[3 * i + 1], pointData[3 * i + 2]); };
    std::span<const int> counts = source.faceVertexCounts;
    std::span<const int> indices = source.faceVertexIndices;
    if (pointCount == 0 || counts.empty()) return false;
    const bool leftHanded = source.orientation == "leftHanded";
    const Matrix4d normalMatrix = world.inverse().transpose();
    // The points are transformed to world space, where a mirroring transform
    // reverses the winding of the triangles: reversing it again keeps the
    // side the authored winding (and orientation) names the front, as
    // UsdGeom defines it in the mesh's own space.
    const bool reverse = leftHanded != (world.determinant() < 0.0);
    std::unordered_set<int> holes(source.holeIndices.begin(), source.holeIndices.end());
    // Faces with a valid winding: three corners or more, inside the arrays.
    std::vector<uint8_t> valid(counts.size(), 0);
    {
        size_t corner = 0;
        for (size_t face = 0; face < counts.size(); ++face) {
            const int count = counts[face];
            bool ok = count >= 3 && corner + size_t(count) <= indices.size() && !holes.count(int(face));
            for (int k = 0; ok && k < count; ++k)
                ok = indices[corner + k] >= 0 && size_t(indices[corner + k]) < pointCount;
            valid[face] = ok;
            corner += size_t(std::max(0, count));
        }
    }
    const std::vector<NamedPrimvar> extras = NamedPrimvars(source, pointCount, counts.size(), indices.size());
    const std::vector<float> uvs = FloatArray(source.uvs, 2);
    const std::vector<float> normals = FloatArray(source.normals, 3);
    const size_t uvCount = uvs.size() / 2, normalCount = normals.size() / 3;
    const Interpolation uvInterpolation = source.uvs.interpolation;
    const Interpolation normalInterpolation = source.normals.interpolation;
    auto perCorner = [](Interpolation interpolation) {
        return interpolation == Interpolation::FaceVarying || interpolation == Interpolation::Uniform;
    };
    bool expand = (uvCount && perCorner(uvInterpolation)) || (normalCount && perCorner(normalInterpolation));
    // A polygon mesh (scheme none or bilinear) without normals is faceted, as
    // UsdGeomMesh specifies and Storm renders it: corners with no usable
    // normal take their triangle's geometric normal, as the Hydra conversion
    // (PrepareMesh) gives them, so such faces get a vertex per triangle
    // corner. Other schemes keep the generated area-weighted normals.
    const std::string_view scheme = source.subdivisionScheme;
    const bool faceted = scheme.empty() || scheme == "none" || scheme == "bilinear";
    auto authoredAt = [&](size_t point, size_t corner, size_t face) {
        const size_t index = PrimvarIndex(normalInterpolation, point, corner, face);
        if (index >= normalCount) return false;
        const Vec3f n(normals[3 * index], normals[3 * index + 1], normals[3 * index + 2]);
        const float lengthSq = n.lengthSq();
        return lengthSq > 1e-20f && std::isfinite(lengthSq);
    };
    std::vector<uint8_t> facetedFace(counts.size(), 0);
    if (faceted) {
        size_t corner = 0;
        for (size_t face = 0; face < counts.size(); ++face) {
            const int count = counts[face];
            if (valid[face]) {
                for (int k = 0; k < count && !facetedFace[face]; ++k)
                    facetedFace[face] = !authoredAt(size_t(indices[corner + k]), corner + k, face);
                expand |= facetedFace[face] != 0;
            }
            corner += size_t(std::max(0, count));
        }
    }
    for (auto const& extra : extras)
        expand |= extra.interpolation == Interpolation::FaceVarying || extra.interpolation == Interpolation::Uniform;

    // Area-weighted per-point normals of the authored winding.
    std::vector<Vec3f> generated(pointCount, Vec3f(0.f, 0.f, 0.f));
    {
        size_t corner = 0;
        for (size_t face = 0; face < counts.size(); ++face) {
            const int count = counts[face];
            if (valid[face]) {
                const int i0 = indices[corner], i1 = indices[corner + 1], i2 = indices[corner + 2];
                Vec3f fn = Cross(pointAt(size_t(i1)) - pointAt(size_t(i0)), pointAt(size_t(i2)) - pointAt(size_t(i0)));
                if (leftHanded) fn = -fn;
                for (int k = 0; k < count; ++k) generated[size_t(indices[corner + k])] += fn;
            }
            corner += size_t(std::max(0, count));
        }
        for (auto& n : generated) {
            const float length = n.length();
            n = length > 0.f ? n / length : Vec3f(0.f, 1.f, 0.f);
        }
    }
    // The shading normal at a corner: authored where it is usable (negated
    // for leftHanded meshes), otherwise generated.
    auto normalAt = [&](size_t point, size_t corner, size_t face) {
        if (authoredAt(point, corner, face)) {
            const size_t index = PrimvarIndex(normalInterpolation, point, corner, face);
            const Vec3f n(normals[3 * index], normals[3 * index + 1], normals[3 * index + 2]);
            return TransformNormal(leftHanded ? -n : n, normalMatrix);
        }
        return TransformNormal(generated[point], normalMatrix);
    };
    auto uvAt = [&](size_t point, size_t corner, size_t face) {
        const size_t index = PrimvarIndex(uvInterpolation, point, corner, face);
        return index < uvCount ? Float2(uvs[2 * index], uvs[2 * index + 1]) : Float2(0.f, 0.f);
    };
    int stride = 0;
    for (auto const& extra : extras) {
        out.primvars.push_back({extra.name, extra.components, stride, extra.texcoordSet});
        stride += extra.components;
    }
    out.primvarStride = stride;
    auto appendExtras = [&](size_t point, size_t corner, size_t face) {
        for (auto const& extra : extras) {
            const size_t n = size_t(extra.components);
            const size_t element = extra.interpolation == Interpolation::Constant ? 0
                : PrimvarIndex(extra.interpolation, point, corner, face);
            out.primvarValues.insert(out.primvarValues.end(), extra.values.begin() + element * n,
                                     extra.values.begin() + (element + 1) * n);
        }
    };
    auto position = [&](size_t point) {
        const Vec3d p = world.transform(Vec3d(pointData[3 * point], pointData[3 * point + 1], pointData[3 * point + 2]));
        return Float3(static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]));
    };

    std::vector<float> cutData = cutPoints ? FloatArray(*cutPoints, 3) : std::vector<float>();
    if (cutData.size() != pointData.size()) cutData.clear();
    std::vector<float> const& shape = cutData.empty() ? pointData : cutData;
    std::vector<Vec3d> facePoints;
    std::vector<std::array<int, 3>> triangles;
    // Fills `triangles` for the face of `count` corners starting at `first`.
    auto triangulate = [&](size_t first, int count) {
        facePoints.clear();
        for (int k = 0; k < count; ++k) {
            const size_t i = 3 * size_t(indices[first + size_t(k)]);
            facePoints.emplace_back(shape[i], shape[i + 1], shape[i + 2]);
        }
        Triangulate(triangles, facePoints, reverse);
    };

    std::vector<unsigned int> corners;
    size_t corner = 0;
    if (expand) {
        // As ConvertMesh's: the corners of a deforming mesh merge by point, except where
        // the normal is their triangle's.
        std::vector<uint64_t> identities;
        // The arrays' final sizes, reserved: grown corner by corner they would hold up to twice
        // their size until merged, for every mesh converting at the same time.
        size_t expandedVertices = 0, expandedTriangles = 0;
        for (size_t face = 0; face < counts.size(); ++face) {
            if (!valid[face]) continue;
            const size_t count = size_t(counts[face]);
            const size_t faceTriangles = count >= 3 ? count - 2 : 0;
            expandedVertices += facetedFace[face] ? 3 * faceTriangles : count;
            expandedTriangles += faceTriangles;
        }
        out.vertices.reserve(out.vertices.size() + expandedVertices);
        out.texcoords.reserve(out.texcoords.size() + expandedVertices);
        out.normals.reserve(out.normals.size() + expandedVertices);
        out.indices.reserve(out.indices.size() + 3 * expandedTriangles);
        coarseFaces.reserve(coarseFaces.size() + expandedTriangles);
        if (stride) out.primvarValues.reserve(out.primvarValues.size() + expandedVertices * size_t(stride));
        for (size_t face = 0; face < counts.size(); ++face) {
            const int count = counts[face];
            if (valid[face] && facetedFace[face]) {
                triangulate(corner, count);
                for (auto const& triangle : triangles) {
                    Vec3d p[3];
                    for (int v = 0; v < 3; ++v) {
                        const Float3 q = position(size_t(indices[corner + size_t(triangle[size_t(v)])]));
                        p[v] = Vec3d(q.x(), q.y(), q.z());
                    }
                    Vec3d geometric = cross(p[1] - p[0], p[2] - p[0]);
                    const double length = geometric.length();
                    for (int v = 0; v < 3; ++v) {
                        const size_t k = size_t(triangle[size_t(v)]);
                        const size_t point = size_t(indices[corner + k]);
                        out.indices.push_back(static_cast<unsigned int>(out.vertices.size()));
                        if (source.deforms)
                            identities.push_back(authoredAt(point, corner + k, face) ? uint64_t(point)
                                                                                     : ~uint64_t(out.vertices.size()));
                        out.vertices.push_back(position(point));
                        out.texcoords.push_back(uvAt(point, corner + k, face));
                        if (authoredAt(point, corner + k, face) || !(length > 0.0) || !std::isfinite(length))
                            out.normals.push_back(normalAt(point, corner + k, face));
                        else
                            out.normals.push_back(Float3(static_cast<float>(geometric[0] / length),
                                                         static_cast<float>(geometric[1] / length),
                                                         static_cast<float>(geometric[2] / length)));
                        if (stride) appendExtras(point, corner + k, face);
                    }
                }
                coarseFaces.insert(coarseFaces.end(), triangles.size(), int(face));
            } else if (valid[face]) {
                corners.clear();
                for (int k = 0; k < count; ++k) {
                    const size_t point = size_t(indices[corner + k]);
                    corners.push_back(static_cast<unsigned int>(out.vertices.size()));
                    if (source.deforms) identities.push_back(uint64_t(point));
                    out.vertices.push_back(position(point));
                    out.texcoords.push_back(uvAt(point, corner + k, face));
                    out.normals.push_back(normalAt(point, corner + k, face));
                    if (stride) appendExtras(point, corner + k, face);
                }
                triangulate(corner, count);
                for (auto const& triangle : triangles)
                    for (int k : triangle) out.indices.push_back(corners[size_t(k)]);
                coarseFaces.insert(coarseFaces.end(), triangles.size(), int(face));
            }
            corner += size_t(std::max(0, count));
        }
        // One vertex per distinct corner; the tangents are derived over them later.
        if (mergeCorners && !out.indices.empty())
            MergeVertices(out, nullptr, std::min(out.vertices.size(), pointCount), CornerHandedness(out),
                          identities);
    } else {
        out.vertices.reserve(pointCount);
        for (size_t point = 0; point < pointCount; ++point) {
            out.vertices.push_back(position(point));
            out.normals.push_back(normalAt(point, 0, 0));
            out.texcoords.push_back(uvAt(point, 0, 0));
            if (stride) appendExtras(point, 0, 0);
        }
        for (size_t face = 0; face < counts.size(); ++face) {
            const int count = counts[face];
            if (valid[face]) {
                triangulate(corner, count);
                for (auto const& triangle : triangles)
                    for (int k : triangle) out.indices.push_back(static_cast<unsigned int>(indices[corner + size_t(k)]));
                coarseFaces.insert(coarseFaces.end(), triangles.size(), int(face));
            }
            corner += size_t(std::max(0, count));
        }
        // As the merge above: a point between mirrored UVs gets a vertex per handedness.
        if (mergeCorners) SplitMirroredVertices(out);
        if (mergeCorners && mergePoints && !source.deforms)
            MergeVertices(out, nullptr, out.vertices.size(), CornerHandedness(out));
    }
    out.single_sided_all = source.doubleSided ? !*source.doubleSided : true;
    return !out.indices.empty();
}

} // namespace prism::mesh
