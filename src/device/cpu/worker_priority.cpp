#include "worker_priority.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace prism::device {

#ifdef _WIN32
namespace {

// Set on a thread the observer lowered, until it leaves the arena.
thread_local bool t_lowered = false;

class BelowNormalObserver final : public tbb::task_scheduler_observer {
public:
    explicit BelowNormalObserver(tbb::task_arena& arena) : tbb::task_scheduler_observer(arena) { observe(true); }
    ~BelowNormalObserver() override { observe(false); }

    void on_scheduler_entry(bool) override
    {
        // Only a thread at normal priority: a thread its owner raised or
        // lowered keeps that priority.
        HANDLE thread = GetCurrentThread();
        if (t_lowered || GetThreadPriority(thread) != THREAD_PRIORITY_NORMAL) return;
        t_lowered = SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL) != 0;
    }
    void on_scheduler_exit(bool) override
    {
        if (!t_lowered) return;
        t_lowered = false;
        HANDLE thread = GetCurrentThread();
        if (GetThreadPriority(thread) == THREAD_PRIORITY_BELOW_NORMAL)
            SetThreadPriority(thread, THREAD_PRIORITY_NORMAL);
    }
};

} // namespace
#endif

std::unique_ptr<tbb::task_scheduler_observer> ObserveWorkerPriority(tbb::task_arena& arena,
                                                                    CpuWorkerPriority priority)
{
#ifdef _WIN32
    if (priority == CpuWorkerPriority::Below) return std::make_unique<BelowNormalObserver>(arena);
#else
    (void)arena;
    (void)priority;
#endif
    return nullptr;
}

} // namespace prism::device
