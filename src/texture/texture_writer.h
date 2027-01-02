#pragma once

// Writing prepared textures: the mip chain of OIIO's make_texture, and
// a tiled, mipmapped OpenEXR writer that stops at the first failed write.
//
// OpenEXR's TiledOutputFile::writeTiles waits for a tile buffer's semaphore,
// writes the compressed tile and posts the semaphore again. If that write
// throws (a full disk, an I/O error, an allocation failure under a memory
// cap), the semaphore is never posted. OIIO catches the exception, returns
// false from write_tiles and its write_image goes on to the next row of
// tiles, whose first task then waits on the leaked buffer forever: the
// "every IlmThread worker idle" hang inside make_texture. Here the output
// stream never reports a failed write to OpenEXR (it records it instead),
// so no tile buffer leaks, each row's result is checked, and nothing is
// written after a failure.

#include "core/internal_export.h"
#include <OpenImageIO/imageio.h>

#include <filesystem>
#include <string>
#include <vector>

namespace prism::texture_writer {

struct Level {
    int width = 0, height = 0;
    std::vector<float> pixels; // width * height * channels, row major
};

// Appends the mip levels below levels.back() (the top level on entry) until a
// 1x1 level, by area average (mip_filter.h): make_texture's box filter where
// both sizes are even; its bilinear sample for odd sizes would drop texels.
// `alphaWeighted`: the other channels are averaged weighted by the alpha, in the
// same space as without it (linear once decoded). Texels without alpha take the
// average of the covered ones around them, from the next level.
PRISM_INTERNAL_API void BuildMipChain(std::vector<Level> &levels, int channels, bool alphaWeighted = false);

// Writes `levels` (a full chain from BuildMipChain) to `path` as a tiled,
// mipmapped float OpenEXR texture with `spec`'s channel names, alpha
// channel and attributes. The file is flushed to disk before returning.
// Returns false, with `error` set, after the first failure; the file is
// then incomplete and the caller removes it.
PRISM_INTERNAL_API bool WriteMipmappedExr(std::filesystem::path const &path, OIIO::ImageSpec const &spec,
                       std::vector<Level> const &levels, std::string *error);

// The same file, built in `bytes` (a fallback for a cache that cannot be
// written). Only an allocation failure makes it fail.
PRISM_INTERNAL_API bool WriteMipmappedExrToMemory(OIIO::ImageSpec const &spec, std::vector<Level> const &levels,
                                                  std::vector<unsigned char> *bytes, std::string *error);

// Writes a whole image (scanline or tiled, as `spec` says) through the same
// failure-safe stream; for OpenEXR files written outside texture
// preparation.
bool WriteImageSafely(std::filesystem::path const &path, OIIO::ImageSpec const &spec,
                      void const *pixels, OIIO::TypeDesc format, std::string *error);

// The compression of prepared textures: configured (the texture service's
// TextureServiceOptions::compression, PRISM_TEXTURE_COMPRESSION), default
// "zip:1" (OpenEXR's zip at deflate level 1).
PRISM_INTERNAL_API std::string PreparedCompression(std::string const &configured = {});

} // namespace prism::texture_writer
