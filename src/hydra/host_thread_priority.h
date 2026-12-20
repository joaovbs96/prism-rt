#pragma once

// The priority of the host thread that runs the render pass
// (prism:hydra:hostThreadPriority). While the CPU device's passes keep every
// core busy, a host thread that waits by yielding (a GL driver's texture
// upload, a present) gets the core back only after a scheduler quantum, so
// its frames take far longer than their work. One step above normal is
// enough for the scheduler to run it as soon as it is ready.

#include <cstdint>
#include <functional>
#include <mutex>
#include <string_view>
#include <thread>

namespace prism::hydra {

// auto: the step PrismRT chooses (above normal); above and highest: that
// Windows priority; normal: PrismRT never changes the thread's priority.
enum class HostThreadPriority { Auto, Above, Highest, Normal };

bool ParseHostThreadPriority(std::string_view text, HostThreadPriority* out);
const char* HostThreadPriorityName(HostThreadPriority priority);
// PRISM_HYDRA_HOST_THREAD_PRIORITY, else Auto.
HostThreadPriority HostThreadPriorityFromEnvironment();

// One delegate's raise of the thread that runs its render pass. A thread is
// raised once it ran the pass twice (a host's render loop, not a thread that
// renders once), only from normal priority and only while `active` says the
// render is interactive and unconverged. Restore lowers it back when its
// priority is still the one set here. Holders of the same thread share it
// through a process-wide count; the last one restores it. Windows only;
// elsewhere nothing changes.
class HostThreadBoost {
public:
    HostThreadBoost() = default;
    ~HostThreadBoost() { Restore(); }
    HostThreadBoost(HostThreadBoost const&) = delete;
    HostThreadBoost& operator=(HostThreadBoost const&) = delete;

    // On the thread that ran the render pass. `active` is evaluated under
    // the holder's lock, so a Restore after the render converged is never
    // undone by an Execute that saw it unconverged.
    void NoteExecute(HostThreadPriority priority, std::function<bool()> const& active);
    // Lowers the raised thread back (convergence, pause, stop); any thread.
    void Restore();
    // Whether this holder holds a raised thread.
    bool Holding() const;

private:
    mutable std::mutex m_mutex;
    std::thread::id m_lastThread;
    int m_executes = 0;
    // The registry entry this holder holds (0: none).
    uint64_t m_held = 0;
    int m_level = 0;  // the priority m_held asked for
};

} // namespace prism::hydra
