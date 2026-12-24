// Mesh, spheres and instance descriptions: the views the scene retains, and
// the conversions a commit makes of them (triangle lists, the OBJ
// displacement of triangle slots, deforming points).

#include "scene_impl.h"
#include "curve_conversion.h"
#include "material/program/texcoord_sets.h"

namespace prism::scene_detail {

// A view the scene may keep: the caller's memory when an owner keeps it
// alive and it is packed, otherwise a packed copy.
BufferView Retain(BufferView view, const char* what)
{
    if (view.count == 0) return BufferView{};
    if (!view.data) Throw(ErrorCode::InvalidArgument, std::string(what) + ": no data for " +
                                                          std::to_string(view.count) + " elements");
    if (view.components == 0) Throw(ErrorCode::InvalidArgument, std::string(what) + ": zero components");
    const size_t packed = view.elementBytes();
    const size_t stride = view.strideBytes ? view.strideBytes : packed;
    if (view.owner && stride == packed) {
        view.strideBytes = 0;
        return view;
    }
    auto copy = std::make_shared<std::vector<unsigned char>>(view.count * packed);
    auto const* source = static_cast<unsigned char const*>(view.data);
    for (size_t i = 0; i < view.count; ++i) std::memcpy(copy->data() + i * packed, source + i * stride, packed);
    view.data = copy->data();
    view.owner = std::shared_ptr<const void>(copy, copy->data());
    view.strideBytes = 0;
    return view;
}

bool IsFloat(BufferView const& v) { return v.type == DataType::Float32 || v.type == DataType::Float64; }
bool IsInt(BufferView const& v) { return v.type == DataType::Int32 || v.type == DataType::UInt32; }

void CheckArray(BufferView const& v, const char* what, uint32_t components, bool floats, bool ints)
{
    if (v.empty()) return;
    Check(!components || v.components == components,
          std::string(what) + " needs " + std::to_string(components) + " components per element");
    Check((floats && IsFloat(v)) || (ints && IsInt(v)), std::string(what) + " has an unsupported data type");
}

MeshDesc RetainMesh(MeshDesc desc)
{
    Check(!desc.points.empty(), "a mesh needs points");
    for (auto& sample : desc.points) {
        sample.value = Retain(std::move(sample.value), "mesh points");
        CheckArray(sample.value, "mesh points", 3, true, false);
    }
    desc.faceVertexCounts = Retain(std::move(desc.faceVertexCounts), "faceVertexCounts");
    desc.faceVertexIndices = Retain(std::move(desc.faceVertexIndices), "faceVertexIndices");
    CheckArray(desc.faceVertexCounts, "faceVertexCounts", 1, false, true);
    CheckArray(desc.faceVertexIndices, "faceVertexIndices", 1, false, true);
    Check(!desc.faceVertexCounts.empty() || desc.faceVertexIndices.count % 3 == 0,
          "a triangle list needs three indices per triangle");
    desc.normals = Retain(std::move(desc.normals), "normals");
    CheckArray(desc.normals, "normals", 3, true, false);
    for (auto& sample : desc.normalSamples) {
        sample.value = Retain(std::move(sample.value), "normalSamples");
        CheckArray(sample.value, "normalSamples", 3, true, false);
        Check(sample.value.count == desc.normals.count, "normalSamples need as many elements as normals");
    }
    desc.uvs = Retain(std::move(desc.uvs), "uvs");
    CheckArray(desc.uvs, "uvs", 2, true, false);
    desc.tangents = Retain(std::move(desc.tangents), "tangents");
    Check(desc.tangents.empty() || (desc.tangents.components == 4 && desc.tangents.type == DataType::Float32),
          "tangents need 4 Float32 components");
    for (auto& primvar : desc.primvars) {
        primvar.data = Retain(std::move(primvar.data), "primvar");
        Check(primvar.data.components >= 1 && primvar.data.components <= 4, "primvar '" + primvar.name +
              "' needs 1-4 components");
        Check(primvar.data.type != DataType::UInt8, "primvar '" + primvar.name + "' has an unsupported data type");
    }
    desc.velocities = Retain(std::move(desc.velocities), "velocities");
    CheckArray(desc.velocities, "velocities", 3, true, false);
    desc.accelerations = Retain(std::move(desc.accelerations), "accelerations");
    CheckArray(desc.accelerations, "accelerations", 3, true, false);
    auto& s = desc.subdivision;
    s.creaseIndices = Retain(std::move(s.creaseIndices), "creaseIndices");
    s.creaseLengths = Retain(std::move(s.creaseLengths), "creaseLengths");
    s.creaseSharpness = Retain(std::move(s.creaseSharpness), "creaseSharpness");
    s.cornerIndices = Retain(std::move(s.cornerIndices), "cornerIndices");
    s.cornerSharpness = Retain(std::move(s.cornerSharpness), "cornerSharpness");
    s.holeIndices = Retain(std::move(s.holeIndices), "holeIndices");
    for (auto const* ints : {&s.creaseIndices, &s.creaseLengths, &s.cornerIndices, &s.holeIndices})
        Check(ints->empty() || (ints->type == DataType::Int32 && ints->components == 1),
              "subdivision tags need Int32 indices");
    for (auto const* floats : {&s.creaseSharpness, &s.cornerSharpness})
        Check(floats->empty() || (floats->type == DataType::Float32 && floats->components == 1),
              "subdivision sharpness needs Float32 values");
    desc.faceMaterialSlots = Retain(std::move(desc.faceMaterialSlots), "faceMaterialSlots");
    CheckArray(desc.faceMaterialSlots, "faceMaterialSlots", 1, false, true);
    desc.singleSidedFaces = Retain(std::move(desc.singleSidedFaces), "singleSidedFaces");
    Check(desc.singleSidedFaces.empty() ||
              (desc.singleSidedFaces.type == DataType::UInt8 && desc.singleSidedFaces.components == 1),
          "singleSidedFaces needs one UInt8 per face");
    return desc;
}

SpheresDesc RetainSpheres(SpheresDesc desc)
{
    Check(!desc.centers.empty(), "spheres need centers");
    for (auto& sample : desc.centers) {
        sample.value = Retain(std::move(sample.value), "sphere centers");
        Check(sample.value.components == 3 && sample.value.type == DataType::Float32,
              "sphere centers need 3 Float32 components");
    }
    desc.radii = Retain(std::move(desc.radii), "sphere radii");
    Check(desc.radii.components == 1 && desc.radii.type == DataType::Float32, "sphere radii need Float32 values");
    Check(!desc.radii.empty() && desc.radii.count == Nearest(desc.centers).count,
          "spheres need one radius per center");
    return desc;
}

CurvesDesc RetainCurves(CurvesDesc desc)
{
    Check(!desc.points.empty(), "curves need points");
    for (auto& sample : desc.points) {
        sample.value = Retain(std::move(sample.value), "curve points");
        CheckArray(sample.value, "curve points", 3, true, false);
    }
    desc.curveVertexCounts = Retain(std::move(desc.curveVertexCounts), "curveVertexCounts");
    desc.curveIndices = Retain(std::move(desc.curveIndices), "curveIndices");
    CheckArray(desc.curveVertexCounts, "curveVertexCounts", 1, false, true);
    CheckArray(desc.curveIndices, "curveIndices", 1, false, true);
    desc.widths = Retain(std::move(desc.widths), "curve widths");
    Check(desc.widths.empty() || (desc.widths.components == 1 && desc.widths.type == DataType::Float32),
          "curve widths need Float32 values");
    desc.normals = Retain(std::move(desc.normals), "curve normals");
    CheckArray(desc.normals, "curve normals", 3, true, false);
    for (auto& primvar : desc.primvars) {
        primvar.data = Retain(std::move(primvar.data), "primvar");
        Check(primvar.data.components >= 1 && primvar.data.components <= 4, "primvar '" + primvar.name +
              "' needs 1-4 components");
        Check(primvar.data.type != DataType::UInt8, "primvar '" + primvar.name + "' has an unsupported data type");
    }
    // Sizes and counts: the conversion checks them now, so an inconsistent
    // description fails here and not at commit.
    curves::Convert(desc, 1.0, true);
    return desc;
}

VolumeDesc RetainVolume(VolumeDesc desc)
{
    for (VolumeFieldDesc& field : desc.fields) {
        if (!field.file.empty()) continue;
        field.values = Retain(std::move(field.values), "volume field values");
        Check(field.values.type == DataType::Float32 && field.values.components == 1,
              "a dense volume field needs Float32 values");
        Check(field.dims[0] > 0 && field.dims[1] > 0 && field.dims[2] > 0 &&
                  field.values.count == size_t(field.dims[0]) * size_t(field.dims[1]) * size_t(field.dims[2]),
              "a dense volume field needs dims[0] * dims[1] * dims[2] values");
    }
    return desc;
}

InstanceDesc RetainInstance(InstanceDesc desc)
{
    Check(!desc.transform.empty(), "an instance needs a transform");
    for (auto& primvar : desc.primvars) {
        primvar.data = Retain(std::move(primvar.data), "instance primvar");
        Check(primvar.data.count >= 1 && primvar.data.components >= 1 && primvar.data.components <= 4 &&
                  primvar.data.type != DataType::UInt8,
              "instance primvar '" + primvar.name + "' needs 1-4 numeric components");
    }
    return desc;
}

// Typed reads of retained views.
float FloatAt(BufferView const& v, size_t i)
{
    return v.type == DataType::Float64 ? float(static_cast<double const*>(v.data)[i])
                                       : static_cast<float const*>(v.data)[i];
}
int IntAt(BufferView const& v, size_t i)
{
    return v.type == DataType::UInt32 ? int(static_cast<uint32_t const*>(v.data)[i])
                                      : static_cast<int32_t const*>(v.data)[i];
}

mesh::Interpolation ToInternal(Interpolation i)
{
    switch (i) {
    case Interpolation::Constant: return mesh::Interpolation::Constant;
    case Interpolation::Uniform: return mesh::Interpolation::Uniform;
    case Interpolation::Varying: return mesh::Interpolation::Varying;
    case Interpolation::Vertex: return mesh::Interpolation::Vertex;
    case Interpolation::FaceVarying: return mesh::Interpolation::FaceVarying;
    case Interpolation::Instance: return mesh::Interpolation::Instance;
    }
    return mesh::Interpolation::Vertex;
}

mesh::PrimvarView View(BufferView const& v, Interpolation interpolation)
{
    mesh::PrimvarView view;
    view.interpolation = ToInternal(interpolation);
    if (v.empty()) return view;
    using Type = mesh::PrimvarView::Type;
    view.type = v.type == DataType::Float32 ? Type::Float
        : v.type == DataType::Float64 ? Type::Double
        : (v.type == DataType::Int32 || v.type == DataType::UInt32) ? Type::Int : Type::Unsupported;
    view.components = int(v.components);
    view.array = true;
    view.data = v.data;
    view.size = v.count;
    return view;
}

std::span<const int> Ints(BufferView const& v)
{
    return v.empty() ? std::span<const int>() : std::span<const int>(static_cast<int const*>(v.data), v.count);
}
std::span<const float> Floats(BufferView const& v)
{
    return v.empty() ? std::span<const float>() : std::span<const float>(static_cast<float const*>(v.data), v.count);
}

const char* SchemeName(SubdivisionDesc::Scheme scheme)
{
    switch (scheme) {
    case SubdivisionDesc::Scheme::CatmullClark: return "catmullClark";
    case SubdivisionDesc::Scheme::Loop: return "loop";
    case SubdivisionDesc::Scheme::Bilinear: return "bilinear";
    default: return "none";
    }
}

// The mesh conversion's view of a mesh description. `counts` holds the face
// sizes of a triangle list converted as a polygon mesh.
mesh::MeshSource SourceOf(MeshDesc const& desc, std::vector<int> const& counts)
{
    mesh::MeshSource source;
    source.faceVertexCounts = desc.faceVertexCounts.empty() ? std::span<const int>(counts) : Ints(desc.faceVertexCounts);
    source.faceVertexIndices = Ints(desc.faceVertexIndices);
    source.holeIndices = Ints(desc.subdivision.holeIndices);
    source.points = View(Nearest(desc.points), Interpolation::Vertex);
    source.normals = View(desc.normals, desc.normalsInterpolation);
    source.uvs = View(desc.uvs, desc.uvsInterpolation);
    source.primvars.reserve(desc.primvars.size());
    for (auto const& primvar : desc.primvars)
        source.primvars.emplace_back(primvar.name, View(primvar.data, primvar.interpolation));
    source.texcoordSetOf = &prism::material::TexcoordSetOfPrimvar;
    source.subdivisionScheme = SchemeName(desc.subdivision.scheme);
    source.orientation = desc.leftHanded ? "leftHanded" : "";
    source.doubleSided = desc.doubleSided;
    source.creaseIndices = Ints(desc.subdivision.creaseIndices);
    source.creaseLengths = Ints(desc.subdivision.creaseLengths);
    source.cornerIndices = Ints(desc.subdivision.cornerIndices);
    source.creaseSharpnesses = Floats(desc.subdivision.creaseSharpness);
    source.cornerSharpnesses = Floats(desc.subdivision.cornerSharpness);
    source.interpolateBoundary = desc.subdivision.interpolateBoundary;
    source.faceVaryingLinearInterpolation = desc.subdivision.faceVaryingLinearInterpolation;
    source.triangleSubdivisionRule = desc.subdivision.triangleSubdivisionRule;
    return source;
}

bool PerVertex(BufferView const& v, Interpolation i)
{
    return v.empty() || i == Interpolation::Vertex || i == Interpolation::Varying || i == Interpolation::Constant;
}

// A triangle list whose attributes are per vertex: its arrays are the mesh.
bool VerbatimTriangles(MeshDesc const& desc)
{
    if (!desc.faceVertexCounts.empty()) return false;
    if (!PerVertex(desc.normals, desc.normalsInterpolation) || !PerVertex(desc.uvs, desc.uvsInterpolation)) return false;
    for (auto const& primvar : desc.primvars)
        if (!PerVertex(primvar.data, primvar.interpolation)) return false;
    return desc.subdivision.scheme == SubdivisionDesc::Scheme::None;
}

// The element of a per-vertex (or constant) attribute at a vertex.
size_t ElementAt(BufferView const& v, Interpolation i, size_t vertex)
{
    return i == Interpolation::Constant ? 0 : vertex;
}

// A triangle list as given: positions, normals, uvs, tangents and primvars
// per vertex (glTF and OBJ meshes). Without normals the mesh is faceted, as
// a USD polygon mesh without normals is: every triangle gets its own three
// vertices, all carrying its geometric normal. Uvs left out are zero;
// tangents left empty come from the uvs at setupEmbree.
std::unique_ptr<Mesh, mesh::ConvertedMeshDeleter> TriangleMesh(MeshDesc const& desc)
{
    std::unique_ptr<Mesh, mesh::ConvertedMeshDeleter> result(new Mesh());
    Mesh& m = *result;
    BufferView const& points = Nearest(desc.points);
    const size_t sourceCount = points.count;
    const size_t triangles = desc.faceVertexIndices.count / 3;
    std::vector<unsigned> given;
    given.reserve(triangles * 3);
    for (size_t t = 0; t < triangles; ++t) {
        const int a = IntAt(desc.faceVertexIndices, 3 * t), b = IntAt(desc.faceVertexIndices, 3 * t + 1),
                  c = IntAt(desc.faceVertexIndices, 3 * t + 2);
        Check(a >= 0 && b >= 0 && c >= 0 && size_t(a) < sourceCount && size_t(b) < sourceCount &&
                  size_t(c) < sourceCount,
              "triangle " + std::to_string(t) + " has a vertex index out of range");
        given.insert(given.end(), {unsigned(a), unsigned(b), unsigned(c)});
    }
    const bool faceted = desc.normals.empty();
    // The source vertex behind each output vertex.
    std::vector<unsigned> origin;
    size_t n = sourceCount;
    if (faceted) {
        origin = given;
        n = given.size();
        m.indices.resize(n);
        for (size_t i = 0; i < n; ++i) m.indices[i] = unsigned(i);
    } else {
        m.indices = given;
    }
    auto from = [&](size_t i) { return faceted ? size_t(origin[i]) : i; };
    m.vertices.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const size_t v = from(i);
        m.vertices[i] = Float3(FloatAt(points, 3 * v), FloatAt(points, 3 * v + 1), FloatAt(points, 3 * v + 2));
    }
    if (!faceted) {
        Check(desc.normalsInterpolation == Interpolation::Constant || desc.normals.count >= n,
              "a triangle list needs a normal per vertex");
        m.normals.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const size_t e = ElementAt(desc.normals, desc.normalsInterpolation, i);
            m.normals[i] = Float3(FloatAt(desc.normals, 3 * e), FloatAt(desc.normals, 3 * e + 1),
                                  FloatAt(desc.normals, 3 * e + 2));
        }
    } else {
        m.normals.resize(n);
        for (size_t t = 0; t < triangles; ++t) {
            Float3 normal = cross(m.vertices[3 * t + 1] - m.vertices[3 * t], m.vertices[3 * t + 2] - m.vertices[3 * t]);
            normal = dot(normal, normal) > 0.0f ? normal.normalize() : Float3(0.0f, 1.0f, 0.0f);
            for (size_t k = 0; k < 3; ++k) m.normals[3 * t + k] = normal;
        }
    }
    m.texcoords.resize(n, Float2(0.0f, 0.0f));
    if (!desc.uvs.empty()) {
        Check(desc.uvsInterpolation == Interpolation::Constant || desc.uvs.count >= sourceCount,
              "a triangle list needs a uv per vertex");
        for (size_t i = 0; i < n; ++i) {
            const size_t e = ElementAt(desc.uvs, desc.uvsInterpolation, from(i));
            m.texcoords[i] = Float2(FloatAt(desc.uvs, 2 * e), FloatAt(desc.uvs, 2 * e + 1));
        }
    }
    if (!desc.tangents.empty()) {
        Check(desc.tangents.count >= sourceCount, "a triangle list needs a tangent per vertex");
        auto const* t = static_cast<float const*>(desc.tangents.data);
        m.tangents.resize(4 * n);
        for (size_t i = 0; i < n; ++i)
            std::copy(t + 4 * from(i), t + 4 * from(i) + 4, m.tangents.begin() + std::ptrdiff_t(4 * i));
    }
    int stride = 0;
    for (auto const& primvar : desc.primvars) {
        Check(primvar.interpolation == Interpolation::Constant || primvar.data.count >= sourceCount,
              "primvar '" + primvar.name + "' needs a value per vertex");
        m.primvars.push_back({primvar.name, int(primvar.data.components), stride});
        stride += int(primvar.data.components);
    }
    {
        // Texture coordinate sets by name (the SDK's primvars have no role).
        std::vector<mesh::TexcoordCandidate> candidates;
        for (auto const& primvar : m.primvars) candidates.push_back({primvar.name, primvar.components});
        const std::vector<int> sets = mesh::TexcoordSets(candidates, &prism::material::TexcoordSetOfPrimvar);
        for (size_t p = 0; p < m.primvars.size(); ++p) m.primvars[p].texcoordSet = sets[p];
    }
    m.primvarStride = stride;
    if (stride) {
        m.primvarValues.resize(n * size_t(stride));
        for (size_t p = 0; p < desc.primvars.size(); ++p) {
            auto const& primvar = desc.primvars[p];
            const int components = int(primvar.data.components);
            for (size_t i = 0; i < n; ++i) {
                const size_t e = ElementAt(primvar.data, primvar.interpolation, from(i));
                for (int c = 0; c < components; ++c) {
                    const size_t k = e * size_t(components) + size_t(c);
                    const float value = primvar.data.type == DataType::Int32 ? float(static_cast<int32_t const*>(primvar.data.data)[k])
                        : primvar.data.type == DataType::UInt32 ? float(static_cast<uint32_t const*>(primvar.data.data)[k])
                        : FloatAt(primvar.data, k);
                    m.primvarValues[i * size_t(stride) + size_t(m.primvars[p].offset) + size_t(c)] = value;
                }
            }
        }
    }
    // Single-sided triangles (glTF materials that are not doubleSided).
    if (!desc.doubleSided) {
        m.single_sided_all = true;
    } else if (!desc.singleSidedFaces.empty()) {
        auto const* flags = static_cast<uint8_t const*>(desc.singleSidedFaces.data);
        const size_t count = std::min(desc.singleSidedFaces.count, triangles);
        const bool all = count == triangles && std::all_of(flags, flags + count, [](uint8_t f) { return f != 0; });
        const bool none = std::none_of(flags, flags + count, [](uint8_t f) { return f != 0; });
        if (all && count) m.single_sided_all = true;
        else if (!none) {
            m.single_sided.assign(flags, flags + count);
            m.single_sided.resize(triangles, 0);
        }
    }
    return result;
}

// The OBJ loader's displacement, for a triangle list whose slots displace:
// each displacing slot's faces become a mesh (corners at one position
// welded, so the surface stays closed), refined bilinearly to the
// displacement level within its face limit and displaced, appended after the
// other faces. `slots` (per triangle) is updated to the new triangles.
size_t DisplaceTriangleSlots(Mesh& mesh, std::vector<int>& slots, std::vector<Material*> const& materials,
                             mesh::SubdivisionSettings const& subdivision, size_t* displacedSlots)
{
    std::map<int, std::vector<size_t>> displaced; // slot -> triangles
    const size_t triangles = mesh.indices.size() / 3;
    for (size_t t = 0; t < triangles; ++t) {
        const int slot = slots[t];
        Material* material = size_t(slot) < materials.size() ? materials[size_t(slot)] : nullptr;
        if (material && material->hasDisplacement()) displaced[slot].push_back(t);
    }
    *displacedSlots = displaced.size();
    if (displaced.empty()) return 0;
    std::vector<Float3> keptVertices, keptNormals;
    std::vector<Float2> keptTexcoords;
    std::vector<unsigned> keptIndices;
    std::vector<int> keptSlots;
    for (size_t t = 0; t < triangles; ++t) {
        const int slot = slots[t];
        if (displaced.contains(slot)) continue;
        for (int k = 0; k < 3; ++k) {
            const unsigned v = mesh.indices[3 * t + k];
            keptIndices.push_back(unsigned(keptVertices.size()));
            keptVertices.push_back(mesh.vertices[v]);
            keptNormals.push_back(mesh.normals[v]);
            keptTexcoords.push_back(mesh.texcoords[v]);
        }
        keptSlots.push_back(slot);
    }
    size_t refinedTriangles = 0;
    for (auto const& [slot, faces] : displaced) {
        std::vector<int> counts, corners;
        std::vector<float> points, uvs; // xyz per point, uv per corner
        std::map<std::array<float, 3>, int> welded;
        for (size_t t : faces) {
            counts.push_back(3);
            for (int k = 0; k < 3; ++k) {
                const unsigned v = mesh.indices[3 * t + k];
                const std::array<float, 3> key{mesh.vertices[v].x(), mesh.vertices[v].y(), mesh.vertices[v].z()};
                auto [found, added] = welded.emplace(key, int(points.size() / 3));
                if (added) points.insert(points.end(), key.begin(), key.end());
                corners.push_back(found->second);
                uvs.push_back(mesh.texcoords[v].u());
                uvs.push_back(mesh.texcoords[v].v());
            }
        }
        using PrimvarView = mesh::PrimvarView;
        mesh::MeshSource source;
        source.faceVertexCounts = counts;
        source.faceVertexIndices = corners;
        source.points = {mesh::Interpolation::Vertex, PrimvarView::Type::Float, 3, true, points.data(), points.size() / 3};
        source.uvs = {mesh::Interpolation::FaceVarying, PrimvarView::Type::Float, 2, true, uvs.data(), uvs.size() / 2};
        source.doubleSided = true;
        mesh::MeshConversion conversion = mesh::ConvertMesh(source, subdivision, materials[size_t(slot)], -1,
            materials[size_t(slot)] && materials[size_t(slot)]->tangentIndependent());
        if (!conversion.mesh) continue;
        Mesh const& refined = *conversion.mesh;
        const unsigned base = unsigned(keptVertices.size());
        keptVertices.insert(keptVertices.end(), refined.vertices.begin(), refined.vertices.end());
        keptNormals.insert(keptNormals.end(), refined.normals.begin(), refined.normals.end());
        keptTexcoords.insert(keptTexcoords.end(), refined.texcoords.begin(), refined.texcoords.end());
        for (unsigned index : refined.indices) keptIndices.push_back(base + index);
        keptSlots.insert(keptSlots.end(), refined.indices.size() / 3, slot);
        refinedTriangles += refined.indices.size() / 3;
    }
    mesh.vertices = std::move(keptVertices);
    mesh.normals = std::move(keptNormals);
    mesh.texcoords = std::move(keptTexcoords);
    mesh.indices = std::move(keptIndices);
    mesh.tangents.clear();
    // Primvars and single-sided flags do not survive (as in the OBJ loader,
    // whose meshes had neither).
    mesh.primvars.clear();
    mesh.primvarStride = 0;
    mesh.primvarValues.clear();
    mesh.single_sided.clear();
    slots = std::move(keptSlots);
    return refinedTriangles;
}

// The displacers of a polygon mesh's faces, from its slots' materials (null: one that does not displace).
mesh::Displacers SlotDisplacers(MeshDesc const& desc, size_t faces,
                                std::vector<std::shared_ptr<Material>> const& slotMaterials)
{
    if (slotMaterials.empty()) return {};
    BufferView const& slots = desc.faceMaterialSlots;
    if (slots.empty()) return slotMaterials[0].get();
    std::vector<Material const*> faceMaterials(faces, slotMaterials[0].get());
    for (size_t f = 0; f < faces && f < slots.count; ++f) {
        const int slot = IntAt(slots, f);
        if (slot > 0 && size_t(slot) < slotMaterials.size()) faceMaterials[f] = slotMaterials[size_t(slot)].get();
    }
    return mesh::Displacers(faceMaterials);
}

// ── Deformation (docs/motion_blur.md)

// Whether a mesh's points move: several point samples, or velocities for the
// static sample's points (USD's rule: velocities win when the counts match).
bool Deforms(MeshDesc const& desc)
{
    if (desc.points.empty()) return false;
    if (!desc.velocities.empty() && desc.velocities.count == Nearest(desc.points).count &&
        desc.velocities.components == 3 && IsFloat(desc.velocities))
        return true;
    if (!motion::Animated(desc.points)) return false;
    const size_t count = desc.points.front().value.count;
    for (auto const& sample : desc.points)
        if (sample.value.count != count) return false;
    return true;
}

// The vectors at `time` as 3 floats each, between the samples bracketing it;
// false: those have different counts.
static bool VectorsAt(Sampled<BufferView> const& samples, double time, std::vector<float>& out)
{
    const motion::Bracket b = motion::BracketOf(samples, time);
    BufferView const& a = samples[b.lower].value;
    BufferView const& c = samples[b.upper].value;
    if (a.count != c.count) return false;
    out.resize(3 * a.count);
    const float w = float(b.weight);
    for (size_t i = 0; i < 3 * a.count; ++i) {
        const float x = FloatAt(a, i), y = FloatAt(c, i);
        out[i] = b.lower == b.upper ? x : x + (y - x) * w;
    }
    return true;
}

// A mesh's points at `time` as 3 floats each: moved by its velocities (and
// accelerations) from the last sample at or before the frame time (the
// first after it when there is none), as UsdGeomPointBased::
// ComputePointsAtTime; otherwise between the samples bracketing it.
bool PointsAt(MeshDesc const& desc, double time, double timeCodesPerSecond, std::vector<float>& out)
{
    Sampled<BufferView> const& points = desc.points;
    const BufferView& nearest = Nearest(points);
    if (!desc.velocities.empty() && desc.velocities.count == nearest.count) {
        size_t base = 0;
        for (size_t i = 0; i < points.size(); ++i)
            if (points[i].time <= 0.0 && (points[base].time > 0.0 || points[i].time >= points[base].time)) base = i;
        BufferView const& p = points[base].value;
        if (p.count != desc.velocities.count) return false;
        const bool accelerated = desc.accelerations.count == p.count && desc.accelerations.components == 3;
        out.resize(3 * p.count);
        for (size_t i = 0; i < p.count; ++i) {
            const std::array<float, 3> position{FloatAt(p, 3 * i), FloatAt(p, 3 * i + 1), FloatAt(p, 3 * i + 2)};
            const std::array<float, 3> velocity{FloatAt(desc.velocities, 3 * i), FloatAt(desc.velocities, 3 * i + 1),
                                                FloatAt(desc.velocities, 3 * i + 2)};
            std::array<float, 3> acceleration{};
            if (accelerated)
                acceleration = {FloatAt(desc.accelerations, 3 * i), FloatAt(desc.accelerations, 3 * i + 1),
                                FloatAt(desc.accelerations, 3 * i + 2)};
            const auto moved = motion::MovedPoint(position, velocity, accelerated ? &acceleration : nullptr, time,
                                                  points[base].time, timeCodesPerSecond);
            for (int c = 0; c < 3; ++c) out[3 * i + size_t(c)] = moved[size_t(c)];
        }
        return true;
    }
    return VectorsAt(points, time, out);
}

// A mesh's normals at `time`; false: MeshDesc::normals hold at every time.
bool NormalsAt(MeshDesc const& desc, double time, std::vector<float>& out)
{
    return !desc.normalSamples.empty() && VectorsAt(desc.normalSamples, time, out);
}

} // namespace prism::scene_detail
