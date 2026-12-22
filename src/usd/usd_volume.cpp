#include "usd/usd_volume.h"

#include "renderer/logger.h"
#include "scene/volume_grid.h"

#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/ar/resolverContextBinder.h>

#include <filesystem>

namespace prism::usd::volumes {
namespace {

// The asset's resolved path, else the resolver's for the authored path.
std::string ResolveFile(pxr::SdfAssetPath const& asset, pxr::ArResolverContext const& context)
{
    pxr::ArResolverContextBinder binder(context);
    std::string resolved = asset.GetResolvedPath();
    if (resolved.empty() && !asset.GetAssetPath().empty())
        resolved = pxr::ArGetResolver().Resolve(asset.GetAssetPath()).GetPathString();
    return resolved;
}

} // namespace

std::optional<VolumeDesc> MakeVolumeDesc(std::string const& volumePath, std::vector<VolumeFieldSource> const& fields,
                                         pxr::ArResolverContext const& context, Matrix4d const& transform)
{
    auto const& log = prism::logging::Current();
    auto skip = [&](std::string const& key, std::string const& why) {
        log.warnOnce("volume", volumePath + "|" + key, "volume " + volumePath + ": " + why + "; the volume is not rendered");
        return std::nullopt;
    };
    VolumeFieldSource const* density = nullptr;
    for (VolumeFieldSource const& field : fields) {
        if (field.name == "density") {
            density = &field;
        } else {
            log.warnOnce("volume", volumePath + "|field|" + field.name,
                         "volume " + volumePath + ": field '" + field.name +
                             "' is ignored (only the density field renders)");
        }
    }
    if (!density) return skip("nodensity", "it has no density field");
    if (!density->openVdb)
        return skip("type", "its density field " + density->path + " is not an OpenVDBAsset (the only field type read)");
    static char const* const scalarTypes[] = {"", "float", "half", "double"};
    bool scalar = false;
    for (char const* type : scalarTypes) scalar = scalar || density->dataType == type;
    if (!scalar)
        return skip("datatype", "its density field " + density->path + " holds " + density->dataType +
                                    " values (a scalar grid is needed)");
    if (!volume::Supported())
        return skip("openvdb", "this build reads no OpenVDB files (PRISM_ENABLE_OPENVDB)");
    if (density->file.GetAssetPath().empty()) return skip("nofile", "its density field " + density->path + " has no filePath");
    const std::string file = ResolveFile(density->file, context);
    std::error_code error;
    if (file.empty() || !std::filesystem::is_regular_file(file, error))
        return skip("missing", "the file '" + density->file.GetAssetPath() +
                                   (file.empty() ? "' does not resolve" : "' is not a file on disk"));
    if (density->fieldIndex > 0)
        log.warnOnce("volume", volumePath + "|index",
                     "volume " + volumePath + ": fieldIndex " + std::to_string(density->fieldIndex) +
                         " is ignored (the first grid of that name is read)");
    VolumeDesc desc;
    VolumeFieldDesc field;
    field.name = "density";
    field.file = file;
    field.gridName = density->fieldName;
    desc.fields.push_back(std::move(field));
    desc.transform = Constant(transform);
    return desc;
}

} // namespace prism::usd::volumes
