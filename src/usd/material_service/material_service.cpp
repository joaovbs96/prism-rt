// The material service: conversion of a material network into a MaterialX
// document (Impl::Prepare) and the public MaterialService methods other than
// the pre-warm and Prefetch.
#include "material/material_environment.h"
#include "material_service_impl.h"
#include "material/materialx/hio_image.h"
#include "core/sized_thread.h"

#include <OpenImageIO/filesystem.h>
#include <OpenImageIO/imageio.h>

#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/retainedDataSource.h>

namespace prism::materials {
using namespace service_detail;

namespace {

// The prim data source field of a back-surface variant
// (MaterialService::BackSurfaceVariant), and the entry Prepare adds to its
// captured network's configuration, so every cache and template key built from
// the network tells the variant from the material.
TfToken const& BackSurfaceField()
{
    static const TfToken token("prismBackSurface");
    return token;
}

TfToken const& BackSurfaceConfigKey()
{
    static const TfToken token("prism:backSurface");
    return token;
}

bool RequestsBackSurface(HdContainerDataSourceHandle const& prim)
{
    if (!prim) return false;
    const auto value = HdTypedSampledDataSource<bool>::Cast(prim->Get(BackSurfaceField()));
    return value && value->GetTypedValue(0.0f);
}

// The converted document's material also names its surface shader as its
// backsurfaceshader.
void ShareBackSurfaceShader(mx::DocumentPtr const& doc)
{
    for (auto const& material : doc->getMaterialNodes()) {
        auto front = material->getInput("surfaceshader");
        if (!front || !front->hasNodeName() || material->getInput("backsurfaceshader")) continue;
        material->addInput("backsurfaceshader", "surfaceshader")->setNodeName(front->getNodeName());
    }
}

using prism::materialx::AddDisplacementShader;
using prism::materialx::FixPreviewSurfaceNormalOutput;
using prism::materialx::IsPreviewSurfaceNetwork;
using prism::materialx::RewritePreviewNodes;
using prism::materialx::RewritePreviewSurfaceNetwork;
using prism::materialx::SurfaceTerminalName;

// What the header of a UsdUVTexture file (an SdfAssetPath or a path) decides.
struct PreviewTextureHeader {
    // UsdPreviewSurface's sourceColorSpace "auto" is sRGB: an 8-bit image with
    // three or four channels (the first tile of a UDIM family). A file that
    // cannot be opened counts as 8-bit colour only for JPEG.
    bool eightBitColor = false;
    // Nothing where the file is not an image that can be read.
    std::optional<prism::materialx::TextureWrapModes> wrapModes;
};

// The wrap modes an image names for itself: the attributes wrapS and wrapT, which
// the UsdPreviewSurface specification names, else OpenImageIO's "wrapmodes" (one
// mode, or one for each direction: "black,periodic"), which .tx files and
// OpenEXR textures hold.
prism::materialx::TextureWrapModes FileWrapModes(const OIIO::ImageSpec& spec)
{
    auto word = [](std::string mode) -> std::string {
        mode = TfStringToLower(TfStringTrim(mode));
        if (mode.starts_with("periodic")) return "repeat";
        return mode == "black" || mode == "clamp" || mode == "repeat" || mode == "mirror" ? mode : std::string();
    };
    const std::string both = spec.get_string_attribute("wrapmodes");
    const size_t comma = both.find(',');
    prism::materialx::TextureWrapModes modes{word(spec.get_string_attribute("wrapS")),
                                             word(spec.get_string_attribute("wrapT"))};
    if (modes.s.empty()) modes.s = word(both.substr(0, comma));
    if (modes.t.empty()) modes.t = word(comma == std::string::npos ? both : both.substr(comma + 1));
    return modes;
}

// Whether a file that OpenImageIO does not open is published as an image all the
// same: KTX2 is decoded, and another image stands in for a RenderMan texture.
bool PublishedAsImage(const std::string& path, std::string_view bytes)
{
    char start[16] = {};
    if (bytes.empty()) {
        std::ifstream file(Utf8Path(path), std::ios::binary);
        file.read(start, sizeof(start));
        bytes = {start, static_cast<size_t>(file.gcount())};
    }
    return (prism::ktx2::Supported() && prism::ktx2::IsKtx2(bytes.data(), bytes.size())) ||
        !ReadableImageSubstitute(path).empty();
}

PreviewTextureHeader ReadPreviewTextureHeader(const VtValue& value)
{
    std::string authored, path;
    if (value.IsHolding<SdfAssetPath>()) {
        authored = value.UncheckedGet<SdfAssetPath>().GetAssetPath();
        path = value.UncheckedGet<SdfAssetPath>().GetResolvedPath();
    } else if (value.IsHolding<std::string>()) {
        authored = value.UncheckedGet<std::string>();
    }
    if (authored.empty() && path.empty()) return {};
    ArResolver& resolver = ArGetResolver();
    auto udim = [](std::string text) {
        if (const size_t at = text.find("<UDIM>"); at != std::string::npos) text.replace(at, 6, "1001");
        return text;
    };
    if (path.empty() || path.find("<UDIM>") != std::string::npos)
        path = resolver.Resolve(udim(path.empty() ? authored : path)).GetPathString();
    std::unique_ptr<OIIO::ImageInput> input;
    prism::materialx::MaterialResourceReader::Bytes bytes;
    std::unique_ptr<OIIO::Filesystem::IOMemReader> reader;
    std::error_code error;
    if (!path.empty() && std::filesystem::is_regular_file(Utf8Path(path), error)) {
        input = OIIO::ImageInput::open(path);
    } else if (!path.empty()) {
        // A file inside a package (usdz): its bytes through Ar.
        if (std::shared_ptr<ArAsset> asset = resolver.OpenAsset(ArResolvedPath(path))) {
            bytes = prism::materialx::AssetBytes(asset);
            if (bytes.first) {
                reader = std::make_unique<OIIO::Filesystem::IOMemReader>(bytes.first.get(), bytes.second);
                input = OIIO::ImageInput::open(path, nullptr, reader.get());
            }
        }
    }
    if (!input) {
        (void)OIIO::geterror();
        // Raw pixels a resolver serves from memory, or a format OpenImageIO has
        // no reader for: what Hio's `auto` decides, as Storm reads them.
        if (!path.empty() && !std::filesystem::is_regular_file(Utf8Path(path), error))
            if (const auto srgb = prism::materialx::HioAutoColorSpaceIsSrgb(path))
                return {*srgb, prism::materialx::TextureWrapModes{}};
        std::string extension = Utf8(Utf8Path(authored).extension());
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        PreviewTextureHeader header{extension == ".jpg" || extension == ".jpeg", {}};
        if (!path.empty() && PublishedAsImage(path, {bytes.first.get(), bytes.first ? bytes.second : 0}))
            header.wrapModes.emplace();
        return header;
    }
    const OIIO::ImageSpec& spec = input->spec();
    return {spec.format == OIIO::TypeDesc::UINT8 && (spec.nchannels == 3 || spec.nchannels == 4), FileWrapModes(spec)};
}

// A URI ("memtex:/name", "https://..."): a scheme of two or more characters
// (one is a Windows drive letter) followed by a colon.
bool IsUri(const std::string& text)
{
    const size_t colon = text.find(':');
    if (colon == std::string::npos || colon < 2 || !std::isalpha(static_cast<unsigned char>(text[0])))
        return false;
    return std::all_of(text.begin(), text.begin() + colon, [](unsigned char c) {
        return std::isalnum(c) || c == '+' || c == '-' || c == '.';
    });
}

std::string ResourcePathKey(const std::filesystem::path& path)
{
    // A resolver's URI names its asset as it is (case included).
    if (const std::string text = Utf8Generic(path); IsUri(text)) return text;
    std::error_code error;
    auto canonical = std::filesystem::weakly_canonical(path, error);
    std::string key = Utf8Generic(error ? path.lexically_normal() : canonical);
#ifdef _WIN32
    std::transform(key.begin(), key.end(), key.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
    return key;
}

NetworkSnapshot CaptureNetwork(HdMaterialNetworkInterface& net,
                               const TfToken& context,
                               const SdfPath& materialPath)
{
    return prism::materialx::CaptureMaterialGraph(net, context, materialPath);
}

bool CaptureDependencies(const NetworkSnapshot& network,
                         std::vector<FileDependency>* result,
                         const ArResolverContext& resolverContext,
                         uint64_t resourceRevision)
{
    return prism::materialx::CaptureFileDependencies(network, result,
        resolverContext.GetDebugString(), std::to_string(resourceRevision));
}

// The resolved paths of a network's textures, local files or not (UDIM
// patterns aside), in the current resolver context: what ReloadResource
// matches. The early cache's file dependencies stop at the first texture that
// is not a file.
std::vector<std::string> ResolvedTexturePaths(const NetworkSnapshot& network)
{
    std::vector<std::string> result;
    ArResolver& resolver = ArGetResolver();
    for (const auto& node : network.nodes)
        for (const auto& parameter : node.parameters) {
            const VtValue& value = parameter.data.value;
            std::string authored, resolved;
            if (value.IsHolding<SdfAssetPath>()) {
                authored = value.UncheckedGet<SdfAssetPath>().GetAssetPath();
                resolved = value.UncheckedGet<SdfAssetPath>().GetResolvedPath();
            } else if ((parameter.name == TfToken("file") || parameter.name == TfToken("filename")) &&
                       value.IsHolding<std::string>()) {
                authored = value.UncheckedGet<std::string>();
            } else {
                continue;
            }
            if (authored.find("<UDIM>") != std::string::npos || resolved.find("<UDIM>") != std::string::npos)
                continue;
            if (resolved.empty() && !authored.empty()) resolved = resolver.Resolve(authored).GetPathString();
            if (!resolved.empty()) result.push_back(std::move(resolved));
        }
    return result;
}

// For the nodes the terminal nodes in `pending` read, themselves included: the
// ones hdMtlx converts. Call with HdMtlxLibraryMutex held at least shared.
bool MayExtendHdMtlxLibrary(HdMaterialNetworkInterface& net, const mx::DocumentPtr& library,
                            TfTokenVector pending, std::string* why = nullptr)
{
    std::unordered_set<TfToken, TfToken::HashFunctor> seen;
    while (!pending.empty()) {
        const TfToken node = pending.back();
        pending.pop_back();
        if (node.IsEmpty() || !seen.insert(node).second) continue;
        for (const TfToken& input : net.GetNodeInputConnectionNames(node))
            for (const auto& upstream : net.GetNodeInputConnection(node, input))
                pending.push_back(upstream.upstreamNodeName);
        const std::string type = net.GetNodeType(node).GetString();
        // hdMtlx looks definitions up under their current names.
        if (type.starts_with("ND_swizzle_") ||
            !library->getNodeDef(HdMtlxGetNodeDefName(type))) {
            if (why) *why = type;
            return true;
        }
    }
    return false;
}

// Whether a MaterialX library defines a node type (true without any library, which
// MaterialEnvironmentProblem reports). hdMtlx imports a custom node's whole file into
// the document it is given: a scratch one, because all materials read the library.
bool HasDefinition(const TfToken& type, const mx::DocumentPtr& library)
{
    if (type.IsEmpty()) return false;
    {
        std::shared_lock lock(HdMtlxLibraryMutex());
        if (library->getNodeDef(HdMtlxGetNodeDefName(type.GetString()))) return true;
    }
    // Alone: hdMtlx adds the definitions of removed swizzle nodes to a document that it shares.
    std::unique_lock lock(HdMtlxLibraryMutex());
    return HdMtlxGetNodeDef(type, mx::createDocument()) || library->getNodeDefs().empty();
}

// How a network becomes a MaterialX document: directly (NetworkDocument, with
// hdMtlx for what that leaves out), or as PRISM_MATERIAL_CONVERSION says:
// "hdmtlx" converts with hdMtlx alone, "check" with both and warns where the
// documents differ (the conversion test runs the fixtures this way).
enum class NetworkConversion { Direct, HdMtlx, Check };
} // namespace

std::string UnknownSurfaceNode(std::string const& node, std::string const& id)
{
    if (node.empty()) return "its surface output leads to no shader";
    return "its surface node " + node + (id.empty() ? " has no info:id" : " (" + id + ") is not in the MaterialX libraries");
}

bool service_detail::HasConnectionCycle(HdMaterialNetworkInterface const& net)
{
    enum class Mark { InProgress, Done };
    std::unordered_map<TfToken, Mark, TfToken::HashFunctor> marks;
    // (node, its upstream nodes, the next one to visit)
    struct Frame { TfToken node; std::vector<TfToken> upstream; size_t next = 0; };
    auto upstreamOf = [&net](TfToken const& node) {
        std::vector<TfToken> nodes;
        for (TfToken const& input : net.GetNodeInputConnectionNames(node))
            for (const auto& connection : net.GetNodeInputConnection(node, input))
                nodes.push_back(connection.upstreamNodeName);
        return nodes;
    };
    for (TfToken const& terminalName : net.GetTerminalNames()) {
        const auto terminal = net.GetTerminalConnection(terminalName);
        if (!terminal.first || marks.contains(terminal.second.upstreamNodeName)) continue;
        std::vector<Frame> stack;
        stack.push_back({terminal.second.upstreamNodeName, upstreamOf(terminal.second.upstreamNodeName)});
        marks[terminal.second.upstreamNodeName] = Mark::InProgress;
        while (!stack.empty()) {
            Frame& frame = stack.back();
            if (frame.next == frame.upstream.size()) {
                marks[frame.node] = Mark::Done;
                stack.pop_back();
                continue;
            }
            const TfToken next = frame.upstream[frame.next++];
            const auto found = marks.find(next);
            if (found != marks.end()) {
                if (found->second == Mark::InProgress) return true;
                continue;
            }
            marks[next] = Mark::InProgress;
            stack.push_back({next, upstreamOf(next)});
        }
    }
    return false;
}

namespace {

NetworkConversion NetworkConversionMode()
{
    static const NetworkConversion mode = [] {
        const char* value = std::getenv("PRISM_MATERIAL_CONVERSION");
        const std::string text = value ? value : "";
        return text == "hdmtlx" ? NetworkConversion::HdMtlx
             : text == "check" ? NetworkConversion::Check : NetworkConversion::Direct;
    }();
    return mode;
}

} // namespace

MaterialService::Impl::Impl(mdl::Context* context, prism::RendererOptions const& options,
                            prism::MaterialSettings settings, uint64_t requestedAssociationScope)
    : context(context)
    , materials(std::move(settings))
    , libraries(options.materials.materialxLibraries)
    , mdlPath(options.materials.materialxMdlPath)
    , associationScope(requestedAssociationScope ? requestedAssociationScope :
          static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(context)))
    , recordScope(associationScope & MaterialService::kPrivateScope ? associationScope : 0)
    , foldParameters(options.materials.compileMode != prism::MaterialOptions::CompileMode::Class)
    , shareClasses(options.materials.compileMode == prism::MaterialOptions::CompileMode::Shared)
    , prewarmEnabled(options.materials.prewarm)
    , parallelTexturePreparation(options.materials.parallelTexturePreparation)
    , materialWorkers(options.limits.MaterialWorkers())
    , textureThreads(options.limits.TexturePreparationThreads())
{
    if (!materials.color) throw std::invalid_argument("MaterialService needs a colour management");
    materialIdentity = materials.Identity();
    identityKey = HashText(materialIdentity);
    if (this->mdlPath.empty() && !this->libraries.empty())
        this->mdlPath = Utf8(Utf8Path(this->libraries) / "mdl");
    // The front ends spell the default MDL path with either separator.
    prewarmKey = PrewarmContextPrefix(context) + this->libraries + "\n" + Utf8Generic(Utf8Path(this->mdlPath));
    std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
    ++gAssociationScopeUsers[associationScope];
}

MaterialService::Impl::Prepared MaterialService::Impl::Prepare(
    const HdContainerDataSourceHandle& primDataSource,
    const SdfPath& materialPath,
    bool allowTemplate,
    bool captureOnly,
    bool documentOnly)
{
    Prepared result;
    // This preparation's claim on converting its network for identical
    // ones (CapturedMaterialRegistry). Only a published conversion
    // completes it; on every other return its destructor fails it, so the
    // requests waiting on it wake and convert themselves.
    prism::materialx::CapturedMaterialRegistry::ConversionTicket conversionTicket;
    result.source = primDataSource;
    result.path = materialPath;
    // Texture problems found while converting name this material.
    prism::logging::ProblemScope problemScope(materialPath.GetString());
    // The template a refold would bind is the one the edits were rejected by.
    allowTemplate = allowTemplate && !refold.contains(materialPath);
    if (!documentOnly) ++requests;
    if (!context || !context->is_valid() || libraries.empty() || !primDataSource)
        return result;
    uint64_t currentAssociationReload = 0, currentAssociation = 0;
    {
        std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
        currentAssociationReload = gAssociationReloadGenerations[associationScope];
        currentAssociation = gAssociationGenerations[associationScope][materialPath];
    }
    if (!documentOnly) {
        std::lock_guard<std::mutex> lock(mutex);
        auto found = pathCache.find(materialPath);
        // Scene-index wrappers need not preserve data-source identity.
        // Hydra dirty notices explicitly invalidate this path; comparing
        // wrapper pointers here defeats the cache after every GetPrim().
        if (found != pathCache.end() && found->second.reloadGeneration ==
                gEarlyCacheReloadGeneration.load(std::memory_order_acquire) &&
            found->second.associationReloadGeneration == currentAssociationReload &&
            found->second.associationGeneration == currentAssociation) {
            ++pathCacheHits;
            result.cached = found->second.material;
            result.valid = true;
            return result;
        }
        if (found != pathCache.end()) pathCache.erase(found);
    }

    const auto conversionStart = std::chrono::steady_clock::now();

    HdMaterialSchema material = HdMaterialSchema::GetFromParent(primDataSource);
    if (!material) return result;

    TfToken contextName("mtlx");
    HdMaterialNetworkSchema network = material.GetMaterialNetwork(contextName);
    if (!network) {
        contextName = HdMaterialSchemaTokens->universalRenderContext;
        network = material.GetMaterialNetwork(contextName);
    }
    if (!network) return result;

    // Edits below must not reorder what hdMtlx reads (ordered_network_interface.h).
    prism::materialx::OrderedMaterialNetworkInterface netInterface(
        materialPath, network.GetContainer(), primDataSource);
    prism::materialx::DropPreviewDisplacement(netInterface);
    // A referenced .mtlx document's colorspace, which composition drops
    // (src/usd/mtlx_color_space.h): tag before capture so the captured
    // network, and every cache key built from it, carries it.
    prism::usd::ApplyMtlxDocumentColorSpace(netInterface,
        prism::usd::MtlxDocumentColorSpace(primDataSource));
    // The headers read so far, as a file's colour space and wrap modes may both ask.
    std::vector<std::pair<VtValue, PreviewTextureHeader>> headers;
    auto header = [&headers](const VtValue& file) {
        for (const auto& [known, read] : headers)
            if (known == file) return read;
        // Isolated like ArResourceReader's reads: this may open the file through the resolver.
        auto read = tbb::this_task_arena::isolate([&] { return ReadPreviewTextureHeader(file); });
        headers.emplace_back(file, read);
        return read;
    };
    // UsdUVTexture files take their sourceColorSpace, or the untagged
    // reading of the policy, resolved from the file for "auto": also before
    // capture, so templates never share a program across decodes.
    prism::materialx::ApplyPreviewTextureColorSpaces(netInterface,
        prism::color::UntaggedColorSpace(prism::color::UntaggedColorInput::PreviewTexture, materials.untaggedColors),
        [&](const VtValue& file) { return header(file).eightBitColor; });
    // Their wrap modes, before capture for the same reason.
    prism::materialx::ApplyPreviewTextureWrapModes(netInterface,
        [&](const VtValue& file) { return header(file).wrapModes; });
    prism::materialx::ApplyPreviewTextureCoordinates(netInterface);
    result.network = CaptureNetwork(netInterface, contextName, materialPath);
    const bool backSurface = RequestsBackSurface(primDataSource);
    if (backSurface) {
        auto& config = result.network.config;
        config.emplace_back(BackSurfaceConfigKey(), VtValue(true));
        std::sort(config.begin(), config.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    result.conversionNetwork = result.network;
    result.resolverContext = ArGetResolver().GetCurrentContext();
    result.resourceRevision = resourceRevision;
    result.reloadGeneration =
        gEarlyCacheReloadGeneration.load(std::memory_order_acquire);
    result.associationReloadGeneration = currentAssociationReload;
    result.associationGeneration = currentAssociation;
    const bool capturedDependencies = CaptureDependencies(
        result.network, &result.dependencies,
        result.resolverContext, result.resourceRevision);
    result.earlyCacheEligible = context ==
            SharedMdlContextIfCreated() && capturedDependencies;
    if (!documentOnly) {
        const std::vector<std::string> texturePaths = ResolvedTexturePaths(result.network);
        std::vector<char> fromMemory;
        for (const auto& texture : texturePaths)
            fromMemory.push_back(prism::materialx::ServedFromMemory(texture) ? 1 : 0);
        std::lock_guard lock(mutex);
        ++resourceGeneration;
        auto& previous = pathDependencies[materialPath];
        for (const auto& key : previous) {
            auto found = resourceDependents.find(key);
            if (found == resourceDependents.end()) continue;
            found->second.erase(materialPath);
            if (found->second.empty()) {
                resourceDependents.erase(found);
                resourceSourcePaths.erase(key);
                memoryResourceKeys.erase(key);
            }
        }
        previous.clear();
        for (const auto& dependency : result.dependencies) {
            const auto key = ResourcePathKey(dependency.path);
            previous.insert(key);
            resourceDependents[key].insert(materialPath);
            resourceSourcePaths[key]=dependency.path;
        }
        for (size_t i = 0; i < texturePaths.size(); ++i) {
            const auto key = ResourcePathKey(Utf8Path(texturePaths[i]));
            if (fromMemory[i]) memoryResourceKeys.insert(key);
            if (!previous.insert(key).second) continue;
            resourceDependents[key].insert(materialPath);
            resourceSourcePaths.emplace(key, Utf8Path(texturePaths[i]));
        }
    }
    if (result.earlyCacheEligible) {
        std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
        for (auto it = gEarlyMaterialCache.rbegin(); !documentOnly && it != gEarlyMaterialCache.rend(); ++it) {
            auto cachedMaterial = it->material.lock();
            // Only this scope's records when they are private (recordScope):
            // a material another scene compiled may have folded values that
            // this one's batch keeps as arguments.
            if (cachedMaterial && it->scope == recordScope && it->libraries == libraries &&
                it->mdlPath == mdlPath && it->materialIdentity == materialIdentity &&
                it->resourceRevision == result.resourceRevision &&
                it->resolverContext == result.resolverContext &&
                it->editable == result.editable &&
                it->network == result.network &&
                it->dependencies == result.dependencies) {
                ++earlyCacheHits;
                std::lock_guard<std::mutex> lock(mutex);
                pathCache[materialPath] = {primDataSource, cachedMaterial,
                    result.reloadGeneration, result.associationReloadGeneration,
                    result.associationGeneration};
                result.cached = std::move(cachedMaterial);
                result.valid = true;
                return result;
            }
        }
        auto bindTemplate = [&] {
            NetworkSnapshot structure;
            CompatibleTemplate entry;
            if (!allowTemplate || documentOnly || !TemplateStructure(result.network, &structure) ||
                !prism::materialx::CompatibleTemplateRegistry::Shared().find(
                    context, libraries, mdlPath, structure, materialIdentity, &entry, result.editable,
                    recordScope))
                return false;
            result.templatePrototype = entry.prototype;
            result.templateBindings = entry.bindings;
            result.valid = true;
            ++earlyCacheHits;
            return true;
        };
        // An edit back to an earlier value has its document below, but binds.
        if (result.editable && bindTemplate()) return result;
        // Conversion artifacts are published before native compilation,
        // so later requests in the same Prefetch batch can bypass texture
        // materialization and hdMtlx conversion without waiting on a
        // worker that has not started yet.
        for (auto it = gConversionArtifacts.rbegin();
             it != gConversionArtifacts.rend(); ++it) {
            if (it->libraries != libraries || it->mdlPath != mdlPath ||
                it->resourceRevision != result.resourceRevision ||
                it->resolverContext != result.resolverContext ||
                it->network != result.network ||
                it->dependencies != result.dependencies) continue;
            result.xml = it->xml;
            result.materialName = it->materialName;
            result.mtlxPath = it->mtlxPath;
            result.conversionNetwork = it->network;
            result.key = CompiledKey(it->artifactKey, result.editable);
            result.valid = true;
            ++earlyCacheHits;
            return result;
        }
        if (!result.editable && bindTemplate()) return result;
    }
    if (captureOnly) {
        result.capturedOnly = true;
        return result;
    }
    if (result.earlyCacheEligible) {
        prism::materialx::CapturedConversionArtifact sharedKey;
        sharedKey.libraries = libraries;
        sharedKey.resolverIdentity = result.resolverContext.GetDebugString();
        sharedKey.resolverContext = result.resolverContext;
        sharedKey.sourceVersion = std::to_string(result.resourceRevision);
        sharedKey.graph = result.network;
        sharedKey.dependencies = result.dependencies;
        prism::materialx::CapturedConversionArtifact shared;
        auto useShared = [&](const prism::materialx::CapturedConversionArtifact& artifact) {
            if (artifact.xml.empty()) return false;
            const auto& shared = artifact;
            result.conversionNetwork = artifact.graph;
            result.xml = shared.xml;
            result.materialName = shared.materialName;
            // PRISM_CACHE_FORMAT(materials.shared-document) begin
            const std::string artifactKey = HashText(
                "PrismSharedMaterial-v1" + prism::cache::format::Tag(prism::cache::format::kMaterials) +
                "\n" + libraries + "\n" + result.xml);
            // PRISM_CACHE_FORMAT(materials.shared-document) end
            if (PublishImmutableText(CacheDir(), artifactKey, result.xml,
                                     &result.mtlxPath)) {
                result.key = CompiledKey(artifactKey, result.editable);
                result.valid = true;
                ++earlyCacheHits;
                return true;
            }
            return false;
        };
        auto& registry = prism::materialx::CapturedMaterialRegistry::Shared();
        if (registry.find(sharedKey, &shared) && useShared(shared)) return result;
        // A document for outputs converts below without the ticket
        // (nothing is published).
        if (!documentOnly) {
            auto ticket = registry.acquire(sharedKey);
            if (!ticket.isOwner()) {
                if (ticket.wait(&shared) && useShared(shared)) return result;
            } else {
                conversionTicket = std::move(ticket);
            }
        }
    }
    const TfToken terminalName = SurfaceTerminalName(netInterface);
    if (terminalName.IsEmpty()) return result;
    const auto terminal = netInterface.GetTerminalConnection(terminalName);
    if (!terminal.first) return result;
    if (HasConnectionCycle(netInterface)) {
        TF_WARN("[Hydra Material] %s: a node of the network feeds itself; the material is not converted",
                materialPath.GetText());
        return result;
    }

    const bool previewSurface = IsPreviewSurfaceNetwork(netInterface);
    const TfToken surfaceNode = terminal.second.upstreamNodeName;
    const TfToken surfaceType = netInterface.GetNodeType(surfaceNode);
    // A shader without an id on the universal output is another renderer's: unsupported, below.
    const bool otherRenderer = contextName == HdMaterialSchemaTokens->universalRenderContext &&
        !surfaceNode.IsEmpty() && surfaceType.IsEmpty();
    if (!previewSurface && !otherRenderer && !HasDefinition(surfaceType, StandardLibrary(libraries))) {
        if (documentOnly) return result;
        // Nothing to compile: the path keeps the error material until its next edit.
        std::string node = surfaceNode.GetString();
        if (!node.empty() && node.front() != '/') node = materialPath.GetString() + "/" + node;
        const std::string problem = UnknownSurfaceNode(node, surfaceType.GetString());
        ++failures;
        prism::logging::ReportProblem("", problem);
        TF_WARN("[Hydra Material] %s: %s; using the magenta error material",
                materialPath.GetText(), problem.c_str());
        result.cached = std::shared_ptr<Material>(std::shared_ptr<Material>(), ErrorMaterial::Shared());
        result.valid = true;
        std::lock_guard<std::mutex> lock(mutex);
        pathCache[materialPath] = {primDataSource, result.cached,
            result.reloadGeneration, result.associationReloadGeneration,
            result.associationGeneration};
        return result;
    }
    if (contextName == HdMaterialSchemaTokens->universalRenderContext &&
        !previewSurface) {
        TF_WARN("[Hydra Material] Unsupported universal material network at %s",
                materialPath.GetText());
        return result;
    }

    if (!previewSurface) RewritePreviewNodes(netInterface, terminalName);
    else if (!RewritePreviewSurfaceNetwork(netInterface)) return result;
    uint64_t resolvedTextureBytes = 0;
    prism::load_profile::Scope conversionProfile("material.convert");
    auto profileClock = std::chrono::steady_clock::now();
    auto profileLap = [&profileClock] {
        const auto now = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(now - profileClock).count();
        profileClock = now;
        return std::to_string(int(ms));
    };
    std::string profileDetail = materialPath.GetString();
    const auto resourceStart = std::chrono::steady_clock::now();
    bool droppedTexture = false;
    const std::string resourceFingerprint =
        ResolveTextureAssets(netInterface, CacheDir(), result.resolverContext,
            std::to_string(result.resourceRevision),
            &resolvedTextureBytes, &droppedTexture);
    // The document then has no colour transform for that texture, which the
    // captured network doesn't show: no other material may use its program.
    if (droppedTexture) result.earlyCacheEligible = false;
    resourceNanoseconds += std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - resourceStart).count();
    profileDetail += " resources_ms=" + profileLap();
    textureBytes += resolvedTextureBytes;
    HdMtlxTexturePrimvarData mtlxData;
    if (!documentOnly) ++conversionCalls;
    // Conversions run concurrently; see HdMtlxLibraryMutex.
    std::shared_lock sharedLibrary(HdMtlxLibraryMutex());
    std::unique_lock exclusiveLibrary(HdMtlxLibraryMutex(), std::defer_lock);
    const mx::DocumentPtr& library = StandardLibrary(libraries);
    std::string extendingType;
    if (MayExtendHdMtlxLibrary(netInterface, library, {surfaceNode,
                                              prism::materialx::DisplacementTerminalNode(netInterface)},
                               &extendingType)) {
        sharedLibrary.unlock();
        exclusiveLibrary.lock();
        profileDetail += " exclusive=" + extendingType;
    }
    mx::DocumentPtr doc = prism::materialx::SimpleOpenPbrDocument(netInterface, surfaceNode, library);
    const bool simpleDocument = bool(doc);
    // hdMtlx's validation report (DocumentLoader repairs what it lists).
    prism::materialx::HdMtlxValidationReport validation;
    // hdMtlx's conversion of the surface and displacement terminals.
    auto hdMtlxConversion = [&](prism::materialx::HdMtlxValidationReport* report) {
        mx::DocumentPtr converted = prism::materialx::CreateHdMtlxDocument(
            &netInterface, surfaceNode, netInterface.GetNodeInputConnectionNames(surfaceNode),
            library, &mtlxData, report);
        if (!converted) return converted;
        if (previewSurface) FixPreviewSurfaceNormalOutput(converted);
        else AddDisplacementShader(netInterface, converted, library, report);
        return converted;
    };
    // The same document without hdMtlx (NetworkDocument), or nothing
    // where the two could differ: hdMtlx converts those.
    auto directConversion = [&]() -> mx::DocumentPtr {
        if (exclusiveLibrary.owns_lock()) return {};
        mx::DocumentPtr converted = prism::materialx::NetworkDocument(
            netInterface, surfaceNode, netInterface.GetNodeInputConnectionNames(surfaceNode), library);
        if (!converted) return {};
        if (previewSurface) {
            FixPreviewSurfaceNormalOutput(converted);
            return converted;
        }
        const TfToken displacementNode = prism::materialx::DisplacementTerminalNode(netInterface);
        if (displacementNode.IsEmpty()) return converted;
        const mx::DocumentPtr displacement = prism::materialx::NetworkDocument(
            netInterface, displacementNode, netInterface.GetNodeInputConnectionNames(displacementNode), library);
        if (!displacement) return {};
        prism::materialx::MergeDisplacementDocument(converted, displacement);
        return converted;
    };
    const NetworkConversion conversion = NetworkConversionMode();
    bool directDocument = false;
    // hdMtlx's document beside the direct one, for the check.
    mx::DocumentPtr checkedDocument;
    if (simpleDocument) {
        if (previewSurface) FixPreviewSurfaceNormalOutput(doc);
        else AddDisplacementShader(netInterface, doc, library, &validation);
    } else {
        prism::materialx::CapturedMaterialRegistry::Shared().recordStockConversion();
        if (conversion != NetworkConversion::HdMtlx) doc = directConversion();
        directDocument = bool(doc);
        if (!doc) doc = hdMtlxConversion(&validation);
        else if (conversion == NetworkConversion::Check) checkedDocument = hdMtlxConversion(nullptr);
    }
    if (!doc) {
        TF_WARN("[Hydra Material] MaterialX conversion failed at %s",
                materialPath.GetText());
        return result;
    }
    if (validation.issues && prism::logging::Debug("mdl"))
        prism::logging::Current().debug("mdl", std::format(
            "[Hydra Material] {}: hdMtlx reported {} MaterialX validation issue(s), "
            "repaired when the document loads:\n{}",
            materialPath.GetString(), validation.issues, validation.text));
    // The steps both conversions' documents take before serialization.
    auto finish = [&](const mx::DocumentPtr& converted) {
        prism::materialx::ShortenHdMtlxNodeNames(converted,
            prism::materialx::ShortHdMtlxNodeNames(netInterface.GetNodeNames()));
        // hdMtlx derives the terminal material name from the USD prim
        // path. That makes otherwise identical M0/M1 graphs generate
        // different MDL wrapper and temporary names, defeating the SDK's
        // class hash. The terminal material has no downstream references,
        // so canonicalize it before serialization/generation while
        // preserving all graph nodes.
        const auto materialNodes = converted->getMaterialNodes();
        if (!materialNodes.empty()) materialNodes.front()->setName("PrismMaterial");
        if (backSurface) ShareBackSurfaceShader(converted);
    };
    finish(doc);
    if (checkedDocument) finish(checkedDocument);
    profileDetail += (directDocument ? " direct_ms=" : simpleDocument ? " simple_ms=" : " hdmtlx_ms=") + profileLap();

    // Import MaterialX USD definitions from the same installation used by
    // the native generator. hdMtlx's definitions are also imported for
    // Hydra's texture/primvar node aliases. The simple and the direct
    // documents read them from the library itself (their data library).
    if (!simpleDocument && !directDocument) doc->importLibrary(library);
    sharedLibrary = {};
    exclusiveLibrary = {};
    profileDetail += " import_ms=" + profileLap();
    result.xml = prism::materialx::SerializeDocument(doc, libraries);
    if (conversion == NetworkConversion::Check && directDocument &&
        (!checkedDocument || prism::materialx::SerializeDocument(checkedDocument, libraries) != result.xml))
        TF_WARN("[Hydra Material] %s: the direct MaterialX conversion differs from hdMtlx's",
                materialPath.GetText());
    profileDetail += " serialize_ms=" + profileLap() +
        " xml_kb=" + std::to_string(result.xml.size() / 1024);
    conversionProfile.detail(profileDetail);
    conversionNanoseconds += std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - conversionStart).count();
    // Native target-code handles are owned by one MDL runtime. Keep the
    // process cache partitioned when tests or standalone clients create a
    // second Context with otherwise identical material inputs.
    // PRISM_CACHE_FORMAT(materials.hydra-document) begin
    const std::string artifactKey = HashText(
        "PrismHydraMaterial-v2" + prism::cache::format::Tag(prism::cache::format::kMaterials) +
        "\n" + libraries + "\n" + mdlPath + "\n" +
        resourceFingerprint + "\n" + result.xml);
    // PRISM_CACHE_FORMAT(materials.hydra-document) end
    const std::string baseKey = CompiledKey(artifactKey, result.editable);
    result.key = baseKey;
    if (!documentOnly) {
        std::unique_lock<std::mutex> cacheLock(gMaterialCacheMutex);
        gMaterialCacheCondition.wait(cacheLock, [&] {
            return !gMaterialCompiling.count(result.key);
        });
        // The document's latest program of this scope (gMaterialCache holds
        // them by compile recipe).
        auto latest = [&](const std::string& key) {
            const auto compiled = gMaterialCacheLatest.find(LatestKey(key));
            return compiled == gMaterialCacheLatest.end() ? gMaterialCache.end()
                                                          : gMaterialCache.find(compiled->second);
        };
        auto found = latest(result.key);
        unsigned collision = 0;
        while (found != gMaterialCache.end() && found->second.xml != result.xml) {
            result.key = baseKey + "-" + std::to_string(++collision);
            found = latest(result.key);
        }
        if (found != gMaterialCache.end()) {
            ++contentCacheHits;
            found->second.lastUse = ++gCacheClock;
            PublishEarlyLocked(result, found->second.material);
            std::lock_guard<std::mutex> lock(mutex);
            pathCache[materialPath] = {primDataSource, found->second.material,
                result.reloadGeneration, result.associationReloadGeneration,
                result.associationGeneration};
            result.cached = found->second.material;
            result.valid = true;
            return result;
        }
    }

    std::error_code ec;
    if (!PublishImmutableText(CacheDir(), artifactKey, result.xml,
                              &result.mtlxPath)) {
        // Once for the folder, not for each material: all of them need it.
        const std::string folder = Utf8(CacheDir());
        prism::logging::Current().warnOnce("cache", "materials|" + folder, std::format(
            "cannot write to the cache folder '{}', which every material needs: the scene's materials are lost. "
            "The folder must be writable, with more than {:g} GiB free. Name another one with PRISM_CACHE_DIR "
            "(command line: --cache-dir), or render without the cache with PRISM_CACHE=off (--no-cache)",
            folder, prism::defaults::kCacheHardMinFreeGiB));
        return result;
    }

    const auto mxMaterials = doc->getMaterialNodes();
    if (!mxMaterials.empty()) result.materialName = mxMaterials.front()->getName();
    if (result.earlyCacheEligible && !documentOnly) {
        prism::materialx::CapturedConversionArtifact shared;
        shared.libraries = libraries;
        shared.resolverIdentity = result.resolverContext.GetDebugString();
        shared.resolverContext = result.resolverContext;
        shared.sourceVersion = std::to_string(result.resourceRevision);
        shared.graph = result.network;
        shared.dependencies = result.dependencies;
        // Publish the serialized XML only. This document has the whole
        // standard library imported into it (about 20 MB in memory), and
        // the registry keeps up to 2048 entries; readers parse the XML.
        shared.xml = result.xml;
        shared.materialName = result.materialName;
        if (conversionTicket.isOwner()) {
            conversionTicket.publish(std::move(shared));
        } else {
            prism::materialx::CapturedMaterialRegistry::Shared().publish(
                std::move(shared));
        }
        std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
        gConversionArtifacts.erase(std::remove_if(
            gConversionArtifacts.begin(), gConversionArtifacts.end(),
            [&](const ConversionArtifact& entry) {
                return entry.libraries == libraries && entry.mdlPath == mdlPath &&
                    entry.resourceRevision == result.resourceRevision &&
                    entry.resolverContext == result.resolverContext &&
                    entry.network == result.network &&
                    entry.dependencies == result.dependencies;
            }), gConversionArtifacts.end());
        if (gConversionArtifacts.size() >= kConversionArtifactLimit)
            gConversionArtifacts.erase(gConversionArtifacts.begin());
        gConversionArtifacts.push_back({libraries, mdlPath,
            result.resourceRevision, result.resolverContext, result.network,
            result.dependencies, result.xml, artifactKey,
            result.materialName, result.mtlxPath});
    }
    result.valid = true;
    return result;
}

std::shared_ptr<Material> MaterialService::Impl::Resolve(
    const HdContainerDataSourceHandle& source, const SdfPath& path)
{
    // Without the MaterialX libraries or the MDL SDK no material compiles:
    // name it once and render the material magenta, not as unbound geometry.
    // A path that is set but holds no libraries counts too.
    if (source && HdMaterialSchema::GetFromParent(source)) {
        std::call_once(environmentChecked, [this] {
            environmentProblem = prism::materials::MaterialEnvironmentProblem(libraries, mdlPath);
        });
        if (!environmentProblem.empty()) {
            prism::materials::ReportMaterialEnvironmentProblem(environmentProblem);
            ++failures;
            return std::shared_ptr<Material>(std::shared_ptr<Material>(), ErrorMaterial::Shared());
        }
    }
    // The compile policy of Prefetch (material_service_prefetch.cpp), so a material resolved on
    // its own (a Hydra edit, a caller without a batch) compiles as it would in a batch:
    // compiled alone it folds every class parameter except resources and the values edited
    // so far (EditedValues); a template binding rejected over values the template folded
    // compiles again keeping those values as arguments too, so the next edit of them binds.
    const bool fold = foldParameters;
    auto alone = [this, fold](Prepared value) {
        if (!value.cached && !value.templatePrototype) {
            value.foldParameters = fold && !value.editable;
            value.shareFoldedProgram = false;
            value.keptValues = fold ? EditedValues(value.path) : std::vector<service_detail::TemplateValueKey>{};
        }
        return value;
    };
    auto prepared = alone(Prepare(source, path));
    bool rejected = false;
    std::vector<service_detail::TemplateValueKey> differing;
    auto material = Compile(prepared, &rejected, &differing);
    if (!material && prepared.templatePrototype) {
        // An edit of a folded value: from here on the material keeps the values edited so far
        // as arguments (a first load, or one while it folds again, keeps just these).
        const bool promoted = !differing.empty() && PromoteEdited(path, differing);
        auto retry = alone(Prepare(source, path, false));
        if (fold && !promoted) retry.keptValues = std::move(differing);
        material = Compile(retry);
    }
    return material;
}

MaterialService::MaterialService(mdl::Context* context,
                                 prism::RendererOptions const& options,
                                 prism::MaterialSettings materials,
                                 uint64_t associationScope)
    : m_impl(std::make_unique<Impl>(context, options, std::move(materials), associationScope))
{}

MaterialService::~MaterialService() {
    const auto context = m_impl->context;
    // The pre-warm owns copies of what it uses; on the process-lifetime
    // context it finishes on its own (a delegate deleted right after its
    // creation does not wait for it).
    if (m_impl->prewarm.valid() && context != SharedMdlContextIfCreated()) m_impl->prewarm.wait();
    if (context != SharedMdlContextIfCreated()) {
        // A later Context may reuse this address; its key must pre-warm anew.
        // Running entries belong to live services, which wait for them.
        std::lock_guard lock(gPrewarmMutex);
        const auto prefix = PrewarmContextPrefix(context);
        std::erase_if(gPrewarms, [&](const auto& entry) {
            return entry.first.starts_with(prefix) &&
                entry.second.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        });
    }
    // Release per-path references before deciding which warm records are unused.
    const uint64_t associationScope = m_impl->associationScope;
    m_impl.reset();
    std::lock_guard lock(gMaterialCacheMutex);
    // Only the explicitly process-lived runtime may retain SDK handles after
    // its service dies. Scoped test/client contexts must not leave warm entries
    // behind for a subsequent Context allocated at the same address.
    if (context != SharedMdlContextIfCreated()) {
        const auto prefix = std::to_string(reinterpret_cast<std::uintptr_t>(context)) + "-";
        for (auto it = gMaterialCache.begin(); it != gMaterialCache.end();) {
            if (it->first.starts_with(prefix)) it = gMaterialCache.erase(it);
            else ++it;
        }
        prism::materialx::CompatibleTemplateRegistry::Shared().eraseContext(context);
    }
    TrimUnusedMaterialsLocked();
    std::erase_if(gEarlyMaterialCache, [](const auto& entry) { return entry.material.expired(); });
    auto users = gAssociationScopeUsers.find(associationScope);
    if (users != gAssociationScopeUsers.end() && --users->second == 0) {
        gAssociationScopeUsers.erase(users);
        gAssociationReloadGenerations.erase(associationScope);
        gAssociationGenerations.erase(associationScope);
        gEditedMaterials.erase(associationScope);
    }
}

std::shared_ptr<Material> MaterialService::Resolve(
    const HdContainerDataSourceHandle& materialPrimDataSource,
    const SdfPath& materialPath)
{
    m_impl->AwaitPrewarm();
    return m_impl->Resolve(materialPrimDataSource, materialPath);
}

bool MaterialService::MayDisplace(const HdContainerDataSourceHandle& materialPrimDataSource)
{
    HdMaterialSchema material = HdMaterialSchema::GetFromParent(materialPrimDataSource);
    if (!material) return false;
    for (const TfToken& context : material.GetRenderContexts()) {
        HdMaterialNetworkSchema network = material.GetMaterialNetwork(context);
        if (!network) continue;
        HdMaterialConnectionSchema terminal = network.GetTerminals().Get(TfToken("displacement"));
        if (!terminal) continue;
        // As DisplacementTerminalNode: UsdPreviewSurface does not displace.
        HdTokenDataSourceHandle path = terminal.GetUpstreamNodePath();
        HdMaterialNodeSchema node = network.GetNodes().Get(path ? path->GetTypedValue(0.0f) : TfToken());
        HdTokenDataSourceHandle type = node ? node.GetNodeIdentifier() : nullptr;
        if (!type || !prism::materialx::IsPreviewSurfaceType(type->GetTypedValue(0.0f))) return true;
    }
    return false;
}

size_t MaterialService::DisplacementDigest(const HdContainerDataSourceHandle& materialPrimDataSource,
                                           const SdfPath& materialPath)
{
    HdMaterialSchema material = HdMaterialSchema::GetFromParent(materialPrimDataSource);
    if (!material) return 0;
    // The network Prepare converts.
    HdMaterialNetworkSchema network = material.GetMaterialNetwork(TfToken("mtlx"));
    if (!network) network = material.GetMaterialNetwork(HdMaterialSchemaTokens->universalRenderContext);
    if (!network) return 0;
    prism::materialx::OrderedMaterialNetworkInterface net(materialPath, network.GetContainer(), materialPrimDataSource);
    const TfToken terminal = prism::materialx::DisplacementTerminalNode(net);
    if (terminal.IsEmpty()) return 0;
    size_t digest = 1;
    TfTokenVector pending{terminal};
    std::unordered_set<TfToken, TfToken::HashFunctor> visited;
    while (!pending.empty()) {
        const TfToken node = pending.back();
        pending.pop_back();
        if (!visited.insert(node).second) continue;
        digest = TfHash::Combine(digest, node, net.GetNodeType(node));
        for (const TfToken& name : net.GetAuthoredNodeParameterNames(node)) {
            const auto parameter = net.GetNodeParameterData(node, name);
            digest = TfHash::Combine(digest, name, parameter.value, parameter.colorSpace);
        }
        for (const TfToken& name : net.GetNodeInputConnectionNames(node))
            for (const auto& connection : net.GetNodeInputConnection(node, name)) {
                digest = TfHash::Combine(digest, name, connection.upstreamNodeName, connection.upstreamOutputName);
                pending.push_back(connection.upstreamNodeName);
            }
    }
    return digest;
}

bool MaterialService::TangentFrameFree(const HdContainerDataSourceHandle& materialPrimDataSource,
                                       const SdfPath& materialPath)
{
    try {
        HdMaterialSchema material = HdMaterialSchema::GetFromParent(materialPrimDataSource);
        if (!material) return false;
        TfToken contextName("mtlx");
        HdMaterialNetworkSchema network = material.GetMaterialNetwork(contextName);
        if (!network) {
            contextName = HdMaterialSchemaTokens->universalRenderContext;
            network = material.GetMaterialNetwork(contextName);
        }
        if (!network) return false;
        prism::materialx::OrderedMaterialNetworkInterface netInterface(
            materialPath, network.GetContainer(), materialPrimDataSource);
        prism::materialx::DropPreviewDisplacement(netInterface);
        std::string why;
        const bool free = prism::materialx::TangentFrameFree(
            prism::materialx::CaptureMaterialGraph(netInterface, contextName, materialPath), &why);
        // PRISM_TANGENT_FRAME_LOG=1: which materials read the frame, and what makes them.
        static const bool log = std::getenv("PRISM_TANGENT_FRAME_LOG") != nullptr;
        if (log) std::fprintf(stderr, "[tangent-frame] %s: %s\n", materialPath.GetText(), free ? "free" : why.c_str());
        return free;
    } catch (...) {
        return false;
    }
}

HdContainerDataSourceHandle MaterialService::BackSurfaceVariant(const HdContainerDataSourceHandle& materialPrimDataSource,
                                                                const SdfPath& materialPath)
{
    try {
        HdMaterialSchema material = HdMaterialSchema::GetFromParent(materialPrimDataSource);
        if (!material || !materialPath.IsPrimPath() || RequestsBackSurface(materialPrimDataSource)) return nullptr;
        // The network Prepare converts.
        HdMaterialNetworkSchema network = material.GetMaterialNetwork(TfToken("mtlx"));
        if (!network) network = material.GetMaterialNetwork(HdMaterialSchemaTokens->universalRenderContext);
        if (!network) return nullptr;
        prism::materialx::OrderedMaterialNetworkInterface net(materialPath, network.GetContainer(),
                                                              materialPrimDataSource);
        const TfToken terminalName = SurfaceTerminalName(net);
        if (terminalName.IsEmpty()) return nullptr;
        const auto terminal = net.GetTerminalConnection(terminalName);
        if (!terminal.first) return nullptr;
        const TfToken surface = terminal.second.upstreamNodeName;
        if (net.GetNodeType(surface) != TfToken("ND_gltf_pbr_surfaceshader")) return nullptr;
        auto connected = [&](const char* input) {
            return !net.GetNodeInputConnection(surface, TfToken(input)).empty();
        };
        // As the glTF loader decides it: emissive (whatever the strength),
        // and no volume thickness.
        bool emissive = connected("emissive");
        if (!emissive) {
            const VtValue value = net.GetNodeParameterValue(surface, TfToken("emissive"));
            emissive = value.IsHolding<GfVec3f>() && value.UncheckedGet<GfVec3f>() != GfVec3f(0.0f);
        }
        if (!emissive || connected("thickness")) return nullptr;
        const VtValue thickness = net.GetNodeParameterValue(surface, TfToken("thickness"));
        if (thickness.IsHolding<float>() && thickness.UncheckedGet<float>() != 0.0f) return nullptr;
        if (thickness.IsHolding<double>() && thickness.UncheckedGet<double>() != 0.0) return nullptr;
        return HdOverlayContainerDataSource::New(
            HdRetainedContainerDataSource::New(BackSurfaceField(), HdRetainedTypedSampledDataSource<bool>::New(true)),
            materialPrimDataSource);
    } catch (...) {
        return nullptr;
    }
}

SdfPath MaterialService::BackSurfaceVariantPath(const SdfPath& materialPath)
{
    static const TfToken name("prism:backSurface");
    return materialPath.IsPrimPath() ? materialPath.AppendProperty(name) : SdfPath();
}

std::vector<std::shared_ptr<prism::MaterialOutputs>> MaterialService::ResolveOutputs(
    const std::vector<Request>& requests, const std::vector<prism::MaterialOutputDesc>& outputs,
    const std::function<bool()>& cancelled)
{
    std::vector<std::shared_ptr<prism::MaterialOutputs>> results(requests.size());
    if (requests.empty() || outputs.empty() || !m_impl->context) return results;
    prism::load_profile::Scope profile("materials.outputs");
    profile.detail("materials=" + std::to_string(requests.size()) + " outputs=" + std::to_string(outputs.size()));
    prism::Progress* const progressModel =
        m_impl->materials.progress ? m_impl->materials.progress : prism::Progress::Current();
    prism::Logger const* const logger =
        m_impl->materials.logger ? m_impl->materials.logger : &prism::logging::Current();
    prism::logging::Bind logBinding(logger);
    m_impl->AwaitPrewarm();
    // The MDL configuration Prefetch finishes before its compiles.
    if (!m_impl->mdlPath.empty()) {
        m_impl->context->add_mdl_path(m_impl->mdlPath);
        m_impl->context->add_resource_path(m_impl->mdlPath);
    }
    m_impl->context->add_resource_path(Utf8(m_impl->CacheDir()));
    // The documents on this thread (data sources are read here only), then
    // the compiles on a bounded pool, as Prefetch's.
    std::vector<Impl::Prepared> documents(requests.size());
    // As a material's compile: a failure leaves this material without
    // values, never the process.
    auto fail = [&](size_t index, const char* reason) {
        results[index] = std::make_shared<prism::FailedMaterialOutputs>(outputs, reason);
    };
    for (size_t i = 0; i < requests.size(); ++i) {
        if (cancelled && cancelled()) return results;
        try {
            documents[i] = m_impl->Prepare(requests[i].dataSource, requests[i].path, false, false, true);
            if (!documents[i].valid || documents[i].mtlxPath.empty()) fail(i, "the material has no document");
        } catch (const std::exception& error) {
            fail(i, error.what());
        }
    }
    const unsigned workers = std::max(1u, std::min<unsigned>(m_impl->materialWorkers, unsigned(requests.size())));
    std::atomic<size_t> next{0};
    auto work = [&] {
        prism::progress::Bind workerProgress(progressModel);
        prism::logging::Bind workerLog(logger);
        for (;;) {
            if (cancelled && cancelled()) break;
            const size_t index = next.fetch_add(1);
            if (index >= documents.size()) break;
            if (results[index]) continue;
            const Impl::Prepared& document = documents[index];
            try {
                prism::logging::ProblemScope problemScope(document.path.GetString());
                results[index] = MDLMaterial::CompileOutputs(
                    Utf8(document.mtlxPath), *m_impl->context, m_impl->libraries, m_impl->mdlPath,
                    m_impl->materials, document.materialName, outputs, document.path.GetString());
            } catch (const std::exception& error) {
                fail(index, error.what());
            }
        }
    };
    // Compiles recurse with the graph: workers get a main thread's stack.
    std::vector<prism::SizedThread> pool;
    for (unsigned i = 1; i < workers; ++i) pool.emplace_back(work);
    work();
    for (prism::SizedThread& worker : pool) worker.join();
    return results;
}

void MaterialService::SetResourceRevision(uint64_t revision)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->resourceRevision == revision) return;
    m_impl->resourceRevision = revision;
    m_impl->pathCache.clear();
}

void MaterialService::SetCompileMode(prism::MaterialOptions::CompileMode mode)
{
    m_impl->foldParameters = mode != prism::MaterialOptions::CompileMode::Class;
    m_impl->shareClasses = mode == prism::MaterialOptions::CompileMode::Shared;
}

void MaterialService::SetPromoteEdits(bool promote)
{
    m_impl->promoteEdits = promote;
}

std::vector<SdfPath> MaterialService::PromotedMaterials() const
{
    if (!m_impl->foldParameters) return {};
    std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
    const auto found = gEditedMaterials.find(m_impl->associationScope);
    if (found == gEditedMaterials.end()) return {};
    return {found->second.promoted.begin(), found->second.promoted.end()};
}

void MaterialService::SetRefold(const std::vector<SdfPath>& paths)
{
    m_impl->refold.insert(paths.begin(), paths.end());
}

void MaterialService::CommitRefold()
{
    std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
    const auto found = gEditedMaterials.find(m_impl->associationScope);
    if (found == gEditedMaterials.end()) return;
    for (const SdfPath& path : m_impl->refold) {
        found->second.promoted.erase(path);
        found->second.values.erase(path);
    }
}

void MaterialService::SetParallelTexturePreparation(bool parallel)
{
    m_impl->parallelTexturePreparation = parallel;
}

void MaterialService::Invalidate(const SdfPath& path, bool subtree)
{
    InvalidateResources(path, subtree);
}

void MaterialService::InvalidateAssociations(const SdfPath& path, bool subtree)
{
    {
        std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
        if (path.IsEmpty()) {
            ++gAssociationReloadGenerations[m_impl->associationScope];
            gAssociationGenerations[m_impl->associationScope].clear();
        } else if (subtree) {
            // Capture registers every material path before releasing the
            // owner thread, so this also cancels matching in-flight work.
            for (auto& [cachedPath, generation] :
                 gAssociationGenerations[m_impl->associationScope])
                if (cachedPath.HasPrefix(path)) ++generation;
        } else {
            ++gAssociationGenerations[m_impl->associationScope][path];
        }
    }
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (path.IsEmpty()) {
        m_impl->pathCache.clear();
        return;
    }
    for (auto it = m_impl->pathCache.begin(); it != m_impl->pathCache.end();) {
        const bool match = subtree ? it->first.HasPrefix(path) : it->first == path;
        if (match) it = m_impl->pathCache.erase(it);
        else ++it;
    }
}

void MaterialService::InvalidateResources(const SdfPath& path, bool subtree)
{
    InvalidateAssociations(path, subtree);
    // Exact entries are immutable content records. A recaptured graph and its
    // resource stamps must match before reuse, so a dirty association does not
    // destroy useful content shared by another path.
}

std::vector<SdfPath> MaterialService::ReloadResource(const std::string& resolvedPath)
{
    const auto key = ResourcePathKey(Utf8Path(resolvedPath));
    std::vector<SdfPath> affected;
    {
        std::lock_guard lock(m_impl->mutex);
        const auto found = m_impl->resourceDependents.find(key);
        if (found != m_impl->resourceDependents.end())
            affected.assign(found->second.begin(), found->second.end());
    }
    // Advance source identity before the next capture. Old snapshots retain
    // their immutable prepared resources and argument blocks.
    prism::TextureService::Acquire()->invalidate(Utf8Path(resolvedPath));
    std::sort(affected.begin(), affected.end());
    for (const auto& path : affected) InvalidateAssociations(path);
    return affected;
}

std::string MaterialService::ResourceKey(const std::string& path)
{
    return ResourcePathKey(Utf8Path(path));
}

uint64_t MaterialService::ResourceGeneration() const
{
    std::lock_guard lock(m_impl->mutex);
    return m_impl->resourceGeneration;
}

std::vector<std::string> MaterialService::MemoryResources(uint64_t* generation) const
{
    std::vector<std::string> result;
    std::lock_guard lock(m_impl->mutex);
    if (generation) *generation = m_impl->resourceGeneration;
    result.reserve(m_impl->memoryResourceKeys.size());
    for (const auto& key : m_impl->memoryResourceKeys)
        if (auto found = m_impl->resourceSourcePaths.find(key); found != m_impl->resourceSourcePaths.end())
            result.push_back(Utf8Generic(found->second));
    return result;
}

void MaterialService::InheritResourceDependencies(const MaterialService& previous)
{
    if (&previous == this) return;
    std::vector<std::pair<SdfPath, std::unordered_set<std::string>>> inherited;
    std::unordered_map<std::string, std::filesystem::path> sources;
    std::unordered_set<std::string> memoryKeys;
    {
        std::lock_guard lock(previous.m_impl->mutex);
        inherited.assign(previous.m_impl->pathDependencies.begin(),
                         previous.m_impl->pathDependencies.end());
        sources = previous.m_impl->resourceSourcePaths;
        memoryKeys = previous.m_impl->memoryResourceKeys;
    }
    std::lock_guard lock(m_impl->mutex);
    ++m_impl->resourceGeneration;
    for (auto& [path, keys] : inherited) {
        if (m_impl->pathDependencies.contains(path)) continue;
        for (const auto& key : keys) {
            m_impl->resourceDependents[key].insert(path);
            if (auto found = sources.find(key); found != sources.end())
                m_impl->resourceSourcePaths.emplace(key, found->second);
            if (memoryKeys.contains(key)) m_impl->memoryResourceKeys.insert(key);
        }
        m_impl->pathDependencies.emplace(path, std::move(keys));
    }
}

void MaterialService::InvalidateAll()
{
    std::vector<std::filesystem::path> resources;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        m_impl->pathCache.clear();
        resources.reserve(m_impl->resourceDependents.size());
        for (const auto& [resource, paths] : m_impl->resourceDependents) {
            const auto actual=m_impl->resourceSourcePaths.find(resource);
            resources.push_back(actual==m_impl->resourceSourcePaths.end()
                ? Utf8Path(resource) : actual->second);
        }
    }
    const auto textures = prism::TextureService::Acquire();
    for (const auto& resource : resources) {
        try { textures->invalidate(resource); }
        catch (const std::exception& error) {
            TF_WARN("Material resource invalidation failed for '%s': %s",
                    Utf8(resource).c_str(), error.what());
        }
    }
    {
        std::lock_guard lock(m_impl->volumeMutex);
        m_impl->volumeShaders.clear();
    }
    std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
    gEarlyCacheReloadGeneration.fetch_add(1, std::memory_order_acq_rel);
    ++gAssociationReloadGenerations[m_impl->associationScope];
    gAssociationGenerations[m_impl->associationScope].clear();
    gEarlyMaterialCache.clear();
    gConversionArtifacts.clear();
    prism::materialx::CompatibleTemplateRegistry::Shared().clear();
    prism::materialx::CapturedMaterialRegistry::Shared().clear();
}

MaterialService::MaterialStats MaterialService::GetStats() const
{
    MaterialStats result;
    {
        std::lock_guard lock(gMaterialCacheMutex);
        result.cacheEvictions = gCacheEvictions;
        for (const auto& [key, entry] : gMaterialCache) {
            result.cacheAccountedBytes += entry.bytes;
            if (entry.material.use_count() == 1) result.unusedCacheBytes += entry.bytes;
        }
    }
    result.preparationPeakReservedBytes = prism::PreparationAdmission::Shared().peakReservedBytes();
    result.requests = m_impl->requests.load();
    result.pathCacheHits = m_impl->pathCacheHits.load();
    result.contentCacheHits = m_impl->contentCacheHits.load();
    result.earlyCacheHits = m_impl->earlyCacheHits.load();
    result.conversionCalls = m_impl->conversionCalls.load();
    result.compilations = m_impl->compilations.load();
    result.foldedCompilations = m_impl->foldedCompilations.load();
    result.nativeJits = m_impl->nativeJits.load();
    result.sdkTranslationCalls = m_impl->sdkTranslationCalls.load();
    result.programCacheHits = m_impl->programCacheHits.load();
    result.bindingCreations = m_impl->bindingCreations.load();
    result.fallbackTranslations = m_impl->fallbackTranslations.load();
    result.persistentGenerationCacheHits =
        m_impl->persistentGenerationCacheHits.load();
    result.generationCalls = m_impl->generationCalls.load();
    result.templateCacheHits = m_impl->templateCacheHits.load();
    result.sdkTextureFallbacks = m_impl->sdkTextureFallbacks.load();
    result.customTextureTargets = m_impl->customTextureTargets.load();
    result.jobs = m_impl->jobs.load();
    result.failures = m_impl->failures.load();
    result.textureBytes = m_impl->textureBytes.load();
    result.conversionSeconds = m_impl->conversionNanoseconds.load() / 1.0e9;
    result.compilationSeconds = m_impl->compilationNanoseconds.load() / 1.0e9;
    result.generationSeconds = m_impl->generationNanoseconds.load() / 1.0e9;
    result.classCompilationSeconds =
        m_impl->classCompilationNanoseconds.load() / 1.0e9;
    result.nativeJitSeconds = m_impl->nativeJitNanoseconds.load() / 1.0e9;
    result.programWaitSeconds = m_impl->programWaitNanoseconds.load() / 1.0e9;
    result.resourceReadSeconds = m_impl->resourceNanoseconds.load() / 1.0e9;
    result.batchWallSeconds = m_impl->batchWallNanoseconds.load() / 1.0e9;
    result.workerCpuSeconds = m_impl->workerCpuNanoseconds.load() / 1.0e9;
    const auto prewarm = m_impl->FindPrewarm();
    if (prewarm.valid() &&
        prewarm.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        result.prewarmSeconds = prewarm.get().seconds;
    result.prewarmWaitSeconds = m_impl->prewarmWaitNanoseconds.load() / 1.0e9;
    result.prewarmJobs = gPrewarmJobs.load();
    return result;
}

} // namespace prism::materials
