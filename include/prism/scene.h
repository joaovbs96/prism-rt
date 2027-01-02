#pragma once

// The public scene (docs/sdk.md): meshes,
// analytic spheres, instances, materials, lights, environments and cameras
// as handles; commit() publishes them as a renderable revision.
//
// Edit model: one writer per scene (external synchronisation); edits are
// recorded and nothing changes for rendering until commit(). commit() is
// incremental: it rebuilds what its edits reach (DirtyKind) and reuses the
// rest (compiled materials, mesh conversions, the acceleration structure);
// sessions keep rendering the previous revision until the new one is
// published. Cameras are the exception: a render reads its camera when it
// starts, so camera edits need no commit and may come from any thread.

#include "defaults.h"
#include "environment_defaults.h"
#include "material.h"
#include "bvh_quality.h"
#include "curve_acceleration.h"
#include "shared_tangents.h"
#include "types.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace prism {

class Renderer;
namespace detail { struct SceneAccess; }

// Handles: a 32-bit slot and a 32-bit generation; 0 is no handle. A removed
// handle throws Error(InvalidHandle); handles of another scene are not
// detected (they may name an object of this one).
template <class Tag>
struct Handle {
    uint64_t v = 0;
    explicit operator bool() const { return v != 0; }
    bool operator==(Handle const&) const = default;
    auto operator<=>(Handle const&) const = default;
};
using MeshId = Handle<struct MeshTag>;
using SpheresId = Handle<struct SpheresTag>;
using CurvesId = Handle<struct CurvesTag>;
using InstanceId = Handle<struct InstanceTag>;
using MaterialId = Handle<struct MaterialTag>;
using LightId = Handle<struct LightTag>;
using EnvironmentId = Handle<struct EnvironmentTag>;
using CameraId = Handle<struct CameraTag>;
using VolumeId = Handle<struct VolumeTag>;

// The prototype of an instance (mesh, spheres, curves or volume), built from
// their handles. Laid out like std::variant<MeshId, SpheresId> (handle, then kind
// index), so code built against 1.0 keeps passing InstanceDesc.
class PrototypeId {
public:
    enum class Kind : uint8_t { Mesh = 0, Spheres = 1, Curves = 2, Volume = 3 };
    constexpr PrototypeId() = default;  // no mesh
    constexpr PrototypeId(MeshId id) : m_value(id.v), m_kind(Kind::Mesh) {}
    constexpr PrototypeId(SpheresId id) : m_value(id.v), m_kind(Kind::Spheres) {}
    constexpr PrototypeId(CurvesId id) : m_value(id.v), m_kind(Kind::Curves) {}
    constexpr PrototypeId(VolumeId id) : m_value(id.v), m_kind(Kind::Volume) {}
    [[deprecated("use PrototypeId(MeshId) or PrototypeId(SpheresId); removed in 2.0")]]
    PrototypeId(std::variant<MeshId, SpheresId> const& id)
        : m_value(id.index() == 0 ? std::get<0>(id).v : std::get<1>(id).v),
          m_kind(id.index() == 0 ? Kind::Mesh : Kind::Spheres) {}

    constexpr Kind kind() const { return m_kind; }
    constexpr uint64_t value() const { return m_value; }
    explicit constexpr operator bool() const { return m_value != 0; }
    // The handle of the expected kind; Error(InvalidArgument) naming both
    // kinds for another.
    MeshId mesh() const { return MeshId{expect(Kind::Mesh)}; }
    SpheresId spheres() const { return SpheresId{expect(Kind::Spheres)}; }
    CurvesId curves() const { return CurvesId{expect(Kind::Curves)}; }
    VolumeId volume() const { return VolumeId{expect(Kind::Volume)}; }
    static constexpr char const* KindName(Kind kind)
    {
        return kind == Kind::Mesh      ? "mesh"
               : kind == Kind::Spheres ? "spheres"
               : kind == Kind::Curves  ? "curves"
                                       : "volume";
    }

    [[deprecated("use kind() and mesh(), spheres(), curves() or volume(); removed in 2.0")]]
    operator std::variant<MeshId, SpheresId>() const
    {
        if (m_kind == Kind::Spheres) return SpheresId{m_value};
        return MeshId{expect(Kind::Mesh)};
    }

    constexpr bool operator==(PrototypeId const& other) const
    {
        return m_value == other.m_value && m_kind == other.m_kind;
    }

private:
    uint64_t expect(Kind wanted) const
    {
        if (m_kind != wanted)
            throw Error(ErrorCode::InvalidArgument, std::string("the prototype is ") + KindName(m_kind) +
                                                        ", expected " + KindName(wanted));
        return m_value;
    }
    uint64_t m_value = 0;
    Kind m_kind = Kind::Mesh;
    uint8_t m_padding[7] = {};  // zero: the variant index of any standard library reads the kind
};
static_assert(sizeof(PrototypeId) == 16 && alignof(PrototypeId) == 8);

// USD's primvar interpolations.
enum class Interpolation { Constant, Uniform, Varying, Vertex, FaceVarying, Instance };

// Named data for MDL scene-data lookups (MaterialX geompropvalue), as floats,
// doubles or ints of 1-4 components (constant ones: one element).
struct Primvar {
    std::string name;
    Interpolation interpolation = Interpolation::Vertex;
    BufferView data;
};

struct SubdivisionDesc {
    enum class Scheme { None, CatmullClark, Loop, Bilinear } scheme = Scheme::None;
    // Highest level for this mesh (-1: the scene's SceneOptions); the scene's
    // face limits and refinement budget may lower it.
    int level = -1;
    BufferView creaseIndices, creaseLengths, creaseSharpness;   // Int32, Int32, Float32
    BufferView cornerIndices, cornerSharpness;                  // Int32, Float32
    BufferView holeIndices;  // Int32 faces that are holes (polygon meshes too)
    // USD's subdivision tags by token (empty: USD's fallback).
    std::string interpolateBoundary, faceVaryingLinearInterpolation, triangleSubdivisionRule;
};

// A mesh in its own (prototype) space.
//
// Two forms:
// - Triangle list (faceVertexCounts empty): faceVertexIndices are triangles;
//   normals, uvs, tangents and primvars are per vertex (or constant) and are
//   used as given. Without normals the mesh is faceted (each triangle
//   gets its own vertices carrying its geometric normal); uvs default to zero.
// - Polygon mesh (faceVertexCounts given): faces are triangulated as the
//   Hydra delegate's (concave faces stay inside their outline); where no
//   normals are authored a polygon mesh without subdivision is faceted
//   (geometric normals) and a subdivision surface gets area-weighted ones;
//   authored normals are normalised. Subdivision surfaces refine and
//   displacing materials displace their faces at commit (SceneOptions limits).
// A triangle list with face-varying or uniform attributes is converted as a
// polygon mesh of triangles.
struct MeshDesc {
    // 3 Float32 or Float64 per point. Several samples deform the mesh
    // (docs/motion_blur.md): every sample has the same point count, and the
    // sample nearest to time 0 is the static mesh.
    Sampled<BufferView> points;
    BufferView faceVertexCounts;  // Int32 per face; empty: a triangle list
    BufferView faceVertexIndices; // Int32 or UInt32
    BufferView normals;
    Interpolation normalsInterpolation = Interpolation::Vertex;
    BufferView uvs;               // 2 Float32 or Float64
    Interpolation uvsInterpolation = Interpolation::FaceVarying;
    BufferView tangents;          // triangle lists: 4 Float32 per vertex (glTF TANGENT); empty: from the uvs
    std::vector<Primvar> primvars;
    // Per point, in scene units per second (SceneOptions::timeCodesPerSecond):
    // with the point count of the sample nearest to time 0 they move it
    // (USD's rule: velocities win over point samples; accelerations need
    // velocities). Otherwise they are ignored.
    BufferView velocities, accelerations;
    SubdivisionDesc subdivision;
    bool leftHanded = false;      // USD orientation leftHanded
    // Per-face material slots (Int32): an index into the instance's
    // materials. Empty: slot 0 everywhere.
    BufferView faceMaterialSlots;
    bool doubleSided = true;
    BufferView singleSidedFaces;  // UInt8 per face: 1 for single-sided faces (with doubleSided true)
    // Placed through Embree instances even when it has a single instance
    // (USD native and point instancing); otherwise a mesh with one instance
    // that does not refine is baked into world space.
    bool instanced = false;
    // The normals of a mesh with several samples of `points`, at their times,
    // each like `normals` (same count and interpolation); empty: `normals`
    // at every time.
    Sampled<BufferView> normalSamples;
    std::string name;             // UTF-8; names the mesh in diagnostics (empty: they give its handle)
};

// Analytic spheres in their own space.
struct SpheresDesc {
    Sampled<BufferView> centers;  // 3 Float32 per sphere; several samples move them (same count)
    BufferView radii;             // 1 Float32 per sphere
};

// UsdGeomBasisCurves in their own (prototype) space, rendered as round tubes.
// Linear curves are rounded cones. Cubic curves stay curves: a commit converts
// them to Bezier segments, which rays intersect as they are.
struct CurvesDesc {
    enum class Type { Linear, Cubic };
    enum class Basis { Bezier, Bspline, CatmullRom };
    enum class Wrap { Nonperiodic, Periodic, Pinned };
    Type type = Type::Cubic;            // USD's fallbacks
    Basis basis = Basis::Bezier;
    Wrap wrap = Wrap::Nonperiodic;
    BufferView curveVertexCounts;       // Int32 per curve
    BufferView curveIndices;            // Int32 or UInt32 into points; empty: points in order
    // 3 Float32 or Float64 per point; the sample nearest to time 0 renders
    // (motion blur follows the instances' transforms only, with a Warning
    // diagnostic when there are several samples).
    Sampled<BufferView> points;
    // Diameters (Float32). Empty: SceneOptions::defaultCurveWidth. Negative
    // and non-finite ones count as 0, with a Warning diagnostic.
    BufferView widths;
    Interpolation widthsInterpolation = Interpolation::Vertex;
    // Ribbon orientation: not supported yet (the curves render as tubes, with
    // a Warning diagnostic).
    BufferView normals;
    // Constant, uniform (per curve), varying (per segment end) or vertex.
    std::vector<Primvar> primvars;
};

struct InstanceDesc {
    PrototypeId prototype;
    Sampled<Matrix4d> transform = Constant(Matrix4d());  // local to world
    // Material slots; slot 0 is the default (and the fallback of empty slots).
    // Spheres use slot 0. No material: a grey Diffuse. Volumes read slot 0:
    // a MaterialX volumematerial (VolumeDesc).
    std::vector<MaterialId> materials;
    std::vector<Primvar> primvars;  // instance-rate (constant interpolation)
    bool visible = true;
    // A shadow catcher (docs/shadow_catcher.md): where the camera sees the
    // instance, directly or through cutouts, only the shadow on it shows,
    // over what lies behind it and in the image's alpha; every other ray
    // meets the ordinary object. Volumes ignore it. A backdrop
    // (prism/backdrop.h) leaves these instances out of the image.
    bool shadowCatcher = false;
    // Light and shadow linking: the categories (LightDesc::lightLinkCategory
    // and shadowLinkCategory) this instance belongs to. Volumes are not linked:
    // every light reaches them and they attenuate every shadow ray.
    std::vector<std::string> lightLinkCategories, shadowLinkCategories;
    // The front end's numbering, reported by the id AOVs (Hydra prim ids).
    int32_t primId = -1, instanceId = -1;
    uint64_t userData = 0;
};

// UsdLux's analytic lights. `color` is in `colorSpace` (colour temperature
// already applied): linear Rec.709, as UsdLux authors it, unless the front end
// read a colour-space tag. `focusTint` and `textureColorSpace` likewise. Empty:
// the scene's working space. A name the scene's colour management does not
// know on `colorSpace` or `focusTintColorSpace` is read as untagged (linear
// Rec.709, as the USD loaders read an unknown tag), with one warning diagnostic
// per name and input at commit; EnvironmentDesc::colorSpace follows the same rule.
// (`textureColorSpace` is different: an unknown name there is a commit error.)
struct LightDesc {
    enum class Shape { Sphere, Rect, Disk, Cylinder, Distant, Point };
    struct Shaping {  // UsdLuxShapingAPI
        bool active = false;
        float focus = 0.0f;
        Color3 focusTint{0.0f};
        std::string focusTintColorSpace = "lin_rec709";
        float coneAngle = 90.0f, coneSoftness = 0.0f;
        std::string iesFile;      // UTF-8; empty: none
        float iesAngleScale = 0.0f;
        bool iesNormalize = false;
    };
    Shape shape = Shape::Sphere;
    Sampled<Matrix4d> transform = Constant(Matrix4d());
    Color3 color{1.0f};
    std::string colorSpace = "lin_rec709";
    float intensity = 1, exposure = 0, diffuse = 1, specular = 1;
    bool normalize = false, cameraVisible = false;
    float radius = 0.5f, width = 1, height = 1, length = 1, angle = 0.53f;
    bool treatAsPoint = false;
    Shaping shaping;
    std::string texture, textureColorSpace = "lin_rec709";  // rect lights
    std::string lightLinkCategory, shadowLinkCategory;      // empty: every surface
};

// A field of a volume: an OpenVDB file's float, double or half grid (not a
// level set), or a dense grid.
struct VolumeFieldDesc {
    std::string name = "density";  // the field's name (the default volume reads "density")
    // An OpenVDB file (.vdb): the grid `gridName`, else the `gridIndex`th
    // grid of the file (-1: its first such grid).
    std::string file, gridName;
    int gridIndex = -1;
    // Without a file: dims[0] * dims[1] * dims[2] Float32 values, x fastest;
    // voxel (i, j, k) sits at the point (i, j, k) of index space, which
    // indexToObject maps into the volume's own space.
    std::array<int, 3> dims{0, 0, 0};
    BufferView values;
    Matrix4d indexToObject;
};

// A heterogeneous volume in its own (prototype) space, placed by instances.
// Its instance's material, a MaterialX volumematerial over the volume node,
// gives its absorption, scattering and anisotropy as a function of one float
// field and its emission as one of another (geompropvalue names a field);
// constant coefficients fill the box of the density's active voxels. A
// material that needs more is a Warning diagnostic. Without a material, or
// under one that cannot be used, it renders as the default volume of its
// "density" field: extinction density * `extinction` (per unit density, per
// scene unit; per metre with auto media units, as media coefficients),
// single-scattering `albedo` and Henyey-Greenstein `anisotropy`. Negative
// field values read as 0.
// Rendered by every device; builds without volume support (or a field that
// cannot be read) report an Error diagnostic at commit and skip the volume.
struct VolumeDesc {
    std::vector<VolumeFieldDesc> fields;
    Color3 extinction{1.0f};
    Color3 albedo{1.0f};
    float anisotropy = 0.0f;
};

struct EnvironmentDesc {
    enum class Kind {
        Dome,      // UsdLuxDomeLight: lat-long `texture` (white when empty) placed by `transform`
        LatLong,   // the lat-long `texture` in its own axes (no transform)
        Constant,  // a constant radiance of the colour
    };
    Kind kind = Kind::Dome;
    std::string texture, textureColorSpace = "lin_rec709";
    // The colour multiplier, in colorSpace: "lin_rec709", or empty for the
    // scene's working space. Radiance = texel * color * intensity * 2^exposure.
    Color3 color{1.0f};
    std::string colorSpace = "lin_rec709";
    float intensity = 1, exposure = 0;
    float diffuse = 1, specular = 1;  // Dome and LatLong: as diffuse and glossy lobes see it
    Sampled<Matrix4d> transform = Constant(Matrix4d());  // Dome
};

struct CameraDesc {
    Sampled<Matrix4d> cameraToWorld = Constant(Matrix4d());
    enum class Projection { Perspective, Orthographic } projection = Projection::Perspective;
    // USD camera units: tenths of the scene unit for focal length and apertures.
    float focalLength = 50, horizontalAperture = 20.955f, verticalAperture = 15.2908f,
          horizontalApertureOffset = 0, verticalApertureOffset = 0;
    float nearClip = 0.001f, farClip = 1e30f;
    float fStop = 0, focusDistance = 1;
    float exposureScale = 1;
    // The camera's shutter (USD's shutter:open/close); set, it overrides
    // RenderSettings::shutter.
    std::optional<Shutter> shutter;
};

struct SceneOptions {
    // Subdivision surfaces (prism:geometry:subdivisionLevel etc.).
    int subdivisionLevel = EnvironmentDefaults().subdivisionLevel;
    uint64_t subdivisionMaxFaces = EnvironmentDefaults().subdivisionMaxFaces;
    uint64_t subdivisionBudgetFaces = EnvironmentDefaults().subdivisionBudgetFaces;
    // Meshes their material displaces (prism:geometry:displacementLevel etc.).
    int displacementLevel = EnvironmentDefaults().displacementLevel;
    uint64_t displacementMaxFaces = EnvironmentDefaults().displacementMaxFaces;
    // Mesh conversion merges corners by position, normal, UV and primvars
    // first, then derives one tangent per merged vertex (prism:geometry:sharedTangents;
    // docs/hydra_settings.md). Off: each corner keeps its own triangle's tangent; Auto (the
    // default) merges every mesh, as On does.
    SharedTangents sharedTangents = EnvironmentDefaults().sharedTangents;
    // Build quality of the CPU device's BVHs (prism:geometry:bvhQuality,
    // PRISM_BVH_QUALITY; bvh_quality.h). It never changes the image.
    BvhQuality bvhQuality = EnvironmentDefaults().bvhQuality;
    // With defaultDome (the default, as the CLI), a scene with no lights,
    // emissive geometry or environment is lit by defaultDomeTexture as an
    // untransformed dome (usdview's default dome). An empty texture is
    // DefaultDomeTexture(): USD's default dome texture (hdx's
    // StinsonBeach.hdr) once the USD module (prism_usd) is loaded, else
    // PrismRT's own; without either the scene stays black, with a Warning
    // diagnostic.
    bool defaultDome = defaults::kDefaultDome;
    std::string defaultDomeTexture;
    double timeCodesPerSecond = 24;  // velocities and accelerations are per second
    // Metres per scene unit, used only with the renderer's auto media units
    // (MaterialOptions::mediaUnits; docs/site/media_units.md): media lengths and
    // coefficients are then read in their specifications' units (metres,
    // centimetres for OpenPBR) and converted to scene units with it. 0 (the
    // default): the scene file's, as the loaders read it: the USD stage's
    // metersPerUnit (USD's 0.01 when unauthored), glTF 1, OBJ 1; 1 for scenes
    // built through this API alone. Another value overrides the loaders. In
    // auto mode a scene with a medium and a value other than 1 gets a Warning
    // diagnostic at commit; scene mode ignores it.
    double metersPerUnit = 0.0;
    // Strict mode: a material that fails to load, or names a texture that
    // cannot be found or read, fails commit() with Error(InvalidArgument)
    // naming the materials and files, instead of rendering magenta (or
    // without the texture). Either way the problems are Error diagnostics.
    bool strict = false;
    // Material outputs (material AOVs, SessionOptions::materialAovs) declared
    // for every MaterialX material of the scene, including those the loaders
    // make (USD, glTF, OBJ): an output applies to each material whose
    // document has its source (an input its surface shader's definition has,
    // or an element at the path); the others do not declare it (0 in the AOV,
    // no diagnostic). A material's own MaterialDesc::outputs of the same name
    // win. Compiled with the materials (USD: at load; others: at commit) into
    // programs of their own; the render programs, their sharing and the
    // caches do not change. Failures as for MaterialDesc::outputs; a source
    // no material has is a Warning.
    std::vector<MaterialOutputDesc> materialOutputs;
    // The width of curves without widths, in scene units: positive and finite
    // (prism:geometry:defaultCurveWidth, PRISM_DEFAULT_CURVE_WIDTH).
    double defaultCurveWidth = EnvironmentDefaults().defaultCurveWidth;
    // How finely cubic curves are divided for tracing: memory against speed, the
    // same shape (prism:geometry:curveAcceleration, PRISM_CURVE_ACCELERATION;
    // curve_acceleration.h).
    CurveAcceleration curveAcceleration = EnvironmentDefaults().curveAcceleration;

    // The mesh conversion fields start from the environment variables every
    // front end reads (PRISM_SUBDIVISION_LEVEL, PRISM_SUBDIVISION_MAX_FACES,
    // PRISM_SUBDIVISION_BUDGET_FACES, PRISM_DISPLACEMENT_LEVEL,
    // PRISM_DISPLACEMENT_MAX_FACES, PRISM_SHARED_TANGENTS, PRISM_BVH_QUALITY, PRISM_CURVE_ACCELERATION;
    // environment_defaults.h,
    // docs/sdk.md, "Defaults"). FromEnvironment() is the default-constructed
    // options; BuiltIn() the built-in defaults alone.
    PRISM_API static SceneOptions FromEnvironment();
    PRISM_API static SceneOptions BuiltIn();
};

// The texture a default dome uses when SceneOptions::defaultDomeTexture is
// empty: USD's default dome texture (hdx's StinsonBeach.hdr, as usdview's),
// found once the USD module (prism_usd) is loaded; otherwise PrismRT's own
// (resources/default_dome/default_dome.hdr beside the core library, a
// procedural sky); empty when neither is installed.
PRISM_API std::string DefaultDomeTexture();

// The command line's --env FILE --env-exposure STOPS: the lat-long image as an
// untransformed dome at intensity 1 (LatLong; the texels, read as untagged
// UsdLux dome textures are, times 2^exposure; the multiplier in the working
// space). Throws Error(NotFound) when the file does not exist. The command
// line adds it in place of the scene's domes (usd::LoadOptions::domes and
// BackdropOptions::dome false). `path` is UTF-8.
PRISM_API EnvironmentDesc EnvironmentFromFile(std::string const& path, float exposure = 0);
// The command line's --env-color r,g,b: a constant dome of that radiance
// (linear Rec.709) times 2^exposure.
PRISM_API EnvironmentDesc ConstantEnvironment(Color3 const& color, float exposure = 0);

enum class DiagnosticLevel { Info, Warning, Error };
struct Diagnostic {
    DiagnosticLevel level = DiagnosticLevel::Warning;
    std::string category;  // "material", "geometry", "environment", "light"
    std::string message;
    // A material that failed to load and renders with the magenta error
    // material (not set for a texture that is missing or unreadable).
    bool materialLoadFailed = false;
};

// The kinds of edits (CommitResult::dirty), as the Hydra delegate classifies
// its scene's changes. A commit rebuilds only what its edits reach.
enum class DirtyKind : uint32_t {
    Placement = 1u << 0,    // instance transforms and visibility
    Prototype = 1u << 1,    // mesh and spheres data
    Material = 1u << 2,     // materials, and the materials of instances
    Light = 1u << 3,        // lights
    Environment = 1u << 4,  // environments
    Structure = 1u << 5,    // added or removed meshes, spheres and instances; instance updates
    Volume = 1u << 6,       // volumes and their instances
};
constexpr uint32_t operator|(DirtyKind a, DirtyKind b) { return uint32_t(a) | uint32_t(b); }
constexpr uint32_t operator|(uint32_t a, DirtyKind b) { return a | uint32_t(b); }
constexpr bool Has(uint32_t bits, DirtyKind kind) { return (bits & uint32_t(kind)) != 0; }

struct CommitResult {
    uint64_t revision = 0;  // the revision now committed (unchanged when there was nothing to commit)
    size_t meshes = 0, instances = 0, triangles = 0, materials = 0, lights = 0;
    // Vertices of the distinct meshes (instances share them).
    size_t vertices = 0;
    double seconds = 0;
    // What the commit did. `dirty`: the DirtyKind bits of the edits it
    // published (every kind for the first commit; 0: nothing to commit, no
    // new revision).
    uint32_t dirty = 0;
    size_t materialsCompiled = 0;
    // Mesh conversions done, and the ones taken over from earlier revisions.
    size_t meshesConverted = 0, meshesReused = 0;
    // Placements attached to the acceleration structure, and placements
    // updated in place (transform, visibility, materials, primvars) in a
    // reused revision or a copy of the committed one.
    size_t placementsAttached = 0, placementsUpdated = 0;
    // Lighting edits alone: the revision shares the previous one's
    // acceleration structure.
    bool accelerationShared = false;
    // The revision before the previous one (no longer rendered) was updated
    // in place instead of building a new one (double buffering).
    bool revisionReused = false;
    bool lightingRebuilt = false;
};

class PRISM_API Scene {
public:
    // Scenes come from Renderer::createScene.
    Scene(Scene const&) = default;
    Scene& operator=(Scene const&) = default;
    Scene(Scene&&) noexcept = default;
    Scene& operator=(Scene&&) noexcept = default;
    ~Scene();

    MeshId addMesh(MeshDesc const&);
    void updateMesh(MeshId, MeshDesc const&);
    void updateMeshPoints(MeshId, Sampled<BufferView> const&);
    SpheresId addSpheres(SpheresDesc const&);
    void updateSpheres(SpheresId, SpheresDesc const&);
    CurvesId addCurves(CurvesDesc const&);
    void updateCurves(CurvesId, CurvesDesc const&);
    InstanceId addInstance(InstanceDesc const&);
    void updateInstance(InstanceId, InstanceDesc const&);
    void setTransform(InstanceId, Sampled<Matrix4d> const&);
    void setVisible(InstanceId, bool);
    void setMaterials(InstanceId, std::vector<MaterialId> const&);
    MaterialId addMaterial(MaterialDesc const&);
    void updateMaterial(MaterialId, MaterialDesc const&);
    // Registers (or replaces) the image `name`: image nodes of the scene's
    // MaterialX materials (documents and files alike) whose `file` is exactly
    // `name` read these pixels instead of a file. An image no material names
    // is harmless; a name that is not registered is a file, as ever. The
    // materials that name it recompile at the next commit(); replacing an
    // image with the same pixels changes nothing. The pixels are copied
    // (and prepared as a texture at that commit). Throws
    // Error(InvalidArgument) for an empty name or an invalid description.
    void setImage(std::string const& name, ImageDesc const&);
    // Unregisters the image (no-op when absent): its materials recompile at
    // the next commit(), and their file name is looked up as a file again.
    void removeImage(std::string const& name);
    LightId addLight(LightDesc const&);
    void updateLight(LightId, LightDesc const&);
    // Several environments add up (several domes).
    EnvironmentId addEnvironment(EnvironmentDesc const&);
    void updateEnvironment(EnvironmentId, EnvironmentDesc const&);
    CameraId addCamera(CameraDesc const&);
    void updateCamera(CameraId, CameraDesc const&);
    CameraDesc camera(CameraId) const;
    VolumeId addVolume(VolumeDesc const&);
    void updateVolume(VolumeId, VolumeDesc const&);

    void remove(MeshId);
    void remove(SpheresId);
    void remove(CurvesId);
    void remove(InstanceId);
    void remove(MaterialId);
    void remove(LightId);
    void remove(EnvironmentId);
    void remove(CameraId);
    void remove(VolumeId);

    // Publishes the edits as a new revision: compiles new materials, converts
    // the meshes whose conversion changed (subdivision, displacement), loads
    // light and environment textures when they changed and updates or
    // builds the acceleration structure. The new revision is built beside
    // the published one (or the one before it, when nothing renders that
    // one any more, is updated in place); sessions take it at their next
    // pass. Without edits since the last commit it publishes nothing.
    // Blocking. Material failures are diagnostics (the material renders
    // magenta; a texture that cannot be found or read is an Error diagnostic
    // naming the material and the file); with SceneOptions::strict they throw
    // Error(InvalidArgument) after the materials load. Invalid references
    // throw. The callback hears each phase and
    // material on this thread; returning false stops the commit
    // (Error(Cancelled); the last committed revision stays, and the edits
    // stay pending).
    //
    // Hidden instances (setVisible(false)) keep their mesh conversions, so
    // showing them again only places them.
    CommitResult commit(ProgressCallback const& progress = {});
    // Revisions committed so far (0: none).
    uint64_t revision() const;
    // The DirtyKind bits of the edits since the last commit (0: commit()
    // would publish nothing). A cancelled commit leaves them pending.
    uint32_t pendingEdits() const;
    // Diagnostics of the last commit (of the work it did).
    std::vector<Diagnostic> diagnostics() const;
    // The declared outputs (MaterialDesc::outputs) of a material as last
    // committed, in declaration order: their types, channels, whether they
    // compiled and their constant value. Empty before the material's first
    // commit; invalid entries for a material that failed or is not MaterialX.
    std::vector<MaterialOutputInfo> materialOutputs(MaterialId) const;

    SceneOptions const& options() const;

    struct Impl;

private:
    friend class Renderer;
    friend struct detail::SceneAccess;
    explicit Scene(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> m_impl;
};

} // namespace prism
