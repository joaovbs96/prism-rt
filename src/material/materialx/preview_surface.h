#pragma once

// UsdPreviewSurface networks and displacement terminals for the MaterialX
// conversion of USD materials in the material service
// (src/usd/material_service/material_service.cpp), which both front ends compile through.

#include <pxr/imaging/hd/materialNetworkInterface.h>
#include "hdmtlx_document.h"
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/usd/sdf/assetPath.h>

#include <algorithm>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

#include <MaterialXCore/Document.h>
#include <MaterialXCore/Node.h>

namespace prism::materialx {

inline PXR_NS::TfToken SurfaceTerminalName(PXR_NS::HdMaterialNetworkInterface& net)
{
    const PXR_NS::TfTokenVector terminals = net.GetTerminalNames();
    for (const PXR_NS::TfToken& terminal : terminals) {
        if (terminal == PXR_NS::TfToken("surface") || terminal == PXR_NS::TfToken("surfaceshader"))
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

// Gives the nodes of the UsdPreviewSurface specification, which USD networks name
// by their own identifiers, the types and outputs of their MaterialX definitions,
// also under a MaterialX surface. Other nodes stay: `unknown` is then the first
// that is neither (empty: none). Without `unknown`, a network without such nodes
// is not touched.
inline void RewritePreviewNodes(PXR_NS::HdMaterialNetworkInterface& net, const PXR_NS::TfToken& terminalName,
                                PXR_NS::TfToken* unknown = nullptr)
{
    auto mappedType = [](const PXR_NS::TfToken& type) -> PXR_NS::TfToken {
        const std::string value = type.GetString();
        if (value == "UsdPreviewSurface") return PXR_NS::TfToken("ND_UsdPreviewSurface_surfaceshader");
        if (value == "UsdUVTexture") return PXR_NS::TfToken("ND_UsdUVTexture_23");
        if (value == "UsdTransform2d") return PXR_NS::TfToken("ND_UsdTransform2d");
        const std::string readerPrefix = "UsdPrimvarReader_";
        if (value.rfind(readerPrefix, 0) == 0) {
            std::string typeName = value.substr(readerPrefix.size());
            if (typeName == "float2") typeName = "vector2";
            else if (typeName == "float3" || typeName == "normal" || typeName == "point" || typeName == "vector")
                typeName = "vector3";
            else if (typeName == "float4") typeName = "vector4";
            else if (typeName == "int") typeName = "integer";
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
             type == PXR_NS::TfToken("UsdPrimvarReader_int") ||
             type == PXR_NS::TfToken("UsdPrimvarReader_normal") ||
             type == PXR_NS::TfToken("UsdPrimvarReader_point") ||
             type == PXR_NS::TfToken("UsdPrimvarReader_vector") ||
             type == PXR_NS::TfToken("ND_UsdPrimvarReader_integer") ||
             type == PXR_NS::TfToken("ND_UsdPrimvarReader_float") ||
             type == PXR_NS::TfToken("ND_UsdPrimvarReader_vector2") ||
             type == PXR_NS::TfToken("ND_UsdPrimvarReader_vector3") ||
             type == PXR_NS::TfToken("ND_UsdPrimvarReader_vector4")) &&
            (output == PXR_NS::TfToken("surface") || output == PXR_NS::TfToken("result")))
            return PXR_NS::TfToken("out");
        return output;
    };

    const PXR_NS::TfTokenVector nodes = net.GetNodeNames();
    if (!unknown && std::none_of(nodes.begin(), nodes.end(), [&](const PXR_NS::TfToken& node) {
            return !mappedType(net.GetNodeType(node)).IsEmpty();
        })) return;
    for (const PXR_NS::TfToken& node : nodes) {
        const PXR_NS::TfToken sourceType = net.GetNodeType(node);
        const PXR_NS::TfToken translated = mappedType(sourceType);
        if (!translated.IsEmpty()) net.SetNodeType(node, translated);
        else if (unknown && unknown->IsEmpty() && sourceType.GetString().rfind("ND_", 0) != 0) *unknown = sourceType;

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

    const auto terminal = net.GetTerminalConnection(terminalName);
    if (!terminal.first) return;
    PXR_NS::HdMaterialNetworkInterface::InputConnection translatedTerminal = terminal.second;
    translatedTerminal.upstreamOutputName = mappedOutput(
        net.GetNodeType(translatedTerminal.upstreamNodeName),
        translatedTerminal.upstreamOutputName);
    net.SetTerminalConnection(terminalName, translatedTerminal);
}

inline bool RewritePreviewSurfaceNetwork(PXR_NS::HdMaterialNetworkInterface& net)
{
    if (!IsPreviewSurfaceNetwork(net)) return false;
    PXR_NS::TfToken unknown;
    RewritePreviewNodes(net, SurfaceTerminalName(net), &unknown);
    if (unknown.IsEmpty()) return true;
    TF_WARN("[Hydra Material] Unsupported node '%s' in UsdPreviewSurface graph", unknown.GetText());
    return false;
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

// The wrap modes a texture file names for itself, in UsdUVTexture's words (black,
// clamp, repeat or mirror); empty where it names none.
struct TextureWrapModes {
    std::string s, t;
};

// A UsdUVTexture without texture coordinates reads the point (0, 0) of its image,
// as the UsdPreviewSurface specification says; the definition of the MaterialX
// node it becomes would take the mesh's. Returns the textures changed.
inline size_t ApplyPreviewTextureCoordinates(PXR_NS::HdMaterialNetworkInterface& net)
{
    using PXR_NS::TfToken;
    static const TfToken st("st"), usdType("UsdUVTexture");
    size_t changed = 0;
    for (TfToken const& node : net.GetNodeNames()) {
        if (net.GetNodeType(node) != usdType || !net.GetNodeInputConnection(node, st).empty()) continue;
        auto data = net.GetNodeParameterData(node, st);
        if (!data.value.IsEmpty()) continue;
        data.value = PXR_NS::GfVec2f(0.0f);
        data.typeName = TfToken("float2");
        net.SetNodeParameterData(node, st, data);
        ++changed;
    }
    return changed;
}

// UsdUVTexture's wrap modes as the UsdPreviewSurface specification reads them,
// written out while the node still has its USD type: the definition of the
// MaterialX node it becomes has another default (periodic).
// - A mode that is not authored is "useMetadata", which is the mode the file names
//   for itself (`fileModes`), else "black". A node that is an ND_UsdUVTexture in
//   the source (a MaterialX document) keeps the default of its definition; only
//   an authored "useMetadata", which MaterialX does not know, is resolved there.
// - Of UDIM tiles, which take their place in the texture coordinates, no file is
//   asked. Their "black" is "clamp" within each tile: where there is no tile, the
//   texture is black already.
// - "black" has an alpha of 0, before the scale and bias. The node has no such
//   mode: it gives its fallback there, which becomes 0. The authored fallback
//   stays where `fileModes` has no value: the file is not an image that can be
//   read, and the node gives its fallback everywhere.
// Returns the modes changed.
inline size_t ApplyPreviewTextureWrapModes(PXR_NS::HdMaterialNetworkInterface& net,
                                           std::function<std::optional<TextureWrapModes>(PXR_NS::VtValue const&)> const& fileModes)
{
    using PXR_NS::TfToken;
    static const TfToken file("file"), fallback("fallback"), usdType("UsdUVTexture");
    size_t changed = 0;
    for (TfToken const& node : net.GetNodeNames()) {
        const TfToken type = net.GetNodeType(node);
        if (!IsPreviewTextureType(type)) continue;
        const PXR_NS::VtValue image = net.GetNodeParameterData(node, file).value;
        const std::string path = image.IsHolding<PXR_NS::SdfAssetPath>()
            ? image.UncheckedGet<PXR_NS::SdfAssetPath>().GetAssetPath()
            : image.IsHolding<std::string>() ? image.UncheckedGet<std::string>() : std::string();
        const bool tiles = path.find("<UDIM>") != std::string::npos;
        std::optional<TextureWrapModes> own;
        bool asked = tiles || path.empty() || !fileModes, black = false;
        auto ask = [&] { if (!std::exchange(asked, true)) own = fileModes(image); };
        for (const auto& [name, ownMode] : {std::pair(TfToken("wrapS"), &TextureWrapModes::s),
                                            std::pair(TfToken("wrapT"), &TextureWrapModes::t)}) {
            if (!net.GetNodeInputConnection(node, name).empty()) continue;
            auto data = net.GetNodeParameterData(node, name);
            std::string authored;
            if (data.value.IsHolding<TfToken>()) authored = data.value.UncheckedGet<TfToken>().GetString();
            else if (data.value.IsHolding<std::string>()) authored = data.value.UncheckedGet<std::string>();
            std::string mode = authored;
            if (mode.empty() && type == usdType) mode = "useMetadata";
            if (mode == "useMetadata") {
                ask();
                mode = !own || ((*own).*ownMode).empty() ? "black" : (*own).*ownMode;
            }
            if (tiles && mode == "black") mode = "clamp";
            black = black || mode == "black";
            if (mode == authored) continue;
            data.value = TfToken(mode);
            data.typeName = TfToken("token");
            net.SetNodeParameterData(node, name, data);
            ++changed;
        }
        if (black) ask();
        if (!black || !own) continue;
        if (!net.GetNodeInputConnection(node, fallback).empty()) net.DeleteNodeInputConnection(node, fallback);
        PXR_NS::HdMaterialNetworkInterface::NodeParamData zero;
        zero.value = PXR_NS::GfVec4f(0.0f);
        zero.typeName = TfToken("float4");
        net.SetNodeParameterData(node, fallback, zero);
    }
    return changed;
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
