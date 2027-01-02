#pragma once

// UDIM families published into the material cache: tiles that already are
// content-addressed material resources, under one name with their tile numbers.
// Independent of the resolver the tiles are read through (udim_resource.h: USD's).

#include "material_resource.h"
#include "cache/store.h"

#include <tbb/parallel_for.h>

#include <charconv>
#include <string_view>

namespace prism::materialx {

// The files of a pattern with <UDIM> in its file name, by tile.
inline std::vector<std::pair<int, std::filesystem::path>> FindUdimFiles(const std::string& pattern)
{
    std::vector<std::pair<int, std::filesystem::path>> result;
    const std::filesystem::path path = Utf8Path(pattern);
    const std::string name = Utf8(path.filename());
    const auto token = name.find("<UDIM>");
    std::error_code error;
    if (token == std::string::npos || !std::filesystem::is_directory(path.parent_path(), error)) return result;
    const std::string prefix = name.substr(0, token);
    const std::string suffix = name.substr(token + 6);
    for (const auto& entry : std::filesystem::directory_iterator(path.parent_path(), error)) {
        if (error || !entry.is_regular_file()) continue;
        const std::string candidate = Utf8(entry.path().filename());
        if (!candidate.starts_with(prefix) || !candidate.ends_with(suffix) ||
            candidate.size() <= prefix.size() + suffix.size()) continue;
        const auto digits = std::string_view(candidate).substr(prefix.size(),
            candidate.size() - prefix.size() - suffix.size());
        int tile = 0;
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), tile);
        if (parsed.ec == std::errc{} && parsed.ptr == digits.data() + digits.size() && tile >= 1001)
            result.emplace_back(tile, entry.path());
    }
    std::sort(result.begin(), result.end());
    return result;
}

struct MaterialUdimResult {
    std::string mdlPath;
    std::vector<std::shared_ptr<const ResolvedMaterialResource>> tiles;
    uint64_t bytesRead = 0;
};

inline bool SameMaterialResourceFile(const std::filesystem::path& a,
                                     const std::filesystem::path& b)
{
    std::error_code error;
    const auto size = std::filesystem::file_size(a, error);
    if (error || std::filesystem::file_size(b, error) != size || error) return false;
    std::ifstream left(a, std::ios::binary), right(b, std::ios::binary);
    std::array<char, 64 * 1024> l{}, r{};
    while (left && right) {
        left.read(l.data(), l.size()); right.read(r.data(), r.size());
        if (left.gcount() != right.gcount() ||
            std::memcmp(l.data(), r.data(), static_cast<size_t>(left.gcount())) != 0)
            return false;
    }
    return left.eof() && right.eof();
}

// `prepared`: published tiles in tile order. No mdlPath: not published.
inline MaterialUdimResult PublishMaterialUdim(
    std::vector<std::pair<int, std::shared_ptr<const ResolvedMaterialResource>>> prepared,
    const std::filesystem::path& cacheDir)
{
    MaterialUdimResult result;
    if (prepared.empty()) return result;
    std::string family = "PrismMaterialUdim-v1\n";
    for (auto const& [tile, resource] : prepared)
        family += std::to_string(tile) + ":" + resource->fingerprint + "\n";
    const std::string digest = OIIO::SHA1::digest(family.data(), family.size());
    // The tiles' content decides the extension (see ImageExtensionFor).
    const std::string extension = Utf8(prepared.front().second->path.extension());
    // Tiles a resolver serves from memory: the family goes beside them, in the
    // process's session folder.
    const bool ephemeral = std::any_of(prepared.begin(), prepared.end(),
        [](auto const& tile) { return prism::cache::InSessionDirectory(tile.second->path); });
    const std::filesystem::path familyDir = ephemeral ? prism::cache::SessionDirectory(cacheDir) : cacheDir;
    const std::string familyPrefix = ephemeral ? Utf8Generic(familyDir.filename()) + "/" : std::string();
    const auto textures = prism::TextureService::Acquire();
    std::vector<uint8_t> published(prepared.size(), 0);
    tbb::parallel_for(size_t(0), prepared.size(), [&](size_t i) {
        const auto& [tile, resource] = prepared[i];
        const auto destination = familyDir /
            Utf8Path(digest + "." + std::to_string(tile) + extension);
        resource_detail::PublicationLock lock(destination);
        // Listed before it is looked at, so that no trim removes a tile found
        // here before it is used (src/cache/store.h).
        if (!ephemeral) prism::cache::MarkUsed(destination);
        std::error_code error;
        bool verified = false;
        if (std::filesystem::exists(destination, error) && !error) {
            const auto stamp = textures->sourceIdentity(destination);
            auto& registry = resource_detail::GetRegistry();
            std::lock_guard registryLock(registry.mutex);
            const auto found = registry.verifiedPublications.find(stamp);
            verified = found != registry.verifiedPublications.end() &&
                found->second == resource->fingerprint;
        }
        // A tile an earlier process published and recorded, unchanged since.
        // PRISM_CACHE_FORMAT(materials.udim-record) begin
        const std::string recordIdentity = "udim-tile" + prism::cache::format::Tag(prism::cache::format::kMaterials) +
            "\n" + Utf8Generic(destination) + "\n" + resource->fingerprint;
        // PRISM_CACHE_FORMAT(materials.udim-record) end
        if (!verified && std::filesystem::exists(destination, error)) {
            fingerprint_records::Record record;
            verified = fingerprint_records::Read(cacheDir, recordIdentity, &record) &&
                record.fingerprint == resource->fingerprint &&
                record.artifactStamp == fingerprint_records::FileStamp(destination);
        }
        if (verified) {
            // Same process/version already verified this immutable family tile.
        } else if (std::filesystem::exists(destination, error)) {
            if (error || !SameMaterialResourceFile(resource->path, destination)) return;
        } else {
            // The source is already an immutable, verified publication. Copy
            // through a sibling temporary and validate by size/content.
            // Not "<digest>.<tile>.<extension>.tmp": a trim takes the tile's number for the id of a process.
            const auto temporary = prism::cache::TemporaryPath(destination);
            const auto tileBytes = std::filesystem::file_size(resource->path, error);
            auto ticket = prism::cache::BeginListedWrite(destination, error ? 0 : tileBytes,
                                                         prism::cache::WriteClass::Required);
            if (!ticket.write()) return;
            std::filesystem::copy_file(resource->path, temporary,
                std::filesystem::copy_options::overwrite_existing, error);
            if (error) return;
            std::filesystem::rename(temporary, destination, error);
            if (error && !std::filesystem::exists(destination)) return;
            if (!error) ticket.Written(tileBytes);
            std::filesystem::remove(temporary, error);
        }
        textures->registerTrustedSource(destination,
            {"sha1", "1", resource->fingerprint});
        if (!verified && !ephemeral)
            fingerprint_records::Write(cacheDir, recordIdentity, {resource->fingerprint,
                Utf8(destination.filename()), fingerprint_records::FileStamp(destination)});
        {
            const auto stamp = textures->sourceIdentity(destination);
            auto& registry = resource_detail::GetRegistry();
            std::lock_guard registryLock(registry.mutex);
            registry.verifiedPublications[stamp] = resource->fingerprint;
            while (registry.verifiedPublications.size() > 4096)
                registry.verifiedPublications.erase(
                    registry.verifiedPublications.begin());
        }
        published[i] = 1;
    });
    for (size_t i = 0; i < prepared.size(); ++i) {
        if (!published[i]) return {};
        result.tiles.push_back(prepared[i].second);
    }
    result.mdlPath = "/" + familyPrefix + digest + ".<UDIM>" + extension;
    return result;
}

} // namespace prism::materialx
