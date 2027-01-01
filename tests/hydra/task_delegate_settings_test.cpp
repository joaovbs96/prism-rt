#include "hydra/task_delegate.h"
#include "hydra/backdrop_scene_index.h"
#include "cli/cli_options.h"
#include "color/color_management.h"
#include "hydra/scene_bridge.h"
#include "hydra/native_tasks.h"
#include "hydra/transport_filter.h"
#include "renderer/render_setting_table.h"

#include <pxr/imaging/hd/renderSettingsSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/base/tf/diagnosticMgr.h>
#include <pxr/base/tf/refPtr.h>

#include <prism/defaults.h>
#include <prism/options.h>
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

void Require(bool condition, std::string const &message)
{
    if (!condition) throw std::runtime_error(message);
}

// Sets or (nullptr) clears PRISM_HYDRA_SETTINGS for this process.
void SetHydraSettings(const char *value)
{
#ifdef _WIN32
    _putenv_s("PRISM_HYDRA_SETTINGS", value ? value : "");
#else
    if (value) setenv("PRISM_HYDRA_SETTINGS", value, 1);
    else unsetenv("PRISM_HYDRA_SETTINGS");
#endif
}

HdContainerDataSourceHandle SettingsData(int samples, TfToken const &renderingColorSpace = TfToken())
{
    HdContainerDataSourceHandle const namespaced =
        HdRetainedContainerDataSource::New(
            TfToken("prism:sampling:samples"),
            HdRetainedTypedSampledDataSource<int>::New(samples));
    HdRenderSettingsSchema::Builder builder;
    builder.SetNamespacedSettings(namespaced)
        .SetActive(HdRetainedTypedSampledDataSource<bool>::New(true));
    if (!renderingColorSpace.IsEmpty())
        builder.SetRenderingColorSpace(HdRetainedTypedSampledDataSource<TfToken>::New(renderingColorSpace));
    HdContainerDataSourceHandle const settings = builder.Build();
    return HdRetainedContainerDataSource::New(
        HdRenderSettingsSchema::GetSchemaToken(), settings);
}

HdContainerDataSourceHandle NamedSettingsData(std::vector<std::pair<TfToken, int>> const &values)
{
    std::vector<TfToken> names;
    std::vector<HdDataSourceBaseHandle> sources;
    for (auto const &[name, value] : values) {
        names.push_back(name);
        sources.push_back(HdRetainedTypedSampledDataSource<int>::New(value));
    }
    HdRenderSettingsSchema::Builder builder;
    builder.SetNamespacedSettings(
               HdRetainedContainerDataSource::New(names.size(), names.data(), sources.data()))
        .SetActive(HdRetainedTypedSampledDataSource<bool>::New(true));
    return HdRetainedContainerDataSource::New(
        HdRenderSettingsSchema::GetSchemaToken(), builder.Build());
}

// Collects the warnings issued while it is alive.
class WarningCatcher final : public TfDiagnosticMgr::Delegate
{
public:
    WarningCatcher() { TfDiagnosticMgr::GetInstance().AddDelegate(this); }
    ~WarningCatcher() override { TfDiagnosticMgr::GetInstance().RemoveDelegate(this); }
    void IssueError(TfError const &) override {}
    void IssueFatalError(TfCallContext const &, std::string const &) override {}
    void IssueStatus(TfStatus const &) override {}
    void IssueWarning(TfWarning const &warning) override
    {
        messages.push_back(warning.GetCommentary());
    }
    std::vector<std::string> messages;
};

class CountingSceneIndex final : public HdSceneIndexBase
{
public:
    struct PrimRecord {
        TfToken type;
        HdContainerDataSourceHandle data;
    };

    void Add(SdfPath const &path, TfToken const &type,
             HdContainerDataSourceHandle const &data)
    {
        prims[path] = {type, data};
        if (path != SdfPath::AbsoluteRootPath())
            children[path.GetParentPath()].push_back(path);
        children.try_emplace(path);
    }

    HdSceneIndexPrim GetPrim(SdfPath const &path) const override
    {
        getPrimCalls.fetch_add(1, std::memory_order_relaxed);
        auto const found = prims.find(path);
        if (found == prims.end()) return {};
        return {found->second.type, found->second.data};
    }

    SdfPathVector GetChildPrimPaths(SdfPath const &path) const override
    {
        getChildCalls.fetch_add(1, std::memory_order_relaxed);
        auto const found = children.find(path);
        return found == children.end() ? SdfPathVector{} : found->second;
    }

    void ReplaceSettings(SdfPath const &path, int samples)
    {
        prims[path].data = SettingsData(samples);
        HdSceneIndexObserver::DirtiedPrimEntries entries;
        entries.emplace_back(path, HdDataSourceLocatorSet(
            HdRenderSettingsSchema::GetNamespacedSettingsLocator()));
        _SendPrimsDirtied(entries);
    }

    void Dirty(SdfPath const &path, HdDataSourceLocator const &locator)
    {
        HdSceneIndexObserver::DirtiedPrimEntries entries;
        entries.emplace_back(path, HdDataSourceLocatorSet(locator));
        _SendPrimsDirtied(entries);
    }

    mutable std::atomic<size_t> getPrimCalls{0};
    mutable std::atomic<size_t> getChildCalls{0};
    std::map<SdfPath, PrimRecord> prims;
    std::map<SdfPath, SdfPathVector> children;
};

// The terminal scene index the plugin gives the delegate (plugin.cpp): its
// transport filter over the source scene. The mock's render settings prims
// carry their own `active` flag, which the plugin's settings filter computes
// from the scene globals, so the filters stay out (a plain terminal scene index
// gets them, PrismAppendMissingSceneFilters).
HdSceneIndexBaseRefPtr AsPlugin(HdSceneIndexBaseRefPtr const &source)
{
    return PrismTransportFilter::New(source, std::make_shared<prism::hydra::TaskContext>());
}

} // namespace

int RunAuthoredSettingsTests()
{
    try {
        auto index = TfCreateRefPtr(new CountingSceneIndex());
        const SdfPath root = SdfPath::AbsoluteRootPath();
        const SdfPath world("/World");
        index->Add(root, TfToken(), HdRetainedContainerDataSource::New());
        index->Add(world, TfToken("scope"), HdRetainedContainerDataSource::New());

        // Deliberately not lexical child order. The old LIFO traversal visits
        // the last settings child first, so /World/M must remain authoritative.
        for (auto const &[name, samples] : {
                 std::pair{"A", 17}, std::pair{"Z", 19}, std::pair{"M", 23}}) {
            const SdfPath path = world.AppendChild(TfToken(name));
            index->Add(path, HdPrimTypeTokens->renderSettings,
                       SettingsData(samples));
        }
        for (int i = 0; i < 40; ++i) {
            const SdfPath parent = world.AppendChild(
                TfToken("Noise" + std::to_string(i)));
            index->Add(parent, TfToken("scope"), HdRetainedContainerDataSource::New());
            for (int child = 0; child < 3; ++child)
                index->Add(parent.AppendChild(TfToken("Child" + std::to_string(child))),
                           TfToken("scope"), HdRetainedContainerDataSource::New());
        }
        index->children[world] = {
            world.AppendChild(TfToken("A")),
            world.AppendChild(TfToken("Z")),
            world.AppendChild(TfToken("M"))};
        for (int i = 0; i < 40; ++i)
            index->children[world].push_back(world.AppendChild(
                TfToken("Noise" + std::to_string(i))));

        PrismTaskDelegate delegate;
        delegate.SetTerminalSceneIndex(AsPlugin(index));
        const TfToken hiddenBudget("prism:geometry:hiddenGeometryBudgetMiB");
        Require(delegate.GetRenderSetting(hiddenBudget).UncheckedGet<int>() == 0,
                "Hidden geometry budget must default to unlimited");
        // Shared defaults (render_defaults.h) and numeric settings authored
        // with another numeric type.
        {
            prism::hydra::RenderSettings const defaults;
            Require(defaults.samples == 2048 && defaults.adaptiveThreshold == 0.01f &&
                        defaults.adaptiveMinSamples == 64 && defaults.timeLimitSeconds == 0.0,
                    "Sampling defaults are not 2048 samples, threshold 0.01, 64 minimum, no time limit");
            const TfToken timeLimit("prism:sampling:timeLimitSeconds");
            const TfToken threshold("prism:sampling:adaptiveThreshold");
            const TfToken level("prism:geometry:subdivisionLevel");
            const VtValue previousTime = delegate.GetRenderSetting(timeLimit);
            const VtValue previousThreshold = delegate.GetRenderSetting(threshold);
            const VtValue previousLevel = delegate.GetRenderSetting(level);
            // The time limit is a float setting (usdview has no editor for
            // double); author it as a double.
            delegate.SetRenderSetting(timeLimit, VtValue(2.5));
            delegate.SetRenderSetting(threshold, VtValue(0.02));
            delegate.SetRenderSetting(level, VtValue(9));
            Require(delegate.GetRenderSetting(timeLimit).UncheckedGet<float>() == 2.5f &&
                        delegate.GetRenderSetting(threshold).UncheckedGet<float>() == 0.02f &&
                        delegate.GetRenderSetting(level).UncheckedGet<int>() == 6,
                    "Time limit, threshold or subdivision level were not applied (or not clamped)");
            delegate.SetRenderSetting(timeLimit, previousTime);
            delegate.SetRenderSetting(threshold, previousThreshold);
            delegate.SetRenderSetting(level, previousLevel);
            // Every numeric setting reads any numeric type, as the CLI does;
            // a value an integer setting cannot hold keeps the previous one.
            const TfToken samples("prism:sampling:samples");
            const TfToken indirect("prism:sampling:indirectClamp");
            const VtValue previousSamples = delegate.GetRenderSetting(samples);
            const VtValue previousIndirect = delegate.GetRenderSetting(indirect);
            delegate.SetRenderSetting(samples, VtValue(64.0f));
            delegate.SetRenderSetting(indirect, VtValue(10.0));
            Require(delegate.GetRenderSetting(samples).UncheckedGet<int>() == 64 &&
                        delegate.GetRenderSetting(indirect).UncheckedGet<float>() == 10.0f,
                    "A float sample count or a double indirect clamp was not applied");
            delegate.SetRenderSetting(samples, VtValue(1e300));
            delegate.SetRenderSetting(level, VtValue(std::nan("")));
            Require(delegate.GetRenderSetting(samples).UncheckedGet<int>() == 64 &&
                        delegate.GetRenderSetting(indirect).UncheckedGet<float>() == 10.0f &&
                        delegate.GetRenderSetting(level).UncheckedGet<int>() == previousLevel.UncheckedGet<int>(),
                    "A number its integer setting cannot hold replaced the previous value");
            // Unset, so the settings prim below drives samples again.
            delegate.SetRenderSetting(samples, VtValue());
            delegate.SetRenderSetting(indirect, previousIndirect);
        }
        // Denoising (docs/denoising.md): on in the viewport (with a denoiser), every 16 passes, high quality
        // with prefiltered guides; the denoised AOV is RGBA like the colour.
        {
            const TfToken denoise("prism:denoise:enabled"), interval("prism:denoise:interval");
            const TfToken quality("prism:denoise:quality"), prefilter("prism:denoise:prefilter");
            Require(delegate.GetRenderSetting(denoise).UncheckedGet<bool>() == prism::defaults::ViewportDenoise() &&
                        delegate.GetRenderSetting(interval).UncheckedGet<int>() == 16 &&
                        delegate.GetRenderSetting(quality).UncheckedGet<std::string>() == "high" &&
                        delegate.GetRenderSetting(prefilter).UncheckedGet<bool>(),
                    "Denoise defaults are not the viewport's, 16 passes, high, prefiltered");
            bool described = false;
            for (auto const &descriptor : delegate.AllRenderSettingDescriptors())
                described |= descriptor.key == quality;
            Require(described, "prism:denoise:quality has no descriptor");
            delegate.SetRenderSetting(denoise, VtValue(true));
            delegate.SetRenderSetting(interval, VtValue(0));
            delegate.SetRenderSetting(quality, VtValue(TfToken("fast")));
            delegate.SetRenderSetting(prefilter, VtValue(false));
            Require(delegate.GetRenderSetting(denoise).UncheckedGet<bool>() &&
                        delegate.GetRenderSetting(interval).UncheckedGet<int>() == 1 &&
                        delegate.GetRenderSetting(quality).UncheckedGet<std::string>() == "fast" &&
                        !delegate.GetRenderSetting(prefilter).UncheckedGet<bool>(),
                    "Denoise settings were not applied (or the interval not clamped to 1)");
            delegate.SetRenderSetting(quality, VtValue(std::string("best")));
            Require(delegate.GetRenderSetting(quality).UncheckedGet<std::string>() == "fast",
                    "An unknown denoise quality replaced the previous one");
            delegate.SetRenderSetting(denoise, VtValue(std::string("aov")));
            Require(delegate.GetRenderSetting(denoise).UncheckedGet<bool>(),
                    "A non-bool prism:denoise:enabled replaced the previous value");
            delegate.SetRenderSetting(denoise, VtValue(false));
            delegate.SetRenderSetting(interval, VtValue(16));
            delegate.SetRenderSetting(quality, VtValue(std::string("high")));
            delegate.SetRenderSetting(prefilter, VtValue(true));
            // The denoiser's memory: 0 is no limit, a smaller limit than 512 is 512.
            const TfToken memory("prism:denoise:memoryBudgetMiB");
            const VtValue previousMemory = delegate.GetRenderSetting(memory);
            for (auto const &[given, held] : {std::pair(2048, 2048), std::pair(0, 0), std::pair(512, 512), std::pair(1, 512)}) {
                delegate.SetRenderSetting(memory, VtValue(given));
                Require(delegate.GetRenderSetting(memory).UncheckedGet<int>() == held,
                        "The denoiser memory " + std::to_string(given) + " is not held as " + std::to_string(held));
            }
            delegate.SetRenderSetting(memory, VtValue(-1));
            Require(delegate.GetRenderSetting(memory).UncheckedGet<int>() == 512,
                    "A negative denoiser memory replaced the previous value");
            delegate.SetRenderSetting(memory, previousMemory);
            const HdAovDescriptor aov = delegate.GetDefaultAovDescriptor(TfToken("denoised"));
            Require(aov.format == HdFormatFloat32Vec4 && aov.clearValue.IsHolding<GfVec4f>(),
                    "The denoised AOV is not float RGBA");
        }
        delegate.SetRenderSetting(hiddenBudget, VtValue(12));
        Require(delegate.GetRenderSetting(hiddenBudget).UncheckedGet<int>() == 12,
                "Hidden geometry budget was not applied");
        delegate.SetRenderSetting(hiddenBudget, VtValue(-1));
        delegate.SetRenderSetting(hiddenBudget, VtValue(2.0f));
        delegate.SetRenderSetting(hiddenBudget, VtValue(std::string("2")));
        Require(delegate.GetRenderSetting(hiddenBudget).UncheckedGet<int>() == 12,
                "Invalid hidden geometry budget replaced the previous value");
        delegate.SetRenderSetting(hiddenBudget, VtValue(0));
        {
            // Hydra's enableInteractive: true by default, a host's false
            // sticks, an empty value restores the default; prism:preview:enabled
            // is a separate switch.
            const TfToken interactive = HdRenderSettingsTokens->enableInteractive;
            const TfToken preview("prism:preview:enabled");
            Require(delegate.GetRenderSetting(interactive) == VtValue(true), "enableInteractive is not true by default");
            delegate.SetRenderSetting(interactive, VtValue(false));
            Require(delegate.GetRenderSetting(interactive) == VtValue(false), "enableInteractive false was not applied");
            Require(delegate.GetRenderSetting(preview) == VtValue(true),
                    "enableInteractive changed prism:preview:enabled");
            delegate.SetRenderSetting(interactive, VtValue());
            Require(delegate.GetRenderSetting(interactive) == VtValue(true), "an empty enableInteractive did not reset");
            delegate.SetRenderSetting(preview, VtValue(false));
            Require(delegate.GetRenderSetting(preview) == VtValue(false), "prism:preview:enabled false was not applied");
            delegate.SetRenderSetting(preview, VtValue());
            Require(delegate.GetRenderSetting(preview) == VtValue(true), "an empty prism:preview:enabled did not reset");
        }
        {
            // prism:denoise:enabled follows enableInteractive unless the host
            // or a prim sets it: on in an interactive host, off in a batch one.
            const TfToken interactive = HdRenderSettingsTokens->enableInteractive;
            const TfToken denoise("prism:denoise:enabled");
            const bool viewport = prism::defaults::ViewportDenoise();
            auto denoised = [&](PrismTaskDelegate const &d) { return d.GetRenderSetting(denoise) == VtValue(true); };
            PrismTaskDelegate host;
            host.SetTerminalSceneIndex(AsPlugin(index));
            Require(denoised(host) == viewport, "an interactive host does not get the viewport denoise default");
            host.SetRenderSetting(interactive, VtValue(false));
            Require(!denoised(host), "a batch host (enableInteractive false) is denoised by default");
            host.SetRenderSetting(interactive, VtValue(true));
            Require(denoised(host) == viewport, "enableInteractive true did not restore the viewport denoise");
            // Explicit host values win both ways, set before or after.
            host.SetRenderSetting(denoise, VtValue(true));
            host.SetRenderSetting(interactive, VtValue(false));
            Require(denoised(host), "an explicit denoise true was dropped by enableInteractive false");
            host.SetRenderSetting(denoise, VtValue(false));
            host.SetRenderSetting(interactive, VtValue(true));
            Require(!denoised(host), "an explicit denoise false was dropped by enableInteractive true");
            // Unset: the default for the current mode.
            host.SetRenderSetting(interactive, VtValue(false));
            host.SetRenderSetting(denoise, VtValue());
            Require(!denoised(host), "an unset denoise in a batch host is on");
            host.SetRenderSetting(interactive, VtValue(true));
            Require(denoised(host) == viewport, "an unset denoise in an interactive host is not the default");

            // A prim's value also wins over the mode's default.
            auto prims = TfCreateRefPtr(new CountingSceneIndex());
            prims->Add(SdfPath::AbsoluteRootPath(), TfToken(), HdRetainedContainerDataSource::New());
            HdRenderSettingsSchema::Builder builder;
            builder.SetNamespacedSettings(HdRetainedContainerDataSource::New(
                       denoise, HdRetainedTypedSampledDataSource<bool>::New(true)))
                .SetActive(HdRetainedTypedSampledDataSource<bool>::New(true));
            prims->Add(SdfPath("/Settings"), HdPrimTypeTokens->renderSettings,
                       HdRetainedContainerDataSource::New(HdRenderSettingsSchema::GetSchemaToken(), builder.Build()));
            PrismTaskDelegate authored;
            authored.SetTerminalSceneIndex(AsPlugin(prims));
            authored.Update();
            authored.SetRenderSetting(interactive, VtValue(false));
            Require(denoised(authored), "a prim's denoise true was dropped by enableInteractive false");
        }
        {
            // prism:preview:mode follows enableInteractive like the denoise
            // default: filtered in an interactive host, pathTraced in a batch one;
            // a host or prim value wins, a value that is not a mode is ignored.
            const TfToken interactive = HdRenderSettingsTokens->enableInteractive;
            const TfToken mode("prism:preview:mode");
            auto pathTraced = [&](PrismTaskDelegate const &d) {
                return d.GetRenderSetting(mode) == VtValue(std::string("pathTraced"));
            };
            auto filtered = [&](PrismTaskDelegate const &d) {
                return d.GetRenderSetting(mode) == VtValue(std::string("filtered"));
            };
            PrismTaskDelegate host;
            host.SetTerminalSceneIndex(AsPlugin(index));
            Require(filtered(host), "an interactive host's preview is not filtered by default");
            host.SetRenderSetting(interactive, VtValue(false));
            Require(pathTraced(host), "a batch host's preview mode is not pathTraced");
            host.SetRenderSetting(interactive, VtValue(true));
            Require(filtered(host), "enableInteractive true did not restore the filtered preview");
            for (char const *unknown : {"nonsense", "direct", "approximate"}) {
                WarningCatcher warnings;
                host.SetRenderSetting(mode, VtValue(std::string(unknown)));
                Require(warnings.messages == std::vector<std::string>{"PrismRT: prism:preview:mode takes filtered or "
                                                                      "pathTraced; retaining the previous value"},
                        std::string("no message for the unknown preview mode ") + unknown);
                Require(filtered(host), std::string("an unknown preview mode replaced the mode: ") + unknown);
                host.SetRenderSetting(interactive, VtValue(false));
                Require(pathTraced(host), std::string("an unknown preview mode was taken as explicit: ") + unknown);
                host.SetRenderSetting(interactive, VtValue(true));
            }
            // Explicit host values win both ways, even at the current value.
            host.SetRenderSetting(mode, VtValue(TfToken("pathTraced")));
            host.SetRenderSetting(interactive, VtValue(true));
            Require(pathTraced(host), "an explicit pathTraced preview was dropped by enableInteractive true");
            host.SetRenderSetting(mode, VtValue(std::string("filtered")));
            host.SetRenderSetting(interactive, VtValue(false));
            Require(filtered(host), "an explicit filtered preview was dropped by enableInteractive false");
            host.SetRenderSetting(interactive, VtValue(true));
            host.SetRenderSetting(mode, VtValue());
            Require(filtered(host), "an unset preview mode in an interactive host is not filtered");
            host.SetRenderSetting(interactive, VtValue(false));
            Require(pathTraced(host), "an unset preview mode in a batch host is not pathTraced");
            host.SetRenderSetting(interactive, VtValue(true));

            // The filtered preview's size and hold.
            const TfToken minScale("prism:preview:minScale"), holdSamples("prism:preview:holdSamples");
            // A tenth of the view in an interactive host, half of it in a
            // batch host, unless the host sets it.
            Require(host.GetRenderSetting(minScale) == VtValue(0.1f),
                    "the interactive preview's floor is not a tenth of the view");
            host.SetRenderSetting(interactive, VtValue(false));
            Require(host.GetRenderSetting(minScale) == VtValue(0.5f), "a batch host's preview floor is not half the view");
            host.SetRenderSetting(interactive, VtValue(true));
            Require(host.GetRenderSetting(minScale) == VtValue(0.1f), "enableInteractive true did not restore 0.1");
            host.SetRenderSetting(minScale, VtValue(0.3f));
            host.SetRenderSetting(interactive, VtValue(false));
            Require(host.GetRenderSetting(minScale) == VtValue(0.3f), "enableInteractive changed the host's minScale");
            host.SetRenderSetting(interactive, VtValue(true));
            host.SetRenderSetting(minScale, VtValue());
            Require(host.GetRenderSetting(minScale) == VtValue(0.1f), "an unset minScale is not the interactive default");
            host.SetRenderSetting(minScale, VtValue(0.01f));
            Require(host.GetRenderSetting(minScale) == VtValue(0.1f), "prism:preview:minScale is not clamped to 0.1");
            host.SetRenderSetting(minScale, VtValue(4.0));
            Require(host.GetRenderSetting(minScale) == VtValue(1.0f), "prism:preview:minScale is not clamped to 1");
            Require(host.GetRenderSetting(holdSamples) == VtValue(0), "previews are held by default");
            host.SetRenderSetting(holdSamples, VtValue(-3));
            Require(host.GetRenderSetting(holdSamples) == VtValue(0), "a negative hold was kept");
            host.SetRenderSetting(holdSamples, VtValue(4));
            Require(host.GetRenderSetting(holdSamples) == VtValue(4), "prism:preview:holdSamples was not applied");

            // A prim's mode also wins over the default.
            auto prims = TfCreateRefPtr(new CountingSceneIndex());
            prims->Add(SdfPath::AbsoluteRootPath(), TfToken(), HdRetainedContainerDataSource::New());
            HdRenderSettingsSchema::Builder builder;
            builder.SetNamespacedSettings(HdRetainedContainerDataSource::New(
                       mode, HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("filtered"))))
                .SetActive(HdRetainedTypedSampledDataSource<bool>::New(true));
            prims->Add(SdfPath("/Settings"), HdPrimTypeTokens->renderSettings,
                       HdRetainedContainerDataSource::New(HdRenderSettingsSchema::GetSchemaToken(), builder.Build()));
            PrismTaskDelegate authored;
            authored.SetTerminalSceneIndex(AsPlugin(prims));
            authored.Update();
            authored.SetRenderSetting(interactive, VtValue(false));
            Require(filtered(authored), "a prim's filtered preview was dropped by enableInteractive false");
        }
        delegate.Update();
        Require(delegate.GetRenderSetting(TfToken("prism:sampling:samples"))
                    .UncheckedGet<int>() == 23,
                "Cached settings order changed the prior reverse-child precedence");

        index->ReplaceSettings(world.AppendChild(TfToken("M")), 31);
        const size_t childrenBeforeSync =
            index->getChildCalls.load(std::memory_order_relaxed);
        const size_t primsBeforeSync =
            index->getPrimCalls.load(std::memory_order_relaxed);
        delegate.Update();
        const size_t primQueries = index->getPrimCalls.load(
            std::memory_order_relaxed) - primsBeforeSync;
        Require(index->getChildCalls.load(std::memory_order_relaxed) ==
                    childrenBeforeSync,
                "Settings sync traversed scene-index children");
        // At most the three cached settings prims (up to the first active
        // one) and the root's scene globals (no active render settings path
        // in this scene index).
        Require(primQueries >= 2 && primQueries <= 4,
                "Settings sync queried more than the cached settings prims");
        Require(delegate.GetRenderSetting(TfToken("prism:sampling:samples"))
                    .UncheckedGet<int>() == 31,
                "Dirty active settings value was not synchronized");

        // The descriptor list is the settings table: grouped keys, labels
        // prefixed with their group, one descriptor per entry, in order.
        {
            const auto descriptors = delegate.AllRenderSettingDescriptors();
            Require(descriptors.size() == prism::settings::kTableSize,
                    "The descriptor list does not hold one descriptor per table entry");
            for (size_t i = 0; i < descriptors.size(); ++i) {
                Require(descriptors[i].key == TfToken(prism::settings::kTable[i].key),
                        "Descriptor " + std::to_string(i) + " is not the table's " +
                            prism::settings::kTable[i].key);
                Require(descriptors[i].name == prism::settings::Label(prism::settings::kTable[i]),
                        "Descriptor label of " + descriptors[i].key.GetString() +
                            " is not its group's title and label");
                Require(!descriptors[i].defaultValue.IsEmpty(),
                        descriptors[i].key.GetString() + " has no default");
            }
            // Hosts get every setting by default; PRISM_HYDRA_SETTINGS=basic gives
            // the everyday settings, in table order, the same descriptors as the
            // full list's; any other value warns and means the full list.
            SetHydraSettings(nullptr);
            {
                const auto listed = delegate.GetRenderSettingDescriptors();
                Require(listed.size() == descriptors.size(), "The default host descriptors are not every setting");
                for (size_t i = 0; i < listed.size(); ++i)
                    Require(listed[i].key == descriptors[i].key, "The default host descriptors are reordered");
            }
            for (const char *value : {"all", "ALL", "unknown", ""}) {
                SetHydraSettings(value);
                Require(delegate.GetRenderSettingDescriptors().size() == descriptors.size(),
                        std::string("PRISM_HYDRA_SETTINGS=") + value + " does not list every setting");
            }
            SetHydraSettings("Basic");
            const auto everyday = delegate.GetRenderSettingDescriptors();
            size_t next = 0, expected = 0;
            for (size_t i = 0; i < prism::settings::kTableSize; ++i)
                if (prism::settings::kTable[i].list == prism::settings::List::everyday) {
                    ++expected;
                    Require(next < everyday.size() && everyday[next].key == descriptors[i].key &&
                                everyday[next].name == descriptors[i].name &&
                                everyday[next].defaultValue == descriptors[i].defaultValue,
                            std::string("The everyday descriptors lack or reorder ") + prism::settings::kTable[i].key);
                    ++next;
                }
            Require(everyday.size() == expected && expected > 0 && expected < descriptors.size(),
                    "The basic host descriptors are not exactly the everyday settings");
            SetHydraSettings(nullptr);
            // Hidden from the host list, a setting still applies and resets.
            const TfToken sobol(prism::settings::key::sobolGroups);
            delegate.SetRenderSetting(sobol, VtValue(9));
            Require(delegate.GetRenderSetting(sobol).UncheckedGet<int>() == 9, "A non-everyday setting was not applied");
            delegate.SetRenderSetting(sobol, VtValue());
            Require(delegate.GetRenderSetting(sobol).UncheckedGet<int>() == 4, "A non-everyday setting did not reset");
            // The read-only full list, for hosts listing every setting.
            const VtValue json = delegate.GetRenderSetting(TfToken(prism::settings::key::settingDescriptors));
            Require(json.IsHolding<std::string>() && json.UncheckedGet<std::string>() ==
                                                         delegate.SettingDescriptorsJson(),
                    "prism:device:settingDescriptors is not the JSON list");
            const std::string text = json.UncheckedGet<std::string>();
            for (prism::settings::Entry const &entry : prism::settings::kTable)
                Require(text.find("{\"key\": \"" + std::string(entry.key) + "\"") != std::string::npos,
                        std::string("The JSON list lacks ") + entry.key);
            Require(text.find("\"choices\": [\"auto\", \"on\", \"off\"]") != std::string::npos,
                    "The JSON list lacks the table's choices");
            // The numeric ranges: each listed setting is numeric, its default
            // lies inside its range (the soft one too), the JSON carries the
            // bounds, and the values the setting clamps to are the range's.
            // A value outside is refused (the previous value stays) by the
            // settings below; every other setting clamps.
            const std::set<std::string> refusesBelow = {
                prism::settings::key::hiddenGeometryBudgetMiB, prism::settings::key::gpuTexturePrecision,
                prism::settings::key::cacheBudgetGB, prism::settings::key::shaderCacheBudgetGB,
                prism::settings::key::sessionCacheGB, prism::settings::key::cacheMinFreeGB,
                prism::settings::key::cacheMaxAgeDays, prism::settings::key::shaderCacheMaxAgeDays,
                prism::settings::key::cacheRecentUseHours, prism::settings::key::cpuReservedThreads,
                prism::settings::key::denoiseMemoryBudgetMiB, prism::settings::key::textureSizeLimit,
                prism::settings::key::viewportTextureSizeLimit};
            WarningCatcher refusals;
            for (prism::settings::Range const &range : prism::settings::kRanges) {
                const std::string name = range.key;
                const TfToken token(range.key);
                const VtValue before = delegate.GetRenderSetting(token);
                const bool isInt = before.IsHolding<int>();
                Require(isInt || before.IsHolding<float>(), name + " has a range but is not an int or float");
                const double value = isInt ? before.UncheckedGet<int>() : before.UncheckedGet<float>();
                const auto bound = [](double b) { return !std::isnan(b); };
                if (bound(range.min)) Require(value >= range.min, name + ": the default is below min");
                if (bound(range.max)) Require(value <= range.max, name + ": the default is above max");
                if (bound(range.softMin)) Require(value >= range.softMin, name + ": the default is below softMin");
                if (bound(range.softMax)) Require(value <= range.softMax, name + ": the default is above softMax");
                if (bound(range.min) && bound(range.max)) Require(range.min <= range.max, name + ": min above max");
                if (bound(range.softMin) && bound(range.min))
                    Require(range.softMin >= range.min, name + ": softMin below min");
                if (bound(range.softMax) && bound(range.max))
                    Require(range.softMax <= range.max, name + ": softMax above max");
                if (bound(range.softMin) && bound(range.softMax))
                    Require(range.softMin < range.softMax, name + ": softMin not below softMax");
                if (bound(range.step)) Require(range.step > 0, name + ": step is not positive");
                Require(bound(range.min) || bound(range.max) || bound(range.softMin) || bound(range.softMax) ||
                            bound(range.step), name + ": a range without a bound");
                const std::string::size_type at = text.find("{\"key\": \"" + name + "\"");
                const std::string::size_type end = text.find('}', at);
                Require(at != std::string::npos, name + ": not in the JSON list");
                const std::string entry = text.substr(at, end - at);
                for (const char *field : {"min", "max", "softMin", "softMax", "step"}) {
                    const double b = std::string(field) == "min" ? range.min
                        : std::string(field) == "max" ? range.max
                        : std::string(field) == "softMin" ? range.softMin
                        : std::string(field) == "softMax" ? range.softMax : range.step;
                    Require((entry.find(std::string("\"") + field + "\": ") != std::string::npos) == bound(b),
                            name + ": the JSON's " + field + " does not follow the table");
                }
                const auto make = [&](double v) { return isInt ? VtValue(int(v)) : VtValue(float(v)); };
                // A float setting holds its bounds as floats (0.1 is not exact).
                const auto held = [&](double b) { return isInt ? b : double(float(b)); };
                const auto read = [&] {
                    const VtValue v = delegate.GetRenderSetting(token);
                    return isInt ? double(v.UncheckedGet<int>()) : double(v.UncheckedGet<float>());
                };
                if (bound(range.min)) {
                    delegate.SetRenderSetting(token, make(range.min));
                    Require(read() == held(range.min), name + ": min is not accepted");
                    delegate.SetRenderSetting(token, before);
                    delegate.SetRenderSetting(token, make(range.min - 1));
                    Require(read() == (refusesBelow.count(name) ? value : held(range.min)),
                            name + ": a value below min is not clamped (or refused) as the range says");
                }
                if (bound(range.max)) {
                    delegate.SetRenderSetting(token, before);
                    delegate.SetRenderSetting(token, make(range.max));
                    Require(read() == held(range.max), name + ": max is not accepted");
                    if (range.max < prism::settings::kIntMax) {
                        delegate.SetRenderSetting(token, before);
                        delegate.SetRenderSetting(token, make(range.max + 1));
                        const bool refused = name == prism::settings::key::gpuTexturePrecision ||
                                             name == prism::settings::key::cpuReservedThreads;
                        Require(read() == (refused ? value : held(range.max)),
                                name + ": a value above max is not clamped (or refused) as the range says");
                    }
                }
                delegate.SetRenderSetting(token, before);
                Require(read() == value, name + ": did not return to its default");
            }
            // Settings the delegate leaves unbounded have no entry, and
            // strings and booleans never do.
            for (prism::settings::Range const &range : prism::settings::kRanges)
                Require(prism::settings::Find(range.key), std::string("A range for an unlisted setting ") + range.key);
            Require(text.find("\"min\": ") != std::string::npos, "The JSON list has no ranges");
        }
        // A prism: attribute of the active settings prim that no setting uses
        // (an old name) warns once, naming it; the settings next to it apply.
        {
            auto staleIndex = TfCreateRefPtr(new CountingSceneIndex());
            const SdfPath render("/Render");
            staleIndex->Add(root, TfToken(), HdRetainedContainerDataSource::New());
            staleIndex->Add(render, HdPrimTypeTokens->renderSettings,
                            NamedSettingsData({{TfToken("prism:maxDepth"), 3},
                                               {TfToken("prism:sampling:samples"), 5}}));
            WarningCatcher catcher;
            PrismTaskDelegate staleDelegate;
            staleDelegate.SetTerminalSceneIndex(AsPlugin(staleIndex));
            staleDelegate.Update();
            size_t named = 0;
            for (std::string const &message : catcher.messages)
                named += message.find("unknown render setting prism:maxDepth") != std::string::npos;
            Require(named == 1, "An unknown prism: attribute did not warn exactly once");
            Require(catcher.messages.size() == 1, "A known setting warned as unknown");
            Require(staleDelegate.GetRenderSetting(TfToken("prism:sampling:samples"))
                        .UncheckedGet<int>() == 5,
                    "A setting next to an unknown attribute was not applied");
            Require(staleDelegate.GetRenderSetting(TfToken("prism:paths:maxDepth"))
                        .UncheckedGet<int>() == 32,
                    "The unknown attribute changed a setting");
            staleIndex->Dirty(render, HdRenderSettingsSchema::GetNamespacedSettingsLocator());
            staleDelegate.Update();
            Require(catcher.messages.size() == 1, "An unknown attribute warned again on a later sync");
        }
        // The backdrop turned on without an up axis (hosts set it after the
        // style, or keep the Y default) warns nothing.
        {
            auto backdropIndex = TfCreateRefPtr(new CountingSceneIndex());
            backdropIndex->Add(root, TfToken(), HdRetainedContainerDataSource::New());
            WarningCatcher catcher;
            PrismTaskDelegate backdropDelegate;
            backdropDelegate.SetTerminalSceneIndex(PrismTransportFilter::New(
                PrismBackdropSceneIndex::New(backdropIndex), std::make_shared<prism::hydra::TaskContext>()));
            backdropDelegate.SetRenderSetting(TfToken("prism:geometry:backdrop"), VtValue(std::string("light")));
            backdropDelegate.Update();
            Require(backdropDelegate.GetRenderSetting(TfToken("prism:geometry:backdrop"))
                        .UncheckedGet<std::string>() == "light",
                    "prism:geometry:backdrop was not applied");
            for (std::string const &message : catcher.messages)
                Require(message.find("backdrop") == std::string::npos,
                        "Turning the backdrop on warned: " + message);
        }

        // The backdrop shape: wall applies; an unknown name warns and keeps
        // the shape.
        {
            WarningCatcher catcher;
            PrismTaskDelegate shapeDelegate;
            TfToken const shapeKey("prism:geometry:backdropShape");
            Require(shapeDelegate.GetRenderSetting(shapeKey).UncheckedGet<std::string>() == "cyclorama",
                    "The backdrop shape did not default to cyclorama");
            shapeDelegate.SetRenderSetting(shapeKey, VtValue(std::string("wall")));
            Require(shapeDelegate.GetRenderSetting(shapeKey).UncheckedGet<std::string>() == "wall",
                    "prism:geometry:backdropShape wall was not applied");
            Require(catcher.messages.empty(), "A valid backdrop shape warned");
            shapeDelegate.SetRenderSetting(shapeKey, VtValue(std::string("curved")));
            Require(shapeDelegate.GetRenderSetting(shapeKey).UncheckedGet<std::string>() == "wall",
                    "An unknown backdrop shape changed the shape");
            Require(catcher.messages.size() == 1 && catcher.messages[0].find("backdropShape") != std::string::npos,
                    "An unknown backdrop shape did not warn once");
        }

        // The curve acceleration: compact applies; an unknown name warns and keeps it.
        {
            WarningCatcher catcher;
            PrismTaskDelegate curveDelegate;
            TfToken const curveKey("prism:geometry:curveAcceleration");
            curveDelegate.SetRenderSetting(curveKey, VtValue(std::string("compact")));
            Require(curveDelegate.GetRenderSetting(curveKey).UncheckedGet<std::string>() == "compact",
                    "prism:geometry:curveAcceleration compact was not applied");
            Require(catcher.messages.empty(), "A valid curve acceleration warned");
            curveDelegate.SetRenderSetting(curveKey, VtValue(std::string("exact")));
            Require(curveDelegate.GetRenderSetting(curveKey).UncheckedGet<std::string>() == "compact",
                    "An unknown curve acceleration changed the setting");
            Require(catcher.messages.size() == 1 && catcher.messages[0].find("prism:geometry:curveAcceleration") != std::string::npos,
                    "An unknown curve acceleration did not warn once");
        }

        // The backdrop's light bounce, as its shape.
        {
            WarningCatcher catcher;
            PrismTaskDelegate bounceDelegate;
            TfToken const bounceKey("prism:geometry:backdropLightBounce");
            auto bounce = [&] { return bounceDelegate.GetRenderSetting(bounceKey).UncheckedGet<std::string>(); };
            Require(bounce() == prism::BackdropLightBounceName(prism::BackdropOptions{}.lightBounce),
                    "The backdrop's light bounce has another default than the SDK's");
            for (std::string const value : {"neutral", "color"}) {
                bounceDelegate.SetRenderSetting(bounceKey, VtValue(value));
                Require(bounce() == value, "prism:geometry:backdropLightBounce " + value + " was not applied");
            }
            Require(catcher.messages.empty(), "A valid light bounce warned");
            bounceDelegate.SetRenderSetting(bounceKey, VtValue(std::string("grey")));
            Require(bounce() == "color" && catcher.messages.size() == 1 &&
                        catcher.messages[0].find("backdropLightBounce") != std::string::npos,
                    "An unknown light bounce was applied or did not warn once");
        }

        auto dirtyIndex = TfCreateRefPtr(new CountingSceneIndex());
        dirtyIndex->Add(root, TfToken(), HdRetainedContainerDataSource::New());
        dirtyIndex->Add(SdfPath("/Mesh"), HdPrimTypeTokens->mesh,
                        HdRetainedContainerDataSource::New());
        dirtyIndex->Add(SdfPath("/Mesh/Subset"), HdPrimTypeTokens->geomSubset,
                        HdRetainedContainerDataSource::New());
        PrismTaskDelegate dirtyDelegate;
        dirtyDelegate.SetTerminalSceneIndex(AsPlugin(dirtyIndex));
        auto stat = [](VtDictionary const &stats, char const *name) {
            auto const found = stats.find(name);
            return found != stats.end() && found->second.IsHolding<int64_t>()
                ? found->second.UncheckedGet<int64_t>() : int64_t{0};
        };
        VtDictionary const beforeSubset = dirtyDelegate.GetRenderStats();
        dirtyIndex->Dirty(SdfPath("/Mesh/Subset"), HdDataSourceLocator(
            {TfToken("geomSubset"), TfToken("indices")}));
        VtDictionary const afterSubset = dirtyDelegate.GetRenderStats();
        Require(stat(afterSubset, "prototypeInvalidations") ==
                    stat(beforeSubset, "prototypeInvalidations") + 1,
                "geomSubset indices dirtiness was not mapped to prototype");
        dirtyIndex->Dirty(SdfPath("/Mesh/Subset"), HdDataSourceLocator(
            {TfToken("geomSubset"), TfToken("elementType")}));
        VtDictionary const afterElementType = dirtyDelegate.GetRenderStats();
        Require(stat(afterElementType, "prototypeInvalidations") ==
                    stat(afterSubset, "prototypeInvalidations") + 1,
                "geomSubset elementType dirtiness was not mapped to prototype");
        dirtyIndex->Dirty(SdfPath("/Mesh/Subset"),
            HdMaterialBindingsSchema::GetDefaultLocator());
        VtDictionary const afterBinding = dirtyDelegate.GetRenderStats();
        Require(stat(afterBinding, "materialInvalidations") ==
                    stat(afterSubset, "materialInvalidations") + 1,
                "root materialBindings dirtiness on geomSubset was not mapped to material");

        VtDictionary const beforeIgnored = dirtyDelegate.GetRenderStats();
        dirtyIndex->Dirty(SdfPath("/Mesh"), HdDataSourceLocator(
            {TfToken("extent")}));
        dirtyIndex->Dirty(SdfPath("/Mesh"), HdDataSourceLocator(
            {TfToken("displayStyle")}));
        VtDictionary const afterIgnored = dirtyDelegate.GetRenderStats();
        Require(stat(afterIgnored, "materialInvalidations") ==
                    stat(beforeIgnored, "materialInvalidations") &&
                stat(afterIgnored, "placementInvalidations") ==
                    stat(beforeIgnored, "placementInvalidations") &&
                stat(afterIgnored, "prototypeInvalidations") ==
                    stat(beforeIgnored, "prototypeInvalidations") &&
                stat(afterIgnored, "conservativeRebuilds") ==
                    stat(beforeIgnored, "conservativeRebuilds"),
                "extent/displayStyle dirtiness triggered snapshot invalidation");

        dirtyIndex->Dirty(SdfPath("/Mesh"), HdDataSourceLocator());
        VtDictionary const afterEmpty = dirtyDelegate.GetRenderStats();
        Require(stat(afterEmpty, "conservativeRebuilds") ==
                    stat(afterIgnored, "conservativeRebuilds") + 1,
                "empty dirty locator set did not retain conservative fallback");

        // Colour (docs/hydra_settings.md): renderingColorSpace as a render setting,
        // below the settings prim's; the AOVs' output space.
        {
            auto text = [](VtDictionary const &stats, char const *name) {
                auto const found = stats.find(name);
                return found != stats.end() && found->second.IsHolding<std::string>()
                    ? found->second.UncheckedGet<std::string>() : std::string();
            };
            const TfToken rendering = HdRenderSettingsPrimTokens->renderingColorSpace;
            const TfToken output("prism:color:outputSpace");
            const TfToken aovSpace("prism:color:aovColorSpace");
            auto aov = [&](PrismTaskDelegate &d) { return d.GetRenderSetting(aovSpace).UncheckedGet<std::string>(); };
            bool described = false;
            for (auto const &descriptor : dirtyDelegate.AllRenderSettingDescriptors())
                described |= descriptor.key == rendering || descriptor.key == output;
            Require(described, "renderingColorSpace and outputSpace have descriptors");
            Require(dirtyDelegate.GetRenderSetting(rendering).UncheckedGet<std::string>().empty() &&
                        aov(dirtyDelegate) == "Linear Rec.709 (sRGB)" &&
                        text(dirtyDelegate.GetRenderStats(), "prismWorkingColorSpace") == "Linear Rec.709 (sRGB)",
                    "Default: the linear Rec.709 working space, presented in it");
            dirtyDelegate.SetRenderSetting(rendering, VtValue(TfToken("lin_rec709_scene")));
            Require(dirtyDelegate.GetRenderSetting(rendering).UncheckedGet<std::string>() == "lin_rec709_scene" &&
                        text(dirtyDelegate.GetRenderStats(), "prismWorkingColorSpace") == "Linear Rec.709 (sRGB)",
                    "The renderingColorSpace render setting sets the working space");
            dirtyDelegate.SetRenderSetting(output, VtValue(std::string("working")));
            dirtyDelegate.SetRenderSetting(rendering, VtValue(std::string("lin_ap1_scene")));
            Require(aov(dirtyDelegate) == "ACEScg", "outputSpace working presents the working space");
            dirtyDelegate.SetRenderSetting(output, VtValue(std::string("lin_p3d65_scene")));
            Require(aov(dirtyDelegate) != "ACEScg" && aov(dirtyDelegate) != "Linear Rec.709 (sRGB)",
                    "outputSpace names another linear space: " + aov(dirtyDelegate));
            dirtyDelegate.SetRenderSetting(output, VtValue(std::string("no such space")));
            Require(aov(dirtyDelegate) == "ACEScg", "an unknown outputSpace takes the default (the working space)");
            dirtyDelegate.SetRenderSetting(output, VtValue(std::string()));

            // The settings prim's renderingColorSpace comes first.
            auto colorIndex = TfCreateRefPtr(new CountingSceneIndex());
            colorIndex->Add(root, TfToken(), HdRetainedContainerDataSource::New());
            colorIndex->Add(SdfPath("/Settings"), HdPrimTypeTokens->renderSettings,
                            SettingsData(8, TfToken("lin_ap1_scene")));
            PrismTaskDelegate colorDelegate;
            colorDelegate.SetTerminalSceneIndex(AsPlugin(colorIndex));
            colorDelegate.SetRenderSetting(rendering, VtValue(TfToken("lin_rec709_scene")));
            colorDelegate.Update();
            Require(text(colorDelegate.GetRenderStats(), "prismWorkingColorSpace") == "ACEScg" &&
                        aov(colorDelegate) == "ACEScg",
                    "The settings prim's renderingColorSpace wins over the render setting (and is the output space)");
            colorDelegate.SetRenderSetting(TfToken("prism:color:workingSpace"), VtValue(std::string("lin_rec709")));
            Require(text(colorDelegate.GetRenderStats(), "prismWorkingColorSpace") == "Linear Rec.709 (sRGB)" &&
                        aov(colorDelegate) == "Linear Rec.709 (sRGB)",
                    "prism:color:workingSpace wins; the output follows the working space");
        }
    } catch (std::exception const &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}

// prism:materials:mediaUnits: the environment variable (PRISM_MEDIA_UNITS) is the default, an
// authored or host-set value takes precedence over it, and an unusable value keeps the previous
// one. prism:materials:metersPerUnit keeps a host's value (0: the stage's, USD's 0.01 for the
// delegate), which scales the scene's media in auto media units only. Run with the variable unset
// and set (CTest).
int RunMediaUnitsSettingTests()
{
    try {
        const TfToken key(prism::settings::key::mediaUnits);
        const TfToken meters(prism::settings::key::metersPerUnit);
        auto current = [&key](PrismTaskDelegate const &delegate) {
            return delegate.GetRenderSetting(key).UncheckedGet<std::string>();
        };
        prism::materials::MediaUnits fromEnvironment = prism::materials::MediaUnits::Scene;
        if (const char *value = std::getenv("PRISM_MEDIA_UNITS"))
            prism::materials::ParseMediaUnits(value, &fromEnvironment);
        const std::string environmentName(prism::materials::MediaUnitsName(fromEnvironment));

        auto index = TfCreateRefPtr(new CountingSceneIndex());
        index->Add(SdfPath::AbsoluteRootPath(), TfToken(), HdRetainedContainerDataSource::New());
        PrismTaskDelegate delegate;
        delegate.SetTerminalSceneIndex(AsPlugin(index));

        Require(current(delegate) == environmentName,
                "The default of prism:materials:mediaUnits is not the environment's (" + environmentName + ")");
        bool described = false;
        for (auto const &descriptor : delegate.AllRenderSettingDescriptors())
            if (descriptor.key == key) {
                described = true;
                Require(descriptor.defaultValue.UncheckedGet<std::string>() == environmentName,
                        "The media units descriptor's default is not the environment's");
            }
        Require(described, "prism:materials:mediaUnits has no descriptor");

        for (const char *units : {"auto", "scene"}) {
            delegate.SetRenderSetting(key, VtValue(std::string(units)));
            Require(current(delegate) == units, std::string("The media units ") + units + " were not applied");
        }
        delegate.SetRenderSetting(key, VtValue(TfToken("auto")));
        Require(current(delegate) == "auto", "A token value was not applied");
        delegate.SetRenderSetting(key, VtValue(std::string("metres")));
        Require(current(delegate) == "auto", "An unknown value replaced the previous one");
        delegate.SetRenderSetting(key, VtValue(7));
        Require(current(delegate) == "auto", "A non-text value replaced the previous one");

        // The metres per unit: a double (as USD's own metersPerUnit) is read; a negative value is 0.
        Require(delegate.GetRenderSetting(meters).UncheckedGet<float>() == 0.0f,
                "The default metres per unit is not 0 (the stage's)");
        delegate.SetRenderSetting(meters, VtValue(0.01));
        Require(delegate.GetRenderSetting(meters).UncheckedGet<float>() == 0.01f, "A double metres per unit");
        delegate.SetRenderSetting(meters, VtValue(-1.0));
        Require(delegate.GetRenderSetting(meters).UncheckedGet<float>() == 0.0f, "A negative metres per unit");

        // The scene's media scale: 1 in scene units; the host's value, else USD's 0.01, in auto.
        prism::hydra::RenderSettings settings;
        settings.mediaUnits = prism::materials::MediaUnits::Scene;
        settings.metersPerUnit = 0.01f;
        Require(prism::hydra::MediaScale(settings) == 1.0f, "Scene media units scale media");
        settings.mediaUnits = prism::materials::MediaUnits::Auto;
        Require(prism::hydra::MediaScale(settings) == 0.01f, "Auto media units ignore the host's value");
        settings.metersPerUnit = 0.0f;
        Require(prism::hydra::MediaScale(settings) == 0.01f, "Auto media units without a value are not USD's 0.01");
        settings.metersPerUnit = 1.0f;
        Require(prism::hydra::MediaScale(settings) == 1.0f, "Auto media units in metres scale media");

        // Authored on a RenderSettings prim, with the variable's default below it.
        auto authored = TfCreateRefPtr(new CountingSceneIndex());
        authored->Add(SdfPath::AbsoluteRootPath(), TfToken(), HdRetainedContainerDataSource::New());
        const std::string other = fromEnvironment == prism::materials::MediaUnits::Auto ? "scene" : "auto";
        HdRenderSettingsSchema::Builder builder;
        builder.SetNamespacedSettings(HdRetainedContainerDataSource::New(
                   key, HdRetainedTypedSampledDataSource<std::string>::New(other)))
            .SetActive(HdRetainedTypedSampledDataSource<bool>::New(true));
        authored->Add(SdfPath("/Settings"), HdPrimTypeTokens->renderSettings,
                      HdRetainedContainerDataSource::New(HdRenderSettingsSchema::GetSchemaToken(), builder.Build()));
        PrismTaskDelegate authoredDelegate;
        authoredDelegate.SetTerminalSceneIndex(AsPlugin(authored));
        authoredDelegate.Update();
        Require(current(authoredDelegate) == other,
                "The authored prism:materials:mediaUnits did not take precedence over the environment");

        {
            // A value a setting cannot take keeps the previous one, warned once.
            const TfToken width("prism:geometry:defaultCurveWidth");
            const TfToken threads("prism:device:cpuReservedThreads");
            PrismTaskDelegate host;
            host.SetRenderSetting(width, VtValue(2.0f));
            host.SetRenderSetting(threads, VtValue(3));
            WarningCatcher warnings;
            for (int i = 0; i < 2; ++i) {
                host.SetRenderSetting(width, VtValue(0.0f));
                host.SetRenderSetting(threads, VtValue(-1));
            }
            Require(host.GetRenderSetting(width).UncheckedGet<float>() == 2.0f, "A zero curve width was applied");
            Require(host.GetRenderSetting(threads).UncheckedGet<int>() == 3, "Negative reserved threads were applied");
            Require(warnings.messages.size() == 2, "An invalid value was not warned exactly once");
            host.SetRenderSetting(threads, VtValue(int64_t(3000000000)));
            host.SetRenderSetting(threads, VtValue(std::numeric_limits<double>::infinity()));
            Require(host.GetRenderSetting(threads).UncheckedGet<int>() == 3, "Reserved threads above the range applied");
            Require(warnings.messages.size() == 4, "Reserved threads above the range were not warned");

            // A bad value is not explicit: a RenderSettings prim still applies.
            auto prims = TfCreateRefPtr(new CountingSceneIndex());
            prims->Add(SdfPath::AbsoluteRootPath(), TfToken(), HdRetainedContainerDataSource::New());
            HdRenderSettingsSchema::Builder values;
            values.SetNamespacedSettings(HdRetainedContainerDataSource::New(
                      threads, HdRetainedTypedSampledDataSource<int>::New(5)))
                .SetActive(HdRetainedTypedSampledDataSource<bool>::New(true));
            prims->Add(SdfPath("/Settings"), HdPrimTypeTokens->renderSettings,
                       HdRetainedContainerDataSource::New(HdRenderSettingsSchema::GetSchemaToken(), values.Build()));
            PrismTaskDelegate primDelegate;
            primDelegate.SetRenderSetting(threads, VtValue(-2));
            primDelegate.SetTerminalSceneIndex(AsPlugin(prims));
            primDelegate.Update();
            Require(primDelegate.GetRenderSetting(threads).UncheckedGet<int>() == 5,
                    "An invalid host value pinned the setting over the prim");
        }
    } catch (std::exception const &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}

// prism:hydra:gpuPresentation: on unless PRISM_HYDRA_GPU_PRESENTATION turns it off, an authored
// value takes precedence over the variable and the host's over both. Run with the variable unset
// and set (CTest).
int RunGpuPresentationSettingTests()
{
    try {
        const TfToken key(prism::settings::key::gpuPresentation);
        auto current = [&key](PrismTaskDelegate const &delegate) {
            return delegate.GetRenderSetting(key).UncheckedGet<bool>();
        };
        const char *variable = std::getenv("PRISM_HYDRA_GPU_PRESENTATION");
        const bool fromEnvironment = !variable || std::string(variable) != "0";
        const std::string environmentName = fromEnvironment ? "on" : "off";

        PrismTaskDelegate delegate;
        Require(current(delegate) == fromEnvironment, "The default of the GPU presentation is not " + environmentName);
        bool described = false;
        for (auto const &descriptor : delegate.AllRenderSettingDescriptors())
            if (descriptor.key == key) {
                described = true;
                Require(descriptor.defaultValue.IsHolding<bool>() &&
                            descriptor.defaultValue.UncheckedGet<bool>() == fromEnvironment,
                        "The GPU presentation descriptor's default is not " + environmentName);
            }
        Require(described, "prism:hydra:gpuPresentation has no descriptor");

        // The prim's value, then the host's, set before and after the render index exists.
        auto authored = TfCreateRefPtr(new CountingSceneIndex());
        authored->Add(SdfPath::AbsoluteRootPath(), TfToken(), HdRetainedContainerDataSource::New());
        HdRenderSettingsSchema::Builder builder;
        builder.SetNamespacedSettings(HdRetainedContainerDataSource::New(
                   key, HdRetainedTypedSampledDataSource<bool>::New(!fromEnvironment)))
            .SetActive(HdRetainedTypedSampledDataSource<bool>::New(true));
        authored->Add(SdfPath("/Settings"), HdPrimTypeTokens->renderSettings,
                      HdRetainedContainerDataSource::New(HdRenderSettingsSchema::GetSchemaToken(), builder.Build()));
        delegate.SetTerminalSceneIndex(AsPlugin(authored));
        delegate.Update();
        Require(current(delegate) != fromEnvironment, "The authored GPU presentation does not replace the variable's");
        delegate.SetRenderSetting(key, VtValue(fromEnvironment));
        Require(current(delegate) == fromEnvironment, "The host's GPU presentation does not replace the authored one");
        delegate.SetRenderSetting(key, VtValue(std::string("on")));
        Require(current(delegate) == fromEnvironment, "A text replaced the GPU presentation");

        PrismTaskDelegate early;
        early.SetRenderSetting(key, VtValue(!fromEnvironment));
        auto empty = TfCreateRefPtr(new CountingSceneIndex());
        empty->Add(SdfPath::AbsoluteRootPath(), TfToken(), HdRetainedContainerDataSource::New());
        early.SetTerminalSceneIndex(AsPlugin(empty));
        Require(current(early) != fromEnvironment, "A GPU presentation set before the render index is lost");
        early.SetRenderSetting(key, VtValue());
        Require(current(early) == fromEnvironment, "An empty value does not bring the default back");

        // The statistics: no preview lies on the GPU yet, with a reason only while it is on.
        for (bool on : {true, false}) {
            early.SetRenderSetting(key, VtValue(on));
            const VtDictionary stats = early.GetRenderStats();
            auto text = [&stats](const char *name) { return VtDictionaryGet<std::string>(stats, name); };
            Require(text("presentationPath") == "host", "A preview is said to lie on the GPU");
            Require(text("presentationFallbackReason").empty() != on, "The fallback's reason does not follow the setting");
        }
    } catch (std::exception const &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}

// prism:denoise:memoryBudgetMiB: the environment variable replaces the built-in default, an authored
// value takes precedence over the variable and the host's over both. Run with the variable unset
// and set (CTest).
int RunDenoiseMemorySettingTests()
{
    try {
        const TfToken key(prism::settings::key::denoiseMemoryBudgetMiB);
        auto current = [&key](PrismTaskDelegate const &delegate) {
            return delegate.GetRenderSetting(key).UncheckedGet<int>();
        };
        const char *variable = std::getenv("PRISM_DENOISE_MEMORY_BUDGET_MIB");
        const int fromEnvironment = variable ? std::atoi(variable) : prism::defaults::kDenoiseMemoryBudgetMiB;

        // The prim's value, then the host's.
        auto authored = TfCreateRefPtr(new CountingSceneIndex());
        authored->Add(SdfPath::AbsoluteRootPath(), TfToken(), HdRetainedContainerDataSource::New());
        HdRenderSettingsSchema::Builder builder;
        builder.SetNamespacedSettings(HdRetainedContainerDataSource::New(
                   key, HdRetainedTypedSampledDataSource<int>::New(1536)))
            .SetActive(HdRetainedTypedSampledDataSource<bool>::New(true));
        authored->Add(SdfPath("/Settings"), HdPrimTypeTokens->renderSettings,
                      HdRetainedContainerDataSource::New(HdRenderSettingsSchema::GetSchemaToken(), builder.Build()));
        PrismTaskDelegate delegate;
        Require(current(delegate) == fromEnvironment, "The denoiser's memory limit does not start from the default");
        delegate.SetTerminalSceneIndex(AsPlugin(authored));
        delegate.Update();
        Require(current(delegate) == 1536, "The authored memory limit does not replace the default");
        delegate.SetRenderSetting(key, VtValue(768));
        Require(current(delegate) == 768, "The host's memory limit does not replace the authored one");
        delegate.SetRenderSetting(key, VtValue(-1));
        Require(current(delegate) == 768, "A negative memory limit replaced the previous one");

        // The CLI: the flag, then the prim's value, then the variable, then the built-in default.
        auto commandLine = [&key](std::vector<std::string> flags, bool prim) {
            std::vector<std::string> storage{"PrismRT", "--scene", "scene.usda", "--camera", "/Camera"};
            storage.insert(storage.end(), flags.begin(), flags.end());
            std::vector<char *> argv;
            for (auto &argument : storage) argv.push_back(argument.data());
            cli::Options options = cli::parse(int(argv.size()), argv.data());
            VtDictionary settings;
            if (prim) settings[key.GetString()] = VtValue(1536);
            cli::applyRenderSettings(settings, options);
            cli::validate(options);
            return options.denoiseSettings.memoryBudgetMiB;
        };
        const std::string flag = "--denoise-memory-budget-mib";
        Require(commandLine({}, false) == fromEnvironment, "The CLI's memory limit does not start from the default");
        Require(commandLine({}, true) == 1536, "The CLI does not take the authored memory limit");
        Require(commandLine({flag, "768"}, true) == 768, "The flag does not replace the authored memory limit");
        Require(commandLine({flag, "0"}, true) == 0, "The flag cannot turn the memory limit off");
        bool refused = false;
        try {
            commandLine({flag, "-1"}, false);
        } catch (std::exception const &) {
            refused = true;
        }
        Require(refused, "The CLI takes a negative memory limit");
    } catch (std::exception const &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}

// prism:materials:textureSizeLimit and viewportTextureSizeLimit: the environment variable replaces
// the built-in default (no limit), an authored value takes precedence over the variable and the
// host's over both; an interactive host renders with the viewport's limit where one is set. Run
// with the variables unset and set (CTest).
int RunTextureSizeLimitSettingTests()
{
    try {
        const TfToken limit(prism::settings::key::textureSizeLimit);
        const TfToken viewport(prism::settings::key::viewportTextureSizeLimit);
        auto fromEnvironment = [](char const *name) {
            const char *variable = std::getenv(name);
            return variable ? std::atoi(variable) : 0;
        };
        const std::pair<TfToken, int> defaults[] = {
            {limit, fromEnvironment("PRISM_TEXTURE_SIZE_LIMIT")},
            {viewport, fromEnvironment("PRISM_VIEWPORT_TEXTURE_SIZE_LIMIT")}};
        for (auto const &[key, value] : defaults) {
            const std::string name = key.GetString();
            auto current = [&key = key](PrismTaskDelegate const &delegate) {
                return delegate.GetRenderSetting(key).UncheckedGet<int>();
            };
            // The prim's value, then the host's.
            auto authored = TfCreateRefPtr(new CountingSceneIndex());
            authored->Add(SdfPath::AbsoluteRootPath(), TfToken(), HdRetainedContainerDataSource::New());
            HdRenderSettingsSchema::Builder builder;
            builder.SetNamespacedSettings(HdRetainedContainerDataSource::New(
                       key, HdRetainedTypedSampledDataSource<int>::New(2048)))
                .SetActive(HdRetainedTypedSampledDataSource<bool>::New(true));
            authored->Add(SdfPath("/Settings"), HdPrimTypeTokens->renderSettings,
                          HdRetainedContainerDataSource::New(HdRenderSettingsSchema::GetSchemaToken(), builder.Build()));
            PrismTaskDelegate delegate;
            Require(current(delegate) == value, name + " does not start from the default");
            delegate.SetTerminalSceneIndex(AsPlugin(authored));
            delegate.Update();
            Require(current(delegate) == 2048, "The authored " + name + " does not replace the default");
            delegate.SetRenderSetting(key, VtValue(300));
            Require(current(delegate) == 300, "The host's " + name + " does not replace the authored one");
            delegate.SetRenderSetting(key, VtValue(-1));
            Require(current(delegate) == 300, "A negative " + name + " replaced the previous one");
            delegate.SetRenderSetting(key, VtValue(0));
            Require(current(delegate) == 0, name + " cannot be turned off");
        }

        // The limit a host's renders have.
        prism::hydra::RenderSettings settings;
        auto effective = [&settings](int all, int inViewport, bool interactive) {
            settings.textureSizeLimit = all;
            settings.viewportTextureSizeLimit = inViewport;
            settings.enableInteractive = interactive;
            return settings.EffectiveTextureSizeLimit();
        };
        Require(effective(0, 0, true) == 0 && effective(0, 0, false) == 0, "No limits limit");
        Require(effective(2048, 0, true) == 2048 && effective(2048, 0, false) == 2048,
                "The viewport does not take the limit of all renders");
        Require(effective(2048, 512, true) == 512 && effective(2048, 512, false) == 2048,
                "The viewport's limit is not the interactive host's alone");
        Require(effective(0, 512, true) == 512 && effective(0, 512, false) == 0,
                "A batch host takes the viewport's limit");
        Require(effective(512, 2048, true) == 2048, "The viewport's limit cannot be the larger one");

        // The CLI: the flag, then the prim's value, then the variable, then the built-in default. The
        // viewport's limit is not the command line's.
        auto commandLine = [&](std::vector<std::string> flags, bool prim) {
            std::vector<std::string> storage{"PrismRT", "--scene", "scene.usda", "--camera", "/Camera"};
            storage.insert(storage.end(), flags.begin(), flags.end());
            std::vector<char *> argv;
            for (auto &argument : storage) argv.push_back(argument.data());
            cli::Options options = cli::parse(int(argv.size()), argv.data());
            VtDictionary values;
            values[viewport.GetString()] = VtValue(64);
            if (prim) values[limit.GetString()] = VtValue(2048);
            cli::applyRenderSettings(values, options);
            cli::validate(options);
            return options.textureSizeLimit;
        };
        const std::string flag = "--texture-size-limit";
        Require(commandLine({}, false) == defaults[0].second, "The CLI's texture size limit does not start from the default");
        Require(commandLine({}, true) == 2048, "The CLI does not take the authored texture size limit");
        Require(commandLine({flag, "300"}, true) == 300, "The flag does not replace the authored texture size limit");
        Require(commandLine({flag, "0"}, true) == 0, "The flag cannot turn the texture size limit off");
        bool refused = false;
        try {
            commandLine({flag, "-1"}, false);
        } catch (std::exception const &) {
            refused = true;
        }
        Require(refused, "The CLI takes a negative texture size limit");
    } catch (std::exception const &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}

// One set of defaults (include/prism/defaults.h) for every front end: the
// CLI's options, the Hydra delegate's settings and their descriptors, and the
// C++ API's structs (Python's are the same structs; tests/python/test_defaults.py).
// With PRISM_* variables set (a second CTest run), every front end takes them.
int RunDefaultsDriftTests()
{
    try {
        namespace d = prism::defaults;
        namespace key = prism::settings::key;
        // The CLI, as `PrismRT --scene ... --camera ...` parses it.
        std::vector<std::string> storage{"PrismRT", "--scene", "scene.usda", "--camera", "/Camera"};
        std::vector<char *> argv;
        for (auto &argument : storage) argv.push_back(argument.data());
        const cli::Options cli = cli::parse(int(argv.size()), argv.data());
        // The delegate: its settings and the descriptors hosts show.
        const prism::hydra::RenderSettings hydra;
        auto index = TfCreateRefPtr(new CountingSceneIndex());
        index->Add(SdfPath::AbsoluteRootPath(), TfToken(), HdRetainedContainerDataSource::New());
        PrismTaskDelegate delegate;
        delegate.SetTerminalSceneIndex(AsPlugin(index));
        std::map<std::string, VtValue> descriptors;
        for (auto const &descriptor : delegate.AllRenderSettingDescriptors())
            descriptors[descriptor.key.GetString()] = descriptor.defaultValue;
        auto descriptor = [&](const char *name) {
            auto found = descriptors.find(name);
            Require(found != descriptors.end(), std::string("no descriptor for ") + name);
            return found->second;
        };
        // The C++ API (and Python, which binds these structs).
        const prism::SessionOptions session = prism::SessionOptions::FromEnvironment();
        const prism::RenderSettings &api = session.settings;
        const prism::SceneOptions scene = prism::SceneOptions::FromEnvironment();
        const prism::RenderSettings plain;
        const prism::SceneOptions plainScene;
        const prism::defaults::EnvironmentSettings &environment = prism::defaults::FromEnvironment();

        auto same = [](auto a, auto b, std::string const &what) {
            Require(a == b, what + " differs between front ends");
        };
        // Sampling and paths.
        for (int samples : {cli.samples, hydra.samples, api.samples, plain.samples,
                            descriptor(key::samples).UncheckedGet<int>()})
            same(samples, d::kSamplesPerPixel, "samples");
        for (float threshold : {cli.adaptiveThreshold, hydra.adaptiveThreshold, api.adaptiveThreshold,
                                descriptor(key::adaptiveThreshold).UncheckedGet<float>()})
            same(threshold, d::kAdaptiveThreshold, "adaptive threshold");
        for (int minimum : {cli.adaptiveMinSamples, hydra.adaptiveMinSamples, api.adaptiveMinSamples,
                            descriptor(key::adaptiveMinSamples).UncheckedGet<int>()})
            same(minimum, d::kAdaptiveMinSamples, "adaptive minimum samples");
        for (double limit : {cli.timeLimit, hydra.timeLimitSeconds, api.timeLimitSeconds})
            same(limit, d::kTimeLimitSeconds, "time limit");
        for (int depth : {cli.depth, hydra.maxDepth, api.maxDepth, descriptor(key::maxDepth).UncheckedGet<int>()})
            same(depth, d::kMaxDepth, "max depth");
        for (int depth : {cli.roulette, hydra.rouletteDepth, api.rouletteDepth,
                          descriptor(key::rouletteDepth).UncheckedGet<int>()})
            same(depth, d::kRouletteDepth, "roulette depth");
        for (unsigned seed : {cli.seed, unsigned(hydra.seed), unsigned(api.seed),
                              unsigned(descriptor(key::seed).UncheckedGet<int>())})
            same(seed, d::kSeed, "seed");
        for (float clamp : {cli.clamp, hydra.sampleClamp, api.sampleClamp, plain.sampleClamp,
                            descriptor(key::sampleClamp).UncheckedGet<float>()})
            same(clamp, d::kSampleClamp, "sample clamp");
        for (float clamp : {cli.indirectClamp, hydra.indirectClamp, api.indirectClamp, plain.indirectClamp,
                            descriptor(key::indirectClamp).UncheckedGet<float>()})
            same(clamp, d::kIndirectClamp, "indirect clamp");
        for (float clamp : {cli.directClamp, hydra.directClamp, api.directClamp, plain.directClamp,
                            descriptor(key::directClamp).UncheckedGet<float>()})
            same(clamp, d::kDirectClamp, "direct clamp");
        same(cli.exposure, api.exposure, "exposure");
        same(cli.width, int(session.width), "width");
        same(cli.height, int(session.height), "height");
        for (bool streaming : {cli.textureStreaming, hydra.textureStreaming, api.textureStreaming,
                               descriptor(key::textureStreaming).UncheckedGet<bool>()})
            same(streaming, d::kTextureStreaming, "texture streaming");
        for (bool blur : {cli.motionBlur, hydra.motionBlur, descriptor(key::motionBlur).UncheckedGet<bool>()})
            same(blur, d::kMotionBlur, "motion blur");
        same(api.shutter.open == 0.0 && api.shutter.close == 0.0, true, "the API's shutter (closed)");
        same(cli.honorDoubleSided, hydra.honorDoubleSided, "honorDoubleSided");
        for (bool preview : {hydra.previewEnabled, session.progressive.previewEnabled,
                             prism::ProgressiveOptions{}.previewEnabled,
                             descriptor(key::previewEnabled).UncheckedGet<bool>()})
            same(preview, true, "preview enabled");
        same(cli.honorDoubleSided, api.honorDoubleSided, "honorDoubleSided");
        same(cli.defaultDome, d::kDefaultDome, "default dome (CLI)");
        same(plainScene.defaultDome, d::kDefaultDome, "default dome (API)");
        same(scene.defaultDome, d::kDefaultDome, "default dome (API from the environment)");

        // Settings with an environment variable: equal everywhere, and the
        // variable's value when it is set.
        const bool centers = environment.pixelCenters;
        for (bool value : {cli.pixelCenters, hydra.pixelCenters,
                           api.pixelSampling == prism::PixelSampling::Center,
                           descriptor(key::pixelCenters).UncheckedGet<bool>()})
            same(value, centers, "pixel centres (PRISM_PIXEL_CENTERS)");
        for (prism::PixelFilter value : {cli.pixelFilter, hydra.pixelFilter, api.pixelFilter})
            same(value, environment.pixelFilter, "pixel filter (PRISM_PIXEL_FILTER)");
        same(descriptor(key::pixelFilter).UncheckedGet<std::string>(),
             std::string(prism::defaults::PixelFilterName(environment.pixelFilter)),
             "pixel filter descriptor (PRISM_PIXEL_FILTER)");
        for (int value : {cli.subdivisionLevel, hydra.subdivisionLevel, scene.subdivisionLevel,
                          descriptor(key::subdivisionLevel).UncheckedGet<int>()})
            same(value, environment.subdivisionLevel, "subdivision level (PRISM_SUBDIVISION_LEVEL)");
        for (long long value : {(long long)cli.subdivisionMaxFaces, (long long)hydra.subdivisionMaxFaces,
                                (long long)scene.subdivisionMaxFaces})
            same(value, (long long)environment.subdivisionMaxFaces, "subdivision max faces");
        for (long long value : {(long long)cli.subdivisionBudgetFaces, (long long)hydra.subdivisionBudgetFaces,
                                (long long)scene.subdivisionBudgetFaces})
            same(value, (long long)environment.subdivisionBudgetFaces, "subdivision budget");
        for (int value : {cli.displacementLevel, hydra.displacementLevel, scene.displacementLevel})
            same(value, environment.displacementLevel, "displacement level");
        for (long long value : {(long long)cli.displacementMaxFaces, (long long)hydra.displacementMaxFaces,
                                (long long)scene.displacementMaxFaces})
            same(value, (long long)environment.displacementMaxFaces, "displacement max faces");
        for (prism::SharedTangents value : {cli.sharedTangents, hydra.sharedTangents, scene.sharedTangents})
            same(value, environment.sharedTangents, "shared tangents (PRISM_SHARED_TANGENTS)");
        for (prism::MneeMode value : {cli.nee.mnee, hydra.mnee, api.nee.mnee})
            same(value, environment.mnee, "manifold NEE (PRISM_MNEE)");
        same(descriptor(key::mnee).UncheckedGet<std::string>(), std::string(prism::MneeModeName(environment.mnee)),
             "manifold NEE descriptor (PRISM_MNEE)");
        for (prism::CausticPassMode value : {cli.nee.causticPass, hydra.causticPass, api.nee.causticPass})
            same(value, environment.causticPass, "caustic pass (PRISM_CAUSTIC_PASS)");
        same(descriptor(key::causticPass).UncheckedGet<std::string>(),
             std::string(prism::CausticPassModeName(environment.causticPass)), "caustic pass descriptor (PRISM_CAUSTIC_PASS)");
        for (int value : {cli.gpuTextureBudgetMiB, hydra.gpuTextureBudgetMiB, api.gpuTextureBudgetMiB})
            same(value, environment.gpuTextureBudgetMiB, "GPU texture budget");
        for (int value : {cli.textureSizeLimit, hydra.textureSizeLimit, api.textureSizeLimit,
                          prism::EnvironmentDefaults().textureSizeLimit,
                          descriptor(key::textureSizeLimit).UncheckedGet<int>()})
            same(value, environment.textureSizeLimit, "texture size limit (PRISM_TEXTURE_SIZE_LIMIT)");
        for (int value : {hydra.viewportTextureSizeLimit, descriptor(key::viewportTextureSizeLimit).UncheckedGet<int>()})
            same(value, environment.viewportTextureSizeLimit,
                 "viewport texture size limit (PRISM_VIEWPORT_TEXTURE_SIZE_LIMIT)");
        for (auto const &[name, value] : {std::pair("PRISM_TEXTURE_SIZE_LIMIT", environment.textureSizeLimit),
                                          std::pair("PRISM_VIEWPORT_TEXTURE_SIZE_LIMIT",
                                                    environment.viewportTextureSizeLimit)}) {
            const char *set = std::getenv(name);
            same(value, set ? std::atoi(set) : 0, std::string(name) + " is read");
        }
        for (int value : {cli.denoiseSettings.memoryBudgetMiB, hydra.denoiseSettings.memoryBudgetMiB,
                          prism::DenoiseSettings{}.memoryBudgetMiB,
                          descriptor(key::denoiseMemoryBudgetMiB).UncheckedGet<int>()})
            same(value, environment.denoiseMemoryBudgetMiB, "denoiser memory (PRISM_DENOISE_MEMORY_BUDGET_MIB)");
        if (const char *set = std::getenv("PRISM_DENOISE_MEMORY_BUDGET_MIB"))
            same(environment.denoiseMemoryBudgetMiB, prism::defaults::ClampDenoiseMemoryBudgetMiB(std::atoll(set)),
                 "PRISM_DENOISE_MEMORY_BUDGET_MIB is read");
        else
            same(environment.denoiseMemoryBudgetMiB, 1024, "denoiser memory without the variable");
        for (int value : {cli.gpuTexturePrecision, hydra.gpuTexturePrecision, api.gpuTexturePrecision})
            same(value, environment.gpuTexturePrecision, "GPU texture precision");
        prism::GpuTextureFilter cliFilter = prism::GpuTextureFilter::Hardware;
        Require(prism::defaults::ParseGpuTextureFilter(cli.gpuTextureFilter, &cliFilter),
                "the CLI's GPU texture filter is not a filter name: " + cli.gpuTextureFilter);
        for (prism::GpuTextureFilter value : {cliFilter, hydra.gpuTextureFilter, api.gpuTextureFilter})
            same(value, environment.gpuTextureFilter, "GPU texture filter (PRISM_GPU_TEXTURE_FILTER)");
        same(descriptor(key::gpuTextureFilter).UncheckedGet<std::string>(),
             std::string(prism::defaults::GpuTextureFilterName(environment.gpuTextureFilter)),
             "GPU texture filter descriptor (PRISM_GPU_TEXTURE_FILTER)");
        for (prism::DevicePreference value : {cli.device, hydra.device, session.device})
            same(value, environment.device, "device (PRISM_DEVICE)");
        same(descriptor(key::deviceType).UncheckedGet<std::string>(),
             std::string(prism::device::ToString(environment.device)), "device descriptor (PRISM_DEVICE)");
        // CPU render threads: priority and reserved threads everywhere; the
        // delegate's host thread priority, preview hold and scratch storage.
        for (prism::CpuWorkerPriority value : {cli.cpuWorkerPriority, hydra.cpuWorkerPriority,
                                               session.progressive.cpuWorkerPriority})
            same(value, environment.cpuWorkerPriority, "CPU worker priority (PRISM_CPU_WORKER_PRIORITY)");
        same(descriptor(key::cpuWorkerPriority).UncheckedGet<std::string>(),
             std::string(prism::CpuWorkerPriorityName(environment.cpuWorkerPriority)), "CPU worker priority descriptor");
        for (int value : {cli.cpuReservedThreads, hydra.cpuReservedThreads, session.progressive.cpuReservedThreads,
                          descriptor(key::cpuReservedThreads).UncheckedGet<int>()})
            same(value, environment.cpuReservedThreads, "CPU reserved threads (PRISM_CPU_RESERVED_THREADS)");
        same(prism::SessionOptions::BuiltIn().progressive.cpuReservedThreads, d::kCpuReservedThreads,
             "CPU reserved threads (API built-in default)");
        same(hydra.previewHoldMs, environment.previewHoldMs, "preview hold (PRISM_PREVIEW_HOLD_MS)");
        same(descriptor(key::previewHoldMs).UncheckedGet<int>(), std::max(0, environment.previewHoldMs),
             "preview hold descriptor");
        same(descriptor(key::hostThreadPriority).UncheckedGet<std::string>(),
             std::string(prism::hydra::HostThreadPriorityName(prism::hydra::HostThreadPriorityFromEnvironment())),
             "host thread priority descriptor (PRISM_HYDRA_HOST_THREAD_PRIORITY)");
        // Interactive hosts (the delegate's default) keep the pass storage unless
        // the variable turns it off; the API keeps it only when the variable asks.
        for (bool value : {hydra.keepPassScratch, descriptor(key::keepPassScratch).UncheckedGet<bool>()})
            same(value, environment.keepPassScratch != 0, "keep pass scratch (PRISM_KEEP_PASS_SCRATCH)");
        same(session.progressive.keepPassScratch, environment.keepPassScratch == 1, "keep pass scratch (API)");
        same(cli.sssFallback, hydra.sssFallback, "SSS fallback");
        same(cli.materialxRepairs, hydra.materialxRepairs, "MaterialX repairs");
        same(cli.untaggedColors, hydra.untaggedColors, "untagged colours");
        // Media units (PRISM_MEDIA_UNITS): equal everywhere, the variable's value when it is set.
        for (prism::materials::MediaUnits value : {cli.mediaUnits, hydra.mediaUnits})
            same(value, environment.mediaUnits, "media units (PRISM_MEDIA_UNITS)");
        same(descriptor(key::mediaUnits).UncheckedGet<std::string>(),
             std::string(prism::materials::MediaUnitsName(environment.mediaUnits)), "media units descriptor");
        same(prism::RendererOptions::FromEnvironment().materials.mediaUnits,
             std::string(prism::materials::MediaUnitsName(environment.mediaUnits)), "media units (API environment)");
        same(prism::RendererOptions().materials.mediaUnits, std::string(d::kMediaUnits), "media units (API default)");
        if (!std::getenv("PRISM_MEDIA_UNITS"))
            same(std::string(prism::materials::MediaUnitsName(environment.mediaUnits)), std::string(d::kMediaUnits),
                 "media units");
        same(double(cli.metersPerUnit), 0.0, "metres per unit (CLI)");
        same(double(hydra.metersPerUnit), 0.0, "metres per unit (Hydra)");
        same(plainScene.metersPerUnit, 0.0, "metres per unit (API)");
        // Light sampling: emissive spheres and the separate dome on everywhere.
        for (bool value : {cli.nee.emissiveSphereNee, hydra.emissiveSphereNee, api.nee.emissiveSphereNee,
                           descriptor(key::emissiveSphereNee).UncheckedGet<bool>()})
            same(value, d::kEmissiveSphereNee, "emissive sphere NEE");
        for (bool value : {cli.nee.separateDome, hydra.separateDome, api.nee.separateDome,
                           descriptor(key::separateDome).UncheckedGet<bool>()})
            same(value, d::kSeparateDome, "separate dome");
        // Material compilation (PRISM_MDL_COMPILE_MODE).
        {
            const prism::MaterialOptions::CompileMode mode = environment.compileMode;
            for (prism::MaterialOptions::CompileMode value :
                 {cli.compileMode, hydra.compileMode, prism::RendererOptions::FromEnvironment().materials.compileMode})
                same(value, mode, "compile mode (PRISM_MDL_COMPILE_MODE)");
            same(descriptor(key::compileMode).UncheckedGet<std::string>(),
                 std::string(prism::defaults::CompileModeName(mode)), "compile mode descriptor");
            same(prism::RendererOptions().materials.compileMode == prism::MaterialOptions::CompileMode::Auto,
                 std::string(d::kCompileMode) == "auto", "compile mode (API default)");
            if (!std::getenv("PRISM_MDL_COMPILE_MODE"))
                same(std::string(prism::defaults::CompileModeName(mode)), std::string(d::kCompileMode),
                     "compile mode");
        }
        // The CPU BVH build quality: equal everywhere, the variable's value when it is set, else the
        // built-in default.
        {
            for (prism::BvhQuality value : {cli.bvhQuality, hydra.bvhQuality, scene.bvhQuality})
                same(value, environment.bvhQuality, "BVH quality (PRISM_BVH_QUALITY)");
            same(descriptor(key::bvhQuality).UncheckedGet<std::string>(),
                 std::string(prism::BvhQualityName(environment.bvhQuality)), "BVH quality descriptor");
            prism::BvhQuality builtIn;
            same(prism::ParseBvhQuality(d::kBvhQuality, &builtIn), true, "BVH quality default parses");
            same(prism::SceneOptions::BuiltIn().bvhQuality, builtIn, "BVH quality (built-in scene options)");
            if (!std::getenv("PRISM_BVH_QUALITY")) same(environment.bvhQuality, builtIn, "BVH quality");
        }
        // The curve acceleration: equal everywhere, the variable's value when it is set, else balanced.
        {
            for (prism::CurveAcceleration value : {cli.curveAcceleration, hydra.curveAcceleration, scene.curveAcceleration})
                same(value, environment.curveAcceleration, "curve acceleration (PRISM_CURVE_ACCELERATION)");
            same(descriptor(key::curveAcceleration).UncheckedGet<std::string>(),
                 std::string(prism::CurveAccelerationName(environment.curveAcceleration)), "curve acceleration descriptor");
            prism::CurveAcceleration builtIn;
            same(prism::ParseCurveAcceleration(d::kCurveAcceleration, &builtIn), true, "curve acceleration default parses");
            same(prism::SceneOptions::BuiltIn().curveAcceleration, builtIn, "curve acceleration (built-in scene options)");
            if (!std::getenv("PRISM_CURVE_ACCELERATION")) same(environment.curveAcceleration, builtIn, "curve acceleration");
        }
        if (!std::getenv("PRISM_DF_TABLE_FILTER"))
            same(environment.dfTableSdkFilter, d::kDfTableSdkFilter, "BSDF data table filter");
        // The cache policy (cache::kPolicySettings): every front end reports the
        // environment's values (0 for the sizes and -1 for the ages and grace
        // when no variable is set); the command line's flags, the delegate's
        // descriptors and the API's limits start there.
        {
            const prism::Limits reference = prism::RendererOptions::FromEnvironment().limits;
            for (prism::Limits const &value : {hydra.cachePolicy, prism::CachePolicyFromEnvironment(), reference}) {
                same(value.diskCacheGiB, reference.diskCacheGiB, "scene cache budget");
                same(value.shaderCacheGiB, reference.shaderCacheGiB, "installation cache budget");
                same(value.sessionCacheGiB, reference.sessionCacheGiB, "session cache cap");
                same(value.cacheMaxAgeDays, reference.cacheMaxAgeDays, "scene cache age");
                same(value.shaderCacheMaxAgeDays, reference.shaderCacheMaxAgeDays, "installation cache age");
                same(value.cacheRecentUseHours, reference.cacheRecentUseHours, "cache recent-use grace");
                same(value.cacheMinFreeGiB, reference.cacheMinFreeGiB, "cache free-space floor");
            }
            auto number = [&](prism::cache::SettingName const &setting) {
                VtValue value = descriptor(setting.hydra);
                return value.IsHolding<int>() ? double(value.UncheckedGet<int>()) : double(value.UncheckedGet<float>());
            };
            same(number(prism::cache::kSceneBudgetSetting), double(float(reference.diskCacheGiB)),
                 "scene cache budget descriptor");
            same(number(prism::cache::kInstallationBudgetSetting), double(float(reference.shaderCacheGiB)),
                 "installation cache budget descriptor");
            same(number(prism::cache::kSessionCapSetting), double(float(reference.sessionCacheGiB)),
                 "session cache cap descriptor");
            same(number(prism::cache::kSceneMaxAgeSetting), double(reference.cacheMaxAgeDays),
                 "scene cache age descriptor");
            same(number(prism::cache::kInstallationMaxAgeSetting), double(reference.shaderCacheMaxAgeDays),
                 "installation cache age descriptor");
            same(number(prism::cache::kRecentUseSetting), double(reference.cacheRecentUseHours),
                 "cache recent-use grace descriptor");
            same(number(prism::cache::kMinFreeSetting), double(float(reference.cacheMinFreeGiB)),
                 "cache free-space floor descriptor");
            // The command line without flags leaves the environment's values.
            prism::RendererOptions options = prism::RendererOptions::FromEnvironment();
            cli.cacheFlags.applyTo(options);
            same(options.limits.diskCacheGiB, reference.diskCacheGiB, "scene cache budget (CLI)");
            same(options.limits.cacheMaxAgeDays, reference.cacheMaxAgeDays, "scene cache age (CLI)");
            same(cli.cacheFlags.given.empty(), true, "no cache flag given");
        }
        // Denoising: the viewport's (the delegate) on, final renders off.
        same(hydra.denoise, prism::defaults::ViewportDenoise(), "viewport denoising");
        same(prism::defaults::ViewportDenoise(), d::kViewportDenoise && prism::device::DenoisingAvailable(),
             "viewport denoising (with a denoiser)");
        same(descriptor(key::denoiseEnabled).UncheckedGet<bool>(), hydra.denoise,
             "viewport denoising descriptor");
        same(cli.denoise == "none", !d::kFinalDenoise, "CLI denoising");
        same(prism::SessionOptions().denoise.has_value(), d::kFinalDenoise, "API denoising");
        // The C++ default path: SceneOptions, SessionOptions and RenderSettings
        // start from the variables when constructed (prism/environment_defaults.h), so
        // an explicit setting wins, also one that assigns the built-in default
        // while the variable says otherwise; BuiltIn() ignores the variables.
        // The CPU only.
        {
            prism::RendererOptions rendererOptions = prism::RendererOptions::FromEnvironment();
            rendererOptions.devices.disableVulkan = true;
            rendererOptions.devices.disableMetal = true;
            const prism::Renderer renderer(rendererOptions);
            const prism::Scene defaulted = renderer.createScene();
            prism::SceneOptions const& sceneOptions = defaulted.options();
            same(sceneOptions.subdivisionLevel, environment.subdivisionLevel, "C++ default scene: subdivision level");
            same((long long)sceneOptions.subdivisionMaxFaces, (long long)environment.subdivisionMaxFaces,
                 "C++ default scene: subdivision max faces");
            same(sceneOptions.displacementLevel, environment.displacementLevel,
                 "C++ default scene: displacement level");
            same(sceneOptions.sharedTangents, environment.sharedTangents, "C++ default scene: shared tangents");
            prism::SceneOptions explicitScene;
            explicitScene.subdivisionLevel = 5;
            same(renderer.createScene(explicitScene).options().subdivisionLevel, 5,
                 "C++ scene: an explicit subdivision level");
            // Explicitly the built-in defaults (the variables of the second
            // run say otherwise).
            prism::SceneOptions explicitDefaults;
            explicitDefaults.subdivisionLevel = d::kSubdivisionLevel;
            explicitDefaults.sharedTangents = prism::SharedTangents::Auto;
            const prism::Scene explicitDefaultScene = renderer.createScene(explicitDefaults);
            same(explicitDefaultScene.options().subdivisionLevel, d::kSubdivisionLevel,
                 "C++ scene: a subdivision level explicitly at its default");
            same(explicitDefaultScene.options().sharedTangents, prism::SharedTangents::Auto,
                 "C++ scene: shared tangents explicitly at their default");
            prism::SessionOptions explicitSession;
            explicitSession.settings.gpuTextureBudgetMiB = 512;
            const prism::Session defaultSession = renderer.createSession(defaulted, explicitSession);
            prism::SessionOptions const& sessionOptions = defaultSession.options();
            same(sessionOptions.device, environment.device, "C++ default session: device");
            same(sessionOptions.settings.pixelSampling == prism::PixelSampling::Center, centers,
                 "C++ default session: pixel centres");
            same(sessionOptions.settings.gpuTexturePrecision, environment.gpuTexturePrecision,
                 "C++ default session: GPU texture precision");
            same(sessionOptions.settings.gpuTextureBudgetMiB, 512, "C++ session: an explicit texture budget");
            prism::SessionOptions explicitDefaultSession;
            explicitDefaultSession.settings.gpuTexturePrecision = d::kGpuTexturePrecision;
            explicitDefaultSession.settings.pixelSampling = prism::PixelSampling::Random;
            const prism::Session atDefaults = renderer.createSession(defaulted, explicitDefaultSession);
            same(atDefaults.options().settings.gpuTexturePrecision, d::kGpuTexturePrecision,
                 "C++ session: a GPU texture precision explicitly at its default");
            same(atDefaults.options().settings.pixelSampling, prism::PixelSampling::Random,
                 "C++ session: pixel sampling explicitly at its default");

            const prism::Scene isolatedScene = renderer.createScene(prism::SceneOptions::BuiltIn());
            same(isolatedScene.options().subdivisionLevel, d::kSubdivisionLevel,
                 "C++ scene without the environment: subdivision level");
            same(isolatedScene.options().sharedTangents, prism::SharedTangents::Auto,
                 "C++ scene without the environment: shared tangents");
            const prism::Session isolatedSession =
                renderer.createSession(isolatedScene, prism::SessionOptions::BuiltIn());
            same(isolatedSession.options().device, prism::DevicePreference::Auto,
                 "C++ session without the environment: device");
            same(isolatedSession.options().settings.pixelSampling, prism::PixelSampling::Random,
                 "C++ session without the environment: pixel sampling");
            same(std::string(prism::defaults::PixelFilterName(isolatedSession.options().settings.pixelFilter)),
                 std::string(d::kPixelFilter), "C++ session without the environment: pixel filter");
            same(isolatedSession.options().settings.gpuTextureBudgetMiB, d::kGpuTextureBudgetMiB,
                 "C++ session without the environment: GPU texture budget");
        }
        if (!std::getenv("PRISM_PIXEL_CENTERS")) same(centers, d::kPixelCenters, "pixel centres");
        if (!std::getenv("PRISM_PIXEL_FILTER"))
            same(std::string(prism::defaults::PixelFilterName(environment.pixelFilter)), std::string(d::kPixelFilter),
                 "pixel filter");
        if (!std::getenv("PRISM_SUBDIVISION_LEVEL"))
            same(environment.subdivisionLevel, d::kSubdivisionLevel, "subdivision level");
        if (!std::getenv("PRISM_GPU_TEXTURE_PRECISION"))
            same(environment.gpuTexturePrecision, d::kGpuTexturePrecision, "GPU texture precision");
        if (!std::getenv("PRISM_GPU_TEXTURE_FILTER"))
            same(std::string(prism::defaults::GpuTextureFilterName(environment.gpuTextureFilter)),
                 std::string(d::kGpuTextureFilter), "GPU texture filter");

        // Colour: every front end's working space and linear output space
        // are linear Rec.709 unless set (the environment's PRISM_WORKING_SPACE
        // aside); Hydra's AOV output space is the working space.
        if (!std::getenv("PRISM_WORKING_SPACE") && !std::getenv("OCIO")) {
            const prism::RendererOptions renderer = prism::RendererOptions::FromEnvironment();
            auto color = prism::color::ColorManagement::Create(renderer.color);
            Require(color->rec709(), "the default working space is not linear Rec.709: " + color->workingSpace());
            Require(cli.color.workingSpace.empty() && hydra.color.workingSpace.empty() &&
                        hydra.outputSpace.empty(),
                    "a front end sets its own working or output space");
            Require(descriptor(key::colorWorkingSpace).UncheckedGet<std::string>().empty() &&
                        descriptor(key::colorOutputSpace).UncheckedGet<std::string>().empty(),
                    "the delegate's colour descriptors are not empty (the defaults)");
            delegate.Update();
            const VtValue presented = delegate.GetRenderSetting(TfToken(key::aovColorSpace));
            Require(presented.IsHolding<std::string>() && presented.UncheckedGet<std::string>() == color->workingSpace(),
                    "the delegate's AOVs are not in the working space by default");
        }
    } catch (std::exception const &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}