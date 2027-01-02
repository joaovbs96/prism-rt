#include "transport_filter.h"
#include "index_rprims.h"
#include "native_tasks.h"
#include "selection_settings.h"
#include <pxr/imaging/hd/legacyTaskSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/selectionsSchema.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/primOriginSchema.h>
#include <pxr/imaging/hd/purposeSchema.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/colorizeSelectionTask.h>
#include <algorithm>
PXR_NAMESPACE_OPEN_SCOPE
namespace {
bool IsTransport(HdSceneIndexPrim const& p) {
    return p.primType == HdPrimTypeTokens->camera ||
           p.primType == HdPrimTypeTokens->renderBuffer ||
           bool(HdLegacyTaskSchema::GetFromParent(p.dataSource));
}

// What the render index needs of the scene's prims: rprims of the types the
// delegate declares and instancers, so Hydra's pick and selection tasks
// resolve and encode render-index prim ids, with the data those tasks and
// the selection tracker read (selections, instancing, prim origin) and the
// purpose, which gives an rprim its render tag. The geometry itself stays out:
// the delegate renders from the unfiltered scene index.
TfTokenVector const& KeptSchemas() {
    static const TfTokenVector names{
        HdSelectionsSchema::GetSchemaToken(), HdInstancedBySchema::GetSchemaToken(),
        HdInstancerTopologySchema::GetSchemaToken(), HdPrimOriginSchema::GetSchemaToken(),
        HdPurposeSchema::GetSchemaToken()};
    return names;
}
bool IndexPrimType(TfToken const& type) {
    if (type == HdPrimTypeTokens->instancer) return true;
    auto const& types = PrismRprimIds::SupportedTypes();
    return std::find(types.begin(), types.end(), type) != types.end();
}
HdSceneIndexPrim IndexPrim(HdSceneIndexPrim const& p) {
    if (!p.dataSource) return {};
    TfTokenVector names;
    std::vector<HdDataSourceBaseHandle> values;
    for (TfToken const& name : KeptSchemas()) {
        if (auto value = p.dataSource->Get(name)) {
            names.push_back(name);
            values.push_back(value);
        }
    }
    const TfToken type = IndexPrimType(p.primType) ? p.primType : TfToken();
    if (names.empty() && type.IsEmpty()) return {};
    return {type, HdRetainedContainerDataSource::New(names.size(), names.data(), values.data())};
}
// The dirtied locators of `locators` within the kept schemas.
HdDataSourceLocatorSet KeptLocators(HdDataSourceLocatorSet const& locators) {
    HdDataSourceLocatorSet result;
    for (TfToken const& name : KeptSchemas()) {
        const HdDataSourceLocator schema(name);
        for (HdDataSourceLocator const& locator : locators) {
            if (locator.HasPrefix(schema)) result.insert(locator);
            else if (schema.HasPrefix(locator)) result.insert(schema);
        }
    }
    return result;
}

class DynamicSelectionParams final
    : public HdTypedSampledDataSource<HdxColorizeSelectionTaskParams> {
public:
    HD_DECLARE_DATASOURCE(DynamicSelectionParams);

    VtValue GetValue(Time shutterOffset) override {
        return VtValue(GetTypedValue(shutterOffset));
    }
    HdxColorizeSelectionTaskParams GetTypedValue(Time shutterOffset) override {
        HdxColorizeSelectionTaskParams result;
        if (_original) {
            const VtValue value = _original->GetValue(shutterOffset);
            if (value.IsHolding<HdxColorizeSelectionTaskParams>())
                result = value.UncheckedGet<HdxColorizeSelectionTaskParams>();
        }
        // PrismRT's outline settings apply to its own selection task; the
        // host's stock task keeps the host's (prism:hydra:nativeTasks).
        auto const& settings = *_context->selectionSettings;
        if (settings.overrideTaskSettings.load() && _context->nativeTasks.load()) {
            result.enableOutline = settings.enableOutline.load();
            result.outlineRadius = static_cast<unsigned>(
                settings.outlineRadius.load());
        }
        return result;
    }
    bool GetContributingSampleTimesForInterval(
        Time start, Time end, std::vector<Time>* times) override {
        return _original && _original->GetContributingSampleTimesForInterval(
            start, end, times);
    }

private:
    DynamicSelectionParams(
        HdSampledDataSourceHandle original,
        std::shared_ptr<prism::hydra::TaskContext> context)
        : _original(std::move(original)), _context(std::move(context)) {}

    HdSampledDataSourceHandle _original;
    std::shared_ptr<prism::hydra::TaskContext> _context;
};
}
PrismTransportFilter::PrismTransportFilter(HdSceneIndexBaseRefPtr const& input,
    std::shared_ptr<prism::hydra::TaskContext> const& context)
    : HdSingleInputFilteringSceneIndexBase(input), _context(context) {}
TfRefPtr<PrismTransportFilter> PrismTransportFilter::New(HdSceneIndexBaseRefPtr const& input,
    std::shared_ptr<prism::hydra::TaskContext> const& context) {
    return TfCreateRefPtr(new PrismTransportFilter(input, context));
}
HdSceneIndexBaseRefPtr PrismTransportFilter::GetSourceSceneIndex() const {
    return _GetInputSceneIndex();
}
std::shared_ptr<prism::hydra::TaskContext> PrismTransportFilter::GetTaskContext() const {
    return _context;
}
HdSceneIndexPrim PrismTransportFilter::GetPrim(SdfPath const& path) const {
    auto p = _GetInputSceneIndex()->GetPrim(path);
    if (!IsTransport(p)) return IndexPrim(p);
    auto task = HdLegacyTaskSchema::GetFromParent(p.dataSource);
    if (task && task.GetFactory()) {
        auto original = task.GetFactory()->GetTypedValue(0);
        if (original) {
            auto builder = HdLegacyTaskSchema::Builder().SetFactory(
                HdRetainedTypedSampledDataSource<HdLegacyTaskFactorySharedPtr>::New(
                    PrismWrapTaskFactory(original, _GetInputSceneIndex(), _context)));
            if (task.GetParameters()) {
                auto value = task.GetParameters()->GetValue(0);
                if (value.IsHolding<HdxColorizeSelectionTaskParams>()) {
                    builder.SetParameters(DynamicSelectionParams::New(
                        task.GetParameters(), _context));
                }
            }
            auto overrideTask = builder.Build();
            p.dataSource = HdOverlayContainerDataSource::New(
                HdRetainedContainerDataSource::New(HdLegacyTaskSchema::GetSchemaToken(), overrideTask),
                p.dataSource);
        }
    }
    return p;
}
SdfPathVector PrismTransportFilter::GetChildPrimPaths(SdfPath const& path) const {
    return _GetInputSceneIndex()->GetChildPrimPaths(path);
}
void PrismTransportFilter::_PrimsAdded(HdSceneIndexBase const&, HdSceneIndexObserver::AddedPrimEntries const& entries) {
    HdSceneIndexObserver::AddedPrimEntries result;
    result.reserve(entries.size());
    for (auto const& e : entries) result.push_back({e.primPath, GetPrim(e.primPath).primType});
    _SendPrimsAdded(result);
}
void PrismTransportFilter::_PrimsRemoved(HdSceneIndexBase const&, HdSceneIndexObserver::RemovedPrimEntries const& entries) {
    _SendPrimsRemoved(entries);
}
void PrismTransportFilter::_PrimsDirtied(HdSceneIndexBase const&, HdSceneIndexObserver::DirtiedPrimEntries const& entries) {
    HdSceneIndexObserver::DirtiedPrimEntries result;
    for (auto const& e : entries) {
        if (IsTransport(_GetInputSceneIndex()->GetPrim(e.primPath))) {
            result.push_back(e);
            continue;
        }
        // Geometry edits never reach the render index's rprims: they hold
        // no geometry.
        HdDataSourceLocatorSet kept = KeptLocators(e.dirtyLocators);
        if (!kept.IsEmpty()) result.push_back({e.primPath, std::move(kept)});
    }
    if (!result.empty()) _SendPrimsDirtied(result);
}
void PrismTransportFilter::_PrimsRenamed(HdSceneIndexBase const&, HdSceneIndexObserver::RenamedPrimEntries const& entries) {
    _SendPrimsRenamed(entries);
}
PXR_NAMESPACE_CLOSE_SCOPE
