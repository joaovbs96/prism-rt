// Captures the host's prims as immutable retained data sources (with motion samples over
// the shutter), and the transform, visibility, purpose and material binding queries.
#include "hydra/bridge/snapshot.h"
#include "motion/motion.h"
#include "usd/gf_convert.h"

#include "pxr/base/gf/dualQuatd.h"
#include "pxr/base/gf/dualQuatf.h"
#include "pxr/base/gf/dualQuath.h"
#include "pxr/base/gf/quatd.h"
#include "pxr/base/gf/quatf.h"
#include "pxr/base/gf/quath.h"
#include "pxr/base/gf/vec2f.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/usd/sdf/assetPath.h"
#include "pxr/imaging/hd/light.h"
#include "pxr/imaging/hd/lightSchema.h"
#include "pxr/imaging/hd/materialBindingsSchema.h"
#include "pxr/imaging/hd/materialSchema.h"
#include "pxr/imaging/hd/purposeSchema.h"
#include "pxr/imaging/hd/retainedDataSource.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/hd/visibilitySchema.h"
#include "pxr/imaging/hd/xformSchema.h"

#include <algorithm>
#include <cctype>

namespace prism::hydra::bridge {

bool _CapturePrimData(TfToken const &primType)
{
    std::string type = primType.GetString();
    std::transform(type.begin(), type.end(), type.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return type.find("task") == std::string::npos &&
        type.find("renderbuffer") == std::string::npos &&
        type.find("camera") == std::string::npos &&
        type.find("rendersettings") == std::string::npos &&
        type.find("selection") == std::string::npos &&
        type.find("system") == std::string::npos;
}

template<class T>
HdDataSourceBaseHandle _RetainIf(VtValue const &value)
{
    return value.IsHolding<T>()
        ? HdDataSourceBaseHandle(
            HdRetainedTypedSampledDataSource<T>::New(
                value.UncheckedGet<T>()))
        : HdDataSourceBaseHandle();
}

HdDataSourceBaseHandle _RetainSampled(
    HdSampledDataSourceHandle const &source)
{
    VtValue value = source->GetValue(0.0f);
#define PRISM_RETAIN_VALUE(type) \
    if (auto retained = _RetainIf<type>(value)) return retained
    PRISM_RETAIN_VALUE(bool);
    PRISM_RETAIN_VALUE(int);
    PRISM_RETAIN_VALUE(float);
    PRISM_RETAIN_VALUE(double);
    PRISM_RETAIN_VALUE(std::string);
    PRISM_RETAIN_VALUE(TfToken);
    PRISM_RETAIN_VALUE(SdfPath);
    PRISM_RETAIN_VALUE(SdfPathExpression);
    PRISM_RETAIN_VALUE(SdfAssetPath);
    PRISM_RETAIN_VALUE(ArResolverContext);
    PRISM_RETAIN_VALUE(GfMatrix4d);
    PRISM_RETAIN_VALUE(GfVec2f);
    PRISM_RETAIN_VALUE(GfVec3f);
    PRISM_RETAIN_VALUE(GfVec3d);
    PRISM_RETAIN_VALUE(GfVec4f);
    PRISM_RETAIN_VALUE(VtIntArray);
    PRISM_RETAIN_VALUE(VtFloatArray);
    PRISM_RETAIN_VALUE(VtDoubleArray);
    PRISM_RETAIN_VALUE(VtBoolArray);
    PRISM_RETAIN_VALUE(VtTokenArray);
    PRISM_RETAIN_VALUE(VtStringArray);
    PRISM_RETAIN_VALUE(VtVec2fArray);
    PRISM_RETAIN_VALUE(VtVec3fArray);
    PRISM_RETAIN_VALUE(VtVec3dArray);
    PRISM_RETAIN_VALUE(VtVec4fArray);
    PRISM_RETAIN_VALUE(VtMatrix4dArray);
    PRISM_RETAIN_VALUE(VtQuatfArray);
#undef PRISM_RETAIN_VALUE
    if (auto retained = _RetainIf<VtArray<SdfPath>>(value)) return retained;
    return HdRetainedSampledDataSource::New(std::move(value));
}

template<class T> T _MotionLerp(T const &a, T const &, double) { return a; }
GfMatrix4d _MotionLerp(GfMatrix4d const &a, GfMatrix4d const &b, double w)
{
    return prism::usd::ToGf(prism::motion::InterpolateTransform(prism::usd::ToMatrix4d(a), prism::usd::ToMatrix4d(b), w));
}
template<class V>
VtArray<V> _MotionLerpArray(VtArray<V> const &a, VtArray<V> const &b, double w)
{
    if (a.size() != b.size()) return a;
    VtArray<V> result(a.size());
    for (size_t i = 0; i < a.size(); ++i) result[i] = a[i] + (b[i] - a[i]) * w;
    return result;
}
VtVec3fArray _MotionLerp(VtVec3fArray const &a, VtVec3fArray const &b, double w)
{
    if (a.size() != b.size()) return a;
    VtVec3fArray result(a.size());
    for (size_t i = 0; i < a.size(); ++i) result[i] = a[i] + (b[i] - a[i]) * float(w);
    return result;
}
VtVec3dArray _MotionLerp(VtVec3dArray const &a, VtVec3dArray const &b, double w) { return _MotionLerpArray(a, b, w); }
template<class Q>
VtArray<Q> _MotionSlerp(VtArray<Q> const &a, VtArray<Q> const &b, double w)
{
    if (a.size() != b.size()) return a;
    VtArray<Q> result(a.size());
    for (size_t i = 0; i < a.size(); ++i) result[i] = Q(GfSlerp(w, GfQuatd(a[i]), GfQuatd(b[i])));
    return result;
}
VtQuatfArray _MotionLerp(VtQuatfArray const &a, VtQuatfArray const &b, double w) { return _MotionSlerp(a, b, w); }
VtQuathArray _MotionLerp(VtQuathArray const &a, VtQuathArray const &b, double w) { return _MotionSlerp(a, b, w); }
VtMatrix4dArray _MotionLerp(VtMatrix4dArray const &a, VtMatrix4dArray const &b, double w)
{
    if (a.size() != b.size()) return a;
    VtMatrix4dArray result(a.size());
    for (size_t i = 0; i < a.size(); ++i) result[i] = _MotionLerp(a[i], b[i], w);
    return result;
}

// A captured leaf's samples (times sorted): its value at a sample time
// exactly, between them interpolated (transforms and rotations by
// decomposition and spherical interpolation), held outside them.
template<class T>
class _MotionSampledDataSource final : public HdTypedSampledDataSource<T>
{
public:
    HD_DECLARE_DATASOURCE(_MotionSampledDataSource<T>);
    using Time = HdSampledDataSource::Time;
    bool GetContributingSampleTimesForInterval(Time, Time, std::vector<Time> *out) override
    {
        if (_times.size() < 2) return false;
        if (out) *out = _times;
        return true;
    }
    VtValue GetValue(Time time) override { return VtValue(GetTypedValue(time)); }
    T GetTypedValue(Time time) override
    {
        for (size_t i = 0; i < _times.size(); ++i)
            if (_times[i] == time) return _values[i];
        if (time <= _times.front()) return _values.front();
        if (time >= _times.back()) return _values.back();
        size_t upper = 1;
        while (_times[upper] < time) ++upper;
        const double w = double(time - _times[upper - 1]) / double(_times[upper] - _times[upper - 1]);
        return _MotionLerp(_values[upper - 1], _values[upper], w);
    }

private:
    _MotionSampledDataSource(std::vector<Time> times, std::vector<T> values)
        : _times(std::move(times)), _values(std::move(values)) {}
    std::vector<Time> _times;
    std::vector<T> _values;
};

template<class T>
HdDataSourceBaseHandle _RetainMotionAs(VtValue const &zero, HdSampledDataSourceHandle const &resolved,
                                       std::vector<HdSampledDataSource::Time> const &times)
{
    if (!zero.IsHolding<T>()) return nullptr;
    std::vector<T> values;
    values.reserve(times.size());
    bool varies = false;
    for (HdSampledDataSource::Time t : times) {
        if (t == 0.0f) {
            values.push_back(zero.UncheckedGet<T>());
        } else {
            VtValue value = resolved->GetValue(t);
            values.push_back(value.IsHolding<T>() ? value.UncheckedGet<T>() : zero.UncheckedGet<T>());
        }
        varies = varies || !(values.back() == values.front());
    }
    if (!varies) return nullptr;
    return _MotionSampledDataSource<T>::New(times, std::move(values));
}

HdDataSourceBaseHandle _RetainMotion(HdSampledDataSourceHandle const &raw, HdSampledDataSourceHandle const &resolved,
                                     _MotionContext const &context)
{
    _MotionCapture &capture = *context.capture;
    std::vector<HdSampledDataSource::Time> contributing, authored;
    if (!resolved->GetContributingSampleTimesForInterval(capture.open, capture.close, &contributing) ||
        contributing.size() < 2)
        return nullptr;
    if (!raw->GetContributingSampleTimesForInterval(capture.open, capture.close, &authored)) authored.clear();
    std::vector<HdSampledDataSource::Time> times{capture.open, capture.close, 0.0f};
    for (HdSampledDataSource::Time t : authored)
        if (t > capture.open && t < capture.close) times.push_back(t);
    for (HdSampledDataSource::Time t : contributing)
        if (t > capture.open && t < capture.close) times.push_back(t);
    if (context.nonlinear) {
        const prism::Shutter shutter{double(capture.open), double(capture.close)};
        for (unsigned k = 0; k < prism::motion::kMaxSteps; ++k)
            times.push_back(float(prism::motion::StepTime(shutter, k, prism::motion::kMaxSteps)));
    }
    std::sort(times.begin(), times.end());
    times.erase(std::unique(times.begin(), times.end()), times.end());
    const VtValue zero = raw->GetValue(0.0f);
    HdDataSourceBaseHandle result;
    if (!(result = _RetainMotionAs<GfMatrix4d>(zero, resolved, times)) &&
        !(result = _RetainMotionAs<VtVec3fArray>(zero, resolved, times)) &&
        !(result = _RetainMotionAs<VtVec3dArray>(zero, resolved, times)) &&
        !(result = _RetainMotionAs<VtQuathArray>(zero, resolved, times)) &&
        !(result = _RetainMotionAs<VtQuatfArray>(zero, resolved, times)) &&
        !(result = _RetainMotionAs<VtMatrix4dArray>(zero, resolved, times)))
        return nullptr;
    std::lock_guard lock(capture.mutex);
    for (HdSampledDataSource::Time t : authored)
        if (t > capture.open && t < capture.close) capture.times.insert(double(t));
    if (context.nonlinear) capture.nonlinear = true;
    return result;
}

HdDataSourceBaseHandle _MakeStaticCopy(HdDataSourceBaseHandle const &source, _MotionContext const *motion = nullptr,
                                       HdDataSourceBaseHandle const &resolved = nullptr)
{
    if (!source) return {};
    if (auto container = HdContainerDataSource::Cast(source)) {
        TfTokenVector const names = container->GetNames();
        HdContainerDataSourceHandle const resolvedContainer =
            motion ? HdContainerDataSource::Cast(resolved) : nullptr;
        std::vector<HdDataSourceBaseHandle> values;
        values.reserve(names.size());
        for (TfToken const &name : names)
            values.push_back(_MakeStaticCopy(container->Get(name), motion,
                                             resolvedContainer ? resolvedContainer->Get(name) : nullptr));
        return HdRetainedContainerDataSource::New(
            names.size(), names.data(), values.data());
    }
    if (auto vector = HdVectorDataSource::Cast(source)) {
        HdVectorDataSourceHandle const resolvedVector = motion ? HdVectorDataSource::Cast(resolved) : nullptr;
        std::vector<HdDataSourceBaseHandle> values(vector->GetNumElements());
        for (size_t i = 0; i < values.size(); ++i)
            values[i] = _MakeStaticCopy(vector->GetElement(i), motion,
                resolvedVector && i < resolvedVector->GetNumElements() ? resolvedVector->GetElement(i) : nullptr);
        return HdRetainedSmallVectorDataSource::New(
            values.size(), values.data());
    }
    if (auto sampled = HdSampledDataSource::Cast(source)) {
        if (motion) {
            HdSampledDataSourceHandle resolvedSampled = HdSampledDataSource::Cast(resolved);
            if (!resolvedSampled) resolvedSampled = sampled;
            if (auto retained = _RetainMotion(sampled, resolvedSampled, *motion)) return retained;
        }
        return _RetainSampled(sampled);
    }
    // Blocks and other immutable marker sources carry no scene-backed state.
    return source;
}

_LightTokenSet const &_LightTokens()
{
    static const _LightTokenSet tokens;
    return tokens;
}

// Top-level prim containers that the snapshot never reads: UsdImaging's own
// bookkeeping (prim info, up axis, unresolved USD bindings, prim origin, xform
// op vectors, model/geomModel, skeleton and coordinate-system bindings) and
// Storm's display data (extent and displayStyle, whose notices the delegate
// already ignores). Copying them cost about a third of the capture time on
// many-prim stages. A converter that starts reading one of these must remove
// it from this list.
// Nor does it read the shader network that UsdImaging gives lights and mesh
// lights: only material prims keep theirs. OpenUSD warns about a light without
// info:implementationSource each time a node of that network is read.
bool _SkipCapturedContainer(TfToken const &primType, TfToken const &name)
{
    if (name == HdMaterialSchemaTokens->material) return primType != HdPrimTypeTokens->material;
    static const TfToken skipped[] = {
        TfToken("__usdPrimInfo"), TfToken("__usdUpAxis"),
        TfToken("usdMaterialBindings"), TfToken("primOrigin"),
        TfToken("geomXformVectors"), TfToken("model"), TfToken("geomModel"),
        TfToken("skelBinding"), TfToken("coordSysBinding"),
        TfToken("extent"), TfToken("displayStyle")};
    return std::find(std::begin(skipped), std::end(skipped), name) != std::end(skipped);
}

// `motion` and `resolved` (the prim in the velocity-resolving view): keep
// the samples over the motion shutter (lights stay at one instant).
HdContainerDataSourceHandle _MakeStaticPrimCopy(
    TfToken const &primType, HdContainerDataSourceHandle const &source,
    _MotionContext const *motion, HdContainerDataSourceHandle const &resolved)
{
    if (!source) return {};
    auto const skip = [&primType](TfToken const &name) { return _SkipCapturedContainer(primType, name); };
    if (!HdPrimTypeIsLight(primType)) {
        TfTokenVector names = source->GetNames();
        std::erase_if(names, skip);
        std::vector<HdDataSourceBaseHandle> values;
        values.reserve(names.size());
        for (TfToken const &name : names)
            values.push_back(_MakeStaticCopy(source->Get(name), motion,
                                             motion && resolved ? resolved->Get(name) : nullptr));
        return HdRetainedContainerDataSource::New(
            names.size(), names.data(), values.data());
    }

    // The legacy light data source resolves authored shader inputs from
    // Get(name), but intentionally omits them from GetNames(). Preserve the
    // inputs consumed by _SetDomeEnvironment while we still own the live DS.
    TfTokenVector names = source->GetNames();
    std::erase_if(names, skip);
    if (std::find(names.begin(), names.end(), HdLightSchemaTokens->light) ==
        names.end())
        names.push_back(HdLightSchemaTokens->light);
    std::vector<HdDataSourceBaseHandle> values;
    values.reserve(names.size());
    for (TfToken const &name : names) {
        HdDataSourceBaseHandle child = source->Get(name);
        if (name != HdLightSchemaTokens->light) {
            // A light's transform keeps its motion samples (moving lights,
            // docs/motion_blur.md); its other values stay at one instant.
            const bool xform = name == HdXformSchemaTokens->xform;
            values.push_back(_MakeStaticCopy(child, xform ? motion : nullptr,
                                             xform && motion && resolved ? resolved->Get(name) : nullptr));
            continue;
        }
        HdContainerDataSourceHandle light = HdContainerDataSource::Cast(child);
        if (!light) {
            values.push_back(_MakeStaticCopy(child));
            continue;
        }
        TfTokenVector lightNames = light->GetNames();
        TfToken const consumed[] = {
            HdLightTokens->color, HdLightTokens->intensity,
            HdLightTokens->exposure, HdLightTokens->textureFile,
            HdLightTokens->textureFormat, HdLightTokens->normalize,
            HdLightTokens->enableColorTemperature, HdLightTokens->colorTemperature,
            HdLightTokens->radius, HdLightTokens->width, HdLightTokens->height,
            HdLightTokens->length, HdLightTokens->angle, _LightTokens().treatAsPoint,
            _LightTokens().cameraVisibility, HdLightTokens->diffuse, HdLightTokens->specular,
            HdTokens->lightLink, HdTokens->shadowLink,
            HdLightTokens->shapingFocus, HdLightTokens->shapingFocusTint,
            HdLightTokens->shapingConeAngle, HdLightTokens->shapingConeSoftness,
            HdLightTokens->shapingIesFile, HdLightTokens->shapingIesAngleScale,
            HdLightTokens->shapingIesNormalize};
        for (TfToken const &token : consumed) {
            if (light->Get(token) &&
                std::find(lightNames.begin(), lightNames.end(), token) ==
                    lightNames.end())
                lightNames.push_back(token);
        }
        std::vector<HdDataSourceBaseHandle> lightValues;
        lightValues.reserve(lightNames.size());
        for (TfToken const &lightName : lightNames)
            lightValues.push_back(_MakeStaticCopy(light->Get(lightName)));
        values.push_back(HdRetainedContainerDataSource::New(
            lightNames.size(), lightNames.data(), lightValues.data()));
    }
    return HdRetainedContainerDataSource::New(
        names.size(), names.data(), values.data());
}

// `time`: a shutter offset (motion blur); 0 is the frame time.
GfMatrix4d _LocalTransform(HdContainerDataSourceHandle const &ds, bool *reset, float time = 0.0f)
{
    HdXformSchema schema = HdXformSchema::GetFromParent(ds);
    *reset = false;
    if (!schema) return GfMatrix4d(1.0);
    if (auto r = schema.GetResetXformStack()) *reset = r->GetTypedValue(0.0f);
    if (auto m = schema.GetMatrix()) return m->GetTypedValue(time);
    return GfMatrix4d(1.0);
}

GfMatrix4d _WorldTransform(HdSceneIndexBaseRefPtr const &scene,
                           SdfPath path, float time)
{
    GfMatrix4d result(1.0);
    std::vector<GfMatrix4d> local;
    while (!path.IsEmpty() && path != SdfPath::AbsoluteRootPath()) {
        HdSceneIndexPrim prim = scene->GetPrim(path);
        bool reset = false;
        GfMatrix4d matrix = _LocalTransform(prim.dataSource, &reset, time);
        local.push_back(matrix);
        if (reset) break;
        path = path.GetParentPath();
    }
    // Gf matrices transform row vectors, so local-to-world is child * parent.
    for (GfMatrix4d const &matrix : local) result *= matrix;
    return result;
}

GfMatrix4d _RelativeTransform(HdSceneIndexBaseRefPtr const &scene,
                              SdfPath path, SdfPath const &stopParent, float time)
{
    GfMatrix4d result(1.0);
    while (!path.IsEmpty() && path != SdfPath::AbsoluteRootPath() &&
           path != stopParent) {
        HdSceneIndexPrim const prim = scene->GetPrim(path);
        bool reset = false;
        GfMatrix4d const matrix = _LocalTransform(prim.dataSource, &reset, time);
        result *= matrix;
        if (reset) break;
        path = path.GetParentPath();
    }
    return result;
}

bool _Visible(HdContainerDataSourceHandle const &ds)
{
    HdVisibilitySchema s = HdVisibilitySchema::GetFromParent(ds);
    if (auto v = s.GetVisibility()) return v->GetTypedValue(0.0f);
    return true;
}

bool _WorldVisible(HdSceneIndexBaseRefPtr const &scene, SdfPath path)
{
    while (!path.IsEmpty() && path != SdfPath::AbsoluteRootPath()) {
        if (!_Visible(scene->GetPrim(path).dataSource)) return false;
        path = path.GetParentPath();
    }
    return true;
}

bool _PurposeMatches(HdContainerDataSourceHandle const &ds,
                     TfTokenVector const &renderTags)
{
    HdPurposeSchema purpose = HdPurposeSchema::GetFromParent(ds);
    const TfToken value = purpose ? purpose.ResolvePurposeValue()
                                  : HdRenderTagTokens->geometry;
    if (renderTags.empty())
        return value == HdRenderTagTokens->geometry ||
               value == HdRenderTagTokens->render;
    return std::find(renderTags.begin(), renderTags.end(), value) != renderTags.end();
}

// The prim's material: its binding for the first of `purposes` it has (the
// render settings' materialBindingPurposes, Snapshot::bindingPurposes).
SdfPath _MaterialPath(HdContainerDataSourceHandle const &ds, TfTokenVector const &purposes)
{
    HdMaterialBindingsSchema bindings = HdMaterialBindingsSchema::GetFromParent(ds);
    if (!bindings) return {};
    for (TfToken const &purpose : purposes) {
        if (auto p = bindings.GetMaterialBinding(purpose).GetPath())
            return p->GetTypedValue(0.0f);
    }
    return {};
}

} // namespace prism::hydra::bridge
