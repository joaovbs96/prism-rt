#pragma once

#include "core/utf8_path.h"

#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/imaging/hdMtlx/hdMtlx.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/usd/sdf/path.h>
#include <MaterialXCore/Document.h>
#include <MaterialXFormat/XmlIo.h>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>

namespace prism::materialx {
namespace mx = MaterialX;
PXR_NAMESPACE_USING_DIRECTIVE

// A single authored OpenPBR node has no graph conversion to perform. Build
// its small instance document against the immutable library instead of copying
// every standard definition into hundreds of color-only sphere materials.
inline mx::DocumentPtr SimpleOpenPbrDocument(HdMaterialNetworkInterface& net,
                                     TfToken const& terminal, const mx::DocumentPtr& library) {
    const auto names = net.GetNodeNames();
    if (names.size() != 1 || names.front() != terminal ||
        !net.GetNodeInputConnectionNames(terminal).empty()) return {};
    const auto definition = library->getNodeDef(HdMtlxGetNodeDefName(net.GetNodeType(terminal).GetString()));
    if (!definition || definition->getNodeString() != "open_pbr_surface") return {};
    auto doc = mx::createDocument();
    doc->setDataLibrary(library);
    auto node = doc->addNode("open_pbr_surface", HdMtlxGetMxTerminalName(definition->getType()), definition->getType());
    for (const auto& name : net.GetAuthoredNodeParameterNames(terminal)) {
        // The legacy network interface lists metadata alongside values. Its
        // GetNodeParameterData folds these entries into the actual parameter.
        // Scene-index interfaces expose metadata separately.
        if (name.GetString().starts_with("typeName:") ||
            name.GetString().starts_with("colorSpace:")) continue;
        const auto data = net.GetNodeParameterData(terminal, name);
        const auto declaration = definition->getActiveInput(name.GetString());
        if (!declaration) return {};
        auto input = node->addInput(name.GetString(), declaration->getType());
        const auto& value = data.value;
        if (value.IsHolding<float>()) input->setValue(value.UncheckedGet<float>());
        else if (value.IsHolding<int>()) input->setValue(value.UncheckedGet<int>());
        else if (value.IsHolding<bool>()) input->setValue(value.UncheckedGet<bool>());
        else if (value.IsHolding<GfVec3f>()) {
            const auto v=value.UncheckedGet<GfVec3f>();
            if (declaration->getType()=="color3") input->setValue(mx::Color3(v[0],v[1],v[2]));
            else if (declaration->getType()=="vector3") input->setValue(mx::Vector3(v[0],v[1],v[2]));
            else return {};
        } else return {};
        if (!data.colorSpace.IsEmpty()) input->setColorSpace(data.colorSpace.GetString());
    }
    doc->addMaterialNode("PrismMaterial", node);
    return doc;
}

// The document hdMtlx builds for a network
// (HdMtlxCreateMtlxDocumentFromHdMaterialNetworkInterface, OpenUSD 26.08),
// built the same way with three differences that leave it unchanged:
//  - the standard library is the document's data library instead of a copy of
//    its few thousand elements (the copy and the validation of the copy were
//    a fixed cost of every conversion);
//  - a node reached through several connections is converted once (hdMtlx
//    walks it again per path, which is exponential in a graph's diamonds,
//    and the repeated walk sets the same inputs to the same values);
//  - the document is not validated here: DocumentLoader repairs and validates
//    what it loads.
// Returns nothing, for the caller to use hdMtlx itself, wherever the two could
// differ: a definition the library lacks, a name the library's own elements
// would make hdMtlx change, a connection to a missing node or output.
inline mx::DocumentPtr NetworkDocument(HdMaterialNetworkInterface& net, TfToken const& terminal,
                                       TfTokenVector const& terminalConnections, const mx::DocumentPtr& library)
{
    auto definitionOf = [&](TfToken const& node) -> mx::NodeDefPtr {
        const std::string type = net.GetNodeType(node).GetString();
        if (type.empty() || type.starts_with("ND_swizzle_")) return {};
        return library->getNodeDef(HdMtlxGetNodeDefName(type));
    };
    auto category = [](mx::NodeDefPtr const& definition) {
        return definition->hasNamespace() ? definition->getNamespace() + ":" + definition->getNodeString()
                                          : definition->getNodeString();
    };
    static const std::unordered_map<std::string, std::string> usdTypes{
        {"bool", "boolean"}, {"int", "integer"}, {"intarray", "integerarray"}, {"float", "float"},
        {"floatarray", "floatarray"}, {"color3f", "color3"}, {"color3fArray", "color3array"},
        {"color4f", "color4"}, {"color4fArray", "color4array"}, {"float2", "vector2"},
        {"float2Array", "vector2array"}, {"float3", "vector3"}, {"float3Array", "vector3array"},
        {"float4", "vector4"}, {"float4Array", "vector4array"}, {"matrix3d", "matrix33"},
        {"matrix4d", "matrix44"}, {"asset", "filename"}, {"string", "string"}, {"stringArray", "stringarray"}};
    auto addParameters = [&](TfToken const& hdNode, mx::NodeDefPtr const& definition, mx::NodePtr const& node) {
        for (TfToken const& parameter : net.GetAuthoredNodeParameterNames(hdNode)) {
            const std::string& name = parameter.GetString();
            if (SdfPath::StripPrefixNamespace(name, "colorSpace").second ||
                SdfPath::StripPrefixNamespace(name, "typeName").second) continue;
            const HdMaterialNetworkInterface::NodeParamData data = net.GetNodeParameterData(hdNode, parameter);
            std::string type;
            if (!data.typeName.IsEmpty()) {
                const auto found = usdTypes.find(data.typeName.GetString());
                if (found != usdTypes.end()) type = found->second;
            } else if (const mx::InputPtr declared = definition->getActiveInput(name)) type = declared->getType();
            mx::InputPtr input = node->setInputValue(name, HdMtlxConvertToString(data.value), type);
            if (!data.colorSpace.IsEmpty()) input->setColorSpace(data.colorSpace);
        }
    };

    const mx::NodeDefPtr terminalDefinition = definitionOf(terminal);
    if (!terminalDefinition) return {};
    const std::string materialName = net.GetMaterialPrimPath().GetName();
    if (library->getChild(materialName)) return {};

    mx::DocumentPtr doc = mx::createDocument();
    doc->setDataLibrary(library);
    const VtValue version = net.GetMaterialConfigValue(TfToken("mtlx:version"));
    doc->setVersionString(version.IsHolding<std::string>() ? version.UncheckedGet<std::string>() : "1.38");
    const std::string terminalType = terminalDefinition->getType();
    const mx::NodePtr shader = doc->addNode(category(terminalDefinition), HdMtlxGetMxTerminalName(terminalType),
                                            terminalType);
    doc->addMaterialNode(doc->createValidChildName(materialName), shader);

    mx::NodeGraphPtr graph;
    bool failed = false;
    std::unordered_map<TfToken, mx::NodePtr, TfToken::HashFunctor> converted;
    // The input of `node` a connection feeds, as hdMtlx's _AddNodeInput.
    auto connectedInput = [&](HdMaterialNetworkInterface::InputConnection const& connection, TfToken const& name,
                              mx::NodePtr const& node, mx::NodePtr const& upstream) -> mx::InputPtr {
        if (mx::InputPtr input = node->getInput(name)) return input;
        if (!upstream->isMultiOutputType()) return node->addInput(name, upstream->getType());
        const mx::NodeDefPtr definition = definitionOf(connection.upstreamNodeName);
        const mx::OutputPtr output =
            definition ? definition->getOutput(connection.upstreamOutputName.GetString()) : mx::OutputPtr();
        if (!output) return {};
        mx::InputPtr input = node->addInput(name, output->getType());
        input->setConnectedOutput(output);
        return input;
    };
    std::function<mx::NodePtr(TfToken const&)> convert = [&](TfToken const& hdNode) -> mx::NodePtr {
        if (failed) return {};
        if (const auto found = converted.find(hdNode); found != converted.end()) return found->second;
        const mx::NodeDefPtr definition = definitionOf(hdNode);
        if (!definition) { failed = true; return {}; }
        if (!graph) {
            const std::string graphName = SdfPath(hdNode.GetString()).GetParentPath().GetName();
            if (library->getChild(graphName)) { failed = true; return {}; }
            graph = doc->addNodeGraph(doc->createValidChildName(graphName));
        }
        const std::string name = HdMtlxCreateNameFromPath(SdfPath(hdNode.GetString()));
        mx::NodePtr node = graph->getNode(name);
        if (!node) {
            node = graph->addNode(category(definition), name, definition->getType());
            if (node->getNodeDef()) node->setNodeDefString(definition->getName());
        }
        addParameters(hdNode, definition, node);
        for (TfToken const& inputName : net.GetNodeInputConnectionNames(hdNode)) {
            for (const auto& connection : net.GetNodeInputConnection(hdNode, inputName)) {
                const mx::NodePtr upstream = convert(connection.upstreamNodeName);
                if (!upstream) { failed = true; return {}; }
                const mx::InputPtr input = connectedInput(connection, inputName, node, upstream);
                if (!input) { failed = true; return {}; }
                input->setConnectedNode(upstream);
            }
        }
        converted.emplace(hdNode, node);
        return node;
    };
    for (TfToken const& inputName : terminalConnections) {
        for (const auto& connection : net.GetNodeInputConnection(terminal, inputName)) {
            const mx::NodePtr upstream = convert(connection.upstreamNodeName);
            if (!upstream) return {};
            // The graph's output, as hdMtlx's _AddNodeGraphOutput.
            const std::string outputName = inputName.GetString() + "_" + connection.upstreamOutputName.GetString();
            mx::OutputPtr output;
            if (upstream->isMultiOutputType()) {
                const mx::NodeDefPtr definition = definitionOf(connection.upstreamNodeName);
                const mx::OutputPtr declared =
                    definition ? definition->getOutput(connection.upstreamOutputName.GetString()) : mx::OutputPtr();
                if (!declared) return {};
                output = graph->addOutput(outputName, declared->getType());
                output->setOutputString(declared->getName());
            } else output = graph->addOutput(outputName, upstream->getType());
            output->setConnectedNode(upstream);
            const mx::InputPtr input = connectedInput(connection, inputName, shader, upstream);
            if (!input) return {};
            input->setConnectedOutput(output);
        }
    }
    if (failed) return {};
    addParameters(terminal, terminalDefinition, shader);
    try {
        doc->upgradeVersion();
    } catch (mx::Exception&) {
    }
    return doc;
}

inline std::string SerializeDocument(const mx::DocumentPtr& doc,
                              const std::string& installedLibraries)
{
    mx::XmlWriteOptions options;
    std::string root = Utf8Generic(Utf8Path(installedLibraries));
#ifdef _WIN32
    std::transform(root.begin(), root.end(), root.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
    if (!root.empty() && root.back() != '/') root.push_back('/');
    options.elementPredicate = [root](mx::ConstElementPtr element) {
        if (root.empty()) return true;
        std::string source = Utf8Generic(Utf8Path(element->getSourceUri()));
#ifdef _WIN32
        std::transform(source.begin(), source.end(), source.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
        // Worker-local generators already own this immutable standard library.
        // Keep user and hdMtlx includes whose source URIs are outside it.
        return source.empty() || source.rfind(root, 0) != 0;
    };
    return mx::writeToXmlString(doc, &options);
}

} // namespace prism::materialx
