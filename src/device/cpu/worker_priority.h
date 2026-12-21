#pragma once

// The priority of the threads that trace a CPU pass
// (prism:device:cpuWorkerPriority, prism::CpuWorkerPriority).

#include <prism/settings.h>

#include <tbb/task_arena.h>
#include <tbb/task_scheduler_observer.h>

#include <memory>

namespace prism::device {

// Lowers normal-priority threads below normal while they work in `arena` and
// restores them on exit. Null for Normal and off Windows; destroy before the arena.
std::unique_ptr<tbb::task_scheduler_observer> ObserveWorkerPriority(tbb::task_arena& arena,
                                                                    CpuWorkerPriority priority);

} // namespace prism::device
