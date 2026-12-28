// Mesh sources and primvars of the standalone USD loader's gprims, and
// USDMesh's instance primvars (usd_stage_mesh.h).
#include "usd/usd_stage_mesh.h"
#include "usd/usd_curves_source.h"

#include "scene/curve_conversion.h"

// ============================================================================
// Mesh sources: UsdGeomMesh and implicit surfaces as the shared conversion
// (src/mesh/mesh_conversion.h) reads them, the way UsdImaging presents them
// to the Hydra delegate.
// ============================================================================

namespace prism::usd_detail {

inline prism::usd::UsdPrimvarData ReadPrimvar(pxr::UsdGeomPrimvar const& primvar, pxr::UsdTimeCode time)
{
    prism::usd::UsdPrimvarData result;
    if (!primvar) return result;
    pxr::VtValue value;
    if (!primvar.ComputeFlattened(&value, time)) return result;
    result.value = std::move(value);
    result.interpolation = primvar.GetInterpolation();
    result.role = primvar.GetTypeName().GetRole();
    return result;
}

// The named primvars of a gprim with the constant primvars it inherits
// (UsdImaging flattens inherited primvars into each prim); points, normals
// and namespaced primvars are not among them.
template <class Source>
inline void ReadNamedPrimvars(pxr::UsdPrim const& prim, pxr::UsdTimeCode time, Source* source)
{
    static const std::unordered_set<std::string> geometry = {
        "points", "normals", "widths", "velocities", "accelerations", "angularVelocities"};
    for (pxr::UsdGeomPrimvar const& primvar : pxr::UsdGeomPrimvarsAPI(prim).FindPrimvarsWithInheritance()) {
        const pxr::TfToken name = primvar.GetPrimvarName();
        const std::string& text = name.GetString();
        if (geometry.count(text) || text.find(':') != std::string::npos || !primvar.HasValue()) continue;
        prism::usd::UsdPrimvarData data = ReadPrimvar(primvar, time);
        if (!data.value.IsEmpty()) source->primvars.emplace_back(name, std::move(data));
    }
}

inline void ReadSurfacePrimvars(pxr::UsdPrim const& prim, pxr::UsdTimeCode time, prism::usd::UsdMeshSource* source)
{
    pxr::UsdGeomPrimvarsAPI primvars(prim);
    pxr::UsdGeomPrimvar st = primvars.GetPrimvar(pxr::TfToken("st"));
    pxr::UsdGeomPrimvar uv = primvars.GetPrimvar(pxr::TfToken("uv"));
    const bool hasSt = st && st.HasValue(), hasUv = uv && uv.HasValue();
    source->multipleUvSets = hasSt && hasUv;
    ReadNamedPrimvars(prim, time, source);
    // The uvs are one of the named primvars: they share its array, flattened once.
    if (!hasSt && !hasUv) return;
    const pxr::TfToken uvName = (hasSt ? st : uv).GetPrimvarName();
    for (auto const& [name, data] : source->primvars)
        if (name == uvName) source->uvs = data;
}

prism::usd::UsdPrimvarData ReadNormals(pxr::UsdGeomMesh const& mesh, pxr::UsdTimeCode time)
{
    pxr::UsdGeomPrimvar primvar = pxr::UsdGeomPrimvarsAPI(mesh.GetPrim()).GetPrimvar(pxr::UsdGeomTokens->normals);
    if (primvar && primvar.HasValue()) return ReadPrimvar(primvar, time);
    prism::usd::UsdPrimvarData normals;
    pxr::VtValue value;
    if (mesh.GetNormalsAttr().Get(&value, time)) {
        normals.value = std::move(value);
        normals.interpolation = mesh.GetNormalsInterpolation();
    }
    return normals;
}

// A UsdGeomMesh at a time; `skinned` replaces its points and normals (UsdSkel).
std::optional<prism::usd::UsdMeshSource> MeshSourceFromUsd(pxr::UsdGeomMesh const& mesh, pxr::UsdTimeCode time,
                                                          SkinnedMesh const* skinned)
{
    prism::usd::UsdMeshSource source;
    // A mesh with no faces has no geometry, as in Hydra; the scene would read
    // its indices as a triangle list.
    if (!mesh.GetFaceVertexCountsAttr().Get(&source.faceVertexCounts, time) ||
        !mesh.GetFaceVertexIndicesAttr().Get(&source.faceVertexIndices, time) || source.faceVertexCounts.empty())
        return std::nullopt;
    mesh.GetHoleIndicesAttr().Get(&source.holeIndices, time);
    if (skinned) {
        source.points.value = pxr::VtValue(skinned->points);
    } else {
        pxr::VtValue points;
        if (mesh.GetPointsAttr().Get(&points, time)) source.points.value = std::move(points);
    }
    source.points.interpolation = pxr::UsdGeomTokens->vertex;
    source.normals = skinned ? skinned->normals : ReadNormals(mesh, time);
    ReadSurfacePrimvars(mesh.GetPrim(), time, &source);
    mesh.GetSubdivisionSchemeAttr().Get(&source.subdivisionScheme, time);
    mesh.GetOrientationAttr().Get(&source.orientation, time);
    bool doubleSided = false;
    mesh.GetDoubleSidedAttr().Get(&doubleSided, time);
    source.doubleSided = doubleSided;
    mesh.GetCreaseIndicesAttr().Get(&source.creaseIndices, time);
    mesh.GetCreaseLengthsAttr().Get(&source.creaseLengths, time);
    mesh.GetCreaseSharpnessesAttr().Get(&source.creaseSharpnesses, time);
    mesh.GetCornerIndicesAttr().Get(&source.cornerIndices, time);
    mesh.GetCornerSharpnessesAttr().Get(&source.cornerSharpnesses, time);
    mesh.GetInterpolateBoundaryAttr().Get(&source.interpolateBoundary, time);
    mesh.GetFaceVaryingLinearInterpolationAttr().Get(&source.faceVaryingLinearInterpolation, time);
    mesh.GetTriangleSubdivisionRuleAttr().Get(&source.triangleSubdivisionRule, time);
    source.motionBlur = mesh.GetPointsAttr().GetNumTimeSamples() > 1;
    return source;
}

bool IsImplicitSurface(pxr::UsdPrim const& prim)
{
    return prim.IsA<pxr::UsdGeomCube>() || prim.IsA<pxr::UsdGeomCylinder>() || prim.IsA<pxr::UsdGeomCone>() ||
        prim.IsA<pxr::UsdGeomCapsule>() || prim.IsA<pxr::UsdGeomPlane>();
}

// Cubes, cylinders, cones, capsules and planes as the meshes Hydra makes of
// them (HdsiImplicitSurfaceSceneIndex): src/mesh/implicit_mesh.h.
std::optional<prism::usd::UsdMeshSource> ImplicitMeshSource(pxr::UsdPrim const& prim, pxr::UsdTimeCode time)
{
    namespace shapes = prism::implicit_shapes;
    auto axisOf = [&](pxr::UsdAttribute const& attribute) {
        pxr::TfToken axis = pxr::UsdGeomTokens->z;
        attribute.Get(&axis, time);
        return axis;
    };
    shapes::Mesh mesh;
    if (pxr::UsdGeomCube cube{prim}) {
        double size = 2.0;
        cube.GetSizeAttr().Get(&size, time);
        mesh = shapes::CubeMesh(float(size));
    } else if (pxr::UsdGeomCylinder cylinder{prim}) {
        double radius = 1.0, height = 2.0;
        cylinder.GetRadiusAttr().Get(&radius, time);
        cylinder.GetHeightAttr().Get(&height, time);
        mesh = shapes::CylinderMesh(float(radius), float(height), axisOf(cylinder.GetAxisAttr()));
    } else if (pxr::UsdGeomCone cone{prim}) {
        double radius = 1.0, height = 2.0;
        cone.GetRadiusAttr().Get(&radius, time);
        cone.GetHeightAttr().Get(&height, time);
        mesh = shapes::ConeMesh(float(radius), float(height), axisOf(cone.GetAxisAttr()));
    } else if (pxr::UsdGeomCapsule capsule{prim}) {
        double radius = 0.5, height = 1.0;
        capsule.GetRadiusAttr().Get(&radius, time);
        capsule.GetHeightAttr().Get(&height, time);
        mesh = shapes::CapsuleMesh(float(radius), float(height), axisOf(capsule.GetAxisAttr()));
    } else if (pxr::UsdGeomPlane plane{prim}) {
        double width = 2.0, length = 2.0;
        plane.GetWidthAttr().Get(&width, time);
        plane.GetLengthAttr().Get(&length, time);
        mesh = shapes::PlaneMesh(float(width), float(length), axisOf(plane.GetAxisAttr()));
    } else {
        return std::nullopt;
    }
    prism::usd::UsdMeshSource source;
    source.faceVertexCounts = mesh.topology.GetFaceVertexCounts();
    source.faceVertexIndices = mesh.topology.GetFaceVertexIndices();
    source.holeIndices = mesh.topology.GetHoleIndices();
    source.subdivisionScheme = pxr::PxOsdOpenSubdivTokens->none;
    source.orientation = mesh.topology.GetOrientation();
    source.points.value = pxr::VtValue(std::move(mesh.points));
    source.points.interpolation = pxr::UsdGeomTokens->vertex;
    source.normals.value = pxr::VtValue(std::move(mesh.normals));
    source.normals.interpolation = mesh.normalsInterpolation;
    ReadSurfacePrimvars(prim, time, &source);
    bool doubleSided = false;
    pxr::UsdGeomGprim(prim).GetDoubleSidedAttr().Get(&doubleSided, time);
    source.doubleSided = doubleSided;
    return source;
}

} // namespace prism::usd_detail

std::shared_ptr<const InstancePrimvars> USDMesh::instancePrimvars(std::vector<InstanceLevel> const& chain)
{
    if (chain.empty()) return nullptr;
    auto values = std::make_shared<InstancePrimvars>();
    auto set = [&](InstancePrimvars::Value value) {
        auto existing = std::find_if(values->values.begin(), values->values.end(),
                                     [&](auto const& v) { return v.name == value.name; });
        if (existing != values->values.end()) *existing = std::move(value);
        else values->values.push_back(std::move(value));
    };
    for (auto const& level : chain) {
        if (!level.instancer) continue;
        if (!level.native) {
            PointInstancerData const& data = instancerData(pxr::UsdGeomPointInstancer(level.instancer));
            for (auto const& column : data.primvars) {
                const size_t n = column.values.size() / size_t(column.components);
                if (level.sourceIndex < 0 || size_t(level.sourceIndex) >= n) continue;
                InstancePrimvars::Value value;
                value.name = column.name;
                value.components = column.components;
                std::copy_n(column.values.begin() + size_t(level.sourceIndex) * size_t(column.components),
                            column.components, value.value.begin());
                set(std::move(value));
            }
            continue;
        }
        for (pxr::UsdGeomPrimvar const& primvar :
             pxr::UsdGeomPrimvarsAPI(level.instancer).FindPrimvarsWithInheritance()) {
            const std::string name = primvar.GetPrimvarName().GetString();
            if (primvar.GetInterpolation() != pxr::UsdGeomTokens->constant ||
                name.find(':') != std::string::npos) continue;
            pxr::VtValue value;
            if (!primvar.ComputeFlattened(&value, m_options.time)) continue;
            InstancePrimvars::Value entry;
            entry.name = name;
            std::vector<float> floats;
            if (!prism::usd::PrimvarFloats(value, &floats, &entry.components) ||
                entry.components < 1 || entry.components > 4) continue;
            std::copy_n(floats.begin(), entry.components, entry.value.begin());
            set(std::move(entry));
        }
    }
    if (values->values.empty()) return nullptr;
    return values;
}

// ============================================================================
// BasisCurves: their source as UsdImaging presents it to the Hydra delegate
// (primvars:widths over widths, primvars:normals over normals).
// ============================================================================

size_t USDMesh::curvesFor(pxr::UsdPrim const& prim)
{
    if (auto found = m_curvesOfPrim.find(prim.GetPath()); found != m_curvesOfPrim.end()) return found->second;
    using prism::usd_detail::ReadPrimvar;
    const pxr::UsdGeomBasisCurves curves(prim);
    const pxr::UsdTimeCode time = m_options.time;
    prism::usd::UsdCurvesSource source;
    curves.GetCurveVertexCountsAttr().Get(&source.curveVertexCounts, time);
    curves.GetTypeAttr().Get(&source.type, time);
    curves.GetBasisAttr().Get(&source.basis, time);
    curves.GetWrapAttr().Get(&source.wrap, time);
    pxr::VtValue points;
    if (curves.GetPointsAttr().Get(&points, time)) source.points.value = std::move(points);
    source.points.interpolation = pxr::UsdGeomTokens->vertex;
    pxr::UsdGeomPrimvarsAPI primvars(prim);
    pxr::UsdGeomPrimvar widths = primvars.GetPrimvar(pxr::UsdGeomTokens->widths);
    if (widths && widths.HasValue()) {
        source.widths = ReadPrimvar(widths, time);
    } else {
        pxr::VtValue value;
        if (curves.GetWidthsAttr().Get(&value, time)) {
            source.widths.value = std::move(value);
            source.widths.interpolation = curves.GetWidthsInterpolation();
        }
    }
    pxr::UsdGeomPrimvar normals = primvars.GetPrimvar(pxr::UsdGeomTokens->normals);
    if (normals && normals.HasValue()) {
        source.normals = ReadPrimvar(normals, time);
    } else {
        pxr::VtValue value;
        if (curves.GetNormalsAttr().Get(&value, time)) {
            source.normals.value = std::move(value);
            source.normals.interpolation = curves.GetNormalsInterpolation();
        }
    }
    prism::usd_detail::ReadNamedPrimvars(prim, time, &source);
    prism::CurvesDesc desc;
    std::vector<std::string> warnings;
    bool ok = prism::usd::CurvesDescOf(source, prim.GetPath().GetString(), &desc, &warnings);
    if (ok)
        // Not placed: a scene of only such curves has nothing to render.
        if (const std::string reason = prism::curves::RefusalReason(desc); !reason.empty()) {
            warnings.push_back("curves <" + prim.GetPath().GetString() + "> are skipped: " + reason);
            ok = false;
        }
    for (std::string const& warning : warnings) std::cerr << "PrismRT: " << warning << '\n';
    size_t index = SIZE_MAX;
    if (ok) {
        index = m_curves.size();
        m_curves.push_back(std::make_shared<const prism::CurvesDesc>(std::move(desc)));
    }
    m_curvesOfPrim.emplace(prim.GetPath(), index);
    return index;
}
