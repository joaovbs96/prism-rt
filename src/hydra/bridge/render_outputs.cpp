// Render outputs: the camera's ray parameters, AOV kinds, the presented output space and
// the primary-hit AOVs (ids, depth, normals) resolved from a camera ray.
#include "hydra/bridge/snapshot.h"
#include "camera/camera_rays.h"
#include "usd/gf_convert.h"

#include "pxr/imaging/hd/aov.h"

#include <algorithm>
#include <cctype>

namespace prism::hydra::bridge {

prism::CameraRayParameters _CameraParameters(CameraState const &camera)
{
    prism::CameraRayParameters parameters;
    parameters.cameraToWorld = prism::usd::ToMatrix4d(camera.worldToView.GetInverse());
    parameters.inverseProjection = prism::usd::ToMatrix4d(camera.projection.GetInverse());
    parameters.nearClip = camera.nearClip;
    parameters.farClip = camera.farClip;
    // HdCamera reports focal length in world units. UsdImaging has already
    // applied GfCamera::FOCAL_LENGTH_UNIT while adapting the USD attribute.
    parameters.apertureRadius = prism::CameraApertureRadius(
        camera.focalLength, camera.fStop);
    parameters.focusDistance = camera.focusDistance;
    parameters.orthographic = camera.orthographic;
    return parameters;
}


std::string _ShaderAovSource(TfToken const &name)
{
    HdParsedAovToken const parsed(name);
    return parsed.isShader ? parsed.name.GetString() : std::string();
}

AovKind _AovKind(TfToken const &name)
{
    if (!_ShaderAovSource(name).empty()) return AovKind::Material;
    return prism::output::AovKindFromName(name.GetString());
}

bool _IntegerAov(AovKind kind) { return prism::output::IntegerAov(kind); }

// The light AOVs (albedo, diffuse, specular, emission) accumulate with the
// colour, over the same samples.
bool _LightAov(AovKind kind) { return prism::output::LightAov(kind); }

// Outputs of the path tracer: the colour, the light AOVs and the denoised
// colour (written by the denoiser, not by the passes).
bool _TracedAov(AovKind kind)
{
    return kind == AovKind::Color || _LightAov(kind) || kind == AovKind::Denoised;
}

// prism:color:outputSpace; empty or "working": the working space, as every
// front end's linear outputs (the renderingColorSpace when one is set, else
// linear Rec.709 by default). `warn`: report an unusable output space.
OutputState _ResolveOutput(RenderSettings const &settings, prism::color::ColorManagement const &color, bool warn)
{
    OutputState result;
    result.space = color.workingSpace();
    auto use = [&](std::string const &space, std::string *error) {
        prism::color::Matrix3 matrix = prism::color::kIdentity;
        std::string name;
        if (!color.OutputMatrix(space, &matrix, &name, error)) return false;
        result.space = name;
        if (name != color.workingSpace() && matrix != prism::color::kIdentity) result.transform = matrix;
        return true;
    };
    std::string requested = settings.outputSpace;
    std::transform(requested.begin(), requested.end(), requested.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (requested.empty() || requested == "working") return result;
    std::string error;
    if (use(settings.outputSpace, &error)) return result;
    if (warn)
        TF_WARN("PrismRT: prism:color:outputSpace %s; using the working space", error.c_str());
    return OutputState{{}, color.workingSpace()};
}

// Convert while the center-ray hit is local; only requested final outputs are
// retained. Preview and full resolution deliberately share these semantics.
void _ResolvePrimaryAov(AovKind kind, RayHit const &hit, CameraState const &camera,
                       Snapshot const *snapshot, float *values, int *id)
{
    const bool valid = hit.geomid != RTC_INVALID_GEOMETRY_ID;
    if (_IntegerAov(kind)) {
        *id = -1;
        if (!valid) return;
        if (kind == AovKind::PrimId) *id = _PrimIdForHit(snapshot, hit);
        else if (kind == AovKind::InstanceId) {
            auto it = snapshot->geomToInstanceId.find(hit.geomid);
            if (it != snapshot->geomToInstanceId.end()) *id = it->second;
        } else {
            auto it = snapshot->geomToCoarseFaces.find(hit.geomid);
            if (it != snapshot->geomToCoarseFaces.end() && hit.primid >= 0 &&
                static_cast<size_t>(hit.primid) < it->second.size()) *id = it->second[hit.primid];
        }
    } else {
        prism::output::ResolveGeometricAov(kind, hit, prism::usd::ToMatrix4d(camera.worldToView),
                                           prism::usd::ToMatrix4d(camera.projection), values);
    }
}

} // namespace prism::hydra::bridge
