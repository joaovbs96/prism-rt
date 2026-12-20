// The host render thread's priority (prism:hydra:hostThreadPriority): raised
// only on a thread that runs the pass repeatedly, only from normal priority
// and only while the render is active; restored by the last holder, and only
// when the priority is still the one that was set.

#include "hydra/host_thread_priority.h"

#include <atomic>
#include <functional>
#include <iostream>
#include <string>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

using prism::hydra::HostThreadBoost;
using prism::hydra::HostThreadPriority;

namespace {

bool Expect(bool condition, std::string const& message)
{
    if (!condition) std::cerr << "host thread priority: " << message << "\n";
    return condition;
}

// Runs `body` on a fresh thread (at normal priority) and joins it.
bool OnThread(std::function<bool()> const& body)
{
    bool ok = false;
    std::thread thread([&] { ok = body(); });
    thread.join();
    return ok;
}

} // namespace

int RunHostThreadPriorityTests()
{
    bool ok = true;
    HostThreadPriority parsed{};
    ok &= Expect(prism::hydra::ParseHostThreadPriority("highest", &parsed) && parsed == HostThreadPriority::Highest,
                 "highest does not parse");
    ok &= Expect(!prism::hydra::ParseHostThreadPriority("realtime", &parsed), "an unknown name parses");
    for (auto priority : {HostThreadPriority::Auto, HostThreadPriority::Above, HostThreadPriority::Highest,
                          HostThreadPriority::Normal})
        ok &= Expect(prism::hydra::ParseHostThreadPriority(prism::hydra::HostThreadPriorityName(priority), &parsed) &&
                         parsed == priority,
                     "a name does not round-trip");
#ifdef _WIN32
    const auto active = [] { return true; };
    const auto current = [] { return GetThreadPriority(GetCurrentThread()); };

    // Auto: one step above normal from the second Execute on; Restore lowers it.
    ok &= OnThread([&] {
        HostThreadBoost boost;
        boost.NoteExecute(HostThreadPriority::Auto, active);
        bool good = Expect(current() == THREAD_PRIORITY_NORMAL && !boost.Holding(), "raised on the first Execute");
        boost.NoteExecute(HostThreadPriority::Auto, active);
        good &= Expect(current() == THREAD_PRIORITY_ABOVE_NORMAL && boost.Holding(), "auto does not raise");
        boost.Restore();
        good &= Expect(current() == THREAD_PRIORITY_NORMAL && !boost.Holding(), "Restore does not lower");
        return good;
    });
    // Highest and above.
    ok &= OnThread([&] {
        HostThreadBoost boost;
        boost.NoteExecute(HostThreadPriority::Highest, active);
        boost.NoteExecute(HostThreadPriority::Highest, active);
        bool good = Expect(current() == THREAD_PRIORITY_HIGHEST, "highest does not raise to highest");
        // A changed setting takes the new level.
        boost.NoteExecute(HostThreadPriority::Above, active);
        good &= Expect(current() == THREAD_PRIORITY_ABOVE_NORMAL, "above after highest is not above normal");
        boost.Restore();
        return good && Expect(current() == THREAD_PRIORITY_NORMAL, "not restored after a level change");
    });
    // Normal: never changes the thread.
    ok &= OnThread([&] {
        HostThreadBoost boost;
        for (int i = 0; i < 3; ++i) boost.NoteExecute(HostThreadPriority::Normal, active);
        return Expect(current() == THREAD_PRIORITY_NORMAL && !boost.Holding(), "normal changed the priority");
    });
    // A batch host or a converged, paused or stopped render (not active): no raise,
    // and a raise ends when the render stops being active.
    ok &= OnThread([&] {
        HostThreadBoost boost;
        bool running = false;
        const auto state = [&] { return running; };
        for (int i = 0; i < 3; ++i) boost.NoteExecute(HostThreadPriority::Auto, state);
        bool good = Expect(current() == THREAD_PRIORITY_NORMAL && !boost.Holding(), "raised while not active");
        running = true;
        boost.NoteExecute(HostThreadPriority::Auto, state);
        good &= Expect(current() == THREAD_PRIORITY_ABOVE_NORMAL, "not raised once active");
        running = false;
        boost.NoteExecute(HostThreadPriority::Auto, state);
        return good && Expect(current() == THREAD_PRIORITY_NORMAL && !boost.Holding(), "kept after it converged");
    });
    // Never from another priority than normal, and never lower.
    for (int start : {THREAD_PRIORITY_BELOW_NORMAL, THREAD_PRIORITY_HIGHEST, THREAD_PRIORITY_TIME_CRITICAL}) {
        ok &= OnThread([&] {
            SetThreadPriority(GetCurrentThread(), start);
            HostThreadBoost boost;
            for (int i = 0; i < 3; ++i) boost.NoteExecute(HostThreadPriority::Auto, active);
            bool good = Expect(current() == start && !boost.Holding(), "changed a thread its owner had set");
            boost.Restore();
            return good && Expect(current() == start, "Restore changed a thread its owner had set");
        });
    }
    // A priority the host set meanwhile is kept.
    ok &= OnThread([&] {
        HostThreadBoost boost;
        boost.NoteExecute(HostThreadPriority::Auto, active);
        boost.NoteExecute(HostThreadPriority::Auto, active);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        boost.Restore();
        return Expect(current() == THREAD_PRIORITY_LOWEST, "Restore overwrote the host's priority");
    });
    // Two holders of one thread: the last one restores it; a destroyed
    // holder restores too.
    ok &= OnThread([&] {
        HostThreadBoost first, second;
        for (int i = 0; i < 2; ++i) {
            first.NoteExecute(HostThreadPriority::Auto, active);
            second.NoteExecute(HostThreadPriority::Auto, active);
        }
        bool good = Expect(first.Holding() && second.Holding(), "a second holder does not join the raise");
        first.Restore();
        good &= Expect(current() == THREAD_PRIORITY_ABOVE_NORMAL, "the first holder lowered a shared raise");
        second.Restore();
        good &= Expect(current() == THREAD_PRIORITY_NORMAL, "the last holder does not restore");
        {
            HostThreadBoost scoped;
            scoped.NoteExecute(HostThreadPriority::Auto, active);
            scoped.NoteExecute(HostThreadPriority::Auto, active);
        }
        return good && Expect(current() == THREAD_PRIORITY_NORMAL, "a destroyed holder does not restore");
    });
    // Restore from another thread (Pause, Stop) lowers the render thread.
    {
        HostThreadBoost boost;
        std::atomic<int> phase{0};
        bool raised = false, restored = false;
        std::thread thread([&] {
            boost.NoteExecute(HostThreadPriority::Auto, active);
            boost.NoteExecute(HostThreadPriority::Auto, active);
            raised = GetThreadPriority(GetCurrentThread()) == THREAD_PRIORITY_ABOVE_NORMAL;
            phase = 1;
            while (phase.load() != 2) std::this_thread::yield();
            restored = GetThreadPriority(GetCurrentThread()) == THREAD_PRIORITY_NORMAL;
        });
        while (phase.load() != 1) std::this_thread::yield();
        boost.Restore();
        phase = 2;
        thread.join();
        ok &= Expect(raised && restored && !boost.Holding(), "Restore from another thread does not lower it");
    }
    // A pass that moves to another thread leaves the first one restored.
    {
        HostThreadBoost boost;
        bool firstNormal = false;
        std::thread first([&] {
            boost.NoteExecute(HostThreadPriority::Auto, active);
            boost.NoteExecute(HostThreadPriority::Auto, active);
            std::thread second([&] { boost.NoteExecute(HostThreadPriority::Auto, active); });
            second.join();
            firstNormal = GetThreadPriority(GetCurrentThread()) == THREAD_PRIORITY_NORMAL;
        });
        first.join();
        ok &= Expect(firstNormal && !boost.Holding(), "the previous render thread stays raised");
    }
#endif
    if (ok) std::cout << "host thread priority: ok\n";
    return ok ? 0 : 1;
}
