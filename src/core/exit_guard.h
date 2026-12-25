#pragma once

// Background work that may still run when the process exits: the material
// pre-warm and the conversion jobs a delegate's teardown leaves running (in
// the MDL SDK), and the creation of a render device nobody waits for any more
// (in the Vulkan loader and driver). Deleting a delegate does not wait for them, so a host that exits
// right after (usdview, usdrecord) exits while they run. A host may also exit
// without deleting its delegate, whose own jobs are such work too.
//
// macOS and Linux: exit() runs the exit handlers and static destructors while
// such work still runs, and the work then uses what they destroyed (statics of
// the SDK, MaterialX and the material pipeline, many first created by that
// very work after the delete). A handler registered at the delete would run
// after those created later. exit() first runs the thread_local destructors
// of the calling thread, so Arm() puts one on the main thread: at exit it
// marks the process as exiting, material work abandons at its next
// checkpoint (its result is never used), and the destructor waits for it at
// most kExitWait. Work still running then (one call that cannot be
// interrupted) ends the process with _Exit, without static destruction, when
// the program gave its exit status with SetExitStatus (the command line
// tool). In a host, whose status the exit handlers cannot read and must not
// replace, the exit waits up to kHostExitWait and then goes on with the
// host's own status. An exit handler covers an exit from another thread, for the
// statics created before Arm().
//
// Windows: ExitProcess ends the background threads before prism's DLLs are
// torn down, and a DLL's exit handler runs after that, so it would wait for
// threads already ended. Arm() does nothing there.

#include "internal_export.h"

#include <chrono>

namespace prism::exit_guard {

inline constexpr auto kExitWait = std::chrono::seconds(2);
inline constexpr auto kHostExitWait = std::chrono::seconds(30);

// The status the program exits with, for a program that owns its exit (a
// main that returns it): work still running after kExitWait then ends the
// process with this status instead of waiting on.
PRISM_INTERNAL_API void SetExitStatus(int status);

// True once the process exits (macOS, Linux, after Arm()): material work
// abandons at its checkpoints.
PRISM_INTERNAL_API bool Exiting();

// Called by a host thread that leaves background work running, such as a
// delegate's deletion: exit waits for that work (see above).
PRISM_INTERNAL_API void Arm();

// Arm() for a delegate's creation: the host may exit without deleting it.
PRISM_INTERNAL_API void ArmHosted();

// True after ArmHosted() (macOS, Linux). Code the SDK and Python share takes
// its Work with it: their exits do not wait for a session.
PRISM_INTERNAL_API bool Hosted();

// The exit of a process with a delegate, for the same shared code.
inline bool HostExiting() { return Hosted() && Exiting(); }

PRISM_INTERNAL_API void BeginWork();
PRISM_INTERNAL_API void EndWork();

// Background work exit waits for, for its lifetime. Work that may begin at any
// time checks Exiting() once it holds one: exit then waits for it, or it sees the exit.
class Work {
public:
    explicit Work(bool active = true) : m_active(active) { if (m_active) BeginWork(); }
    ~Work() { if (m_active) EndWork(); }
    Work(Work&& other) noexcept : m_active(other.m_active) { other.m_active = false; }
    Work(const Work&) = delete;
    Work& operator=(const Work&) = delete;
    Work& operator=(Work&&) = delete;

private:
    bool m_active;
};

} // namespace prism::exit_guard
