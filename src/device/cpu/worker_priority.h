#pragma once

// The priority of the threads that trace a CPU pass
// (prism:device:cpuWorkerPriority, prism::CpuWorkerPriority).

#include <prism/settings.h>

#include <tbb/task_arena.h>
#include <tbb/task_scheduler_observer.h>

#include <memory>

namespace prism::device {

// While a thread works in `arena`, it runs at `priority`: Below lowers a
// thread of normal priority below normal and restores it when the thread
// leaves, unless its priority changed meanwhile. Null for Normal and off
// Windows. Destroy it before the arena.
std::unique_ptr<tbb::task_scheduler_observer> ObserveWorkerPriority(tbb::task_arena& arena,
                                                                    CpuWorkerPriority priority);

} // namespace prism::device
