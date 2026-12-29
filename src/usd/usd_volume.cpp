#include "usd/usd_volume.h"

#include "core/utf8_path.h"
#include "renderer/logger.h"
#include "scene/volume_grid.h"

#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/ar/resolverContextBinder.h>

#include <algorithm>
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

void WarnMoving(std::string const& volumePath)
{
    prism::logging::Current().warnOnce("volume", volumePath + "|motion", "volume " + volumePath +
                                       " moves while the shutter is open; it renders without motion blur");
}

std::optional<VolumeDesc> MakeVolumeDesc(std::string const& volumePath, std::vector<VolumeFieldSource> const& fields,
                                         pxr::ArResolverContext const& context,
                                         std::vector<std::string> const& materialFields,
                                         std::vector<std::string>* missingFiles)
{
    auto const& log = prism::logging::Current();
    auto warn = [&](std::string const& key, std::string const& why) {
        log.warnOnce("volume", volumePath + "|" + key, "volume " + volumePath + ": " + why);
    };
    // The field as the scene loads it; `problem` says why it cannot be.
    auto describe = [&](VolumeFieldSource const& source, std::string& problem) -> std::optional<VolumeFieldDesc> {
        const std::string what = "its " + source.name + " field " + source.path;
        auto fail = [&](std::string const& why) {
            problem = why;
            return std::nullopt;
        };
        if (!source.openVdb) return fail(what + " is not an OpenVDBAsset (the only field type read)");
        static char const* const scalarTypes[] = {"", "float", "half", "double"};
        bool scalar = false;
        for (char const* type : scalarTypes) scalar = scalar || source.dataType == type;
        if (!scalar) return fail(what + " holds " + source.dataType + " values (a scalar grid is needed)");
        if (!volume::Supported()) return fail("this build reads no OpenVDB files (PRISM_ENABLE_OPENVDB)");
        if (source.file.GetAssetPath().empty()) return fail(what + " has no filePath");
        const std::string file = ResolveFile(source.file, context);
        std::error_code error;
        if (file.empty() || !std::filesystem::is_regular_file(Utf8Path(file), error)) {
            if (missingFiles) missingFiles->push_back(source.file.GetAssetPath());
            return fail("the file '" + source.file.GetAssetPath() +
                        (file.empty() ? "' does not resolve" : "' is not a file on disk"));
        }
        if (source.fieldIndex > 0)
            warn("index|" + source.name, "fieldIndex " + std::to_string(source.fieldIndex) +
                                             " is ignored (the first grid of that name is read)");
        VolumeFieldDesc field;
        field.name = source.name;
        field.file = file;
        field.gridName = source.fieldName;
        return field;
    };
    VolumeDesc desc;
    std::string problem = "it has no density field";
    for (VolumeFieldSource const& source : fields) {
        const bool density = source.name == "density";
        const bool read = std::find(materialFields.begin(), materialFields.end(), source.name) != materialFields.end();
        if (!density && !read) {
            warn("field|" + source.name, "field '" + source.name + "' is ignored (" +
                     (materialFields.empty() ? "only the density field renders)" : "its material does not read it)"));
            continue;
        }
        std::string why;
        if (auto field = describe(source, why)) desc.fields.push_back(std::move(*field));
        else if (density) problem = why;
        else warn("unread|" + source.name, why + "; the field is ignored");
    }
    const bool hasDensity = std::any_of(desc.fields.begin(), desc.fields.end(),
                                        [](VolumeFieldDesc const& field) { return field.name == "density"; });
    const bool densityUnread = std::any_of(fields.begin(), fields.end(),
                                           [](VolumeFieldSource const& field) { return field.name == "density"; }) &&
                               !hasDensity;
    if (desc.fields.empty() || densityUnread) {
        warn("skipped", problem + "; the volume is not rendered");
        return std::nullopt;
    }
    return desc;
}

} // namespace prism::usd::volumes
