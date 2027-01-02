// Primvar interpolation names, the named primvars of a mesh source and their
// values as floats (mesh_conversion.h).
#include "mesh_conversion.h"

#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace prism::mesh {

Interpolation InterpolationFromName(std::string_view name)
{
    if (name.empty()) return Interpolation::Unauthored;
    if (name == "constant") return Interpolation::Constant;
    if (name == "uniform") return Interpolation::Uniform;
    if (name == "varying") return Interpolation::Varying;
    if (name == "vertex") return Interpolation::Vertex;
    if (name == "faceVarying") return Interpolation::FaceVarying;
    if (name == "instance") return Interpolation::Instance;
    return Interpolation::Other;
}

std::vector<int> TexcoordSets(std::span<const TexcoordCandidate> primvars, TexcoordSetOfName setOf)
{
    std::vector<int> sets(primvars.size(), -1);
    if (!setOf) return sets;
    std::vector<size_t> order(primvars.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [&](size_t a, size_t b) { return primvars[a].name < primvars[b].name; });
    std::unordered_set<int> taken;
    for (size_t i : order) {
        TexcoordCandidate const &primvar = primvars[i];
        if (primvar.components != 2 || primvar.role == PrimvarView::Role::Other) continue;
        const int set = setOf(primvar.name);
        if (set < 1 || !taken.insert(set).second) continue;
        sets[i] = set;
    }
    return sets;
}

std::vector<NamedPrimvar> NamedPrimvars(MeshSource const &source, size_t points, size_t faces, size_t corners)
{
    static const std::unordered_set<std::string> skipped = {
        "points", "normals", "widths", "velocities", "accelerations", "angularVelocities"};
    constexpr int kMaxComponents = 64;
    std::vector<NamedPrimvar> result;
    std::vector<PrimvarView::Role> roles;
    int total = 0;
    std::vector<std::pair<std::string_view, PrimvarView> const *> sorted;
    sorted.reserve(source.primvars.size());
    for (auto const &primvar : source.primvars) sorted.push_back(&primvar);
    std::sort(sorted.begin(), sorted.end(), [](auto const *a, auto const *b) { return a->first < b->first; });
    for (auto const *primvar : sorted) {
        const std::string text(primvar->first);
        if (skipped.count(text) || text.find(':') != std::string::npos) continue;
        PrimvarView const &data = primvar->second;
        // Constant display colors drive the fallback material, so their edits
        // stay material edits.
        if ((text == "displayColor" || text == "displayOpacity") &&
            data.interpolation == Interpolation::Constant) continue;
        NamedPrimvar extra;
        extra.name = text;
        extra.interpolation = data.interpolation;
        extra.interpolable = data.type == PrimvarView::Type::Float || data.type == PrimvarView::Type::Double;
        if (!PrimvarFloats(data, &extra.values, &extra.components)) continue;
        const size_t count = extra.values.size() / size_t(extra.components);
        size_t expected = 0;
        if (extra.interpolation == Interpolation::Constant) expected = 1;
        else if (extra.interpolation == Interpolation::Uniform) expected = faces;
        else if (extra.interpolation == Interpolation::FaceVarying) expected = corners;
        else expected = points; // vertex, varying
        if (extra.interpolation == Interpolation::Constant ? count < 1 : count != expected) continue;
        if (total + extra.components > kMaxComponents) break;
        total += extra.components;
        roles.push_back(data.role);
        result.push_back(std::move(extra));
    }
    std::vector<TexcoordCandidate> candidates;
    candidates.reserve(result.size());
    for (size_t i = 0; i < result.size(); ++i)
        candidates.push_back({result[i].name, result[i].components, roles[i]});
    const std::vector<int> sets = TexcoordSets(candidates, source.texcoordSetOf);
    for (size_t i = 0; i < result.size(); ++i) result[i].texcoordSet = sets[i];
    return result;
}

bool PrimvarFloats(PrimvarView const &value, std::vector<float> *out, int *components)
{
    // Arrays and single values alike, scalar by scalar.
    auto take = [&](auto const *data) {
        const size_t n = size_t(value.components);
        out->clear();
        out->reserve(value.size * n);
        for (size_t i = 0; i < value.size * n; ++i) out->push_back(float(data[i]));
        *components = value.components;
        return !out->empty();
    };
    if (value.components < 1) return false;
    switch (value.type) {
    case PrimvarView::Type::Float: return take(value.floats());
    case PrimvarView::Type::Double: return take(value.doubles());
    case PrimvarView::Type::Int: return take(value.ints());
    default: return false;
    }
}

size_t PrimvarIndex(Interpolation interpolation, size_t pointIndex, size_t cornerIndex, size_t faceIndex)
{
    if (interpolation == Interpolation::FaceVarying) return cornerIndex;
    if (interpolation == Interpolation::Uniform) return faceIndex;
    if (interpolation == Interpolation::Constant) return 0;
    return pointIndex;
}

} // namespace prism::mesh
