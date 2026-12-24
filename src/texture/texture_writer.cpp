#include "texture_writer.h"
#include "mip_filter.h"
#include "core/utf8_path.h"

#include <OpenImageIO/filesystem.h>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <new>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace prism::texture_writer {
namespace {

// A write-only file whose writes never fail as far as OpenEXR can tell: the
// first failure is recorded and every later write is dropped. See the header
// comment for why a failure must not reach OpenEXR's tile writer.
class SafeOutputFile final : public OIIO::Filesystem::IOProxy {
public:
    explicit SafeOutputFile(std::filesystem::path const &path)
        : IOProxy(Utf8(path), Write)
    {
        // Tests inject a write failure after this many bytes.
        if (const char *limit = std::getenv("PRISM_TEST_TEXTURE_WRITE_FAIL_AFTER"); limit && *limit)
            m_failAfter = std::strtoll(limit, nullptr, 10);
#ifdef _WIN32
        m_file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
        if (m_file == INVALID_HANDLE_VALUE) fail("cannot create");
#else
        m_file = std::fopen(path.c_str(), "wb");
        if (!m_file) fail("cannot create");
#endif
    }
    ~SafeOutputFile() override { close(); }
    const char *proxytype() const override { return "prism-safe-file"; }
    void close() override
    {
#ifdef _WIN32
        if (m_file != INVALID_HANDLE_VALUE) CloseHandle(m_file);
        m_file = INVALID_HANDLE_VALUE;
#else
        if (m_file) std::fclose(m_file);
        m_file = nullptr;
#endif
    }
    bool opened() const override { return !m_failed; }
#if OIIO_VERSION >= OIIO_MAKE_VERSION(3, 0, 0)
    int64_t tell() const override { return m_pos; }
#else
    int64_t tell() override { return m_pos; }
#endif
    bool seek(int64_t offset) override
    {
        m_pos = offset;
        return true;
    }
    size_t write(const void *buf, size_t size) override
    {
        const size_t written = pwrite(buf, size, m_pos);
        m_pos += static_cast<int64_t>(size);
        return written;
    }
    size_t pwrite(const void *buf, size_t size, int64_t offset) override
    {
        if (m_failed || size == 0) return size;
        if (m_failAfter >= 0 && offset + static_cast<int64_t>(size) > m_failAfter) {
            fail("injected failure writing");
            return size;
        }
#ifdef _WIN32
        const char *bytes = static_cast<const char *>(buf);
        size_t done = 0;
        while (done < size) {
            OVERLAPPED at{};
            const uint64_t position = static_cast<uint64_t>(offset) + done;
            at.Offset = static_cast<DWORD>(position);
            at.OffsetHigh = static_cast<DWORD>(position >> 32);
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size - done, 1u << 30));
            DWORD written = 0;
            if (!WriteFile(m_file, bytes + done, chunk, &written, &at) || written == 0) {
                fail("cannot write");
                return size;
            }
            done += written;
        }
#else
        if (fseeko(m_file, offset, SEEK_SET) != 0 || std::fwrite(buf, 1, size, m_file) != size) {
            fail("cannot write");
            return size;
        }
#endif
        m_size = std::max(m_size, offset + static_cast<int64_t>(size));
        return size;
    }
    size_t size() const override { return static_cast<size_t>(m_size); }
#if OIIO_VERSION >= OIIO_MAKE_VERSION(3, 0, 0)
    void flush() override {}
#else
    void flush() const override {}
#endif
    // Makes the written bytes durable; false if any write failed.
    bool finish()
    {
        if (m_failed) return false;
#ifdef _WIN32
        if (!FlushFileBuffers(m_file)) fail("cannot flush");
#else
        if (std::fflush(m_file) != 0 || fsync(fileno(m_file)) != 0) fail("cannot flush");
#endif
        close();
        return !m_failed;
    }
    bool failed() const { return m_failed; }
    std::string const &failure() const { return m_failure; }

private:
    void fail(char const *what)
    {
        if (m_failed) return;
        m_failed = true;
        m_failure = std::string(what) + " " + filename();
#ifdef _WIN32
        m_failure += " (Windows error " + std::to_string(GetLastError()) + ")";
#endif
    }
#ifdef _WIN32
    HANDLE m_file = INVALID_HANDLE_VALUE;
#else
    FILE *m_file = nullptr;
#endif
    int64_t m_pos = 0, m_size = 0, m_failAfter = -1;
    bool m_failed = false;
    std::string m_failure;
};

// Whether the destination failed a write; sets `*why` when it did.
using FailureCheck = std::function<bool(std::string *why)>;

bool WriteLevelTiles(OIIO::ImageOutput &out, OIIO::ImageSpec const &spec, Level const &level,
                     FailureCheck const &failed, std::string *error)
{
    const int channels = spec.nchannels;
    const OIIO::stride_t xstride = static_cast<OIIO::stride_t>(channels * sizeof(float));
    const OIIO::stride_t ystride = xstride * level.width;
    for (int y = 0; y < level.height; y += spec.tile_height) {
        const int yend = std::min(y + spec.tile_height, level.height);
        const float *row = level.pixels.data() + static_cast<size_t>(y) * level.width * channels;
        std::string why;
        if (!out.write_tiles(0, level.width, y, yend, 0, 1, OIIO::TypeDesc::FLOAT, row, xstride, ystride) ||
            failed(&why)) {
            if (error) *error = !why.empty() ? why : out.geterror();
            return false;
        }
    }
    return true;
}

} // namespace

std::string PreparedCompression(std::string const &configured)
{
    return configured.empty() ? std::string("zip:1") : configured;
}

namespace {

// Weights the levels below levels[first] by their alpha, which is averaged
// already. Without any alpha in the image they stay plain averages.
void WeightByAlpha(std::vector<Level> &levels, size_t first, int channels, int alpha)
{
    if (!(levels.back().pixels[alpha] > 0.0f)) return;
    for (size_t l = first + 1; l < levels.size(); ++l) {
        Level const &src = levels[l - 1];
        Level &dst = levels[l];
        const auto columns = mip_filter::Spans(uint32_t(src.width), uint32_t(dst.width));
        const auto lines = mip_filter::Spans(uint32_t(src.height), uint32_t(dst.height));
        tbb::parallel_for(tbb::blocked_range<int>(0, dst.height, 16), [&](tbb::blocked_range<int> const &rows) {
            std::vector<float> sum(channels);
            for (int y = rows.begin(); y < rows.end(); ++y)
                for (int x = 0; x < dst.width; ++x) {
                    std::fill(sum.begin(), sum.end(), 0.0f);
                    float total = 0.0f;
                    for (uint32_t r = 0; r < lines[y].count; ++r)
                        for (uint32_t c = 0; c < columns[x].count; ++c) {
                            const float *texel = src.pixels.data() +
                                (size_t(lines[y].first + r) * src.width + columns[x].first + c) * channels;
                            if (!(texel[alpha] > 0.0f)) continue;
                            const float weight = lines[y].weight(r) * columns[x].weight(c) * texel[alpha];
                            total += weight;
                            for (int i = 0; i < channels; ++i) sum[i] += weight * texel[i];
                        }
                    if (!(total > 0.0f)) continue;
                    float *out = dst.pixels.data() + (size_t(y) * dst.width + x) * channels;
                    for (int i = 0; i < channels; ++i)
                        if (i != alpha) out[i] = sum[i] / total;
                }
        });
    }
    for (size_t l = levels.size() - 1; l-- > first + 1;) {
        Level const &next = levels[l + 1];
        Level &level = levels[l];
        tbb::parallel_for(tbb::blocked_range<int>(0, level.height, 16), [&](tbb::blocked_range<int> const &rows) {
            for (int y = rows.begin(); y < rows.end(); ++y)
                for (int x = 0; x < level.width; ++x) {
                    float *out = level.pixels.data() + (size_t(y) * level.width + x) * channels;
                    if (out[alpha] > 0.0f) continue;
                    const float *over = next.pixels.data() +
                        (size_t(std::min(y / 2, next.height - 1)) * next.width + std::min(x / 2, next.width - 1)) *
                            channels;
                    for (int i = 0; i < channels; ++i)
                        if (i != alpha) out[i] = over[i];
                }
        });
    }
}

} // namespace

void BuildMipChain(std::vector<Level> &levels, int channels, bool alphaWeighted)
{
    const size_t first = levels.size() - 1;
    while (levels.back().width > 1 || levels.back().height > 1) {
        Level const &src = levels.back();
        Level dst;
        dst.width = src.width > 1 ? src.width / 2 : src.width;
        dst.height = src.height > 1 ? src.height / 2 : src.height;
        dst.pixels.resize(static_cast<size_t>(dst.width) * dst.height * channels);
        // resize_block's fast path: both source dimensions even (so the
        // destination is exactly half of each). It averages horizontal pairs
        // first, then the two rows. Its other path, one bilinear sample per
        // texel, drops texels of odd sizes; those are averaged by area.
        const bool halve = 2 * dst.width == src.width && 2 * dst.height == src.height;
        const auto columns = mip_filter::Spans(uint32_t(src.width), uint32_t(dst.width));
        const auto lines = mip_filter::Spans(uint32_t(src.height), uint32_t(dst.height));
        tbb::parallel_for(tbb::blocked_range<int>(0, dst.height, 16), [&](tbb::blocked_range<int> const &rows) {
            for (int y = rows.begin(); y < rows.end(); ++y) {
                float *d = dst.pixels.data() + static_cast<size_t>(y) * dst.width * channels;
                if (halve) {
                    const float *s0 = src.pixels.data() + static_cast<size_t>(2 * y) * src.width * channels;
                    const float *s1 = s0 + static_cast<size_t>(src.width) * channels;
                    for (int x = 0; x < dst.width; ++x)
                        for (int c = 0; c < channels; ++c) {
                            const size_t a = (static_cast<size_t>(2 * x)) * channels + c;
                            const float top = 0.5f * (s0[a] + s0[a + channels]);
                            const float bottom = 0.5f * (s1[a] + s1[a + channels]);
                            d[static_cast<size_t>(x) * channels + c] = 0.5f * (top + bottom);
                        }
                } else {
                    for (int x = 0; x < dst.width; ++x)
                        for (int c = 0; c < channels; ++c)
                            d[static_cast<size_t>(x) * channels + c] =
                                mip_filter::Average(lines[y], columns[x], [&](uint32_t row, uint32_t column) {
                                    return src.pixels[(static_cast<size_t>(row) * src.width + column) * channels + c];
                                });
                }
            }
        });
        levels.push_back(std::move(dst));
    }
    if (const int alpha = mip_filter::AlphaChannel(channels); alphaWeighted && alpha >= 0)
        WeightByAlpha(levels, first, channels, alpha);
}

namespace {

// The mip levels written through `proxy`; `finish` runs after the writer is
// destroyed (it writes the tile offset table last).
bool WriteChain(std::string const &name, OIIO::Filesystem::IOProxy &proxy, FailureCheck const &failed,
                std::function<bool(std::string *)> const &finish, OIIO::ImageSpec const &spec,
                std::vector<Level> const &levels, std::string *error)
{
    try {
        auto out = OIIO::ImageOutput::create("openexr");
        if (!out) {
            if (error) *error = "no OpenEXR writer: " + OIIO::geterror();
            return false;
        }
        std::string why;
        if (failed(&why)) {
            if (error) *error = why;
            return false;
        }
        out->set_ioproxy(&proxy);
        OIIO::ImageSpec levelSpec = spec;
        levelSpec.set_format(OIIO::TypeDesc::FLOAT);
        bool ok = true;
        for (size_t l = 0; l < levels.size() && ok; ++l) {
            Level const &level = levels[l];
            if (l > 0) {
                // make_texture's lower levels carry the top level's spec
                // without its metadata, at the level's size.
                OIIO::ImageSpec lower(level.width, level.height, spec.nchannels, OIIO::TypeDesc::FLOAT);
                lower.channelnames = spec.channelnames;
                lower.alpha_channel = spec.alpha_channel;
                lower.tile_width = spec.tile_width;
                lower.tile_height = spec.tile_height;
                lower.tile_depth = 1;
                levelSpec = lower;
            }
            ok = out->open(name, levelSpec, l == 0 ? OIIO::ImageOutput::Create
                                                   : OIIO::ImageOutput::AppendMIPLevel);
            if (!ok) {
                why.clear();
                failed(&why);
                if (error) *error = !why.empty() ? why : out->geterror();
                break;
            }
            ok = WriteLevelTiles(*out, levelSpec, level, failed, error);
        }
        if (ok && !out->close()) {
            if (error) *error = out->geterror();
            ok = false;
        }
        // Destroying the writer writes the tile offset table.
        out.reset();
        if (ok && !finish(error)) ok = false;
        return ok;
    } catch (std::bad_alloc const &) {
        if (error) *error = "out of memory writing " + name;
        return false;
    } catch (std::exception const &failure) {
        if (error) *error = failure.what();
        return false;
    }
}

} // namespace

bool WriteMipmappedExr(std::filesystem::path const &path, OIIO::ImageSpec const &spec,
                       std::vector<Level> const &levels, std::string *error)
{
    try {
        SafeOutputFile file(path);
        auto failed = [&file](std::string *why) {
            if (!file.failed()) return false;
            if (why) *why = file.failure();
            return true;
        };
        auto finish = [&file](std::string *why) {
            if (file.finish()) return true;
            if (why) *why = file.failure();
            return false;
        };
        return WriteChain(Utf8(path), file, failed, finish, spec, levels, error);
    } catch (std::exception const &failure) {
        if (error) *error = failure.what();
        return false;
    }
}

bool WriteMipmappedExrToMemory(OIIO::ImageSpec const &spec, std::vector<Level> const &levels,
                               std::vector<unsigned char> *bytes, std::string *error)
{
    bytes->clear();
    OIIO::Filesystem::IOVecOutput file(*bytes);
    auto never = [](std::string *) { return false; };
    return WriteChain("memory.exr", file, never, [](std::string *) { return true; }, spec, levels, error);
}

bool WriteImageSafely(std::filesystem::path const &path, OIIO::ImageSpec const &spec, void const *pixels,
                      OIIO::TypeDesc format, std::string *error)
{
    try {
        auto out = OIIO::ImageOutput::create(Utf8(path));
        if (!out) {
            if (error) *error = "no image writer for " + Utf8(path) + ": " + OIIO::geterror();
            return false;
        }
        SafeOutputFile file(path);
        if (file.failed()) {
            if (error) *error = file.failure();
            return false;
        }
        if (!out->set_ioproxy(&file)) {
            if (error) *error = "image writer for " + Utf8(path) + " cannot write through a stream";
            return false;
        }
        bool ok = out->open(Utf8(path), spec);
        const OIIO::stride_t xstride = static_cast<OIIO::stride_t>(spec.nchannels * format.size());
        const OIIO::stride_t ystride = xstride * spec.width;
        if (ok) {
            // One chunk at a time, so nothing is written after a failure.
            const int step = spec.tile_height ? spec.tile_height : 16;
            for (int y = 0; y < spec.height && ok; y += step) {
                const int yend = std::min(y + step, spec.height);
                const auto *row = static_cast<const char *>(pixels) + static_cast<size_t>(y) * ystride;
                ok = spec.tile_width
                    ? out->write_tiles(spec.x, spec.x + spec.width, spec.y + y, spec.y + yend, 0, 1, format, row,
                                       xstride, ystride)
                    : out->write_scanlines(spec.y + y, spec.y + yend, 0, format, row, xstride);
                ok = ok && !file.failed();
            }
        }
        if (!ok && error) *error = file.failed() ? file.failure() : out->geterror();
        if (ok && !out->close()) {
            if (error) *error = out->geterror();
            ok = false;
        }
        out.reset();
        if (ok && !file.finish()) {
            if (error) *error = file.failure();
            ok = false;
        }
        return ok;
    } catch (std::exception const &failure) {
        if (error) *error = failure.what();
        return false;
    }
}

} // namespace prism::texture_writer
