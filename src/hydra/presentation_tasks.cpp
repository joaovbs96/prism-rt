// Presentation of the delegate's AOVs as Hgi textures: the AOV input task
// and the compositor that draws the updated tiles.
#include "native_tasks_impl.h"
#include "vulkan_to_gl.h"
#include "metal_depth.h"
#include "scene_bridge.h"
#include "render_buffer.h"
#include "core/frame_timeline.h"
#include "device/card_picture.h"
#include "selection_settings.h"
#include <pxr/imaging/hd/camera.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/selection.h>
#include <pxr/imaging/hd/selectionsSchema.h>
#include <pxr/imaging/hd/selectionSchema.h>
#include <pxr/imaging/hd/instanceIndicesSchema.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/colorizeSelectionTask.h>
#include <pxr/imaging/hdx/aovInputTask.h>
#include <pxr/imaging/hdx/pickFromRenderBufferTask.h>
#include <pxr/imaging/hdx/selectionTracker.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/imaging/hdx/effectsShader.h>
#include <pxr/imaging/hdx/hgiConversions.h>
#include <pxr/imaging/cameraUtil/conformWindow.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/blitCmds.h>
#include <pxr/imaging/hgi/blitCmdsOps.h>
#include <pxr/imaging/hgi/shaderFunction.h>
#include <pxr/imaging/hgi/shaderProgram.h>
#include <pxr/imaging/hgi/sampler.h>
#include <pxr/imaging/hgi/tokens.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <set>
#include <tuple>
#include <map>
#include <mutex>
#include <thread>

PXR_NAMESPACE_OPEN_SCOPE
namespace {

// One draw copies all updated atlas quads. Attachment Load is essential:
// pixels outside these quads belong to earlier immutable tile publications.
class PresentationCompositor final : public HdxEffectsShader {
public:
    struct Vertex { float x,y,z,w,u,v; };
    explicit PresentationCompositor(Hgi *hgi)
        : HdxEffectsShader(hgi,"Prism presentation tiles") {
        HgiShaderFunctionDesc vertex, fragment;
        vertex.debugName="Prism presentation vertex";
        vertex.shaderStage=HgiShaderStageVertex;
        HgiShaderFunctionAddStageInput(&vertex,"position","vec4","position");
        HgiShaderFunctionAddStageInput(&vertex,"uvIn","vec2");
        HgiShaderFunctionAddStageOutput(&vertex,"gl_Position","vec4","position");
        HgiShaderFunctionAddStageOutput(&vertex,"uvOut","vec2");
        vertex.shaderCode="void main() { gl_Position=position; uvOut=uvIn; }";
        fragment.debugName="Prism presentation fragment";
        fragment.shaderStage=HgiShaderStageFragment;
        HgiShaderFunctionAddStageInput(&fragment,"uvOut","vec2");
        HgiShaderFunctionAddStageOutput(&fragment,"hd_FragColor","vec4","color");
        HgiShaderFunctionAddTexture(&fragment,"source",0);
        HgiShaderFunctionAddConstantParam(&fragment,"background","vec4");
        fragment.shaderCode=R"(
            void main() {
                vec4 c=vec4(HgiGet_source(uvOut));
                if (background.a != 0.0) {
                    float a=clamp(background.a,0.0,1.0)*(1.0-clamp(c.a,0.0,1.0));
                    c.rgb += background.rgb*a;
                    c.a += a;
                }
                hd_FragColor=c;
            })";
        HgiShaderProgramDesc program;
        program.debugName="Prism presentation";
        program.shaderFunctions={hgi->CreateShaderFunction(vertex),hgi->CreateShaderFunction(fragment)};
        shader=hgi->CreateShaderProgram(program);
        if (!shader || !shader->IsValid() ||
            !program.shaderFunctions[0]->IsValid() || !program.shaderFunctions[1]->IsValid()) {
            if (shader) TF_WARN("Prism presentation program: %s",shader->GetCompileErrors().c_str());
            for (auto const &function : program.shaderFunctions)
                if (function && !function->IsValid())
                    TF_WARN("Prism presentation shader: %s",function->GetCompileErrors().c_str());
            _DestroyShaderProgram(&shader);
            return;
        }
        _SetShaderProgram(shader);
        HgiVertexAttributeDesc position,uv;
        position.format=HgiFormatFloat32Vec4; position.offset=0; position.shaderBindLocation=0;
        uv.format=HgiFormatFloat32Vec2; uv.offset=4*sizeof(float); uv.shaderBindLocation=1;
        HgiVertexBufferDesc vertices;
        vertices.bindingIndex=0; vertices.vertexStride=sizeof(Vertex);
        vertices.vertexAttributes={position,uv};
        _SetVertexBufferDescs({vertices});
        _SetPrimitiveType(HgiPrimitiveTypeTriangleList);
        HgiDepthStencilState depth;
        depth.depthTestEnabled=false; depth.depthWriteEnabled=false;
        depth.stencilTestEnabled=false;
        _SetDepthStencilState(depth);
        HgiMultiSampleState multisample;
        multisample.alphaToCoverageEnable=false;
        _SetMultiSampleState(multisample);
        HgiRasterizationState raster;
        raster.cullMode=HgiCullModeNone;
        _SetRasterizationState(raster);
        HgiSamplerDesc samplerDesc;
        samplerDesc.maxAnisotropy=1;
        sampler=hgi->CreateSampler(samplerDesc);
    }
    ~PresentationCompositor() override {
        _DestroyShaderProgram(&shader);
        if (sampler) _GetHgi()->DestroySampler(&sampler);
    }
    bool IsValid() const { return bool(shader) && bool(sampler); }
    static void Quad(std::vector<Vertex> *vertices,float x0,float y0,float x1,float y1,
                     float u0=0,float v0=0,float u1=1,float v1=1) {
        vertices->insert(vertices->end(),{
            {x0,y0,0,1,u0,v0},{x1,y0,0,1,u1,v0},{x1,y1,0,1,u1,v1},
            {x0,y0,0,1,u0,v0},{x1,y1,0,1,u1,v1},{x0,y1,0,1,u0,v1}});
    }
    void Draw(HgiTextureHandle source,HgiTextureHandle destination,
              std::vector<Vertex> const &vertices,GfVec4f background,bool preserve) {
        HgiBufferDesc desc;
        desc.debugName="Prism presentation quads"; desc.usage=HgiBufferUsageVertex;
        desc.byteSize=vertices.size()*sizeof(Vertex); desc.vertexStride=sizeof(Vertex);
        desc.initialData=vertices.data();
        vertexBuffer=_GetHgi()->CreateBuffer(desc);
        vertexCount=static_cast<uint32_t>(vertices.size());
        HgiTextureBindDesc binding;
        binding.bindingIndex=0; binding.stageUsage=HgiShaderStageFragment;
        binding.resourceType=HgiBindResourceTypeCombinedSamplerImage;
        binding.textures={source}; binding.samplers={sampler};
        _SetTextureBindings({binding});
        HgiAttachmentDesc attachment;
        attachment.loadOp=preserve ? HgiAttachmentLoadOpLoad : HgiAttachmentLoadOpDontCare;
        attachment.storeOp=HgiAttachmentStoreOpStore;
        attachment.blendEnabled=false;
        _SetColorAttachments({attachment});
        _SetShaderConstants(sizeof(background),background.data(),HgiShaderStageFragment);
        auto dim=destination->GetDescriptor().dimensions;
        _CreateAndSubmitGraphicsCmds({destination},{},{},{},GfVec4i(0,0,dim[0],dim[1]));
        // Every atlas and vertex buffer is immutable until Hgi's deferred
        // destruction releases GPU commands that reference it.
        _GetHgi()->DestroyBuffer(&vertexBuffer);
    }
private:
    void _RecordDrawCmds() override {
        _DrawNonIndexed(vertexBuffer,vertexCount,0,1,0);
    }
    HgiShaderProgramHandle shader;
    HgiSamplerHandle sampler;
    HgiBufferHandle vertexBuffer;
    uint32_t vertexCount=0;
};

// CPU exports retain the raw AOV. The optimized Float32 RGBA path has a
// pristine GPU source; Hdx color correction/selection only touch working
// textures. Other formats retain the stock conversion behavior.
class PresentationInputTask final : public HdxAovInputTask {
public:
    PresentationInputTask(HdSceneDelegate *delegate, SdfPath const &id,
                          std::shared_ptr<prism::hydra::TaskContext> context)
        : HdxAovInputTask(delegate, id),context(std::move(context)) {}
    ~PresentationInputTask() override {
        DropImporter();
        for (auto *texture : {&sourceTexture,&workingTexture,&intermediateTexture,
                              &depthTexture,&depthIntermediate})
            if (*texture) _GetHgi()->DestroyTexture(texture);
    }
    // The stock override is not exported from OpenUSD's Windows DLL. Cache
    // readiness before upload just as it does, so an exporter cannot accept
    // an older texture when the render worker finishes during Execute.
    bool IsConverged() const override { return uploadedConverged; }
    void Prepare(HdTaskContext *ctx, HdRenderIndex *index) override {
        // Before the render pass of this draw may start the next preview.
        if (importer) importer->Release();
        aovBuffer = aovPath.IsEmpty() ? nullptr : dynamic_cast<HdRenderBuffer *>(index->GetBprim(
            HdPrimTypeTokens->renderBuffer, aovPath));
        buffer = dynamic_cast<PrismRenderBuffer *>(aovBuffer);
        depthBuffer = depthPath.IsEmpty() ? nullptr : dynamic_cast<HdRenderBuffer *>(index->GetBprim(
            HdPrimTypeTokens->renderBuffer, depthPath));
        optimized=buffer && buffer->GetFormat()==HdFormatFloat32Vec4 &&
            (!depthBuffer || (dynamic_cast<PrismRenderBuffer *>(depthBuffer) &&
                              depthBuffer->GetFormat()==HdFormatFloat32));
        if (optimized && !compositor)
            compositor=std::make_unique<PresentationCompositor>(_GetHgi());
        optimized=optimized && compositor->IsValid();
        if (optimized) _GetHgi()->StartFrame();
        else HdxAovInputTask::Prepare(ctx,index);
    }
    void Execute(HdTaskContext *ctx) override {
        const bool readyBeforeUpload = !aovBuffer || (aovBuffer->IsConverged() &&
            (!depthBuffer || depthBuffer->IsConverged()));
        uploadedConverged = false;
        if (optimized && DrawCardPreview(ctx)) return;
        // Pin the same immutable publication for the stock upload and the
        // presentation copy even if a sample pass publishes during Execute.
        // Pin, not Map: this task reads the tiles itself, and the stock
        // upload's own Map builds what a host reads only when it runs.
        struct Mapping {
            PrismRenderBuffer *buffer;
            explicit Mapping(PrismRenderBuffer *buffer) : buffer(buffer) {
                if (buffer) buffer->Pin();
            }
            ~Mapping() { if (buffer) buffer->Unmap(); }
        } mapping(buffer), depthMapping(dynamic_cast<PrismRenderBuffer *>(depthBuffer));
        if (optimized) ExecuteCached(ctx);
        else {
            HdxAovInputTask::Execute(ctx);
            UploadPresentation(ctx);
        }
        auto latest = [](HdRenderBuffer *candidate) {
            auto *prism = dynamic_cast<PrismRenderBuffer *>(candidate);
            return !prism || prism->Capture().pixels == prism->CapturePublished().pixels;
        };
        // Native selection may pin an earlier frame before this task uploads.
        // Require another Execute after that mapping is released.
        uploadedConverged = readyBeforeUpload && latest(aovBuffer) && latest(depthBuffer);
        if (uploadedConverged && importer) importer->Trim();
    }
private:
    void DropImporter() {
        if (importer) context->cardPresentation->AddViewport(-1);
        importer.reset();
    }
    HgiTextureHandle CreateTexture(unsigned width,unsigned height,HgiFormat format,
                                   HgiTextureUsageBits usage,void const *pixels=nullptr,
                                   size_t bytes=0) {
        HgiTextureDesc desc;
        desc.debugName="Prism presentation";
        desc.dimensions=GfVec3i(width,height,1); desc.format=format;
        desc.usage=usage|HgiTextureUsageBitsShaderRead;
        desc.layerCount=1; desc.mipLevels=1; desc.sampleCount=HgiSampleCount1;
        desc.initialData=pixels; desc.pixelsByteSize=bytes;
        return _GetHgi()->CreateTexture(desc);
    }
    void EnsureTarget(HgiTextureHandle &texture,unsigned width,unsigned height,
                      HgiFormat format,HgiTextureUsageBits usage) {
        if (texture && (texture->GetDescriptor().dimensions!=GfVec3i(width,height,1) ||
                        texture->GetDescriptor().format!=format)) _GetHgi()->DestroyTexture(&texture);
        if (!texture) texture=CreateTexture(width,height,format,usage);
    }
    void RecordUpload(size_t bytes) {
        context->presentationUploadBytes.fetch_add(bytes,std::memory_order_relaxed);
        context->presentationUploadCalls.fetch_add(1,std::memory_order_relaxed);
    }
    // Draws a preview that lies on the card without reading it (prism:hydra:gpuPresentation); false
    // when the publication is no such preview or cannot be imported.
    bool DrawCardPreview(HdTaskContext *ctx) {
        auto &presentation=*context->cardPresentation;
        if (!presentation.Usable()) { DropImporter(); return false; }
        std::string reason;
        if (!importer) {
            importer=prism::hydra::CardImporter::Create(_GetHgi(),&reason);
            if (!importer) { presentation.Fail(std::move(reason)); return false; }
            presentation.AddViewport(1);
        }
        importer->Release();
        auto *depth=dynamic_cast<PrismRenderBuffer *>(depthBuffer);
        const unsigned width=buffer->GetWidth(),height=buffer->GetHeight();
        auto view=buffer->CaptureCard(),depthView=depth ? depth->CaptureCard() : view;
        auto holds=[&](HgiTextureHandle const &texture) {
            return texture && texture->GetDescriptor().dimensions==GfVec3i(int(width),int(height),1);
        };
        const auto limit=std::chrono::steady_clock::now()+std::chrono::milliseconds(20);
        while ((view.picture || depthView.picture) && view.frame!=depthView.frame) {
            // The render thread publishes the outputs one after the other. Until it is done, one
            // draw shows what the last one did.
            const std::pair<const void *,const void *> frames{view.frame.get(),depthView.frame.get()};
            if (frames==halfPublished) return false;
            if (holds(sourceTexture) && (!depth || holds(depthTexture))) {
                halfPublished=frames;
                ShowTextures(ctx,depth,width,height,view.background);
                return true;
            }
            if (std::chrono::steady_clock::now()>limit) return false;
            std::this_thread::yield();
            view=buffer->CaptureCard();
            depthView=depth->CaptureCard();
        }
        if (!view.picture || depthView.picture!=view.picture) return false;
        const prism::frame_timeline::LabelScope labels(view.labels);
        auto const &shared=view.picture->SharedMemory();
        if (shared.width!=width || shared.height!=height) return false;
        if (latePicture.lock()==view.picture) return false; // drawn from host memory already
        if (cardPicture.lock()!=view.picture) {
            const prism::frame_timeline::Scope span(prism::frame_timeline::Event::Upload);
            EnsureTarget(sourceTexture,width,height,HgiFormatFloat32Vec4,HgiTextureUsageBitsColorTarget);
            if (depth) EnsureTarget(depthTexture,width,height,HgiFormatFloat32,HgiTextureUsageBitsDepthTarget);
            // The textures no longer hold what was uploaded last.
            cachedPixels.reset(); cachedFrame.reset(); cachedSnapshot.reset(); depthPixels.reset();
            cachedTiles.clear(); sourceHasTiles=false;
            cardPicture.reset();
            using Result=prism::hydra::CardImporter::Result;
            const Result result=importer->Copy(view.picture,sourceTexture,
                depth ? depthTexture : HgiTextureHandle(),&reason);
            if (result==Result::Late) { latePicture=view.picture; return false; }
            if (result!=Result::Copied) {
                if (result==Result::Taken) presentation.HostRead();
                else {
                    if (result==Result::OtherDevice)
                        TF_STATUS("PrismRT: previews go through host memory: %s",reason.c_str());
                    else TF_WARN("PrismRT: previews go through host memory: %s",reason.c_str());
                    if (result==Result::Wrong) presentation.Reject(std::move(reason));
                    else presentation.Fail(std::move(reason));
                }
                return false;
            }
            cardPicture=view.picture;
            presentation.drawn.fetch_add(1,std::memory_order_relaxed);
            CheckCardPreview(depth,view,depthView);
        } else context->presentationSkippedUploads.fetch_add(1,std::memory_order_relaxed);
        ShowTextures(ctx,depth,width,height,view.background);
        prism::frame_timeline::Mark(prism::frame_timeline::Event::Served,4,view.labels);
        return true;
    }
    // Test hook: PRISM_TEST_PRESENTATION=1 compares the textures of each preview copied on the
    // card with what Map returns for it.
    void CheckCardPreview(PrismRenderBuffer *depth,PrismRenderBuffer::CardView const &view,
                          PrismRenderBuffer::CardView const &depthView) {
        static const bool enabled=std::getenv("PRISM_TEST_PRESENTATION")!=nullptr;
        if (!enabled) return;
        std::vector<float> color,depths;
        importer->ReadBack(sourceTexture,depth ? depthTexture : HgiTextureHandle(),&color,&depths);
        auto difference=[&](std::vector<float> const &texture,std::vector<uint8_t> const &mapped,bool clamped) {
            // -1: the card did not give the picture.
            if (mapped.size()!=texture.size()*sizeof(float))
                return std::pair{-1.0f,size_t(0)};
            auto const *expected=reinterpret_cast<float const *>(mapped.data());
            float largest=0; size_t above=0;
            for (size_t i=0;i<texture.size();++i) {
                // OpenGL clamps depth in either path, Metal in neither: hits before the near plane
                // lie below 0.
                const float e=clamped ? std::clamp(expected[i],0.0f,1.0f) : expected[i];
                const float t=clamped ? std::clamp(texture[i],0.0f,1.0f) : texture[i];
                const float d=std::abs(t-e)/std::max(1.0f,std::abs(e));
                if (!(d<=1e-3f)) ++above;
                if (!(d<=largest)) largest=d;
            }
            return std::pair{largest,above};
        };
        auto const c=difference(color,buffer->ReadCard(view),false);
        auto const d=depth ? difference(depths,depth->ReadCard(depthView),true) : std::pair{0.0f,size_t(0)};
        std::fprintf(stderr,"card preview %ux%u: largest difference %g (%zu above) colour, %g (%zu above) depth, "
            "memory %llu\n",buffer->GetWidth(),buffer->GetHeight(),c.first,c.second,d.first,d.second,
            static_cast<unsigned long long>(view.picture->SharedMemory().id));
    }
    // The colour as the host's later tasks take it: sourceTexture over the background.
    void DrawColor(HdTaskContext *ctx,unsigned width,unsigned height,GfVec4f const &background) {
        EnsureTarget(workingTexture,width,height,HgiFormatFloat32Vec4,HgiTextureUsageBitsColorTarget);
        EnsureTarget(intermediateTexture,width,height,HgiFormatFloat32Vec4,HgiTextureUsageBitsColorTarget);
        std::vector<PresentationCompositor::Vertex> fullQuad;
        PresentationCompositor::Quad(&fullQuad,-1,-1,1,1);
        compositor->Draw(sourceTexture,workingTexture,fullQuad,background,false);
        (*ctx)[HdAovTokens->color]=VtValue(workingTexture);
        (*ctx)[HdxAovTokens->colorIntermediate]=VtValue(intermediateTexture);
    }
    void ShareDepth(HdTaskContext *ctx,unsigned width,unsigned height) {
        EnsureTarget(depthIntermediate,width,height,HgiFormatFloat32,HgiTextureUsageBitsDepthTarget);
        (*ctx)[HdAovTokens->depth]=VtValue(depthTexture);
        (*ctx)[HdxAovTokens->depthIntermediate]=VtValue(depthIntermediate);
    }
    void ShowTextures(HdTaskContext *ctx,bool depth,unsigned width,unsigned height,GfVec4f const &background) {
        ctx->erase(HdAovTokens->color); ctx->erase(HdAovTokens->depth);
        ctx->erase(HdxAovTokens->colorIntermediate); ctx->erase(HdxAovTokens->depthIntermediate);
        DrawColor(ctx,width,height,background);
        if (depth) ShareDepth(ctx,width,height);
    }
    void ExecuteCached(HdTaskContext *ctx) {
        cardPicture.reset();
        buffer->Resolve();
        auto state=buffer->CapturePresentationState();
        auto const &raw=state.raw;
        const prism::frame_timeline::LabelScope labels(state.labels);
        ctx->erase(HdAovTokens->color); ctx->erase(HdAovTokens->depth);
        ctx->erase(HdxAovTokens->colorIntermediate); ctx->erase(HdxAovTokens->depthIntermediate);
        if (!raw.pixels || !raw.width || !raw.height) return;
        auto pixels=state.legacyPixels ? state.legacyPixels : raw.pixels;
        bool restore = !sourceTexture || cachedPixels.lock()!=pixels || cachedFrame.lock()!=raw.frame ||
            sourceTexture->GetDescriptor().dimensions!=GfVec3i(raw.width,raw.height,1);
        if (sourceHasTiles && (!state.snapshot || state.snapshot->pass!=cachedPass ||
            state.snapshot->base.pixels!=cachedPixels.lock() ||
            state.snapshot->tiles.size()!=cachedTiles.size())) restore=true;
        if (!restore && sourceHasTiles && state.snapshot) {
            // A canceled/replaced packet can remove completed tiles. Rebuild
            // from raw instead of leaving pixels from that canceled work.
            for (size_t i=0;i<state.snapshot->tiles.size();++i)
                if (cachedTiles[i].present && !state.snapshot->tiles[i]) { restore=true; break; }
        }
        bool transferred=false;
        if (restore) {
            const prism::frame_timeline::Scope span(prism::frame_timeline::Event::Upload,pixels->size());
            if (!sourceTexture || sourceTexture->GetDescriptor().dimensions !=
                    GfVec3i(raw.width,raw.height,1)) {
                if (sourceTexture) _GetHgi()->DestroyTexture(&sourceTexture);
                sourceTexture=CreateTexture(raw.width,raw.height,HgiFormatFloat32Vec4,
                    HgiTextureUsageBitsColorTarget,pixels->data(),pixels->size());
            } else {
                // Keep the GPU allocation and bindings across completed passes.
                // Hgi orders this upload after prior draws using the texture.
                HgiTextureCpuToGpuOp upload;
                upload.bufferByteSize=pixels->size();
                upload.cpuSourceBuffer=pixels->data();
                upload.gpuDestinationTexture=sourceTexture;
                auto commands=_GetHgi()->CreateBlitCmds();
                commands->CopyTextureCpuToGpu(upload);
                _GetHgi()->SubmitCmds(commands.get());
            }
            RecordUpload(pixels->size()); transferred=true;
            cachedPixels=pixels; cachedFrame=raw.frame; cachedSnapshot.reset();
            cachedTiles.clear(); sourceHasTiles=false;
        }
        if (state.snapshot && state.snapshot!=cachedSnapshot.lock()) {
            std::vector<std::shared_ptr<const PrismRenderBuffer::PresentationTile>> changed;
            for (size_t i=0;i<state.snapshot->tiles.size();++i) {
                auto const &tile=state.snapshot->tiles[i];
                if (tile && (i>=cachedTiles.size() ||
                             tile!=cachedTiles[i].tile.lock())) changed.push_back(tile);
            }
            // A faster pass can complete hundreds of tiles per publication.
            // Batch their quads into a bounded 1024x1024 atlas rather than
            // paying graphics submission overhead for every 64 tiles.
            constexpr size_t atlasTileCapacity=1024;
            for (size_t begin=0;begin<changed.size();begin+=atlasTileCapacity) {
                const size_t count=std::min(atlasTileCapacity,changed.size()-begin);
                const unsigned columns=static_cast<unsigned>(std::min(size_t(32),count));
                const unsigned atlasWidth=columns*32;
                const unsigned atlasHeight=static_cast<unsigned>((count+columns-1)/columns)*32;
                std::vector<float> atlas(size_t(atlasWidth)*atlasHeight*4,0);
                const prism::frame_timeline::Scope span(prism::frame_timeline::Event::Upload,
                    atlas.size()*sizeof(float));
                std::vector<PresentationCompositor::Vertex> vertices;
                vertices.reserve(count*6);
                for (size_t i=0;i<count;++i) {
                    auto const &tile=*changed[begin+i];
                    const unsigned ax=static_cast<unsigned>(i%columns)*32;
                    const unsigned ay=static_cast<unsigned>(i/columns)*32;
                    for (unsigned y=0;y<tile.height;++y)
                        std::memcpy(atlas.data()+(size_t(ay+y)*atlasWidth+ax)*4,
                            tile.rgba.data()+size_t(y)*tile.width*4,size_t(tile.width)*4*sizeof(float));
                    PresentationCompositor::Quad(&vertices,
                        2.0f*tile.x/raw.width-1,2.0f*tile.y/raw.height-1,
                        2.0f*(tile.x+tile.width)/raw.width-1,2.0f*(tile.y+tile.height)/raw.height-1,
                        float(ax)/atlasWidth,float(ay)/atlasHeight,
                        float(ax+tile.width)/atlasWidth,float(ay+tile.height)/atlasHeight);
                }
                const size_t bytes=atlas.size()*sizeof(float);
                auto texture=CreateTexture(atlasWidth,atlasHeight,HgiFormatFloat32Vec4,
                    HgiTextureUsageBitsShaderRead,atlas.data(),bytes);
                RecordUpload(bytes); transferred=true;
                context->presentationAtlasBytes.fetch_add(bytes,std::memory_order_relaxed);
                compositor->Draw(texture,sourceTexture,vertices,GfVec4f(0),true);
                context->presentationAtlasDraws.fetch_add(1,std::memory_order_relaxed);
                _GetHgi()->DestroyTexture(&texture);
            }
        }
        cachedSnapshot=state.snapshot;
        sourceHasTiles=bool(state.snapshot);
        if (state.snapshot) {
            cachedPass=state.snapshot->pass;
            cachedTiles.resize(state.snapshot->tiles.size());
            for (size_t i=0;i<cachedTiles.size();++i)
                cachedTiles[i]={state.snapshot->tiles[i],bool(state.snapshot->tiles[i])};
        } else cachedTiles.clear();
        if (!transferred) context->presentationSkippedUploads.fetch_add(1,std::memory_order_relaxed);
        DrawColor(ctx,raw.width,raw.height,state.hasBackground ? state.background : GfVec4f(0));
        if (auto *depth=dynamic_cast<PrismRenderBuffer *>(depthBuffer)) {
            depth->Resolve();
            auto view=depth->Capture();
            if (view.pixels && view.width && view.height) {
                if (!depthTexture || depthPixels.lock()!=view.pixels ||
                    depthTexture->GetDescriptor().dimensions!=GfVec3i(view.width,view.height,1)) {
                    const prism::frame_timeline::Scope span(prism::frame_timeline::Event::Upload,view.pixels->size());
                    if (_GetHgi()->GetAPIName()==HgiTokens->Metal)
                        EnsureTarget(depthTexture,view.width,view.height,HgiFormatFloat32,
                            HgiTextureUsageBitsDepthTarget);
                    if (!prism::hydra::UploadMetalDepth(_GetHgi(),depthTexture,view.pixels->data())) {
                        if (depthTexture) _GetHgi()->DestroyTexture(&depthTexture);
                        depthTexture=CreateTexture(view.width,view.height,HgiFormatFloat32,
                            HgiTextureUsageBitsDepthTarget,view.pixels->data(),view.pixels->size());
                    }
                    RecordUpload(view.pixels->size()); depthPixels=view.pixels;
                } else context->presentationSkippedUploads.fetch_add(1,std::memory_order_relaxed);
                ShareDepth(ctx,view.width,view.height);
            }
        }
        prism::frame_timeline::Mark(prism::frame_timeline::Event::Served,4,state.labels);
    }
    void UploadPresentation(HdTaskContext *ctx) {
        if (!buffer) return;
        auto const raw = buffer->Capture();
        auto const presentation = buffer->CapturePresentation();
        if (presentation.pixels == raw.pixels || !presentation.pixels) return;
        auto const color = ctx->find(HdAovTokens->color);
        if (color == ctx->end() || !color->second.IsHolding<HgiTextureHandle>()) return;
        auto texture = color->second.UncheckedGet<HgiTextureHandle>();
        if (!texture || texture->GetDescriptor().format != HgiFormatFloat32Vec4 ||
            texture->GetDescriptor().dimensions != GfVec3i(presentation.width, presentation.height, 1)) return;
        HgiTextureCpuToGpuOp upload;
        upload.bufferByteSize = presentation.pixels->size();
        upload.cpuSourceBuffer = presentation.pixels->data();
        upload.gpuDestinationTexture = texture;
        auto commands = _GetHgi()->CreateBlitCmds();
        commands->PushDebugGroup("Prism viewport background");
        commands->CopyTextureCpuToGpu(upload);
        commands->PopDebugGroup();
        _GetHgi()->SubmitCmds(commands.get());
    }
protected:
    void _Sync(HdSceneDelegate *delegate, HdTaskContext *ctx, HdDirtyBits *dirty) override {
        if (*dirty & HdChangeTracker::DirtyParams) {
            HdxAovInputTaskParams params;
            if (_GetTaskParams(delegate, &params)) {
                aovPath = params.aovBufferPath;
                depthPath = params.depthBufferPath;
            }
        }
        HdxAovInputTask::_Sync(delegate, ctx, dirty);
    }
private:
    SdfPath aovPath;
    SdfPath depthPath;
    HdRenderBuffer *aovBuffer = nullptr;
    HdRenderBuffer *depthBuffer = nullptr;
    PrismRenderBuffer *buffer = nullptr;
    bool uploadedConverged = false;
    bool optimized=false;
    std::shared_ptr<prism::hydra::TaskContext> context;
    std::unique_ptr<PresentationCompositor> compositor;
    std::unique_ptr<prism::hydra::CardImporter> importer;
    // The picture that sourceTexture and depthTexture hold; ExecuteCached clears it.
    std::weak_ptr<prism::device::CardPicture> cardPicture;
    std::weak_ptr<prism::device::CardPicture> latePicture; // whose copy the card had not ended in time
    // The colour's and the depth's frames when a draw last found them apart.
    std::pair<const void *,const void *> halfPublished;
    HgiTextureHandle sourceTexture,workingTexture,intermediateTexture,depthTexture,depthIntermediate;
    // Identity tracking must not pin the CPU publication after upload; doing
    // so would defeat the worker's raw-buffer storage recycling.
    std::weak_ptr<const std::vector<uint8_t>> cachedPixels,depthPixels;
    std::weak_ptr<const prism::hydra::PublishedFrame> cachedFrame;
    std::weak_ptr<const PrismRenderBuffer::PresentationSnapshot> cachedSnapshot;
    struct CachedTile {
        std::weak_ptr<const PrismRenderBuffer::PresentationTile> tile;
        bool present=false;
    };
    std::vector<CachedTile> cachedTiles;
    uint64_t cachedPass=0;
    bool sourceHasTiles=false;
};

}

HdTaskSharedPtr MakePresentationInputTask(HdSceneDelegate* delegate, SdfPath const& id,
    std::shared_ptr<prism::hydra::TaskContext> const& context) {
    return std::make_shared<PresentationInputTask>(delegate,id,context);
}
PXR_NAMESPACE_CLOSE_SCOPE
