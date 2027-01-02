#pragma once

// A handle of the operating system that names memory or a semaphore of the graphics card, for
// another graphics API of this process: a HANDLE on Windows, a file descriptor elsewhere.

#include "core/internal_export.h"

#include <utility>

namespace prism::device {

class PRISM_INTERNAL_API SharedHandle {
public:
#if defined(_WIN32)
    using Value = void*;
    static constexpr Value kNone = nullptr;
#else
    using Value = int;
    static constexpr Value kNone = -1;
#endif

    SharedHandle() = default;
    // Owns `value` from now on.
    explicit SharedHandle(Value value) : m_value(value) {}
    SharedHandle(SharedHandle&& other) noexcept : m_value(other.Release()) {}
    SharedHandle& operator=(SharedHandle&& other) noexcept
    {
        if (this != &other) {
            Close();
            m_value = other.Release();
        }
        return *this;
    }
    ~SharedHandle() { Close(); }

    explicit operator bool() const { return m_value != kNone; }
    Value Get() const { return m_value; }
    // Gives the handle away: whoever took it closes it.
    Value Release() { return std::exchange(m_value, kNone); }
    void Close();
    // Another handle of the same object; none when the system gives none.
    SharedHandle Duplicate() const;

private:
    Value m_value = kNone;
};

} // namespace prism::device
