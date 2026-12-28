#include "card_textures.h"

#include "card_presentation.h"
#include "core/frame_timeline.h"
#include "device/card_picture.h"
#include "metal_depth.h"
#include "screen_pass.h"

#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/imaging/hgi/shaderFunctionDesc.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::hydra {

std::unique_ptr<ScreenPass> MakeCompositor(Hgi *hgi)
{
    HgiShaderFunctionDesc fragment;
    HgiShaderFunctionAddTexture(&fragment, "source", 0);
    HgiShaderFunctionAddConstantParam(&fragment, "background", "vec4");
    fragment.shaderCode = R"(
        void main() {
            vec4 c=vec4(HgiGet_source(uvOut));
            if (background.a != 0.0) {
                float a=clamp(background.a,0.0,1.0)*(1.0-clamp(c.a,0.0,1.0));
                c.rgb += background.rgb*a;
                c.a += a;
            }
            hd_FragColor=c;
        })";
    return std::make_unique<ScreenPass>(hgi, "Prism presentation", std::move(fragment), uint32_t(sizeof(GfVec4f)));
}

DepthCopier::DepthCopier(Hgi *hgi) : _hgi(hgi)
{
    if (FillsMetalDepth(hgi)) return;
    HgiShaderFunctionDesc fragment;
    HgiShaderFunctionAddTexture(&fragment, "source", 0);
    HgiShaderFunctionAddConstantParam(&fragment, "scale", "vec4");
    fragment.shaderCode = "void main() { gl_FragDepth=HgiGet_source(uvOut).r*scale.x; }";
    _pass = std::make_unique<ScreenPass>(hgi, "Prism depth", std::move(fragment), uint32_t(sizeof(GfVec4f)),
                                         HgiAttachmentDesc(), ScreenPass::Output::kDepth);
}

DepthCopier::~DepthCopier() = default;

bool DepthCopier::IsValid() const { return !_pass || _pass->IsValid(); }

bool DepthCopier::Copy(HgiTextureHandle const &from, HgiTextureHandle const &to)
{
    if (!_pass) return CopyMetalDepth(_hgi, from, to);
    const GfVec4f one(1.0f);
    _pass->Draw(from, to, one.data(), false);
    return true;
}

HgiTextureHandle MakeViewportTexture(Hgi *hgi, unsigned width, unsigned height, HgiFormat format,
                                     HgiTextureUsageBits usage, void const *pixels, size_t bytes)
{
    HgiTextureDesc description;
    description.debugName = "Prism presentation";
    description.dimensions = GfVec3i(int(width), int(height), 1);
    description.format = format;
    description.usage = usage | HgiTextureUsageBitsShaderRead;
    description.layerCount = 1;
    description.mipLevels = 1;
    description.sampleCount = HgiSampleCount1;
    description.initialData = pixels;
    description.pixelsByteSize = bytes;
    return hgi->CreateTexture(description);
}

void EnsureViewportTexture(Hgi *hgi, HgiTextureHandle &texture, unsigned width, unsigned height, HgiFormat format,
                           HgiTextureUsageBits usage)
{
    if (texture && (texture->GetDescriptor().dimensions != GfVec3i(int(width), int(height), 1) ||
                    texture->GetDescriptor().format != format))
        hgi->DestroyTexture(&texture);
    if (!texture) texture = MakeViewportTexture(hgi, width, height, format, usage);
}

void CardTextures::Count(bool counted)
{
    if (counted != std::exchange(_counted, counted)) _presentation->AddViewport(counted ? 1 : -1);
}

void CardTextures::Drop()
{
    if (_presentation) Count(false);
    _importer.reset();
    _picture.reset();
}

bool CardTextures::Prepare(Hgi *hgi, std::shared_ptr<CardPresentation> const &presentation)
{
    if (!_importer) {
        _hgi = hgi;
        _presentation = presentation;
        std::string reason;
        _importer = CardImporter::Create(hgi, &reason);
        if (!_importer) {
            presentation->Fail(std::move(reason));
            return false;
        }
    }
    Count(true);
    _importer->Release();
    return true;
}

bool CardTextures::PrepareStock(Hgi *hgi, std::shared_ptr<CardPresentation> const &presentation, std::string *reason,
                                bool *notNow)
{
    *notNow = false;
    if (!_importer) {
        _hgi = hgi;
        _presentation = presentation;
        _importer = CardImporter::Create(hgi, reason, notNow);
        if (!_importer) {
            if (!*notNow) presentation->Fail(*reason);
            return false;
        }
    }
    if (!_importer->InContext()) {
        Count(false);
        *notNow = true;
        *reason = "the viewport draws in another graphics context than before";
        return false;
    }
    Count(true);
    _importer->Release();
    return true;
}

CardTextures::Shown CardTextures::Show(std::shared_ptr<prism::device::CardPicture> const &picture,
                                       HgiTextureHandle &colour, HgiTextureHandle *depth,
                                       std::function<void()> const &beforeCopy)
{
    if (_late.lock() == picture) return Shown::No; // drawn from host memory already
    if (_picture.lock() == picture) return Shown::Same;
    auto const &shared = picture->SharedMemory();
    const prism::frame_timeline::Scope span(prism::frame_timeline::Event::Upload);
    EnsureViewportTexture(_hgi, colour, shared.width, shared.height, HgiFormatFloat32Vec4,
                          HgiTextureUsageBitsColorTarget);
    if (depth)
        EnsureViewportTexture(_hgi, *depth, shared.width, shared.height, HgiFormatFloat32,
                              HgiTextureUsageBitsDepthTarget);
    if (beforeCopy) beforeCopy();
    _picture.reset();
    using Result = CardImporter::Result;
    std::string reason;
    const Result result = _importer->Copy(picture, colour, depth ? *depth : HgiTextureHandle(), &reason);
    switch (result) {
    case Result::Copied:
        _picture = picture;
        _presentation->drawn.fetch_add(1, std::memory_order_relaxed);
        return Shown::New;
    case Result::Late:
        _late = picture;
        return Shown::No;
    case Result::Taken:
        _presentation->HostRead();
        return Shown::No;
    case Result::OtherDevice:
        TF_STATUS("PrismRT: previews go through host memory: %s", reason.c_str());
        break;
    case Result::Failed:
    case Result::Wrong:
        TF_WARN("PrismRT: previews go through host memory: %s", reason.c_str());
        break;
    }
    if (result == Result::Wrong) _presentation->Reject(std::move(reason));
    else _presentation->Fail(std::move(reason));
    return Shown::No;
}

bool ComparesTextures()
{
    static const bool compares = std::getenv("PRISM_TEST_PRESENTATION") != nullptr;
    return compares;
}

TextureDifference CompareTexture(std::vector<float> const &texture, std::vector<uint8_t> const &mapped, bool depth)
{
    // The card did not give the picture.
    if (mapped.size() != texture.size() * sizeof(float)) return {-1.0f, 0};
    auto const *expected = reinterpret_cast<float const *>(mapped.data());
    TextureDifference result;
    for (size_t i = 0; i < texture.size(); ++i) {
        // OpenGL clamps depth in either path, Metal in neither: hits before the near plane lie below 0.
        const float e = depth ? std::clamp(expected[i], 0.0f, 1.0f) : expected[i];
        const float t = depth ? std::clamp(texture[i], 0.0f, 1.0f) : texture[i];
        const float d = std::abs(t - e) / std::max(1.0f, std::abs(e));
        if (!(d <= 1e-3f)) ++result.above;
        if (!(d <= result.largest)) result.largest = d;
    }
    return result;
}

} // namespace prism::hydra
