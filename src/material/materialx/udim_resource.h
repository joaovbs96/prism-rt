#pragma once

#include "material_udim.h"
#include "resolved_resource.h"
#include "cache/cache.h"
#include "cache/cache_formats.h"
#include "renderer/logger.h"
#include <pxr/usd/usdShade/udimUtils.h>
#include <tbb/parallel_for.h>
#include <atomic>
#include <charconv>

namespace prism::materialx {

struct UdimSourceTile {
    int tile = 0;
    PXR_NS::ArResolvedPath resolved;
};

inline std::vector<UdimSourceTile> ResolveUdimSourceTiles(
    const std::string& authored, const std::string& resolvedPattern,
    const PXR_NS::ArResolverContext& resolverContext)
{
    std::vector<UdimSourceTile> result;
    auto append = [&](int tile, const std::string& path) {
        if (tile < 1001 || path.empty()) return;
        result.push_back({tile, PXR_NS::ArResolvedPath(path)});
    };
    const std::string pattern = !resolvedPattern.empty() ? resolvedPattern : authored;
    const auto token = pattern.find("<UDIM>");
    if (token != std::string::npos) {
        for (auto const& [tile, file] : FindUdimFiles(pattern)) append(tile, Utf8(file));
    }
    if (result.empty()) {
        PXR_NS::ArResolverContextBinder binder(resolverContext);
        for (const auto& [path, tileText] :
             PXR_NS::UsdShadeUdimUtils::ResolveUdimTilePaths(authored, {})) {
            int tile = 0;
            const auto parsed = std::from_chars(tileText.data(),
                tileText.data() + tileText.size(), tile);
            if (parsed.ec == std::errc{}) append(tile, path);
        }
        if (!result.empty()) {
            // Once per renderer (the calling thread's logger).
            prism::logging::Current().warnOnce("materials", "udim enumeration",
                "[MaterialX] UDIM custom-resolver enumeration is limited by stock USD to tiles "
                "1001-1100; keeping this resource out of compatible-template reuse.");
            // A partial family would silently discard higher tiles supported
            // by the MDL SDK. Preserve the authored pattern for stock fallback.
            return {};
        }
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a.tile < b.tile;
    });
    result.erase(std::unique(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a.tile == b.tile;
    }), result.end());
    return result;
}

inline MaterialUdimResult PrepareMaterialUdimResource(
    const std::string& authored, const std::string& resolvedPattern,
    const PXR_NS::ArResolverContext& resolverContext,
    const std::string& sourceVersion, const std::filesystem::path& cacheDir,
    std::string extension)
{
    MaterialUdimResult result;
    const auto sources = ResolveUdimSourceTiles(authored, resolvedPattern, resolverContext);
    if (sources.empty()) return result;
    if (extension.empty()) extension = ".bin";
    // Tiles are independent files: read, hash and publish them in parallel.
    // Results stay in tile order, so the family digest and the tile list are
    // those of a serial walk; PrepareMaterialResource is single-flight per
    // source and the publication below locks each destination.
    std::vector<MaterialResourceResult> materialized(sources.size());
    std::atomic<bool> failed{false};
    tbb::parallel_for(size_t(0), sources.size(), [&](size_t i) {
        if (failed.load(std::memory_order_relaxed)) return;
        try {
            materialized[i] = PrepareMaterialResource(sources[i].resolved, resolverContext,
                sourceVersion, cacheDir, extension);
        } catch (...) {
            // Rethrown below for the first failing tile in order.
        }
        if (!materialized[i].resource) failed = true;
    });
    std::vector<std::pair<int, std::shared_ptr<const ResolvedMaterialResource>>> prepared;
    for (size_t i = 0; i < sources.size(); ++i) {
        if (!materialized[i].resource) {
            // Same outcome as the serial walk: rethrow that tile's failure.
            auto tile = PrepareMaterialResource(sources[i].resolved, resolverContext,
                sourceVersion, cacheDir, extension);
            if (!tile.resource) return {};
            materialized[i] = std::move(tile);
        }
        result.bytesRead += materialized[i].bytesRead;
        prepared.emplace_back(sources[i].tile, std::move(materialized[i].resource));
    }
    auto published = PublishMaterialUdim(std::move(prepared), cacheDir);
    result.mdlPath = std::move(published.mdlPath);
    result.tiles = std::move(published.tiles);
    if (result.mdlPath.empty()) return {};
    return result;
}

} // namespace prism::materialx
