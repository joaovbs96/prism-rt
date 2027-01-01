#pragma once

// GPU-ready texture cache files (<content key>.gpu next to the prepared
// .tx.exr). TextureService writes one on a texture's first GPU use, at the
// source's precision: 8- and 16-bit integer sources stay 8- and 16-bit
// (UNORM), 8-bit colours that are decoded from sRGB keep their codes (sRGB
// formats, which the hardware decodes before it filters), half stays half and
// float stays float, with only the texture's own channels. A GPU device reads
// it straight into an upload buffer, without decoding the float .tx.exr.
//
// Payload: each mip level's texels, rows top to bottom, channels interleaved,
// without padding, finest level first. The service stores the whole mip chain
// (BuildMipChain: the levels of the CPU's prepared .tx.exr, rounded to the
// stored precision), so a device can read any range of levels without the
// others (texture streaming).
//
// File (version 7, little endian): a 1 KiB header, a frame table, then the
// payload compressed with zstd (level 3) in independent frames of
// frameBytes (256 KiB) of payload each. A level is a run of whole frames (its
// last one shorter), so level ranges stay seekable and frames decode in
// parallel. The table holds each frame's compressed size; the header's digest
// covers the header and the table, and each frame carries zstd's content
// checksum, so a file cut short, zeroed or damaged by a crash is rejected and
// written again. Files of an older version (uncompressed version 2, the
// one-level version 1, levels filtered or rounded as before version 6, or
// version 6, without Srgb8) fail validation and are written again too.

#include "core/internal_export.h"
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace prism::gpu_texture {

// Srgb8: three or four channels, the first three sRGB codes, the fourth (alpha)
// linear, as the RGBA8 sRGB formats of the devices.
enum class Component : uint32_t { Unorm8 = 1, Unorm16 = 2, Float16 = 3, Float32 = 4, Srgb8 = 5 };

inline uint32_t ComponentBytes(Component c)
{
    switch (c) {
    case Component::Unorm8: case Component::Srgb8: return 1;
    case Component::Unorm16: case Component::Float16: return 2;
    default: return 4;
    }
}

constexpr uint32_t kMaxLevels = 16; // up to 32768 texels per side
constexpr uint32_t kFrameBytes = 256u << 10; // payload bytes per zstd frame
constexpr int kCompressionLevel = 3;

struct Level {
    uint64_t offset = 0, bytes = 0;         // within the (uncompressed) payload
    uint32_t width = 0, height = 0;
    uint64_t fileOffset = 0, fileBytes = 0; // its frames within the file
    uint32_t firstFrame = 0, frameCount = 0;
};

// Statistics of a Float32 payload, which a device needs to pick a storage
// format exactly as it did from the float .tx.exr: all values k/255 in
// [0, 1] (an 8-bit image after a lossless transform), and the largest finite
// magnitude. They describe level 0.
// kAlphaWeighted: the levels average the other channels weighted by the alpha
// (TexturePrepareOptions::alphaWeightedLevels).
enum Flags : uint32_t { kQuantized8 = 1u, kAlphaWeighted = 2u };

struct Header {
    char magic[8];
    uint32_t version;
    uint32_t headerBytes;
    uint32_t width, height;
    uint32_t channels;
    Component component;
    uint32_t levelCount;
    uint32_t flags;
    float peak;
    uint32_t frameBytes;
    uint64_t payloadBytes;    // uncompressed
    uint32_t frameCount;
    uint32_t reserved0;
    uint64_t fileBytes;       // the whole file
    uint64_t digest;          // of this header (digest zero) and the frame table
    Level levels[kMaxLevels];
    uint8_t reserved[176];
};
static_assert(sizeof(Level) == 48, "level entry layout");
static_assert(sizeof(Header) == 1024, "header layout");

struct Image {
    Header header{};
    std::vector<uint8_t> payload;
};

// The number of levels of a full mip chain (down to 1 x 1, halving with
// floor as Vulkan and Metal do).
uint32_t FullChainLevels(uint32_t width, uint32_t height);

// A 64-bit digest (block-parallel; not cryptographic).
uint64_t Digest(void const *data, size_t bytes);

// Fills a header for `levelCount` levels of a `width` x `height` x
// `channels` image (1: level 0 only; 0: the full chain): the payload layout.
// Write adds the frames.
PRISM_INTERNAL_API Header MakeHeader(uint32_t width, uint32_t height, uint32_t channels, Component component, uint32_t flags,
                  float peak, uint32_t levelCount = 1);

// The payload of the full mip chain of `level0` (width x height x channels
// texels of `component`), as MakeHeader(..., 0) lays it out. Each level is
// filtered from the unrounded previous one with the arithmetic of the CPU's
// prepared levels (texture_writer::BuildMipChain: the average of the area a
// texel covers, mip_filter.h; with `alphaWeighted` as there) and rounded to the
// component.
PRISM_INTERNAL_API std::vector<uint8_t> BuildMipChain(void const *level0, uint32_t width, uint32_t height, uint32_t channels,
                                   Component component, bool alphaWeighted = false);

// Compresses `payload` (header.payloadBytes, as MakeHeader laid it out) into
// frames, writes the file to a temporary sibling of `path`, flushes it to
// disk and renames it into place. False on any failure (nothing is left).
// `fileBytes`, if given, receives the size of the file written.
PRISM_INTERNAL_API bool Write(std::filesystem::path const &path, Header header, void const *payload, std::string *error,
                              uint64_t *fileBytes = nullptr);

// Reads and validates `path`: header, frame table, digest and file size;
// with `payload`, also decodes (and so checks) every frame. With `payload`
// null only the header and the table are read.
PRISM_INTERNAL_API bool Read(std::filesystem::path const &path, Header *header, std::vector<uint8_t> *payload, std::string *error);

// Decodes the payload of a file whose `header` Read returned into
// `destination` (header.payloadBytes long).
bool ReadPayload(std::filesystem::path const &path, Header const &header, void *destination, std::string *error);

// Decodes levels [first, first + count) of a file whose `header` Read
// returned into `destination` (their bytes, contiguous as in the payload).
// Only those levels' frames are read; they decode in parallel, straight into
// `destination`. False if the file changed or a frame is damaged.
PRISM_INTERNAL_API bool ReadLevels(std::filesystem::path const &path, Header const &header, uint32_t first, uint32_t count,
                void *destination, std::string *error);

// The (uncompressed) bytes of levels [first, first + count).
PRISM_INTERNAL_API uint64_t LevelRangeBytes(Header const &header, uint32_t first, uint32_t count);

// Statistics of float texels for a Float32 header.
PRISM_INTERNAL_API void FloatStatistics(float const *values, size_t count, uint32_t *flags, float *peak);

// Ordered (4 x 4 Bayer) dither of the rounding threshold of mip levels:
// a uniform fraction (127.5 from 0/255 stripes) keeps its mean within 1/32 of
// a step. Integers stay exact; one threshold for all channels keeps greys grey.
inline float DitherThreshold(uint32_t x, uint32_t y)
{
    static constexpr uint8_t bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    return (float(bayer[y & 3][x & 3]) + 0.5f) * (1.0f / 16.0f);
}

// Rounds to the nearest step, ties to the even one. No dither threshold is 1/2.
inline constexpr float kRoundToNearest = 0.5f;

// The threshold of a texel of a `width` x `height` level. Levels with fewer
// than 4 texels in a direction round to the nearest step: they hold only a part
// of the pattern, whose mean can be far from 1/2 (1/32 in a single texel, which
// would round almost every value up).
inline float DitherThreshold(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    return width < 4 || height < 4 ? kRoundToNearest : DitherThreshold(x, y);
}

// `v` in steps of the integer format, rounded up past `threshold`.
inline float RoundDithered(float v, float threshold)
{
    const float r = std::floor(v), fraction = v - r;
    const bool oddTie = threshold == kRoundToNearest && fraction == threshold && std::fmod(r, 2.0f) != 0.0f;
    return fraction > threshold || oddTie ? r + 1.0f : r;
}

// The exact sRGB transfer function (IEC 61966-2-1) of 8-bit codes, the one
// conversion the prepared texels, their GPU copies and the devices share.
// Srgb8ToLinear: the decoded value of a code, correctly rounded, so that it
// does not depend on the platform's powf. LinearToSrgb8: the code nearest to a
// linear value, measured between codes (its inverse for all 256); below 0, 0,
// above 1, 255, NaN 0. The third rounds as RoundDithered does, in linear light:
// up past `threshold` of the way from one code's value to the next one's (ties
// at kRoundToNearest to the even code), so that the mean of dithered texels is
// that of the values.
PRISM_INTERNAL_API float Srgb8ToLinear(uint8_t code);
PRISM_INTERNAL_API uint8_t LinearToSrgb8(float linear);
PRISM_INTERNAL_API uint8_t LinearToSrgb8Dithered(float linear, float threshold);

// The float texels of `count` Srgb8 texels of `channels` channels; EncodeExact
// (gpu_prepared.h) is the inverse.
PRISM_INTERNAL_API void DecodeSrgb8(uint8_t const *in, size_t count, uint32_t channels, float *out);

// IEEE binary16 conversions (round to nearest even), as the devices use them.
PRISM_INTERNAL_API uint16_t FloatToHalf(float value);
PRISM_INTERNAL_API float HalfToFloat(uint16_t half);

} // namespace prism::gpu_texture
