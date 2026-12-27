// The handles that name memory of the graphics card for another graphics API
// (src/device/shared_handle.h): each is closed once, by its last owner.
#include "device/shared_handle.h"

#include <iostream>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

using prism::device::SharedHandle;

namespace {

int failures = 0;
void Check(bool condition, const char* what)
{
    if (condition) return;
    std::cerr << "FAILED: " << what << '\n';
    ++failures;
}

#if defined(_WIN32)
SharedHandle Open() { return SharedHandle(CreateEventW(nullptr, TRUE, FALSE, nullptr)); }
long OpenHandles()
{
    DWORD count = 0;
    GetProcessHandleCount(GetCurrentProcess(), &count);
    return long(count);
}
#else
SharedHandle Open() { return SharedHandle(open("/dev/null", O_RDONLY | O_CLOEXEC)); }
long OpenHandles()
{
    long count = 0;
    for (int fd = 0; fd < 1024; ++fd) count += fcntl(fd, F_GETFD) != -1;
    return count;
}
#endif

} // namespace

int main()
{
    { // Loads what the calls below need.
        SharedHandle warm = Open();
        (void)warm.Duplicate();
    }
    const long before = OpenHandles();
    {
        SharedHandle first = Open();
        Check(bool(first), "a new handle is one");
        SharedHandle copy = first.Duplicate();
        Check(copy && copy.Get() != first.Get(), "a duplicate is another handle");
        Check(OpenHandles() == before + 2, "two handles are open");
        const SharedHandle::Value value = copy.Get();
        SharedHandle moved = std::move(copy);
        Check(!copy && moved.Get() == value, "a move hands the handle over");
        moved = std::move(first);
        Check(!first && OpenHandles() == before + 1, "an assignment closes the handle before");
        moved.Close();
        moved.Close();
        Check(!moved && OpenHandles() == before, "Close closes once");
        Check(!moved.Duplicate(), "no handle has no duplicate");
    }
    {
        SharedHandle kept = Open();
        SharedHandle given = kept.Duplicate();
        SharedHandle taker(given.Release()); // as an API that owns what it imported
        Check(!given && taker, "Release gives the handle away");
    }
    for (int i = 0; i < 100; ++i) {
        const SharedHandle memory = Open();
        const SharedHandle importer = memory.Duplicate();
        Check(memory && importer, "a duplicate for each picture");
    }
    Check(OpenHandles() == before, "no handle is left");
    if (!failures) std::cout << "shared handle: ok\n";
    return failures != 0;
}
