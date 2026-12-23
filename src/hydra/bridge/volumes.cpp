// Volume prims: the UsdVol volumes of the scene index (a `volume` prim with
// its field prims bound by volumeFieldBinding) as placed grids, under their
// volume material or as the default volume.
#include "hydra/bridge/snapshot.h"
#include "renderer/logger.h"
#include "scene/volume_grid.h"
#include "scene/volume_material.h"
#include "usd/gf_convert.h"
#include "usd/material_service/volume_material.h"
#include "usd/usd_volume.h"

#include "pxr/imaging/hd/instancedBySchema.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/hd/volumeFieldBindingSchema.h"
#include "pxr/imaging/hd/volumeFieldSchema.h"
#include "pxr/usd/ar/resolver.h"

#include <algorithm>
#include <map>

namespace prism::hydra::bridge {

void _AppendVolume(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path, HdSceneIndexPrim const &prim,
                   MaterialService *materials, Snapshot *snapshot, GfMatrix4d const &world, TfTokenVector const &renderTags)
{
    auto const &log = prism::logging::Current();
    snapshot->volumePaths.push_back(path);
    if (!_PlacementEligible(scene, path, prim.dataSource, {}, renderTags)) return;
    if (HdInstancedBySchema::GetFromParent(prim.dataSource)) {
        log.warnOnce("volume", path.GetString() + "|instanced",
                     "volume " + path.GetString() + " is instanced; instanced volumes are not rendered");
        return;
    }
    auto warn = [&](std::string const &key, std::string const &message) {
        log.warnOnce("volume", path.GetString() + "|" + key, "volume " + path.GetString() + ": " + message);
    };
    const SdfPath materialPath = _MaterialPath(prim.dataSource, snapshot->bindingPurposes);
    std::shared_ptr<const prism::materials::VolumeMaterial> material;
    if (!materialPath.IsEmpty()) {
        snapshot->volumeMaterials.insert(materialPath);
        auto &pool = *snapshot->prototypePool;
        if (materials) {
            material = materials->ResolveVolume(scene->GetPrim(materialPath).dataSource, materialPath);
            std::lock_guard lock(pool.mutex);
            pool.volumeMaterials[materialPath] = material;
        } else {
            // A spare bank renders what the published one resolved.
            std::lock_guard lock(pool.mutex);
            if (auto const found = pool.volumeMaterials.find(materialPath); found != pool.volumeMaterials.end())
                material = found->second;
            else snapshot->materialSeedMissed = true;
        }
        if (material && !material->shader) {
            warn("material", "material " + materialPath.GetString() + ": " + material->problem +
                                 "; the default volume renders");
            material = nullptr;
        }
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
                                                    material ? material->fields : std::vector<std::string>());
    if (!desc) return;
    const VolumeDesc &volume = *desc;
    // The grids by field name; null: it could not be read.
    std::map<std::string, std::shared_ptr<const prism::volume::Grid>> grids;
    auto load = [&](std::string const &name) -> std::shared_ptr<const prism::volume::Grid> {
        auto const field = std::find_if(volume.fields.begin(), volume.fields.end(),
                                        [&](VolumeFieldDesc const &f) { return f.name == name; });
        if (field == volume.fields.end()) return nullptr;
        auto const [found, added] = grids.try_emplace(name);
        if (!added) return found->second;
        try {
            found->second = prism::volume::LoadGrid(field->file, field->gridName, field->gridIndex);
        } catch (std::exception const &e) {
            log.warnOnce("volume", path.GetString() + "|load|" + name,
                         std::string(e.what()) + "; the volume " + path.GetString() + " is not rendered");
            return nullptr;
        }
        if (found->second->nonFiniteValues > 0)
            warn("nonfinite|" + name, prism::volume::NonFiniteNote(*found->second, field->file));
        return found->second;
    };
    const float unit = snapshot->scene->metersPerUnit;
    const Matrix4d objectToWorld = prism::usd::ToMatrix4d(world);
    if (material) {
        prism::volume::MaterialFields read;
        read.find = load;
        read.domain = load("density");
        if (!read.domain && !grids.contains("density")) read.domain = load(volume.fields.front().name);
        if (!read.domain) return;
        prism::volume::MaterialVolumes applied = prism::volume::ApplyMaterial(*material->shader, read, unit);
        if (std::any_of(grids.begin(), grids.end(), [](auto const &grid) { return !grid.second; })) return;
        for (std::string const &note : applied.notes)
            log.warnOnce("volume", path.GetString() + "|" + materialPath.GetString() + "|" + note,
                         "volume material " + materialPath.GetString() + ": " + note);
        if (applied.supported) {
            for (prism::volume::Placed &placed : applied.placed) {
                placed.worldToIndex = prism::volume::WorldToIndex(*placed.grid, objectToWorld);
                snapshot->volumes.push_back(std::move(placed));
            }
            return;
        }
    }
    const std::shared_ptr<const prism::volume::Grid> grid = load("density");
    if (!grid) {
        if (!grids.contains("density")) warn("skipped", "it has no density field; the volume is not rendered");
        return;
    }
    if (grid->activeVoxels == 0) return;
    snapshot->volumes.push_back(prism::volume::PlaceDefault(
        grid, objectToWorld, {volume.extinction[0], volume.extinction[1], volume.extinction[2]},
        {volume.albedo[0], volume.albedo[1], volume.albedo[2]}, volume.anisotropy, unit));
}

bool _VolumesReadMaterials(Snapshot const &snapshot, std::unordered_set<SdfPath, SdfPath::Hash> const &paths)
{
    if (paths.empty()) return prism::volume::HasVolumes(snapshot.scene->volumes) || !snapshot.volumeMaterials.empty();
    return std::any_of(paths.begin(), paths.end(), [&](SdfPath const &path) {
        return snapshot.volumeMaterials.contains(path.GetPrimPath());
    });
}

} // namespace prism::hydra::bridge
