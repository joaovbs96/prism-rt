#pragma once

// The delegate's rprims in the host's render index, and the primId AOV in
// the render index's numbering.
//
// PrismRT renders from the scene index, so its rprims carry no data: they
// exist so that Hydra's rprim-based tools work as with any delegate. The stock
// pick task (HdxPickFromRenderBufferTask, through HdxPickResult) resolves the
// primId AOV with HdRenderIndex::GetRprimPathFromPrimId, and the stock
// selection task (HdxColorizeSelectionTask) encodes the selected prims with
// HdRprim::GetPrimId. The renderer's own prim ids (PickingTable) index its
// published path table; a host that maps the primId AOV gets them translated
// to the rprims' ids (PrismRenderBuffer::Map).

#include "pxr/imaging/hd/rprim.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace prism::hydra { struct PickingTable; class RenderDrive; }

PXR_NAMESPACE_OPEN_SCOPE

class PrismRprimIds final
{
public:
    // The rprim types the delegate declares: the geometry PrismRT renders
    // (meshes, including converted implicit surfaces, analytic spheres and
    // curves).
    static TfTokenVector const &SupportedTypes();

    // `drive`: the delegate's (render_drive.h), told of every change, as a
    // change alters the ids Map() returns; may be null.
    explicit PrismRprimIds(std::shared_ptr<prism::hydra::RenderDrive> drive = nullptr);

    void Add(HdRprim const *rprim);
    void Remove(HdRprim const *rprim);
    // The render index changed an rprim's id (it compacts ids when they run
    // out): translations made before are stale.
    void Invalidate();
    // True once the render index holds at least one of the delegate's
    // rprims. A render index without them (a host that never inserts rprims)
    // keeps the renderer's own ids in the primId AOV.
    bool Empty() const;
    // For each of the renderer's prim ids in `picking`, the render-index id
    // of the rprim at its path, or -1. Cached per table and change.
    std::shared_ptr<const std::vector<int>> Translation(
        std::shared_ptr<const prism::hydra::PickingTable> const &picking) const;

private:
    // Translations made before are stale. Called with _mutex held.
    void _Changed();

    std::shared_ptr<prism::hydra::RenderDrive> _drive;
    mutable std::mutex _mutex;
    std::unordered_map<SdfPath, HdRprim const *, SdfPath::Hash> _rprims;
    uint64_t _revision = 0;
    mutable std::weak_ptr<const prism::hydra::PickingTable> _cachedTable;
    mutable uint64_t _cachedRevision = 0;
    mutable std::shared_ptr<const std::vector<int>> _cached;
};

// An rprim without data: it syncs only what Hydra itself reads from rprims
// (the instancer id, for HdRenderIndex::GetSceneDelegateAndInstancerIds).
class PrismIndexRprim final : public HdRprim
{
public:
    PrismIndexRprim(SdfPath const &id, std::shared_ptr<PrismRprimIds> ids);
    ~PrismIndexRprim() override;

    HdDirtyBits GetInitialDirtyBitsMask() const override;
    void Sync(HdSceneDelegate *delegate, HdRenderParam *renderParam,
              HdDirtyBits *dirtyBits, TfToken const &reprToken) override;
    TfTokenVector const &GetBuiltinPrimvarNames() const override;

protected:
    HdDirtyBits _PropagateDirtyBits(HdDirtyBits bits) const override;
    void _InitRepr(TfToken const &reprToken, HdDirtyBits *dirtyBits) override;

private:
    std::shared_ptr<PrismRprimIds> _ids;
};

PXR_NAMESPACE_CLOSE_SCOPE
