// Precedence between a host's renderer settings (HdRenderDelegate::
// SetRenderSetting, usdview's renderer settings panel) and the prism:*
// settings of the stage's active RenderSettings prim. No render device opens.
#include "hydra/task_delegate.h"
#include "hydra/native_tasks.h"
#include "hydra/transport_filter.h"

#include <pxr/imaging/hd/renderSettingsSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/base/tf/refPtr.h>

#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

void Require(bool condition, std::string const &message)
{
    if (!condition) throw std::runtime_error(message);
}

TfToken const kSamples("prism:sampling:samples");
TfToken const kBackdrop("prism:geometry:backdrop");

class SettingsIndex final : public HdSceneIndexBase
{
public:
    struct Prim {
        int samples = 0;       // 0: not authored
        std::string backdrop;  // empty: not authored
        bool active = true;
        std::map<TfToken, VtValue> extra;  // other authored settings
    };

    void Add(SdfPath const &path, Prim const &prim)
    {
        prims[path] = prim;
        order.push_back(path);
    }

    HdSceneIndexPrim GetPrim(SdfPath const &path) const override
    {
        if (path == SdfPath::AbsoluteRootPath())
            return {TfToken(), HdRetainedContainerDataSource::New()};
        auto const found = prims.find(path);
        if (found == prims.end()) return {};
        Prim const &prim = found->second;
        std::vector<TfToken> names;
        std::vector<HdDataSourceBaseHandle> sources;
        if (prim.samples) {
            names.push_back(kSamples);
            sources.push_back(HdRetainedTypedSampledDataSource<int>::New(prim.samples));
        }
        if (!prim.backdrop.empty()) {
            names.push_back(kBackdrop);
            sources.push_back(HdRetainedTypedSampledDataSource<std::string>::New(prim.backdrop));
        }
        for (auto const &[name, value] : prim.extra) {
            names.push_back(name);
            sources.push_back(HdCreateTypedRetainedDataSource(value));
        }
        HdRenderSettingsSchema::Builder builder;
        builder.SetNamespacedSettings(
                   HdRetainedContainerDataSource::New(names.size(), names.data(), sources.data()))
            .SetActive(HdRetainedTypedSampledDataSource<bool>::New(prim.active));
        return {HdPrimTypeTokens->renderSettings,
                HdRetainedContainerDataSource::New(
                    HdRenderSettingsSchema::GetSchemaToken(), builder.Build())};
    }

    SdfPathVector GetChildPrimPaths(SdfPath const &path) const override
    {
        return path == SdfPath::AbsoluteRootPath() ? order : SdfPathVector{};
    }

    // Edits a prim and tells the observers.
    void Edit(SdfPath const &path, Prim const &prim)
    {
        prims[path] = prim;
        HdSceneIndexObserver::DirtiedPrimEntries entries;
        entries.emplace_back(path, HdDataSourceLocatorSet(HdRenderSettingsSchema::GetDefaultLocator()));
        _SendPrimsDirtied(entries);
    }

    std::map<SdfPath, Prim> prims;
    SdfPathVector order;
};

int Samples(PrismTaskDelegate const &d) { return d.GetRenderSetting(kSamples).Get<int>(); }
std::string Backdrop(PrismTaskDelegate const &d) { return d.GetRenderSetting(kBackdrop).Get<std::string>(); }

struct Fixture {
    TfRefPtr<SettingsIndex> index = TfCreateRefPtr(new SettingsIndex());
    PrismTaskDelegate delegate;
    SdfPath const a{"/A"}, b{"/B"};

    explicit Fixture(SettingsIndex::Prim const &primA, bool withB = false,
                     SettingsIndex::Prim const &primB = {})
    {
        index->Add(a, primA);
        if (withB) index->Add(b, primB);
        delegate.SetTerminalSceneIndex(
            PrismTransportFilter::New(index, std::make_shared<prism::hydra::TaskContext>()));
        delegate.Update();
    }
    void Host(TfToken const &key, VtValue const &value) { delegate.SetRenderSetting(key, value); }
};

} // namespace

int RunHostSettingsPrecedenceTests()
{
    try {
        const int defaultSamples = Fixture({}).delegate.GetRenderSetting(kSamples).Get<int>();
        // Prim values are chosen apart from the default and from each other.
        Require(defaultSamples != 7 && defaultSamples != 11 && defaultSamples != 13,
                "the test's sample counts collide with the default");

        // a. Prim only.
        {
            Fixture f({7, "dark"});
            Require(Samples(f.delegate) == 7, "a: the prim's samples did not apply");
            Require(Backdrop(f.delegate) == "dark", "a: the prim's backdrop did not apply");
            f.index->Edit(f.a, {11, "light"});
            f.delegate.Update();
            Require(Samples(f.delegate) == 11 && Backdrop(f.delegate) == "light",
                    "a: a prim edit did not apply");
        }
        // b. Host only (the prim authors neither).
        {
            Fixture f({});
            f.Host(kSamples, VtValue(13));
            f.Host(kBackdrop, VtValue(std::string("light")));
            f.delegate.Update();
            Require(Samples(f.delegate) == 13 && Backdrop(f.delegate) == "light",
                    "b: the host's values did not apply");
        }
        // c. Prim, then host: the host wins, also over a later scene update
        //    that leaves the prim's values as they are.
        {
            Fixture f({7, "dark"});
            f.Host(kSamples, VtValue(13));
            f.Host(kBackdrop, VtValue(std::string("light")));
            Require(Samples(f.delegate) == 13 && Backdrop(f.delegate) == "light",
                    "c: the host's values did not replace the prim's");
            f.index->Edit(f.a, {7, "dark"});
            f.delegate.Update();
            Require(Samples(f.delegate) == 13 && Backdrop(f.delegate) == "light",
                    "c: an unchanged prim re-sync undid the host's values");
        }
        // d. Host, then prim changes: the host still wins. A setting the host
        //    did not touch follows the prim.
        {
            Fixture f({7, "dark"});
            f.Host(kSamples, VtValue(13));
            f.index->Edit(f.a, {11, "light"});
            f.delegate.Update();
            Require(Samples(f.delegate) == 13, "d: a prim change undid the host's samples");
            Require(Backdrop(f.delegate) == "light", "d: an untouched setting did not follow the prim");
            // The prim stops authoring the host's setting.
            f.index->Edit(f.a, {0, "dark"});
            f.delegate.Update();
            Require(Samples(f.delegate) == 13, "d: the prim dropping a setting undid the host's value");
            Require(Backdrop(f.delegate) == "dark", "d: the prim's backdrop change did not apply");
        }
        // e. Host sets, then unsets (an empty value: the one reset Hydra can
        //    express): the setting follows the prim again, else its default.
        //    A host value equal to the default stays explicit once it was changed.
        {
            Fixture f({7, ""});
            f.Host(kSamples, VtValue(13));
            f.Host(kBackdrop, VtValue(std::string("light")));
            f.index->Edit(f.a, {11, ""});
            f.delegate.Update();
            f.Host(kSamples, VtValue());
            f.Host(kBackdrop, VtValue());
            Require(Samples(f.delegate) == 11, "e: unsetting did not fall back to the prim");
            Require(Backdrop(f.delegate) == "none", "e: unsetting without a prim value did not give the default");
            f.index->Edit(f.a, {17, ""});
            f.delegate.Update();
            Require(Samples(f.delegate) == 17, "e: the prim does not drive a setting after an unset");

            f.Host(kSamples, VtValue(defaultSamples + 1));
            f.Host(kSamples, VtValue(defaultSamples));
            f.index->Edit(f.a, {19, ""});
            f.delegate.Update();
            Require(Samples(f.delegate) == defaultSamples,
                    "e: a host value equal to the default did not stay explicit");
        }
        // g. An unchanged value sent by the host (usdview's Apply sends every
        //    widget) is not an override: a later prim edit still applies.
        {
            Fixture f({7, "dark"});
            f.Host(kSamples, VtValue(Samples(f.delegate)));
            f.Host(kBackdrop, VtValue(Backdrop(f.delegate)));
            f.index->Edit(f.a, {11, "light"});
            f.delegate.Update();
            Require(Samples(f.delegate) == 11 && Backdrop(f.delegate) == "light",
                    "g: an unchanged host value pinned the setting over the prim");
        }
        // h. The preview hand-over settings: prim, host over prim, unset back
        //    to the prim; keepPassScratch follows enableInteractive unless set.
        {
            TfToken const holdMs("prism:preview:holdMs"), keep("prism:hydra:keepPassScratch"),
                priority("prism:hydra:hostThreadPriority"), reserved("prism:device:cpuReservedThreads"),
                workers("prism:device:cpuWorkerPriority");
            auto get = [](Fixture &f, TfToken const &key) { return f.delegate.GetRenderSetting(key); };
            SettingsIndex::Prim prim;
            prim.extra = {{holdMs, VtValue(250)}, {priority, VtValue(std::string("highest"))},
                          {reserved, VtValue(5)}, {workers, VtValue(std::string("below"))}};
            Fixture f(prim);
            Require(get(f, holdMs).Get<int>() == 250 && get(f, priority).Get<std::string>() == "highest" &&
                        get(f, reserved).Get<int>() == 5 && get(f, workers).Get<std::string>() == "below",
                    "h: the prim's values did not apply");
            f.Host(holdMs, VtValue(40));
            f.Host(priority, VtValue(std::string("normal")));
            f.delegate.Update();
            Require(get(f, holdMs).Get<int>() == 40 && get(f, priority).Get<std::string>() == "normal",
                    "h: the host's values did not replace the prim's");
            f.Host(holdMs, VtValue(5000));
            Require(get(f, holdMs).Get<int>() == 2000, "h: holdMs is not clamped to 2000");
            f.Host(holdMs, VtValue());
            f.Host(priority, VtValue());
            Require(get(f, holdMs).Get<int>() == 250 && get(f, priority).Get<std::string>() == "highest",
                    "h: unsetting did not fall back to the prim");

            Require(get(f, keep).Get<bool>(), "h: an interactive host does not keep the pass storage");
            f.Host(HdRenderSettingsTokens->enableInteractive, VtValue(false));
            Require(!get(f, keep).Get<bool>(), "h: a batch host keeps the pass storage");
            f.Host(keep, VtValue(true));
            f.Host(HdRenderSettingsTokens->enableInteractive, VtValue(true));
            f.Host(HdRenderSettingsTokens->enableInteractive, VtValue(false));
            Require(get(f, keep).Get<bool>(), "h: enableInteractive overrode the host's keepPassScratch");
        }
        // f. The active settings prim switches: prim values change over to the
        //    new prim's; a host value stays.
        {
            Fixture f({7, "dark", true}, true, {11, "light", false});
            Require(Samples(f.delegate) == 7, "f: the first active prim did not apply");
            f.Host(kSamples, VtValue(13));
            f.index->Edit(f.a, {7, "dark", false});
            f.index->Edit(f.b, {11, "light", true});
            f.delegate.Update();
            Require(Samples(f.delegate) == 13, "f: a prim switch undid the host's samples");
            Require(Backdrop(f.delegate) == "light", "f: an untouched setting did not follow the new prim");
            // Switch to a prim that authors neither setting: the untouched one
            // returns to its default, the host's stays.
            f.index->Edit(f.b, {0, "", false});
            f.index->Edit(f.a, {0, "", true});
            f.delegate.Update();
            Require(Samples(f.delegate) == 13, "f: a switch to an empty prim undid the host's samples");
            Require(Backdrop(f.delegate) == "none", "f: the previous prim's backdrop stayed after a switch");
        }
    } catch (std::exception const &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
