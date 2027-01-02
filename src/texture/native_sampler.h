#pragma once

// The native texture sampler (PRISM_TEXTURE_SAMPLER=native): OpenImageIO's
// TextureSystem::texture() for the options TextureService::lookup sets,
// ported to read a prepared .tx.exr's tiles straight from a per-level table
// of tile pointers, without OpenImageIO's shared tile cache (its hash, bin
// locks and per-hit reference counts). It reproduces OpenImageIO's
// arithmetic operation for operation (the same inline helpers from its
// public headers, the same order of operations, no contraction into fused
// multiply-adds; see cmake/PrismCore.cmake), so its results are bit-identical to
// OpenImageIO's built with the same floating-point options. A unit test
// checks that against the linked OpenImageIO.
//
// Tiles are read on first use, one at a time, and kept until the texture's
// resource is released (no budget, no eviction).

#include "texture_service.h"

#include <OpenImageIO/imagecache.h>
#include <OpenImageIO/imageio.h>
#include <OpenImageIO/texture.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace prism::texture_detail {

// The tile side of the files the texture service prepares.
inline constexpr int kPreparedTileSize = 64;

class NativeTexture {
public:
    // The sampler of the prepared texture at `path`, or null when the file
    // has something the port does not reproduce (no tiles or MIP levels, a
    // crop or overscan window, a constant-colour or sample-border texture,
    // more channels than OpenImageIO caches whole, an unreadable file):
    // `why` then says what, and the caller uses OpenImageIO.
    // `bytesRead`, if given, accumulates the texel bytes of the tiles read.
    static std::unique_ptr<NativeTexture> Open(std::filesystem::path const &path,
                                               std::atomic<uint64_t> *bytesRead, std::string *why);
    // The sampler of a prepared texture (64 x 64 tiles, levels down to one
    // texel, black wrap modes) through the tiles of the texture system's own
    // cache: for the lookups OpenImageIO has no option for, those that start
    // below the finest level (TextureLookup::finestLevel). `system` outlives it.
    static std::unique_ptr<NativeTexture> FromCache(OIIO::TextureSystem &system, OIIO::ustring name,
                                                    int width, int height, int channels);
    ~NativeTexture();
    NativeTexture(NativeTexture const &) = delete;
    NativeTexture &operator=(NativeTexture const &) = delete;

    // TextureSystem::texture() of `query` with TextureService::lookup's
    // options, `nchannels` results. A finestLevel above 0 gives what
    // OpenImageIO's max_mip_res attribute gives a whole texture system. False
    // when a tile cannot be read (`error` says why).
    bool lookup(TextureLookup const &query, int nchannels, float *result, std::string *error) const;

    // Tiles read so far and their bytes as decoded.
    uint64_t tilesRead() const noexcept { return m_tilesRead.load(std::memory_order_relaxed); }
    uint64_t bytesRead() const noexcept { return m_bytesRead.load(std::memory_order_relaxed); }

    struct Level {
        int width = 0, height = 0, tilesX = 0;
        std::unique_ptr<std::atomic<const float *>[]> tiles;
    };

private:
    NativeTexture() = default;
    bool lookup4(TextureLookup const &query, int nchannels, float *result, std::string *error) const;
    void addLevel(int width, int height);
    class Tiles;
    // The tile of `level` holding texel (x, y), read on first use; null on failure.
    const float *tile(int level, int x, int y, std::string *error) const;

    int m_channels = 0;
    int m_tileWidth = 0, m_tileHeight = 0;
    int m_fullWidth = 0, m_fullHeight = 0;
    int m_swrap = 0, m_twrap = 0; // OIIO::TextureOpt::Wrap of the file's wrapmodes
    std::vector<Level> m_levels;
    std::vector<int> m_minwh;

    mutable std::mutex m_readMutex;
    std::filesystem::path m_path;
    mutable std::atomic<uint64_t> m_tilesRead{0}, m_bytesRead{0};
    std::atomic<uint64_t> *m_serviceBytesRead = nullptr;
    // FromCache: where the tiles are; null: read from m_path and kept.
    OIIO::ImageCache *m_cache = nullptr;
    OIIO::ImageCache::ImageHandle *m_cached = nullptr;
};

} // namespace prism::texture_detail
