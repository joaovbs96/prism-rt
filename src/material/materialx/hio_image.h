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
#include <cstring>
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
    if (OpenImageIOReadsExtension(PXR_NS::TfStringToLowerAscii(resolver.GetExtension(resolvedPath)))) return false;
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

// Whether Hio reads the image at an Ar-resolved path with its OpenEXR reader:
// Hio picks the reader by the extension the resolver reports.
inline bool ReadByOpenExr(std::string const& resolvedPath)
{
    return PXR_NS::TfStringToLowerAscii(PXR_NS::ArGetResolver().GetExtension(resolvedPath)) == "exr";
}

// OpenImageIO reads an Ar asset through this proxy: packaged and
// resolver-served assets have no path it can open.
class ArAssetProxy final : public OIIO::Filesystem::IOProxy {
public:
    explicit ArAssetProxy(std::shared_ptr<PXR_NS::ArAsset> asset)
        : IOProxy("hio.exr", Read), m_asset(std::move(asset)) {}
    const char* proxytype() const override { return "ar"; }
    size_t read(void* buf, size_t size) override
    {
        const size_t n = pread(buf, size, m_pos);
        m_pos += int64_t(n);
        return n;
    }
    size_t pread(void* buf, size_t size, int64_t offset) override
    {
        if (offset < 0 || size_t(offset) >= m_asset->GetSize()) return 0;
        return m_asset->Read(buf, std::min(size, m_asset->GetSize() - size_t(offset)), size_t(offset));
    }
    size_t size() const override { return m_asset->GetSize(); }

private:
    std::shared_ptr<PXR_NS::ArAsset> m_asset;
};

// The channel names in the OpenEXR header of the asset at an Ar-resolved path
// (the header only, no pixels), in the current resolver context. Nothing when
// OpenImageIO cannot read the header.
inline std::optional<std::vector<std::string>> ExrChannelNames(std::string const& resolvedPath)
{
    auto asset = PXR_NS::ArGetResolver().OpenAsset(PXR_NS::ArResolvedPath(resolvedPath));
    if (!asset) return std::nullopt;
    ArAssetProxy proxy(std::move(asset));
    auto input = OIIO::ImageInput::open("hio.exr", nullptr, &proxy);
    if (!input || std::strcmp(input->format_name(), "openexr") != 0) {
        (void)OIIO::geterror();
        return std::nullopt;
    }
    std::vector<std::string> names = input->spec().channelnames;
    input->close();
    return names;
}

// The slot Hio's OpenEXR reader places a channel at, by its name as nanoexr
// matches it (strIsComponent: the part after the last dot, one letter or the
// whole word, ignoring case): red 0, green 1, blue 2, alpha 3, and Y at 0 when
// no channel before it took red. -1 for a channel it does not read.
inline int ExrSlotOfName(std::string name, bool redTaken)
{
    if (const size_t dot = name.rfind('.'); dot != std::string::npos) name.erase(0, dot + 1);
    const std::string lower = PXR_NS::TfStringToLowerAscii(name);
    auto is = [&](char const* component) {
        return lower.size() == 1 ? lower[0] == component[0] : lower == component;
    };
    if (is("red") || (!redTaken && is("y"))) return 0;
    if (is("green")) return 1;
    if (is("blue")) return 2;
    if (is("alpha")) return 3;
    return -1;
}

// The decoded image of a four-slot OpenEXR read: how many channels it has and
// the slot each one is copied from (-1: zero).
struct ExrLayout {
    int channels = 0;
    std::array<int, 4> slots = {0, 1, 2, 3};
};

// The decoded layout of an OpenEXR file of `channels` channels. Alpha never
// lands in a colour channel:
// - Without the file's channel names: its `channels` first slots, the layout
//   Hio itself gives a read of that many components (Hio's fill, so an R+G+A
//   file reads as R, G and a copy of G, without alpha).
// - With an alpha channel: a lone alpha stays one channel; alpha and one
//   other channel are grey and alpha (Y+A, and R+A; an unread channel is a
//   zero grey); with more channels the image is RGBA, a colour channel the
//   file lacks being zero (R+G+A is R, G, 0, A).
// - Without alpha: the slots its channels were placed at, in slot order (Y,
//   R+G, RGB), then the unused slots for channels Hio does not read.
inline ExrLayout ExrLayoutOf(int channels, std::optional<std::vector<std::string>> const& names)
{
    ExrLayout layout;
    layout.channels = channels;
    if (!names) return layout;
    // nanoexr places channels in the file's order, which OpenEXR sorts by name.
    std::vector<std::string> sorted = *names;
    std::sort(sorted.begin(), sorted.end());
    std::array<bool, 4> placed = {false, false, false, false};
    for (std::string const& name : sorted)
        if (const int slot = ExrSlotOfName(name, placed[0]); slot >= 0) placed[size_t(slot)] = true;
    if (placed[3]) {
        if (channels == 1) {
            layout.slots = {3, 0, 1, 2};
        } else if (channels == 2) {
            const int grey = placed[0] ? 0 : placed[1] ? 1 : placed[2] ? 2 : -1;
            layout.slots = {grey, 3, 1, 2};
        } else {
            layout.channels = 4;
            for (int slot = 0; slot < 3; ++slot) layout.slots[size_t(slot)] = placed[size_t(slot)] ? slot : -1;
            layout.slots[3] = 3;
        }
        return layout;
    }
    int n = 0;
    for (int slot = 0; slot < 4; ++slot)
        if (placed[size_t(slot)]) layout.slots[size_t(n++)] = slot;
    for (int slot = 0; slot < 4 && n < 4; ++slot)
        if (!placed[size_t(slot)]) layout.slots[size_t(n++)] = slot;
    return layout;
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
        if (width <= 0 || height <= 0 || HioIsCompressed(format)) return std::nullopt;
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
        const size_t pixelCount = size_t(width) * size_t(height);
        // Hio's OpenEXR reader places each channel at the slot its name gives
        // (R, G, B, A; Y as red) even when fewer components are requested, so
        // a read in the file's own layout writes the alpha of a Y+A or R+G+A
        // file past its pixel, and for the last pixel past the reader's
        // buffer. Four slots of the file's component type hold every named
        // channel (a missing green or blue is a copy of the channel to its
        // left, a missing alpha is one); the file's channels are then copied
        // out by the names in its header (ExrLayoutOf). Hio's other readers copy
        // only their own layout and refuse any other, so they read in it.
        const bool fourSlots = hio_detail::ReadByOpenExr(resolvedPath);
        const size_t readPixelBytes = fourSlots ? type.size() * 4 : pixelBytes;
        std::vector<unsigned char> pixels(pixelCount * readPixelBytes);
        HioImage::StorageSpec storage;
        storage.width = width;
        storage.height = height;
        storage.depth = 1;
        storage.format = fourSlots ? HioGetFormat(4, HioGetHioType(format), /*isSRGB=*/false) : format;
        storage.flipped = false;  // the first row is the image's top, as in a file
        storage.data = pixels.data();
        if (storage.format == HioFormatInvalid || HioGetDataSizeOfFormat(storage.format) != readPixelBytes ||
            !image->Read(storage))
            return std::nullopt;
        int outChannels = channels;
        if (fourSlots) {
            const size_t component = type.size();
            const hio_detail::ExrLayout layout =
                hio_detail::ExrLayoutOf(channels, hio_detail::ExrChannelNames(resolvedPath));
            outChannels = layout.channels;
            const size_t outPixelBytes = component * size_t(outChannels);
            std::vector<unsigned char> packed(pixelCount * outPixelBytes, 0);
            for (size_t p = 0; p < pixelCount; ++p)
                for (int c = 0; c < outChannels; ++c)
                    if (const int slot = layout.slots[size_t(c)]; slot >= 0)
                        std::memcpy(&packed[p * outPixelBytes + size_t(c) * component],
                                    &pixels[p * readPixelBytes + size_t(slot) * component], component);
            pixels = std::move(packed);
        }

        OIIO::ImageSpec spec(width, height, outChannels, type);
        spec.alpha_channel = outChannels == 4 ? 3 : outChannels == 2 ? 1 : -1;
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
