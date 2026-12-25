#pragma once

// UsdPreviewSurface networks and displacement terminals for the MaterialX
// conversion of USD materials in the material service
// (src/usd/material_service/material_service.cpp), which both front ends compile through.

#include <pxr/imaging/hd/materialNetworkInterface.h>
#include "hdmtlx_document.h"
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/tf/stringUtils.h>

#include <algorithm>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_set>

#include <MaterialXCore/Document.h>
#include <MaterialXCore/Node.h>

namespace prism::materialx {

// Whether hdMtlx takes a node type for a surface, as it does an unknown one. HdMtlxGetMxTerminalName(net, node)
// says so too, but imports a custom node's whole file into the shared library.
inline bool IsSurfaceNodeType(const PXR_NS::TfToken& type)
{
    const auto library = PXR_NS::HdMtlxStdLibraries();
    const auto scratch = MaterialX::createDocument();
    auto definition = library->getNodeDef(PXR_NS::HdMtlxGetNodeDefName(type.GetString()));
    if (!definition) definition = PXR_NS::HdMtlxGetNodeDef(type, scratch);
    return !definition || PXR_NS::HdMtlxGetMxTerminalName(definition->getType()) == "surfaceshader";
}

inline PXR_NS::TfToken SurfaceTerminalName(PXR_NS::HdMaterialNetworkInterface& net)
{
    const PXR_NS::TfTokenVector terminals = net.GetTerminalNames();
    for (const PXR_NS::TfToken& terminal : terminals) {
        if (terminal == PXR_NS::TfToken("surface") || terminal == PXR_NS::TfToken("surfaceshader"))
            return terminal;
    }
    for (const PXR_NS::TfToken& terminal : terminals) {
        const auto connection = net.GetTerminalConnection(terminal);
        if (connection.first && IsSurfaceNodeType(net.GetNodeType(connection.second.upstreamNodeName)))
            return terminal;
    }
    return {};
}

// Whether a node type is UsdPreviewSurface, under its USD or its MaterialX name.
inline bool IsPreviewSurfaceType(const PXR_NS::TfToken& type)
{
    return type == PXR_NS::TfToken("UsdPreviewSurface") ||
        type == PXR_NS::TfToken("ND_UsdPreviewSurface_surfaceshader");
}

// The node a connected displacement terminal reads, or an empty token. A
// UsdPreviewSurface node has no MaterialX displacement output: UsdShade gives
// the universal context's displacement to a MaterialX material without its own.
inline PXR_NS::TfToken DisplacementTerminalNode(PXR_NS::HdMaterialNetworkInterface& net)
{
    PXR_NS::TfToken terminal;
    for (const PXR_NS::TfToken& name : net.GetTerminalNames())
        if (name == PXR_NS::TfToken("displacement")) terminal = name;
    if (terminal.IsEmpty()) return {};
    const auto connection = net.GetTerminalConnection(terminal);
    if (!connection.first || IsPreviewSurfaceType(net.GetNodeType(connection.second.upstreamNodeName))) return {};
    return connection.second.upstreamNodeName;
}

// Merges a displacement terminal's document into the surface document and
// binds its shader to the material's displacementshader input.
inline void MergeDisplacementDocument(const MaterialX::DocumentPtr& doc, const MaterialX::DocumentPtr& displacement)
{
    if (!displacement) return;
    auto sourceMaterials = displacement->getMaterialNodes();
    auto materials = doc->getMaterialNodes();
    if (sourceMaterials.empty() || materials.empty()) return;
    auto shaderInput = sourceMaterials.front()->getInput("displacementshader");
    if (!shaderInput || !shaderInput->hasNodeName()) return;
    for (const auto& child : displacement->getChildren()) {
        if (child == sourceMaterials.front()) continue;
        auto existing = doc->getChild(child->getName());
        if (!existing) {
            doc->addChildOfCategory(child->getCategory(), child->getName())->copyContentFrom(child);
        } else if (auto graph = child->asA<MaterialX::NodeGraph>()) {
            auto target = existing->asA<MaterialX::NodeGraph>();
            if (!target) continue;
            for (const auto& node : graph->getChildren())
                if (!target->getChild(node->getName()))
                    target->addChildOfCategory(node->getCategory(), node->getName())->copyContentFrom(node);
        }
    }
    auto input = materials.front()->getInput("displacementshader");
    if (!input) input = materials.front()->addInput("displacementshader", "displacementshader");
    input->setNodeName(shaderInput->getNodeName());
}

// hdMtlx converts one terminal; a displacement terminal is converted on its
// own and merged into the surface document.
inline void AddDisplacementShader(PXR_NS::HdMaterialNetworkInterface& net, const MaterialX::DocumentPtr& doc,
                                  const MaterialX::DocumentPtr& library,
                                  HdMtlxValidationReport* report = nullptr)
{
    const PXR_NS::TfToken node = DisplacementTerminalNode(net);
    if (node.IsEmpty()) return;
    PXR_NS::HdMtlxTexturePrimvarData data;
    MergeDisplacementDocument(doc, CreateHdMtlxDocument(
        &net, node, net.GetNodeInputConnectionNames(node), library, &data, report));
}

inline bool IsPreviewSurfaceNetwork(PXR_NS::HdMaterialNetworkInterface& net)
{
    const PXR_NS::TfToken terminalName = SurfaceTerminalName(net);
    if (terminalName.IsEmpty()) return false;
    const auto terminal = net.GetTerminalConnection(terminalName);
    if (!terminal.first) return false;
    // The universal USD context is supported when it is a Preview Surface
    // graph. hdMtlx supplies the installed UsdPreviewSurface/UsdUVTexture
    // definitions and performs graph conversion, including texture outputs.
    return IsPreviewSurfaceType(net.GetNodeType(terminal.second.upstreamNodeName));
}

// Drops a displacement terminal that reads a UsdPreviewSurface beside another surface, with the
// nodes that only it reaches. A material without a displacement output of its context falls back to
// it; the conversion takes nothing from it, and its values kept equal materials apart.
inline void DropPreviewDisplacement(PXR_NS::HdMaterialNetworkInterface& net)
{
    const PXR_NS::TfToken displacement("displacement");
    const auto source = net.GetTerminalConnection(displacement);
    if (!source.first || net.GetNodeType(source.second.upstreamNodeName) != PXR_NS::TfToken("UsdPreviewSurface") ||
        SurfaceTerminalName(net).IsEmpty() || IsPreviewSurfaceNetwork(net))
        return;
    net.DeleteTerminal(displacement);
    std::unordered_set<PXR_NS::TfToken, PXR_NS::TfToken::HashFunctor> reached;
    std::function<void(const PXR_NS::TfToken&)> visit = [&](const PXR_NS::TfToken& node) {
        if (!reached.insert(node).second) return;
        for (const PXR_NS::TfToken& input : net.GetNodeInputConnectionNames(node))
            for (const auto& connection : net.GetNodeInputConnection(node, input)) visit(connection.upstreamNodeName);
    };
    for (const PXR_NS::TfToken& terminal : net.GetTerminalNames()) {
        const auto connection = net.GetTerminalConnection(terminal);
        if (connection.first) visit(connection.second.upstreamNodeName);
    }
    for (const PXR_NS::TfToken& node : net.GetNodeNames())
        if (!reached.contains(node)) net.DeleteNode(node);
}

inline bool RewritePreviewSurfaceNetwork(PXR_NS::HdMaterialNetworkInterface& net)
{
    const PXR_NS::TfToken terminalName = SurfaceTerminalName(net);
    if (terminalName.IsEmpty()) return false;
    const auto terminal = net.GetTerminalConnection(terminalName);
    if (!terminal.first ||
        (net.GetNodeType(terminal.second.upstreamNodeName) != PXR_NS::TfToken("UsdPreviewSurface") &&
         net.GetNodeType(terminal.second.upstreamNodeName) != PXR_NS::TfToken("ND_UsdPreviewSurface_surfaceshader")))
        return false;

    auto mappedType = [](const PXR_NS::TfToken& type) -> PXR_NS::TfToken {
        const std::string value = type.GetString();
        if (value == "UsdPreviewSurface") return PXR_NS::TfToken("ND_UsdPreviewSurface_surfaceshader");
        if (value == "UsdUVTexture") return PXR_NS::TfToken("ND_UsdUVTexture_23");
        if (value == "UsdTransform2d") return PXR_NS::TfToken("ND_UsdTransform2d");
        const std::string readerPrefix = "UsdPrimvarReader_";
        if (value.rfind(readerPrefix, 0) == 0) {
            std::string typeName = value.substr(readerPrefix.size());
            if (typeName == "float2") typeName = "vector2";
            else if (typeName == "float3") typeName = "vector3";
            else if (typeName == "float4") typeName = "vector4";
            return PXR_NS::TfToken("ND_UsdPrimvarReader_" + typeName);
        }
        return {};
    };
    auto mappedOutput = [](const PXR_NS::TfToken& type, const PXR_NS::TfToken& output) {
        if ((type == PXR_NS::TfToken("UsdPreviewSurface") ||
             type == PXR_NS::TfToken("ND_UsdPreviewSurface_surfaceshader") ||
             type == PXR_NS::TfToken("UsdTransform2d") ||
             type == PXR_NS::TfToken("ND_UsdTransform2d") ||
             type == PXR_NS::TfToken("UsdPrimvarReader_float") ||
             type == PXR_NS::TfToken("UsdPrimvarReader_float2") ||
             type == PXR_NS::TfToken("UsdPrimvarReader_float3") ||
             type == PXR_NS::TfToken("UsdPrimvarReader_float4") ||
             type == PXR_NS::TfToken("ND_UsdPrimvarReader_float") ||
             type == PXR_NS::TfToken("ND_UsdPrimvarReader_vector2") ||
             type == PXR_NS::TfToken("ND_UsdPrimvarReader_vector3") ||
             type == PXR_NS::TfToken("ND_UsdPrimvarReader_vector4")) &&
            (output == PXR_NS::TfToken("surface") || output == PXR_NS::TfToken("result")))
            return PXR_NS::TfToken("out");
        return output;
    };

    for (const PXR_NS::TfToken& node : net.GetNodeNames()) {
        const PXR_NS::TfToken sourceType = net.GetNodeType(node);
        const PXR_NS::TfToken translated = mappedType(sourceType);
        if (!translated.IsEmpty()) net.SetNodeType(node, translated);
        else if (sourceType.GetString().rfind("ND_", 0) != 0) {
            TF_WARN("[Hydra Material] Unsupported node '%s' in UsdPreviewSurface graph",
                    sourceType.GetText());
            return false;
        }

        for (const PXR_NS::TfToken& input : net.GetNodeInputConnectionNames(node)) {
            auto connections = net.GetNodeInputConnection(node, input);
            for (auto& connection : connections) {
                const PXR_NS::TfToken upstreamType = net.GetNodeType(connection.upstreamNodeName);
                connection.upstreamOutputName =
                    mappedOutput(upstreamType, connection.upstreamOutputName);
            }
            net.SetNodeInputConnection(node, input, connections);
        }
    }

    PXR_NS::HdMaterialNetworkInterface::InputConnection translatedTerminal = terminal.second;
    translatedTerminal.upstreamOutputName = mappedOutput(
        net.GetNodeType(translatedTerminal.upstreamNodeName),
        translatedTerminal.upstreamOutputName);
    net.SetTerminalConnection(terminalName, translatedTerminal);
    return true;
}

inline bool IsPreviewTextureType(PXR_NS::TfToken const& type)
{
    return type == PXR_NS::TfToken("UsdUVTexture") || type == PXR_NS::TfToken("ND_UsdUVTexture_23") ||
        type == PXR_NS::TfToken("ND_UsdUVTexture");
}

// UsdUVTexture's sourceColorSpace (UsdPreviewSurface: raw, sRGB or auto) as
// the colour space of its file, which ND_UsdUVTexture_23 has no input for:
// an authored sourceColorSpace wins (as UsdImaging puts it on the file for
// the Hydra delegate), then the file's own colour space, then `untagged`
// (color::UntaggedColorSpace of a PreviewTexture: "auto", or empty to leave
// the file untagged). The parameter itself is removed. sRGB and raw become
// MaterialX's srgb_texture and none; auto is srgb_texture where
// `eightBitColor(file value)` holds (an 8-bit file with three or four
// channels, as Storm reads it) and none otherwise. Returns the files tagged.
inline size_t ApplyPreviewTextureColorSpaces(PXR_NS::HdMaterialNetworkInterface& net, std::string_view untagged,
                                             std::function<bool(PXR_NS::VtValue const&)> const& eightBitColor)
{
    using PXR_NS::TfToken;
    static const TfToken file("file"), source("sourceColorSpace");
    size_t tagged = 0;
    for (TfToken const& node : net.GetNodeNames()) {
        if (!IsPreviewTextureType(net.GetNodeType(node))) continue;
        TfToken authored;
        bool hasFile = false;
        for (TfToken const& name : net.GetAuthoredNodeParameterNames(node)) {
            hasFile = hasFile || name == file;
            if (name == source) {
                const PXR_NS::VtValue value = net.GetNodeParameterData(node, source).value;
                if (value.IsHolding<TfToken>()) authored = value.UncheckedGet<TfToken>();
                else if (value.IsHolding<std::string>()) authored = TfToken(value.UncheckedGet<std::string>());
                net.DeleteNodeParameter(node, source);
            } else if (name.GetString().ends_with(":sourceColorSpace")) {
                // A legacy interface's typeName:/colorSpace: entries of it.
                net.DeleteNodeParameter(node, name);
            }
        }
        if (!hasFile) continue;
        auto data = net.GetNodeParameterData(node, file);
        if (data.value.IsEmpty()) continue;
        std::string space = !authored.IsEmpty() ? authored.GetString()
            : !data.colorSpace.IsEmpty() ? data.colorSpace.GetString() : std::string(untagged);
        const std::string key = PXR_NS::TfStringToLower(space);
        if (key == "srgb") space = "srgb_texture";
        else if (key == "raw") space = "none";
        else if (key == "auto") space = eightBitColor && eightBitColor(data.value) ? "srgb_texture" : "none";
        if (TfToken(space) == data.colorSpace) continue;
        data.colorSpace = TfToken(space);
        net.SetNodeParameterData(node, file, data);
        ++tagged;
    }
    return tagged;
}

// UsdUVTexture's wrap mode "repeat" is MaterialX's "periodic" (the Hydra
// delegate converts it while it resolves textures).
inline void RewritePreviewSurfaceWrapModes(PXR_NS::HdMaterialNetworkInterface& net)
{
    for (const PXR_NS::TfToken& node : net.GetNodeNames())
        for (const PXR_NS::TfToken& param : net.GetAuthoredNodeParameterNames(node)) {
            if (param != PXR_NS::TfToken("wrapS") && param != PXR_NS::TfToken("wrapT")) continue;
            auto wrap = net.GetNodeParameterData(node, param);
            if (wrap.value.IsHolding<PXR_NS::TfToken>() &&
                wrap.value.UncheckedGet<PXR_NS::TfToken>() == PXR_NS::TfToken("repeat")) {
                wrap.value = PXR_NS::TfToken("periodic");
                net.SetNodeParameterData(node, param, wrap);
            }
        }
}

inline void FixPreviewSurfaceNormalOutput(const MaterialX::DocumentPtr& doc)
{
    if (!doc) return;
    for (const MaterialX::NodePtr& node : doc->getNodes()) {
        if (node->getCategory() == "UsdPreviewSurface") {
            if (MaterialX::InputPtr normalInput = node->getInput("normal"))
                normalInput->setType("vector3");
        }
    }
    for (const MaterialX::NodeGraphPtr& graph : doc->getNodeGraphs()) {
        MaterialX::OutputPtr normal = graph->getOutput("normal_rgb");
        if (!normal || normal->getType() != "color3" || !normal->hasNodeName())
            continue;
        const std::string upstreamName = normal->getNodeName();
        const std::string upstreamOutput = normal->getOutputString();
        MaterialX::NodePtr convert = graph->addNode(
            "convert", "normal_rgb_to_vector3", "vector3");
        MaterialX::InputPtr input = convert->addInput("in", "color3");
        input->setNodeName(upstreamName);
        input->setOutputString(upstreamOutput);
        normal->setNodeName(convert->getName());
        normal->removeAttribute("output");
        normal->setType("vector3");
    }
}

} // namespace prism::materialx
