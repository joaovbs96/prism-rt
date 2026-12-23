#pragma once

// The C library's narrow file names are UTF-8 on the calling thread, for the
// length of a scope: OpenUSD's MaterialX files and OpenColorIO's configs and
// LUTs are opened with them, on Windows in the code page of the host. Does
// nothing on Linux and macOS. Guards nest.

#ifdef _WIN32
#include <clocale>
#include <locale.h>
#include <string>
#endif

namespace prism {

class ScopedUtf8Locale {
public:
#ifdef _WIN32
    ScopedUtf8Locale() : m_mode(_configthreadlocale(_ENABLE_PER_THREAD_LOCALE))
    {
        if (const char* current = std::setlocale(LC_CTYPE, nullptr)) m_previous = current;
        std::setlocale(LC_CTYPE, ".UTF8");
    }
    ~ScopedUtf8Locale()
    {
        std::setlocale(LC_CTYPE, m_previous.c_str());
        _configthreadlocale(m_mode);
    }
#else
    ScopedUtf8Locale() {}
#endif
    ScopedUtf8Locale(ScopedUtf8Locale const&) = delete;
    ScopedUtf8Locale& operator=(ScopedUtf8Locale const&) = delete;

private:
#ifdef _WIN32
    int m_mode;
    std::string m_previous;
#endif
};

} // namespace prism
