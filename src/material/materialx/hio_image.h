#pragma once

// Images in formats OpenImageIO has no reader for, read through OpenUSD's
// HioImage: a resolver plugin that serves pixels from memory registers a Hio
// image plugin for the extension it reports (ArResolver::GetExtension), which
// Storm reads through, and OpenUSD's hioAvif reads AVIF files. The USD loaders
// read such assets the same way, at run time, without depending on the plugin.
// OpenImageIO alone decodes the formats it knows (OnlyHioReads): a file it
// refuses is unreadable, not a case for Hio's own decoders of these formats.
// PRISM_USD_HAVE_HIO (set by the USD module when OpenUSD has its imaging
// library hio) enables it; without it nothing decodes.

#include <optional>
#include <string>
#include <vector>

#ifdef PRISM_USD_HAVE_HIO
#include "texture/texture_service.h"
#include <OpenImageIO/filesystem.h>
#include <OpenImageIO/imageio.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/imaging/hio/image.h>
#include <pxr/imaging/hio/types.h>
#include <pxr/usd/ar/asset.h>
#include <pxr/usd/ar/resolvedPath.h>
#include <pxr/usd/ar/resolver.h>

#include <algorithm>
#include <array>
#include <exception>
#include <memory>
#include <set>
#include <string_view>
#include <utility>
#endif

namespace prism::materialx {

struct HioDecodedImage {
    std::vector<char> bytes;  // an encoded image file: PNG (8 and 16 bit) or OpenEXR (half, float)
    std::string extension;    // ".png" or ".exr"
};

#ifdef PRISM_USD_HAVE_HIO
namespace hio_detail {
// Whether this build's OpenImageIO has a reader of the format (its name, such
// as "openexr").
inline bool OpenImageIOReadsFormat(std::string const& format)
{
    static const std::vector<std::string> formats =
        PXR_NS::TfStringSplit(OIIO::get_string_attribute("input_format_list"), ",");
    return std::find(formats.begin(), formats.end(), format) != formats.end();
}

// Whether one of the formats it reads lists the extension (lower case, no dot).
inline bool OpenImageIOReadsExtension(std::string const& extension)
{
    // "openexr:exr,sxr,mxr;png:png;jpeg:jpg,jpe,jpeg,...".
    static const std::set<std::string> extensions = [] {
        std::set<std::string> result;
        for (std::string const& entry :
             PXR_NS::TfStringSplit(OIIO::get_string_attribute("extension_list"), ";")) {
            const size_t colon = entry.find(':');
            if (colon == std::string::npos || !OpenImageIOReadsFormat(entry.substr(0, colon))) continue;
            for (std::string const& name : PXR_NS::TfStringSplit(entry.substr(colon + 1), ","))
                result.insert(PXR_NS::TfStringToLowerAscii(name));
        }
        return result;
    }();
    return extensions.contains(extension);
}

// OpenImageIO's name of the image format whose signature the bytes start with;
// empty for none of these. Formats without a distinctive signature (BMP, Targa,
// ...) are left out: raw pixels start with such bytes by chance.
inline std::string FormatOfSignature(std::string_view bytes)
{
    using namespace std::string_view_literals;
    static constexpr std::pair<std::string_view, char const*> signatures[] = {
        {"\x89PNG\r\n\x1a\n"sv, "png"},
        {"\x76\x2f\x31\x01"sv, "openexr"},
        {"II\x2a\0"sv, "tiff"}, {"MM\0\x2a"sv, "tiff"},          // TIFF
        {"II\x2b\0\x08\0"sv, "tiff"}, {"MM\0\x2b\0\x08"sv, "tiff"},  // BigTIFF
        {"#?RADIANCE"sv, "hdr"}, {"#?RGBE"sv, "hdr"},
        {"DDS \x7c\0\0\0"sv, "dds"},
        {"8BPS\0"sv, "psd"},
        {"SDPX"sv, "dpx"}, {"XPDS"sv, "dpx"},
        {"GIF87a"sv, "gif"}, {"GIF89a"sv, "gif"},
    };
    for (auto const& [signature, format] : signatures)
        if (bytes.starts_with(signature)) return format;
    if (bytes.starts_with("RIFF"sv) && bytes.size() >= 12 && bytes.substr(8, 4) == "WEBP"sv) return "webp";
    // A JPEG file's first segment: a table, a frame header or an APPn marker.
    if (bytes.starts_with("\xff\xd8\xff"sv) && bytes.size() >= 4) {
        const auto marker = static_cast<unsigned char>(bytes[3]);
        if (marker == 0xdb || marker == 0xc4 || marker == 0xc0 || marker == 0xc2 || (marker & 0xf0) == 0xe0)
            return "jpeg";
    }
    return {};
}

// Whether Hio may read the asset at an Ar-resolved path: neither the extension
// the resolver reports, by which Hio picks its reader, nor the content is of a
// format OpenImageIO reads. The content counts because a scene names its files
// as it likes and some of Hio's readers go by the content alone.
inline bool OnlyHioReads(std::string const& resolvedPath)
{
    PXR_NS::ArResolver& resolver = PXR_NS::ArGetResolver();
    const std::string extension = PXR_NS::TfStringToLowerAscii(resolver.GetExtension(resolvedPath));
    if (OpenImageIOReadsExtension(extension)) return false;
    // What memtex's resolver reports for raw pixels (encoded images keep their
    // format's extension). They have no format, and any pixel values may start
    // them, those of a signature too. Safe for an encoded image under this name
    // as well: only memtex's own reader claims the extension, and it hands out
    // the pixels the application published and decodes no image format.
    if (extension == "memtex") return true;
    std::array<char, 16> start{};
    size_t size = 0;
    if (auto asset = resolver.OpenAsset(PXR_NS::ArResolvedPath(resolvedPath)))
        size = asset->Read(start.data(), std::min(start.size(), asset->GetSize()), 0);
    const std::string format = FormatOfSignature({start.data(), std::min(size, start.size())});
    return format.empty() || !OpenImageIOReadsFormat(format);
}

// Every read through Hio starts here.
inline PXR_NS::HioImageSharedPtr Open(std::string const& resolvedPath)
{
    using PXR_NS::HioImage;
    if (resolvedPath.empty() || !OnlyHioReads(resolvedPath) || !HioImage::IsSupportedImageFile(resolvedPath))
        return nullptr;
    // `auto` (as Storm opens it): the reader reports the colour space it
    // decides. It never changes the texel bytes, only how they are tagged.
    return HioImage::OpenForReading(resolvedPath, 0, 0, HioImage::Auto, /*suppressErrors=*/true);
}

} // namespace hio_detail
#endif

// Level 0 of the image at an Ar-resolved path, read through HioImage in the
// current resolver context, rows in file order, encoded in memory in a format
// that keeps its precision. Nothing when no Hio reader takes it or it fails to
// read (a compressed or otherwise unsupported texel format).
inline std::optional<HioDecodedImage> DecodeWithHio([[maybe_unused]] std::string const& resolvedPath)
{
#ifdef PRISM_USD_HAVE_HIO
    using namespace PXR_NS;
    try {
        HioImageSharedPtr image = hio_detail::Open(resolvedPath);
        if (!image) return std::nullopt;
        const int width = image->GetWidth(), height = image->GetHeight();
        const HioFormat format = image->GetFormat();
        if (width <= 0 || height <= 0 || format == HioFormatInvalid || HioIsCompressed(format)) return std::nullopt;
        const int channels = HioGetComponentCount(format);
        if (channels < 1 || channels > 4) return std::nullopt;
        OIIO::TypeDesc type;
        std::string extension;
        switch (HioGetHioType(format)) {
        case HioTypeUnsignedByte:
        case HioTypeUnsignedByteSRGB: type = OIIO::TypeDesc::UINT8; extension = ".png"; break;
        case HioTypeUnsignedShort: type = OIIO::TypeDesc::UINT16; extension = ".png"; break;
        case HioTypeHalfFloat: type = OIIO::TypeDesc::HALF; extension = ".exr"; break;
        case HioTypeFloat: type = OIIO::TypeDesc::FLOAT; extension = ".exr"; break;
        default: return std::nullopt;
        }
        const size_t pixelBytes = HioGetDataSizeOfFormat(format);
        if (pixelBytes != type.size() * size_t(channels)) return std::nullopt;
        prism::RequireImageFits(resolvedPath, OIIO::ImageSpec(width, height, 4, type));
        // Read in the reader's own layout, the one every Hio reader takes.
        std::vector<unsigned char> pixels(size_t(width) * size_t(height) * pixelBytes);
        HioImage::StorageSpec storage;
        storage.width = width;
        storage.height = height;
        storage.depth = 1;
        storage.format = format;
        storage.flipped = false;  // the first row is the image's top, as in a file
        storage.data = pixels.data();
        if (!image->Read(storage)) return std::nullopt;

        OIIO::ImageSpec spec(width, height, channels, type);
        spec.alpha_channel = channels == 4 ? 3 : channels == 2 ? 1 : -1;
        // Straight alpha, as Hio's readers hand it to Storm.
        if (spec.alpha_channel >= 0) spec.attribute("oiio:UnassociatedAlpha", 1);
        if (type == OIIO::TypeDesc::UINT8 || type == OIIO::TypeDesc::UINT16)
            spec.set_colorspace(image->IsColorSpaceSRGB() ? "srgb_rec709_scene" : "lin_rec709_scene");
        std::vector<unsigned char> encoded;
        OIIO::Filesystem::IOVecOutput proxy(encoded);
        auto writer = OIIO::ImageOutput::create(extension.substr(1), &proxy);
        if (!writer || !writer->open("hio" + extension, spec) ||
            !writer->write_image(type, pixels.data()) || !writer->close()) {
            (void)OIIO::geterror();
            return std::nullopt;
        }
        HioDecodedImage result;
        result.bytes.assign(encoded.begin(), encoded.end());
        result.extension = extension;
        return result;
    } catch (std::exception const&) {
        return std::nullopt;
    }
#else
    return std::nullopt;
#endif
}

// What Hio's `auto` source colour space decides for the image at an
// Ar-resolved path (HioImage::IsColorSpaceSRGB, as Storm samples it): sRGB for
// 8-bit colour images unless their reader knows otherwise. Nothing when no Hio
// reader takes it.
inline std::optional<bool> HioAutoColorSpaceIsSrgb([[maybe_unused]] std::string const& resolvedPath)
{
#ifdef PRISM_USD_HAVE_HIO
    try {
        PXR_NS::HioImageSharedPtr image = hio_detail::Open(resolvedPath);
        if (!image) return std::nullopt;
        return image->IsColorSpaceSRGB();
    } catch (std::exception const&) {
        return std::nullopt;
    }
#else
    return std::nullopt;
#endif
}

} // namespace prism::materialx
