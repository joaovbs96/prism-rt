#include "index_rprims.h"
#include "render_drive.h"
#include "scene_bridge.h"

#include "pxr/imaging/hd/changeTracker.h"
#include "pxr/imaging/hd/tokens.h"

#include <algorithm>

PXR_NAMESPACE_OPEN_SCOPE

TfTokenVector const &PrismRprimIds::SupportedTypes()
{
    // A volume has no surface: no pixel of the primId AOV holds its id.
    static const TfTokenVector types{HdPrimTypeTokens->mesh, HdPrimTypeTokens->sphere, HdPrimTypeTokens->basisCurves,
                                     HdPrimTypeTokens->volume};
    return types;
}

PrismRprimIds::PrismRprimIds(std::shared_ptr<prism::hydra::RenderDrive> drive)
    : _drive(std::move(drive)) {}

void PrismRprimIds::_Changed()
{
    ++_revision;
    if (_drive) _drive->NoteImageChange();
}

void PrismRprimIds::Add(HdRprim const *rprim)
{
    std::lock_guard lock(_mutex);
    _rprims[rprim->GetId()] = rprim;
    _Changed();
}

void PrismRprimIds::Remove(HdRprim const *rprim)
{
    std::lock_guard lock(_mutex);
    auto found = _rprims.find(rprim->GetId());
    if (found != _rprims.end() && found->second == rprim) _rprims.erase(found);
    _Changed();
}

void PrismRprimIds::Invalidate()
{
    std::lock_guard lock(_mutex);
    _Changed();
}

bool PrismRprimIds::Empty() const
{
    std::lock_guard lock(_mutex);
    return _rprims.empty();
}

std::shared_ptr<const std::vector<int>> PrismRprimIds::Translation(
    std::shared_ptr<const prism::hydra::PickingTable> const &picking) const
{
    if (!picking) return {};
    std::lock_guard lock(_mutex);
    if (_cached && _cachedRevision == _revision && _cachedTable.lock() == picking)
        return _cached;
    auto table = std::make_shared<std::vector<int>>(picking->primPaths.size(), -1);
    for (size_t id = 0; id < picking->primPaths.size(); ++id) {
        auto found = _rprims.find(picking->primPaths[id]);
        if (found != _rprims.end()) (*table)[id] = found->second->GetPrimId();
    }
    _cached = table;
    _cachedTable = picking;
    _cachedRevision = _revision;
    return _cached;
}

PrismIndexRprim::PrismIndexRprim(SdfPath const &id, std::shared_ptr<PrismRprimIds> ids)
    : HdRprim(id), _ids(std::move(ids))
{
    _ids->Add(this);
}

PrismIndexRprim::~PrismIndexRprim()
{
    _ids->Remove(this);
}

HdDirtyBits PrismIndexRprim::GetInitialDirtyBitsMask() const
{
    // Every scene bit, as rprims start: Sync reads only the instancer.
    return HdChangeTracker::AllSceneDirtyBits & ~HdChangeTracker::Varying;
}

void PrismIndexRprim::Sync(HdSceneDelegate *delegate, HdRenderParam *,
                           HdDirtyBits *dirtyBits, TfToken const &)
{
    _UpdateInstancer(delegate, dirtyBits);
    if (*dirtyBits & HdChangeTracker::DirtyPrimID) _ids->Invalidate();
    *dirtyBits &= ~HdChangeTracker::AllSceneDirtyBits;
}

TfTokenVector const &PrismIndexRprim::GetBuiltinPrimvarNames() const
{
    static const TfTokenVector names;
    return names;
}

HdDirtyBits PrismIndexRprim::_PropagateDirtyBits(HdDirtyBits bits) const
{
    return bits;
}

void PrismIndexRprim::_InitRepr(TfToken const &reprToken, HdDirtyBits *)
{
    // No draw items: the render pass renders from the scene index. Hydra
    // still expects one entry per repr it asks for.
    if (std::none_of(_reprs.begin(), _reprs.end(), _ReprComparator(reprToken)))
        _reprs.emplace_back(reprToken, HdReprSharedPtr());
}

PXR_NAMESPACE_CLOSE_SCOPE
