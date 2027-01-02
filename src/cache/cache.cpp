#include "cache.h"
#include "store.h"
#include "trim_engine.h"

#include "core/utf8_path.h"
#include "renderer/renderer_options.h"
#include "renderer/runtime.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <cerrno>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#include <sys/types.h>
#endif
#endif

namespace prism::cache {

namespace {

constexpr int64_t kSlackTicks = 20'000'000; // 2 s of 100 ns ticks
constexpr char kPreparedSuffix[] = ".tx.exr";
constexpr char kGpuSuffix[] = ".gpu";
constexpr char kGpu16Suffix[] = ".u16.gpu";

std::mutex gTemporaryMutex;
std::filesystem::path gTemporaryRoot;
std::vector<std::function<void()>> gReleaseHooks;

using Ticks = std::chrono::duration<int64_t, std::ratio<1, 10'000'000>>;

// A file time as 100 ns ticks since the Unix epoch, through the two clocks'
// current readings (the standard library here has no file_clock::to_sys).
int64_t FileTicks(std::filesystem::file_time_type time)
{
    const auto fileNow = std::filesystem::file_time_type::clock::now();
    const auto systemNow = std::chrono::system_clock::now();
    return std::chrono::duration_cast<Ticks>(systemNow.time_since_epoch()).count() +
           std::chrono::duration_cast<Ticks>(time - fileNow).count();
}

int64_t NowTicks()
{
    return std::chrono::duration_cast<std::chrono::duration<int64_t, std::ratio<1, 10'000'000>>>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

bool EndsWith(std::string const& name, std::string_view suffix)
{
    return name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
}

} // namespace

// A temporary file a preparation writes before renaming it into place
// (<key>.<pid>.<serial>.tmp.exr, <key>.gpu.<pid>.<serial>.tmp) whose process
// has exited: a crash or a kill left it behind.
bool AbandonedTemporary(std::string const& filename)
{
    std::vector<std::string> parts;
    for (size_t begin = 0;;) {
        const size_t dot = filename.find('.', begin);
        parts.push_back(filename.substr(begin, dot - begin));
        if (dot == std::string::npos) break;
        begin = dot + 1;
    }
    const auto tmp = std::find(parts.begin(), parts.end(), "tmp");
    if (tmp == parts.end() || tmp - parts.begin() < 3) return false;
    const std::string& pid = *(tmp - 2);
    if (pid.empty() || pid.find_first_not_of("0123456789") != std::string::npos) return false;
    try {
        bool exists = false;
        (void)ProcessStartTicks(std::stoull(pid), &exists);
        return !exists;
    } catch (...) { return false; }
}

namespace {

// Any other temporary file (*.tmp) untouched for a day.
bool StaleTemporary(std::filesystem::path const& path, std::filesystem::file_time_type time)
{
    if (path.extension() != ".tmp") return false;
    return NowTicks() - FileTicks(time) > int64_t(24) * 3600 * 10'000'000;
}

std::filesystem::path PlatformShaderRoot()
{
    return PlatformShaderDirectory(Utf8Getenv, [] { return std::filesystem::temp_directory_path(); });
}

std::filesystem::path TemporaryBase()
{
    std::error_code ec;
    return std::filesystem::temp_directory_path(ec) / "PrismRT-nocache";
}

void RemoveTemporaryAtExit() { RemoveTemporaryRoot(); }

} // namespace

// The directories whose files the LRU budget covers, besides the textures
// at the root.
void ShaderDirectories(std::filesystem::path const& root, std::filesystem::path const& shaderRoot,
                       std::vector<std::filesystem::path>* directories)
{
    std::set<std::filesystem::path> seen;
    auto add = [&](std::filesystem::path path) {
        std::error_code ec;
        auto canonical = std::filesystem::weakly_canonical(path, ec);
        if (ec) canonical = path;
        if (seen.insert(canonical).second) directories->push_back(std::move(path));
    };
    add(root / "gpu-programs");
    add(root / "gpu-structure");
    add(root / "gpu-link-units");
    if (!shaderRoot.empty())
        for (const char* device : {"vulkan", "metal", "report"}) add(shaderRoot / device);
}

bool ParseKind(std::string_view text, Kind* kind)
{
    static constexpr std::pair<std::string_view, Kind> names[] = {
        {"textures", Kind::Textures}, {"materials", Kind::Materials}, {"shaders", Kind::Shaders}, {"all", Kind::All}};
    for (auto const& [name, value] : names)
        if (text == name) { if (kind) *kind = value; return true; }
    return false;
}

const char* KindName(Kind kind)
{
    switch (kind) {
    case Kind::Textures: return "textures";
    case Kind::Materials: return "materials";
    case Kind::Shaders: return "shaders";
    default: return "all";
    }
}

bool Enabled() { return Runtime::Instance().CacheEnabled(); }

bool EnabledByEnvironment()
{
    const char* value = std::getenv("PRISM_CACHE");
    if (!value || !*value) return true;
    const std::string_view mode(value);
    if (mode == "off" || mode == "0" || mode == "false" || mode == "no") return false;
    if (mode != "on" && mode != "1" && mode != "true" && mode != "yes")
        std::cerr << "PrismRT: PRISM_CACHE must be on or off; using on\n";
    return true;
}

namespace {

const char* NonEmpty(EnvironmentLookup const& lookup, const char* name)
{
    const char* value = lookup(name);
    return value && *value ? value : nullptr;
}

// The per-user folder <base>/PrismRT; empty when the environment names none.
std::filesystem::path UserCacheBase(EnvironmentLookup const& lookup)
{
#if defined(_WIN32)
    if (const char* local = NonEmpty(lookup, "LOCALAPPDATA")) return Utf8Path(local) / "PrismRT";
#elif defined(__APPLE__)
    if (const char* home = NonEmpty(lookup, "HOME"))
        return std::filesystem::path(home) / "Library" / "Caches" / "PrismRT";
#else
    // The XDG Base Directory specification: a relative XDG_CACHE_HOME is
    // invalid and ignored.
    if (const char* xdg = NonEmpty(lookup, "XDG_CACHE_HOME"); xdg && std::filesystem::path(xdg).is_absolute())
        return std::filesystem::path(xdg) / "PrismRT";
    if (const char* home = NonEmpty(lookup, "HOME")) return std::filesystem::path(home) / ".cache" / "PrismRT";
#endif
    return {};
}

} // namespace

std::filesystem::path PlatformCacheDirectory(EnvironmentLookup const& lookup, TemporaryDirectory const& temporary)
{
    if (auto base = UserCacheBase(lookup); !base.empty()) return base / "cache";
    return temporary() / "PrismRT" / "cache";
}

std::filesystem::path PlatformShaderDirectory(EnvironmentLookup const& lookup, TemporaryDirectory const& temporary)
{
    if (auto base = UserCacheBase(lookup); !base.empty()) return base;
#ifdef _WIN32
    if (const char* home = lookup("HOME")) return Utf8Path(home) / ".cache/PrismRT";
#endif
    return temporary() / "PrismRT";
}

std::filesystem::path PersistentRoot() { return Runtime::Instance().settings().CacheRoot(); }

std::filesystem::path PersistentShaderRoot()
{
    if (const auto explicitRoot = Runtime::Instance().settings().cacheDirectory; !explicitRoot.empty())
        return explicitRoot;
    return PlatformShaderRoot();
}

std::filesystem::path Root() { return Enabled() ? StoreOf(PersistentRoot()) : TemporaryRoot(); }

std::filesystem::path ShaderRoot() { return Enabled() ? StoreOf(PersistentShaderRoot()) : TemporaryRoot(); }

// ---- Processes ------------------------------------------------------------

uint64_t CurrentProcessId()
{
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return static_cast<uint64_t>(getpid());
#endif
}

std::optional<int64_t> ProcessStartTicks(uint64_t pid, bool* exists)
{
    if (exists) *exists = false;
#ifdef _WIN32
    constexpr int64_t kUnixEpochTicks = 116444736000000000ll;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (!process) {
        // Access denied: the process exists, its times are not ours to read.
        if (exists) *exists = GetLastError() == ERROR_ACCESS_DENIED;
        return std::nullopt;
    }
    std::optional<int64_t> result;
    const bool running = WaitForSingleObject(process, 0) != WAIT_OBJECT_0;
    if (running) {
        if (exists) *exists = true;
        FILETIME created{}, exited{}, kernel{}, user{};
        if (GetProcessTimes(process, &created, &exited, &kernel, &user)) {
            ULARGE_INTEGER value;
            value.LowPart = created.dwLowDateTime;
            value.HighPart = created.dwHighDateTime;
            result = static_cast<int64_t>(value.QuadPart) - kUnixEpochTicks;
        }
    }
    CloseHandle(process);
    return result;
#else
    if (kill(static_cast<pid_t>(pid), 0) != 0 && errno != EPERM) return std::nullopt;
    if (exists) *exists = true;
#ifdef __APPLE__
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, static_cast<int>(pid)};
    struct kinfo_proc info {};
    size_t size = sizeof(info);
    if (sysctl(mib, 4, &info, &size, nullptr, 0) != 0 || size == 0) return std::nullopt;
    const auto start = info.kp_proc.p_un.__p_starttime;
    return (int64_t(start.tv_sec) * 1'000'000 + start.tv_usec) * 10;
#else
    // Field 22 of /proc/<pid>/stat is the start time in clock ticks after boot.
    std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    if (!std::getline(stat, line)) return std::nullopt;
    const size_t close = line.rfind(')');
    if (close == std::string::npos) return std::nullopt;
    std::istringstream rest(line.substr(close + 1));
    std::string field;
    long long ticks = 0;
    for (int index = 3; index <= 22 && (rest >> field); ++index)
        if (index == 22) ticks = std::atoll(field.c_str());
    std::ifstream statistics("/proc/stat");
    long long boot = 0;
    while (std::getline(statistics, line))
        if (line.rfind("btime ", 0) == 0) { boot = std::atoll(line.c_str() + 6); break; }
    const long perSecond = sysconf(_SC_CLK_TCK);
    if (!boot || perSecond <= 0) return std::nullopt;
    return (boot * 10'000'000ll) + ticks * (10'000'000ll / perSecond);
#endif
#endif
}

bool OwnerAlive(uint64_t pid, std::filesystem::file_time_type fileTime)
{
    bool exists = false;
    const auto start = ProcessStartTicks(pid, &exists);
    if (!exists) return false;
    if (!start) return true;
    return FileTicks(fileTime) + kSlackTicks >= *start;
}

bool PinOwner(std::string const& filename, uint64_t* pid, std::string* key)
{
    const size_t marker = filename.rfind(".pin.");
    if (marker == std::string::npos || marker == 0) return false;
    const size_t begin = marker + 5;
    size_t end = begin;
    while (end < filename.size() && filename[end] >= '0' && filename[end] <= '9') ++end;
    if (end == begin) return false;
    try { if (pid) *pid = std::stoull(filename.substr(begin, end - begin)); } catch (...) { return false; }
    if (key) *key = filename.substr(0, marker);
    return true;
}

bool PinIsLive(std::filesystem::path const& pin)
{
    uint64_t pid = 0;
    if (!PinOwner(Utf8(pin.filename()), &pid)) return false;
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(pin, ec);
    if (ec) return false;
    return OwnerAlive(pid, time);
}

namespace {
std::once_flag gStartOnce;
std::atomic<bool> gStarted{false};
} // namespace

void Start()
{
    if (gStarted.load(std::memory_order_acquire)) return;
    // A crash can leave the temporary folder of a run with the caches off.
    std::call_once(gStartOnce, [] { SweepTemporaryRoots(); });
    if (gStarted.exchange(true, std::memory_order_acq_rel)) return;
    StartRequestedTrim();
}

bool Started() { return gStarted.load(std::memory_order_acquire); }

void MarkUsed(std::filesystem::path const& path)
{
    if (!Enabled()) return;
    Use(path);
}

void Touch(std::filesystem::path const& path)
{
    Use(path);
    std::error_code ec;
    std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ec);
}

// ---- Temporary root -------------------------------------------------------

void SweepTemporaryRoots()
{
    std::error_code ec;
    const auto base = TemporaryBase();
    for (auto const& item : std::filesystem::directory_iterator(base, ec)) {
        if (ec) break;
        const std::string name = Utf8(item.path().filename());
        const size_t dash = name.find('-');
        bool alive = false;
        if (dash != std::string::npos && dash > 0) {
            try {
                const uint64_t pid = std::stoull(name.substr(0, dash));
                const int64_t ticks = std::stoll(name.substr(dash + 1));
                bool exists = false;
                const auto start = ProcessStartTicks(pid, &exists);
                // A process whose start time cannot be read is assumed alive.
                alive = exists && (!start || *start == ticks);
            } catch (...) {}
        }
        if (alive) continue;
        std::error_code removeError;
        std::filesystem::remove_all(item.path(), removeError);
    }
}

std::filesystem::path TemporaryRoot()
{
    std::lock_guard lock(gTemporaryMutex);
    if (!gTemporaryRoot.empty()) return gTemporaryRoot;
    SweepTemporaryRoots();
    const auto ticks = ProcessStartTicks(CurrentProcessId()).value_or(0);
    gTemporaryRoot = TemporaryBase() / (std::to_string(CurrentProcessId()) + "-" + std::to_string(ticks));
    std::error_code ec;
    std::filesystem::create_directories(gTemporaryRoot, ec);
    static bool registered = false;
    if (!registered) { registered = true; std::atexit(RemoveTemporaryAtExit); }
    return gTemporaryRoot;
}

void AddReleaseHook(std::function<void()> hook)
{
    std::lock_guard lock(gTemporaryMutex);
    gReleaseHooks.push_back(std::move(hook));
}

void RemoveTemporaryRoot()
{
    std::vector<std::function<void()>> hooks;
    {
        std::lock_guard lock(gTemporaryMutex);
        if (gTemporaryRoot.empty()) return;
        hooks = gReleaseHooks;
    }
    for (auto const& hook : hooks) hook();
    std::filesystem::path root;
    {
        std::lock_guard lock(gTemporaryMutex);
        root = std::move(gTemporaryRoot);
        gTemporaryRoot.clear(); // the next use makes it again
    }
    if (root.empty()) return;
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    if (ec && std::filesystem::exists(root))
        std::cerr << "PrismRT: could not remove the temporary cache folder " << Utf8(root) << ": " << ec.message()
                  << " (the next start removes it)" << std::endl;
}

// ---- Session folders ------------------------------------------------------

namespace {
std::mutex gSessionMutex;
std::set<std::filesystem::path> gSessionDirectories;

const std::string& SessionName()
{
    static const std::string name = "session-" + std::to_string(CurrentProcessId()) + "-" +
        std::to_string(ProcessStartTicks(CurrentProcessId()).value_or(0));
    return name;
}

void RemoveSessionDirectoriesAtExit()
{
    std::vector<std::function<void()>> hooks;
    std::set<std::filesystem::path> directories;
    {
        std::lock_guard lock(gTemporaryMutex);
        hooks = gReleaseHooks;
    }
    {
        std::lock_guard lock(gSessionMutex);
        directories.swap(gSessionDirectories);
    }
    if (directories.empty()) return;
    for (auto const& hook : hooks) hook();
    for (auto const& directory : directories) {
        std::error_code ec;
        std::filesystem::remove_all(directory, ec);
    }
}

// Removes the session folders under `base` whose process no longer runs.
void SweepSessionDirectories(std::filesystem::path const& base)
{
    std::error_code ec;
    for (auto const& item : std::filesystem::directory_iterator(base, ec)) {
        if (ec) break;
        const std::string name = Utf8(item.path().filename());
        if (name.rfind("session-", 0) != 0 || name == SessionName()) continue;
        const size_t dash = name.find('-', 8);
        if (dash == std::string::npos) continue;
        bool alive = true;
        try {
            const uint64_t pid = std::stoull(name.substr(8, dash - 8));
            const int64_t ticks = std::stoll(name.substr(dash + 1));
            bool exists = false;
            const auto start = ProcessStartTicks(pid, &exists);
            // A process whose start time cannot be read is assumed alive.
            alive = exists && (!start || *start == ticks);
        } catch (...) {
            continue;
        }
        if (alive) continue;
        std::error_code removeError;
        std::filesystem::remove_all(item.path(), removeError);
    }
}
} // namespace

std::filesystem::path SessionDirectory(std::filesystem::path const& base)
{
    const std::filesystem::path directory = base / SessionName();
    std::lock_guard lock(gSessionMutex);
    if (gSessionDirectories.insert(directory).second) {
        SweepSessionDirectories(base);
        std::error_code ec;
        std::filesystem::create_directories(directory, ec);
        static bool registered = false;
        if (!registered) { registered = true; std::atexit(RemoveSessionDirectoriesAtExit); }
    }
    return directory;
}

bool InSessionDirectory(std::filesystem::path const& path)
{
    for (auto const& part : path)
        if (part == SessionName()) return true;
    return false;
}

// ---- Texture names --------------------------------------------------------

bool IsPreparedTextureFile(std::filesystem::path const& path)
{
    const std::string name = Utf8(path.filename());
    return path.extension() == ".tx" || EndsWith(name, kPreparedSuffix) || EndsWith(name, kGpuSuffix);
}

void AddPinnedNames(std::unordered_set<std::string>& names, std::string const& key)
{
    names.insert(key + kPreparedSuffix);
    names.insert(key + kGpuSuffix);
    names.insert(key + kGpu16Suffix);
    names.insert(key + ".tx");
}

} // namespace prism::cache
