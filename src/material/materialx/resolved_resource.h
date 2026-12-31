#pragma once

// Material resources read through USD's Ar (asset resolver): the USD
// loaders' side of material_resource.h.

#include "material_resource.h"

#include "hio_image.h"

#include <pxr/usd/ar/asset.h>
#include <pxr/usd/ar/packageUtils.h>
#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/ar/resolverContextBinder.h>
#include <tbb/task_arena.h>

#include <cstdint>
#include <cstring>
#include <format>
#include <string>

namespace prism::materialx {

// A resolver modification timestamp as a key: the bits of its double, in hex.
// Exact, locale-independent and free of floating-point formatting: the C
// library's dtoa on macOS (std::to_string, printf) extends a process-wide
// table of powers of five on first use and links each new entry in before
// finishing it, so threads that format their first large doubles at the same
// time can follow an unfinished link and crash (more likely on weakly ordered
// CPUs). Texture prefetch workers read timestamps in parallel.
inline std::string TimestampKey(double time)
{
    std::uint64_t bits = 0;
    std::memcpy(&bits, &time, sizeof bits);
    return std::format("{:016x}", bits);
}

// Whether a resolved asset is neither a local file nor a member of a package:
// a texture a resolver serves from memory. Its copies do not outlive the
// process (cache::SessionDirectory) and the Hydra delegate watches its
// modification stamp.
inline bool ServedFromMemory(const std::string& resolved)
{
    std::error_code error;
    return !resolved.empty() && !std::filesystem::is_regular_file(Utf8Path(resolved), error) &&
        !PXR_NS::ArIsPackageRelativePath(resolved);
}

// The bytes of an asset, together with the asset: a resolver may free the
// memory of an asset nobody holds, also while its buffer is in use.
inline MaterialResourceReader::Bytes AssetBytes(const std::shared_ptr<PXR_NS::ArAsset>& asset)
{
    const std::shared_ptr<const char> buffer = asset->GetBuffer();
    return {std::shared_ptr<const char>(buffer.get(), [asset, buffer](const char*) {}), asset->GetSize()};
}

// A reader of an Ar-resolved asset in its resolver context.
inline MaterialResourceReader ArResourceReader(const PXR_NS::ArResolvedPath& resolved,
                                               const PXR_NS::ArResolverContext& resolverContext)
{
    MaterialResourceReader reader;
    reader.path = resolved.GetPathString();
    reader.resolverIdentity = resolverContext.GetDebugString();
    reader.context = MaterialResourceContext(resolverContext);
    reader.ephemeral = ServedFromMemory(reader.path);
    {
        PXR_NS::ArResolverContextBinder binder(resolverContext);
        const PXR_NS::ArTimestamp stamp =
            PXR_NS::ArGetResolver().GetModificationTimestamp(resolved.GetPathString(), resolved);
        if (stamp.IsValid()) reader.modification = TimestampKey(stamp.GetTime());
    }
    reader.open = [resolved, resolverContext]() -> std::optional<MaterialResourceReader::Bytes> {
        PXR_NS::ArResolverContextBinder binder(resolverContext);
        auto asset = PXR_NS::ArGetResolver().OpenAsset(resolved);
        if (!asset) return std::nullopt;
        return AssetBytes(asset);
    };
    // Raw pixels without a file format, and formats OpenImageIO has no reader
    // for: read through OpenUSD's HioImage, whose plugins (found at run time)
    // Storm reads such assets through.
    reader.decode = [resolved, resolverContext]() -> std::optional<MaterialResourceReader::Decoded> {
        PXR_NS::ArResolverContextBinder binder(resolverContext);
        auto image = DecodeWithHio(resolved.GetPathString());
        if (!image) return std::nullopt;
        return MaterialResourceReader::Decoded{std::move(image->bytes), std::move(image->extension)};
    };
    // Isolated: a resolver may run parallel loops under its own lock. Waiting for one, this
    // thread must not take a task that waits for another reader of the same resolver.
    reader.open = [open = std::move(reader.open)] { return tbb::this_task_arena::isolate(open); };
    reader.decode = [decode = std::move(reader.decode)] { return tbb::this_task_arena::isolate(decode); };
    return reader;
}

inline MaterialResourceResult PrepareMaterialResource(
    const PXR_NS::ArResolvedPath& resolved,
    const PXR_NS::ArResolverContext& resolverContext,
    const std::string& sourceVersion,
    const std::filesystem::path& cacheDir,
    std::string extension)
{
    // A package member's own extension: that of the bracketed path ends in "]".
    if (const std::string& path = resolved.GetPathString(); PXR_NS::ArIsPackageRelativePath(path)) {
        const std::string inner = PXR_NS::ArGetResolver().GetExtension(path);
        extension = inner.empty() ? ".bin" : "." + inner;
    }
    return PrepareMaterialResource(ArResourceReader(resolved, resolverContext), sourceVersion, cacheDir, extension);
}

} // namespace prism::materialx
