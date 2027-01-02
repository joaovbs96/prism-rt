// A motion step's conversion (ConvertMesh with MeshSource::cutPoints) keeps the vertices and the
// triangles of the frame's mesh when faces collapse or turn concave at the step only.
#include "material/builtin_materials.h"
#include "mesh/mesh_conversion.h"

#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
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

// Displaces every point by the same offset.
class Offset : public Material {
public:
    bool hasDisplacement() const override { return true; }
    Float3 displacement(const RayHit&) const override { return Float3(0.0f, 0.0f, 0.25f); }
    Float3 sample_direction(const RayHit&, unsigned int&) override { return Float3(0.0f); }
    Color3 evaluate_color(const Float3&, const Float3&, const Float3&, Float3&, float, float, unsigned int&) override
    {
        return Color3(0.5f);
    }
};

struct Shape {
    std::vector<int> counts, indices;
    std::vector<float> normals;  // per point
};

struct Conversion {
    std::string_view scheme = "none";
    int level = 0;
    bool leftHanded = false;
    Material const* displacer = nullptr;
};

View Points(std::vector<float> const& points)
{
    return {Interpolation::Vertex, View::Type::Float, 3, true, points.data(), points.size() / 3};
}

// The shape at `points`, each vertex marked with its point (the primvar "point").
prism::mesh::MeshConversion Convert(Shape const& shape, View points, View cutPoints, Conversion const& options)
{
    std::vector<float> ids;
    for (size_t i = 0; i < points.size; ++i) ids.push_back(float(i));
    prism::mesh::MeshSource source;
    source.faceVertexCounts = shape.counts;
    source.faceVertexIndices = shape.indices;
    source.points = points;
    source.cutPoints = cutPoints;
    source.normals = Points(shape.normals);
    source.primvars.push_back({"point", {Interpolation::Vertex, View::Type::Float, 1, true, ids.data(), ids.size()}});
    source.subdivisionScheme = options.scheme;
    source.orientation = options.leftHanded ? "leftHanded" : "";
    source.deforms = true;
    prism::mesh::SubdivisionSettings settings;
    settings.level = settings.displacementLevel = options.level;
    settings.sharedTangents = prism::SharedTangents::On;
    return prism::mesh::ConvertMesh(source, settings, options.displacer);
}

// Whether a step can be drawn with the frame's triangles: the same corners, each of the same point.
bool SameVertices(prism::mesh::MeshConversion const& frame, prism::mesh::MeshConversion const& step)
{
    return frame.mesh && step.mesh && frame.mesh->indices == step.mesh->indices &&
           frame.mesh->primvarValues == step.mesh->primvarValues &&
           frame.mesh->vertices.size() == step.mesh->vertices.size();
}

// Whether every vertex of an unrefined mesh lies at its point plus `z`.
bool AtPoints(Mesh const& mesh, std::vector<float> const& points, float z)
{
    for (size_t v = 0; v < mesh.vertices.size(); ++v) {
        float const* p = &points[3 * size_t(mesh.primvarValues[v])];
        const Float3 expected(p[0], p[1], p[2] + z);
        if (!((mesh.vertices[v] - expected).length() < 1e-6f)) return false;
    }
    return !mesh.vertices.empty();
}

} // namespace

int main()
{
    // A closed box, its front first; every point belongs to three faces.
    Shape box{{4, 4, 4, 4, 4, 4}, {0, 1, 2, 3, 1, 5, 6, 2, 5, 4, 7, 6, 4, 0, 3, 7, 3, 2, 6, 7, 4, 5, 1, 0}, {}};
    const std::vector<float> open = {-1, -1, 1,  1, -1, 1,  1, 1, 1,  -1, 1, 1,
                                     -1, -1, -1, 1, -1, -1, 1, 1, -1, -1, 1, -1};
    for (float c : open) box.normals.push_back(c / std::sqrt(3.0f));
    // The front's upper edge falls onto its lower one.
    std::vector<float> closed = open;
    closed[7] = closed[10] = -1;
    // A strip whose first quad is concave at the step.
    const Shape strip{{4, 4, 4}, {1, 2, 6, 5, 0, 1, 5, 4, 2, 3, 7, 6},
                      {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1}};
    const std::vector<float> convex = {-3, 0, 0, -1, 0, 0, 1, 0, 0, 3, 0, 0, -3, 4, 0, -1, 4, 0, 1, 4, 0, 3, 4, 0};
    std::vector<float> concave = convex;
    concave[15] = 0.5f;
    concave[16] = 1.0f;

    const Offset offset;
    struct Case { std::string name; Shape const& shape; std::vector<float> const &frame, &step; Conversion options; };
    const Case cases[] = {
        {"collapsed face", box, open, closed, {}},
        {"collapsed face, leftHanded", box, open, closed, {"none", 0, true}},
        {"collapsed face, control hull", box, open, closed, {"catmullClark"}},
        {"collapsed face, displaced", box, open, closed, {"none", 0, false, &offset}},
        {"concave face", strip, convex, concave, {}},
        {"concave face, leftHanded", strip, convex, concave, {"none", 0, true}},
        {"concave face, displaced", strip, convex, concave, {"none", 0, false, &offset}},
        {"concave face, refined", strip, convex, concave, {"bilinear", 1}},
        {"convex face, concave at the frame", strip, concave, convex, {}},
    };
    for (Case const& c : cases) {
        const auto frame = Convert(c.shape, Points(c.frame), {}, c.options);
        const auto step = Convert(c.shape, Points(c.step), Points(c.frame), c.options);
        Expect(SameVertices(frame, step), c.name + ": the step keeps the frame's vertices");
        if (!c.options.level && step.mesh)
            Expect(AtPoints(*step.mesh, c.step, c.options.displacer ? 0.25f : 0.0f), c.name + ": at the step's points");
        // The step's own points number the vertices otherwise.
        Expect(!SameVertices(frame, Convert(c.shape, Points(c.step), {}, c.options)),
               c.name + ": the step's own cut differs");
    }

    // A face collapsed at the frame is left out of every step, also where it is open.
    {
        const auto frame = Convert(box, Points(closed), {}, {});
        const auto step = Convert(box, Points(open), Points(closed), {});
        Expect(frame.info.degenerateFaceCount == 1 && step.info.degenerateFaceCount == 1,
               "collapsed at the frame: left out");
        Expect(SameVertices(frame, step), "collapsed at the frame: the step keeps the frame's vertices");
    }
    // A point that is not finite at the step moves no other vertex.
    {
        std::vector<float> broken = open;
        broken[6] = broken[7] = broken[8] = std::numeric_limits<float>::quiet_NaN();
        const auto frame = Convert(box, Points(open), {}, {});
        const auto step = Convert(box, Points(broken), Points(open), {});
        Expect(SameVertices(frame, step), "not finite: the step keeps the frame's vertices");
        bool others = step.mesh != nullptr;
        for (size_t v = 0; others && v < step.mesh->vertices.size(); ++v)
            others = step.mesh->primvarValues[v] == 2.0f ||
                     (step.mesh->vertices[v] - frame.mesh->vertices[v]).length() == 0.0f;
        Expect(others, "not finite: the other vertices stay");
    }
    // Points of another count do not decide the cut; double points do.
    {
        const std::vector<float> fewer(closed.begin(), closed.begin() + 21);
        const auto alone = Convert(box, Points(closed), {}, {});
        Expect(SameVertices(alone, Convert(box, Points(closed), Points(fewer), {})),
               "another point count: its own cut");
        const std::vector<double> wide(open.begin(), open.end());
        const View doubles{Interpolation::Vertex, View::Type::Double, 3, true, wide.data(), wide.size() / 3};
        Expect(SameVertices(Convert(box, Points(open), {}, {}), Convert(box, Points(closed), doubles, {})),
               "double points");
    }
    std::cout << (failures ? "FAILED\n" : "OK\n");
    return failures ? 1 : 0;
}
