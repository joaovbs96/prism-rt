#pragma once

// The top level of a GPU-ready copy (gpu_file.h) from a prepared
// .tx.exr instead of the source, for textures prepared without one (a CPU
// render) and first used by a GPU device later.
//
// The .tx.exr's level 0 holds the decoded source texels as float32: 8- and
// 16-bit integer and half texels convert to float exactly and back, and
// float texels are the same floats. What the float file does not say is the
// copy's component (the source's storage), its channel order (OpenEXR sorts
// channels by name) and the float statistics; TextureService writes them into
// the .tx.exr header as the attributes below. With them, level 0 converts back
// to the very bytes the source decode gives, and BuildMipChain makes the same
// levels from it, so the copy is bit-identical to one written from the source.
// Files without the attributes (older caches), unusual layouts, and half
// images holding NaNs (their payload bits may not survive the float
// conversion) are left to the source decode.

#include "core/internal_export.h"
#include "gpu_file.h"

#include <filesystem>
#include <string>
#include <vector>

namespace prism::gpu_texture {

inline constexpr char kComponentAttribute[] = "prism:gpuComponent";
inline constexpr char kFlagsAttribute[] = "prism:gpuFlags";
inline constexpr char kPeakAttribute[] = "prism:gpuPeak";
// The channel names in the source's order, separated by commas.
inline constexpr char kChannelsAttribute[] = "prism:gpuChannels";

enum class PreparedLevel { Done, Unavailable, Failed };

// Level 0 of the prepared texture at `path`, converted to the component its
// attributes name: `header` receives the full-chain header (MakeHeader(...,
// 0)) and `level0` its texels. Unavailable when the file lacks what an exact
// copy needs; Failed when it cannot be read.
PRISM_INTERNAL_API PreparedLevel LevelZeroFromPrepared(std::filesystem::path const &path, Header *header,
                                                       std::vector<uint8_t> *level0, std::string *error);

// The exact inverse of the float conversion of `component` texels (OIIO's,
// as the source decode uses it): lround(clamp(v, 0, 1) * max) for UNORM, round
// to nearest even for half, the nearest code for the colours of Srgb8 (and its
// alpha as UNORM), the float itself otherwise. `count` values of whole texels
// of `channels` channels (only Srgb8 tells them apart).
PRISM_INTERNAL_API void EncodeExact(Component component, float const *in, size_t count, uint8_t *out,
                                    uint32_t channels);

} // namespace prism::gpu_texture
