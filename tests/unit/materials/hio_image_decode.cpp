// Which images OpenUSD's HioImage may read (material/materialx/hio_image.h):
// OpenImageIO alone decodes the formats it has a reader for, by the name and by
// the content of the image; the rest still loads through Hio. The images come
// out of .usdz packages and from a resolver that serves them from memory. A Hio
// plugin of this test claims those formats too and counts what reaches Hio.
// CPU only.
#include "material/materialx/resolved_resource.h"

#include <OpenImageIO/filesystem.h>
#include <OpenImageIO/imageio.h>

#include <cstdio>
#include <string>

#ifdef PRISM_USD_HAVE_HIO
#include "material/materialx/light_texture_file.h"

#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/diagnosticMgr.h>
#include <pxr/base/tf/type.h>
#include <pxr/imaging/hio/image.h>
#include <pxr/usd/ar/defineResolver.h>
#include <pxr/usd/ar/inMemoryAsset.h>
#include <pxr/usd/ar/writableAsset.h>
#include <pxr/usd/sdf/zipFile.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

// Serves "served:" assets from memory.
class PrismServedResolver final : public ArResolver {
public:
    static inline std::map<std::string, std::string> assets;

protected:
    std::string _CreateIdentifier(std::string const &path, ArResolvedPath const &) const override { return path; }
    std::string _CreateIdentifierForNewAsset(std::string const &path, ArResolvedPath const &) const override
    {
        return path;
    }
    ArResolvedPath _Resolve(std::string const &path) const override { return ArResolvedPath(path); }
    ArResolvedPath _ResolveForNewAsset(std::string const &path) const override { return ArResolvedPath(path); }
    std::shared_ptr<ArAsset> _OpenAsset(ArResolvedPath const &path) const override
    {
        const auto found = assets.find(path.GetPathString());
        if (found == assets.end()) return nullptr;
        auto bytes = std::make_shared<std::string>(found->second);
        return ArInMemoryAsset::FromBuffer(std::shared_ptr<char const>(bytes, bytes->data()), bytes->size());
    }
    std::shared_ptr<ArWritableAsset> _OpenAssetForWrite(ArResolvedPath const &, WriteMode) const override
    {
        return nullptr;
    }
};
AR_DEFINE_RESOLVER(PrismServedResolver, ArResolver);

// Reads every asset as raw pixels: 3 x 2, in the format its extension names
// (raw8: RGB, raw16: RGB, rawhalf: RGBA, rawgrey: grey and alpha, memtex: RGBA),
// else RGB8.
class PrismCountingImage final : public HioImage {
public:
    static inline std::atomic<int> opened{0};
    static constexpr int kWidth = 3, kHeight = 2;

    static HioFormat FormatOf(std::string const &path)
    {
        const std::string extension = ArGetResolver().GetExtension(path);
        return extension == "raw16" ? HioFormatUInt16Vec3 : extension == "rawhalf" ? HioFormatFloat16Vec4
            : extension == "rawgrey" ? HioFormatUNorm8Vec2
            : extension == "memtex" ? HioFormatUNorm8Vec4 : HioFormatUNorm8Vec3;
    }
    bool Read(StorageSpec const &storage) override
    {
        const auto asset = ArGetResolver().OpenAsset(ArResolvedPath(_path));
        const size_t size = HioGetDataSizeOfFormat(GetFormat()) * kWidth * kHeight;
        return asset && storage.format == GetFormat() && asset->Read(storage.data, size, 0) == size;
    }
    bool ReadCropped(int, int, int, int, StorageSpec const &) override { return false; }
    bool Write(StorageSpec const &, VtDictionary const &) override { return false; }
    std::string const &GetFilename() const override { return _path; }
    int GetWidth() const override { return kWidth; }
    int GetHeight() const override { return kHeight; }
    HioFormat GetFormat() const override { return FormatOf(_path); }
    int GetBytesPerPixel() const override { return int(HioGetDataSizeOfFormat(GetFormat())); }
    int GetNumMipLevels() const override { return 1; }
    bool IsColorSpaceSRGB() const override { return GetFormat() == HioFormatUNorm8Vec3; }
    bool GetMetadata(TfToken const &, VtValue *) const override { return false; }
    bool GetSamplerMetadata(HioAddressDimension, HioAddressMode *) const override { return false; }

protected:
    bool _OpenForReading(std::string const &path, int, int, SourceColorSpace, bool) override
    {
        ++opened;
        _path = path;
        return true;
    }
    bool _OpenForWriting(std::string const &) override { return false; }

private:
    std::string _path;
};

TF_REGISTRY_FUNCTION(TfType)
{
    TfType::Define<PrismCountingImage, TfType::Bases<HioImage>>().SetFactory<HioImageFactory<PrismCountingImage>>();
}

PXR_NAMESPACE_CLOSE_SCOPE

namespace {

using PXR_NS::PrismCountingImage;
namespace fs = std::filesystem;

int failures = 0;

void check(bool condition, std::string const &message)
{
    if (condition) return;
    std::fprintf(stderr, "FAIL: %s\n", message.c_str());
    ++failures;
}

std::string ReadBytes(fs::path const &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void WriteBytes(fs::path const &path, std::string const &bytes)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), std::streamsize(bytes.size()));
}

// Before the first use of the resolver and of Hio, which collect their plugins
// then. The highest precedence: Hio would take this reader before its own.
void RegisterPlugins(fs::path const &folder)
{
    fs::create_directories(folder);
    WriteBytes(folder / "plugInfo.json", R"({"Plugins": [{"Name": "prismImageReaderTest", "Type": "resource",
        "Root": ".", "ResourcePath": ".", "Info": {"Types": {
            "PrismServedResolver": {"bases": ["ArResolver"], "uriSchemes": ["served"]},
            "PrismCountingImage": {"bases": ["HioImage"], "precedence": 1000, "imageTypes": [
                "png", "exr", "jpg", "jpeg", "tif", "tiff", "bmp", "tga", "hdr", "webp",
                "raw8", "raw16", "rawhalf", "rawgrey", "memtex"]}}}}]})");
    PXR_NS::PlugRegistry::GetInstance().RegisterPlugins(folder.generic_string());
}

// An image file OpenImageIO writes, as its bytes.
std::string Encode(fs::path const &folder, std::string const &extension)
{
    const std::string path = (folder / ("source." + extension)).string();
    const OIIO::ImageSpec spec(32, 32, 3, extension == "exr" || extension == "hdr" ? OIIO::TypeDesc::FLOAT
                                                                                    : OIIO::TypeDesc::UINT8);
    std::vector<float> pixels(size_t(32) * 32 * 3);
    for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = float(i % 97) / 97.0f;
    auto writer = OIIO::ImageOutput::create(path);
    const bool written = writer && writer->open(path, spec) &&
        writer->write_image(OIIO::TypeDesc::FLOAT, pixels.data()) && writer->close();
    check(written, "cannot write a ." + extension + " image: " + OIIO::geterror());
    return ReadBytes(path);
}

// The asset as a member of a package and as the resolver serves it: how the
// USD loaders reach an image that is not a file.
void ForEachPlace(fs::path const &folder, std::string const &name, std::string const &bytes,
                  std::function<void(std::string const &path, std::string const &label)> const &visit)
{
    const std::string served = "served:/" + name;
    PXR_NS::PrismServedResolver::assets[served] = bytes;
    visit(served, name + " from the resolver");

    const fs::path file = folder / name, package = folder / (name + ".usdz");
    WriteBytes(file, bytes);
    auto zip = PXR_NS::SdfZipFileWriter::CreateNew(package.string());
    const bool added = !zip.AddFile(file.string(), name).empty() && zip.Save();
    check(added, name + ": cannot write the package");
    if (added) visit(package.string() + "[" + name + "]", name + " in a package");
}

std::shared_ptr<const prism::materialx::ResolvedMaterialResource> Prepare(fs::path const &cache,
                                                                          std::string const &path)
{
    return prism::materialx::PrepareMaterialResource(PXR_NS::ArResolvedPath(path), PXR_NS::ArResolverContext(), "1",
                                                     cache, fs::path(path).extension().string()).resource;
}

// OpenImageIO's own: published as it is, never opened by Hio. `readable`: OpenImageIO opens it.
void NotForHio(fs::path const &folder, std::string const &name, std::string const &bytes, bool readable)
{
    ForEachPlace(folder, name, bytes, [&](std::string const &path, std::string const &label) {
        PrismCountingImage::opened = 0;
        const auto resource = Prepare(folder / "cache", path);
        check(resource && ReadBytes(resource->path) == bytes, label + ": not published as it is");
        check(resource && resource->unreadable != readable,
              label + (readable ? ": marked unreadable" : ": not marked unreadable"));
        // The colour space probe and the decoder themselves, whatever OpenImageIO said before.
        check(!prism::materialx::HioAutoColorSpaceIsSrgb(path), label + ": Hio decided its colour space");
        check(!prism::materialx::DecodeWithHio(path), label + ": Hio decoded it");
        check(PrismCountingImage::opened == 0, label + ": it reached Hio");
    });
}

// A format only Hio knows: published as the image Hio decodes.
void ThroughHio(fs::path const &folder, std::string const &extension, std::string const &bytes, OIIO::TypeDesc type,
                int channels, bool srgb)
{
    ForEachPlace(folder, "pixels." + extension, bytes, [&](std::string const &path, std::string const &label) {
        PrismCountingImage::opened = 0;
        const auto resource = Prepare(folder / "cache", path);
        check(resource && !resource->unreadable, label + ": not decoded");
        check(PrismCountingImage::opened == 1, label + ": not read through Hio once");
        check(prism::materialx::HioAutoColorSpaceIsSrgb(path) == srgb, label + ": colour space");
        if (!resource) return;
        // As stored: OpenImageIO would multiply the straight alpha of a PNG in.
        OIIO::ImageSpec config;
        config.attribute("oiio:UnassociatedAlpha", 1);
        auto input = OIIO::ImageInput::open(prism::Utf8(resource->path), &config);
        check(bool(input), label + ": the decoded image cannot be read: " + OIIO::geterror());
        if (!input) return;
        const OIIO::ImageSpec &spec = input->spec();
        check(spec.width == PrismCountingImage::kWidth && spec.height == PrismCountingImage::kHeight &&
                  spec.nchannels == channels && spec.format == type,
              label + ": size, channels or component type");
        std::string pixels(size_t(spec.image_bytes()), '\0');
        check(pixels.size() == bytes.size() && input->read_image(0, 0, 0, channels, type, pixels.data()) &&
                  pixels == bytes,
              label + ": the pixels changed");
    });
}

// What the light loaders warn of a packaged or served texture: nothing, or one
// line that names the asset and neither its copy nor a placeholder.
void LightTexture(fs::path const &folder, std::string const &name, std::string const &bytes, bool warned)
{
    struct Warnings final : PXR_NS::TfDiagnosticMgr::Delegate {
        std::vector<std::string> texts;
        Warnings() { PXR_NS::TfDiagnosticMgr::GetInstance().AddDelegate(this); }
        ~Warnings() override { PXR_NS::TfDiagnosticMgr::GetInstance().RemoveDelegate(this); }
        void IssueError(PXR_NS::TfError const &) override {}
        void IssueFatalError(PXR_NS::TfCallContext const &, std::string const &) override {}
        void IssueStatus(PXR_NS::TfStatus const &) override {}
        void IssueWarning(PXR_NS::TfWarning const &warning) override { texts.push_back(warning.GetCommentary()); }
    };
    ForEachPlace(folder, name, bytes, [&](std::string const &path, std::string const &label) {
        Warnings warnings;
        const std::string copy = prism::materialx::ResolveLightTextureFile(PXR_NS::SdfAssetPath(path, path), {});
        check(!copy.empty() && ReadBytes(prism::Utf8Path(copy)) == bytes, label + ": no copy of the light texture");
        check(warnings.texts.size() == size_t(warned), label + ": " + std::to_string(warnings.texts.size()) +
                                                           " warnings about the light texture");
        for (std::string const &text : warnings.texts)
            check(text.find(path) != std::string::npos && text.find(copy) == std::string::npos &&
                      text.find("resource.") == std::string::npos,
                  label + ": the warning names another file: " + text);
    });
}

// A 64 x 64 AVIF image of one colour (220, 30, 20).
constexpr unsigned char kAvif[] = {
    0x00, 0x00, 0x00, 0x20, 0x66, 0x74, 0x79, 0x70, 0x61, 0x76, 0x69, 0x66, 0x00, 0x00, 0x00, 0x00, 0x4d, 0x69, 0x50,
    0x72, 0x61, 0x76, 0x69, 0x66, 0x6d, 0x69, 0x61, 0x66, 0x6d, 0x69, 0x66, 0x31, 0x00, 0x00, 0x01, 0x21, 0x6d, 0x65,
    0x74, 0x61, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0x68, 0x64, 0x6c, 0x72, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x70, 0x69, 0x63, 0x74, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x24, 0x64, 0x69, 0x6e, 0x66, 0x00, 0x00, 0x00, 0x1c, 0x64, 0x72, 0x65, 0x66, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x0c, 0x75, 0x72, 0x6c, 0x20, 0x00, 0x00, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x0e, 0x70, 0x69, 0x74, 0x6d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x23, 0x69, 0x69,
    0x6e, 0x66, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x15, 0x69, 0x6e, 0x66, 0x65, 0x02, 0x00, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x00, 0x61, 0x76, 0x30, 0x31, 0x00, 0x00, 0x00, 0x00, 0x81, 0x69, 0x70, 0x72, 0x70, 0x00,
    0x00, 0x00, 0x60, 0x69, 0x70, 0x63, 0x6f, 0x00, 0x00, 0x00, 0x13, 0x63, 0x6f, 0x6c, 0x72, 0x6e, 0x63, 0x6c, 0x78,
    0x00, 0x02, 0x00, 0x02, 0x00, 0x06, 0x80, 0x00, 0x00, 0x00, 0x0c, 0x63, 0x6c, 0x6c, 0x69, 0x00, 0xcb, 0x00, 0x40,
    0x00, 0x00, 0x00, 0x14, 0x69, 0x73, 0x70, 0x65, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
    0x40, 0x00, 0x00, 0x00, 0x09, 0x69, 0x72, 0x6f, 0x74, 0x00, 0x00, 0x00, 0x00, 0x10, 0x70, 0x69, 0x78, 0x69, 0x00,
    0x00, 0x00, 0x00, 0x03, 0x08, 0x08, 0x08, 0x00, 0x00, 0x00, 0x0c, 0x61, 0x76, 0x31, 0x43, 0x81, 0x00, 0x0c, 0x00,
    0x00, 0x00, 0x00, 0x19, 0x69, 0x70, 0x6d, 0x61, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x06,
    0x81, 0x02, 0x03, 0x05, 0x86, 0x84, 0x00, 0x00, 0x00, 0x1e, 0x69, 0x6c, 0x6f, 0x63, 0x00, 0x00, 0x00, 0x00, 0x44,
    0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x01, 0x51, 0x00, 0x00, 0x00, 0x2a, 0x00, 0x00,
    0x00, 0x01, 0x6d, 0x64, 0x61, 0x74, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3a, 0x12, 0x00, 0x0a, 0x0d, 0x00,
    0x00, 0x00, 0x02, 0xaf, 0xff, 0x9f, 0xff, 0x02, 0x04, 0x04, 0x0d, 0x08, 0x32, 0x17, 0x10, 0x01, 0x92, 0x00, 0x08,
    0x20, 0x82, 0x20, 0xb4, 0x55, 0x54, 0xfc, 0x34, 0x92, 0x55, 0x85, 0xce, 0x8d, 0xcf, 0x84, 0x17, 0xb0, 0x50,
};

// OpenUSD's own AVIF reader, where this OpenUSD has it and OpenImageIO has none.
void Avif(fs::path const &folder)
{
    if (!PXR_NS::HioImage::IsSupportedImageFile("image.avif") ||
        prism::materialx::hio_detail::OpenImageIOReadsExtension("avif")) {
        std::printf("no AVIF check: OpenUSD has no reader for it, or OpenImageIO has one\n");
        return;
    }
    const std::string bytes(reinterpret_cast<char const *>(kAvif), sizeof(kAvif));
    ForEachPlace(folder, "image.avif", bytes, [&](std::string const &path, std::string const &label) {
        const auto resource = Prepare(folder / "cache", path);
        check(resource && !resource->unreadable, label + ": not decoded");
        auto input = resource ? OIIO::ImageInput::open(prism::Utf8(resource->path)) : nullptr;
        check(input && input->spec().width == 64 && input->spec().height == 64, label + ": size");
    });
}

} // namespace
#endif

int main()
{
#ifndef PRISM_USD_HAVE_HIO
    std::printf("hio image decode: no Hio in this build\n");
    return 77;
#else
    const fs::path folder = fs::temp_directory_path() /
        ("prism_hio_image_decode_test_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(folder);
    RegisterPlugins(folder / "plugin");

    for (std::string const extension : {"png", "exr", "jpg", "tif", "bmp", "webp"}) {
        const std::string good = Encode(folder, extension);
        NotForHio(folder, "good." + extension, good, true);
        NotForHio(folder, "cut." + extension, good.substr(0, 12), false);
    }
    // The header's fields overwritten, the signature kept.
    for (std::string const extension : {"png", "exr"}) {
        std::string garbled = Encode(folder, extension);
        garbled.replace(8, 24, 24, '\xff');
        NotForHio(folder, "garbled." + extension, garbled, false);
        // Under a name only Hio knows, and one nothing knows: the content decides.
        NotForHio(folder, "garbled_" + extension + ".raw8", garbled, false);
        NotForHio(folder, "garbled_" + extension + ".unknown", garbled, false);
    }
    // Something else under a name OpenImageIO knows.
    NotForHio(folder, "text.PNG", "not an image", false);
    if (!prism::materialx::hio_detail::OpenImageIOReadsFormat("gif"))
        NotForHio(folder, "gif.png", std::string("GIF89a\x01\0\x01\0\0\0\0;", 14), false);

    auto raw = [](size_t size) {
        std::string bytes(size, '\0');
        for (size_t i = 0; i < size; ++i) bytes[i] = char(17 + 5 * i);
        return bytes;
    };
    ThroughHio(folder, "raw8", raw(3 * 2 * 3), OIIO::TypeDesc::UINT8, 3, true);
    ThroughHio(folder, "raw16", raw(3 * 2 * 3 * 2), OIIO::TypeDesc::UINT16, 3, false);
    ThroughHio(folder, "rawgrey", raw(3 * 2 * 2), OIIO::TypeDesc::UINT8, 2, false);
    // Pixels that start as a JPEG file does.
    std::string pink = raw(3 * 2 * 4);
    pink.replace(0, 4, "\xff\xd8\xff\xe0");
    ThroughHio(folder, "memtex", pink, OIIO::TypeDesc::UINT8, 4, false);
    ThroughHio(folder, "rawhalf", raw(3 * 2 * 4 * 2), OIIO::TypeDesc::HALF, 4, false);
    Avif(folder);

    // OpenImageIO reads FITS from files only: the copy opens, the bytes do not.
    const std::string fits = Encode(folder, "fits"), exr = Encode(folder, "exr");
    LightTexture(folder, "light.fits", fits, false);
    LightTexture(folder, "cut_light.fits", fits.substr(0, 40), true);
    LightTexture(folder, "light.exr", exr, false);
    LightTexture(folder, "cut_light.exr", exr.substr(0, 24), true);

    std::error_code error;
    fs::remove_all(folder, error);
    if (failures) {
        std::fprintf(stderr, "hio image decode: %d failures\n", failures);
        return 1;
    }
    std::printf("hio image decode: ok\n");
    return 0;
#endif
}
