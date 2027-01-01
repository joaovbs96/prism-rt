// The textures of a material network: materialized into the material cache
// for the conversion (ResolveTextureAssets), or collected for Prefetch's
// parallel texture preparation (CollectTextureWork).
#include "material_service_impl.h"

namespace prism::materials {
using namespace service_detail;

namespace {

// RenderMan's own texture format (.tex files starting 0xFACE) cannot be
// read: an image of the same name in another format, next to it or in a
// sibling directory, stands in for it. Empty when none is needed or found.
std::string ReadableImageSubstitute(const std::string& path)
{
    const std::filesystem::path source = Utf8Path(path);
    std::ifstream file(source, std::ios::binary);
    unsigned char magic[2] = {0, 0};
    if (!file.read(reinterpret_cast<char*>(magic), 2) || magic[0] != 0xce || magic[1] != 0xfa) return {};
    const std::string stem = Utf8(source.stem());
    static const char* const extensions[] = {".exr", ".tx", ".tif", ".tiff", ".png", ".jpg", ".hdr"};
    std::vector<std::filesystem::path> directories{source.parent_path()};
    std::error_code error;
    for (auto const& entry : std::filesystem::directory_iterator(source.parent_path().parent_path(), error))
        if (entry.is_directory(error) && entry.path() != source.parent_path()) directories.push_back(entry.path());
    for (auto const& directory : directories)
        for (const char* extension : extensions) {
            const auto candidate = directory / Utf8Path(stem + extension);
            if (std::filesystem::is_regular_file(candidate, error)) return Utf8(candidate);
        }
    return {};
}

// The parameters ResolveTextureAssets materializes: image nodes' file (or
// filename) and any other asset-valued input, such as triplanarprojection's
// filex, filey and filez (left as authored, a relative path fails the MDL
// module: C293 "strict relative file paths ... are not supported").
bool IsTextureParameter(TfToken const& name, VtValue const& value)
{
    return name == TfToken("file") || name == TfToken("filename") || value.IsHolding<SdfAssetPath>();
}

// What became of a node's texture file.
enum class TextureFile { None, Image, Tiles, Dropped };

// UsdUVTexture's wrap modes as the MaterialX image node of its definition takes
// them:
// - "repeat" is "periodic".
// - "black" is "constant", which gives the node's default outside [0, 1]: black
//   with an alpha of 0, before the scale and bias. UsdUVTexture's fallback is
//   that default, and stays where the file is missing. UDIM tiles are read
//   outside [0, 1]: they clamp within each tile, and no tile gives the same black.
// - "useMetadata" is left out, as if it were not authored.
void ConvertWrapModes(HdMaterialNetworkInterface& net, const TfToken& node, TextureFile file)
{
    static const TfToken fallback("fallback");
    bool black = false;
    for (const TfToken& param : {TfToken("wrapS"), TfToken("wrapT")}) {
        HdMaterialNetworkInterface::NodeParamData wrap = net.GetNodeParameterData(node, param);
        const bool token = wrap.value.IsHolding<TfToken>();
        if (!token && !wrap.value.IsHolding<std::string>()) continue;
        std::string mode = token ? wrap.value.UncheckedGet<TfToken>().GetString() : wrap.value.UncheckedGet<std::string>();
        if (mode == "useMetadata") {
            net.DeleteNodeParameter(node, param);
            continue;
        }
        if (mode == "repeat") mode = "periodic";
        else if (mode == "black") {
            mode = file == TextureFile::Tiles ? "clamp" : "constant";
            black = true;
        } else continue;
        wrap.value = token ? VtValue(TfToken(mode)) : VtValue(mode);
        net.SetNodeParameterData(node, param, wrap);
    }
    if (!black || file != TextureFile::Image) return;
    if (!net.GetNodeInputConnection(node, fallback).empty()) net.DeleteNodeInputConnection(node, fallback);
    HdMaterialNetworkInterface::NodeParamData zero;
    zero.value = GfVec4f(0.0f);
    zero.typeName = TfToken("color4f");
    net.SetNodeParameterData(node, fallback, zero);
}

} // namespace

namespace service_detail {

std::string ResolveTextureAssets(HdMaterialNetworkInterface& net,
                                 const std::filesystem::path& cacheDir,
                                 const ArResolverContext& resolverContext,
                                 const std::string& sourceVersion,
                                 uint64_t* bytesRead,
                                 bool* dropped)
{
    ArResolver& resolver = ArGetResolver();
    std::string dependencyFingerprint;
    for (const TfToken& node : net.GetNodeNames()) {
        // A connected input must be represented by the connection alone.
        // Keeping the authored/default value alongside its connection creates
        // invalid MaterialX with two bindings for one input.
        for (const TfToken& input : net.GetNodeInputConnectionNames(node)) {
            if (!net.GetNodeInputConnection(node, input).empty())
                net.DeleteNodeParameter(node, input);
        }
        const TfTokenVector params = net.GetAuthoredNodeParameterNames(node);
        TextureFile textureFile = TextureFile::None;
        for (const TfToken& param : params) {
            HdMaterialNetworkInterface::NodeParamData data =
                net.GetNodeParameterData(node, param);
            if (!IsTextureParameter(param, data.value)) continue;
            std::string authored;
            std::string preResolved;
            if (data.value.IsHolding<SdfAssetPath>()) {
                const SdfAssetPath& asset = data.value.UncheckedGet<SdfAssetPath>();
                authored = asset.GetAssetPath();
                preResolved = asset.GetResolvedPath();
            } else if (data.value.IsHolding<std::string>()) {
                authored = data.value.UncheckedGet<std::string>();
            }
            if (authored.empty()) continue;

            std::string extension = Utf8(Utf8Path(authored).extension());
            if (extension.empty()) extension = ".bin";
            if (authored.find("<UDIM>") != std::string::npos ||
                preResolved.find("<UDIM>") != std::string::npos) {
                textureFile = TextureFile::Tiles;
                bool udimFailed = false;
                try {
                    auto family = prism::materialx::PrepareMaterialUdimResource(
                        authored, preResolved, resolverContext, sourceVersion,
                        cacheDir, extension);
                    if (!family.mdlPath.empty()) {
                        if (bytesRead) *bytesRead += family.bytesRead;
                        for (const auto& tile : family.tiles) {
                            dependencyFingerprint += tile->fingerprint;
                            dependencyFingerprint += std::to_string(tile->sourceBytes);
                        }
                        data.value = family.mdlPath.substr(1);
                        data.typeName = TfToken("asset");
                        net.SetNodeParameterData(node, param, data);
                        continue;
                    }
                } catch (const std::exception& error) {
                    TF_WARN("[Hydra Material] Cannot materialize UDIM texture '%s': %s",
                            authored.c_str(), error.what());
                    prism::logging::ReportProblem(authored, std::string("cannot read the UDIM tiles: ") + error.what());
                    udimFailed = true;
                }
                // A file-system pattern without tiles (an optional texture
                // package not installed) would fail the whole MDL module:
                // drop the texture so the image node uses its default. Other
                // patterns keep the authored token for the stock SDK path
                // when a custom resolver cannot enumerate a tile family.
                if (preResolved.empty() || Utf8Path(preResolved).is_absolute()) {
                    // Once per renderer (the calling thread's logger).
                    if (prism::logging::Current().once("udim tiles\n" + authored))
                        TF_WARN("[Hydra Material] No UDIM tiles found for '%s'; the texture is skipped",
                                authored.c_str());
                    // Normal without strict mode (an optional texture pack that is not
                    // installed); a problem of the material under it.
                    if (!udimFailed)
                        prism::logging::ReportProblem(authored, "no UDIM tiles found; the texture is skipped", true);
                    *dropped = true;
                    textureFile = TextureFile::Dropped;
                    data.value = std::string();
                    data.typeName = TfToken("asset");
                    net.SetNodeParameterData(node, param, data);
                }
                continue;
            }

            ArResolvedPath resolved = !preResolved.empty()
                ? ArResolvedPath(preResolved) : resolver.Resolve(authored);
            // A file that cannot be found or read is dropped, as the UDIM case above: MDL fails a
            // module whose texture path does not resolve (C298, on every device), while MaterialX's
            // image nodes return their default for an invalid texture. Strict mode still fails on
            // the reported problem.
            auto dropTexture = [&] {
                *dropped = true;
                textureFile = TextureFile::Dropped;
                data.value = std::string();
                data.typeName = TfToken("asset");
                net.SetNodeParameterData(node, param, data);
            };
            if (resolved.empty()) {
                TF_WARN("[Hydra Material] Could not resolve texture '%s' on node %s; the image node uses its default",
                        authored.c_str(), node.GetText());
                prism::logging::ReportProblem(authored, std::string("texture file not found (node ") +
                                                            node.GetText() + ")");
                dropTexture();
                continue;
            }
            if (auto substitute = ReadableImageSubstitute(resolved.GetPathString()); !substitute.empty()) {
                TF_WARN("[Hydra Material] '%s' is a RenderMan texture, which cannot be read; using '%s'",
                        resolved.GetPathString().c_str(), substitute.c_str());
                resolved = ArResolvedPath(substitute);
                extension = Utf8(Utf8Path(substitute).extension());
            }
            prism::materialx::MaterialResourceResult preparedResource;
            try {
                preparedResource = prism::materialx::PrepareMaterialResource(
                    resolved, resolverContext, sourceVersion, cacheDir, extension);
            } catch (const std::exception& error) {
                TF_WARN("[Hydra Material] Cannot materialize texture '%s': %s; the image node uses its default",
                        resolved.GetPathString().c_str(), error.what());
                prism::logging::ReportProblem(authored, std::string("cannot read the file: ") + error.what());
                dropTexture();
                continue;
            }
            if (!preparedResource.resource) continue;
            if (bytesRead) *bytesRead += preparedResource.bytesRead;
            dependencyFingerprint += preparedResource.resource->fingerprint;
            dependencyFingerprint += std::to_string(
                preparedResource.resource->sourceBytes);
            // Keep resource URIs relative to the generated .mtlx file. The
            // MDL SDK rejects Windows drive prefixes in resource literals;
            // MaterialCompiler registers this document's directory as a
            // resource search path before compilation.
            // A texture served from memory sits in the cache directory's
            // session folder (cache::SessionDirectory): keep that folder.
            const std::filesystem::path& artifact = preparedResource.resource->path;
            const std::string published = prism::cache::InSessionDirectory(artifact)
                ? Utf8Generic(artifact.parent_path().filename() / artifact.filename())
                : Utf8(artifact.filename());
            data.value = published;
            // Problems the MDL compiler reports name the published copy.
            prism::logging::Current().aliasFile(published, authored);
            data.typeName = TfToken("asset");
            net.SetNodeParameterData(node, param, data);
            textureFile = TextureFile::Image;
        }
        if (prism::materialx::IsPreviewTextureType(net.GetNodeType(node))) ConvertWrapModes(net, node, textureFile);
    }
    return dependencyFingerprint;
}

namespace {

// The nodes the network's terminals read. The occlusion of these surfaces is
// an input without effect, so what only it reads is left out.
std::unordered_set<TfToken, TfToken::HashFunctor> ReadNodes(const NetworkSnapshot& network)
{
    static const TfToken occlusion("occlusion");
    static const std::array<TfToken, 3> surfaces{TfToken("UsdPreviewSurface"),
        TfToken("ND_UsdPreviewSurface_surfaceshader"), TfToken("ND_gltf_pbr_surfaceshader")};
    std::unordered_set<TfToken, TfToken::HashFunctor> read;
    std::vector<TfToken> pending;
    for (const auto& terminal : network.terminals) pending.push_back(terminal.second.upstreamNodeName);
    while (!pending.empty()) {
        const TfToken name = pending.back();
        pending.pop_back();
        if (!read.insert(name).second) continue;
        for (const auto& node : network.nodes) {
            if (node.name != name) continue;
            const bool surface = std::find(surfaces.begin(), surfaces.end(), node.type) != surfaces.end();
            for (const auto& connection : node.connections)
                if (!surface || connection.input != occlusion)
                    for (const auto& upstream : connection.connections) pending.push_back(upstream.upstreamNodeName);
        }
    }
    return read;
}

} // namespace

void CollectTextureWork(const NetworkSnapshot& network,
                        const ArResolverContext& resolverContext,
                        const std::string& sourceVersion,
                        std::unordered_set<std::string>* seen,
                        std::vector<TextureWork>* result)
{
    const auto read = ReadNodes(network);
    const auto cutouts = prism::materialx::CutoutFiles(network);
    for (const auto& node : network.nodes) {
        for (const auto& parameter : node.parameters) {
            if (!IsTextureParameter(parameter.name, parameter.data.value)) continue;
            // Conversion drops a value whose input is connected.
            if (std::any_of(node.connections.begin(), node.connections.end(),
                    [&](const auto& connection) {
                        return connection.input == parameter.name &&
                            !connection.connections.empty();
                    })) continue;
            TextureWork work;
            const VtValue& value = parameter.data.value;
            if (value.IsHolding<SdfAssetPath>()) {
                work.authored = value.UncheckedGet<SdfAssetPath>().GetAssetPath();
                work.preResolved = value.UncheckedGet<SdfAssetPath>().GetResolvedPath();
            } else if (value.IsHolding<std::string>()) {
                work.authored = value.UncheckedGet<std::string>();
            }
            // UDIM families are materialized tile by tile elsewhere.
            if (work.authored.empty() ||
                work.authored.find("<UDIM>") != std::string::npos ||
                work.preResolved.find("<UDIM>") != std::string::npos) continue;
            work.extension = Utf8(Utf8Path(work.authored).extension());
            if (work.extension.empty()) work.extension = ".bin";
            work.resolverContext = resolverContext;
            work.sourceVersion = sourceVersion;
            work.unread = !read.contains(node.name);
            work.cutout = cutouts.contains(prism::materialx::CapturedFile(value));
            const std::string type = node.type.GetString();
            // As MDLGenerator::predecodeSrgbImages: colour image nodes, and
            // UsdUVTextures whose r, g, b outputs nothing reads.
            auto readsChannel = [&] {
                for (const auto& other : network.nodes)
                    for (const auto& connection : other.connections)
                        for (const auto& upstream : connection.connections)
                            if (upstream.upstreamNodeName == node.name &&
                                (upstream.upstreamOutputName == TfToken("r") ||
                                 upstream.upstreamOutputName == TfToken("g") ||
                                 upstream.upstreamOutputName == TfToken("b")))
                                return true;
                return false;
            };
            work.srgb = parameter.data.colorSpace == TfToken("srgb_texture") &&
                (type.ends_with("_color3") || type.ends_with("_color4") ||
                 type.starts_with("ND_gltf_image_color") ||
                 (prism::materialx::IsPreviewTextureType(node.type) && !readsChannel()));
            const std::string identity = work.authored + "\n" + work.preResolved + "\n" +
                resolverContext.GetDebugString() + "\n" + sourceVersion + "\n" + work.extension +
                (work.srgb ? "\nsrgb" : "") + (work.cutout ? "\ncutout" : "") + (work.unread ? "\nunread" : "");
            if (seen->insert(identity).second) result->push_back(std::move(work));
        }
    }
}

} // namespace service_detail
} // namespace prism::materials
