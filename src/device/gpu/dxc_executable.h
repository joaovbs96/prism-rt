#pragma once

// Which DXC the GPU devices run to compile their kernels.

#include "core/utf8_path.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace prism::device::gpu {

// The first file `name` (on Windows `name`.exe) in a directory of `path` (a PATH value), as an
// absolute path; empty when there is none. Empty and relative entries are skipped: they name the
// current directory, which may hold the files of an untrusted scene, and a bare name would be
// looked up there (CreateProcess searches the current directory first; execv takes it as relative).
inline std::string FindOnPath(std::string_view name, char const* path)
{
#ifdef _WIN32
    constexpr char kSeparator = ';';
    const std::string file = std::string(name) + ".exe";
#else
    constexpr char kSeparator = ':';
    const std::string file(name);
#endif
    if (!path) return {};
    std::string_view rest(path);
    while (true) {
        const size_t end = rest.find(kSeparator);
        std::string_view entry = rest.substr(0, end);
#ifdef _WIN32
        if (entry.size() >= 2 && entry.front() == '"' && entry.back() == '"') entry = entry.substr(1, entry.size() - 2);
#endif
        const std::filesystem::path directory = Utf8Path(entry);
        if (!entry.empty() && directory.is_absolute()) {
            std::error_code error;
            const std::filesystem::path candidate = directory / file;
            if (std::filesystem::is_regular_file(candidate, error)) return Utf8(candidate);
        }
        if (end == std::string_view::npos) return {};
        rest.remove_prefix(end + 1);
    }
}

// `override` (PRISM_DXC) when set; else the first of the compiler a package brings along
// (`packaged`, PRISM_DXC_DEFAULT) and the one found when the build was configured
// (`configured`, PRISM_DXC_EXECUTABLE) that exists; else the first "dxc" in an absolute
// directory of `path` (PATH), as an absolute path. A build moved to another machine (an install, a
// package without its environment script) then still finds a DXC on PATH instead of failing on the
// build machine's path. Empty when there is none.
inline std::string ResolveDxcExecutable(char const* override, char const* packaged, char const* configured,
                                        char const* path)
{
    if (override && *override) return override;
    for (char const* known : {packaged, configured}) {
        std::error_code error;
        if (known && *known && std::filesystem::is_regular_file(Utf8Path(known), error)) return known;
    }
    return FindOnPath("dxc", path);
}

} // namespace prism::device::gpu
