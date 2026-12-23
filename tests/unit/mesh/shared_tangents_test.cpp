// Shared tangents (prism:geometry:sharedTangents, src/mesh/mesh_conversion.cpp): the
// conversion merges corners by position, normal, UV and primvars first and
// derives one tangent per merged vertex. Off, each corner keeps its triangle's
// own tangent and almost nothing merges.

#include "mesh/mesh_conversion.h"

#include <algorithm>
#include <array>
#include <string_view>
#include <cmath>
#include <iostream>
#include <set>
#include <vector>

namespace {

int failures = 0;
void Expect(bool ok, char const* what)
{
    if (!ok) { ++failures; std::cerr << "FAILED: " << what << "\n"; }
}

using View = prism::mesh::PrimvarView;
using prism::mesh::Interpolation;

// A mesh as spans over vectors the test keeps alive.
struct Source {
    std::vector<int> counts, indices;
    std::vector<float> points, uvs, normals;
    Interpolation uvInterpolation = Interpolation::FaceVarying;
    Interpolation normalInterpolation = Interpolation::FaceVarying;
    std::string_view scheme;
    bool deforms = false;

    prism::mesh::MeshSource view() const
    {
        prism::mesh::MeshSource s;
        s.faceVertexCounts = counts;
        s.faceVertexIndices = indices;
        s.points = {Interpolation::Vertex, View::Type::Float, 3, true, points.data(), points.size() / 3};
        if (!uvs.empty()) s.uvs = {uvInterpolation, View::Type::Float, 2, true, uvs.data(), uvs.size() / 2};
        if (!normals.empty())
            s.normals = {normalInterpolation, View::Type::Float, 3, true, normals.data(), normals.size() / 3};
        s.subdivisionScheme = scheme;
        s.deforms = deforms;
        return s;
    }
};

prism::mesh::MeshConversion Convert(Source const& source, bool shared)
{
    prism::mesh::SubdivisionSettings settings;
    settings.level = 1;
    settings.sharedTangents = shared ? prism::SharedTangents::On : prism::SharedTangents::Off;
    return prism::mesh::ConvertMesh(source.view(), settings);
}

// An n x n grid of quads over [0,1]^2, bumpy so that no two triangles have the
// same tangent; texture coordinates are the planar (x, y), per point or per
// corner (flipped across the middle column when `mirror`). Its smooth vertex
// normals are authored: a polygon mesh without normals is faceted.
Source Grid(int n, bool mirror = false, bool zeroUvs = false)
{
    Source s;
    s.scheme = "none";
    auto height = [](float x, float y) { return 0.3f * std::sin(3.0f * x) * std::cos(2.0f * y); };
    for (int j = 0; j <= n; ++j)
        for (int i = 0; i <= n; ++i) {
            const float x = float(i) / float(n), y = float(j) / float(n);
            s.points.insert(s.points.end(), {x, y, height(x, y)});
        }
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            const int p00 = j * (n + 1) + i, p10 = p00 + 1, p11 = p00 + n + 2, p01 = p00 + n + 1;
            s.counts.push_back(4);
            s.indices.insert(s.indices.end(), {p00, p10, p11, p01});
            for (int corner : {p00, p10, p11, p01}) {
                float u = s.points[3 * size_t(corner)], v = s.points[3 * size_t(corner) + 1];
                if (mirror && i >= n / 2) u = 1.0f - u;  // mirrored about the middle column (continuous there)
                if (zeroUvs) u = v = 0.0f;
                s.uvs.insert(s.uvs.end(), {u, v});
            }
        }
    // The area-weighted normal of the faces around each point.
    s.normals.assign(s.points.size(), 0.0f);
    for (size_t face = 0; face < s.counts.size(); ++face) {
        const int* corner = &s.indices[4 * face];
        auto at = [&](int k, int c) { return s.points[3 * size_t(corner[k]) + size_t(c)]; };
        const float e1[3] = {at(1, 0) - at(0, 0), at(1, 1) - at(0, 1), at(1, 2) - at(0, 2)};
        const float e2[3] = {at(2, 0) - at(0, 0), at(2, 1) - at(0, 1), at(2, 2) - at(0, 2)};
        const float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        for (int k = 0; k < 4; ++k)
            for (int c = 0; c < 3; ++c) s.normals[3 * size_t(corner[k]) + size_t(c)] += n[c];
    }
    for (size_t p = 0; p < s.normals.size(); p += 3) {
        const float length = std::sqrt(s.normals[p] * s.normals[p] + s.normals[p + 1] * s.normals[p + 1] +
                                       s.normals[p + 2] * s.normals[p + 2]);
        for (int c = 0; c < 3; ++c) s.normals[p + size_t(c)] /= length;
    }
    s.normalInterpolation = Interpolation::Vertex;
    return s;
}

size_t TriangleCount(prism::mesh::MeshConversion const& c) { return c.mesh->indices.size() / 3; }

} // namespace

int main()
{
    // A smooth UV-mapped grid: off keeps one vertex per corner, on one per grid point.
    {
        const int n = 8;
        Source grid = Grid(n);
        auto off = Convert(grid, false), on = Convert(grid, true);
        Expect(off.mesh && on.mesh, "grid converts");
        if (off.mesh && on.mesh) {
            Expect(TriangleCount(off) == size_t(2 * n * n) && TriangleCount(on) == TriangleCount(off), "same triangles");
            std::cout << "off vertices " << off.mesh->vertices.size() << " of " << 3 * TriangleCount(off) << ", on " << on.mesh->vertices.size() << '\n';
            Expect(off.mesh->vertices.size() > 2 * TriangleCount(off), "off: almost three vertices per triangle");
            Expect(on.mesh->vertices.size() == size_t((n + 1) * (n + 1)), "on: one vertex per grid point");
            Expect(on.mesh->tangents.size() == 4 * on.mesh->vertices.size(), "one tangent per merged vertex");
            // Tangents follow dP/du (u = x here), unit length, right-handed.
            bool good = true;
            for (size_t v = 0; v < on.mesh->vertices.size(); ++v) {
                const float* t = &on.mesh->tangents[4 * v];
                const float length = std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
                good = good && std::abs(length - 1.0f) < 1e-4f && t[0] > 0.7f && t[3] > 0.0f;
            }
            Expect(good, "shared tangents are unit, along +u and right-handed");
            // Positions are the same set as off's.
            std::set<std::array<float, 3>> a, b;
            for (auto const& p : off.mesh->vertices) a.insert({p.x(), p.y(), p.z()});
            for (auto const& p : on.mesh->vertices) b.insert({p.x(), p.y(), p.z()});
            Expect(a == b, "same vertex positions");
            // Off: every vertex carries its own triangle's tangent (the old behaviour).
            std::vector<float> perTriangle;
            Mesh::buildTangents(off.mesh->vertices, off.mesh->texcoords, off.mesh->indices, perTriangle);
            Expect(perTriangle == off.mesh->tangents, "off: tangents are the unmerged mesh's");
        }
    }

    // A mirrored UV seam stays split; the same grid without mirroring does not.
    {
        const int n = 4;
        auto plain = Convert(Grid(n), true), mirrored = Convert(Grid(n, true), true);
        Expect(plain.mesh && mirrored.mesh, "mirrored grid converts");
        if (plain.mesh && mirrored.mesh) {
            const size_t points = size_t((n + 1) * (n + 1));
            Expect(plain.mesh->vertices.size() == points, "unmirrored grid merges completely");
            // The middle column's vertices split in two (one per side's handedness).
            Expect(mirrored.mesh->vertices.size() == points + size_t(n + 1), "mirrored seam splits its vertices");
            size_t left = 0, right = 0;
            for (size_t v = 0; v < mirrored.mesh->vertices.size(); ++v) {
                if (std::abs(mirrored.mesh->vertices[v].x() - 0.5f) > 1e-6f) continue;
                (mirrored.mesh->tangents[4 * v + 3] > 0.0f ? left : right)++;
            }
            Expect(left == size_t(n + 1) && right == size_t(n + 1), "one right- and one left-handed vertex per seam point");
        }
    }

    // A hard-edged cube with authored per-corner normals keeps them exactly.
    {
        Source cube;
        cube.scheme = "none";
        cube.points = {-1, -1, -1, 1, -1, -1, 1, 1, -1, -1, 1, -1, -1, -1, 1, 1, -1, 1, 1, 1, 1, -1, 1, 1};
        struct Face { int p[4]; float n[3]; };
        const Face faces[6] = {
            {{0, 3, 2, 1}, {0, 0, -1}}, {{4, 5, 6, 7}, {0, 0, 1}}, {{0, 1, 5, 4}, {0, -1, 0}},
            {{3, 7, 6, 2}, {0, 1, 0}},  {{0, 4, 7, 3}, {-1, 0, 0}}, {{1, 2, 6, 5}, {1, 0, 0}}};
        for (Face const& f : faces) {
            cube.counts.push_back(4);
            const float uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
            for (int k = 0; k < 4; ++k) {
                cube.indices.push_back(f.p[k]);
                cube.normals.insert(cube.normals.end(), f.n, f.n + 3);
                cube.uvs.insert(cube.uvs.end(), uv[k], uv[k] + 2);
            }
        }
        auto off = Convert(cube, false), on = Convert(cube, true);
        Expect(off.mesh && on.mesh, "cube converts");
        if (off.mesh && on.mesh) {
            Expect(on.mesh->vertices.size() == 24, "cube: 24 vertices (hard edges kept)");
            bool exact = true;
            for (size_t t = 0; t < TriangleCount(on); ++t) {
                const unsigned* tri = &on.mesh->indices[3 * t];
                const Float3 a = on.mesh->vertices[tri[0]], b = on.mesh->vertices[tri[1]], c = on.mesh->vertices[tri[2]];
                const Float3 face = cross(b - a, c - a).normalize();
                for (int k = 0; k < 3; ++k) {
                    const Float3 n = on.mesh->normals[tri[k]];
                    exact = exact && std::abs(dot(n, face) - 1.0f) < 1e-5f;
                    const float abs[3] = {std::abs(n.x()), std::abs(n.y()), std::abs(n.z())};
                    exact = exact && ((abs[0] == 1.0f && abs[1] == 0.0f && abs[2] == 0.0f) ||
                                      (abs[0] == 0.0f && abs[1] == 1.0f && abs[2] == 0.0f) ||
                                      (abs[0] == 0.0f && abs[1] == 0.0f && abs[2] == 1.0f));
                }
            }
            Expect(exact, "cube: authored normals exactly preserved");
            // The same normals as off, vertex for vertex up to order.
            std::multiset<std::array<float, 6>> a, b;
            for (size_t v = 0; v < off.mesh->vertices.size(); ++v)
                a.insert({off.mesh->vertices[v].x(), off.mesh->vertices[v].y(), off.mesh->vertices[v].z(),
                          off.mesh->normals[v].x(), off.mesh->normals[v].y(), off.mesh->normals[v].z()});
            for (size_t v = 0; v < on.mesh->vertices.size(); ++v)
                b.insert({on.mesh->vertices[v].x(), on.mesh->vertices[v].y(), on.mesh->vertices[v].z(),
                          on.mesh->normals[v].x(), on.mesh->normals[v].y(), on.mesh->normals[v].z()});
            Expect(a == b, "cube: on and off have the same positions and normals");
        }
    }

    // Degenerate (all-zero) UVs: merged like the positions, and no tangent.
    {
        auto on = Convert(Grid(4, false, true), true), off = Convert(Grid(4, false, true), false);
        Expect(on.mesh && off.mesh, "zero-UV grid converts");
        if (on.mesh && off.mesh) {
            bool none = true;
            for (size_t v = 0; v < on.mesh->vertices.size(); ++v)
                none = none && on.mesh->tangents[4 * v] == 0.0f && on.mesh->tangents[4 * v + 1] == 0.0f &&
                    on.mesh->tangents[4 * v + 2] == 0.0f && on.mesh->tangents[4 * v + 3] == 1.0f;
            Expect(none, "zero UVs keep the no-tangent fallback");
            Expect(on.mesh->vertices.size() == 25, "zero-UV grid merges by position and normal");
            Expect(off.mesh->vertices.size() == on.mesh->vertices.size(), "off merges the same (all tangents are zero)");
        }
    }

    // Auto merges a mesh only when its materials are free of the tangent frame; otherwise the
    // conversion is the off conversion, bit for bit.
    {
        Source grid = Grid(6);
        prism::mesh::SubdivisionSettings settings;
        settings.level = 1;
        settings.sharedTangents = prism::SharedTangents::Auto;
        auto autoFree = prism::mesh::ConvertMesh(grid.view(), settings, nullptr, -1, true);
        auto autoBound = prism::mesh::ConvertMesh(grid.view(), settings, nullptr, -1, false);
        auto off = Convert(grid, false), on = Convert(grid, true);
        Expect(autoFree.mesh && autoBound.mesh && off.mesh && on.mesh, "auto grids convert");
        if (autoFree.mesh && autoBound.mesh && off.mesh && on.mesh) {
            Expect(autoFree.info.geometryHash == on.info.geometryHash, "auto with free materials is the on conversion");
            Expect(autoBound.info.geometryHash == off.info.geometryHash, "auto with a tangent-reading material is the off conversion");
            Expect(autoBound.mesh->vertices.size() > autoFree.mesh->vertices.size(), "auto merges only the free mesh");
        }
    }

    // A deforming subdivision surface re-evaluates to the same tangents it
    // converted to.
    {
        Source grid = Grid(2);
        grid.scheme = "catmullClark";
        grid.deforms = true;
        auto on = Convert(grid, true);
        Expect(on.mesh && on.info.reevaluation, "deforming surface keeps its refinement");
        if (on.mesh && on.info.reevaluation) {
            std::vector<Float3> vertices, normals;
            std::vector<float> tangents;
            const bool ok = prism::mesh::Reevaluate(*on.info.reevaluation, *on.mesh, grid.points, vertices, normals, tangents);
            Expect(ok && tangents.size() == on.mesh->tangents.size(), "reevaluates");
            if (ok && tangents.size() == on.mesh->tangents.size()) {
                float worst = 0.0f;
                for (size_t i = 0; i < tangents.size(); ++i) worst = std::max(worst, std::abs(tangents[i] - on.mesh->tangents[i]));
                Expect(worst < 1e-3f, "reevaluated tangents match the converted ones");
            }
        }
    }

    // A deforming polygon mesh converts to the same vertices whether it is flat (its corners are
    // equal) or bent, faceted or smooth.
    for (bool faceted : {false, true}) {
        Source bent = Grid(4);
        bent.deforms = true;
        if (faceted) bent.normals.clear();
        Source flat = bent;
        for (size_t p = 2; p < flat.points.size(); p += 3) flat.points[p] = 0.0f;
        for (size_t p = 0; p < flat.normals.size(); ++p) flat.normals[p] = p % 3 == 2 ? 1.0f : 0.0f;
        for (bool shared : {false, true}) {
            auto atRest = Convert(flat, shared), moved = Convert(bent, shared);
            Expect(atRest.mesh && moved.mesh, "deforming grids convert");
            if (!atRest.mesh || !moved.mesh) continue;
            Expect(atRest.mesh->indices == moved.mesh->indices, "a deforming mesh has the same vertices, flat or bent");
            if (shared && !faceted) Expect(atRest.mesh->vertices.size() == 25, "a smooth deforming mesh merges by point");
        }
    }

    if (failures) return 1;
    std::cout << "shared tangents ok\n";
    return 0;
}
