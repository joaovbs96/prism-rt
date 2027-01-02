// GPU texture copies (src/texture/gpu_file.h, src/texture/gpu_prepared.h):
// a texture prepared without a GPU device gets no copy until its first GPU
// use, which makes it from the prepared .tx.exr bit-identical to the copy a
// GPU cold start writes from the decode; copies count against the disk
// budget, and copies of an older version are written again.
#include "core/resource_limits.h"
#include "texture/gpu_file.h"
#include "texture/gpu_prepared.h"
#include "texture/texture_service.h"

#include <OpenImageIO/imagebuf.h>
#include <OpenImageIO/imageio.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

int failures = 0;
void check(bool condition, std::string const &message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

std::vector<char> bytes(fs::path const &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::shared_ptr<prism::TextureService> serviceAt(fs::path const &root, double gib = 20.0)
{
    prism::TextureServiceOptions options;
    options.cacheDirectory = root;
    options.diskBudgetBytes = prism::TextureArtifactBudgetBytes(prism::PersistentDiskBudgetBytes(gib));
    return prism::TextureService::Create(options);
}

struct Case {
    std::string file;
    OIIO::TypeDesc type;
    int width, height, channels;
    std::vector<std::string> names; // empty: the format's defaults
    prism::TexturePrepareOptions options;
    prism::gpu_texture::Component component;
    // Texel value of channel c at index i, in [0, 1] (scaled by `scale`).
    float scale = 1.0f;
    bool multiplesOf257 = false;
};

void writeSource(fs::path const &path, Case const &c)
{
    OIIO::ImageSpec spec(c.width, c.height, c.channels, c.type);
    if (!c.names.empty()) spec.channelnames = c.names;
    if (c.channels == 4) spec.alpha_channel = 3;
    std::mt19937 random(uint32_t(c.width * 131 + c.channels));
    std::uniform_real_distribution<float> noise(0.0f, 1.0f);
    std::vector<float> texels(size_t(c.width) * c.height * c.channels);
    for (size_t i = 0; i < texels.size(); ++i) {
        const size_t p = i / size_t(c.channels);
        // Smooth gradients with noise in one channel: compressible and not.
        float v = i % size_t(c.channels) == 0 ? noise(random)
                                              : float(p % size_t(c.width)) / float(std::max(1, c.width - 1));
        if (c.multiplesOf257) v = std::round(v * 255.0f) / 255.0f;
        texels[i] = v * c.scale;
    }
    OIIO::ImageBuf image(spec);
    if (!image.set_pixels(OIIO::ROI(0, c.width, 0, c.height, 0, 1, 0, c.channels), OIIO::TypeDesc::FLOAT,
                          texels.data()) ||
        !image.write(path.string()))
        throw std::runtime_error("cannot write " + path.string());
}

} // namespace

int main()
{
    using prism::gpu_texture::Component;
    const fs::path base = fs::temp_directory_path() / "prism-texture-gpu-copies-test";
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base / "sources");
    try {
        prism::TexturePrepareOptions plain;
        prism::TexturePrepareOptions gamma;
        gamma.gamma = 2.2f;
        // Decoded sRGB texels: the codes of 8-bit images with three or four
        // channels, else half floats, from the decode and the .tx.exr alike.
        const prism::TexturePrepareOptions srgb = prism::MdlTexturePrepareOptions(2.2f);
        const prism::TexturePrepareOptions cutout = prism::MdlTexturePrepareOptions(1.0f, true);
        const prism::TexturePrepareOptions srgbCutout = prism::MdlTexturePrepareOptions(2.2f, true);
        const std::vector<Case> cases = {
            {"rgb8.png", OIIO::TypeDesc::UINT8, 37, 23, 3, {}, plain, Component::Unorm8},
            {"rgba8_frames.png", OIIO::TypeDesc::UINT8, 600, 500, 4, {}, plain, Component::Unorm8},
            {"ya8.png", OIIO::TypeDesc::UINT8, 33, 17, 2, {}, plain, Component::Unorm8},
            {"gray16_8bit.png", OIIO::TypeDesc::UINT16, 41, 29, 1, {}, plain, Component::Unorm8, 1.0f, true},
            {"rgb16.png", OIIO::TypeDesc::UINT16, 45, 31, 3, {}, plain, Component::Unorm16},
            {"rgba_half.exr", OIIO::TypeDesc::HALF, 50, 21, 4, {}, plain, Component::Float16, 4.0f},
            {"rgb_float.exr", OIIO::TypeDesc::FLOAT, 64, 30, 3, {}, plain, Component::Float32, 20.0f},
            {"rgb8_gamma.png", OIIO::TypeDesc::UINT8, 39, 27, 3, {}, gamma, Component::Float32},
            {"named_half.exr", OIIO::TypeDesc::HALF, 19, 13, 3, {"Z", "M", "C"}, plain, Component::Float16},
            {"rgb8_srgb.png", OIIO::TypeDesc::UINT8, 35, 26, 3, {}, srgb, Component::Srgb8},
            {"rgba8_srgb.png", OIIO::TypeDesc::UINT8, 31, 22, 4, {}, srgb, Component::Srgb8},
            {"rgba8_srgb_large.png", OIIO::TypeDesc::UINT8, 500, 400, 4, {}, srgb, Component::Srgb8},
            {"rgb16_8bit_srgb.png", OIIO::TypeDesc::UINT16, 43, 24, 3, {}, srgb, Component::Srgb8, 1.0f, true},
            {"gray8_srgb.png", OIIO::TypeDesc::UINT8, 28, 34, 1, {}, srgb, Component::Float16},
            {"ya8_srgb.png", OIIO::TypeDesc::UINT8, 27, 36, 2, {}, srgb, Component::Float16},
            {"rgb16_srgb.png", OIIO::TypeDesc::UINT16, 29, 19, 3, {}, srgb, Component::Float16},
            {"rgba8_cutout.png", OIIO::TypeDesc::UINT8, 40, 25, 4, {}, cutout, Component::Unorm8},
            {"rgba8_srgb_cutout.png", OIIO::TypeDesc::UINT8, 30, 23, 4, {}, srgbCutout, Component::Srgb8},
        };
        for (Case const &c : cases) writeSource(base / "sources" / c.file, c);

        // A: textures prepared without a GPU device (a CPU render), then used
        // by one. B: prepared for a GPU device from the start.
        auto lazy = serviceAt(base / "lazy");
        auto eager = serviceAt(base / "eager");
        for (Case const &c : cases) {
            const fs::path source = base / "sources" / c.file;
            prism::TextureService::RequestGpuCopies(false);
            auto resource = lazy->prepare(source, c.options);
            (void)resource->preparedPath(); // the .tx.exr written
            check(!fs::exists(resource->gpuCopyPath()), c.file + ": a GPU copy was written without a GPU device");
            const uint64_t usageBefore = lazy->stats().diskUsageBytes;
            const uint64_t fromPreparedBefore = lazy->stats().gpuFilesFromPrepared;
            std::string error;
            const fs::path lazyCopy = lazy->gpuImage(*resource, &error);
            check(!lazyCopy.empty() && fs::exists(lazyCopy), c.file + ": no GPU copy on first use: " + error);
            if (lazyCopy.empty()) continue;
            check(lazy->stats().gpuFilesFromPrepared == fromPreparedBefore + 1,
                  c.file + ": the GPU copy did not come from the .tx.exr");
            check(lazy->stats().diskUsageBytes >= usageBefore + fs::file_size(lazyCopy),
                  c.file + ": the GPU copy written on first use was not counted against the budget");

            prism::TextureService::RequestGpuCopies(true);
            auto eagerResource = eager->prepare(source, c.options);
            check(fs::exists(eagerResource->gpuCopyPath()),
                  c.file + ": a GPU cold start did not write the GPU copy with the .tx.exr");
            prism::gpu_texture::Header header{};
            std::vector<uint8_t> payload, expected;
            check(prism::gpu_texture::Read(lazyCopy, &header, &payload, &error), c.file + ": " + error);
            check(prism::gpu_texture::Read(eagerResource->gpuCopyPath(), nullptr, &expected, &error),
                  c.file + ": " + error);
            check(header.component == c.component,
                  c.file + ": component " + std::to_string(int(header.component)));
            check(payload == expected, c.file + ": the copy from the .tx.exr differs from the decode's");
            check(bytes(lazyCopy) == bytes(eagerResource->gpuCopyPath()),
                  c.file + ": the copy files differ");
        }

        // A copy of the previous (uncompressed) version is written again.
        {
            prism::TextureService::RequestGpuCopies(false);
            const fs::path source = base / "sources" / cases[0].file;
            auto service = serviceAt(base / "legacy");
            auto resource = service->prepare(source, cases[0].options);
            (void)resource->preparedPath();
            prism::gpu_texture::Header old = prism::gpu_texture::MakeHeader(37, 23, 3, Component::Unorm8, 0, 0.0f, 0);
            old.version = 2;
            {
                std::ofstream file(resource->gpuCopyPath(), std::ios::binary | std::ios::trunc);
                file.write(reinterpret_cast<char const *>(&old), sizeof(old));
                const std::vector<char> zeros(size_t(old.payloadBytes));
                file.write(zeros.data(), std::streamsize(zeros.size()));
            }
            std::string error;
            check(!prism::gpu_texture::Read(resource->gpuCopyPath(), nullptr, nullptr, &error),
                  "a version 2 copy was accepted");
            const fs::path copy = service->gpuImage(*resource, &error);
            prism::gpu_texture::Header header{};
            check(!copy.empty() && prism::gpu_texture::Read(copy, &header, nullptr, &error) && header.version == 7,
                  "a version 2 copy was not written again: " + error);
        }

        // At GPU texture precision 16 an 8-bit UNORM copy with mip levels is
        // widened to a .u16.gpu sibling: level 0 exactly (257 * k), levels
        // filtered at 16 bits (one-texel 0/255 stripes: 0.5, which 8 bits
        // dither between 127/255 and 128/255). Other copies, and single-level ones, stay as
        // they are.
        {
            prism::TextureService::RequestGpuCopies(true);
            auto service = serviceAt(base / "sixteen");
            const fs::path stripes = base / "sources" / "stripes8.png";
            {
                OIIO::ImageSpec spec(64, 64, 1, OIIO::TypeDesc::UINT8);
                std::vector<uint8_t> texels(64 * 64);
                for (size_t i = 0; i < texels.size(); ++i) texels[i] = (i % 64) % 2 ? 255 : 0;
                OIIO::ImageBuf image(spec);
                image.set_pixels(OIIO::ROI(0, 64, 0, 64, 0, 1, 0, 1), OIIO::TypeDesc::UINT8, texels.data());
                check(image.write(stripes.string()), "cannot write the stripes");
            }
            auto resource = service->prepare(stripes, plain);
            std::string error;
            const fs::path eight = service->gpuImage(*resource, 8, &error);
            check(eight == resource->gpuCopyPath(), "precision 8 does not return the copy itself: " + error);
            const fs::path wide = service->gpuImage(*resource, 16, &error);
            check(!wide.empty() && wide.filename().string().ends_with(".u16.gpu"),
                  "precision 16 gives no 16-bit sibling: " + wide.string() + " " + error);
            prism::gpu_texture::Header h8{}, h16{};
            std::vector<uint8_t> p8, p16;
            check(prism::gpu_texture::Read(eight, &h8, &p8, &error), "8-bit copy: " + error);
            check(prism::gpu_texture::Read(wide, &h16, &p16, &error), "16-bit copy: " + error);
            check(h8.component == Component::Unorm8 && h16.component == Component::Unorm16 &&
                      h16.levelCount == h8.levelCount && h16.levelCount > 1,
                  "the 16-bit sibling has another layout");
            bool exact = true;
            for (size_t i = 0; i < 64 * 64; ++i) {
                uint16_t v = 0;
                std::memcpy(&v, p16.data() + h16.levels[0].offset + i * 2, 2);
                exact = exact && v == uint16_t(p8[h8.levels[0].offset + i] * 257u);
            }
            check(exact, "the 16-bit level 0 is not 257 times the 8-bit one");
            bool half = true;
            for (size_t i = 0; i < size_t(h16.levels[1].width) * h16.levels[1].height; ++i) {
                uint16_t v = 0;
                std::memcpy(&v, p16.data() + h16.levels[1].offset + i * 2, 2);
                half = half && (v == 32767 || v == 32768);
            }
            check(half, "the 16-bit level 1 of 0/255 stripes is not 0.5");
            const auto written = fs::last_write_time(wide);
            check(service->gpuImage(*resource, 16, &error) == wide && fs::last_write_time(wide) == written,
                  "the 16-bit sibling is not reused");
            // A copy of sRGB codes: the sibling holds the decoded colours as
            // half floats, with levels filtered from them.
            for (Case const &c : cases) {
                if (c.component != Component::Srgb8) continue;
                auto coded = service->prepare(base / "sources" / c.file, c.options);
                const fs::path halves = service->gpuImage(*coded, 16, &error);
                std::vector<float> texels(size_t(c.width) * c.height * c.channels);
                prism::gpu_texture::Header header{};
                std::vector<uint8_t> stored;
                check(!halves.empty() && halves != coded->gpuCopyPath() &&
                          prism::gpu_texture::Read(halves, &header, &stored, &error) &&
                          service->readPixels(*coded, 0, 0, c.width, c.height, 0, c.channels, texels.data()),
                      c.file + ": no sibling at precision 16: " + error);
                std::vector<uint8_t> level0(texels.size() * 2);
                prism::gpu_texture::EncodeExact(Component::Float16, texels.data(), texels.size(), level0.data(),
                                                uint32_t(c.channels));
                const bool weighted = c.options.alphaWeightedLevels;
                const auto chain = prism::gpu_texture::BuildMipChain(level0.data(), uint32_t(c.width), uint32_t(c.height),
                                                                     uint32_t(c.channels), Component::Float16, weighted);
                check(header.component == Component::Float16 &&
                          ((header.flags & prism::gpu_texture::kAlphaWeighted) != 0) == weighted && stored == chain,
                      c.file + ": the sibling is not the decoded colours as half floats");
                // The whole file is that of the image converted at once.
                uint32_t flags = 0;
                float peak = 0.0f;
                prism::gpu_texture::FloatStatistics(texels.data(), texels.size(), &flags, &peak);
                if (weighted) flags |= prism::gpu_texture::kAlphaWeighted;
                const fs::path whole = base / "whole.gpu";
                check(prism::gpu_texture::Write(whole,
                                                prism::gpu_texture::MakeHeader(uint32_t(c.width), uint32_t(c.height),
                                                                               uint32_t(c.channels), Component::Float16,
                                                                               flags, peak, 0),
                                                chain.data(), &error) &&
                          bytes(whole) == bytes(halves),
                      c.file + ": the sibling's file is not that of the whole image: " + error);
            }
            // Its statistics are those of all parts of the image: black but
            // for one texel of its last row (k/255 for 255, and not for 128).
            for (int code : {0, 128, 255}) {
                const fs::path spot = base / "sources" / ("spot" + std::to_string(code) + ".png");
                {
                    std::vector<uint8_t> texels(256 * 300 * 3, 0);
                    texels[(299 * 256 + 100) * 3] = uint8_t(code);
                    OIIO::ImageBuf image(OIIO::ImageSpec(256, 300, 3, OIIO::TypeDesc::UINT8));
                    image.set_pixels(OIIO::ROI(0, 256, 0, 300, 0, 1, 0, 3), OIIO::TypeDesc::UINT8, texels.data());
                    check(image.write(spot.string()), "cannot write the spot");
                }
                auto coded = service->prepare(spot, srgb);
                const fs::path halves = service->gpuImage(*coded, 16, &error);
                prism::gpu_texture::Header header{};
                check(!halves.empty() && prism::gpu_texture::Read(halves, &header, nullptr, &error) &&
                          header.component == Component::Float16 &&
                          header.flags == (code == 128 ? 0u : prism::gpu_texture::kQuantized8) &&
                          header.peak == prism::gpu_texture::Srgb8ToLinear(uint8_t(code)),
                      "a spot of " + std::to_string(code) + ": the sibling's statistics are not the image's: " + error);
            }
            // A half-float copy (decoded 16-bit sRGB) and a single-level one keep their own copy.
            auto decoded = service->prepare(base / "sources" / "rgb16_srgb.png", srgb);
            check(service->gpuImage(*decoded, 16, &error) == decoded->gpuCopyPath(),
                  "a half-float copy was widened");
            const fs::path dot = base / "sources" / "dot8.png";
            {
                OIIO::ImageBuf image(OIIO::ImageSpec(1, 1, 1, OIIO::TypeDesc::UINT8));
                const uint8_t texel = 200;
                image.set_pixels(OIIO::ROI(0, 1, 0, 1, 0, 1, 0, 1), OIIO::TypeDesc::UINT8, &texel);
                check(image.write(dot.string()), "cannot write the dot");
            }
            auto single = service->prepare(dot, plain);
            check(service->gpuImage(*single, 16, &error) == single->gpuCopyPath(),
                  "a single-level copy was widened");
            // A single texel of sRGB codes has no filtered level either: its codes stay.
            const fs::path colored = base / "sources" / "dot8_srgb.png";
            {
                OIIO::ImageBuf image(OIIO::ImageSpec(1, 1, 3, OIIO::TypeDesc::UINT8));
                const uint8_t texel[3] = {200, 3, 90};
                image.set_pixels(OIIO::ROI(0, 1, 0, 1, 0, 1, 0, 3), OIIO::TypeDesc::UINT8, texel);
                check(image.write(colored.string()), "cannot write the coloured dot");
            }
            auto codes = service->prepare(colored, srgb);
            prism::gpu_texture::Header header{};
            std::vector<uint8_t> stored;
            check(service->gpuImage(*codes, 16, &error) == codes->gpuCopyPath() &&
                      prism::gpu_texture::Read(codes->gpuCopyPath(), &header, &stored, &error) &&
                      header.component == Component::Srgb8 && header.levelCount == 1 &&
                      stored == std::vector<uint8_t>({200, 3, 90}),
                  "a single-level copy of sRGB codes was changed: " + error);
        }

        // Levels weighted by the alpha (a cutout's texture) and plain ones of
        // the same file, black where the alpha is 0: two textures, on disk too,
        // in the prepared file, its copy and the 16-bit sibling.
        {
            const fs::path leaf = base / "sources" / "leaf8.png";
            {
                OIIO::ImageSpec spec(64, 64, 4, OIIO::TypeDesc::UINT8);
                spec.channelnames = {"R", "G", "B", "A"};
                spec.alpha_channel = 3;
                spec.attribute("oiio:UnassociatedAlpha", 1);
                std::vector<uint8_t> texels(64 * 64 * 4, 0);
                for (size_t p = 0; p < 64 * 64; ++p)
                    if (p % 64 % 4 == 1 && p / 64 < 40) {
                        const uint8_t texel[4] = {60, 150, 40, 255};
                        std::memcpy(&texels[p * 4], texel, 4);
                    }
                OIIO::ImageBuf image(spec);
                image.set_pixels(OIIO::ROI(0, 64, 0, 64, 0, 1, 0, 4), OIIO::TypeDesc::UINT8, texels.data());
                check(image.write(leaf.string()), "cannot write the leaf");
            }
            const prism::TexturePrepareOptions unweighted = prism::MdlTexturePrepareOptions(1.0f);
            // The second service finds the files of the first.
            for (int run = 0; run < 2; ++run) {
                prism::TextureService::RequestGpuCopies(run == 0);
                auto service = serviceAt(base / "weighted");
                auto weighted = service->prepare(leaf, cutout), plainLeaf = service->prepare(leaf, unweighted);
                check(weighted->alphaWeighted() && !plainLeaf->alphaWeighted() &&
                          weighted->preparedPath() != plainLeaf->preparedPath() &&
                          weighted->gpuCopyPath() != plainLeaf->gpuCopyPath(),
                      "a cutout's texture and the plain one share their files");
                check(service->sourceIdentity(leaf, cutout) != service->sourceIdentity(leaf, unweighted),
                      "a cutout's texture and the plain one share their identity");
                // Texel (3, 3) of level 2, 16 x 16: a quarter of it is leaf.
                const float expected[4] = {60 / 255.0f, 150 / 255.0f, 40 / 255.0f, 0.25f};
                auto texel = [](fs::path const &path) {
                    std::vector<float> level(16 * 16 * 4);
                    auto in = OIIO::ImageInput::open(path.string());
                    check(in && in->read_image(0, 2, 0, 4, OIIO::TypeDesc::FLOAT, level.data()), "cannot read a level");
                    level.erase(level.begin(), level.begin() + (3 * 16 + 3) * 4);
                    return level;
                };
                const std::vector<float> w = texel(weighted->preparedPath()), p = texel(plainLeaf->preparedPath());
                for (int c = 0; c < 4; ++c) {
                    check(std::abs(w[c] - expected[c]) < 1e-5f, "a cutout's prepared level is not the leaf's colour");
                    check(std::abs(p[c] - expected[c] * (c < 3 ? 0.25f : 1.0f)) < 1e-5f, "a plain level is not the average");
                }
                for (int bits : {8, 16}) {
                    std::string error;
                    prism::gpu_texture::Header header{};
                    std::vector<uint8_t> payload;
                    const fs::path copy = service->gpuImage(*weighted, bits, &error);
                    check(!copy.empty() && prism::gpu_texture::Read(copy, &header, &payload, &error), "no copy: " + error);
                    if (payload.empty()) continue;
                    check(header.flags & prism::gpu_texture::kAlphaWeighted, "a cutout's copy is not marked");
                    bool leafColored = true;
                    for (uint32_t l = 1; l < header.levelCount; ++l)
                        for (size_t i = 0; i < size_t(header.levels[l].width) * header.levels[l].height * 4; ++i) {
                            if (i % 4 == 3) continue;
                            uint16_t v = 0;
                            std::memcpy(&v, payload.data() + header.levels[l].offset + i * (bits / 8), bits / 8);
                            leafColored = leafColored && std::abs(v / (bits == 8 ? 255.0f : 65535.0f) - expected[i % 4]) <= 2e-5f;
                        }
                    check(leafColored, "a level of a cutout's " + std::to_string(bits) + "-bit copy is not of the leaf's colour");
                }
            }
        }

        // Copies a cold preparation writes count against the budget too.
        {
            prism::TextureService::RequestGpuCopies(true);
            auto service = serviceAt(base / "budget");
            std::vector<std::shared_ptr<const prism::TextureResource>> held;
            for (Case const &c : cases) held.push_back(service->prepare(base / "sources" / c.file, c.options));
            uint64_t onDisk = 0, copies = 0;
            for (auto const &resource : held) {
                onDisk += fs::file_size(resource->preparedPath());
                copies += fs::file_size(resource->gpuCopyPath());
            }
            check(copies > 0 && service->stats().diskUsageBytes >= onDisk + copies,
                  "the budget estimate leaves out GPU copies: " + std::to_string(service->stats().diskUsageBytes) +
                      " < " + std::to_string(onDisk + copies));
        }
        prism::TextureService::RequestGpuCopies(false);
    } catch (std::exception const &e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        ++failures;
    }
    fs::remove_all(base, ec);
    if (failures) return 1;
    std::cout << "texture GPU copy tests passed\n";
    return 0;
}
