#pragma once

// Paths as text. Every narrow string in PrismRT is UTF-8 on every platform:
// the public API's, the command line's and those OpenUSD, OpenImageIO,
// OpenColorIO, the MDL SDK and Python pass. On Windows std::filesystem::path
// converts narrow text with the code page of the process, which its host
// decides, and string() throws for the characters that code page lacks, so
// text becomes a path, and a path text, only through these functions. On
// Linux and macOS a path keeps its bytes.

#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#ifdef _WIN32
#include <locale.h>
#include <mutex>
#include <set>
#endif

namespace prism {

// The path that UTF-8 `text` names. Text that isn't UTF-8 (an old OBJ or MTL
// file, a host that passes its code page's text) is read in the code page of
// the process, else in the one of the user's language, else as Latin-1.
inline std::filesystem::path Utf8Path(std::string_view text)
{
#ifdef _WIN32
    try {
        return std::u8string(text.begin(), text.end());
    } catch (std::system_error const&) {}
    try {
        return text;
    } catch (std::system_error const&) {}
    static const _locale_t language = _create_locale(LC_CTYPE, ".ACP");
    std::wstring wide(text.size(), L'\0');
    size_t length = 0;   // with the terminator
    if (_mbstowcs_s_l(&length, wide.data(), wide.size() + 1, std::string(text).c_str(), _TRUNCATE, language) == 0) {
        wide.resize(length - 1);
        return wide;
    }
    for (size_t i = 0; i < text.size(); ++i) wide[i] = static_cast<unsigned char>(text[i]);
    return wide;
#else
    return text;
#endif
}

inline std::string Utf8(std::filesystem::path const& path)
{
#ifdef _WIN32
    const std::u8string text = path.u8string();
    return {text.begin(), text.end()};
#else
    return path.string();
#endif
}

// With '/' as the separator.
inline std::string Utf8Generic(std::filesystem::path const& path)
{
#ifdef _WIN32
    const std::u8string text = path.generic_u8string();
    return {text.begin(), text.end()};
#else
    return path.generic_string();
#endif
}

// UTF-8 for text that may not be, such as the names in an OBJ or MTL file. Each
// word is converted on its own: a message can have a UTF-8 folder beside one.
inline std::string Utf8Text(std::string_view text)
{
    std::string result;
    for (size_t space; (space = text.find(' ')) != std::string_view::npos; text.remove_prefix(space + 1))
        result += Utf8(Utf8Path(text.substr(0, space))) + ' ';
    return result + Utf8(Utf8Path(text));
}

// std::getenv for a variable that holds a path. The value stays valid.
inline const char* Utf8Getenv(const char* name)
{
#ifdef _WIN32
#pragma warning(suppress : 4996) // as getenv, which the callers use
    const wchar_t* value = _wgetenv(Utf8Path(name).c_str());
    if (!value) return nullptr;
    // Never destroyed: the code that runs at exit asks for the cache folder.
    static std::mutex& mutex = *new std::mutex;
    static std::set<std::string>& values = *new std::set<std::string>;
    std::string text = Utf8(value);
    std::lock_guard lock(mutex);
    return values.insert(std::move(text)).first->c_str();
#else
    return std::getenv(name);
#endif
}

} // namespace prism
