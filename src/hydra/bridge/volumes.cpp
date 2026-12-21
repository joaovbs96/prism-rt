// Volume prims: the UsdVol volumes of the scene index (a `volume` prim with
// its field prims bound by volumeFieldBinding) as placed density grids.
#include "hydra/bridge/snapshot.h"
#include "renderer/logger.h"
#include "scene/volume_grid.h"
#include "usd/gf_convert.h"
#include "usd/usd_volume.h"

#include "pxr/imaging/hd/instancedBySchema.h"
#include "pxr/imaging/hd/materialConnectionSchema.h"
#include "pxr/imaging/hd/materialNetworkSchema.h"
#include "pxr/imaging/hd/materialSchema.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/hd/volumeFieldBindingSchema.h"
#include "pxr/imaging/hd/volumeFieldSchema.h"
#include "pxr/usd/ar/resolver.h"

namespace prism::hydra::bridge {

void _AppendVolume(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path, HdSceneIndexPrim const &prim,
                   Snapshot *snapshot, GfMatrix4d const &world, TfTokenVector const &renderTags)
{
    auto const &log = prism::logging::Current();
    if (!_PlacementEligible(scene, path, prim.dataSource, {}, renderTags)) return;
    if (HdInstancedBySchema::GetFromParent(prim.dataSource)) {
        log.warnOnce("volume", path.GetString() + "|instanced",
                     "volume " + path.GetString() + " is instanced; instanced volumes are not rendered");
        return;
    }
    // Volume materials are not read: the default volume renders.
    const SdfPath materialPath = _MaterialPath(prim.dataSource, snapshot->bindingPurposes);
    if (!materialPath.IsEmpty()) {
        HdMaterialNetworkSchema network =
            HdMaterialSchema::GetFromParent(scene->GetPrim(materialPath).dataSource).GetMaterialNetwork();
        if (network && network.GetTerminals().Get(HdMaterialTerminalTokens->volume))
            log.warnOnce("volume", path.GetString() + "|material",
                         "volume " + path.GetString() + ": its volume material is not read; the default volume renders");
    }
    std::vector<prism::usd::volumes::VolumeFieldSource> fields;
    HdVolumeFieldBindingSchema bindings = HdVolumeFieldBindingSchema::GetFromParent(prim.dataSource);
    if (bindings) {
        for (TfToken const &name : bindings.GetVolumeFieldBindingNames()) {
            HdPathDataSourceHandle const target = bindings.GetVolumeFieldBinding(name);
            if (!target) continue;
            const SdfPath fieldPath = target->GetTypedValue(0.0f);
            HdSceneIndexPrim const field = scene->GetPrim(fieldPath);
            prism::usd::volumes::VolumeFieldSource source;
            source.name = name.GetString();
            source.path = fieldPath.GetString();
            source.openVdb = prism::usd::volumes::IsOpenVdbFieldType(field.primType.GetString());
            HdVolumeFieldSchema schema = HdVolumeFieldSchema::GetFromParent(field.dataSource);
            if (schema) {
                if (auto file = schema.GetFilePath()) source.file = file->GetTypedValue(0.0f);
                if (auto fieldName = schema.GetFieldName()) source.fieldName = fieldName->GetTypedValue(0.0f).GetString();
                if (auto index = schema.GetFieldIndex()) source.fieldIndex = index->GetTypedValue(0.0f);
                if (auto type = schema.GetFieldDataType()) source.dataType = type->GetTypedValue(0.0f).GetString();
            }
            fields.push_back(std::move(source));
        }
    }
    auto desc = prism::usd::volumes::MakeVolumeDesc(path.GetString(), fields, ArGetResolver().GetCurrentContext(),
                                                   prism::usd::ToMatrix4d(world));
    if (!desc) return;
    const VolumeDesc &volume = *desc;
    std::shared_ptr<const prism::volume::Grid> grid;
    try {
        grid = prism::volume::LoadGrid(volume.fields.front().file, volume.fields.front().gridName,
                                       volume.fields.front().gridIndex);
    } catch (std::exception const &e) {
        log.warnOnce("volume", path.GetString() + "|load",
                     std::string(e.what()) + "; the volume " + path.GetString() + " is not rendered");
        return;
    }
    if (grid->nonFiniteValues > 0)
        log.warnOnce("volume", path.GetString() + "|nonfinite",
                     "volume " + path.GetString() + ": " + prism::volume::NonFiniteNote(*grid, volume.fields.front().file));
    if (grid->activeVoxels == 0) return;
    snapshot->volumes.push_back(prism::volume::PlaceDefault(
        std::move(grid), prism::usd::ToMatrix4d(world), {volume.extinction[0], volume.extinction[1], volume.extinction[2]},
        {volume.albedo[0], volume.albedo[1], volume.albedo[2]}, volume.anisotropy, snapshot->scene->metersPerUnit));
}

} // namespace prism::hydra::bridge
