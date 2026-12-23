#include "render_products.h"

#include "core/utf8_path.h"

#include <prism/io.h>
#include <prism/usd_render_settings.h>

#include <pxr/base/tf/stringUtils.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdRender/settings.h>
#include <pxr/usd/usdRender/spec.h>
#include <pxr/usd/usdRender/tokens.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <stdexcept>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::output {
namespace {

void Warn(std::vector<std::string> *warnings, std::string message)
{
    if (warnings) warnings->push_back(std::move(message));
}

int VarComponents(AovKind kind, TfToken const &dataType)
{
    if (ColorAov(kind)) {
        const std::string &type = dataType.GetString();
        return type == "color4f" || type == "color4h" || type == "float4" || type == "half4" ? 4 : 3;
    }
    return AovComponents(kind);
}

void Finish(RenderProductRequest &product)
{
    DataWindowPixels(product.dataWindowNDC, product.width, product.height,
                     &product.dataX, &product.dataY, &product.dataWidth, &product.dataHeight);
}

} // namespace

bool RenderProductRequest::SameView(RenderProductRequest const &other) const
{
    return camera == other.camera && width == other.width && height == other.height &&
        pixelAspectRatio == other.pixelAspectRatio &&
        aspectRatioConformPolicy == other.aspectRatioConformPolicy &&
        dataX == other.dataX && dataY == other.dataY &&
        dataWidth == other.dataWidth && dataHeight == other.dataHeight &&
        disableMotionBlur == other.disableMotionBlur;
}

AovKind RenderVarAov(std::string const &sourceName, TfToken const &sourceType)
{
    const std::string &type = sourceType.GetString();
    if (type.empty() || type == "raw") {
        // Beauty under its common names.
        if (sourceName == "color" || sourceName == "Ci" || sourceName == "C") return AovKind::Color;
        return AovKindFromName(sourceName);
    }
    if (type == "lpe") {
        // Every light path from the camera: the beauty.
        std::string text = TfStringReplace(sourceName, " ", "");
        if (text == "C.*" || text == "C.*L" || text == "C.*[LO]" || text == "C.*[<L.>O]")
            return AovKind::Color;
        return AovKind::Unknown;
    }
    if (type == "primvar" && sourceName == "st") return AovKind::St;
    return AovKind::Unknown;
}

void DataWindowPixels(GfRange2f const &ndc, int width, int height,
                      int *x, int *y, int *dataWidth, int *dataHeight)
{
    // Pixel column c is in when xmin <= (c + 0.5) / width < xmax; NDC y is up,
    // rows go down. Edges outside the image (overscan) are kept; a NaN or
    // infinite edge is the image's edge, and edges far outside are bounded so
    // that the pixel numbers fit an int.
    auto edge = [](float value, float fallback) {
        return std::isfinite(value) ? std::clamp(double(value), -100.0, 100.0) : double(fallback);
    };
    auto first = [](double edge) { return static_cast<int>(std::ceil(edge - 0.5)); };
    const int x0 = first(double(width) * edge(ndc.GetMin()[0], 0.0f));
    const int x1 = first(double(width) * edge(ndc.GetMax()[0], 1.0f));
    const int y0 = first(double(height) * (1.0 - edge(ndc.GetMax()[1], 1.0f)));
    const int y1 = first(double(height) * (1.0 - edge(ndc.GetMin()[1], 0.0f)));
    *x = x0;
    *y = y0;
    *dataWidth = std::max(0, x1 - x0);
    *dataHeight = std::max(0, y1 - y0);
}

std::string ClipDataWindowToImage(RenderProductRequest &product)
{
    const int x0 = std::max(product.dataX, 0), y0 = std::max(product.dataY, 0);
    const int x1 = std::min(product.dataX + product.dataWidth, product.width);
    const int y1 = std::min(product.dataY + product.dataHeight, product.height);
    if (x0 == product.dataX && y0 == product.dataY && x1 - x0 == product.dataWidth &&
        y1 - y0 == product.dataHeight)
        return {};
    if (x1 <= x0 || y1 <= y0)
        throw std::runtime_error("The data window of " + product.output + " is outside the image");
    product.dataX = x0;
    product.dataY = y0;
    product.dataWidth = x1 - x0;
    product.dataHeight = y1 - y0;
    return "the data window of " + product.output +
        " reaches outside the image (overscan is not supported); rendering the part inside";
}

CameraUtilConformWindowPolicy ConformPolicy(TfToken const &policy)
{
    if (policy == UsdRenderTokens->cropAperture) return CameraUtilCrop;
    if (policy == UsdRenderTokens->adjustApertureWidth) return CameraUtilMatchVertically;
    if (policy == UsdRenderTokens->adjustApertureHeight) return CameraUtilMatchHorizontally;
    if (policy == UsdRenderTokens->adjustPixelAspectRatio) return CameraUtilDontConform;
    return CameraUtilFit; // expandAperture
}

std::optional<prism::Aov> PublicAov(AovKind kind)
{
    auto const *info = FindAov(kind);
    return info ? prism::AovFromName(info->name) : std::nullopt;
}

prism::ConformPolicy PublicConformPolicy(TfToken const &policy)
{
    switch (ConformPolicy(policy)) {
    case CameraUtilCrop: return prism::ConformPolicy::CropAperture;
    case CameraUtilMatchVertically: return prism::ConformPolicy::AdjustApertureWidth;
    case CameraUtilMatchHorizontally: return prism::ConformPolicy::AdjustApertureHeight;
    case CameraUtilDontConform: return prism::ConformPolicy::AdjustPixelAspectRatio;
    default: return prism::ConformPolicy::ExpandAperture;
    }
}

std::string SettingText(VtDictionary const &settings, std::string const &name)
{
    const auto found = settings.find(name);
    if (found == settings.end()) return {};
    const VtValue &value = found->second;
    if (value.IsHolding<std::string>()) return value.UncheckedGet<std::string>();
    if (value.IsHolding<TfToken>()) return value.UncheckedGet<TfToken>().GetString();
    if (value.IsHolding<SdfAssetPath>()) {
        const auto &asset = value.UncheckedGet<SdfAssetPath>();
        return asset.GetResolvedPath().empty() ? asset.GetAssetPath() : asset.GetResolvedPath();
    }
    return {};
}

Image BuildProductImage(RenderProductRequest const &product,
                        std::vector<RenderedAov> const &aovs,
                        std::vector<std::string> *warnings)
{
    Image image;
    image.width = product.dataWidth;
    image.height = product.dataHeight;
    image.multiPart = product.multiPart;
    image.oiioAttributes = product.oiioAttributes;
    if (!product.FullDataWindow()) {
        image.x = product.dataX;
        image.y = product.dataY;
        image.fullWidth = product.width;
        image.fullHeight = product.height;
    }
    const size_t pixels = size_t(image.width) * image.height;
    bool beautyTaken = false;
    for (auto const &var : product.vars) {
        auto const found = std::find_if(aovs.begin(), aovs.end(),
            [&](RenderedAov const &aov) { return aov.kind == var.kind; });
        if (found == aovs.end() || found->pixels.size() != pixels * size_t(found->components)) {
            Warn(warnings, "Render var <" + var.path.GetString() + "> was not rendered; skipped");
            continue;
        }
        const bool beauty = var.kind == AovKind::Color && !beautyTaken;
        beautyTaken = beautyTaken || beauty;
        ImageLayer layer;
        layer.name = var.name;
        layer.color = ColorAov(var.kind);
        layer.channels = LayerChannels(var.name, var.kind, var.components, beauty);
        layer.pixels.resize(pixels * size_t(var.components));
        const int available = found->components;
        // The CLI renders RGB only; its images are opaque (as the delegate's
        // with the dome visible to the camera).
        const bool opaqueAlpha = ColorAov(var.kind) && available == 3;
        if (var.components > available && !opaqueAlpha)
            Warn(warnings, "Render var <" + var.path.GetString() + "> asks for " +
                 std::to_string(var.components) + " channels; the render has " +
                 std::to_string(available) + " (alpha is written as 1)");
        for (size_t p = 0; p < pixels; ++p)
            for (int c = 0; c < var.components; ++c)
                layer.pixels[p * var.components + c] = c < available
                    ? found->pixels[p * available + c] : 1.0f;
        image.layers.push_back(std::move(layer));
    }
    return image;
}

std::optional<RenderJob> ResolveRenderJob(UsdStageRefPtr const &stage,
                                          std::string const &settingsPath,
                                          std::string const &outputDirectory,
                                          std::vector<std::string> *warnings)
{
    std::string path = settingsPath;
    if (path.empty()) {
        stage->GetMetadata(UsdRenderTokens->renderSettingsPrimPath, &path);
        if (path.empty()) return std::nullopt;
    }
    if (!SdfPath::IsValidPathString(path))
        throw std::runtime_error("Invalid render settings path: " + path);
    UsdRenderSettings settings(stage->GetPrimAtPath(SdfPath(path)));
    if (!settings) {
        if (!settingsPath.empty())
            throw std::runtime_error("Not a RenderSettings prim: " + path);
        Warn(warnings, "renderSettingsPrimPath <" + path + "> is not a RenderSettings prim; ignored");
        return std::nullopt;
    }
    const UsdRenderSpec spec = UsdRenderComputeSpec(settings, {TfToken("prism")});
    RenderJob job;
    job.settings = settings.GetPath();
    job.includedPurposes = spec.includedPurposes;
    job.materialBindingPurposes = spec.materialBindingPurposes;
    job.namespacedSettings = spec.namespacedSettings;
    TfToken renderingColorSpace;
    if (settings.GetRenderingColorSpaceAttr().Get(&renderingColorSpace))
        job.renderingColorSpace = renderingColorSpace.GetString();

    // The settings prim's own values (UsdRenderComputeSpec only resolves
    // them into products).
    RenderProductRequest &base = job.base;
    base.path = job.settings;
    base.type = UsdRenderTokens->raster;
    SdfPathVector cameras;
    settings.GetCameraRel().GetForwardedTargets(&cameras);
    if (!cameras.empty()) base.camera = cameras.front();
    GfVec2i resolution(0);
    settings.GetResolutionAttr().Get(&resolution);
    base.width = resolution[0];
    base.height = resolution[1];
    settings.GetPixelAspectRatioAttr().Get(&base.pixelAspectRatio);
    settings.GetDisableMotionBlurAttr().Get(&base.disableMotionBlur);
    settings.GetAspectRatioConformPolicyAttr().Get(&base.aspectRatioConformPolicy);
    GfVec4f window(0, 0, 1, 1);
    settings.GetDataWindowNDCAttr().Get(&window);
    base.dataWindowNDC = GfRange2f(GfVec2f(window[0], window[1]), GfVec2f(window[2], window[3]));
    if (base.aspectRatioConformPolicy == UsdRenderTokens->adjustPixelAspectRatio && base.height > 0) {
        // As UsdRenderComputeSpec does for products.
        if (UsdGeomCamera camera{stage->GetPrimAtPath(base.camera)}) {
            float apertureWidth = 0, apertureHeight = 0;
            camera.GetHorizontalApertureAttr().Get(&apertureWidth);
            camera.GetVerticalApertureAttr().Get(&apertureHeight);
            if (apertureWidth > 0 && apertureHeight > 0 && base.width > 0)
                base.pixelAspectRatio = (apertureWidth / apertureHeight) /
                    (float(base.width) / float(base.height));
        }
    }
    Finish(base);

    for (auto const &source : spec.products) {
        RenderProductRequest product;
        product.path = source.renderProductPath;
        product.type = source.type;
        if (!source.type.IsEmpty() && source.type != UsdRenderTokens->raster) {
            Warn(warnings, "Render product <" + product.path.GetString() + "> of type '" +
                 source.type.GetString() + "' is not supported (only raster); skipped");
            continue;
        }
        std::string name = source.name.GetString();
        if (name.empty()) name = product.path.GetName() + ".exr";
        std::filesystem::path output = Utf8Path(name);
        if (output.is_relative() && !outputDirectory.empty())
            output = Utf8Path(outputDirectory) / output;
        product.output = Utf8(output);
        product.camera = source.cameraPath;
        product.width = source.resolution[0];
        product.height = source.resolution[1];
        product.pixelAspectRatio = source.pixelAspectRatio;
        product.aspectRatioConformPolicy = source.aspectRatioConformPolicy;
        product.dataWindowNDC = source.dataWindowNDC;
        if (auto found = source.namespacedSettings.find("prism:output:exrMultiPart");
            found != source.namespacedSettings.end()) {
            if (found->second.IsHolding<bool>()) product.multiPart = found->second.UncheckedGet<bool>();
            else Warn(warnings, "Render product <" + product.path.GetString() +
                      ">: prism:output:exrMultiPart is not a bool; ignored");
        }
        if (auto found = source.namespacedSettings.find("prism:output:oiioAttributes");
            found != source.namespacedSettings.end()) {
            if (found->second.IsHolding<VtArray<std::string>>()) {
                for (std::string const &text : found->second.UncheckedGet<VtArray<std::string>>()) {
                    try {
                        MergeOiioAttributes(product.oiioAttributes, {ParseOiioAttribute(text)});
                    } catch (std::exception const &error) {
                        Warn(warnings, "Render product <" + product.path.GetString() +
                             ">: prism:output:oiioAttributes: " + error.what() + "; ignored");
                    }
                }
            } else {
                Warn(warnings, "Render product <" + product.path.GetString() +
                     ">: prism:output:oiioAttributes is not a string[]; ignored");
            }
        }
        Finish(product);
        if (product.width <= 0 || product.height <= 0 || product.dataWidth <= 0 || product.dataHeight <= 0) {
            Warn(warnings, "Render product <" + product.path.GetString() +
                 "> has an empty resolution or data window; skipped");
            continue;
        }
        product.disableMotionBlur = source.disableMotionBlur;
        if (source.disableDepthOfField)
            Warn(warnings, "Render product <" + product.path.GetString() +
                 ">: disableDepthOfField is not supported; ignored");
        for (size_t index : source.renderVarIndices) {
            auto const &var = spec.renderVars[index];
            RenderVarRequest request;
            request.path = var.renderVarPath;
            request.name = var.renderVarPath.GetName();
            request.sourceName = var.sourceName;
            request.sourceType = var.sourceType;
            request.dataType = var.dataType;
            request.kind = RenderVarAov(var.sourceName, var.sourceType);
            if (request.kind == AovKind::Unknown) {
                Warn(warnings, "Render var <" + var.renderVarPath.GetString() + "> (" +
                     (var.sourceType.IsEmpty() ? std::string("raw") : var.sourceType.GetString()) +
                     " '" + var.sourceName + "') is not supported; skipped");
                continue;
            }
            request.components = VarComponents(request.kind, var.dataType);
            product.vars.push_back(std::move(request));
        }
        if (product.vars.empty()) {
            Warn(warnings, "Render product <" + product.path.GetString() +
                 "> has no supported render vars; skipped");
            continue;
        }
        job.products.push_back(std::move(product));
    }
    return job;
}

} // namespace prism::output

namespace prism::usd {

bool WriteProduct(RenderProductSpec const &product, RenderResult const &result, Renderer const &renderer,
                  WriteProductOptions const &options, std::vector<std::string> *warnings)
{
    io::WriteOptions write;
    write.multiPart = product.multiPart;
    write.oiioAttributes = product.oiioAttributes;
    for (auto const &var : product.vars) {
        if (!var.aov || !result.has(*var.aov)) {
            if (warnings) warnings->push_back("Render var <" + var.path + "> was not rendered; skipped");
            continue;
        }
        write.layers.push_back({*var.aov, var.name, unsigned(var.components)});
    }
    if (write.layers.empty()) return false;
    if (!options.materialAovs.empty() && !io::IsMultiChannelFormat(product.output)) {
        if (warnings)
            warnings->push_back("material AOVs need a format with layers (EXR); " + product.output + " gets none");
    } else {
        for (auto const &name : options.materialAovs) {
            io::Layer layer;
            layer.materialAov = name;
            write.layers.push_back(layer);
        }
    }
    io::Write(product.output, result, renderer, write, warnings);
    return true;
}

} // namespace prism::usd
