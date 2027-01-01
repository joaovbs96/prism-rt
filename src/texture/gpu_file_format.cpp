// The GPU texture copy files (gpu_file.h): the header, the frame table and
// the zstd frames, written durably and read level by level. The mip chain
// and the texel conversions are in gpu_file_mips.cpp.
#include "gpu_file.h"

#include "cache/disk_guard.h"
#include "core/utf8_path.h"

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_reduce.h>

#include <zstd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#ifdef _WIN32
#include <process.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace prism::gpu_texture {
namespace {

constexpr char kMagic[8] = {'P', 'R', 'I', 'S', 'M', 'G', 'T', '1'};
constexpr uint32_t kVersion = 7;
constexpr size_t kDigestBlock = size_t(1) << 20;

constexpr uint64_t P1 = 0x9E3779B185EBCA87ull, P2 = 0xC2B2AE3D27D4EB4Full, P3 = 0x165667B19E3779F9ull;

inline uint64_t Rotl(uint64_t v, int r) { return (v << r) | (v >> (64 - r)); }
inline uint64_t Round(uint64_t acc, uint64_t word) { return Rotl(acc + word * P2, 31) * P1; }
inline uint64_t Mix(uint64_t h)
{
    h ^= h >> 33;
    h *= P2;
    h ^= h >> 29;
    h *= P3;
    return h ^ (h >> 32);
}

uint64_t BlockDigest(uint8_t const *data, size_t size, uint64_t seed)
{
    uint64_t a = seed + P1 + P2, b = seed + P2, c = seed, d = seed - P1;
    size_t i = 0;
    for (; i + 32 <= size; i += 32) {
        uint64_t w[4];
        std::memcpy(w, data + i, 32);
        a = Round(a, w[0]);
        b = Round(b, w[1]);
        c = Round(c, w[2]);
        d = Round(d, w[3]);
    }
    uint64_t h = Rotl(a, 1) + Rotl(b, 7) + Rotl(c, 12) + Rotl(d, 18) + size;
    for (; i < size; ++i) h = Rotl(h ^ (uint64_t(data[i]) * P3), 11) * P1;
    return Mix(h);
}

// zstd contexts, reused across calls and threads (a context is used by one
// frame at a time). Never freed: they only hold memory.
template <class T, T *(*Create)(), size_t (*Free)(T *)> class ContextPool {
public:
    T *acquire()
    {
        {
            std::lock_guard lock(m_mutex);
            if (!m_free.empty()) {
                T *context = m_free.back();
                m_free.pop_back();
                return context;
            }
        }
        return Create();
    }
    void release(T *context)
    {
        if (!context) return;
        std::lock_guard lock(m_mutex);
        m_free.push_back(context);
    }
private:
    std::mutex m_mutex;
    std::vector<T *> m_free;
};

ZSTD_CCtx *CreateCompressor()
{
    ZSTD_CCtx *context = ZSTD_createCCtx();
    if (!context) return nullptr;
    // Parameters persist across ZSTD_compress2 calls.
    if (ZSTD_isError(ZSTD_CCtx_setParameter(context, ZSTD_c_compressionLevel, kCompressionLevel)) ||
        ZSTD_isError(ZSTD_CCtx_setParameter(context, ZSTD_c_checksumFlag, 1)) ||
        ZSTD_isError(ZSTD_CCtx_setParameter(context, ZSTD_c_contentSizeFlag, 1))) {
        ZSTD_freeCCtx(context);
        return nullptr;
    }
    return context;
}

using CompressorPool = ContextPool<ZSTD_CCtx, &CreateCompressor, &ZSTD_freeCCtx>;
using DecompressorPool = ContextPool<ZSTD_DCtx, &ZSTD_createDCtx, &ZSTD_freeDCtx>;

CompressorPool &Compressors()
{
    static auto *pool = new CompressorPool;
    return *pool;
}

DecompressorPool &Decompressors()
{
    static auto *pool = new DecompressorPool;
    return *pool;
}

// An open file read at offsets.
class InputFile {
public:
    explicit InputFile(std::filesystem::path const &path)
    {
#ifdef _WIN32
        m_handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        LARGE_INTEGER size{};
        if (m_handle != INVALID_HANDLE_VALUE && GetFileSizeEx(m_handle, &size)) {
            m_size = uint64_t(size.QuadPart);
            m_open = true;
        }
#else
        m_file = std::fopen(path.c_str(), "rb");
        if (m_file && fseeko(m_file, 0, SEEK_END) == 0) {
            m_size = uint64_t(ftello(m_file));
            m_open = true;
        }
#endif
    }
    ~InputFile()
    {
#ifdef _WIN32
        if (m_handle != INVALID_HANDLE_VALUE) CloseHandle(m_handle);
#else
        if (m_file) std::fclose(m_file);
#endif
    }
    InputFile(InputFile const &) = delete;
    InputFile &operator=(InputFile const &) = delete;
    bool open() const { return m_open; }
    uint64_t size() const { return m_size; }
    bool read(uint64_t offset, void *destination, uint64_t bytes)
    {
        if (!m_open || offset > m_size || bytes > m_size - offset) return false;
#ifdef _WIN32
        LARGE_INTEGER at{};
        at.QuadPart = LONGLONG(offset);
        if (!SetFilePointerEx(m_handle, at, nullptr, FILE_BEGIN)) return false;
        auto *out = static_cast<char *>(destination);
        uint64_t done = 0;
        while (done < bytes) {
            const DWORD chunk = DWORD(std::min<uint64_t>(bytes - done, uint64_t(64) << 20));
            DWORD read = 0;
            if (!ReadFile(m_handle, out + done, chunk, &read, nullptr) || read == 0) return false;
            done += read;
        }
        return true;
#else
        if (fseeko(m_file, off_t(offset), SEEK_SET) != 0) return false;
        return std::fread(destination, 1, size_t(bytes), m_file) == size_t(bytes);
#endif
    }
private:
#ifdef _WIN32
    HANDLE m_handle = INVALID_HANDLE_VALUE;
#else
    FILE *m_file = nullptr;
#endif
    uint64_t m_size = 0;
    bool m_open = false;
};

struct Span {
    void const *data;
    uint64_t bytes;
};

bool WriteDurably(std::filesystem::path const &path, std::vector<Span> const &spans)
{
#ifdef _WIN32
    HANDLE handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    for (Span const &span : spans) {
        auto const *in = static_cast<char const *>(span.data);
        uint64_t done = 0;
        while (ok && done < span.bytes) {
            const DWORD chunk = DWORD(std::min<uint64_t>(span.bytes - done, uint64_t(64) << 20));
            DWORD written = 0;
            ok = WriteFile(handle, in + done, chunk, &written, nullptr) && written != 0;
            done += written;
        }
    }
    ok = ok && FlushFileBuffers(handle);
    CloseHandle(handle);
    return ok;
#else
    FILE *file = std::fopen(path.c_str(), "wb");
    if (!file) return false;
    bool ok = true;
    for (Span const &span : spans)
        ok = ok && std::fwrite(span.data, 1, size_t(span.bytes), file) == size_t(span.bytes);
    ok = ok && std::fflush(file) == 0;
    ok = fsync(fileno(file)) == 0 && ok;
    return std::fclose(file) == 0 && ok;
#endif
}

// The payload layout: magic, version, sizes, components and the level
// table's uncompressed part.
bool ValidLayout(Header const &h, std::string *error)
{
    auto fail = [&](char const *what) {
        if (error) *error = what;
        return false;
    };
    if (std::memcmp(h.magic, kMagic, sizeof(kMagic)) != 0) return fail("not a GPU texture file");
    if (h.version != kVersion || h.headerBytes != sizeof(Header)) return fail("GPU texture file version");
    if (h.width == 0 || h.height == 0 || h.channels < 1 || h.channels > 4) return fail("GPU texture size");
    if (h.component != Component::Unorm8 && h.component != Component::Unorm16 &&
        h.component != Component::Float16 && h.component != Component::Float32 &&
        (h.component != Component::Srgb8 || h.channels < 3))
        return fail("GPU texture component");
    if (h.levelCount < 1 || h.levelCount > kMaxLevels || h.levelCount > FullChainLevels(h.width, h.height))
        return fail("GPU texture levels");
    uint64_t offset = 0;
    uint32_t w = h.width, hh = h.height;
    for (uint32_t l = 0; l < h.levelCount; ++l) {
        Level const &level = h.levels[l];
        const uint64_t bytes = uint64_t(w) * hh * h.channels * ComponentBytes(h.component);
        if (level.width != w || level.height != hh || level.offset != offset || level.bytes != bytes)
            return fail("GPU texture level table");
        offset += bytes;
        w = std::max(1u, w / 2);
        hh = std::max(1u, hh / 2);
    }
    if (h.payloadBytes != offset) return fail("GPU texture payload size");
    return true;
}

uint32_t FramesOf(uint64_t bytes, uint32_t frameBytes)
{
    return uint32_t(std::max<uint64_t>(1, (bytes + frameBytes - 1) / frameBytes));
}

// The frame part of the header: frames per level, consecutive, and the
// levels' file ranges consecutive after the frame table.
bool ValidFrames(Header const &h, std::string *error)
{
    auto fail = [&](char const *what) {
        if (error) *error = what;
        return false;
    };
    if (h.frameBytes < 4096 || h.frameBytes > (64u << 20)) return fail("GPU texture frame size");
    uint32_t frame = 0;
    uint64_t fileOffset = sizeof(Header) + uint64_t(h.frameCount) * sizeof(uint32_t);
    for (uint32_t l = 0; l < h.levelCount; ++l) {
        Level const &level = h.levels[l];
        if (level.firstFrame != frame || level.frameCount != FramesOf(level.bytes, h.frameBytes) ||
            level.fileOffset != fileOffset)
            return fail("GPU texture frame table");
        frame += level.frameCount;
        fileOffset += level.fileBytes;
    }
    if (frame != h.frameCount || fileOffset != h.fileBytes) return fail("GPU texture frame table");
    return true;
}

uint64_t HeaderDigest(Header const &h, uint32_t const *table)
{
    Header copy = h;
    copy.digest = 0;
    uint64_t d = Mix(Round(Digest(&copy, sizeof(copy)) ^ P3, Digest(table, size_t(h.frameCount) * sizeof(uint32_t))));
    return d;
}

// The frame table checked against the levels' file ranges.
bool ValidTable(Header const &h, uint32_t const *table, std::string *error)
{
    for (uint32_t l = 0; l < h.levelCount; ++l) {
        Level const &level = h.levels[l];
        uint64_t sum = 0;
        for (uint32_t f = 0; f < level.frameCount; ++f) {
            const uint32_t size = table[level.firstFrame + f];
            if (size == 0) {
                if (error) *error = "GPU texture frame table";
                return false;
            }
            sum += size;
        }
        if (sum != level.fileBytes) {
            if (error) *error = "GPU texture frame table";
            return false;
        }
    }
    return true;
}

// Reads and checks the header and frame table of an open file. `expected`,
// if given, must equal the file's header.
bool ReadTable(InputFile &file, Header *header, std::vector<uint32_t> *table, Header const *expected,
               std::string *error)
{
    Header h{};
    if (!file.open() || !file.read(0, &h, sizeof(h))) {
        if (error) *error = "cannot read the GPU texture file";
        return false;
    }
    if (expected && std::memcmp(&h, expected, sizeof(h)) != 0) {
        if (error) *error = "GPU texture file changed";
        return false;
    }
    if (!ValidLayout(h, error) || !ValidFrames(h, error)) return false;
    if (file.size() != h.fileBytes) {
        if (error) *error = "GPU texture file size";
        return false;
    }
    table->resize(h.frameCount);
    if (!file.read(sizeof(Header), table->data(), uint64_t(h.frameCount) * sizeof(uint32_t))) {
        if (error) *error = "cannot read the GPU texture frame table";
        return false;
    }
    if (HeaderDigest(h, table->data()) != h.digest) {
        if (error) *error = "GPU texture header digest";
        return false;
    }
    if (!ValidTable(h, table->data(), error)) return false;
    *header = h;
    return true;
}

// Decodes levels [first, first + count) of an open file whose header and
// table ReadTable returned.
bool DecodeLevels(InputFile &file, Header const &h, std::vector<uint32_t> const &table, uint32_t first,
                  uint32_t count, void *destination, std::string *error)
{
    Level const &begin = h.levels[first];
    Level const &end = h.levels[first + count - 1];
    const uint64_t compressedBytes = end.fileOffset + end.fileBytes - begin.fileOffset;
    std::unique_ptr<uint8_t[]> compressed(new (std::nothrow) uint8_t[size_t(compressedBytes)]);
    if (!compressed || !file.read(begin.fileOffset, compressed.get(), compressedBytes)) {
        if (error) *error = "cannot read the GPU texture frames";
        return false;
    }
    struct Frame {
        uint64_t source, compressedBytes, target, bytes;
    };
    std::vector<Frame> frames;
    frames.reserve(end.firstFrame + end.frameCount - begin.firstFrame);
    for (uint32_t l = first; l < first + count; ++l) {
        Level const &level = h.levels[l];
        uint64_t source = level.fileOffset - begin.fileOffset;
        for (uint32_t f = 0; f < level.frameCount; ++f) {
            const uint64_t at = uint64_t(f) * h.frameBytes;
            const uint32_t size = table[level.firstFrame + f];
            frames.push_back({source, size, level.offset - begin.offset + at,
                              std::min<uint64_t>(h.frameBytes, level.bytes - at)});
            source += size;
        }
    }
    auto *out = static_cast<uint8_t *>(destination);
    std::atomic<bool> ok{true};
    tbb::parallel_for(tbb::blocked_range<size_t>(0, frames.size(), 2), [&](tbb::blocked_range<size_t> const &range) {
        ZSTD_DCtx *context = Decompressors().acquire();
        if (!context) {
            ok = false;
            return;
        }
        for (size_t i = range.begin(); i != range.end() && ok; ++i) {
            Frame const &frame = frames[i];
            uint8_t const *in = compressed.get() + frame.source;
            // A damaged frame header could drop the checksum or the size:
            // the magic number, then the frame header descriptor, whose bit
            // 2 is the content checksum flag (RFC 8878).
            uint32_t magic = 0;
            if (frame.compressedBytes >= 5) std::memcpy(&magic, in, 4);
            if (magic != ZSTD_MAGICNUMBER || !(in[4] & 0x04u) ||
                ZSTD_getFrameContentSize(in, size_t(frame.compressedBytes)) != frame.bytes) {
                ok = false;
                break;
            }
            const size_t decoded = ZSTD_decompressDCtx(context, out + frame.target, size_t(frame.bytes), in,
                                                       size_t(frame.compressedBytes));
            if (ZSTD_isError(decoded) || decoded != frame.bytes) ok = false;
        }
        Decompressors().release(context);
    });
    if (!ok && error) *error = "GPU texture frame damaged";
    return ok;
}
} // namespace

uint64_t Digest(void const *data, size_t bytes)
{
    auto const *in = static_cast<uint8_t const *>(data);
    const size_t blocks = (bytes + kDigestBlock - 1) / kDigestBlock;
    std::vector<uint64_t> digests(blocks);
    tbb::parallel_for(size_t(0), blocks, [&](size_t b) {
        const size_t begin = b * kDigestBlock;
        digests[b] = BlockDigest(in + begin, std::min(kDigestBlock, bytes - begin), b);
    });
    uint64_t h = Mix(bytes ^ P3);
    for (uint64_t d : digests) h = Mix(Round(h, d));
    return h;
}

uint32_t FullChainLevels(uint32_t width, uint32_t height)
{
    uint32_t levels = 1;
    for (uint32_t size = std::max(width, height); size > 1; size /= 2) ++levels;
    return levels;
}

Header MakeHeader(uint32_t width, uint32_t height, uint32_t channels, Component component, uint32_t flags,
                  float peak, uint32_t levelCount)
{
    Header h{};
    std::memcpy(h.magic, kMagic, sizeof(kMagic));
    h.version = kVersion;
    h.headerBytes = sizeof(Header);
    h.width = width;
    h.height = height;
    h.channels = channels;
    h.component = component;
    const uint32_t full = std::min(kMaxLevels, FullChainLevels(width, height));
    h.levelCount = levelCount == 0 ? full : std::min(levelCount, full);
    h.flags = flags;
    h.peak = peak;
    h.frameBytes = kFrameBytes;
    uint64_t offset = 0;
    uint32_t w = width, hh = height;
    for (uint32_t l = 0; l < h.levelCount; ++l) {
        h.levels[l] = {offset, uint64_t(w) * hh * channels * ComponentBytes(component), w, hh, 0, 0, 0, 0};
        offset += h.levels[l].bytes;
        w = std::max(1u, w / 2);
        hh = std::max(1u, hh / 2);
    }
    h.payloadBytes = offset;
    return h;
}
bool Write(std::filesystem::path const &path, Header header, void const *payload, std::string *error,
           uint64_t *fileBytes)
{
    if (!ValidLayout(header, error)) return false;
    header.frameBytes = kFrameBytes;
    // The frames of each level, compressed in parallel into slots of their
    // worst-case size, then packed in order.
    struct Frame {
        uint64_t source, bytes, slot, compressedBytes;
    };
    std::vector<Frame> frames;
    uint64_t slots = 0;
    for (uint32_t l = 0; l < header.levelCount; ++l) {
        Level &level = header.levels[l];
        level.firstFrame = uint32_t(frames.size());
        level.frameCount = FramesOf(level.bytes, header.frameBytes);
        for (uint32_t f = 0; f < level.frameCount; ++f) {
            const uint64_t at = uint64_t(f) * header.frameBytes;
            const uint64_t bytes = std::min<uint64_t>(header.frameBytes, level.bytes - at);
            frames.push_back({level.offset + at, bytes, slots, 0});
            slots += ZSTD_compressBound(size_t(bytes));
        }
    }
    header.frameCount = uint32_t(frames.size());
    std::unique_ptr<uint8_t[]> packed(new (std::nothrow) uint8_t[size_t(slots)]);
    if (!packed) {
        if (error) *error = "out of memory compressing a GPU texture";
        return false;
    }
    auto const *in = static_cast<uint8_t const *>(payload);
    std::atomic<bool> ok{true};
    tbb::parallel_for(tbb::blocked_range<size_t>(0, frames.size(), 1), [&](tbb::blocked_range<size_t> const &range) {
        ZSTD_CCtx *context = Compressors().acquire();
        if (!context) {
            ok = false;
            return;
        }
        for (size_t i = range.begin(); i != range.end() && ok; ++i) {
            Frame &frame = frames[i];
            const size_t written = ZSTD_compress2(context, packed.get() + frame.slot,
                                                  ZSTD_compressBound(size_t(frame.bytes)), in + frame.source,
                                                  size_t(frame.bytes));
            if (ZSTD_isError(written)) ok = false;
            else frame.compressedBytes = written;
        }
        Compressors().release(context);
    });
    if (!ok) {
        if (error) *error = "cannot compress a GPU texture";
        return false;
    }
    std::vector<uint32_t> table(frames.size());
    uint64_t at = 0;
    for (size_t i = 0; i < frames.size(); ++i) {
        // Slots only move toward the front, in order.
        std::memmove(packed.get() + at, packed.get() + frames[i].slot, size_t(frames[i].compressedBytes));
        table[i] = uint32_t(frames[i].compressedBytes);
        at += frames[i].compressedBytes;
    }
    uint64_t fileOffset = sizeof(Header) + uint64_t(table.size()) * sizeof(uint32_t);
    for (uint32_t l = 0; l < header.levelCount; ++l) {
        Level &level = header.levels[l];
        level.fileOffset = fileOffset;
        level.fileBytes = 0;
        for (uint32_t f = 0; f < level.frameCount; ++f) level.fileBytes += table[level.firstFrame + f];
        fileOffset += level.fileBytes;
    }
    header.fileBytes = fileOffset;
    header.digest = HeaderDigest(header, table.data());
    // An optional file: skipped when the free-space floor or the session cap
    // says so; it is made again on its next GPU use.
    auto ticket = prism::cache::BeginListedWrite(path, header.fileBytes, prism::cache::WriteClass::Optional);
    if (!ticket.write()) {
        if (fileBytes) *fileBytes = 0;
        return true;
    }
    static std::atomic<uint64_t> serial{0};
#ifdef _WIN32
    const auto process = uint64_t(_getpid());
#else
    const auto process = uint64_t(getpid());
#endif
    const auto temporary = Utf8Path(Utf8(path) + "." + std::to_string(process) + "." +
                                    std::to_string(++serial) + ".tmp");
    std::error_code ignored;
    if (!WriteDurably(temporary, {{&header, sizeof(header)},
                                  {table.data(), uint64_t(table.size()) * sizeof(uint32_t)},
                                  {packed.get(), at}})) {
        std::filesystem::remove(temporary, ignored);
        if (error) *error = "cannot write " + Utf8(temporary);
        return false;
    }
    std::error_code renameError;
    std::filesystem::rename(temporary, path, renameError);
    if (renameError) {
        std::filesystem::remove(temporary, ignored);
        // Another process published the same content first.
        if (std::filesystem::exists(path, ignored)) {
            if (fileBytes) *fileBytes = 0;
            return true;
        }
        if (error) *error = "cannot publish " + Utf8(path) + ": " + renameError.message();
        return false;
    }
    ticket.Written(header.fileBytes);
    if (fileBytes) *fileBytes = header.fileBytes;
    return true;
}

bool Read(std::filesystem::path const &path, Header *header, std::vector<uint8_t> *payload, std::string *error)
{
    InputFile file(path);
    if (!file.open()) {
        if (error) *error = "cannot read " + Utf8(path);
        return false;
    }
    Header h{};
    std::vector<uint32_t> table;
    if (!ReadTable(file, &h, &table, nullptr, error)) return false;
    if (payload) {
        payload->resize(size_t(h.payloadBytes));
        if (!DecodeLevels(file, h, table, 0, h.levelCount, payload->data(), error)) return false;
    }
    if (header) *header = h;
    return true;
}

bool ReadPayload(std::filesystem::path const &path, Header const &header, void *destination, std::string *error)
{
    return ReadLevels(path, header, 0, header.levelCount, destination, error);
}

uint64_t LevelRangeBytes(Header const &header, uint32_t first, uint32_t count)
{
    if (count == 0 || first + count > header.levelCount) return 0;
    Level const &last = header.levels[first + count - 1];
    return last.offset + last.bytes - header.levels[first].offset;
}

bool ReadLevels(std::filesystem::path const &path, Header const &header, uint32_t first, uint32_t count,
                void *destination, std::string *error)
{
    if (count == 0 || first + count > header.levelCount) {
        if (error) *error = "GPU texture level range";
        return false;
    }
    InputFile file(path);
    Header h{};
    std::vector<uint32_t> table;
    if (!ReadTable(file, &h, &table, &header, error)) {
        if (error) *error += ": " + Utf8(path);
        return false;
    }
    return DecodeLevels(file, h, table, first, count, destination, error);
}
} // namespace prism::gpu_texture
