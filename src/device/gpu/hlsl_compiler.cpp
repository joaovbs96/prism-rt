#include "hlsl_compiler.h"
#include "dxc_executable.h"
#include "spirv_shader_clock.h"
#include "cache/cache.h"
#include "cache/cache_formats.h"
#include "cache/store.h"
#include "core/df_table_filter.h"
#include "core/exit_guard.h"
#include "core/utf8_path.h"
#include "renderer/runtime.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <format>
#include <fstream>
#include <iterator>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

// DXC runs in a process the compile can stop (a cancelled preparation) and
// limit in memory; elsewhere through popen, to the end of the compile.
#if defined(_WIN32) || defined(__linux__)
#define PRISM_DXC_RUN_LIMITED 1
#else
#define PRISM_DXC_RUN_LIMITED 0
#endif

namespace prism::device::gpu {

namespace {

#ifdef _WIN32
// SPIR-V legalization of a kernel with very many materials can take tens of
// GB; DXC is stopped at PRISM_DXC_MEMORY_MIB, by default a quarter of the
// physical memory and at most 8 GiB.
uint64_t DxcMemoryLimit()
{
    if (const char* value = std::getenv("PRISM_DXC_MEMORY_MIB"); value && *value)
        return uint64_t(std::max(256ll, std::atoll(value))) << 20;
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    const uint64_t quarter = GlobalMemoryStatusEx(&status) ? status.ullTotalPhys / 4 : uint64_t(8) << 30;
    return std::min<uint64_t>(uint64_t(8) << 30, quarter);
}

// Runs a command line (no shell) in a job limited to `memoryLimit` bytes,
// capturing its output. Returns the exit code, or -1 if it did not start.
// `cleanup`: files a cancelled run leaves for removal once the process has
// exited, which a reaper thread waits for (a terminated DXC can take a while
// to release its memory; the caller does not wait for that).
int RunLimited(std::string command, uint64_t memoryLimit, std::string* log, bool* overMemory,
               uint64_t* peakBytes, std::atomic<bool> const* cancel, bool* cancelled,
               std::vector<std::filesystem::path> cleanup = {})
{
    *overMemory = false;
    *cancelled = false;
    *peakBytes = 0;
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    HANDLE readEnd = nullptr, writeEnd = nullptr;
    if (!CreatePipe(&readEnd, &writeEnd, &inherit, 0)) return -1;
    SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
    // Only the pipe is inherited, so concurrent compiles keep no other's pipe open.
    SIZE_T attributeBytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeBytes);
    std::vector<char> attributeStorage(attributeBytes);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeStorage.data());
    InitializeProcThreadAttributeList(attributes, 1, 0, &attributeBytes);
    HANDLE inherited[] = {writeEnd};
    UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited),
                              nullptr, nullptr);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdOutput = writeEnd;
    startup.StartupInfo.hStdError = writeEnd;
    startup.lpAttributeList = attributes;
    PROCESS_INFORMATION process{};
    // A caller running above normal priority (a compile others wait for) passes it on.
    const DWORD priority = GetThreadPriority(GetCurrentThread()) > THREAD_PRIORITY_NORMAL
        ? ABOVE_NORMAL_PRIORITY_CLASS : 0;
    std::wstring wideCommand = Utf8Path(command).wstring();
    const bool started = CreateProcessW(nullptr, wideCommand.data(), nullptr, nullptr, TRUE,
                                        EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_NO_WINDOW |
                                            priority,
                                        nullptr, nullptr, &startup.StartupInfo, &process);
    DeleteProcThreadAttributeList(attributes);
    CloseHandle(writeEnd);
    if (!started) {
        CloseHandle(readEnd);
        *log = std::format("cannot run {} (error {})", command, GetLastError());
        return -1;
    }
    HANDLE job = CreateJobObjectA(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    limits.ProcessMemoryLimit = SIZE_T(memoryLimit);
    const bool limited = job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits,
                                                        sizeof(limits)) &&
                         AssignProcessToJobObject(job, process.hProcess);
    ResumeThread(process.hThread);
    char buffer[4096];
    DWORD bytes = 0;
    if (cancel) {
        // Read what is there while waiting for the exit, so a cancel stops
        // DXC within a few milliseconds (the exit itself wakes the wait).
        for (;;) {
            DWORD available = 0;
            while (PeekNamedPipe(readEnd, nullptr, 0, nullptr, &available, nullptr) && available > 0 &&
                   ReadFile(readEnd, buffer, std::min<DWORD>(sizeof(buffer), available), &bytes, nullptr) &&
                   bytes > 0)
                log->append(buffer, bytes);
            if (WaitForSingleObject(process.hProcess, 5) == WAIT_OBJECT_0) break;
            if (cancel->load(std::memory_order_relaxed)) {
                *cancelled = true;
                TerminateProcess(process.hProcess, 1);
                // The job (kill on close) and the handles go once it has
                // exited, then the files; the process may end first.
                std::thread([process, job, readEnd, cleanup = std::move(cleanup)] {
                    WaitForSingleObject(process.hProcess, INFINITE);
                    if (job) CloseHandle(job);
                    CloseHandle(process.hThread);
                    CloseHandle(process.hProcess);
                    CloseHandle(readEnd);
                    std::error_code ignored;
                    for (auto const& file : cleanup) std::filesystem::remove(file, ignored);
                }).detach();
                return -1;
            }
        }
    }
    while (ReadFile(readEnd, buffer, sizeof(buffer), &bytes, nullptr) && bytes > 0) log->append(buffer, bytes);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = DWORD(-1);
    GetExitCodeProcess(process.hProcess, &code);
    if (limited) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION used{};
        if (QueryInformationJobObject(job, JobObjectExtendedLimitInformation, &used, sizeof(used), nullptr)) {
            *peakBytes = uint64_t(used.PeakProcessMemoryUsed);
            *overMemory = code != 0 && *peakBytes + (uint64_t(64) << 20) >= memoryLimit;
        }
    }
    if (job) CloseHandle(job);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(readEnd);
    return int(code);
}
#elif defined(__linux__)
// As on Windows, but RLIMIT_AS caps DXC's address space, not its committed
// memory: a limit counts reserved mappings too.
uint64_t DxcMemoryLimit()
{
    if (const char* value = std::getenv("PRISM_DXC_MEMORY_MIB"); value && *value)
        return uint64_t(std::max(256ll, std::atoll(value))) << 20;
    const long pages = sysconf(_SC_PHYS_PAGES), pageSize = sysconf(_SC_PAGESIZE);
    const uint64_t quarter = pages > 0 && pageSize > 0 ? uint64_t(pages) * uint64_t(pageSize) / 4 : uint64_t(8) << 30;
    return std::min<uint64_t>(uint64_t(8) << 30, quarter);
}

// The arguments of a command line: separated by spaces, double quotes
// around one that contains them (the paths CompileHlsl quotes).
std::vector<std::string> SplitCommand(std::string const& command)
{
    std::vector<std::string> args;
    std::string current;
    bool quoted = false, any = false;
    for (char c : command) {
        if (c == '"') {
            quoted = !quoted;
            any = true;
        } else if (c == ' ' && !quoted) {
            if (any) args.push_back(std::move(current));
            current.clear();
            any = false;
        } else {
            current += c;
            any = true;
        }
    }
    if (any) args.push_back(std::move(current));
    return args;
}

// The largest address space the process has had (VmPeak), 0 once it is gone.
uint64_t PeakAddressSpace(pid_t pid)
{
    std::ifstream status(std::format("/proc/{}/status", pid));
    std::string line;
    while (std::getline(status, line))
        if (line.rfind("VmPeak:", 0) == 0) return uint64_t(std::strtoull(line.c_str() + 7, nullptr, 10)) << 10;
    return 0;
}

int WaitExit(pid_t pid)
{
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1;
}

// The Windows RunLimited's contract: the command (no shell) in its own
// process group, address space limited to `memoryLimit`, output captured,
// the exit code returned (-1 if it did not start or was cancelled). The
// command runs in `directory`.
int RunLimited(std::string command, uint64_t memoryLimit, std::string* log, bool* overMemory,
               uint64_t* peakBytes, std::atomic<bool> const* cancel, bool* cancelled,
               std::vector<std::filesystem::path> cleanup, std::string const& directory)
{
    *overMemory = false;
    *cancelled = false;
    *peakBytes = 0;
    // Everything the child needs exists before fork: it only makes
    // async-signal-safe calls, since other threads may hold allocator locks.
    std::vector<std::string> args = SplitCommand(command);
    if (args.empty()) return -1;
    std::vector<char*> argv;
    for (auto& arg : args) argv.push_back(arg.data());
    argv.push_back(nullptr);
    // Close-on-exec, so concurrent compiles keep no other's pipe open; the
    // second pipe reports a failed exec.
    int output[2], execError[2];
    if (pipe2(output, O_CLOEXEC) != 0) return -1;
    if (pipe2(execError, O_CLOEXEC) != 0) {
        close(output[0]);
        close(output[1]);
        return -1;
    }
    const rlimit limit{rlim_t(memoryLimit), rlim_t(memoryLimit)};
    const pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        dup2(output[1], STDOUT_FILENO);
        dup2(output[1], STDERR_FILENO);
        setrlimit(RLIMIT_AS, &limit);
        if (chdir(directory.c_str()) == 0) execv(argv[0], argv.data());
        const int code = errno;
        (void)!write(execError[1], &code, sizeof(code));
        _exit(127);
    }
    close(output[1]);
    close(execError[1]);
    if (pid < 0) {
        close(output[0]);
        close(execError[0]);
        *log = std::format("cannot run {} (error {})", command, errno);
        return -1;
    }
    // Both sides set the group, so a kill below never misses it.
    setpgid(pid, pid);
    int execCode = 0;
    const bool execFailed = read(execError[0], &execCode, sizeof(execCode)) == ssize_t(sizeof(execCode));
    close(execError[0]);
    if (execFailed) {
        close(output[0]);
        WaitExit(pid);
        *log = std::format("cannot run {} (error {})", command, execCode);
        return -1;
    }
    char buffer[4096];
    pollfd ready{output[0], POLLIN, 0};
    for (;;) {
        // Short waits: a cancel stops DXC within tens of milliseconds, and
        // the peak address space is sampled while it runs.
        const int events = poll(&ready, 1, 20);
        if (events < 0 && errno != EINTR) break;
        if (events > 0) {
            const ssize_t bytes = read(output[0], buffer, sizeof(buffer));
            if (bytes > 0) log->append(buffer, size_t(bytes));
            else if (bytes == 0 || errno != EINTR) break; // end of output: DXC exited
        }
        if (const uint64_t peak = PeakAddressSpace(pid)) *peakBytes = peak;
        if (cancel && (cancel->load(std::memory_order_relaxed) || exit_guard::HostExiting())) {
            *cancelled = true;
            kill(-pid, SIGKILL);
            // The pipe and the files go once it has exited; the caller does
            // not wait for that, the exit of a host does (core/exit_guard.h).
            std::thread([pid, fd = output[0], cleanup = std::move(cleanup),
                         work = exit_guard::Work(exit_guard::Hosted())]() mutable {
                const exit_guard::Work running = std::move(work);
                WaitExit(pid);
                close(fd);
                std::error_code ignored;
                for (auto const& file : cleanup) std::filesystem::remove(file, ignored);
            }).detach();
            return -1;
        }
    }
    close(output[0]);
    const int code = WaitExit(pid);
    // A failed allocation can be larger than what is left, so DXC's own
    // report counts too (its peak, sampled, may stay well below the limit).
    *overMemory = code != 0 && (*peakBytes + (uint64_t(64) << 20) >= memoryLimit ||
                                log->find("Out of Memory") != std::string::npos);
    return code;
}
#else
int PCloseProcess(FILE* pipe) { return pclose(pipe); }
#endif

std::string DxcExecutable()
{
#ifdef PRISM_DXC_EXECUTABLE
    return ResolveDxcExecutable(Utf8Getenv("PRISM_DXC"), Utf8Getenv("PRISM_DXC_DEFAULT"), PRISM_DXC_EXECUTABLE,
                                Utf8Getenv("PATH"));
#else
    return ResolveDxcExecutable(Utf8Getenv("PRISM_DXC"), Utf8Getenv("PRISM_DXC_DEFAULT"), nullptr, Utf8Getenv("PATH"));
#endif
}

} // namespace

std::filesystem::path ShaderCacheDirectory(std::string const& device)
{
    // The runtime's explicit cache root (RendererOptions::cacheDirectory,
    // PRISM_CACHE_DIR), else the platform's shader cache directory; the
    // process's temporary folder while the caches are off (src/cache/cache.h).
    std::filesystem::path root = prism::cache::ShaderRoot() / device;
    std::error_code ignored;
    std::filesystem::create_directories(root, ignored);
    return root;
}

// PRISM_CACHE_FORMAT(shaders.spirv) begin
std::string SourceDigest(std::string const& text)
{
    uint64_t a = 1469598103934665603ull, b = 0x9e3779b97f4a7c15ull;
    auto mix = [&](unsigned char c) {
        a = (a ^ c) * 1099511628211ull;
        b = (b + c) * 0x100000001b3ull ^ (b >> 29);
    };
    for (unsigned char c : text) mix(c);
    // The digest names cache files: the format version goes into the hash, not
    // into the name ('|' is not valid in a Windows file name).
    for (unsigned char c : prism::cache::format::Tag(prism::cache::format::kShaders)) mix(c);
    return std::format("{:016x}{:016x}-{}", a, b, text.size());
}
// PRISM_CACHE_FORMAT(shaders.spirv) end

namespace {

constexpr const char* kTooLarge = "exceeded its memory limit";

// SPIR-V: no DXC optimization. The Vulkan drivers' compilers optimize, and
// DXC's optimizer on these very large kernels is slow.
// DXIL (Metal, through the shader converter): optimized. Metal kernels
// translated from unoptimized DXIL rendered scenes with manifold next-event
// estimation differently from run to run with the same seed (a sample's
// colour lost some of its channels), also with every variable initialized;
// the kernel writes only its own pixels. By default the compute
// kernel inlines only a few material programs (layout_rules.h,
// CallablesByPrograms); more programs are called, each compiled alone.
// SPIR-V legalization inlines every function and runs out of the default
// id bound (0x3FFFFF) on kernels with many materials; DXC then crashes
// ("Internal compiler error: stack overflow"). Compacting the ids at the
// end brings the final module's bound back down to a fraction of that.
// PRISM_CACHE_FORMAT(shaders.spirv) begin
const char* TargetOptions(HlslTarget target)
{
    // PRISM_DXC_SPIRV_OPT=-O3 (a diagnostic switch) replaces -O0.
    static const std::string spirv = [] {
        const char* level = std::getenv("PRISM_DXC_SPIRV_OPT");
        return std::string("-spirv -fspv-target-env=vulkan1.3 ") + (level && *level ? level : "-O0") +
            " -fspv-max-id 268435455";
    }();
    // The Metal device's SPIRV-Cross path optimizes: its MSL is compiled from
    // source, and DXC's optimizer leaves SPIRV-Cross less code to translate.
    if (target == HlslTarget::SpirvOptimized) return "-spirv -fspv-target-env=vulkan1.3 -O3 -fspv-max-id 268435455";
    return target == HlslTarget::Dxil ? "-O3 -Qstrip_debug -Qstrip_reflect" : spirv.c_str();
}
// PRISM_CACHE_FORMAT(shaders.spirv) end

} // namespace

// The profile and entry options of a stage.
std::string StageOptions(HlslStage const& stage)
{
    std::string options = stage.entry.empty() ? std::format("-T {}", stage.profile)
                                              : std::format("-T {} -E {}", stage.profile, stage.entry);
    if (!stage.options.empty()) options += " " + stage.options;
    return options;
}

namespace {
// The BSDF data tables filtered as the MDL SDK's runtime does
// (mdl_runtime.hlsl, PRISM_DF_SMOOTHERSTEP): the default;
// PRISM_DF_TABLE_FILTER=trilinear filters them trilinearly.
std::string const& DfTableDefines()
{
    static const std::string defines = prism::core::DfTableSdkFilter()
        ? std::string("#define PRISM_DF_SMOOTHERSTEP 1\n")
        : std::string();
    return defines;
}
} // namespace

std::string HlslCompilerSignature(HlslTarget target, HlslStage const& stage)
{
    std::string signature = DxcExecutable() + " " + StageOptions(stage) + " -HV 2021 " + TargetOptions(target);
    if (!DfTableDefines().empty()) signature += " df-tables:sdk";
#if PRISM_DXC_RUN_LIMITED
    signature += std::format(" memory {}", DxcMemoryLimit());
#endif
    return signature;
}

std::string HlslPackKey(std::string const& source, HlslTarget target, HlslStage const& stage)
{
    std::string text = StageOptions(stage) + " -HV 2021 " + TargetOptions(target) + "\n" + DfTableDefines();
    text.reserve(text.size() + source.size());
    std::copy_if(source.begin(), source.end(), std::back_inserter(text), [](char c) { return c != '\r'; });
    return SourceDigest(text);
}

bool HlslTooLarge(std::string const& error) { return error.find(kTooLarge) != std::string::npos; }

namespace {
constexpr const char* kCancelled = "DXC compile cancelled";
}

bool HlslCancelled(std::string const& error) { return error == kCancelled; }

bool CompileHlsl(std::string const& sourceText, HlslTarget target, std::filesystem::path const& workDirectory,
                 std::vector<char>* binary, std::string* error, HlslStage const& stage, HlslCompileStats* stats,
                 std::atomic<bool> const* cancel)
{
    const std::string source = DfTableDefines() + sourceText;
    const auto start = std::chrono::steady_clock::now();
    if (cancel && (cancel->load(std::memory_order_relaxed) || exit_guard::HostExiting())) {
        if (error) *error = kCancelled;
        return false;
    }
    const std::string dxc = DxcExecutable();
    if (dxc.empty()) {
        if (error) *error = "no DXC found: set PRISM_DXC to the dxc executable, or put its folder on PATH";
        return false;
    }
    // Unique per compile: a cancelled one's files are removed later (RunLimited),
    // and thread ids repeat between processes that share the folder.
    static std::atomic<uint64_t> serial{0};
    const std::string stem = SourceDigest(source) +
        std::format(".{}.{}.{}", prism::cache::CurrentProcessId(),
                    std::hash<std::thread::id>{}(std::this_thread::get_id()), ++serial);
    const auto input = workDirectory / (stem + ".hlsl");
    const auto output = workDirectory / (stem + (target == HlslTarget::Dxil ? ".dxil" : ".spv"));
    // Listed before they exist: a trim of any process, such as one for the
    // free-space floor, could remove them while DXC runs.
    prism::cache::Use(std::vector<std::filesystem::path>{input, output});
    std::ofstream(input, std::ios::binary).write(source.data(), std::streamsize(source.size()));
    const std::string targetOptions = TargetOptions(target);
#ifdef __linux__
    // The pinned DXC opens no file on Linux whose path has more than one byte
    // beyond one per character (two accented letters, one Japanese one): it
    // runs in the work directory and gets the bare names.
    const std::string program = std::filesystem::absolute(dxc).string();
    const std::string outputName = output.filename().string(), inputName = input.filename().string();
#else
    const std::string program = dxc, outputName = Utf8(output), inputName = Utf8(input);
#endif
    const std::string command = std::format("\"{}\" {} -HV 2021 {} -Fo \"{}\" \"{}\"", program,
                                            StageOptions(stage), targetOptions, outputName, inputName);
    std::string log;
#if PRISM_DXC_RUN_LIMITED
    const uint64_t memoryLimit = DxcMemoryLimit();
    bool overMemory = false, cancelled = false;
    uint64_t peakBytes = 0;
    // A cancelled run removes neither the partial output nor the source
    // itself: RunLimited does once DXC has exited.
    const int status = RunLimited(command, memoryLimit, &log, &overMemory, &peakBytes, cancel, &cancelled,
                                  {output, input}
#ifdef __linux__
                                  , workDirectory.empty() ? std::string(".") : workDirectory.string()
#endif
                                  );
    if (cancelled) {
        binary->clear();
        if (error) *error = kCancelled;
        return false;
    }
    if (stats) stats->peakBytes = peakBytes;
    if (overMemory)
        log = std::format("DXC {} of {} MiB (PRISM_DXC_MEMORY_MIB): the kernel of this scene's materials is "
                          "too large to compile", kTooLarge, memoryLimit >> 20);
#else
    FILE* pipe = popen((command + " 2>&1").c_str(), "r");
    char buffer[4096];
    while (pipe && fgets(buffer, sizeof(buffer), pipe)) log += buffer;
    const int status = pipe ? PCloseProcess(pipe) : -1;
#endif
    if (stats) stats->seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::ifstream file(output, std::ios::binary);
    binary->assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    file.close();
    std::error_code ignored;
    std::filesystem::remove(output, ignored);
    if (status != 0 || binary->empty()) {
        // Keep the source for inspection (named per source for concurrent library compiles).
        const std::string kept = stage.entry == "main" ? std::string("failed_kernel.hlsl") : stem + ".failed.hlsl";
        std::filesystem::rename(input, workDirectory / kept, ignored);
        if (error) *error = "DXC failed: " + log.substr(0, 4000);
        return false;
    }
    std::filesystem::remove(input, ignored);
    // The cost profile's clock placeholders (spirv_shader_clock.h).
    if (target != HlslTarget::Dxil && source.find("PRISM_COST_CLOCK_TOKEN") != std::string::npos &&
        !PatchShaderClock(*binary, error)) {
        binary->clear();
        return false;
    }
    return true;
}

} // namespace prism::device::gpu
