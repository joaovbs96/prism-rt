#include "host_thread_priority.h"

#include <cstdlib>
#include <cstdio>
#include <map>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace prism::hydra {

bool ParseHostThreadPriority(std::string_view text, HostThreadPriority* out)
{
    if (text == "auto") *out = HostThreadPriority::Auto;
    else if (text == "above") *out = HostThreadPriority::Above;
    else if (text == "highest") *out = HostThreadPriority::Highest;
    else if (text == "normal") *out = HostThreadPriority::Normal;
    else return false;
    return true;
}

const char* HostThreadPriorityName(HostThreadPriority priority)
{
    switch (priority) {
    case HostThreadPriority::Above: return "above";
    case HostThreadPriority::Highest: return "highest";
    case HostThreadPriority::Normal: return "normal";
    default: return "auto";
    }
}

HostThreadPriority HostThreadPriorityFromEnvironment()
{
    static const HostThreadPriority priority = [] {
        HostThreadPriority result = HostThreadPriority::Auto;
        const char* value = std::getenv("PRISM_HYDRA_HOST_THREAD_PRIORITY");
        if (value && *value && !ParseHostThreadPriority(value, &result))
            std::fprintf(stderr,
                         "PrismRT: PRISM_HYDRA_HOST_THREAD_PRIORITY must be auto, above, highest or normal; "
                         "using auto\n");
        return result;
    }();
    return priority;
}

#ifdef _WIN32
namespace {

// The raised threads of the process, by thread id. Each entry keeps a
// duplicated handle, so any thread can restore it, and the priority it had.
struct Raised {
    HANDLE handle = nullptr;
    int original = THREAD_PRIORITY_NORMAL;
    int raised = THREAD_PRIORITY_NORMAL;
    int holders = 0;
    uint64_t serial = 0;
};

struct Registry {
    std::mutex mutex;
    std::map<DWORD, Raised> threads;
    uint64_t nextSerial = 1;
};

// Never destroyed: delegates may outlive static destruction.
Registry& TheRegistry()
{
    static Registry* registry = new Registry;
    return *registry;
}

int WindowsPriority(HostThreadPriority priority)
{
    return priority == HostThreadPriority::Highest ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_ABOVE_NORMAL;
}

void Close(std::map<DWORD, Raised>::iterator entry, std::map<DWORD, Raised>& threads)
{
    CloseHandle(entry->second.handle);
    threads.erase(entry);
}

// Raises the calling thread to `level` (or joins the holders of its raise);
// the entry's serial, or 0 when the thread is not raised.
uint64_t Acquire(int level)
{
    Registry& registry = TheRegistry();
    std::lock_guard lock(registry.mutex);
    const DWORD id = GetCurrentThreadId();
    auto entry = registry.threads.find(id);
    // An entry of a thread that ended, whose id a new thread reuses.
    if (entry != registry.threads.end() && WaitForSingleObject(entry->second.handle, 0) == WAIT_OBJECT_0) {
        Close(entry, registry.threads);
        entry = registry.threads.end();
    }
    if (entry != registry.threads.end()) {
        Raised& raised = entry->second;
        if (level > raised.raised && GetThreadPriority(raised.handle) == raised.raised &&
            SetThreadPriority(raised.handle, level))
            raised.raised = level;
        ++raised.holders;
        return raised.serial;
    }
    // Only a thread at normal priority: one its owner set keeps its priority.
    if (GetThreadPriority(GetCurrentThread()) != THREAD_PRIORITY_NORMAL) return 0;
    HANDLE handle = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &handle,
                         THREAD_QUERY_LIMITED_INFORMATION | THREAD_SET_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, 0))
        return 0;
    if (!SetThreadPriority(handle, level)) {
        CloseHandle(handle);
        return 0;
    }
    Raised raised;
    raised.handle = handle;
    raised.original = THREAD_PRIORITY_NORMAL;
    raised.raised = level;
    raised.holders = 1;
    raised.serial = registry.nextSerial++;
    registry.threads[id] = raised;
    return raised.serial;
}

// The last holder restores the thread, if its priority is still the raised one.
void Release(uint64_t serial)
{
    Registry& registry = TheRegistry();
    std::lock_guard lock(registry.mutex);
    for (auto entry = registry.threads.begin(); entry != registry.threads.end(); ++entry) {
        Raised& raised = entry->second;
        if (raised.serial != serial) continue;
        if (--raised.holders > 0) return;
        if (GetThreadPriority(raised.handle) == raised.raised) SetThreadPriority(raised.handle, raised.original);
        Close(entry, registry.threads);
        return;
    }
}

} // namespace
#endif

void HostThreadBoost::NoteExecute(HostThreadPriority priority, std::function<bool()> const& active)
{
    std::lock_guard lock(m_mutex);
    const std::thread::id thread = std::this_thread::get_id();
    if (thread != m_lastThread) {
        m_lastThread = thread;
        m_executes = 0;
#ifdef _WIN32
        // The raise belongs to the thread that ran the pass before.
        if (m_held) Release(m_held);
        m_held = 0;
#endif
    }
    if (m_executes < 2) ++m_executes;
#ifdef _WIN32
    const bool wanted = priority != HostThreadPriority::Normal && m_executes >= 2 && active();
    if (!wanted) {
        if (m_held) Release(m_held);
        m_held = 0;
        return;
    }
    // One thread per holder; a changed setting raises it again.
    const int level = WindowsPriority(priority);
    if (m_held && m_level != level) {
        Release(m_held);
        m_held = 0;
    }
    if (!m_held) {
        m_held = Acquire(level);
        m_level = level;
    }
#else
    (void)priority;
    (void)active;
#endif
}

void HostThreadBoost::Restore()
{
    std::lock_guard lock(m_mutex);
#ifdef _WIN32
    if (m_held) Release(m_held);
#endif
    m_held = 0;
}

bool HostThreadBoost::Holding() const
{
    std::lock_guard lock(m_mutex);
    return m_held != 0;
}

} // namespace prism::hydra
