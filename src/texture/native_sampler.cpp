// Copyright Contributors to the OpenImageIO project.
// SPDX-License-Identifier: Apache-2.0
// https://github.com/AcademySoftwareFoundation/OpenImageIO
//
// Derived from OpenImageIO 3.1's src/libtexture/texturesys.cpp, modified for
// Prism: reduced to the options below and adapted to Prism's tile storage.
//
// The native texture sampler: OpenImageIO 3.1's TextureSystem::texture()
// (texturesys.cpp: texture, texture_lookup, texture_lookup_nomip,
// sample_bilinear, sample_closest and their helpers) for the options
// TextureService::lookup uses: anisotropic MIP filtering or none, bilinear
// or closest probes, width 1, no blur, fill 0, conservative anisotropy
// clamp at kMaxTextureAnisotropy, no stochastic sampling, no derivatives of
// the result. Statements keep OpenImageIO's order of operations; this file
// is compiled without floating-point contraction (cmake/PrismCore.cmake), as
// OpenImageIO's own code is on the platforms it is checked on.
#include "native_sampler.h"
#include "core/utf8_path.h"

#include <OpenImageIO/fmath.h>
#include <OpenImageIO/simd.h>
#include <OpenImageIO/texture.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>

namespace prism::texture_detail {
namespace {

using OIIO::simd::vbool4;
using OIIO::simd::vfloat4;
// OpenImageIO's wrap modes (TextureOpt::Wrap), as integers.
enum : int { kWrapDefault = 0, kWrapBlack, kWrapClamp, kWrapPeriodic, kWrapMirror, kWrapPeriodicPow2 };

// OpenImageIO's texel wrap functions (texturesys.cpp, scalar forms; the
// SIMD forms it uses when both wraps agree compute the same), with the
// image origin at 0. False: a texel outside a black border.
inline bool WrapTexel(int mode, int &coord, int width)
{
    switch (mode) {
    case kWrapClamp:
        coord = coord < 0 ? 0 : (coord >= width ? width - 1 : coord);
        return true;
    case kWrapPeriodic:
        coord %= width;
        if (coord < 0) coord += width;
        return true;
    case kWrapPeriodicPow2:
        coord &= (width - 1);
        return true;
    case kWrapMirror: {
        if (coord < 0) coord = -coord - 1;
        const int iter = coord / width;
        coord -= iter * width;
        if (iter & 1) coord = width - 1 - coord;
        return true;
    }
    default: // black (and default, resolved before)
        return coord >= 0 && coord < width;
    }
}

int ToOiio(TextureWrap value, int fileWrap)
{
    switch (value) {
    case TextureWrap::Black: return kWrapBlack;
    case TextureWrap::Clamp: return kWrapClamp;
    case TextureWrap::Periodic: return kWrapPeriodic;
    case TextureWrap::Mirror: return kWrapMirror;
    case TextureWrap::PeriodicPow2: return kWrapPeriodicPow2;
    case TextureWrap::Shadow: return kWrapBlack;
    default: return fileWrap;
    }
}

const vbool4 kChannelMasks[5] = {
    vbool4(false, false, false, false), vbool4(true, false, false, false),
    vbool4(true, true, false, false), vbool4(true, true, true, false),
    vbool4(true, true, true, true),
};

// adjust_width with width 1 (the multiplications by 1 leave the values).
inline void AdjustWidth(float &dsdx, float &dtdx, float &dsdy, float &dtdy)
{
    static const float eps = 1.0e-8f, eps2 = eps * eps;
    float dxlen2 = dsdx * dsdx + dtdx * dtdx;
    float dylen2 = dsdy * dsdy + dtdy * dtdy;
    if (dxlen2 < eps2) {
        if (dylen2 < eps2) {
            dsdx = eps;
            dsdy = 0;
            dtdx = 0;
            dtdy = eps;
        } else {
            float scale = eps / sqrtf(dylen2);
            dsdx = dtdy * scale;
            dtdx = -dsdy * scale;
        }
    } else if (dylen2 < eps2) {
        float scale = eps / sqrtf(dxlen2);
        dsdy = -dtdx * scale;
        dtdy = dsdx * scale;
    }
}

// ellipse_axes: in double, as OpenImageIO computes it.
inline void EllipseAxes(float dsdx, float dtdx, float dsdy, float dtdy, float &majorlength, float &minorlength,
                        float &theta)
{
    float dsdx2 = dsdx * dsdx;
    float dtdx2 = dtdx * dtdx;
    float dsdy2 = dsdy * dsdy;
    float dtdy2 = dtdy * dtdy;
    double A = dtdx2 + dtdy2;
    double B = -2.0 * (dsdx * dtdx + dsdy * dtdy);
    double C = dsdx2 + dsdy2;
    double root = std::hypot(A - C, B);
    double Aprime = (A + C - root) * 0.5;
    double Cprime = (A + C + root) * 0.5;
    majorlength = std::min(OIIO::safe_sqrt(float(Cprime)), 1000.0f);
    minorlength = std::min(OIIO::safe_sqrt(float(Aprime)), 1000.0f);
    // float(M_PI_2), spelled out: MSVC defines M_PI_2 only on request.
    theta = OIIO::fast_atan2(float(B), float(A - C)) * 0.5f + float(1.57079632679489661923);
}

// anisotropic_aspect, conservative filter (solution c).
inline float AnisotropicAspect(float &majorlength, float &minorlength)
{
    float aspect = OIIO::clamp(majorlength / minorlength, 1.0f, 1.0e6f);
    if (aspect > float(kMaxTextureAnisotropy)) {
        aspect = float(kMaxTextureAnisotropy);
        majorlength = 0.5f * ((majorlength) + (minorlength * float(kMaxTextureAnisotropy)));
        minorlength = majorlength / float(kMaxTextureAnisotropy);
    }
    return aspect;
}

// compute_ellipse_sampling, not stochastic.
inline int EllipseSampling(float aspect, float theta, float majorlength, float minorlength, float &smajor,
                           float &tmajor, float *weights, float *samplepos)
{
    OIIO::sincos(theta, &tmajor, &smajor);
    float LL = 2.0f * (majorlength - minorlength);
    smajor *= LL;
    tmajor *= LL;
    int nsamples = std::max(1, int(2.0f * aspect - 1.0f));
    float invsamples = 1.0f / nsamples;
    if (nsamples == 1) {
        weights[0] = 1.0f;
        samplepos[0] = 0.0f;
    } else if (nsamples == 2) {
        weights[0] = 0.5f;
        weights[1] = 0.5f;
        samplepos[0] = -0.5f;
        samplepos[1] = 0.5f;
    } else {
        float scale = majorlength / LL;
        float sumw = 0.0f;
        for (int i = 0; i < nsamples; ++i) {
            float sp = 2.0f * (i + 0.5f) * invsamples - 1.0f;
            float x = sp * scale;
            float w = OIIO::fast_exp(-2.0f * x * x);
            weights[i] = w;
            sumw += w;
            samplepos[i] = sp;
        }
        for (int i = 0; i < nsamples; ++i) weights[i] /= sumw;
    }
    return nsamples;
}

// The most probes a lookup takes: 2 * anisotropy - 1, rounded up to a
// multiple of 4 (round_to_multiple_of_pow2(2 * anisotropic, 4)).
constexpr int kMaxSamples = ((2 * kMaxTextureAnisotropy) + 3) & ~3;

} // namespace

std::unique_ptr<NativeTexture> NativeTexture::Open(std::filesystem::path const &path,
                                                   std::atomic<uint64_t> *bytesRead, std::string *why)
{
    auto fail = [&](std::string reason) {
        if (why) *why = std::move(reason);
        return std::unique_ptr<NativeTexture>();
    };
    auto input = OIIO::ImageInput::open(Utf8(path));
    if (!input) return fail("cannot open: " + OIIO::geterror());
    OIIO::ImageSpec const spec0 = input->spec();
    if (spec0.tile_width <= 0 || spec0.tile_height <= 0 || spec0.tile_depth > 1 || spec0.depth > 1)
        return fail("not tiled");
    // OpenImageIO caches at most this many channels of a tile whole
    // (max_tile_channels); wider files narrow the channel range.
    if (spec0.nchannels <= 0 || spec0.nchannels > 8) return fail("unsupported channel count");
    // Float texels, which OpenImageIO's cache keeps as they are.
    if (spec0.format != OIIO::TypeFloat || !spec0.channelformats.empty()) return fail("not float");
    if (!spec0.get_string_attribute("oiio:ConstantColor").empty()) return fail("constant-colour texture");
    if (spec0.get_int_attribute("oiio:SampleBorder", 0) != 0) return fail("sample-border texture");
    std::unique_ptr<NativeTexture> texture(new NativeTexture());
    texture->m_path = path;
    texture->m_serviceBytesRead = bytesRead;
    texture->m_channels = spec0.nchannels;
    texture->m_tileWidth = spec0.tile_width;
    texture->m_tileHeight = spec0.tile_height;
    texture->m_fullWidth = spec0.full_width;
    texture->m_fullHeight = spec0.full_height;
    OIIO::TextureOpt::Wrap swrap = OIIO::TextureOpt::WrapBlack, twrap = OIIO::TextureOpt::WrapBlack;
    const std::string wrapmodes = spec0.get_string_attribute("wrapmodes");
    if (!wrapmodes.empty()) OIIO::TextureOpt::parse_wrapmodes(wrapmodes.c_str(), swrap, twrap);
    texture->m_swrap = int(swrap);
    texture->m_twrap = int(twrap);
    for (int m = 0; input->seek_subimage(0, m); ++m) {
        OIIO::ImageSpec const &spec = input->spec();
        // Every level must cover its full window from the origin
        // (OpenImageIO's full_pixel_range) and keep the tiling.
        if (spec.x != 0 || spec.y != 0 || spec.full_x != 0 || spec.full_y != 0 ||
            spec.width != spec.full_width || spec.height != spec.full_height ||
            spec.nchannels != spec0.nchannels || spec.tile_width != spec0.tile_width ||
            spec.tile_height != spec0.tile_height || spec.format != OIIO::TypeFloat ||
            !spec.channelformats.empty() || spec.width <= 0 || spec.height <= 0)
            return fail("crop, overscan or uneven levels");
        texture->addLevel(spec.width, spec.height);
    }
    if (texture->m_levels.size() < 1) return fail("no levels");
    texture->m_minwh.push_back(0); // one past the end, as OpenImageIO
    // The file is opened again for each tile read and closed right after, so that
    // no handle keeps it (or its folder) from being deleted on Windows.
    input->close();
    return texture;
}

std::unique_ptr<NativeTexture> NativeTexture::FromCache(OIIO::TextureSystem &system, OIIO::ustring name,
                                                        int width, int height, int channels)
{
    std::unique_ptr<NativeTexture> texture(new NativeTexture());
    texture->m_cache = &*system.imagecache();
    texture->m_cached = texture->m_cache->get_image_handle(name);
    if (!texture->m_cached || width <= 0 || height <= 0 || channels <= 0) return {};
    texture->m_channels = channels;
    texture->m_tileWidth = texture->m_tileHeight = kPreparedTileSize;
    texture->m_fullWidth = width;
    texture->m_fullHeight = height;
    texture->m_swrap = texture->m_twrap = kWrapBlack;
    texture->addLevel(width, height);
    while (width > 1 || height > 1) {
        width = std::max(1, width / 2);
        height = std::max(1, height / 2);
        texture->addLevel(width, height);
    }
    texture->m_minwh.push_back(0); // one past the end, as OpenImageIO
    return texture;
}

void NativeTexture::addLevel(int width, int height)
{
    Level level;
    level.width = width;
    level.height = height;
    level.tilesX = (width + m_tileWidth - 1) / m_tileWidth;
    if (!m_cache) {
        const size_t tiles = size_t(level.tilesX) * ((height + m_tileHeight - 1) / m_tileHeight);
        level.tiles.reset(new std::atomic<const float *>[tiles]);
        for (size_t i = 0; i < tiles; ++i) level.tiles[i].store(nullptr, std::memory_order_relaxed);
    }
    m_levels.push_back(std::move(level));
    m_minwh.push_back(std::min(width, height));
}

// The tiles one lookup reads: the texture's own, or OpenImageIO's, of which it
// holds the last one until it needs another.
class NativeTexture::Tiles {
public:
    explicit Tiles(NativeTexture const &texture) : m_texture(texture)
    {
        if (texture.m_cache) m_thread = texture.m_cache->get_perthread_info();
    }
    ~Tiles() { if (m_held) m_texture.m_cache->release_tile(m_held); }
    Tiles(Tiles const &) = delete;
    Tiles &operator=(Tiles const &) = delete;

    // The texels of the tile holding (x, y), valid until the next call; null on failure.
    const float *at(int level, int x, int y, std::string *error)
    {
        if (!m_texture.m_cache) return m_texture.tile(level, x, y, error);
        const int tileX = x / m_texture.m_tileWidth, tileY = y / m_texture.m_tileHeight;
        if (m_held && level == m_level && tileX == m_x && tileY == m_y) return m_texels;
        OIIO::ImageCache &cache = *m_texture.m_cache;
        if (m_held) cache.release_tile(m_held);
        m_texels = nullptr;
        m_held = cache.get_tile(m_texture.m_cached, m_thread, 0, level, x, y, 0, 0, m_texture.m_channels);
        if (m_held) {
            OIIO::TypeDesc format;
            const void *texels = cache.tile_pixels(m_held, format);
            if (format == OIIO::TypeFloat) m_texels = static_cast<const float *>(texels);
        }
        if (!m_texels && error) *error = "cannot read a tile of a prepared texture: " + cache.geterror();
        m_level = level;
        m_x = tileX;
        m_y = tileY;
        return m_texels;
    }

private:
    NativeTexture const &m_texture;
    OIIO::ImageCache::Perthread *m_thread = nullptr;
    OIIO::ImageCache::Tile *m_held = nullptr;
    const float *m_texels = nullptr;
    int m_level = -1, m_x = -1, m_y = -1;
};

NativeTexture::~NativeTexture()
{
    if (m_cache) return; // OpenImageIO's tiles
    for (auto &level : m_levels) {
        const size_t tiles = size_t(level.tilesX) *
            ((level.height + m_tileHeight - 1) / m_tileHeight);
        for (size_t i = 0; i < tiles; ++i) delete[] level.tiles[i].load(std::memory_order_relaxed);
    }
}

const float *NativeTexture::tile(int levelIndex, int x, int y, std::string *error) const
{
    Level const &level = m_levels[size_t(levelIndex)];
    std::atomic<const float *> &slot = level.tiles[size_t(y / m_tileHeight) * level.tilesX + size_t(x / m_tileWidth)];
    if (const float *found = slot.load(std::memory_order_acquire)) return found;
    // A missing tile: read it from the file. Reads of one file take turns,
    // as OpenImageIO's do; another thread may have read it meanwhile.
    std::lock_guard lock(m_readMutex);
    if (const float *found = slot.load(std::memory_order_acquire)) return found;
    // A whole tile of the file's channels and, after it, the padding a
    // four-wide load of its last texel reads (masked off afterwards).
    const size_t values = size_t(m_tileWidth) * m_tileHeight * m_channels;
    std::unique_ptr<float[]> texels(new float[values + 4]());
    const int x0 = x - x % m_tileWidth, y0 = y - y % m_tileHeight;
    auto input = OIIO::ImageInput::open(Utf8(m_path));
    if (!input || !input->read_native_tile(0, levelIndex, x0, y0, 0, texels.get())) {
        if (error)
            *error = "cannot read a tile of prepared texture " + Utf8(m_path) + ": " +
                (input ? input->geterror() : OIIO::geterror());
        return nullptr;
    }
    input->close();
    m_tilesRead.fetch_add(1, std::memory_order_relaxed);
    m_bytesRead.fetch_add(values * sizeof(float), std::memory_order_relaxed);
    if (m_serviceBytesRead) m_serviceBytesRead->fetch_add(values * sizeof(float), std::memory_order_relaxed);
    const float *result = texels.release();
    slot.store(result, std::memory_order_release);
    return result;
}

bool NativeTexture::lookup(TextureLookup const &query, int nchannels, float *result, std::string *error) const
{
    // More than four channels: four at a time (TextureSystem::texture).
    TextureLookup part = query;
    while (nchannels > 4) {
        if (!lookup4(part, 4, result, error)) return false;
        result += 4;
        part.firstChannel += 4;
        nchannels -= 4;
    }
    return lookup4(part, nchannels, result, error);
}

bool NativeTexture::lookup4(TextureLookup const &query, int nchannels, float *result, std::string *error) const
{
    const int firstchannel = query.firstChannel;
    const int actualchannels = OIIO::clamp(m_channels - firstchannel, 0, nchannels);
    int swrap = ToOiio(query.wrapS, m_swrap);
    int twrap = ToOiio(query.wrapT, m_twrap);
    if (swrap == kWrapPeriodic && OIIO::ispow2(m_levels[0].width)) swrap = kWrapPeriodicPow2;
    if (twrap == kWrapPeriodic && OIIO::ispow2(m_levels[0].height)) twrap = kWrapPeriodicPow2;
    const bool closest = query.nearest;
    // The first level the lookup reads (OpenImageIO's min_mip_level).
    const int finest = OIIO::clamp(query.finestLevel, 0, int(m_levels.size()) - 1);
    Tiles tiles(*this);
    // A first channel past the file's reads nothing; keep loads inside the tile.
    const int texelOffset = actualchannels > 0 ? firstchannel : 0;

    // One level's probes (sample_bilinear / sample_closest), value only.
    auto sample = [&](int nsamples, const float *s_, const float *t_, int miplevel, const float *weight_,
                      vfloat4 &out) -> bool {
        Level const &level = m_levels[size_t(miplevel)];
        const int width = level.width, height = level.height;
        vfloat4 accum;
        accum.clear();
        if (closest) {
            for (int i = 0; i < nsamples; ++i) {
                float s = s_[i], t = t_[i];
                float weight = weight_[i];
                const int x = 0;
                s = s * width + x - 0.5f;
                t = t * height + x - 0.5f;
                int stex, ttex;
                float sfrac = OIIO::floorfrac(s, &stex);
                float tfrac = OIIO::floorfrac(t, &ttex);
                if (sfrac > 0.5f) ++stex;
                if (tfrac > 0.5f) ++ttex;
                const bool svalid = WrapTexel(swrap, stex, width);
                const bool tvalid = WrapTexel(twrap, ttex, height);
                if (!(svalid & tvalid)) continue;
                const float *tileData = tiles.at(miplevel, stex, ttex, error);
                if (!tileData) return false;
                const size_t offset = size_t(m_channels) *
                    (size_t(ttex % m_tileHeight) * m_tileWidth + size_t(stex % m_tileWidth)) + texelOffset;
                vfloat4 texel;
                texel.load(tileData + offset);
                accum += weight * texel;
            }
        } else {
            for (int i = 0; i < nsamples; ++i) {
                // st_to_texel_simd, sample_border 0: lane for lane, in
                // vfloat4 arithmetic as OpenImageIO does it, since where a
                // multiply-add is fused differs between vector intrinsics
                // and scalar expressions.
                const vfloat4 sx4 = vfloat4(s_[i]) * float(width) + (0 - 0.5f);
                const vfloat4 ty4 = vfloat4(t_[i]) * float(height) + (0 - 0.5f);
                float sx = sx4[0];
                float ty = ty4[0];
                int sint, tint;
                float sfrac = OIIO::floorfrac(sx, &sint);
                float tfrac = OIIO::floorfrac(ty, &tint);
                float weight = weight_[i];
                int s0 = sint, s1 = sint + 1, t0 = tint, t1 = tint + 1;
                const bool vs0 = WrapTexel(swrap, s0, width), vs1 = WrapTexel(swrap, s1, width);
                const bool vt0 = WrapTexel(twrap, t0, height), vt1 = WrapTexel(twrap, t1, height);
                if (!(vs0 | vs1 | vt0 | vt1)) continue;
                vfloat4 texel[2][2];
                const int ts0 = s0 % m_tileWidth, tt0 = t0 % m_tileHeight;
                const bool onetile = ts0 != m_tileWidth - 1 && s0 + 1 == s1 && tt0 != m_tileHeight - 1 && t0 + 1 == t1;
                if (onetile && vs0 && vs1 && vt0 && vt1) {
                    const float *tileData = tiles.at(miplevel, s0, t0, error);
                    if (!tileData) return false;
                    const float *p = tileData + size_t(m_channels) * (size_t(tt0) * m_tileWidth + ts0) + texelOffset;
                    texel[0][0].load(p);
                    texel[0][1].load(p + m_channels);
                    p += size_t(m_channels) * m_tileWidth;
                    texel[1][0].load(p);
                    texel[1][1].load(p + m_channels);
                } else {
                    const int ss[2] = {s0, s1}, tt[2] = {t0, t1};
                    const bool sv[2] = {vs0, vs1}, tv[2] = {vt0, vt1};
                    for (int j = 0; j < 2; ++j)
                        for (int k = 0; k < 2; ++k) {
                            if (!(tv[j] && sv[k])) {
                                texel[j][k].clear();
                                continue;
                            }
                            const float *tileData = tiles.at(miplevel, ss[k], tt[j], error);
                            if (!tileData) return false;
                            texel[j][k].load(tileData + size_t(m_channels) *
                                (size_t(tt[j] % m_tileHeight) * m_tileWidth + size_t(ss[k] % m_tileWidth)) + texelOffset);
                        }
                }
                vfloat4 weight_simd = weight;
                accum += weight_simd * OIIO::bilerp(texel[0][0], texel[0][1], texel[1][0], texel[1][1], sfrac, tfrac);
            }
        }
        out = OIIO::simd::blend0(accum, kChannelMasks[actualchannels]);
        return true;
    };

    vfloat4 r_sum;
    if (query.filtering == TextureFiltering::Bilinear) {
        // texture_lookup_nomip: one probe of the finest level read.
        alignas(16) float sval[4] = {query.s, 0.0f, 0.0f, 0.0f};
        alignas(16) float tval[4] = {query.t, 0.0f, 0.0f, 0.0f};
        alignas(16) static const float weight[4] = {1.0f, 0.0f, 0.0f, 0.0f};
        if (!sample(1, sval, tval, finest, weight, r_sum)) return false;
    } else {
        float s = query.s, t = query.t;
        float dsdx = query.dsdx, dtdx = query.dtdx, dsdy = query.dsdy, dtdy = query.dtdy;
        AdjustWidth(dsdx, dtdx, dsdy, dtdy);
        float smajor, tmajor, majorlength, minorlength, theta;
        EllipseAxes(dsdx, dtdx, dsdy, dtdy, majorlength, minorlength, theta);
        float aspect = AnisotropicAspect(majorlength, minorlength);
        // compute_miplevels (not stochastic).
        int miplevel[2] = {-1, -1};
        float levelweight[2] = {0, 0};
        const int nmiplevels = int(m_levels.size());
        for (int m = finest; m < nmiplevels; ++m) {
            float filtwidth_ras = minorlength * m_minwh[size_t(m)];
            if (filtwidth_ras <= 1.0f) {
                miplevel[0] = m - 1;
                miplevel[1] = m;
                float blend = OIIO::clamp(2.0f * filtwidth_ras - 1.0f, 0.0f, 1.0f);
                levelweight[0] = 1.0f - blend;
                levelweight[1] = blend;
                break;
            }
        }
        if (miplevel[1] < 0) {
            miplevel[0] = nmiplevels - 1;
            miplevel[1] = nmiplevels - 1;
            levelweight[0] = 1.0f;
            levelweight[1] = 0.0f;
        } else if (miplevel[0] < finest) {
            miplevel[0] = finest;
            miplevel[1] = finest;
            levelweight[0] = 1.0f;
            levelweight[1] = 0.0f;
            int r = std::max(m_fullWidth, m_fullHeight);
            if (minorlength * r < 0.5f)
                aspect = OIIO::clamp(majorlength * r * 2.0f, 1.0f, float(kMaxTextureAnisotropy));
        }
        alignas(16) float lineweight[kMaxSamples + 4] = {}, samplepos[kMaxSamples + 4] = {};
        alignas(16) float sval[kMaxSamples + 4] = {}, tval[kMaxSamples + 4] = {};
        int nsamples = EllipseSampling(aspect, theta, majorlength, minorlength, smajor, tmajor, lineweight, samplepos);
        smajor *= 0.5f;
        tmajor *= 0.5f;
        for (int i = 0; i < nsamples; i += 4) {
            vfloat4 pos(samplepos + i);
            vfloat4 ss = s + pos * smajor;
            vfloat4 tt = t + pos * tmajor;
            ss.store(sval + i);
            tt.store(tval + i);
        }
        r_sum.clear();
        for (int level = 0; level < 2; ++level) {
            if (!levelweight[level]) continue;
            vfloat4 r;
            if (!sample(nsamples, sval, tval, miplevel[level], lineweight, r)) return false;
            vfloat4 lw = levelweight[level];
            r_sum += lw * r;
        }
    }
    r_sum.store(result, nchannels);
    return true;
}

} // namespace prism::texture_detail
