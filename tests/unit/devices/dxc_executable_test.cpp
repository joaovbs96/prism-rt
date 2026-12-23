// ResolveDxcExecutable (src/device/gpu/dxc_executable.h): PRISM_DXC, PRISM_DXC_DEFAULT, then the configured
// compiler if it exists, else the first dxc in an absolute PATH directory (never the current
// directory).

#include "device/gpu/dxc_executable.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

int failures = 0;

void check(std::string const& got, std::string const& expected, char const* what)
{
    if (got != expected) {
        std::fprintf(stderr, "FAILED: %s: got '%s', expected '%s'\n", what, got.c_str(), expected.c_str());
        ++failures;
    }
}

} // namespace

int main()
{
    using prism::device::gpu::ResolveDxcExecutable;
    namespace fs = std::filesystem;
    const fs::path present = fs::temp_directory_path() / "prism_dxc_executable_test_dxc";
    { std::ofstream(present) << "#!/bin/sh\n"; }
    const std::string existing = present.string();
    const std::string missing = (fs::temp_directory_path() / "prism_dxc_executable_test_missing" / "dxc").string();
#ifdef _WIN32
    const char separator = ';';
    const char* file = "dxc.exe";
#else
    const char separator = ':';
    const char* file = "dxc";
#endif
    // A PATH directory with a dxc, and a relative directory (as the current
    // directory would be) with one too.
    const fs::path onPath = fs::temp_directory_path() / "prism_dxc_executable_test_path";
    const fs::path relative = "prism_dxc_executable_test_relative";
    fs::create_directories(onPath);
    fs::create_directories(fs::current_path() / relative);
    { std::ofstream(onPath / file) << "#!/bin/sh\n"; }
    { std::ofstream(fs::current_path() / relative / file) << "#!/bin/sh\n"; }
    const std::string found = (onPath / file).string();
    const std::string path = relative.string() + separator + separator + "." + separator + onPath.string();

    check(ResolveDxcExecutable("/custom/dxc", nullptr, existing.c_str(), path.c_str()), "/custom/dxc",
          "PRISM_DXC wins over a configured compiler");
    check(ResolveDxcExecutable("/custom/dxc", nullptr, missing.c_str(), path.c_str()), "/custom/dxc",
          "PRISM_DXC wins over a missing one");
    check(ResolveDxcExecutable(nullptr, nullptr, existing.c_str(), path.c_str()), existing, "the configured compiler when it exists");
    check(ResolveDxcExecutable("/custom/dxc", existing.c_str(), nullptr, path.c_str()), "/custom/dxc",
          "PRISM_DXC wins over PRISM_DXC_DEFAULT");
    check(ResolveDxcExecutable(nullptr, existing.c_str(), (onPath / file).string().c_str(), path.c_str()), existing,
          "PRISM_DXC_DEFAULT wins over the configured compiler");
    check(ResolveDxcExecutable(nullptr, missing.c_str(), existing.c_str(), path.c_str()), existing,
          "a missing PRISM_DXC_DEFAULT is passed over");
    check(ResolveDxcExecutable("", nullptr, existing.c_str(), path.c_str()), existing, "an empty PRISM_DXC counts as unset");
    check(ResolveDxcExecutable(nullptr, nullptr, missing.c_str(), path.c_str()), found,
          "PATH's absolute directories when the configured compiler is missing");
    check(ResolveDxcExecutable(nullptr, nullptr, nullptr, path.c_str()), found, "PATH without a configured compiler");
    check(ResolveDxcExecutable(nullptr, nullptr, fs::temp_directory_path().string().c_str(), path.c_str()), found,
          "a directory is not a compiler");
    const std::string relativeOnly = relative.string() + separator + "." + separator;
    check(ResolveDxcExecutable(nullptr, nullptr, nullptr, relativeOnly.c_str()), "",
          "relative and empty PATH entries (the current directory) are never searched");
    check(ResolveDxcExecutable(nullptr, nullptr, nullptr, nullptr), "", "no PATH: no compiler");
    // A folder with characters inside and outside the Windows code page.
    const fs::path nonAscii = fs::temp_directory_path() / u8"prism_dxc_executable_test_\u00e9_\u5834\u9762";
    fs::create_directories(nonAscii);
    { std::ofstream(nonAscii / file) << "#!/bin/sh\n"; }
    const std::string utf8 = prism::Utf8(nonAscii / file);
    check(ResolveDxcExecutable(nullptr, utf8.c_str(), existing.c_str(), path.c_str()), utf8,
          "PRISM_DXC_DEFAULT in a non-ASCII folder");
    check(ResolveDxcExecutable(nullptr, nullptr, utf8.c_str(), path.c_str()), utf8,
          "the configured compiler in a non-ASCII folder");
    check(ResolveDxcExecutable(nullptr, nullptr, nullptr, prism::Utf8(nonAscii).c_str()), utf8,
          "a non-ASCII PATH directory");
    fs::remove(present);
    fs::remove_all(onPath);
    fs::remove_all(nonAscii);
    fs::remove_all(fs::current_path() / relative);
    if (failures) return EXIT_FAILURE;
    std::printf("dxc executable resolution: ok\n");
    return EXIT_SUCCESS;
}
