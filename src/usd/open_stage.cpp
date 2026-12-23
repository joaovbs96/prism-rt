#include "usd/open_stage.h"

#ifdef _WIN32
#include <tbb/task_arena.h>
#include <tbb/task_scheduler_observer.h>

#include <clocale>
#include <locale.h>
#include <optional>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace prism::usd {
namespace {

#ifdef _WIN32

// The C library's narrow file names are UTF-8 on the calling thread.
class ScopedUtf8Locale {
public:
    ScopedUtf8Locale() : m_mode(_configthreadlocale(_ENABLE_PER_THREAD_LOCALE))
    {
        if (const char* current = std::setlocale(LC_CTYPE, nullptr)) m_previous = current;
        std::setlocale(LC_CTYPE, ".UTF8");
    }
    ~ScopedUtf8Locale()
    {
        std::setlocale(LC_CTYPE, m_previous.c_str());
        _configthreadlocale(m_mode);
    }
    ScopedUtf8Locale(ScopedUtf8Locale const&) = delete;
    ScopedUtf8Locale& operator=(ScopedUtf8Locale const&) = delete;

private:
    int m_mode;
    std::string m_previous;
};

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

#endif

// Stages compose in parallel, so all the threads that work for `open` need the
// locale; the threads of the host keep theirs.
template <class Open>
pxr::UsdStageRefPtr WithUtf8FileNames(Open const& open)
{
#ifdef _WIN32
    if (GetACP() != CP_UTF8) {
        // Never destroyed: a worker may leave the arena after the last open.
        static auto& arena = *new tbb::task_arena;
        static auto& observer = *new Utf8LocaleObserver(arena);
        (void)observer;
        return arena.execute(open);
    }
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

} // namespace prism::usd
