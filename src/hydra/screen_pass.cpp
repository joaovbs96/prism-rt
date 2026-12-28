#include "screen_pass.h"

#include <pxr/base/tf/diagnostic.h>
#include <pxr/imaging/hgi/graphicsCmds.h>
#include <pxr/imaging/hgi/graphicsCmdsDesc.h>
#include <pxr/imaging/hgi/shaderFunction.h>

#include <cstddef>
#include <utility>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::hydra {

void ScreenPass::AddQuad(Quads *quads, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1)
{
    quads->insert(quads->end(), {{x0, y0, 0, 1, u0, v0}, {x1, y0, 0, 1, u1, v0}, {x1, y1, 0, 1, u1, v1},
                                 {x0, y0, 0, 1, u0, v0}, {x1, y1, 0, 1, u1, v1}, {x0, y1, 0, 1, u0, v1}});
}

ScreenPass::ScreenPass(Hgi *hgi, std::string name, HgiShaderFunctionDesc fragment, uint32_t constantBytes,
                       HgiAttachmentDesc const &blending, Output output)
    : _hgi(hgi), _name(std::move(name)), _depth(output == Output::kDepth)
{
    HgiShaderFunctionDesc vertex;
    vertex.debugName = _name + " vertex";
    vertex.shaderStage = HgiShaderStageVertex;
    HgiShaderFunctionAddStageInput(&vertex, "position", "vec4", "position");
    HgiShaderFunctionAddStageInput(&vertex, "uvIn", "vec2");
    HgiShaderFunctionAddStageOutput(&vertex, "gl_Position", "vec4", "position");
    HgiShaderFunctionAddStageOutput(&vertex, "uvOut", "vec2");
    vertex.shaderCode = "void main() { gl_Position=position; uvOut=uvIn; }";
    fragment.debugName = _name + " fragment";
    fragment.shaderStage = HgiShaderStageFragment;
    HgiShaderFunctionAddStageInput(&fragment, "uvOut", "vec2");
    if (_depth) HgiShaderFunctionAddStageOutput(&fragment, "gl_FragDepth", "float", "depth(any)");
    else HgiShaderFunctionAddStageOutput(&fragment, "hd_FragColor", "vec4", "color");
    HgiShaderProgramDesc program;
    program.debugName = _name;
    program.shaderFunctions = {_hgi->CreateShaderFunction(vertex), _hgi->CreateShaderFunction(fragment)};
    _description.shaderProgram = _hgi->CreateShaderProgram(program);
    bool valid = _description.shaderProgram && _description.shaderProgram->IsValid();
    for (HgiShaderFunctionHandle const &function : program.shaderFunctions) {
        if (function && function->IsValid()) continue;
        valid = false;
        TF_WARN("%s shader: %s", _name.c_str(), function ? function->GetCompileErrors().c_str() : "not made");
    }
    if (!valid) {
        if (_description.shaderProgram)
            TF_WARN("%s program: %s", _name.c_str(), _description.shaderProgram->GetCompileErrors().c_str());
        for (HgiShaderFunctionHandle &function : program.shaderFunctions)
            if (function) _hgi->DestroyShaderFunction(&function);
        if (_description.shaderProgram) _hgi->DestroyShaderProgram(&_description.shaderProgram);
        return;
    }

    HgiVertexAttributeDesc position, uv;
    position.format = HgiFormatFloat32Vec4;
    position.offset = 0;
    position.shaderBindLocation = 0;
    uv.format = HgiFormatFloat32Vec2;
    uv.offset = offsetof(Vertex, u);
    uv.shaderBindLocation = 1;
    HgiVertexBufferDesc vertices;
    vertices.bindingIndex = 0;
    vertices.vertexStride = sizeof(Vertex);
    vertices.vertexAttributes = {position, uv};
    _description.debugName = _name;
    _description.primitiveType = HgiPrimitiveTypeTriangleList;
    _description.vertexBuffers = {vertices};
    // OpenGL writes depth only where it tests it.
    _description.depthState.depthTestEnabled = _depth;
    _description.depthState.depthWriteEnabled = _depth;
    _description.depthState.depthCompareFn = HgiCompareFunctionAlways;
    _description.depthState.stencilTestEnabled = false;
    _description.multiSampleState.alphaToCoverageEnable = false;
    _description.rasterizationState.cullMode = HgiCullModeNone;
    _description.shaderConstantsDesc.byteSize = constantBytes;
    _description.shaderConstantsDesc.stageUsage = HgiShaderStageFragment;
    HgiAttachmentDesc attachment = blending;
    attachment.storeOp = HgiAttachmentStoreOpStore;
    if (_depth) _description.depthAttachmentDesc = attachment;
    else _description.colorAttachmentDescs = {attachment};

    HgiSamplerDesc sampler;
    sampler.debugName = _name;
    sampler.maxAnisotropy = 1;
    _sampler = _hgi->CreateSampler(sampler);
    Quads whole;
    AddQuad(&whole, -1, -1, 1, 1);
    _whole = MakeBuffer(whole);
}

ScreenPass::~ScreenPass()
{
    DropPipelines();
    if (_bindings) _hgi->DestroyResourceBindings(&_bindings);
    if (_whole) _hgi->DestroyBuffer(&_whole);
    if (_sampler) _hgi->DestroySampler(&_sampler);
    if (!_description.shaderProgram) return;
    for (HgiShaderFunctionHandle function : _description.shaderProgram->GetShaderFunctions())
        _hgi->DestroyShaderFunction(&function);
    _hgi->DestroyShaderProgram(&_description.shaderProgram);
}

void ScreenPass::Draw(HgiTextureHandle const &source, HgiTextureHandle const &target, void const *constants, bool keep)
{
    Submit(source, target, constants, keep, _whole, 6);
}

void ScreenPass::DrawQuads(HgiTextureHandle const &source, HgiTextureHandle const &target, void const *constants,
                           Quads const &quads)
{
    HgiBufferHandle vertices = MakeBuffer(quads);
    Submit(source, target, constants, true, vertices, quads.size());
    // Hgi frees it once the card has drawn.
    _hgi->DestroyBuffer(&vertices);
}

HgiBufferHandle ScreenPass::MakeBuffer(Quads const &quads)
{
    HgiBufferDesc description;
    description.debugName = _name + " quads";
    description.usage = HgiBufferUsageVertex;
    description.byteSize = quads.size() * sizeof(Vertex);
    description.vertexStride = sizeof(Vertex);
    description.initialData = quads.data();
    return _hgi->CreateBuffer(description);
}

HgiGraphicsPipelineHandle const &ScreenPass::Pipeline(HgiTextureHandle const &target, bool keep)
{
    HgiTextureDesc const &texture = target->GetDescriptor();
    HgiAttachmentDesc &attachment = _depth ? _description.depthAttachmentDesc : _description.colorAttachmentDescs[0];
    HgiMultiSampleState &samples = _description.multiSampleState;
    if (attachment.format != texture.format || attachment.usage != texture.usage ||
        samples.sampleCount != texture.sampleCount) {
        DropPipelines();
        attachment.format = texture.format;
        attachment.usage = texture.usage;
        samples.sampleCount = texture.sampleCount;
        samples.multiSampleEnable = texture.sampleCount != HgiSampleCount1;
    }
    HgiGraphicsPipelineHandle &pipeline = _pipelines[keep];
    if (!pipeline) {
        attachment.loadOp = keep ? HgiAttachmentLoadOpLoad : HgiAttachmentLoadOpDontCare;
        pipeline = _hgi->CreateGraphicsPipeline(_description);
    }
    return pipeline;
}

void ScreenPass::DropPipelines()
{
    for (HgiGraphicsPipelineHandle &pipeline : _pipelines)
        if (pipeline) _hgi->DestroyGraphicsPipeline(&pipeline);
}

void ScreenPass::Submit(HgiTextureHandle const &source, HgiTextureHandle const &target, void const *constants,
                        bool keep, HgiBufferHandle const &vertices, size_t count)
{
    HgiGraphicsPipelineHandle const &pipeline = Pipeline(target, keep);
    if (!_bindings || _source != source) {
        if (_bindings) _hgi->DestroyResourceBindings(&_bindings);
        HgiTextureBindDesc texture;
        texture.bindingIndex = 0;
        texture.stageUsage = HgiShaderStageFragment;
        texture.resourceType = HgiBindResourceTypeCombinedSamplerImage;
        texture.textures = {source};
        texture.samplers = {_sampler};
        HgiResourceBindingsDesc bindings;
        bindings.debugName = _name;
        bindings.textures = {texture};
        _bindings = _hgi->CreateResourceBindings(bindings);
        _source = source;
    }
    HgiGraphicsCmdsDesc description;
    description.colorAttachmentDescs = pipeline->GetDescriptor().colorAttachmentDescs;
    description.depthAttachmentDesc = pipeline->GetDescriptor().depthAttachmentDesc;
    if (_depth) description.depthTexture = target;
    else description.colorTextures = {target};
    GfVec3i const &size = target->GetDescriptor().dimensions;
    HgiGraphicsCmdsUniquePtr commands = _hgi->CreateGraphicsCmds(description);
    commands->PushDebugGroup(_name.c_str());
    commands->BindPipeline(pipeline);
    commands->SetViewport(GfVec4i(0, 0, size[0], size[1]));
    commands->BindResources(_bindings);
    if (constants)
        commands->SetConstantValues(pipeline, HgiShaderStageFragment, 0, _description.shaderConstantsDesc.byteSize,
                                    constants);
    commands->BindVertexBuffers({{vertices, 0, 0}});
    commands->Draw(uint32_t(count), 0, 1, 0);
    commands->PopDebugGroup();
    _hgi->SubmitCmds(commands.get());
}

} // namespace prism::hydra
