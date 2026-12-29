#pragma once

// UsdVol volumes for both USD front ends: the CLI's loader reads a
// UsdVolVolume with its field prims, the Hydra delegate the volume prim with
// its field bindings; both hand the fields here, which resolves the
// OpenVDB file and makes the VolumeDesc (include/prism/scene.h).

#include "core/internal_export.h"

#include <prism/scene.h>

#include <pxr/usd/ar/resolverContext.h>
#include <pxr/usd/sdf/assetPath.h>

#include <optional>
#include <string>
#include <vector>

namespace prism::usd::volumes {

// One field of a volume, as the front end read it.
struct VolumeFieldSource {
    std::string name;       // the volume's field name (the relationship's, "density")
    std::string path;       // the field prim, for messages
    bool openVdb = true;    // an OpenVDBAsset (the only field type read)
    pxr::SdfAssetPath file; // filePath, at the render time
    std::string fieldName;  // the grid's name in the file
    int fieldIndex = 0;     // which grid of that name
    std::string dataType;   // fieldDataType ("float", "half"; empty: unauthored)
};

// The volume's description from its "density" field and the fields its
// material reads (`materialFields`): the file resolved through the resolver
// (relative to the layer that authored it), the grid by name (else the file's
// first density grid). Other fields, fields that are not scalar OpenVDB grids
// and a file that does not exist are warnings (once per message); nullopt when
// the volume cannot render. `missingFiles` takes the file paths that lead to no file, as authored.
PRISM_USD_INTERNAL_API std::optional<VolumeDesc> MakeVolumeDesc(std::string const& volumePath,
                                                                std::vector<VolumeFieldSource> const& fields,
                                                                pxr::ArResolverContext const& context,
                                                                std::vector<std::string> const& materialFields = {},
                                                                std::vector<std::string>* missingFiles = nullptr);

// Warns once that a volume moves while the shutter is open: it renders where it is at the frame time.
PRISM_USD_INTERNAL_API void WarnMoving(std::string const& volumePath);

// The volume prim types a scene index may carry for a field (Hydra bprims).
inline bool IsOpenVdbFieldType(std::string const& primType) { return primType == "openvdbAsset"; }

} // namespace prism::usd::volumes
