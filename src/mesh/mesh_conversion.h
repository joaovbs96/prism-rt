#pragma once

// Polygon and subdivision mesh conversion shared by the loaders: the Hydra
// delegate (src/hydra/scene_bridge.cpp, from scene-index data sources), the
// standalone USD loader (src/usd/usd_primvars.cpp, from UsdGeomMesh) and the OBJ
// loader's displaced faces (src/obj/obj_scene.h). Each describes its mesh as
// a MeshSource: std-only views (spans) of arrays the loader keeps alive (the
// USD loaders' Vt arrays through src/usd/usd_mesh_source.h). ConvertMesh
// triangulates it into a prototype-space Mesh, refining subdivision surfaces
// (OpenSubdiv, subdivision.h) and displacing it by its material at load time.

#include "core/internal_export.h"
#include "scene/geometry.h"
#include <prism/shared_tangents.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

class Material;

namespace prism::mesh {

// Uniform subdivision of subdivision surfaces: the highest level, and the
// faces one mesh may refine to (meshes denser than that use lower levels, and
// their control hulls beyond it): prism:geometry:subdivisionLevel (0 renders control
// hulls) and prism:geometry:subdivisionMaxFaces, which default to
// PRISM_SUBDIVISION_LEVEL and PRISM_SUBDIVISION_MAX_FACES.
struct SubdivisionSettings {
    int level = 2;
    size_t maxFaces = size_t(1) << 16;
    // Meshes whose material displaces them (prism:geometry:displacementLevel,
    // prism:geometry:displacementMaxFaces).
    int displacementLevel = 4;
    size_t displacementMaxFaces = size_t(1) << 18;
    // Faces all refined prototypes of one scene build may add up to
    // (prism:geometry:subdivisionBudgetFaces). Beyond it the meshes that refine to
    // the most faces drop levels first. Each face costs a few hundred bytes
    // once triangulated, with normals, UVs, tangents and its Embree BVH.
    size_t budgetFaces = size_t(24) << 20;
    // prism:geometry:sharedTangents. Off, tangents come from each triangle alone, so
    // corners rarely merge (three vertices per triangle). On, corners merge by
    // position, normal, UV and primvars (and the handedness of their UVs), and
    // each merged vertex gets one tangent accumulated over its triangles. The front
    // ends resolve Auto (ResolveSharedTangents).
    prism::SharedTangents sharedTangents = prism::SharedTangents::Auto;
    // prism:geometry:bvhQuality: the build quality of the CPU BVHs. Not read by
    // mesh conversion; carried here so that a change rebuilds the geometry.
    prism::BvhQuality bvhQuality = prism::BvhQuality::Medium;  // resolved: never Auto

    bool operator==(SubdivisionSettings const &) const = default;
};

// Coarse-face metadata is immutable and shared by all placements of a prototype.
class SharedFaceTable {
public:
    SharedFaceTable() = default;
    SharedFaceTable(std::vector<int> values)
        : values(std::make_shared<const std::vector<int>>(std::move(values))) {}
    size_t size() const { return values ? values->size() : 0; }
    int operator[](size_t i) const { return (*values)[i]; }
private:
    std::shared_ptr<const std::vector<int>> values;
};

// A converted subdivision surface whose points move (MeshSource::deforms):
// its refinement, kept to evaluate the same mesh at other points through
// OpenSubdiv stencils instead of refining again (Reevaluate; motion blur's
// deforming steps, docs/motion_blur.md).
class Reevaluation;

// Everything mesh conversion derives from a prim except the Mesh itself. It
// is small enough to cache beside shared storage, so a reused conversion
// still replays its warnings and material-subset metadata.
struct MeshConversionInfo {
    std::shared_ptr<const Reevaluation> reevaluation;  // deforming subdivision surfaces
    SharedFaceTable coarseFaces;
    size_t faceCount = 0;
    size_t geometryHash = 0;
    size_t malformedFaceCount = 0;
    size_t degenerateFaceCount = 0;
    // Warnings after the motion check apply only once topology was readable.
    bool topologyRead = false;
    bool motionBlur = false;
    bool multipleUvSets = false;
    bool subdivisionControlHull = false;
    // A subdivision surface whose topology cannot be refined (ValidTopology):
    // it is converted unrefined, as its control hull.
    bool invalidSubdivisionTopology = false;
    int subdivisionLevel = 0;
    bool missingPoints = false;
    bool unsupportedPoints = false;
};

// Geometry allocates its transform as a raw pointer; free it with a mesh that
// is discarded because identical storage already exists.
struct ConvertedMeshDeleter {
    void operator()(Mesh *mesh) const
    {
        if (!mesh) return;
        delete mesh->transform;
        delete mesh;
    }
};

struct MeshConversion {
    MeshConversionInfo info;
    // Null when no triangle survived conversion.
    std::unique_ptr<Mesh, ConvertedMeshDeleter> mesh;
    // A refined mesh's points along each of PrepareMesh's `edges`, both ends included.
    std::vector<Float3> edgePoints;
};

// The materials that displace a mesh's faces.
struct Displacers {
    std::vector<Material const *> materials;
    // Per authored face: the one of `materials` that displaces it, or -1.
    // Empty: the first displaces every face.
    std::vector<int> faces;

    Displacers() = default;
    // One material for every face; null or without displacement: none.
    PRISM_INTERNAL_API Displacers(Material const *material);
    // Each face's own material.
    PRISM_INTERNAL_API explicit Displacers(std::span<Material const *const> faceMaterials);
    bool empty() const { return materials.empty(); }
    bool operator==(Displacers const &) const = default;
};

// A primvar's interpolation (USD's interpolation tokens; Unauthored: none
// authored, Other: a token this conversion does not know).
enum class Interpolation { Unauthored, Constant, Uniform, Varying, Vertex, FaceVarying, Instance, Other };

// The interpolation a USD interpolation token names ("constant", "uniform",
// "varying", "vertex", "faceVarying", "instance"; empty: Unauthored).
PRISM_INTERNAL_API Interpolation InterpolationFromName(std::string_view name);

// A primvar's value (indices applied): `size` elements of `components`
// scalars of `type`, contiguous at `data`, which its loader keeps alive.
// `array`: an array value (one element per point, face, ...), not a single
// value. Empty: no value; Unsupported: a value of another type.
struct PrimvarView {
    enum class Type { Empty, Unsupported, Float, Double, Int };
    // USD's role of the value's type (TextureCoordinate: texCoord2f and the
    // like); Unauthored: none (loaders without roles), Other: another role.
    enum class Role { Unauthored, TextureCoordinate, Other };
    Interpolation interpolation = Interpolation::Unauthored;
    Type type = Type::Empty;
    int components = 0;
    bool array = false;
    void const *data = nullptr;
    size_t size = 0;
    Role role = Role::Unauthored;

    bool empty() const { return type == Type::Empty; }
    // An array of `n`-component floats or doubles (points, normals, UVs).
    bool floatArray(int n) const { return array && components == n && type == Type::Float; }
    bool doubleArray(int n) const { return array && components == n && type == Type::Double; }
    float const *floats() const { return static_cast<float const *>(data); }
    double const *doubles() const { return static_cast<double const *>(data); }
    int const *ints() const { return static_cast<int const *>(data); }
};

// The texture coordinate set (1 .. kMaxTextureSpaces - 1) a primvar name
// feeds, or -1: the material layer's convention
// (material/program/texcoord_sets.h, TexcoordSetOfPrimvar), which the
// loaders pass down to this layer.
using TexcoordSetOfName = int (*)(std::string_view name);

// The mesh prim as the loaders read it. Empty strings are unauthored.
struct MeshSource {
    std::span<const int> faceVertexCounts, faceVertexIndices, holeIndices;
    PrimvarView points;   // 3 floats or doubles per point
    // The points that decide how faces are cut and which are degenerate, when not `points` (as
    // many): a motion step takes the frame's, as it is drawn with the frame mesh's triangles.
    PrimvarView cutPoints;
    PrimvarView normals;  // primvars:normals over normals
    PrimvarView uvs;      // primvar st, else uv
    bool multipleUvSets = false;
    // The other primvars (inherited constant ones included), for the mesh's
    // named primvars (geompropvalue lookups); points, normals and
    // namespaced names are skipped.
    std::vector<std::pair<std::string_view, PrimvarView>> primvars;
    // The texture coordinate set each primvar name feeds (TexcoordSets);
    // null: none feeds one.
    TexcoordSetOfName texcoordSetOf = nullptr;
    std::string_view subdivisionScheme;  // empty: none (a polygon mesh)
    std::string_view orientation;        // empty: rightHanded
    std::optional<bool> doubleSided;     // unauthored: single-sided
    // Subdivision tags.
    std::span<const int> creaseIndices, creaseLengths, cornerIndices;
    std::span<const float> creaseSharpnesses, cornerSharpnesses;
    std::string_view interpolateBoundary, faceVaryingLinearInterpolation, triangleSubdivisionRule;
    bool motionBlur = false;
    // The points vary over time (motion blur): a refined surface keeps its
    // refinement (MeshConversionInfo::reevaluation), and a polygon mesh converts
    // to the same vertices at any points.
    bool deforms = false;
};

// A named primvar of a mesh for materials (geompropvalue), as floats.
struct NamedPrimvar {
    std::string name;
    int components = 0;
    Interpolation interpolation = Interpolation::Unauthored;
    std::vector<float> values;
    // Authored as floats or doubles: subdivision can blend them.
    bool interpolable = false;
    // The texture coordinate set it feeds (TexcoordSets), or -1.
    int texcoordSet = -1;
};

// The texture coordinate set each of a mesh's named primvars feeds, or -1: a
// 2-component primvar whose name gives the set (`setOf`; null: none does)
// and whose role, when authored, is a texture coordinate. Of several naming
// one set, the first by name (byte order) feeds it. Set 0 is the mesh's main
// texture coordinates (MeshSource::uvs), never a named primvar's.
struct TexcoordCandidate {
    std::string_view name;
    int components = 0;
    PrimvarView::Role role = PrimvarView::Role::Unauthored;
};
PRISM_INTERNAL_API std::vector<int> TexcoordSets(std::span<const TexcoordCandidate> primvars, TexcoordSetOfName setOf);

// The primvars of a mesh other than its geometry (points, normals; texture
// coordinates are included), sorted by name, whose size fits their
// interpolation: the mesh's named primvars, with their texture coordinate
// sets. Constant displayColor and displayOpacity are left to the fallback
// material.
std::vector<NamedPrimvar> NamedPrimvars(MeshSource const &source, size_t points, size_t faces, size_t corners);

// Values of a primvar as floats (scalars, vectors; arrays or single values).
PRISM_INTERNAL_API bool PrimvarFloats(PrimvarView const &value, std::vector<float> *out, int *components);

// The index of a primvar value at one face corner for its interpolation.
size_t PrimvarIndex(Interpolation interpolation, size_t pointIndex, size_t cornerIndex, size_t faceIndex);

// The subdivision scheme a mesh refines with: the authored one, bilinear for
// displaced polygon meshes, "none" for polygon meshes.
std::string_view RefinementScheme(std::string_view authored, bool displaced);

// The faces a mesh refines to at each subdivision level up to the one its
// conversion would use (index = level); a single entry, its own face count,
// for meshes that do not refine. Reads only the topology. Of a displaced mesh
// with `faceDisplacers` (Displacers::faces), the faces no material displaces
// refine no further than without displacement.
PRISM_INTERNAL_API std::vector<size_t> RefinementFaces(std::span<const int> faceVertexCounts, std::string_view scheme,
                                    bool displaced, SubdivisionSettings const &subdivision,
                                    std::span<const int> faceDisplacers = {});

// Highest subdivision level for each mesh such that all of them together
// stay within the scene's refinement budget. Meshes are lowered one level
// at a time, always the one currently refining to the most faces, so dense
// meshes (whose control hulls are already fine) give up refinement first.
// Fixed entries (already converted prototypes) count but are not lowered.
PRISM_INTERNAL_API std::vector<int> BudgetSubdivisionLevels(std::vector<std::vector<size_t>> const &faces,
                                         std::vector<bool> const &fixed, size_t budget,
                                         size_t *plannedFaces, size_t *requestedFaces);

// Moves the vertices of a converted mesh by its materials' displacement
// (`coarseFaces`: the authored face of each triangle). Vertices at one position
// (seams of normals or texture coordinates, faces of two materials) move
// together, by the mean of the materials' offsets, so the surface stays closed;
// those at the position of a `fixed` one (a flag per vertex) stay. Normals and
// tangents are rebuilt.
void Displace(Mesh &mesh, Displacers const &displacers, SharedFaceTable const &coarseFaces,
              std::span<const uint8_t> fixed = {});

// The faces the polygon conversion skips as malformed (MeshConversionInfo::
// malformedFaceCount): fewer than three corners, corners past the end of the
// indices, or (outside holes) an index that is not a point.
PRISM_INTERNAL_API size_t MalformedFaceCount(std::span<const int> faceVertexCounts,
                                             std::span<const int> faceVertexIndices, std::span<const int> holes,
                                             size_t pointCount);
// The mesh warnings both front ends log, worded alike.
PRISM_INTERNAL_API std::string InvalidSubdivisionTopologyWarning(std::string_view path);
PRISM_INTERNAL_API std::string MalformedFacesWarning(std::string_view path, size_t count);

// Pure: touches no scene, Embree or material state, so loaders run it on TBB
// workers. The caller emits the warnings recorded in MeshConversionInfo.
// levelCap, when not negative, limits the subdivision level (see
// BudgetSubdivisionLevels). Faces that no displacer displaces convert as in the
// undisplaced mesh, and the displaced ones keep their edges with them.
PRISM_INTERNAL_API MeshConversion ConvertMesh(MeshSource const &source, SubdivisionSettings const &subdivision,
                           Displacers const &displacers = {}, int levelCap = -1,
                                              bool tangentIndependent = false);

// ConvertMesh in two steps, for loaders that build a displaced mesh while its
// material is still compiling. PrepareMesh does all that does not need the
// material (refinement, triangulation, tangents, the vertex merge) for a mesh
// that will be displaced (`displaced`: it is diced and refined as one);
// FinishMesh then displaces it by `displacers` (none: not displaced, which
// PrepareMesh must have been told too) and derives the geometry hash.
// ConvertMesh(source, s, d, cap, free) is PrepareMesh(source, s, !d.empty(), cap, free)
// followed by FinishMesh(conversion, d) when d displaces every face or none.
// `edges`: authored edges, each by the corner it starts at, to report in
// MeshConversion::edgePoints.
PRISM_INTERNAL_API MeshConversion PrepareMesh(MeshSource const &source, SubdivisionSettings const &subdivision,
                           bool displaced, int levelCap = -1, bool tangentIndependent = false,
                                              std::span<const int> edges = {});
PRISM_INTERNAL_API void FinishMesh(MeshConversion &conversion, Displacers const &displacers);

// Whether a mesh merges its corners before its tangents are derived
// (prism:geometry:sharedTangents): always with On, with Auto when every material bound to
// the mesh is free of the tangent frame (`tangentIndependent`). One rule for every
// loader (ConvertMesh, the polygon conversion).
inline bool SharesTangents(SubdivisionSettings const &subdivision, bool tangentIndependent)
{
    return subdivision.sharedTangents == prism::SharedTangents::On ||
           (subdivision.sharedTangents == prism::SharedTangents::Auto && tangentIndependent);
}

// The mode the scenes convert their meshes with: Auto shares as On does. Corners that
// are otherwise equal get equal tangents then, whether or not a material reads them.
inline prism::SharedTangents ResolveSharedTangents(prism::SharedTangents mode)
{
    return mode == prism::SharedTangents::Auto ? prism::SharedTangents::On : mode;
}

// For a mesh whose triangles are 3 consecutive indices over vertices of their
// own, or whose corners are shared within a face: per vertex, 1 when a triangle that
// uses it has left-handed UVs (a mirrored layout); triangles with degenerate UVs do
// not count. The flag takes the tangent's place in MergeVertices' key (shared
// tangents), so mirrored UV seams stay split.
PRISM_INTERNAL_API std::vector<uint8_t> CornerHandedness(Mesh const &mesh);

// Merges the vertices of a mesh whose attribute tuples (position, normal,
// texture coordinates, tangent, named primvars) are identical: the unique
// vertices keep the order of their first use, and the indices are remapped.
// `points`, when given, holds one value per vertex (a source point) and ends
// with the values of the kept vertices. `uniqueEstimate` sizes the storage.
// With `leftHanded` (one flag per vertex: shared tangents) the mesh has no
// tangents yet, the flag takes their place in the key and none are kept.
// `identities` (one per vertex, of a mesh whose points move) take the position's
// place, so that the same vertices merge wherever the points are.
PRISM_INTERNAL_API void MergeVertices(Mesh &mesh, std::vector<unsigned> *points = nullptr, size_t uniqueEstimate = 0,
                                      std::span<const uint8_t> leftHanded = {},
                                      std::span<const uint64_t> identities = {});

// Splits the vertices of an indexed mesh that triangles of both UV handednesses
// share, so that their tangents do not cancel; the split vertices come last.
void SplitMirroredVertices(Mesh &mesh);

// The mesh a conversion with a reevaluation made (`mesh`: its result, for
// the topology, texture coordinates and primvars) at other authored points
// (xyz per point): its vertices, normals and tangents, displaced again by
// the conversion's displacers. The same vertices as `mesh`, in its order;
// false when the point count differs.
PRISM_INTERNAL_API bool Reevaluate(Reevaluation const &reevaluation, Mesh const &mesh, std::span<const float> points,
                                   std::vector<Float3> &vertices, std::vector<Float3> &normals,
                                   std::vector<float> &tangents);

} // namespace prism::mesh
