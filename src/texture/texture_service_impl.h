#pragma once

// Shared by the texture service's sources (texture_service.cpp, texture_keys.cpp,
// texture_decode.cpp, texture_cache_disk.cpp): the state of a resource and of the
// service, the preparation budget, the cross-process cache lock and the decodes.
#include "texture_service.h"
#include "core/resource_limits.h"
#include "core/load_profile.h"
#include "texture_writer.h"
#include "gpu_file.h"
#include "gpu_prepared.h"
#include "native_sampler.h"
#include "core/fingerprint_records.h"
#include "core/utf8_path.h"
#include "cache/cache.h"
#include "cache/cache_formats.h"
#include "cache/store.h"
#include "color/color_management.h"

#include <OpenImageIO/imagebuf.h>
#include <OpenImageIO/imagebufalgo.h>
#include <OpenImageIO/hash.h>
#include <OpenImageIO/filesystem.h>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_reduce.h>
#include <tbb/task_arena.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <condition_variable>
#include <deque>
#include <thread>
#include <mutex>
#include <functional>
#include <chrono>
#include <cctype>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string_view>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#ifdef _WIN32
#include <process.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace prism::texture_detail {

// Prepared resources released so far (TextureResource::Impl).
extern std::atomic<uint64_t> releasedResources;
uint64_t elapsedNanoseconds(std::chrono::steady_clock::time_point start);
uint64_t physicalMemoryMB();

// Memory admitted to cold preparations at once. A preparation holds the
// decoded source, its float copy and the mip chain while it runs (about
// 2.5 x 4WHC; see resource_limits.h), so callers that prepare
// many images concurrently, such as a UDIM family, wait here instead of
// exhausting memory. An image larger than the whole budget runs alone.
class PreparationBudget {
public:
    static PreparationBudget &instance()
    {
        static PreparationBudget budget;
        return budget;
    }
    class Reservation {
    public:
        Reservation(PreparationBudget &budget, uint64_t bytes) : m_budget(budget), m_bytes(bytes)
        {
            std::unique_lock lock(m_budget.m_mutex);
            m_budget.m_changed.wait(lock, [&] {
                return m_budget.m_used == 0 || m_budget.m_used + m_bytes <= m_budget.m_limit;
            });
            m_budget.m_used += m_bytes;
        }
        ~Reservation()
        {
            {
                std::lock_guard lock(m_budget.m_mutex);
                m_budget.m_used -= m_bytes;
            }
            m_budget.m_changed.notify_all();
        }
        Reservation(Reservation const &) = delete;
        Reservation &operator=(Reservation const &) = delete;
    private:
        PreparationBudget &m_budget;
        uint64_t m_bytes;
    };
private:
    PreparationBudget()
    {
        // Process-wide: the runtime's (the first renderer's
        // Limits::texturePrepareMiB), else an eighth of memory.
        const uint64_t physical = physicalMemoryMB();
        const uint64_t configured = prism::Runtime::Instance().settings().texturePrepareMiB;
        m_limit = (configured ? configured : std::clamp<uint64_t>(physical / 8, 2048, 16384)) << 20;
    }
    std::mutex m_mutex;
    std::condition_variable m_changed;
    uint64_t m_used = 0, m_limit = 0;
};

// The keys of a source and its preparation (texture_keys.cpp).
std::string contentKey(std::filesystem::path const &path,
                       TexturePrepareOptions const &options,
                       std::string const &trustedFingerprint,
                       uint64_t generation);
std::string sourceStamp(std::filesystem::path const &path,
                        TexturePrepareOptions const &options, uint64_t generation);
std::string fileMetadataKey(std::filesystem::path const &path);
std::string trustedFingerprintToken(TrustedTextureFingerprint const &fingerprint);
std::string rawSourceStamp(std::filesystem::path const &path,
                           TexturePrepareOptions const &options, uint64_t generation);

// Prepared textures are tiled, mipmapped OpenEXR files. A .tx suffix would make
// OIIO try its TIFF plugin first and then every other format: an expensive,
// serialized probe on each reopen. The .exr suffix selects the OpenEXR reader
// directly; legacy .tx entries are still trimmed.
constexpr char kPreparedSuffix[] = ".tx.exr";
// GPU-ready copies of prepared textures; see gpu_file.h.
constexpr char kGpuSuffix[] = ".gpu";
// The 16-bit sibling of an 8-bit GPU copy (TextureService::gpuImage at precision 16).
constexpr char kGpu16Suffix[] = ".u16.gpu";

// Excludes other processes. Without an identity: from the cache folder
// `root` (its store's lock, cache::StoreLock, exclusive), for code that
// removes or replaces cache files; it waits at most cache::kListLockTimeout
// and then goes on. Entries this process uses are listed with cache::Use
// instead, which takes the lock in shared mode. With an identity: from
// preparing the same content at the same time, so that processes started
// together on one scene prepare each texture once; this only saves work
// (publication is an atomic rename either way), so the Windows build keeps a
// per-logon-session named mutex for it.
class CrossProcessCacheLock {
public:
    explicit CrossProcessCacheLock(std::filesystem::path const &root,
                                   std::string const &identity = {})
    {
        if (identity.empty()) {
            const auto store = prism::cache::StoreContaining(root);
            m_store = prism::cache::StoreLock::Root(store.empty() ? root : store,
                                                    prism::cache::StoreLock::Mode::Exclusive,
                                                    prism::cache::kListLockTimeout);
            return;
        }
#ifdef _WIN32
        const std::string path = Utf8(std::filesystem::absolute(root).lexically_normal()) + "\\" + identity;
        const std::string digest = OIIO::SHA1::digest(path.data(), path.size());
        const std::wstring name = L"Local\\PrismTextureCache-" +
            std::wstring(digest.begin(), digest.end());
        m_handle = CreateMutexW(nullptr, FALSE, name.c_str());
        if (!m_handle) throw std::runtime_error("cannot create texture cache mutex");
        const DWORD wait = WaitForSingleObject(m_handle, INFINITE);
        if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
            CloseHandle(m_handle);
            m_handle = nullptr;
            throw std::runtime_error("cannot acquire texture cache mutex");
        }
#else
        const auto lockDir = root / ".locks";
        std::error_code ec;
        std::filesystem::create_directories(lockDir, ec);
        const auto path = lockDir / (OIIO::SHA1::digest(identity.data(), identity.size()) + ".lock");
        m_fd = open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0666);
        // A cache folder nobody can write (read-only, full) has no other
        // writer to exclude: go on without the lock file.
        if (m_fd >= 0 && flock(m_fd, LOCK_EX) != 0) {
            close(m_fd);
            m_fd = -1;
            throw std::runtime_error("cannot acquire texture cache lock");
        }
#endif
    }
    ~CrossProcessCacheLock()
    {
#ifdef _WIN32
        if (m_handle) { ReleaseMutex(m_handle); CloseHandle(m_handle); }
#else
        if (m_fd >= 0) { flock(m_fd, LOCK_UN); close(m_fd); }
#endif
    }
    CrossProcessCacheLock(CrossProcessCacheLock const &) = delete;
    CrossProcessCacheLock &operator=(CrossProcessCacheLock const &) = delete;
private:
    prism::cache::StoreLock m_store;
#ifdef _WIN32
    HANDLE m_handle = nullptr;
#else
    int m_fd = -1;
#endif
};

// A texture source opened for inspection. JPEG files with Photoshop APP13
// segments OIIO rejects are read from a copy without them.
struct SourceImage {
    std::unique_ptr<OIIO::ImageInput> input;
    OIIO::ImageSpec spec;
    std::string format;
    std::vector<unsigned char> strippedJpeg;
    std::unique_ptr<OIIO::Filesystem::IOMemReader> strippedReader;
    void closeInspected()
    {
        if (input) input->close();
        input.reset();
    }
};

// What a cold preparation of `spec` holds at once (see PreparationBudget).
uint64_t PreparationBytes(OIIO::ImageSpec const &spec);

// A source decoded for preparation: the normalized float texels the
// prepared .tx.exr stores and, when the GPU copy keeps the source's own
// storage, those texels in it.
struct DecodedImage {
    int width = 0, height = 0, channels = 0;
    OIIO::ImageSpec normalizedSpec;
    std::vector<float> pixels;
    gpu_texture::Component component = gpu_texture::Component::Float32;
    std::vector<uint8_t> gpuNative; // the GPU payload unless component is Float32
    uint32_t gpuFlags = 0;
    float gpuPeak = 0.0f;
    bool unassociateAlpha = false;
    uint64_t decodeNanoseconds = 0, pixelNanoseconds = 0;
};

// Decoding a source for preparation (texture_decode.cpp).
SourceImage OpenSource(std::filesystem::path const &absolute);
DecodedImage DecodeSource(std::filesystem::path const &absolute, TexturePrepareOptions const &options,
                          SourceImage &source);
bool WriteGpuFile(std::filesystem::path const &path, DecodedImage const &decoded, std::string *error,
                  uint64_t *fileBytes);
void AddGpuAttributes(OIIO::ImageSpec &spec, DecodedImage const &decoded);

// A prepared .tx.exr that a background writer is still producing: lookups
// and file readers of its resource wait for it.
struct PendingTexture {
    std::mutex mutex;
    std::condition_variable changed;
    bool finished = false;
    std::string error;
    void finish(std::string failure)
    {
        {
            std::lock_guard lock(mutex);
            finished = true;
            error = std::move(failure);
        }
        changed.notify_all();
    }
    // The writer's error, empty on success.
    std::string const &wait()
    {
        std::unique_lock lock(mutex);
        changed.wait(lock, [&] { return finished; });
        return error;
    }
    bool done()
    {
        std::lock_guard lock(mutex);
        return finished;
    }
};

// Threads writing prepared .tx.exr files after their GPU-ready copies were
// published, so a GPU device need not wait for them. At most
// Limits::TexturePreparationThreads() run at once; queued jobs hold their
// preparation-budget reservation, which bounds their memory. Destruction
// finishes every queued job.

class BackgroundWriters {
public:
    ~BackgroundWriters()
    {
        {
            std::lock_guard lock(m_mutex);
            m_stopping = true;
        }
        m_work.notify_all();
        for (auto &thread : m_threads) thread.join();
    }
    void submit(std::function<void()> job)
    {
        {
            std::lock_guard lock(m_mutex);
            m_queue.push_back(std::move(job));
            if (m_idle == 0 && m_threads.size() < maxThreads)
                m_threads.emplace_back([this] { run(); });
        }
        m_work.notify_one();
    }
private:
    void run()
    {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock lock(m_mutex);
                ++m_idle;
                m_work.wait(lock, [&] { return m_stopping || !m_queue.empty(); });
                --m_idle;
                if (m_queue.empty()) return;
                job = std::move(m_queue.front());
                m_queue.pop_front();
            }
            job();
        }
    }
    std::mutex m_mutex;
    std::condition_variable m_work;
    std::deque<std::function<void()>> m_queue;
    std::vector<std::thread> m_threads;
    size_t m_idle = 0;
    bool m_stopping = false;
public:
    // WriterThreads of the service's options; set before the first job.
    size_t maxThreads = 1;
};

} // namespace prism::texture_detail

namespace prism {

struct TextureResource::Impl {
    std::filesystem::path source, prepared;
    int width = 0, height = 0, channels = 0;
    std::shared_ptr<OIIO::TextureSystem> system;
    std::shared_ptr<TextureService> serviceOwner;
    // Opened on first use (TextureService::readyHandle); an alias uses its
    // base's.
    std::atomic<OIIO::TextureSystem::TextureHandle *> handle{nullptr};
    std::once_flag handleOnce;
    std::string handleError;
    // The native sampler's view of the prepared file (TextureServiceOptions::
    // nativeSampler), opened on first use after the handle; null when the
    // file is left to OpenImageIO. An alias uses its base's.
    std::unique_ptr<texture_detail::NativeTexture> native;
    std::once_flag nativeOnce;
    // The sampler of the lookups that start below the finest level, over the
    // texture system's tiles, made on first use. An alias uses its base's.
    std::unique_ptr<texture_detail::NativeTexture> limited;
    std::once_flag limitedOnce;
    // Set while the .tx.exr is written in the background.
    std::shared_ptr<texture_detail::PendingTexture> pending;
    // An alias samples its base resource's OIIO handle, so it keeps the base
    // alive: otherwise the base could expire and a later preparation of the
    // same content would invalidate the file while the alias samples it.
    std::shared_ptr<const TextureResource> base;
    ResourceVersion version;
    // The GPU-ready copy (gpu_file.h), and what to write it from if
    // the cache lacks it: the source (empty for an in-memory one) and the
    // preparation options.
    std::filesystem::path gpu;
    TexturePrepareOptions options;
    ~Impl() {
        texture_detail::releasedResources.fetch_add(1, std::memory_order_relaxed);
    }
};

struct TextureService::Impl {
    TextureServiceOptions options;
    // Where prepared textures go now: the options' directory while the
    // persistent caches are on, else this process's temporary folder.
    std::filesystem::path cacheRoot() const
    {
        return prism::cache::Enabled() ? options.cacheDirectory : prism::cache::TemporaryRoot();
    }
    // Whether `directory` is the cache root now or the one an earlier
    // resource was prepared into (the setting can change while it lives).
    bool inCacheRoot(std::filesystem::path const &directory) const
    {
        return directory == cacheRoot() || directory == options.cacheDirectory ||
            (prism::cache::InSessionDirectory(directory) && directory.parent_path() == cacheRoot());
    }
    // Where a source's prepared texture goes: a source in a session folder
    // (a texture a resolver serves from memory, cache::SessionDirectory) is
    // prepared into the session folder of the cache root, which the process
    // removes at exit; any other into the cache root.
    std::filesystem::path preparedRoot(std::filesystem::path const &source) const
    {
        return prism::cache::InSessionDirectory(source) ? prism::cache::SessionDirectory(cacheRoot()) : cacheRoot();
    }
    // Prepared textures kept in memory because their files could not be
    // written (the cache is full or read-only). The texture system reads them
    // through these readers, so they outlive it: declared before it.
    struct MemoryTexture {
        std::vector<unsigned char> bytes;
        std::unique_ptr<OIIO::Filesystem::IOMemReader> reader;
    };
    std::mutex memoryMutex;
    std::vector<std::shared_ptr<MemoryTexture>> memoryTextures;
    std::set<std::string> cacheWarnings; // cache folders already reported
    std::shared_ptr<OIIO::TextureSystem> system;
    // Called when the file `tx` in `root` could not be written (`why`):
    // builds the prepared texture in memory from `levels` and registers it
    // with the texture system under `tx`'s name, so lookups work as if the
    // file existed. Warns once per cache folder. False if that fails too.
    bool keepInMemory(std::filesystem::path const &tx, std::filesystem::path const &root,
                      OIIO::ImageSpec const &spec, std::vector<texture_writer::Level> const &levels,
                      std::string const &why);
    // Observers of prepared resources with a GPU copy (addPreparedObserver).
    std::mutex observersMutex;
    std::map<int, std::shared_ptr<const PreparedObserver>> observers;
    int nextObserver = 1;
    mutable std::mutex mutex;
    std::unordered_map<std::string, std::weak_ptr<const TextureResource>> resources;
    std::unordered_map<std::string, std::weak_ptr<const TextureResource>> resourceAliases;
    std::unordered_map<std::string, std::shared_ptr<std::mutex>> pending;
    std::unordered_map<std::string, std::string> sourceFingerprints;
    std::unordered_map<std::string, std::string> trustedSourceFingerprints;
    std::unordered_map<std::string, uint64_t> generations;
    std::unordered_map<std::string, std::shared_ptr<std::mutex>> sourceGates;
    std::unordered_map<std::string, std::vector<std::string>> sourcePreparedKeys;
    std::unordered_map<std::string, std::unordered_map<std::string, std::string>> sourceKeyStamps;
    struct DiskUsage {
        uint64_t bytes = 0, added = 0, addedAtTrim = 0, releasedAtTrim = 0;
        std::chrono::steady_clock::time_point lastTrim;
        bool known = false;
    };
    // Per cache root; see kDiskTrimInterval.
    std::unordered_map<std::string, DiskUsage> diskUsage;
    std::atomic<uint64_t> prepareCalls{0}, memoryCacheHits{0}, diskCacheHits{0};
    std::atomic<uint64_t> resourceHashCalls{0}, sourceBytesHashed{0}, sourceWaitNanoseconds{0};
    std::atomic<uint64_t> contentWaitNanoseconds{0}, preparationNanoseconds{0};
    std::atomic<uint64_t> coldPreparations{0}, inspectNanoseconds{0}, decodeNanoseconds{0};
    std::atomic<uint64_t> pixelNanoseconds{0}, mipNanoseconds{0}, publishNanoseconds{0};
    std::atomic<uint64_t> trimNanoseconds{0}, lockWaitNanoseconds{0};
    std::atomic<uint64_t> gpuWriteNanoseconds{0}, gpuFilesWritten{0}, gpuFilesFromPrepared{0};
    std::atomic<uint64_t> aheadRequests{0}, aheadPreparations{0}, aheadMemoryHits{0};
    // Keys whose resource a prepareAhead call produced; guarded by mutex.
    std::unordered_set<std::string> aheadKeys;
    // .tx.exr files being written in the background, by content key, with
    // the size of their resources; guarded by mutex.
    struct InFlight {
        std::weak_ptr<texture_detail::PendingTexture> pending;
        int width = 0, height = 0, channels = 0;
    };
    std::unordered_map<std::string, InFlight> inFlight;
    std::atomic<uint64_t> backgroundWrites{0}, backgroundWaitNanoseconds{0};
    // Tile bytes the native sampler read (NativeTexture counts them here).
    std::atomic<uint64_t> nativeTileBytesRead{0}, nativeTextures{0}, nativeFallbacks{0};
    // Last: destroyed first, finishing its jobs while the rest is alive.
    texture_detail::BackgroundWriters writers;
};

} // namespace prism
