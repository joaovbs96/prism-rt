#include "usd/open_stage.h"

#ifdef _WIN32
#include "core/utf8_locale.h"

#include <pxr/usd/sdr/registry.h>

#include <tbb/task_arena.h>
#include <tbb/task_scheduler_observer.h>

#include <atomic>
#include <optional>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace prism::usd {
namespace {

#ifdef _WIN32

// Every thread of an arena has a UTF-8 locale while it works there.
class Utf8LocaleObserver : public tbb::task_scheduler_observer {
public:
    explicit Utf8LocaleObserver(tbb::task_arena& arena) : tbb::task_scheduler_observer(arena) { observe(true); }
    void on_scheduler_entry(bool) override { ThreadLocale().emplace(); }
    void on_scheduler_exit(bool) override { ThreadLocale().reset(); }

private:
    static std::optional<ScopedUtf8Locale>& ThreadLocale()
    {
        thread_local std::optional<ScopedUtf8Locale> locale;
        return locale;
    }
};

// Never destroyed: a worker may leave the arena after its last use.
tbb::task_arena& Utf8Arena()
{
    static auto& arena = *new tbb::task_arena;
    static auto& observer = *new Utf8LocaleObserver(arena);
    (void)observer;
    return arena;
}

#endif

// OpenUSD reads files in parallel, so all the threads that work for `open` need
// the locale; the threads of the host keep theirs.
template <class Open>
auto WithUtf8FileNames(Open const& open)
{
#ifdef _WIN32
    if (GetACP() != CP_UTF8) return Utf8Arena().execute(open);
#endif
    return open();
}

} // namespace

pxr::UsdStageRefPtr OpenStage(std::string const& path)
{
    return WithUtf8FileNames([&] { return pxr::UsdStage::Open(path); });
}

pxr::UsdStageRefPtr OpenStage(pxr::SdfLayerHandle const& root, pxr::SdfLayerHandle const& session)
{
    return WithUtf8FileNames(
        [&] { return session ? pxr::UsdStage::Open(root, session) : pxr::UsdStage::Open(root); });
}

void CreateShaderRegistry()
{
#ifdef _WIN32
    static std::atomic<bool> created{false};
    if (created) return;
    WithUtf8FileNames([] { return &pxr::SdrRegistry::GetInstance(); });
    created = true;
#endif
}

} // namespace prism::usd
