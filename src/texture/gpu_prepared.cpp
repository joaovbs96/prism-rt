#include "gpu_prepared.h"
#include "core/utf8_path.h"

#include <OpenEXRConfig.h>
#include <openexr.h>
#include <tbb/enumerable_thread_specific.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string_view>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

// exr_get_tile_counts came with OpenEXR 3.2.
#if OPENEXR_VERSION_MAJOR > 3 || (OPENEXR_VERSION_MAJOR == 3 && OPENEXR_VERSION_MINOR >= 2)
#define PRISM_EXR_HAS_TILE_COUNTS 1
#else
#define PRISM_EXR_HAS_TILE_COUNTS 0
#endif

namespace prism::gpu_texture {
namespace {

// Tiles decoded per task.
constexpr int kTilesPerTask = 16;

// The whole file mapped read-only: the OpenEXR reader's reads become copies,
// so threads decoding tiles of one file do not queue on one file handle.
class MappedFile {
public:
    explicit MappedFile(std::filesystem::path const &path)
    {
#ifdef _WIN32
        m_file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
        if (m_file == INVALID_HANDLE_VALUE) return;
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(m_file, &size) || size.QuadPart <= 0) return;
        m_mapping = CreateFileMappingW(m_file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!m_mapping) return;
        m_data = static_cast<uint8_t const *>(MapViewOfFile(m_mapping, FILE_MAP_READ, 0, 0, 0));
        if (m_data) m_size = uint64_t(size.QuadPart);
#else
        const int fd = ::open(path.c_str(), O_RDONLY);
        if (fd < 0) return;
        struct stat info{};
        if (fstat(fd, &info) == 0 && info.st_size > 0) {
            void *data = mmap(nullptr, size_t(info.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
            if (data != MAP_FAILED) {
                m_data = static_cast<uint8_t const *>(data);
                m_size = uint64_t(info.st_size);
            }
        }
        ::close(fd);
#endif
    }
    ~MappedFile()
    {
#ifdef _WIN32
        if (m_data) UnmapViewOfFile(m_data);
        if (m_mapping) CloseHandle(m_mapping);
        if (m_file != INVALID_HANDLE_VALUE) CloseHandle(m_file);
#else
        if (m_data) munmap(const_cast<uint8_t *>(m_data), size_t(m_size));
#endif
    }
    MappedFile(MappedFile const &) = delete;
    MappedFile &operator=(MappedFile const &) = delete;
    uint8_t const *data() const { return m_data; }
    uint64_t size() const { return m_size; }
private:
#ifdef _WIN32
    HANDLE m_file = INVALID_HANDLE_VALUE;
    HANDLE m_mapping = nullptr;
#endif
    uint8_t const *m_data = nullptr;
    uint64_t m_size = 0;
};

int64_t ReadMapped(exr_const_context_t, void *userdata, void *buffer, uint64_t bytes, uint64_t offset,
                   exr_stream_error_func_ptr_t)
{
    auto const *file = static_cast<MappedFile const *>(userdata);
    if (offset >= file->size()) return -1;
    const uint64_t count = std::min(bytes, file->size() - offset);
    std::memcpy(buffer, file->data() + offset, size_t(count));
    return int64_t(count);
}

int64_t MappedSize(exr_const_context_t, void *userdata)
{
    return int64_t(static_cast<MappedFile const *>(userdata)->size());
}

struct Context {
    exr_context_t context = nullptr;
    ~Context()
    {
        if (context) exr_finish(&context);
    }
};

struct Worker {
    exr_decode_pipeline_t pipeline = EXR_DECODE_PIPELINE_INITIALIZER;
    bool initialized = false;
    std::vector<float> scratch;
};

// Splits a comma-separated list.
std::vector<std::string_view> Split(std::string_view text)
{
    std::vector<std::string_view> parts;
    size_t begin = 0;
    for (;;) {
        const size_t comma = text.find(',', begin);
        parts.push_back(text.substr(begin, comma == std::string_view::npos ? std::string_view::npos : comma - begin));
        if (comma == std::string_view::npos) return parts;
        begin = comma + 1;
    }
}

} // namespace

void EncodeExact(Component component, float const *in, size_t count, uint8_t *out, uint32_t channels)
{
    // Branch-free, so the compiler vectorizes them: the UNORM encodings are
    // lround(clamp(v, 0, 1) * max) (halves away from zero) from the truncated
    // value and the exact remainder.
    switch (component) {
    case Component::Unorm8:
        for (size_t i = 0; i != count; ++i) {
            const float v = in[i];
            const float t = (v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v) * 255.0f;
            const int k = int(t);
            out[i] = uint8_t(k + int(t - float(k) >= 0.5f));
        }
        break;
    case Component::Unorm16:
        for (size_t i = 0; i != count; ++i) {
            const float v = in[i];
            const float t = (v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v) * 65535.0f;
            const int k = int(t);
            const uint16_t q = uint16_t(k + int(t - float(k) >= 0.5f));
            std::memcpy(out + 2 * i, &q, 2);
        }
        break;
    case Component::Float16:
        for (size_t i = 0; i != count; ++i) {
            const uint16_t v = FloatToHalf(in[i]);
            std::memcpy(out + 2 * i, &v, 2);
        }
        break;
    case Component::Srgb8:
        for (size_t i = 0; i != count; ++i)
            out[i] = i % channels < 3 ? LinearToSrgb8(in[i])
                                      : uint8_t(std::lround(std::clamp(in[i], 0.0f, 1.0f) * 255.0f));
        break;
    default: std::memcpy(out, in, 4 * count);
    }
}

PreparedLevel LevelZeroFromPrepared(std::filesystem::path const &path, Header *header, std::vector<uint8_t> *level0,
                                    std::string *error)
{
    auto unavailable = [&](std::string const &why) {
        if (error) *error = why + ": " + Utf8(path.filename());
        return PreparedLevel::Unavailable;
    };
    MappedFile file(path);
    if (!file.data()) {
        if (error) *error = "cannot map " + Utf8(path);
        return PreparedLevel::Failed;
    }
    Context exr;
    exr_context_initializer_t initializer = EXR_DEFAULT_CONTEXT_INITIALIZER;
    initializer.user_data = &file;
    initializer.read_fn = &ReadMapped;
    initializer.size_fn = &MappedSize;
    const std::u8string name = path.u8string();
    if (exr_start_read(&exr.context, reinterpret_cast<char const *>(name.c_str()), &initializer) != EXR_ERR_SUCCESS) {
        if (error) *error = "cannot read " + Utf8(path);
        return PreparedLevel::Failed;
    }
    exr_const_context_t const ctx = exr.context;
    int32_t componentValue = 0, flagsValue = 0;
    float peak = 0.0f;
    int32_t channelsLength = 0;
    char const *channelsText = nullptr;
    if (exr_attr_get_int(ctx, 0, kComponentAttribute, &componentValue) != EXR_ERR_SUCCESS ||
        exr_attr_get_int(ctx, 0, kFlagsAttribute, &flagsValue) != EXR_ERR_SUCCESS ||
        exr_attr_get_float(ctx, 0, kPeakAttribute, &peak) != EXR_ERR_SUCCESS ||
        exr_attr_get_string(ctx, 0, kChannelsAttribute, &channelsLength, &channelsText) != EXR_ERR_SUCCESS ||
        !channelsText)
        return unavailable("prepared texture without GPU attributes");
    if (componentValue < int32_t(Component::Unorm8) || componentValue > int32_t(Component::Srgb8))
        return unavailable("prepared texture GPU component");
    const Component component = Component(componentValue);
    exr_storage_t storage{};
    if (exr_get_storage(ctx, 0, &storage) != EXR_ERR_SUCCESS || storage != EXR_STORAGE_TILED)
        return unavailable("prepared texture not tiled");
    exr_attr_box2i_t window{};
    int32_t width = 0, height = 0;
    if (exr_get_data_window(ctx, 0, &window) != EXR_ERR_SUCCESS || window.min.x != 0 || window.min.y != 0 ||
        exr_get_level_sizes(ctx, 0, 0, 0, &width, &height) != EXR_ERR_SUCCESS || width <= 0 || height <= 0)
        return unavailable("prepared texture data window");

    // File channels (sorted by name) to the source's order.
    const std::vector<std::string_view> order = Split(std::string_view(channelsText, size_t(channelsLength)));
    exr_attr_chlist_t const *list = nullptr;
    if (exr_get_channels(ctx, 0, &list) != EXR_ERR_SUCCESS || !list || list->num_channels < 1 ||
        list->num_channels > 4 || size_t(list->num_channels) != order.size())
        return unavailable("prepared texture channels");
    const int channels = list->num_channels;
    std::vector<int> userIndex(size_t(channels), -1);
    for (int c = 0; c < channels; ++c) {
        exr_attr_chlist_entry_t const &entry = list->entries[c];
        if (entry.x_sampling != 1 || entry.y_sampling != 1 || entry.pixel_type != EXR_PIXEL_FLOAT)
            return unavailable("prepared texture channel layout");
        const std::string_view channelName(entry.name.str, size_t(entry.name.length));
        const auto found = std::find(order.begin(), order.end(), channelName);
        if (found == order.end() || std::count(order.begin(), order.end(), channelName) != 1)
            return unavailable("prepared texture channel names");
        userIndex[size_t(c)] = int(found - order.begin());
    }
    if (component == Component::Srgb8 && channels < 3) return unavailable("prepared texture channels");

    const Header h = MakeHeader(uint32_t(width), uint32_t(height), uint32_t(channels), component,
                                uint32_t(flagsValue), peak, 0);
    int32_t tileWidth = 0, tileHeight = 0, tilesX = 0, tilesY = 0;
#if PRISM_EXR_HAS_TILE_COUNTS
    if (exr_get_tile_sizes(ctx, 0, 0, 0, &tileWidth, &tileHeight) != EXR_ERR_SUCCESS ||
        exr_get_tile_counts(ctx, 0, 0, 0, &tilesX, &tilesY) != EXR_ERR_SUCCESS || tileWidth <= 0 || tileHeight <= 0 ||
        int64_t(tilesX) * tileWidth < width || int64_t(tilesY) * tileHeight < height)
        return unavailable("prepared texture tiles");
#else
    // exr_get_tile_counts is missing from OpenEXR before 3.2. Level 0's counts
    // are the ceilings of its size over the tile size.
    if (exr_get_tile_sizes(ctx, 0, 0, 0, &tileWidth, &tileHeight) != EXR_ERR_SUCCESS || tileWidth <= 0 ||
        tileHeight <= 0)
        return unavailable("prepared texture tiles");
    tilesX = int32_t((int64_t(width) + tileWidth - 1) / tileWidth);
    tilesY = int32_t((int64_t(height) + tileHeight - 1) / tileHeight);
#endif

    level0->resize(size_t(h.levels[0].bytes));
    const uint32_t componentBytes = ComponentBytes(component);
    const bool direct = component == Component::Float32;
    const size_t pitch = size_t(width) * channels * componentBytes;
    const size_t scratchPitch = size_t(tileWidth) * channels * sizeof(float);
    uint8_t *const out = level0->data();
    struct Task {
        int tileX, tileY, tiles;
    };
    std::vector<Task> tasks;
    for (int ty = 0; ty < tilesY; ++ty)
        for (int tx = 0; tx < tilesX; tx += kTilesPerTask) tasks.push_back({tx, ty, std::min(kTilesPerTask, tilesX - tx)});
    tbb::enumerable_thread_specific<Worker> workers;
    std::atomic<bool> failed{false}, nan{false};
    std::mutex errorMutex;
    std::string failure;
    auto fail = [&](std::string const &message) {
        std::lock_guard lock(errorMutex);
        if (!failed.exchange(true)) failure = message;
    };
    // Nothing below waits on other parallel work, so a thread never takes
    // another task in the middle of one and reuses its worker.
    tbb::parallel_for(size_t(0), tasks.size(), [&](size_t k) {
        if (failed) return;
        Task const &task = tasks[k];
        Worker &worker = workers.local();
        if (!direct && worker.scratch.size() < size_t(tileWidth) * tileHeight * channels)
            worker.scratch.resize(size_t(tileWidth) * tileHeight * channels);
        for (int i = 0; i < task.tiles && !failed; ++i) {
            exr_chunk_info_t chunk;
            if (exr_read_tile_chunk_info(ctx, 0, task.tileX + i, task.tileY, 0, 0, &chunk) != EXR_ERR_SUCCESS)
                return fail("cannot find a tile");
            exr_decode_pipeline_t &pipe = worker.pipeline;
            const exr_result_t prepared = worker.initialized ? exr_decoding_update(ctx, 0, &chunk, &pipe)
                                                              : exr_decoding_initialize(ctx, 0, &chunk, &pipe);
            if (prepared != EXR_ERR_SUCCESS || pipe.channel_count != channels) return fail("cannot decode a tile");
            const size_t pixelX = size_t(task.tileX + i) * tileWidth, pixelY = size_t(task.tileY) * tileHeight;
            uint8_t *target = direct ? out + pixelY * pitch + pixelX * channels * 4
                                     : reinterpret_cast<uint8_t *>(worker.scratch.data());
            for (int c = 0; c < channels; ++c) {
                exr_coding_channel_info_t &ch = pipe.channels[c];
                ch.decode_to_ptr = target + size_t(userIndex[size_t(c)]) * 4;
                ch.user_pixel_stride = int32_t(channels * 4);
                ch.user_line_stride = int32_t(direct ? pitch : scratchPitch);
                ch.user_bytes_per_element = 4;
                ch.user_data_type = EXR_PIXEL_FLOAT;
            }
            if (!worker.initialized) {
                if (exr_decoding_choose_default_routines(ctx, 0, &pipe) != EXR_ERR_SUCCESS)
                    return fail("cannot decode a tile");
                worker.initialized = true;
            }
            if (exr_decoding_run(ctx, 0, &pipe) != EXR_ERR_SUCCESS) return fail("cannot read a tile");
            if (direct) continue;
            for (int y = 0; y < chunk.height; ++y) {
                float const *row = worker.scratch.data() + size_t(y) * tileWidth * channels;
                const size_t values = size_t(chunk.width) * channels;
                if (component == Component::Float16)
                    for (size_t v = 0; v < values; ++v)
                        if (row[v] != row[v]) nan = true;
                EncodeExact(component, row, values, out + (pixelY + size_t(y)) * pitch + pixelX * channels * componentBytes,
                            uint32_t(channels));
            }
        }
    });
    for (Worker &worker : workers)
        if (worker.initialized) exr_decoding_destroy(ctx, &worker.pipeline);
    if (failed) {
        if (error) *error = failure + " of " + Utf8(path);
        return PreparedLevel::Failed;
    }
    if (nan) return unavailable("half texels with NaNs");
    *header = h;
    return PreparedLevel::Done;
}

} // namespace prism::gpu_texture
