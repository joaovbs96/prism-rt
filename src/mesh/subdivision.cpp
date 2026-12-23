#include "subdivision.h"

#include <opensubdiv/far/primvarRefiner.h>
#include <opensubdiv/far/stencilTable.h>
#include <opensubdiv/far/stencilTableFactory.h>
#include <opensubdiv/far/topologyDescriptor.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <unordered_map>

namespace prism::subdivision {

namespace {

using namespace OpenSubdiv;

template <int N>
struct Value {
    float v[N];
    void Clear(void* = nullptr) { std::fill(v, v + N, 0.0f); }
    // Each product rounded on its own (no fused multiply-add, which Clang
    // forms on arm64 and MSVC does not): corners merge by exact position, so
    // the refined points must round alike on every platform and path.
    void AddWithWeight(Value const& source, float weight)
    {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
        for (int i = 0; i < N; ++i) v[i] += weight * source.v[i];
    }
};

// A run of `stride` floats per element in one buffer, for OpenSubdiv's
// primvar refinement of data whose size is known only at run time.
struct StridedBuffer {
    float* data = nullptr;
    int stride = 0;
    struct Element {
        float* v;
        int n;
        void Clear(void* = nullptr) { std::fill(v, v + n, 0.0f); }
        void AddWithWeight(Element const& source, float weight)
        {
#if defined(__clang__)
#pragma clang fp contract(off)  // as Value::AddWithWeight
#endif
            for (int i = 0; i < n; ++i) v[i] += weight * source.v[i];
        }
    };
    Element operator[](int i) const { return {data + size_t(i) * stride, stride}; }
};

Sdc::SchemeType SchemeType(Scheme scheme)
{
    switch (scheme) {
    case Scheme::Loop: return Sdc::SCHEME_LOOP;
    case Scheme::Bilinear: return Sdc::SCHEME_BILINEAR;
    default: return Sdc::SCHEME_CATMARK;
    }
}

Sdc::Options SchemeOptions(Input const& input)
{
    Sdc::Options options;
    switch (input.boundary) {
    case BoundaryInterpolation::None: options.SetVtxBoundaryInterpolation(Sdc::Options::VTX_BOUNDARY_NONE); break;
    case BoundaryInterpolation::EdgeOnly:
        options.SetVtxBoundaryInterpolation(Sdc::Options::VTX_BOUNDARY_EDGE_ONLY);
        break;
    default: options.SetVtxBoundaryInterpolation(Sdc::Options::VTX_BOUNDARY_EDGE_AND_CORNER); break;
    }
    switch (input.faceVarying) {
    case FaceVaryingInterpolation::None: options.SetFVarLinearInterpolation(Sdc::Options::FVAR_LINEAR_NONE); break;
    case FaceVaryingInterpolation::CornersOnly:
        options.SetFVarLinearInterpolation(Sdc::Options::FVAR_LINEAR_CORNERS_ONLY);
        break;
    case FaceVaryingInterpolation::CornersPlus2:
        options.SetFVarLinearInterpolation(Sdc::Options::FVAR_LINEAR_CORNERS_PLUS2);
        break;
    case FaceVaryingInterpolation::Boundaries:
        options.SetFVarLinearInterpolation(Sdc::Options::FVAR_LINEAR_BOUNDARIES);
        break;
    case FaceVaryingInterpolation::All: options.SetFVarLinearInterpolation(Sdc::Options::FVAR_LINEAR_ALL); break;
    default: options.SetFVarLinearInterpolation(Sdc::Options::FVAR_LINEAR_CORNERS_PLUS1); break;
    }
    options.SetTriangleSubdivision(input.smoothTriangles ? Sdc::Options::TRI_SUB_SMOOTH
                                                         : Sdc::Options::TRI_SUB_CATMARK);
    return options;
}

// The last level's points along the authored edges that start at `corners`.
std::vector<int> PointsAlong(Far::TopologyRefiner const& refiner, int level, std::span<const int> faceVertexCounts,
                             std::span<const int> corners)
{
    std::vector<int> result;
    if (corners.empty()) return result;
    std::vector<int> firstCorner{0};
    for (int count : faceVertexCounts) firstCorner.push_back(firstCorner.back() + count);
    for (int corner : corners) {
        const int face = int(std::upper_bound(firstCorner.begin(), firstCorner.end(), corner) - firstCorner.begin()) - 1;
        const int k = corner - firstCorner[size_t(face)];
        Far::ConstIndexArray vertices = refiner.GetLevel(0).GetFaceVertices(face);
        // The points along the edge at each level, and the edges between them.
        std::vector<int> points{vertices[k], vertices[(k + 1) % vertices.size()]};
        std::vector<int> edges{refiner.GetLevel(0).GetFaceEdges(face)[k]};
        for (int l = 0; l < level; ++l) {
            Far::TopologyLevel const& parent = refiner.GetLevel(l);
            Far::TopologyLevel const& child = refiner.GetLevel(l + 1);
            std::vector<int> childPoints{parent.GetVertexChildVertex(points[0])}, childEdges;
            for (size_t e = 0; e < edges.size(); ++e) {
                Far::ConstIndexArray halves = parent.GetEdgeChildEdges(edges[e]);
                Far::ConstIndexArray ends = child.GetEdgeVertices(halves[0]);
                const int first = ends[0] == childPoints.back() || ends[1] == childPoints.back() ? 0 : 1;
                childEdges.insert(childEdges.end(), {halves[first], halves[1 - first]});
                childPoints.insert(childPoints.end(), {parent.GetEdgeChildVertex(edges[e]),
                                                       parent.GetVertexChildVertex(points[e + 1])});
            }
            points = std::move(childPoints);
            edges = std::move(childEdges);
        }
        result.insert(result.end(), points.begin(), points.end());
    }
    return result;
}

// The limit positions and unit normals of the last level's vertices.
void LimitOf(Far::TopologyRefiner const& refiner, int level, Value<3> const* last, std::vector<float>& points,
             std::vector<float>& normals)
{
    const int vertexCount = refiner.GetLevel(level).GetNumVertices();
    const size_t limitCount = size_t(vertexCount);
    std::vector<Value<3>> limit(limitCount), du(limitCount), dv(limitCount);
    Far::PrimvarRefiner(refiner).Limit(last, limit, du, dv);
    points.resize(size_t(vertexCount) * 3);
    normals.resize(size_t(vertexCount) * 3);
    for (int v = 0; v < vertexCount; ++v) {
        for (int k = 0; k < 3; ++k) points[3 * v + k] = limit[v].v[k];
        const float* a = du[v].v;
        const float* b = dv[v].v;
        float n[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
        const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        for (int k = 0; k < 3; ++k) normals[3 * v + k] = length > 0.0f && std::isfinite(length) ? n[k] / length : 0.0f;
    }
}

// A face-varying topology channel: corners of one point with equal values
// (`components` floats per corner) share one.
struct FaceVaryingValues {
    std::vector<int> indices; // per corner
    std::vector<float> values;
};

FaceVaryingValues ShareValues(std::span<const int> points, std::span<const float> corners, int components)
{
    auto at = [&](size_t c) { return corners.data() + c * size_t(components); };
    auto hash = [&](size_t c) {
        uint64_t h = uint64_t(points[c]);
        for (int k = 0; k < components; ++k)
            h = (h ^ std::bit_cast<uint32_t>(at(c)[k])) * 0x9e3779b97f4a7c15ull;
        return size_t(h ^ (h >> 32));
    };
    auto equal = [&](size_t a, size_t b) {
        return points[a] == points[b] && std::memcmp(at(a), at(b), size_t(components) * sizeof(float)) == 0;
    };
    std::unordered_map<size_t, int, decltype(hash), decltype(equal)> shared(points.size(), hash, equal);
    FaceVaryingValues result;
    result.indices.resize(points.size());
    for (size_t c = 0; c < points.size(); ++c) {
        auto [found, inserted] = shared.emplace(c, int(result.values.size() / size_t(components)));
        if (inserted) result.values.insert(result.values.end(), at(c), at(c) + components);
        result.indices[c] = found->second;
    }
    return result;
}

} // namespace

class Refinement {
public:
    std::unique_ptr<Far::TopologyRefiner> refiner;
    std::unique_ptr<Far::StencilTable const> stencils;  // authored points to the last level
    int level = 0;
    int points = 0;
};

bool EvaluateLimit(Refinement const& refinement, std::span<const float> points, std::vector<float>& limitPoints,
                   std::vector<float>& limitNormals)
{
    if (!refinement.refiner || !refinement.stencils || points.size() != size_t(refinement.points) * 3) return false;
    std::vector<Value<3>> coarse(size_t(refinement.points));
    for (int p = 0; p < refinement.points; ++p)
        coarse[size_t(p)] = {{points[3 * size_t(p)], points[3 * size_t(p) + 1], points[3 * size_t(p) + 2]}};
    std::vector<Value<3>> last(size_t(refinement.stencils->GetNumStencils()));
    refinement.stencils->UpdateValues(coarse.data(), last.data());
    LimitOf(*refinement.refiner, refinement.level, last.data(), limitPoints, limitNormals);
    return true;
}

size_t RefinedFaceCount(std::span<const int> faceVertexCounts, Scheme scheme, int level)
{
    if (level <= 0) return faceVertexCounts.size();
    const size_t perLevel = size_t(1) << (2 * (level - 1)); // 4^(level-1)
    size_t total = 0;
    for (int count : faceVertexCounts) {
        if (count < 3) continue;
        // The first level splits an n-gon into n quads (Catmull-Clark,
        // bilinear) or a triangle into 4 (Loop); later levels quadruple.
        const size_t first = scheme == Scheme::Loop ? 4 : (count == 4 ? 4 : size_t(count));
        total += first * perLevel;
    }
    return total;
}

bool ValidTopology(Input const& input, size_t pointCount)
{
    const auto inRange = [&](int index) { return index >= 0 && size_t(index) < pointCount; };
    size_t corners = 0;
    for (int count : input.faceVertexCounts) {
        if (count < 3) return false;
        corners += size_t(count);
    }
    if (corners != input.faceVertexIndices.size()) return false;
    if (!std::all_of(input.faceVertexIndices.begin(), input.faceVertexIndices.end(), inRange)) return false;
    if (!std::all_of(input.creaseIndices.begin(), input.creaseIndices.end(), inRange)) return false;
    if (!std::all_of(input.cornerIndices.begin(), input.cornerIndices.end(), inRange)) return false;
    const size_t faces = input.faceVertexCounts.size();
    return std::all_of(input.holes.begin(), input.holes.end(), [&](int f) { return f >= 0 && size_t(f) < faces; });
}

Output Refine(Input const& input)
{
    Output output;
    const int pointCount = int(input.points.size() / 3);
    if (input.level <= 0 || pointCount == 0 || input.faceVertexCounts.empty()) return output;
    if (!ValidTopology(input, size_t(pointCount))) return output;

    Scheme scheme = input.scheme;
    if (scheme == Scheme::Loop &&
        std::any_of(input.faceVertexCounts.begin(), input.faceVertexCounts.end(), [](int c) { return c != 3; }))
        scheme = Scheme::CatmullClark; // Loop needs triangles

    Far::TopologyDescriptor descriptor;
    descriptor.numVertices = pointCount;
    descriptor.numFaces = int(input.faceVertexCounts.size());
    descriptor.numVertsPerFace = input.faceVertexCounts.data();
    descriptor.vertIndicesPerFace = input.faceVertexIndices.data();

    // USD creases are chains of vertices with one sharpness per chain or one
    // per edge; OpenSubdiv takes edges.
    std::vector<int> creasePairs;
    std::vector<float> creaseWeights;
    {
        size_t offset = 0;
        size_t edgeCount = 0;
        for (int length : input.creaseLengths) edgeCount += size_t(std::max(0, length - 1));
        const bool perEdge = input.creaseSharpnesses.size() == edgeCount &&
            input.creaseSharpnesses.size() != input.creaseLengths.size();
        size_t edge = 0;
        for (size_t c = 0; c < input.creaseLengths.size(); ++c) {
            const int length = input.creaseLengths[c];
            for (int k = 0; k + 1 < length; ++k, ++edge) {
                if (offset + k + 1 >= input.creaseIndices.size()) break;
                creasePairs.push_back(input.creaseIndices[offset + k]);
                creasePairs.push_back(input.creaseIndices[offset + k + 1]);
                const size_t s = perEdge ? edge : c;
                creaseWeights.push_back(s < input.creaseSharpnesses.size() ? input.creaseSharpnesses[s] : 10.0f);
            }
            offset += size_t(std::max(0, length));
        }
    }
    descriptor.numCreases = int(creaseWeights.size());
    descriptor.creaseVertexIndexPairs = creasePairs.data();
    descriptor.creaseWeights = creaseWeights.data();
    const size_t corners = std::min(input.cornerIndices.size(), input.cornerSharpnesses.size());
    descriptor.numCorners = int(corners);
    descriptor.cornerVertexIndices = input.cornerIndices.data();
    descriptor.cornerWeights = input.cornerSharpnesses.data();
    descriptor.numHoles = int(input.holes.size());
    descriptor.holeIndices = input.holes.data();

    // Face-varying channels: the texture coordinates first, when there are
    // any, then Input::faceVaryingData.
    std::vector<FaceVaryingValues> shared;
    const bool hasUvs = input.uvPerPoint ? input.uvs.size() == size_t(pointCount) * 2
                                         : input.uvs.size() == input.faceVertexIndices.size() * 2;
    if (hasUvs) {
        if (input.uvPerPoint) {
            shared.push_back({{input.faceVertexIndices.begin(), input.faceVertexIndices.end()},
                              {input.uvs.begin(), input.uvs.end()}});
        } else {
            shared.push_back(ShareValues(input.faceVertexIndices, input.uvs, 2));
        }
    }
    const size_t firstData = shared.size();
    for (FaceVaryingData const& data : input.faceVaryingData)
        shared.push_back(ShareValues(input.faceVertexIndices, data.values, data.components));
    std::vector<Far::TopologyDescriptor::FVarChannel> channels(shared.size());
    for (size_t c = 0; c < shared.size(); ++c) {
        const int components = c < firstData ? 2 : input.faceVaryingData[c - firstData].components;
        channels[c].numValues = int(shared[c].values.size() / size_t(components));
        channels[c].valueIndices = shared[c].indices.data();
    }
    descriptor.numFVarChannels = int(channels.size());
    descriptor.fvarChannels = channels.data();

    using Factory = Far::TopologyRefinerFactory<Far::TopologyDescriptor>;
    std::unique_ptr<Far::TopologyRefiner> refiner(
        Factory::Create(descriptor, Factory::Options(SchemeType(scheme), SchemeOptions(input))));
    if (!refiner) return output;
    const int level = std::min(input.level, 8);
    Far::TopologyRefiner::UniformOptions uniform(level);
    uniform.fullTopologyInLastLevel = true; // needed by the limit evaluation
    refiner->RefineUniform(uniform);

    std::vector<Value<3>> vertices(size_t(refiner->GetNumVerticesTotal()));
    for (int p = 0; p < pointCount; ++p)
        vertices[p] = {{input.points[3 * p], input.points[3 * p + 1], input.points[3 * p + 2]}};
    std::vector<Value<2>> fvar;
    if (hasUvs) {
        fvar.resize(size_t(refiner->GetNumFVarValuesTotal(0)));
        for (size_t i = 0; i < shared[0].values.size() / 2; ++i)
            fvar[i] = {{shared[0].values[2 * i], shared[0].values[2 * i + 1]}};
    }
    Far::PrimvarRefiner primvars(*refiner);
    Value<3>* source = vertices.data();
    Value<2>* fvarSource = fvar.data();
    for (int l = 1; l <= level; ++l) {
        Value<3>* destination = source + refiner->GetLevel(l - 1).GetNumVertices();
        primvars.Interpolate(l, source, destination);
        source = destination;
        if (hasUvs) {
            Value<2>* fvarDestination = fvarSource + refiner->GetLevel(l - 1).GetNumFVarValues(0);
            primvars.InterpolateFaceVarying(l, fvarSource, fvarDestination, 0);
            fvarSource = fvarDestination;
        }
    }

    // Named per-point data follows the vertex refinement.
    std::vector<float> pointData;
    const int stride = input.pointDataStride;
    const bool hasPointData = stride > 0 && input.pointData.size() == size_t(pointCount) * size_t(stride);
    if (hasPointData) {
        pointData.assign(size_t(refiner->GetNumVerticesTotal()) * stride, 0.0f);
        std::copy(input.pointData.begin(), input.pointData.end(), pointData.begin());
        size_t offset = 0;
        for (int l = 1; l <= level; ++l) {
            const size_t next = offset + size_t(refiner->GetLevel(l - 1).GetNumVertices());
            StridedBuffer source{pointData.data() + offset * stride, stride};
            StridedBuffer destination{pointData.data() + next * stride, stride};
            primvars.Interpolate(l, source, destination);
            offset = next;
        }
        std::vector<float> limitData(size_t(refiner->GetLevel(level).GetNumVertices()) * stride, 0.0f);
        StridedBuffer source{pointData.data() + offset * stride, stride};
        StridedBuffer destination{limitData.data(), stride};
        primvars.Limit(source, destination);
        output.pointData = std::move(limitData);
    }

    Far::TopologyLevel const& last = refiner->GetLevel(level);
    const int vertexCount = last.GetNumVertices();
    const size_t limitCount = size_t(vertexCount);
    std::vector<Value<3>> limit(limitCount), du(limitCount), dv(limitCount);
    primvars.Limit(source, limit, du, dv);
    std::vector<Value<2>> limitUvs;
    if (hasUvs) {
        limitUvs.resize(size_t(last.GetNumFVarValues(0)));
        primvars.LimitFaceVarying(fvarSource, limitUvs, 0);
    }

    // The further channels, to their limit values as the uvs are.
    std::vector<std::vector<float>> limitData(input.faceVaryingData.size());
    for (size_t d = 0; d < limitData.size(); ++d) {
        const int channel = int(firstData + d);
        const int n = input.faceVaryingData[d].components;
        std::vector<float> values(size_t(refiner->GetNumFVarValuesTotal(channel)) * n);
        std::copy(shared[channel].values.begin(), shared[channel].values.end(), values.begin());
        size_t offset = 0;
        for (int l = 1; l <= level; ++l) {
            const size_t next = offset + size_t(refiner->GetLevel(l - 1).GetNumFVarValues(channel));
            StridedBuffer from{values.data() + offset * n, n};
            StridedBuffer to{values.data() + next * n, n};
            primvars.InterpolateFaceVarying(l, from, to, channel);
            offset = next;
        }
        limitData[d].resize(size_t(last.GetNumFVarValues(channel)) * n);
        StridedBuffer from{values.data() + offset * n, n};
        StridedBuffer to{limitData[d].data(), n};
        primvars.LimitFaceVarying(from, to, channel);
    }
    output.faceVaryingData.resize(limitData.size());

    output.points.resize(size_t(vertexCount) * 3);
    output.normals.resize(size_t(vertexCount) * 3);
    for (int v = 0; v < vertexCount; ++v) {
        for (int k = 0; k < 3; ++k) output.points[3 * v + k] = limit[v].v[k];
        const float* a = du[v].v;
        const float* b = dv[v].v;
        float n[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
        const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        for (int k = 0; k < 3; ++k) output.normals[3 * v + k] = length > 0.0f && std::isfinite(length) ? n[k] / length : 0.0f;
    }
    const int faceCount = last.GetNumFaces();
    output.faceVertexCounts.reserve(size_t(faceCount));
    output.faceVertexIndices.reserve(size_t(faceCount) * 4);
    output.coarseFaces.reserve(size_t(faceCount));
    if (hasUvs) output.uvs.reserve(size_t(faceCount) * 8);
    for (int f = 0; f < faceCount; ++f) {
        if (last.IsFaceHole(f)) continue;
        Far::ConstIndexArray face = last.GetFaceVertices(f);
        output.faceVertexCounts.push_back(face.size());
        for (int k = 0; k < face.size(); ++k) output.faceVertexIndices.push_back(face[k]);
        if (hasUvs) {
            Far::ConstIndexArray values = last.GetFaceFVarValues(f, 0);
            for (int k = 0; k < values.size(); ++k) {
                output.uvs.push_back(limitUvs[values[k]].v[0]);
                output.uvs.push_back(limitUvs[values[k]].v[1]);
            }
        }
        for (size_t d = 0; d < limitData.size(); ++d) {
            const int n = input.faceVaryingData[d].components;
            for (int value : last.GetFaceFVarValues(f, int(firstData + d))) {
                const float* from = limitData[d].data() + size_t(value) * n;
                output.faceVaryingData[d].insert(output.faceVaryingData[d].end(), from, from + n);
            }
        }
        int coarse = f;
        for (int l = level; l > 0; --l) coarse = refiner->GetLevel(l).GetFaceParentFace(coarse);
        output.coarseFaces.push_back(coarse);
    }
    output.valid = !output.faceVertexCounts.empty();
    output.edgePoints = PointsAlong(*refiner, level, input.faceVertexCounts, input.edges);
    if (output.valid && input.keepRefinement) {
        Far::StencilTableFactory::Options options;
        options.generateIntermediateLevels = false;
        options.generateOffsets = true;
        options.interpolationMode = Far::StencilTableFactory::INTERPOLATE_VERTEX;
        auto kept = std::make_shared<Refinement>();
        kept->stencils.reset(Far::StencilTableFactory::Create(*refiner, options));
        kept->level = level;
        kept->points = pointCount;
        if (kept->stencils && kept->stencils->GetNumStencils() == vertexCount) {
            kept->refiner = std::move(refiner);
            output.refinement = std::move(kept);
        }
    }
    return output;
}

} // namespace prism::subdivision
