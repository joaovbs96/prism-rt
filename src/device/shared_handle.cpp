#include "shared_handle.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace prism::device {

void SharedHandle::Close()
{
    const Value value = Release();
    if (value == kNone) return;
#if defined(_WIN32)
    CloseHandle(value);
#else
    close(value);
#endif
}

SharedHandle SharedHandle::Duplicate() const
{
    if (!*this) return {};
#if defined(_WIN32)
    const HANDLE self = GetCurrentProcess();
    HANDLE copy = nullptr;
    if (!DuplicateHandle(self, m_value, self, &copy, 0, FALSE, DUPLICATE_SAME_ACCESS)) return {};
    return SharedHandle(copy);
#else
    return SharedHandle(fcntl(m_value, F_DUPFD_CLOEXEC, 0));
#endif
}

} // namespace prism::device
