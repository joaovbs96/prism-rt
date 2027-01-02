// prism::usd::LoadWithBackdrop (include/prism/usd.h): a USD scene on the
// studio backdrop (prism/backdrop.h).

#include <prism/usd.h>

#include "core/utf8_path.h"
#include "usd/open_stage.h"

#include <pxr/usd/sdf/fileFormat.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/tokens.h>

#include <filesystem>

namespace prism::usd {

Backdrop LoadWithBackdrop(Scene& scene, std::string const& path, BackdropLoadOptions const& options)
{
    if (!std::filesystem::exists(Utf8Path(path))) throw Error(ErrorCode::NotFound, "Scene does not exist: " + path);
    if (!pxr::SdfFileFormat::FindByExtension(path))
        throw Error(ErrorCode::InvalidArgument, "Not a USD file: " + path);
    pxr::UsdStageRefPtr stage = OpenStage(path);
    if (!stage) throw Error(ErrorCode::InvalidArgument, "Cannot open USD scene: " + path);
    LoadOptions load;
    load.time = options.time;
    // The backdrop lights the scene: its domes would not render.
    load.domes = false;
    load.cameras = false;
    if (Load(scene, stage, load).renderablePlacements() == 0)
        throw Error(ErrorCode::InvalidArgument, "Scene contains no renderable geometry: " + path);
    BackdropOptions backdrop = options.backdrop;
    const UpAxis stageAxis =
        pxr::UsdGeomGetStageUpAxis(stage) == pxr::UsdGeomTokens->z ? UpAxis::Z : UpAxis::Y;
    backdrop.upAxis = options.upAxis.value_or(stageAxis);
    return AddBackdrop(scene, backdrop);
}

} // namespace prism::usd
