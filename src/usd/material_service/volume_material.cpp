// Volume materials of UsdShade networks: the conversion of a volume terminal
// into a MaterialX document, and its compile for the Hydra delegate.
#include "volume_material.h"

#include "core/utf8_path.h"
#include "material_service_impl.h"
#include "material/materialx/cached_document.h"
#include "material/volume_shader.h"
#include "renderer/logger.h"

#include <pxr/imaging/hd/tokens.h>

namespace prism::materials {
using namespace service_detail;

namespace {

// Why `node` cannot be converted (empty: it can), over everything upstream
// of it; the geometry properties read on the way are added to `fields`.
std::string CheckNetwork(HdMaterialNetworkInterface const& net, TfToken const& node, mx::DocumentPtr const& library,
                         std::set<TfToken>& visited, std::set<std::string>& fields)
{
    if (!visited.insert(node).second) return {};
    const std::string type = net.GetNodeType(node).GetString();
    if (type.starts_with("ND_swizzle_") || !library->getNodeDef(HdMtlxGetNodeDefName(type)))
        return UnknownVolumeNode(node.GetString(), type);
    if (type.starts_with("ND_geompropvalue")) {
        const VtValue name = net.GetNodeParameterValue(node, TfToken("geomprop"));
        if (name.IsHolding<std::string>()) fields.insert(name.UncheckedGet<std::string>());
        else if (name.IsHolding<TfToken>()) fields.insert(name.UncheckedGet<TfToken>().GetString());
    }
    for (TfToken const& input : net.GetNodeInputConnectionNames(node))
        for (auto const& connection : net.GetNodeInputConnection(node, input))
            if (std::string problem = CheckNetwork(net, connection.upstreamNodeName, library, visited, fields);
                !problem.empty())
                return problem;
    return {};
}

} // namespace

std::string UnknownVolumeNode(std::string const& node, std::string const& type)
{
    return "its node " + node + " (" + type + ") is not in the MaterialX libraries";
}

std::string OtherVolumeContext(std::string const& context)
{
    return "its volume output is for the render context '" + context + "' only (a MaterialX volume shader is needed)";
}

std::optional<VolumeMaterialDocument> ReadVolumeMaterial(HdContainerDataSourceHandle const& primDataSource,
                                                         SdfPath const& materialPath, std::string const& libraries)
{
    HdMaterialSchema material = HdMaterialSchema::GetFromParent(primDataSource);
    if (!material) return std::nullopt;
    auto hasVolume = [&](TfToken const& context) {
        HdMaterialNetworkSchema network = material.GetMaterialNetwork(context);
        return network && network.GetTerminals().Get(HdMaterialTerminalTokens->volume);
    };
    VolumeMaterialDocument result;
    TfToken context("mtlx");
    if (!hasVolume(context)) context = HdMaterialSchemaTokens->universalRenderContext;
    if (!hasVolume(context)) {
        for (TfToken const& other : material.GetRenderContexts())
            if (hasVolume(other)) {
                result.problem = OtherVolumeContext(other.GetString());
                return result;
            }
        return std::nullopt;
    }
    prism::materialx::OrderedMaterialNetworkInterface net(
        materialPath, material.GetMaterialNetwork(context).GetContainer(), primDataSource);
    prism::usd::ApplyMtlxDocumentColorSpace(net, prism::usd::MtlxDocumentColorSpace(primDataSource));
    const auto terminal = net.GetTerminalConnection(HdMaterialTerminalTokens->volume);
    if (!terminal.first) return std::nullopt;
    const TfToken shader = terminal.second.upstreamNodeName;
    if (HasConnectionCycle(net)) {
        result.problem = "a node of its network feeds itself";
        return result;
    }
    try {
        // Every node is in the library, so the conversion does not extend it.
        std::shared_lock lock(HdMtlxLibraryMutex());
        mx::DocumentPtr const& library = StandardLibrary(libraries);
        std::set<TfToken> visited;
        std::set<std::string> fields;
        result.problem = CheckNetwork(net, shader, library, visited, fields);
        if (!result.problem.empty()) return result;
        const std::string type = library->getNodeDef(HdMtlxGetNodeDefName(net.GetNodeType(shader).GetString()))->getType();
        if (type != mx::VOLUME_SHADER_TYPE_STRING) {
            result.problem = "its volume output is a " + type + ", not a volume shader";
            return result;
        }
        mx::DocumentPtr document =
            prism::materialx::NetworkDocument(net, shader, net.GetNodeInputConnectionNames(shader), library);
        if (!document) {
            result.problem = "its network does not convert to MaterialX";
            return result;
        }
        prism::materialx::ShortenHdMtlxNodeNames(document,
                                                 prism::materialx::ShortHdMtlxNodeNames(net.GetNodeNames()));
        // One name for every material, so that equal networks share a document.
        if (auto const nodes = document->getMaterialNodes(); !nodes.empty()) nodes.front()->setName("PrismMaterial");
        result.document = prism::materialx::SerializeDocument(document, libraries);
        result.fields.assign(fields.begin(), fields.end());
    } catch (std::exception const& error) {
        result.document.clear();
        result.problem = std::string("its network does not convert to MaterialX (") + error.what() + ")";
    }
    return result;
}

std::shared_ptr<const VolumeMaterial> MaterialService::ResolveVolume(HdContainerDataSourceHandle const& primDataSource,
                                                                     SdfPath const& materialPath)
{
    std::optional<VolumeMaterialDocument> document =
        ReadVolumeMaterial(primDataSource, materialPath, m_impl->libraries);
    if (!document) return nullptr;
    auto result = std::make_shared<VolumeMaterial>();
    result->fields = std::move(document->fields);
    result->problem = std::move(document->problem);
    if (!result->problem.empty()) return result;
    m_impl->AwaitPrewarm();
    std::lock_guard lock(m_impl->volumeMutex);
    auto& shaders = m_impl->volumeShaders;
    if (auto const found = shaders.find(document->document); found != shaders.end()) {
        result->shader = found->second;
        return result;
    }
    try {
        if (!m_impl->context || !m_impl->context->is_valid()) throw std::runtime_error("the MDL SDK is unavailable");
        prism::logging::ProblemScope problemScope(materialPath.GetString());
        result->shader = material::VolumeShader::Compile(
            Utf8(prism::materialx::PublishMaterialXDocument(document->document, m_impl->CacheDir(), "volume_")), "",
            *m_impl->context, m_impl->libraries, m_impl->mdlPath, m_impl->materials, materialPath.GetString());
    } catch (std::exception const& error) {
        result->problem = std::string("it failed to load (") + error.what() + ")";
        return result;
    }
    // Edits of a volume material add documents.
    constexpr size_t kMaxVolumeShaders = 64;
    if (shaders.size() >= kMaxVolumeShaders) shaders.clear();
    shaders.emplace(std::move(document->document), result->shader);
    return result;
}

} // namespace prism::materials
