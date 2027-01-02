#include "selftest/system_info.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>

#ifdef _WIN32
#include <intrin.h>
#include <windows.h>
#else
#include <sys/utsname.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#endif

namespace prism::selftest {

namespace {

std::string operatingSystem()
{
#ifdef _WIN32
    // RtlGetVersion: GetVersionEx answers for the manifest, not for the system.
    using GetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW version{sizeof(version)};
    const auto get = reinterpret_cast<GetVersion>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
    if (!get || get(&version) != 0) return "Windows";
    return std::string("Windows ") + (version.dwBuildNumber >= 22000 ? "11" : std::to_string(version.dwMajorVersion)) +
           " (" + std::to_string(version.dwMajorVersion) + "." + std::to_string(version.dwMinorVersion) + "." +
           std::to_string(version.dwBuildNumber) + ")";
#else
    utsname name{};
    uname(&name);  // the node name is not read
#ifdef __APPLE__
    char release[64] = {};
    size_t size = sizeof release;
    sysctlbyname("kern.osproductversion", release, &size, nullptr, 0);
    return std::string("macOS ") + release + " (" + name.sysname + " " + name.release + ")";
#else
    std::string system = name.sysname;
    std::ifstream os("/etc/os-release");
    for (std::string line; std::getline(os, line);)
        if (line.rfind("PRETTY_NAME=", 0) == 0) {
            system = line.substr(12);
            system.erase(std::remove(system.begin(), system.end(), '"'), system.end());
        }
    return system + " (" + name.sysname + " " + name.release + ", " + name.machine + ")";
#endif
#endif
}

std::string processor()
{
#if defined(_WIN32) && (defined(_M_X64) || defined(_M_IX86))
    int registers[4] = {};
    __cpuid(registers, 0x80000000);
    if (unsigned(registers[0]) >= 0x80000004) {
        char brand[49] = {};
        for (int leaf = 0; leaf < 3; ++leaf) {
            __cpuid(registers, int(0x80000002) + leaf);
            std::memcpy(brand + 16 * leaf, registers, 16);
        }
        return brand;
    }
#elif defined(__APPLE__)
    char brand[128] = {};
    size_t size = sizeof brand;
    if (sysctlbyname("machdep.cpu.brand_string", brand, &size, nullptr, 0) == 0) return brand;
#elif !defined(_WIN32)
    std::ifstream info("/proc/cpuinfo");
    for (std::string line; std::getline(info, line);)
        if (line.rfind("model name", 0) == 0) {
            const size_t colon = line.find(':');
            if (colon != std::string::npos) return line.substr(colon + 2);
        }
#endif
    return "unknown";
}

std::string memory()
{
    double bytes = 0;
#ifdef _WIN32
    MEMORYSTATUSEX status{sizeof(status)};
    if (GlobalMemoryStatusEx(&status)) bytes = double(status.ullTotalPhys);
#elif defined(__APPLE__)
    uint64_t total = 0;
    size_t size = sizeof total;
    if (sysctlbyname("hw.memsize", &total, &size, nullptr, 0) == 0) bytes = double(total);
#else
    bytes = double(sysconf(_SC_PHYS_PAGES)) * double(sysconf(_SC_PAGE_SIZE));
#endif
    if (bytes <= 0) return "unknown";
    char text[32];
    std::snprintf(text, sizeof text, "%.1f GiB", bytes / (1024.0 * 1024.0 * 1024.0));
    return text;
}

} // namespace

Section SystemSection()
{
    return {"System",
            {{"operating system", operatingSystem()},
             {"cpu", processor()},
             {"cpu threads", std::to_string(std::thread::hardware_concurrency())},
             {"memory", memory()}}};
}

} // namespace prism::selftest
