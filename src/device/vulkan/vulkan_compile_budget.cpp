// How many shaders compile at once: the DXC slots, the driver's memory budget
// and the SPIR-V size limit, and the commit sampler that measures the driver.

#include "vulkan_material_calls.h"
#include "vulkan_material_calls_internal.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <format>
#include <mutex>
#include <string_view>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <unistd.h>
#endif

namespace prism::device::vulkan {

using namespace detail;

namespace detail {

CommitSampler::CommitSampler()
{
#ifdef _WIN32
    m_base = Commit();
    m_thread = std::thread([this] {
        while (!m_stop.load()) {
            m_peak = std::max(m_peak.load(), Commit());
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    });
#endif
}

CommitSampler::~CommitSampler() { stop(); }

int64_t CommitSampler::stop()
{
#ifdef _WIN32
    if (m_thread.joinable()) {
        m_stop = true;
        m_thread.join();
        m_peak = std::max(m_peak.load(), Commit());
    }
    return m_peak.load() - m_base;
#else
    return 0;
#endif
}

#ifdef _WIN32
int64_t CommitSampler::Commit()
{
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                              sizeof(counters)))
        return 0;
    return int64_t(counters.PrivateUsage);
}
#endif

// DXC processes run at once (PRISM_DXC_JOBS; each is memory capped by
// PRISM_DXC_MEMORY_MIB). DXC is single threaded: by default half the
// hardware threads, at most 12 and one per 2 GiB of physical memory.
unsigned DxcJobs()
{
    if (const char* value = Setting("PRISM_DXC_JOBS")) return unsigned(std::max(1, std::atoi(value)));
    unsigned jobs = std::clamp(std::thread::hardware_concurrency() / 2u, 1u, 12u);
#ifdef _WIN32
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status)) jobs = std::clamp(unsigned(status.ullTotalPhys >> 31), 1u, jobs);
#endif
    return jobs;
}

// Shaders compiled at once, DXC and driver (PRISM_VULKAN_COMPILE_THREADS).
// The driver compiles each library on the calling thread.
unsigned CompileThreads()
{
    if (const char* value = Setting("PRISM_VULKAN_COMPILE_THREADS")) return unsigned(std::max(1, std::atoi(value)));
    return std::clamp(std::thread::hardware_concurrency(), 1u, 16u);
}

DxcSlots& Dxc()
{
    static DxcSlots slots(DxcJobs());
    return slots;
}

} // namespace detail

size_t MaxDriverSpirvBytes()
{
    if (const char* value = Setting("PRISM_VULKAN_MAX_SPIRV_MIB"))
        return size_t(std::max(0ll, std::atoll(value))) << 20;
    return kDefaultMaxDriverSpirvMib << 20;
}

namespace {

// The memory this process may commit: the physical memory, or the limit of
// the job it runs in when lower.
uint64_t CommitLimit()
{
    static const uint64_t limit = [] {
        uint64_t bytes = uint64_t(16) << 30;
#ifdef _WIN32
        MEMORYSTATUSEX status{};
        status.dwLength = sizeof(status);
        if (GlobalMemoryStatusEx(&status)) bytes = status.ullTotalPhys;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION job{};
        if (QueryInformationJobObject(nullptr, JobObjectExtendedLimitInformation, &job, sizeof(job), nullptr)) {
            const DWORD flags = job.BasicLimitInformation.LimitFlags;
            if ((flags & JOB_OBJECT_LIMIT_JOB_MEMORY) && job.JobMemoryLimit)
                bytes = std::min<uint64_t>(bytes, job.JobMemoryLimit);
            if ((flags & JOB_OBJECT_LIMIT_PROCESS_MEMORY) && job.ProcessMemoryLimit)
                bytes = std::min<uint64_t>(bytes, job.ProcessMemoryLimit);
        }
#else
        const long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGE_SIZE);
        if (pages > 0 && size > 0) bytes = uint64_t(pages) * uint64_t(size);
#endif
        return bytes;
    }();
    return limit;
}

// Compiles running (the driver's and DXC's), and the estimated memory they hold.
struct RunningCompiles {
    std::mutex mutex;
    std::condition_variable released;
    uint32_t running = 0;
    uint64_t bytes = 0;
};

RunningCompiles& Compiles()
{
    static RunningCompiles compiles;
    return compiles;
}

} // namespace

uint64_t DriverCompileBytes(size_t spirvBytes)
{
    // A fit of the driver's peak memory, which grows with the square of the SPIR-V size:
    // 256 MiB plus 24 MiB per square MiB.
    const double mib = double(spirvBytes) / double(1 << 20);
    return uint64_t((256.0 + 24.0 * mib * mib) * double(1 << 20));
}

uint64_t DxcCompileBytes(size_t hlslBytes, MaterialCallPart part)
{
    // A fit of DXC's peak memory on the largest material callables: 64 MiB plus
    // 260 MiB per square MiB for a whole program; its parts legalize less of the same source.
    const double mib = double(hlslBytes) / double(1 << 20);
    const double share = part == MaterialCallPart::Sample ? 0.6 : part == MaterialCallPart::Evaluate ? 0.45 : 1.0;
    return uint64_t((64.0 + share * 260.0 * mib * mib) * double(1 << 20));
}

uint64_t DxcKernelBytes(std::string_view source)
{
    // A kernel's DXC peak follows its features more than its size, and volumes about
    // double it: bounds for the two, and the size fit for sources above them.
    const bool volumes = source.find("#define PRISM_FEATURE_VOLUMES 1") != std::string_view::npos;
    return std::max(DxcCompileBytes(source.size()), uint64_t(volumes ? 1536 : 768) << 20);
}

void SimulatedDriverDelay()
{
    static const int delayMs = [] {
        const char* value = std::getenv("PRISM_TEST_VULKAN_DRIVER_DELAY_MS");
        return value && *value ? std::max(0, std::atoi(value)) : 0;
    }();
    if (delayMs > 0) std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
}

uint64_t DriverMemoryBudget()
{
    if (const char* value = Setting("PRISM_VULKAN_DRIVER_MEMORY_MIB"))
        return uint64_t(std::max(1ll, std::atoll(value))) << 20;
    return std::max(CommitLimit() / 4, uint64_t(1) << 30);
}

CompileMemorySlot::CompileMemorySlot(uint64_t bytes) : m_bytes(bytes)
{
    auto& compiles = Compiles();
    const uint64_t budget = DriverMemoryBudget();
    std::unique_lock lock(compiles.mutex);
    compiles.released.wait(lock, [&] { return compiles.running == 0 || compiles.bytes + m_bytes <= budget; });
    ++compiles.running;
    compiles.bytes += m_bytes;
}

CompileMemorySlot::~CompileMemorySlot()
{
    auto& compiles = Compiles();
    {
        std::lock_guard lock(compiles.mutex);
        --compiles.running;
        compiles.bytes -= m_bytes;
    }
    compiles.released.notify_all();
}

std::string DriverSpirvLimitError(size_t bytes, std::string_view shader)
{
    const size_t limit = MaxDriverSpirvBytes();
    if (limit == 0) return {};
    if (bytes > limit)
        return std::format("{} too large for the driver: {} KB of SPIR-V, above the {} MiB limit "
                           "(PRISM_VULKAN_MAX_SPIRV_MIB)", shader, bytes >> 10, limit >> 20);
    if (const uint64_t needed = DriverCompileBytes(bytes); needed > CommitLimit() / 2)
        return std::format("{} too large for the driver: {} KB of SPIR-V needs about {} MiB to compile, above "
                           "half of the {} MiB this process may use (PRISM_VULKAN_MAX_SPIRV_MIB=0 tries anyway)",
                           shader, bytes >> 10, needed >> 20, CommitLimit() >> 20);
    return {};
}

} // namespace prism::device::vulkan
