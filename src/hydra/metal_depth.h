#pragma once

// Fills HgiMetal's depth textures (metal_depth.mm). HgiMetal's own uploads, at a texture's creation
// and CopyTextureCpuToGpu, copy from a texture of another pixel format, which Metal does not allow.

#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/texture.h>
#include <pxr/imaging/hgi/tokens.h>

#include <functional>

namespace prism::hydra {

#if PRISM_HAS_HGI_METAL
// `hgi` is HgiMetal, whose textures the next two fill.
inline bool FillsMetalDepth(pxr::Hgi *hgi) { return hgi->GetAPIName() == pxr::HgiTokens->Metal; }
// Fills a Float32 depth texture with `values`, one per pixel; false when `hgi` is not HgiMetal.
bool UploadMetalDepth(pxr::Hgi *hgi, pxr::HgiTextureHandle const &depth, void const *values);
// Copies a Float32 depth texture into another one of its size, bit by bit, also outside of [0, 1].
// False when `hgi` is not HgiMetal, or its queue takes no copy.
bool CopyMetalDepth(pxr::Hgi *hgi, pxr::HgiTextureHandle const &from, pxr::HgiTextureHandle const &to);
// Runs `work` in an autorelease pool of its own. HgiMetal has one between StartFrame and EndFrame only,
// and a host may ask for textures outside of a frame.
void InAutoreleasePool(std::function<void()> const &work);
#else
inline bool FillsMetalDepth(pxr::Hgi *) { return false; }
inline bool UploadMetalDepth(pxr::Hgi *, pxr::HgiTextureHandle const &, void const *) { return false; }
inline bool CopyMetalDepth(pxr::Hgi *, pxr::HgiTextureHandle const &, pxr::HgiTextureHandle const &) { return false; }
inline void InAutoreleasePool(std::function<void()> const &work) { work(); }
#endif

} // namespace prism::hydra
