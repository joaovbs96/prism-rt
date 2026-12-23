// The polygon conversion of the SDK and the CLI (BuildPolygonMesh): concave faces are cut inside their
// outline, convex faces keep the fan, and faces that cannot be cut keep it too.
#include "mesh/polygon_mesh.h"

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void Expect(bool ok, std::string const& what)
{
    if (!ok) { ++failures; std::cerr << "FAILED: " << what << "\n"; }
}

using prism::mesh::Interpolation;
using View = prism::mesh::PrimvarView;

struct Converted {
    Mesh mesh;
    std::vector<int> coarseFaces;
};

// One face over `points` (x, y in the z = 0 plane), counter-clockwise unless `leftHanded`. `path`:
// 0 a vertex per point, 1 a vertex per corner (face-varying UVs), 2 faceted (per triangle corner).
void Convert(std::vector<float> const& points, int path, bool leftHanded, Converted& out,
             std::vector<float> const* cut = nullptr)
{
    const int count = int(points.size() / 3);
    const std::vector<int> counts{count};
    std::vector<int> indices;
    for (int i = 0; i < count; ++i) indices.push_back(i);
    const std::vector<float> uvs(size_t(count) * 2, 0.5f);
    prism::mesh::MeshSource source;
    source.faceVertexCounts = counts;
    source.faceVertexIndices = indices;
    source.points = {Interpolation::Vertex, View::Type::Float, 3, true, points.data(), size_t(count)};
    if (path == 1) source.uvs = {Interpolation::FaceVarying, View::Type::Float, 2, true, uvs.data(), size_t(count)};
    source.subdivisionScheme = path == 2 ? "none" : "catmullClark";
    source.orientation = leftHanded ? "leftHanded" : "";
    View cutView;
    if (cut) cutView = {Interpolation::Vertex, View::Type::Float, 3, true, cut->data(), cut->size() / 3};
    prism::mesh::BuildPolygonMesh(source, prism::Matrix4d(), out.mesh, out.coarseFaces, false,
                                  cut ? &cutView : nullptr);
}

// The triangles' summed area, signed about +z.
double Area(Mesh const& mesh, bool* allPositive)
{
    double total = 0.0;
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const Float3 a = mesh.vertices[mesh.indices[t]], b = mesh.vertices[mesh.indices[t + 1]],
                     c = mesh.vertices[mesh.indices[t + 2]];
        const double area = 0.5 * (double(b.x() - a.x()) * (c.y() - a.y()) - double(b.y() - a.y()) * (c.x() - a.x()));
        if (allPositive && area <= 0.0) *allPositive = false;
        total += area;
    }
    return total;
}

std::vector<float> Points(std::vector<float> const& xy)
{
    std::vector<float> result;
    for (size_t i = 0; i + 1 < xy.size(); i += 2) result.insert(result.end(), {xy[i], xy[i + 1], 0.f});
    return result;
}

std::vector<float> Reversed(std::vector<float> const& points)
{
    std::vector<float> result;
    for (size_t i = points.size() / 3; i-- > 0;)
        result.insert(result.end(), points.begin() + 3 * i, points.begin() + 3 * i + 3);
    return result;
}

double PolygonArea(std::vector<float> const& p)
{
    double twice = 0.0;
    const size_t n = p.size() / 3;
    for (size_t i = 0; i < n; ++i) {
        const size_t j = (i + 1) % n;
        twice += double(p[3 * i]) * p[3 * j + 1] - double(p[3 * j]) * p[3 * i + 1];
    }
    return 0.5 * twice;
}

} // namespace

int main()
{
    // Each starts at a corner whose fan leaves the outline.
    std::vector<float> star;
    for (int i = 0; i < 12; ++i) {
        const float angle = float(i) * 3.14159265f / 6.f, radius = i % 2 ? 0.4f : 1.f;
        star.insert(star.end(), {radius * std::cos(angle), radius * std::sin(angle)});
    }
    const std::pair<const char*, std::vector<float>> concave[] = {
        {"L", Points({2, 0, 2, 1, 1, 1, 1, 2, 0, 2, 0, 0})},
        {"arrow", Points({-1, -.35f, 0, -.35f, 0, -1, 1, 0, 0, 1, 0, .35f, -1, .35f})},
        {"dart", Points({-1, .1f, 0, .55f, 1, .1f, 0, 1})},
        {"star", Points(star)},
    };
    const char* paths[] = {"per point", "per corner", "faceted"};
    for (auto const& [name, points] : concave) {
        for (int path = 0; path < 3; ++path) {
            for (bool leftHanded : {false, true}) {
                const std::string what = std::string(name) + ", " + paths[path] + (leftHanded ? ", leftHanded" : "");
                Converted result;
                Convert(leftHanded ? Reversed(points) : points, path, leftHanded, result);
                const size_t triangles = points.size() / 3 - 2;
                bool positive = true;
                const double area = Area(result.mesh, &positive);
                Expect(result.mesh.indices.size() == 3 * triangles, what + ": triangle count");
                Expect(result.coarseFaces == std::vector<int>(triangles, 0), what + ": coarse faces");
                Expect(positive, what + ": every triangle keeps the face's winding");
                Expect(std::abs(area - PolygonArea(points)) < 1e-5, what + ": areas add up to the polygon's");
                bool front = true;
                for (auto const& n : result.mesh.normals) front = front && (path != 2 || n.z() > 0.99f);
                Expect(front, what + ": faceted normals face the front");
            }
        }
    }
    // Convex faces keep the fan, in order; so do faces that cannot be cut (a bow tie, a line).
    const std::pair<const char*, std::vector<float>> fanned[] = {
        {"triangle", Points({0, 0, 1, 0, 0, 1})},
        {"zero-area triangle", Points({0, 0, 1, 0, 2, 0})},
        {"convex quad", Points({0, 0, 1, 0, 1, 1, 0, 1})},
        {"convex hexagon", Points({1, 0, 2, 0, 3, 1, 2, 2, 1, 2, 0, 1})},
        {"bow tie", Points({0, 0, 1, 1, 1, 0, 0, 1})},
        {"line", Points({0, 0, 1, 0, 2, 0, 3, 0})},
    };
    for (auto const& [name, points] : fanned) {
        for (bool leftHanded : {false, true}) {
            Converted result;
            Convert(points, 0, leftHanded, result);
            std::vector<unsigned> expected;
            for (unsigned i = 1; i + 1 < points.size() / 3; ++i)
                expected.insert(expected.end(), {0u, leftHanded ? i + 1 : i, leftHanded ? i : i + 1});
            const std::vector<unsigned> got(result.mesh.indices.begin(), result.mesh.indices.end());
            Expect(got == expected, std::string(name) + (leftHanded ? ", leftHanded" : "") + ": fan order");
        }
    }
    // A deforming mesh's step is cut as its static points: the same vertices per corner.
    {
        const std::vector<float> rest = Points({0, 0, 2, 0, 4, 0, 4, 2, 0, 2});
        const std::vector<float> bent = Points({0, 0, 2, -.5f, 4, 0, 4, 2, 0, 2});
        Converted still, moved;
        Convert(rest, 2, false, still);
        Convert(bent, 2, false, moved, &rest);
        Expect(still.mesh.vertices.size() == moved.mesh.vertices.size(), "a step keeps the static mesh's vertices");
    }
    std::cout << (failures ? "FAILED\n" : "OK\n");
    return failures ? 1 : 0;
}
