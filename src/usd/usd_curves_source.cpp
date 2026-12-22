#include "usd_curves_source.h"

#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>

#include <memory>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::usd {
namespace {

std::optional<prism::Interpolation> InterpolationOf(TfToken const& token, prism::Interpolation fallback)
{
    using I = prism::Interpolation;
    const std::string& name = token.GetString();
    if (name.empty()) return fallback;
    if (name == "constant") return I::Constant;
    if (name == "uniform") return I::Uniform;
    if (name == "varying") return I::Varying;
    if (name == "vertex") return I::Vertex;
    return std::nullopt;  // faceVarying and others: not meaningful on curves
}

// A view of a primvar value (1-4 floats, doubles or ints per element), owning
// a copy of the VtValue (Vt arrays share their storage).
bool ViewOf(UsdPrimvarData const& data, prism::BufferView* out)
{
    auto owner = std::make_shared<VtValue>(data.value);
    const prism::mesh::PrimvarView view = View(*owner, data.interpolation);
    using Type = prism::mesh::PrimvarView::Type;
    if (view.components < 1 || view.components > 4 || !view.size || !view.data) return false;
    prism::BufferView result;
    switch (view.type) {
    case Type::Float: result.type = prism::DataType::Float32; break;
    case Type::Double: result.type = prism::DataType::Float64; break;
    case Type::Int: result.type = prism::DataType::Int32; break;
    default: return false;
    }
    result.data = view.data;
    result.count = view.size;
    result.components = uint32_t(view.components);
    result.owner = std::move(owner);
    *out = std::move(result);
    return true;
}

prism::BufferView IntsOf(VtIntArray const& values)
{
    auto owner = std::make_shared<VtIntArray>(values);
    prism::BufferView view;
    view.data = owner->cdata();
    view.count = owner->size();
    view.components = 1;
    view.type = prism::DataType::Int32;
    view.owner = std::move(owner);
    return view;
}

} // namespace

bool CurvesDescOf(UsdCurvesSource const& source, std::string const& path, prism::CurvesDesc* desc,
                  std::vector<std::string>* warnings)
{
    using D = prism::CurvesDesc;
    auto warn = [&](std::string const& message) { warnings->push_back("curves <" + path + "> " + message); };
    D result;
    const std::string& type = source.type.GetString();
    const std::string& basis = source.basis.GetString();
    const std::string& wrap = source.wrap.GetString();
    result.type = type == "linear" ? D::Type::Linear : D::Type::Cubic;
    if (result.type == D::Type::Cubic) {
        if (basis.empty() || basis == "bezier") result.basis = D::Basis::Bezier;
        else if (basis == "bspline") result.basis = D::Basis::Bspline;
        else if (basis == "catmullRom") result.basis = D::Basis::CatmullRom;
        else {
            warn("have the unsupported basis '" + basis + "' and are skipped");
            return false;
        }
    }
    result.wrap = wrap == "periodic" ? D::Wrap::Periodic : wrap == "pinned" ? D::Wrap::Pinned : D::Wrap::Nonperiodic;

    if (source.curveVertexCounts.empty()) return false;
    prism::BufferView points;
    if (!ViewOf(source.points, &points) || points.components != 3 || points.type == prism::DataType::Int32) {
        warn("have no points and are skipped");
        return false;
    }
    result.points = prism::Constant(points);
    result.curveVertexCounts = IntsOf(source.curveVertexCounts);
    if (!source.curveIndices.empty()) result.curveIndices = IntsOf(source.curveIndices);

    // Widths: Float32 diameters.
    if (!source.widths.value.IsEmpty()) {
        std::vector<float> values;
        int components = 0;
        const auto interpolation = InterpolationOf(source.widths.interpolation, prism::Interpolation::Vertex);
        if (PrimvarFloats(source.widths.value, &values, &components) && components == 1 && !values.empty() &&
            interpolation) {
            auto owner = std::make_shared<std::vector<float>>(std::move(values));
            result.widths = prism::BufferView::Of(*owner, 1, prism::DataType::Float32);
            result.widths.owner = owner;
            result.widthsInterpolation = *interpolation;
        } else {
            warn("have widths of an unsupported type or interpolation; using the default curve width");
        }
    } else {
        warn("have no widths; using the default curve width");
    }
    if (!source.normals.value.IsEmpty()) {
        // Ribbons are not supported: the curves render as tubes.
        warn("have normals (ribbons), which are not supported yet; rendered as tubes");
    }

    for (auto const& [name, data] : source.primvars) {
        const auto interpolation = InterpolationOf(data.interpolation, prism::Interpolation::Constant);
        prism::Primvar primvar;
        if (!interpolation || !ViewOf(data, &primvar.data)) continue;
        primvar.name = name.GetString();
        primvar.interpolation = *interpolation;
        result.primvars.push_back(std::move(primvar));
    }
    *desc = std::move(result);
    return true;
}

} // namespace prism::usd
