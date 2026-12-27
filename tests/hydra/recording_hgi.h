#pragma once

// An Hgi without a graphics card, for tests of what Hydra tasks give a viewport: it draws nothing, takes
// every shader and keeps the pixels that are uploaded and the constants of the draws.

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hgi/blitCmds.h>
#include <pxr/imaging/hgi/blitCmdsOps.h>
#include <pxr/imaging/hgi/buffer.h>
#include <pxr/imaging/hgi/capabilities.h>
#include <pxr/imaging/hgi/computeCmds.h>
#include <pxr/imaging/hgi/computePipeline.h>
#include <pxr/imaging/hgi/graphicsCmds.h>
#include <pxr/imaging/hgi/graphicsPipeline.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/resourceBindings.h>
#include <pxr/imaging/hgi/sampler.h>
#include <pxr/imaging/hgi/shaderFunction.h>
#include <pxr/imaging/hgi/shaderProgram.h>
#include <pxr/imaging/hgi/texture.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

class RecordingHgi final : public Hgi {
public:
    // The pixels that each texture got last, by its debug name.
    std::map<std::string, std::vector<uint8_t>> uploads;
    // The constants of the last draw with each pipeline, by its debug name.
    std::map<std::string, std::vector<uint8_t>> draws;

    bool IsBackendSupported() const override { return true; }
    TfToken const &GetAPIName() const override { return _name; }
    HgiCapabilities const *GetCapabilities() const override { return &_capabilities; }
    HgiIndirectCommandEncoder *GetIndirectCommandEncoder() const override { return nullptr; }
    void StartFrame() override {}
    void EndFrame() override {}
    void GarbageCollect() override {}
    HgiGraphicsCmdsUniquePtr CreateGraphicsCmds(HgiGraphicsCmdsDesc const &) override
    { return std::make_unique<Drawing>(this); }
    HgiBlitCmdsUniquePtr CreateBlitCmds() override { return std::make_unique<Copying>(this); }
    HgiComputeCmdsUniquePtr CreateComputeCmds(HgiComputeCmdsDesc const &) override { return nullptr; }
    HgiSamplerHandle CreateSampler(HgiSamplerDesc const &desc) override { return {new Sampler(desc), GetUniqueId()}; }
    HgiShaderFunctionHandle CreateShaderFunction(HgiShaderFunctionDesc const &desc) override
    { return {new ShaderFunction(desc), GetUniqueId()}; }
    HgiShaderProgramHandle CreateShaderProgram(HgiShaderProgramDesc const &desc) override
    { return {new ShaderProgram(desc), GetUniqueId()}; }
    HgiGraphicsPipelineHandle CreateGraphicsPipeline(HgiGraphicsPipelineDesc const &desc) override
    { return {new GraphicsPipeline(desc), GetUniqueId()}; }
    HgiComputePipelineHandle CreateComputePipeline(HgiComputePipelineDesc const &) override { return {}; }
    void DestroyTexture(HgiTextureHandle *handle) override { Destroy(handle); }
    void DestroyTextureView(HgiTextureViewHandle *handle) override { Destroy(handle); }
    void DestroyBuffer(HgiBufferHandle *handle) override { Destroy(handle); }
    void DestroySampler(HgiSamplerHandle *handle) override { Destroy(handle); }
    void DestroyShaderFunction(HgiShaderFunctionHandle *handle) override { Destroy(handle); }
    void DestroyShaderProgram(HgiShaderProgramHandle *handle) override { Destroy(handle); }
    void DestroyResourceBindings(HgiResourceBindingsHandle *handle) override { Destroy(handle); }
    void DestroyGraphicsPipeline(HgiGraphicsPipelineHandle *handle) override { Destroy(handle); }
    void DestroyComputePipeline(HgiComputePipelineHandle *handle) override { Destroy(handle); }

protected:
    HgiTextureHandle _CreateTexture(HgiTextureDesc const &desc) override
    {
        if (desc.initialData) Keep(desc.debugName, desc.initialData, desc.pixelsByteSize);
        return {new Texture(desc), GetUniqueId()};
    }
    HgiTextureViewHandle _CreateTextureView(HgiTextureViewDesc const &) override { return {}; }
    HgiBufferHandle _CreateBuffer(HgiBufferDesc const &desc) override { return {new Buffer(desc), GetUniqueId()}; }
    HgiResourceBindingsHandle _CreateResourceBindings(HgiResourceBindingsDesc const &desc) override
    { return {new ResourceBindings(desc), GetUniqueId()}; }

private:
    struct Capabilities final : HgiCapabilities {
        int GetAPIVersion() const override { return 0; }
        int GetShaderVersion() const override { return 0; }
    };
    struct Texture final : HgiTexture {
        explicit Texture(HgiTextureDesc const &desc) : HgiTexture(desc) {}
        size_t GetByteSizeOfResource() const override { return 0; }
        uint64_t GetRawResource() const override { return 0; }
        HgiTextureUsage SubmitLayoutChange(HgiTextureUsage usage) override { return usage; }
    };
    struct Buffer final : HgiBuffer {
        explicit Buffer(HgiBufferDesc const &desc) : HgiBuffer(desc), _bytes(desc.byteSize) {}
        size_t GetByteSizeOfResource() const override { return _bytes.size(); }
        uint64_t GetRawResource() const override { return 0; }
        void *GetCPUStagingAddress() override { return _bytes.data(); }
        std::vector<uint8_t> _bytes;
    };
    struct Sampler final : HgiSampler {
        explicit Sampler(HgiSamplerDesc const &desc) : HgiSampler(desc) {}
        uint64_t GetRawResource() const override { return 0; }
    };
    struct ShaderFunction final : HgiShaderFunction {
        explicit ShaderFunction(HgiShaderFunctionDesc const &desc) : HgiShaderFunction(desc) {}
        bool IsValid() const override { return true; }
        std::string const &GetCompileErrors() override { return _errors; }
        size_t GetByteSizeOfResource() const override { return 0; }
        uint64_t GetRawResource() const override { return 0; }
        std::string _errors;
    };
    struct ShaderProgram final : HgiShaderProgram {
        explicit ShaderProgram(HgiShaderProgramDesc const &desc) : HgiShaderProgram(desc) {}
        bool IsValid() const override { return true; }
        std::string const &GetCompileErrors() override { return _errors; }
        HgiShaderFunctionHandleVector const &GetShaderFunctions() const override { return _descriptor.shaderFunctions; }
        size_t GetByteSizeOfResource() const override { return 0; }
        uint64_t GetRawResource() const override { return 0; }
        std::string _errors;
    };
    struct ResourceBindings final : HgiResourceBindings {
        explicit ResourceBindings(HgiResourceBindingsDesc const &desc) : HgiResourceBindings(desc) {}
    };
    struct GraphicsPipeline final : HgiGraphicsPipeline {
        explicit GraphicsPipeline(HgiGraphicsPipelineDesc const &desc) : HgiGraphicsPipeline(desc) {}
    };
    struct Drawing final : HgiGraphicsCmds {
        explicit Drawing(RecordingHgi *hgi) : _hgi(hgi) {}
        void PushDebugGroup(char const *, GfVec4f const &) override {}
        void PopDebugGroup() override {}
        void InsertDebugMarker(char const *, GfVec4f const &) override {}
        void SetViewport(GfVec4i const &) override {}
        void SetScissor(GfVec4i const &) override {}
        void BindPipeline(HgiGraphicsPipelineHandle pipeline) override
        { _pipeline = pipeline->GetDescriptor().debugName; }
        void BindResources(HgiResourceBindingsHandle) override {}
        void SetConstantValues(HgiGraphicsPipelineHandle, HgiShaderStage, uint32_t, uint32_t bytes,
                               void const *values) override
        { _constants.assign(static_cast<uint8_t const *>(values), static_cast<uint8_t const *>(values) + bytes); }
        void BindVertexBuffers(HgiVertexBufferBindingVector const &) override {}
        void Draw(uint32_t, uint32_t, uint32_t, uint32_t) override { _hgi->draws[_pipeline] = _constants; }
        void DrawIndirect(HgiBufferHandle const &, uint32_t, uint32_t, uint32_t) override {}
        void DrawIndexed(HgiBufferHandle const &, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
        void DrawIndexedIndirect(HgiBufferHandle const &, HgiBufferHandle const &, uint32_t, uint32_t, uint32_t,
                                 std::vector<uint32_t> const &, uint32_t) override {}
        void InsertMemoryBarrier(HgiMemoryBarrier) override {}
        RecordingHgi *_hgi;
        std::string _pipeline;
        std::vector<uint8_t> _constants;
    };
    struct Copying final : HgiBlitCmds {
        explicit Copying(RecordingHgi *hgi) : _hgi(hgi) {}
        void PushDebugGroup(char const *, GfVec4f const &) override {}
        void PopDebugGroup() override {}
        void InsertDebugMarker(char const *, GfVec4f const &) override {}
        void CopyTextureGpuToCpu(HgiTextureGpuToCpuOp const &) override {}
        void CopyTextureCpuToGpu(HgiTextureCpuToGpuOp const &op) override
        { _hgi->Keep(op.gpuDestinationTexture->GetDescriptor().debugName, op.cpuSourceBuffer, op.bufferByteSize); }
        void CopyBufferGpuToGpu(HgiBufferGpuToGpuOp const &) override {}
        void CopyBufferCpuToGpu(HgiBufferCpuToGpuOp const &) override {}
        void CopyBufferGpuToCpu(HgiBufferGpuToCpuOp const &) override {}
        void CopyTextureToBuffer(HgiTextureToBufferOp const &) override {}
        void CopyBufferToTexture(HgiBufferToTextureOp const &) override {}
        void GenerateMipMaps(HgiTextureHandle const &) override {}
        void FillBuffer(HgiBufferHandle const &, uint8_t) override {}
        void InsertMemoryBarrier(HgiMemoryBarrier) override {}
        RecordingHgi *_hgi;
    };

    void Keep(std::string const &name, void const *pixels, size_t bytes)
    {
        auto const *first = static_cast<uint8_t const *>(pixels);
        uploads[name].assign(first, first + bytes);
    }
    template <class Handle> static void Destroy(Handle *handle)
    {
        delete handle->Get();
        *handle = Handle();
    }

    const TfToken _name{"recording"};
    const Capabilities _capabilities;
};

PXR_NAMESPACE_CLOSE_SCOPE
