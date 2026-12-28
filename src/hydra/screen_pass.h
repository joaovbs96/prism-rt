#pragma once

// Draws a texture over another one through Hgi, with the caller's fragment shader. The pipeline is kept:
// HdxFullscreenShader and HdxEffectsShader make theirs again for each draw without a resolve texture,
// and HgiGL never frees a pipeline's vertex array object.

#include <pxr/imaging/hgi/buffer.h>
#include <pxr/imaging/hgi/graphicsPipeline.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/resourceBindings.h>
#include <pxr/imaging/hgi/sampler.h>
#include <pxr/imaging/hgi/shaderFunctionDesc.h>
#include <pxr/imaging/hgi/shaderProgram.h>
#include <pxr/imaging/hgi/texture.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace prism::hydra {

class ScreenPass final {
public:
    struct Vertex { float x, y, z, w, u, v; };
    using Quads = std::vector<Vertex>;
    static void AddQuad(Quads *quads, float x0, float y0, float x1, float y1,
                        float u0 = 0, float v0 = 0, float u1 = 1, float v1 = 1);

    // `fragment` has the texture and the constants of the shader, whose input is uvOut and whose output
    // is hd_FragColor, or gl_FragDepth into a depth texture (`kDepth`). `blending` is read for its blend
    // state only. Without constants, `constantBytes` is 0 and the draws take null.
    enum class Output { kColour, kDepth };
    ScreenPass(pxr::Hgi *hgi, std::string name, pxr::HgiShaderFunctionDesc fragment, uint32_t constantBytes,
               pxr::HgiAttachmentDesc const &blending = {}, Output output = Output::kColour);
    ~ScreenPass();
    ScreenPass(ScreenPass const &) = delete;
    ScreenPass &operator=(ScreenPass const &) = delete;
    // False when the shader does not compile, which warns once.
    bool IsValid() const { return bool(_description.shaderProgram); }

    // Over the whole of `target`; without `keep`, its former pixels are undefined where nothing is drawn.
    void Draw(pxr::HgiTextureHandle const &source, pxr::HgiTextureHandle const &target,
              void const *constants, bool keep);
    // Over parts of `target`, which keeps the rest.
    void DrawQuads(pxr::HgiTextureHandle const &source, pxr::HgiTextureHandle const &target,
                   void const *constants, Quads const &quads);

private:
    pxr::HgiBufferHandle MakeBuffer(Quads const &quads);
    pxr::HgiGraphicsPipelineHandle const &Pipeline(pxr::HgiTextureHandle const &target, bool keep);
    void DropPipelines();
    void Submit(pxr::HgiTextureHandle const &source, pxr::HgiTextureHandle const &target,
                void const *constants, bool keep, pxr::HgiBufferHandle const &vertices, size_t count);

    pxr::Hgi *_hgi;
    std::string _name;
    bool _depth;
    pxr::HgiGraphicsPipelineDesc _description; // without what the target decides
    std::array<pxr::HgiGraphicsPipelineHandle, 2> _pipelines; // by `keep`
    pxr::HgiSamplerHandle _sampler;
    pxr::HgiTextureHandle _source; // that _bindings names
    pxr::HgiResourceBindingsHandle _bindings;
    pxr::HgiBufferHandle _whole;
};

} // namespace prism::hydra
