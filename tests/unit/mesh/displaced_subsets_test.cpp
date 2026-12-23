// ConvertMesh with materials that displace some of a mesh's faces only
// (geometry subsets, src/mesh/displacement.cpp), on a closed box: the other
// faces convert bit for bit as in the undisplaced mesh, the surface stays
// closed where the two meet (also where they refine to different levels), and
// vertices between two displacing materials move by the mean of their offsets.

#include "material/builtin_materials.h"
#include "mesh/mesh_conversion.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {

using prism::mesh::Displacers;
using prism::mesh::MeshConversion;

int failures = 0;
void Expect(bool ok, std::string const& what)
{
    if (!ok) { ++failures; std::cerr << "FAILED: " << what << "\n"; }
}

// Displaces by one offset.
class Shift : public Material {
public:
    explicit Shift(Float3 offset) : offset(offset) {}
    bool hasDisplacement() const override { return true; }
    Float3 displacement(const RayHit&) const override { return offset; }
    Float3 sample_direction(const RayHit&, unsigned int&) override { return Float3(0.0f); }
    Color3 evaluate_color(const Float3&, const Float3&, const Float3&, Float3&, float, float, unsigned int&) override
    {
        return Color3(0.5f);
    }
    Float3 offset;
};

using Position = std::array<uint32_t, 3>;
Position Key(Float3 const& p)
{
    auto bits = [](float v) { return v == 0.0f ? 0u : std::bit_cast<uint32_t>(v); };
    return {bits(p.x()), bits(p.y()), bits(p.z())};
}

// A closed box of n x n quads (or 2 n n triangles) a side, turned so that no
// edge follows an axis, with texture coordinates per corner, a primvar per
// point and one per face. Faces of a side are consecutive.
struct Box {
    std::vector<int> counts, indices, holes;
    std::vector<float> points, uvs, weight, tint;
    std::vector<int> side;  // per face

    static Float3 Turned(Float3 const& p)
    {
        const float c1 = std::cos(0.6f), s1 = std::sin(0.6f), c2 = std::cos(0.35f), s2 = std::sin(0.35f);
        const Float3 q(c1 * p.x() + s1 * p.z(), p.y(), -s1 * p.x() + c1 * p.z());
        return Float3(q.x(), c2 * q.y() - s2 * q.z(), s2 * q.y() + c2 * q.z());
    }
    Box(int n, bool triangles)
    {
        std::map<std::array<int, 3>, int> welded;
        for (int s = 0; s < 6; ++s) {
            const int axis = s / 2, direction = s % 2 ? -1 : 1;
            auto corner = [&](int i, int j) {
                // u x v points outwards.
                std::array<int, 3> cell;
                cell[size_t(axis)] = direction * n;
                cell[size_t((axis + 1) % 3)] = direction * (2 * i - n);
                cell[size_t((axis + 2) % 3)] = 2 * j - n;
                auto [found, added] = welded.emplace(cell, int(weight.size()));
                if (added) {
                    const Float3 p = Turned(Float3(float(cell[0]), float(cell[1]), float(cell[2])) * (1.0f / float(n)));
                    points.insert(points.end(), {p.x(), p.y(), p.z()});
                    weight.push_back(float(weight.size() % 5));
                }
                indices.push_back(found->second);
                uvs.push_back(float(i) / float(n));
                uvs.push_back(float(j) / float(n));
            };
            for (int j = 0; j < n; ++j)
                for (int i = 0; i < n; ++i) {
                    corner(i, j); corner(i + 1, j); corner(i + 1, j + 1);
                    if (triangles) { corner(i, j); corner(i + 1, j + 1); }
                    corner(i, j + 1);
                    for (int f = 0; f < (triangles ? 2 : 1); ++f) {
                        counts.push_back(triangles ? 3 : 4);
                        side.push_back(s);
                        tint.push_back(float(tint.size() % 7));
                    }
                }
        }
    }
    prism::mesh::MeshSource Source(std::string_view scheme) const
    {
        using View = prism::mesh::PrimvarView;
        using prism::mesh::Interpolation;
        prism::mesh::MeshSource source;
        source.faceVertexCounts = counts;
        source.faceVertexIndices = indices;
        source.holeIndices = holes;
        source.points = {Interpolation::Vertex, View::Type::Float, 3, true, points.data(), points.size() / 3};
        source.uvs = {Interpolation::FaceVarying, View::Type::Float, 2, true, uvs.data(), uvs.size() / 2};
        source.primvars.push_back({"weight", {Interpolation::Vertex, View::Type::Float, 1, true, weight.data(), weight.size()}});
        source.primvars.push_back({"tint", {Interpolation::Uniform, View::Type::Float, 1, true, tint.data(), tint.size()}});
        source.subdivisionScheme = scheme;
        return source;
    }
    // Side 0 displaced by `a`, side 2 (next to it) by `b`, the others by nothing.
    Displacers Displaced(Material const* a, Material const* b) const
    {
        std::vector<Material const*> materials;
        for (int s : side) materials.push_back(s == 0 ? a : s == 2 ? b : nullptr);
        return Displacers(materials);
    }
};

// The attributes of a corner of a triangle, as bits.
std::vector<uint32_t> Corner(Mesh const& mesh, size_t index)
{
    const size_t v = mesh.indices[index], stride = size_t(mesh.primvarStride);
    std::vector<float> values;
    for (Float3 const& a : {mesh.vertices[v], mesh.normals[v]}) values.insert(values.end(), {a.x(), a.y(), a.z()});
    values.insert(values.end(), {mesh.texcoords[v].u(), mesh.texcoords[v].v()});
    values.insert(values.end(), mesh.tangents.begin() + 4 * v, mesh.tangents.begin() + 4 * v + 4);
    values.insert(values.end(), mesh.primvarValues.begin() + v * stride, mesh.primvarValues.begin() + (v + 1) * stride);
    std::vector<uint32_t> bits(values.size());
    std::memcpy(bits.data(), values.data(), values.size() * sizeof(float));
    return bits;
}

float Distance(Float3 const& p, std::array<Float3, 2> const& edge)
{
    const Float3 along = edge[1] - edge[0];
    const float t = std::clamp(dot(p - edge[0], along) / dot(along, along), 0.0f, 1.0f);
    return (p - (edge[0] + t * along)).length();
}

// The edges a range of triangles uses once, by position.
std::vector<std::array<Float3, 2>> OpenEdges(Mesh const& mesh, size_t begin, size_t end)
{
    std::map<std::array<Position, 2>, std::pair<int, std::array<Float3, 2>>> edges;
    for (size_t t = begin; t < end; ++t)
        for (size_t k = 0; k < 3; ++k) {
            const Float3 a = mesh.vertices[mesh.indices[3 * t + k]], b = mesh.vertices[mesh.indices[3 * t + (k + 1) % 3]];
            std::array<Position, 2> key{Key(a), Key(b)};
            if (key[1] < key[0]) std::swap(key[0], key[1]);
            auto& edge = edges[key];
            ++edge.first;
            edge.second = {a, b};
        }
    std::vector<std::array<Float3, 2>> open;
    for (auto const& [key, edge] : edges)
        if (edge.first == 1) open.push_back(edge.second);
    return open;
}

float Length(std::vector<std::array<Float3, 2>> const& edges)
{
    float length = 0.0f;
    for (auto const& edge : edges) length += (edge[1] - edge[0]).length();
    return length;
}

} // namespace

int main()
{
    prism::mesh::SubdivisionSettings settings;
    settings.level = 1;
    settings.displacementLevel = 3;
    const Float3 offsetA(0.125f, 0.0f, 0.0f), offsetB(0.0f, 0.25f, 0.0f);
    Shift a(offsetA), b(offsetB), stillA(Float3(0.0f)), stillB(Float3(0.0f));
    for (std::string_view scheme : {"none", "bilinear", "catmullClark", "loop"}) {
        for (bool sharedTangents : {false, true}) {
            const std::string name = std::string(scheme) + (sharedTangents ? ", shared tangents" : "");
            settings.sharedTangents = sharedTangents ? prism::SharedTangents::On : prism::SharedTangents::Off;
            const Box box(2, scheme == "loop");
            const prism::mesh::MeshSource source = box.Source(scheme);
            const Displacers displacers = box.Displaced(&a, &b);
            const MeshConversion plain = prism::mesh::ConvertMesh(source, settings);
            const MeshConversion part = prism::mesh::ConvertMesh(source, settings, displacers);
            Expect(plain.mesh && part.mesh, name + ": both convert");
            if (!plain.mesh || !part.mesh) continue;
            Mesh const& mesh = *part.mesh;
            const size_t triangles = mesh.indices.size() / 3;
            Expect(part.info.coarseFaces.size() == triangles && part.info.geometryHash != 0 &&
                       part.info.subdivisionLevel == settings.displacementLevel, name + ": info");

            // The faces without displacement: the undisplaced mesh's, in its order.
            size_t kept = 0;
            bool same = true;
            for (size_t t = 0; t < plain.info.coarseFaces.size(); ++t) {
                if (displacers.faces[size_t(plain.info.coarseFaces[t])] >= 0) continue;
                same = same && kept < triangles && part.info.coarseFaces[kept] == plain.info.coarseFaces[t];
                for (size_t k = 0; same && k < 3; ++k)
                    same = Corner(mesh, 3 * kept + k) == Corner(*plain.mesh, 3 * t + k);
                ++kept;
            }
            Expect(same, name + ": the other faces are the undisplaced mesh's");
            bool rest = true;
            for (size_t t = kept; t < triangles; ++t)
                rest = rest && displacers.faces[size_t(part.info.coarseFaces[t])] >= 0;
            Expect(rest && kept < triangles, name + ": the displaced faces follow");

            // The budget's face counts are what the conversion makes.
            const std::vector<size_t> faces = prism::mesh::RefinementFaces(box.counts, scheme, true, settings, displacers.faces);
            Expect(faces.size() == 4 && faces.back() * (scheme == "loop" ? 1 : 2) == triangles, name + ": refinement faces");

            // Closed: what is open on one side of the border lies on the other side's open edges.
            const auto keptEdges = OpenEdges(mesh, 0, kept), movedEdges = OpenEdges(mesh, kept, triangles);
            float gap = 0.0f;
            for (auto const& edge : movedEdges)
                for (Float3 const& end : edge) {
                    float nearest = 1.0e30f;
                    for (auto const& other : keptEdges) nearest = std::min(nearest, Distance(end, other));
                    gap = std::max(gap, nearest);
                }
            Expect(!keptEdges.empty() && movedEdges.size() == keptEdges.size() * (scheme == "none" ? 8 : 4),
                   name + ": the border is diced finer on the displaced side");
            Expect(gap < 1.0e-6f, name + ": the displaced border is " + std::to_string(gap) + " off the other side's");
            Expect(std::abs(Length(keptEdges) - Length(movedEdges)) < 1.0e-5f * Length(keptEdges),
                   name + ": both sides of the border have one length");

            // Offsets: the border stays, vertices of both materials move by the mean.
            const MeshConversion still = prism::mesh::ConvertMesh(source, settings, box.Displaced(&stillA, &stillB));
            Expect(still.mesh && still.mesh->vertices.size() == mesh.vertices.size(), name + ": the same vertices");
            if (!still.mesh || still.mesh->vertices.size() != mesh.vertices.size()) continue;
            std::map<Position, int> users;  // per position: 1 material a, 2 material b, 4 on the border
            for (size_t t = kept; t < triangles; ++t)
                for (size_t k = 0; k < 3; ++k)
                    users[Key(still.mesh->vertices[mesh.indices[3 * t + k]])] |= box.side[size_t(part.info.coarseFaces[t])] == 0 ? 1 : 2;
            for (auto const& edge : OpenEdges(*still.mesh, kept, triangles))
                for (Float3 const& end : edge) users[Key(end)] |= 4;
            int counted[8] = {};
            bool moved = true;
            for (size_t i = 3 * kept; i < mesh.indices.size(); ++i) {
                const Float3 from = still.mesh->vertices[mesh.indices[i]];
                const int user = users[Key(from)];
                const Float3 offset = user & 4 ? Float3(0.0f) : user == 1 ? offsetA : user == 2 ? offsetB : (offsetA + offsetB) / 2.0f;
                moved = moved && (mesh.vertices[mesh.indices[i]] - from - offset).length() < 1.0e-6f;
                ++counted[user];
            }
            Expect(moved && counted[1] && counted[2] && counted[3] && counted[5] && counted[6], name + ": the offsets");

            // The displaced faces keep their primvars.
            bool primvars = true;
            for (size_t t = kept; t < triangles; ++t)
                for (size_t k = 0; k < 3; ++k) {
                    float value = -1.0f;
                    primvars = primvars && mesh.interpolatePrimvar("tint", unsigned(t), k == 1 ? 1.0f : 0.0f,
                                                                   k == 2 ? 1.0f : 0.0f, &value, 1) &&
                        value == box.tint[size_t(part.info.coarseFaces[t])];
                }
            Expect(primvars, name + ": primvars of the displaced faces");

            // The same vertices at other points of a deforming mesh (with normals: flat
            // ones follow the points).
            if (sharedTangents) {
                Box bent = box;
                for (size_t i = 0; i < bent.points.size(); i += 3) bent.points[i] += 0.3f * bent.points[i + 1] * bent.points[i + 1];
                auto smooth = [&](Box const& at) {
                    prism::mesh::MeshSource with = at.Source(scheme);
                    with.normals = with.points;
                    return prism::mesh::ConvertMesh(with, settings, displacers);
                };
                const MeshConversion one = smooth(box), other = smooth(bent);
                Expect(one.mesh && other.mesh && one.mesh->vertices.size() == other.mesh->vertices.size() &&
                           one.mesh->indices == other.mesh->indices, name + ": the same topology at other points");
            }
        }
    }
    // One material on every face, or on none that displaces.
    {
        const std::vector<Material const*> one(24, &a), none(24, nullptr);
        Expect(Displacers(one) == Displacers(&a) && Displacers(none).empty(), "one material everywhere, and none");
    }
    // Holes and malformed faces, displaced or not, take no part.
    {
        Box box(2, false);
        box.holes = {1, 20};
        box.indices[4 * 2] = -1;
        box.indices[4 * 21] = 1000;
        const Displacers displacers = box.Displaced(&a, &b);
        const MeshConversion part = prism::mesh::ConvertMesh(box.Source("none"), settings, displacers);
        std::vector<size_t> made(box.counts.size(), 0);
        for (size_t t = 0; t < part.info.coarseFaces.size(); ++t) ++made[size_t(part.info.coarseFaces[t])];
        bool right = part.info.malformedFaceCount == 2;
        for (size_t f = 0; f < made.size(); ++f)
            right = right && made[f] == (f == 1 || f == 2 || f == 20 || f == 21 ? 0 : displacers.faces[f] < 0 ? 2 : 128);
        Expect(right, "holes and malformed faces");
    }
    if (failures) return 1;
    std::cout << "displaced subsets keep the other faces and the borders\n";
    return 0;
}
