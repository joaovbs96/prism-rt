// The material call caches on disk: cache files with a checked trailer, and
// the driver's pipeline caches.

#include "vulkan_material_calls.h"
#include "vulkan_material_calls_internal.h"

#include "cache/cache.h"
#include "cache/disk_guard.h"
#include "core/utf8_path.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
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

namespace {

std::vector<char> ReadFile(std::filesystem::path const& path)
{
    std::vector<char> bytes;
    if (std::ifstream file{path, std::ios::binary})
        bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return bytes;
}

// The trailer of a cache file.
struct CacheTrailer {
    char magic[8];
    uint64_t size;
    uint64_t digest;
    uint64_t extra;
};
constexpr char kCacheMagic[8] = {'P', 'R', 'I', 'S', 'M', 'C', 'F', '1'};

uint64_t CacheDigest(const char* data, size_t size)
{
    uint64_t a = 1469598103934665603ull;
    for (size_t i = 0; i < size; ++i) a = (a ^ uint8_t(data[i])) * 1099511628211ull;
    return a ^ (uint64_t(size) * 0x9e3779b97f4a7c15ull);
}

// Writes `bytes` to `path` and makes them durable before returning.
bool WriteDurably(std::filesystem::path const& path, std::vector<char> const& bytes)
{
#ifdef _WIN32
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, bytes.data(), DWORD(bytes.size()), &written, nullptr) &&
        written == bytes.size() && FlushFileBuffers(file);
    CloseHandle(file);
    return ok;
#else
    FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) return false;
    bool ok = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size() && std::fflush(file) == 0;
    ok = fsync(fileno(file)) == 0 && ok;
    return std::fclose(file) == 0 && ok;
#endif
}

// Ignore stored pipeline caches (PRISM_VULKAN_PIPELINE_CACHE=0), to measure the driver's compile.
bool PipelineCacheSetting()
{
    const char* value = Setting("PRISM_VULKAN_PIPELINE_CACHE");
    return !value || std::strcmp(value, "0") != 0;
}

} // namespace

namespace detail {

// A VkPipelineCache with the data of `file` (empty if missing, torn, for
// another device, or rejected by the driver); `extra` is the value stored with it.
VkPipelineCache LoadPipelineCache(VkDevice device, VkPhysicalDeviceProperties const& properties,
                                  std::filesystem::path const& file, size_t* loadedBytes, uint64_t* extra)
{
    std::vector<char> data = PipelineCacheSetting() ? ReadCacheFile(file, extra) : std::vector<char>();
    if (!PipelineCacheDataMatches(data, properties)) data.clear();
    if (data.empty() && extra) *extra = 0;
    *loadedBytes = data.size();
    VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    info.initialDataSize = data.size();
    info.pInitialData = data.empty() ? nullptr : data.data();
    VkPipelineCache cache = VK_NULL_HANDLE;
    if (vkCreatePipelineCache(device, &info, nullptr, &cache) == VK_SUCCESS) return cache;
    *loadedBytes = 0;
    info.initialDataSize = 0;
    info.pInitialData = nullptr;
    return vkCreatePipelineCache(device, &info, nullptr, &cache) == VK_SUCCESS ? cache : VK_NULL_HANDLE;
}

// Stores `cache` in `file` if it grew, and destroys it.
void StorePipelineCache(VkDevice device, VkPipelineCache cache, std::filesystem::path const& file,
                        size_t loadedBytes, bool succeeded, uint64_t extra)
{
    if (!cache) return;
    size_t size = 0;
    if (succeeded && vkGetPipelineCacheData(device, cache, &size, nullptr) == VK_SUCCESS && size > 0 &&
        size != loadedBytes) {
        std::vector<char> data(size);
        if (vkGetPipelineCacheData(device, cache, &size, data.data()) == VK_SUCCESS)
            WriteCacheFile(file, data.data(), size, extra);
    }
    vkDestroyPipelineCache(device, cache, nullptr);
}

} // namespace detail

void WriteCacheFile(std::filesystem::path const& path, void const* data, size_t size, uint64_t extra)
{
    // The driver's pipeline caches stay in memory while the persistent caches
    // are off (src/cache/cache.h).
    if (path.extension() == ".vkpc" && !prism::cache::Enabled()) return;
    static std::atomic<uint64_t> serial{0};
    std::vector<char> bytes(static_cast<const char*>(data), static_cast<const char*>(data) + size);
    CacheTrailer trailer{};
    std::memcpy(trailer.magic, kCacheMagic, sizeof(kCacheMagic));
    trailer.size = size;
    trailer.digest = CacheDigest(bytes.data(), size);
    trailer.extra = extra;
    bytes.insert(bytes.end(), reinterpret_cast<const char*>(&trailer),
                 reinterpret_cast<const char*>(&trailer) + sizeof(trailer));
    // Skipped files stay in memory (the next run builds them again).
    auto ticket = prism::cache::BeginListedWrite(path, bytes.size(), prism::cache::WriteClass::Optional);
    if (!ticket.write()) return;
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    const auto temporary = Utf8Path(Utf8(path) + std::format(".{}.{}.tmp",
        std::hash<std::thread::id>{}(std::this_thread::get_id()), ++serial));
    if (!WriteDurably(temporary, bytes)) {
        std::filesystem::remove(temporary, error);
        return;
    }
    // Concurrent readers see the previous complete file or this one.
    std::filesystem::rename(temporary, path, error);
    if (error) std::filesystem::remove(temporary, error);
    else ticket.Written(bytes.size());
}

std::vector<char> ReadCacheFile(std::filesystem::path const& path, uint64_t* extra)
{
    if (path.extension() == ".vkpc" && !prism::cache::Enabled()) return {};
    std::vector<char> bytes = ReadFile(path);
    CacheTrailer trailer{};
    if (bytes.size() < sizeof(trailer)) return {};
    std::memcpy(&trailer, bytes.data() + bytes.size() - sizeof(trailer), sizeof(trailer));
    const size_t size = bytes.size() - sizeof(trailer);
    if (std::memcmp(trailer.magic, kCacheMagic, sizeof(kCacheMagic)) != 0 || trailer.size != size ||
        trailer.digest != CacheDigest(bytes.data(), size))
        return {};
    bytes.resize(size);
    if (extra) *extra = trailer.extra;
    prism::cache::Touch(path);
    return bytes;
}

bool PlausibleSpirv(std::vector<char> const& bytes)
{
    uint32_t magic = 0;
    if (bytes.size() < 20 || bytes.size() % 4 != 0) return false;
    std::memcpy(&magic, bytes.data(), 4);
    return magic == 0x07230203u;
}

bool PipelineCacheDataMatches(std::vector<char> const& data, VkPhysicalDeviceProperties const& properties)
{
    VkPipelineCacheHeaderVersionOne header{};
    if (data.size() < sizeof(header)) return false;
    std::memcpy(&header, data.data(), sizeof(header));
    return header.headerSize >= sizeof(header) && header.headerSize <= data.size() &&
        header.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
        header.vendorID == properties.vendorID && header.deviceID == properties.deviceID &&
        std::memcmp(header.pipelineCacheUUID, properties.pipelineCacheUUID, VK_UUID_SIZE) == 0;
}

} // namespace prism::device::vulkan
