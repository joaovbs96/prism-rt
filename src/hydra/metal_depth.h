#pragma once

// Uploads into HgiMetal's depth textures (metal_depth.mm). HgiMetal's own, at a texture's creation
// and CopyTextureCpuToGpu, copy from a texture of another pixel format, which Metal does not allow.

#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/texture.h>
#include <pxr/imaging/hgi/tokens.h>

namespace prism::hydra {

// Fills a Float32 depth texture with `values`, one per pixel; false when `hgi` is not HgiMetal.
#if PRISM_HAS_HGI_METAL
bool UploadMetalDepth(pxr::Hgi *hgi, pxr::HgiTextureHandle const &depth, void const *values);
#else
inline bool UploadMetalDepth(pxr::Hgi *, pxr::HgiTextureHandle const &, void const *) { return false; }
#endif

} // namespace prism::hydra
