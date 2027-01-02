#pragma once

// A light's texture (a dome's lat-long map, a rect light's image) as a file the
// texture service can read, for both USD loaders.

#include "resolved_resource.h"

#include "cache/cache.h"

#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/usd/ar/resolvedPath.h>
#include <pxr/usd/sdf/assetPath.h>

#include <filesystem>
#include <string>

namespace prism::materialx {

// The asset's resolved path when it is a file on disk. Otherwise (a texture
// inside a package, or one a resolver plugin serves from memory) the bytes are
// read through the resolver, in `resolverContext`, and published into the
// material cache under their content hash; the cached file's path comes back.
// The image reader follows the asset path's extension (a package path's
// innermost one), and the cache entry depends on the bytes only, never on a
// path that does not exist. Empty: the asset does not resolve or cannot be read.
// `source` (optional) receives the resolver's path of the asset (empty when it
// does not resolve): what a host names in HdResourceRegistry::ReloadResource.
inline std::string ResolveLightTextureFile(const PXR_NS::SdfAssetPath& asset,
                                           const PXR_NS::ArResolverContext& resolverContext,
                                           std::string* source = nullptr)
{
    PXR_NS::ArResolverContextBinder binder(resolverContext);
    std::string resolved = asset.GetResolvedPath();
    if (resolved.empty() && !asset.GetAssetPath().empty())
        resolved = PXR_NS::ArGetResolver().Resolve(asset.GetAssetPath()).GetPathString();
    if (source) *source = resolved;
    if (resolved.empty()) return resolved;
    std::error_code error;
    if (std::filesystem::exists(Utf8Path(resolved), error)) return resolved;

    PXR_NAMESPACE_USING_DIRECTIVE
    const PXR_NS::ArResolvedPath path(resolved);
    try {
        const std::string extension = "." + PXR_NS::ArGetResolver().GetExtension(resolved);
        // A package's timestamp covers its outer file only; it tells apart
        // versions of the package across a long-lived process.
        const PXR_NS::ArTimestamp stamp = PXR_NS::ArGetResolver().GetModificationTimestamp(resolved, path);
        const std::string version = stamp.IsValid() ? TimestampKey(stamp.GetTime()) : std::string();
        const auto result = PrepareMaterialResource(path, resolverContext, version,
                                                    prism::cache::Root() / "materials", extension);
        if (!result.resource) return {};
        const std::string copy = Utf8(result.resource->path);
        // What fails to read the copy names the copy: name the asset first.
        if (result.resource->unreadable)
            if (const std::string problem = prism::TextureFileProblem(result.resource->path); !problem.empty())
                TF_WARN("PrismRT: %s", TfStringReplace(problem, copy, resolved).c_str());
        return copy;
    } catch (const std::exception& e) {
        TF_WARN("PrismRT: cannot read light texture '%s': %s", resolved.c_str(), e.what());
    }
    return {};
}

} // namespace prism::materialx
