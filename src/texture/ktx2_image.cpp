// KTX2 textures: the header inspection and the transcoding to PNG
// (ktx2_image.h).
#include "texture/ktx2_image.h"
#include "texture/texture_service.h"

#include <OpenImageIO/filesystem.h>
#include <OpenImageIO/imageio.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

#if PRISM_HAS_KTX
#include <ktx.h>
#endif

namespace prism::ktx2 {

namespace {

// The 12-byte file identifier: «KTX 20»\r\n\x1A\n.
constexpr unsigned char kIdentifier[12] = {0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32,
                                           0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};

#if PRISM_HAS_KTX

// Vulkan formats of uncompressed 8-bit payloads read as they are.
constexpr uint32_t kR8G8B8Unorm = 23, kR8G8B8Srgb = 29, kR8G8B8A8Unorm = 37, kR8G8B8A8Srgb = 43;

struct TextureDeleter {
    void operator()(ktxTexture2 *texture) const { ktxTexture_Destroy(ktxTexture(texture)); }
};
using TexturePtr = std::unique_ptr<ktxTexture2, TextureDeleter>;

TexturePtr Create(const void *data, size_t size, bool loadImageData, std::string *error)
{
    ktxTexture2 *texture = nullptr;
    const KTX_error_code rc = ktxTexture2_CreateFromMemory(
        static_cast<const ktx_uint8_t *>(data), size,
        loadImageData ? KTX_TEXTURE_CREATE_LOAD_IMAGE_DATA_BIT : KTX_TEXTURE_CREATE_NO_FLAGS, &texture);
    if (rc != KTX_SUCCESS) {
        if (error) *error = std::string("not a readable KTX2 file: ") + ktxErrorString(rc);
        return nullptr;
    }
    return TexturePtr(texture);
}

std::string Encoding(ktxTexture2 *texture)
{
    switch (ktxTexture2_GetColorModel_e(texture)) {
    case KHR_DF_MODEL_ETC1S: return "ETC1S";
    case KHR_DF_MODEL_UASTC: return "UASTC";
    default: return "vkFormat " + std::to_string(texture->vkFormat);
    }
}

// Level 0 as RGBA8 or RGB8 texels: Basis Universal payloads transcoded,
// uncompressed 8-bit ones as stored.
struct Decoded {
    int width = 0, height = 0, channels = 0;
    bool srgb = false, premultiplied = false;
    std::string encoding;
    std::vector<unsigned char> pixels;
};

bool Decode(const void *data, size_t size, Decoded *out, std::string *error)
{
    TexturePtr texture = Create(data, size, true, error);
    if (!texture) return false;
    ktxTexture2 *t = texture.get();
    if (t->numLayers != 1 || t->numFaces != 1 || t->baseDepth > 1) {
        *error = "KTX2 arrays, cube maps and 3D textures are not supported";
        return false;
    }
    const int width = int(std::min(t->baseWidth, 0x7fffffffu)), height = int(std::min(t->baseHeight, 0x7fffffffu));
    RequireImageFits("(KTX2)", OIIO::ImageSpec(width, height, 4, OIIO::TypeDesc::UINT8));
    out->width = int(t->baseWidth);
    out->height = int(t->baseHeight);
    out->srgb = ktxTexture2_GetTransferFunction_e(t) == KHR_DF_TRANSFER_SRGB;
    out->premultiplied = ktxTexture2_GetPremultipliedAlpha(t);
    out->encoding = Encoding(t);
    const ktx_uint32_t components = ktxTexture2_GetNumComponents(t);
    int stored = 4;
    if (ktxTexture2_NeedsTranscoding(t)) {
        const KTX_error_code rc = ktxTexture2_TranscodeBasis(t, KTX_TTF_RGBA32, 0);
        if (rc != KTX_SUCCESS) {
            *error = std::string("cannot transcode the KTX2 texture: ") + ktxErrorString(rc);
            return false;
        }
    } else if (t->vkFormat == kR8G8B8Unorm || t->vkFormat == kR8G8B8Srgb) {
        stored = 3;
    } else if (t->vkFormat != kR8G8B8A8Unorm && t->vkFormat != kR8G8B8A8Srgb) {
        *error = "KTX2 vkFormat " + std::to_string(t->vkFormat) +
            " is not supported (Basis Universal and 8-bit RGB(A) are)";
        return false;
    }
    // Basis Universal keeps alpha with two components (luminance-alpha)
    // and four; otherwise the transcoded alpha is constant and dropped.
    out->channels = stored == 4 && (components == 2 || components == 4) ? 4 : 3;
    ktx_size_t offset = 0;
    if (ktxTexture_GetImageOffset(ktxTexture(t), 0, 0, 0, &offset) != KTX_SUCCESS) {
        *error = "the KTX2 texture has no level 0";
        return false;
    }
    const size_t texels = size_t(out->width) * size_t(out->height);
    if (ktxTexture_GetImageSize(ktxTexture(t), 0) < texels * size_t(stored)) {
        *error = "the KTX2 level 0 is smaller than its size";
        return false;
    }
    const unsigned char *source = ktxTexture_GetData(ktxTexture(t)) + offset;
    out->pixels.resize(texels * size_t(out->channels));
    if (out->channels == stored) {
        std::memcpy(out->pixels.data(), source, out->pixels.size());
    } else {
        for (size_t i = 0; i < texels; ++i)
            std::memcpy(&out->pixels[i * size_t(out->channels)], source + i * size_t(stored), size_t(out->channels));
    }
    return true;
}

#endif // PRISM_HAS_KTX

} // namespace

bool Supported()
{
#if PRISM_HAS_KTX
    return true;
#else
    return false;
#endif
}

bool IsKtx2(const void *data, size_t size)
{
    return data && size >= sizeof(kIdentifier) && std::memcmp(data, kIdentifier, sizeof(kIdentifier)) == 0;
}

Info Inspect(const void *data, size_t size)
{
    Info info;
    if (!IsKtx2(data, size)) {
        info.error = "not a KTX2 file";
        return info;
    }
#if PRISM_HAS_KTX
    TexturePtr texture = Create(data, size, false, &info.error);
    if (!texture) return info;
    info.valid = true;
    info.srgb = ktxTexture2_GetTransferFunction_e(texture.get()) == KHR_DF_TRANSFER_SRGB;
    info.width = texture->baseWidth;
    info.height = texture->baseHeight;
    info.levels = texture->numLevels;
    info.encoding = Encoding(texture.get());
#else
    info.error = "this PrismRT build has no KTX2 support (PRISM_ENABLE_KTX, libktx)";
#endif
    return info;
}

std::vector<char> TranscodeToPng(const void *data, size_t size)
{
    if (!IsKtx2(data, size)) throw std::runtime_error("not a KTX2 file");
#if PRISM_HAS_KTX
    Decoded decoded;
    std::string error;
    if (!Decode(data, size, &decoded, &error)) throw std::runtime_error(error);
    OIIO::ImageSpec spec(decoded.width, decoded.height, decoded.channels, OIIO::TypeDesc::UINT8);
    spec.alpha_channel = decoded.channels == 4 ? 3 : -1;
    spec.set_colorspace(decoded.srgb ? "srgb_rec709_scene" : "lin_rec709_scene");
    // Straight alpha, as glTF and (unless its descriptor says otherwise) KTX2 store it.
    if (spec.alpha_channel >= 0 && !decoded.premultiplied) spec.attribute("oiio:UnassociatedAlpha", 1);
    std::vector<unsigned char> png;
    OIIO::Filesystem::IOVecOutput proxy(png);
    auto writer = OIIO::ImageOutput::create("png", &proxy);
    if (!writer || !writer->open("ktx2.png", spec) ||
        !writer->write_image(OIIO::TypeDesc::UINT8, decoded.pixels.data()) || !writer->close())
        throw std::runtime_error("cannot encode the KTX2 texture as PNG: " +
                                 (writer ? writer->geterror() : OIIO::geterror()));
    return std::vector<char>(png.begin(), png.end());
#else
    (void)size;
    throw std::runtime_error("this PrismRT build has no KTX2 support (PRISM_ENABLE_KTX, libktx)");
#endif
}

} // namespace prism::ktx2
