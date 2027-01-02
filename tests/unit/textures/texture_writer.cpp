// Prepared-texture writer: its mip chain (down to the first odd size, from
// which it averages by area instead) and file must match OIIO's
// make_texture, and a failed write must fail instead of hanging (see
// src/texture/texture_writer.h).

#include "texture/texture_writer.h"
#include "texture/gpu_file.h"
#include "texture/gpu_prepared.h"
#include "core/fingerprint_records.h"

#include <OpenImageIO/imagebuf.h>
#include <OpenImageIO/imagebufalgo.h>
#include <OpenImageIO/texture.h>
#include <tbb/parallel_for.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, std::string const &message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void setEnv(char const *name, char const *value)
{
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1); else unsetenv(name);
#endif
}

std::vector<float> randomImage(int width, int height, int channels, unsigned seed, bool quantized)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    std::vector<float> pixels(size_t(width) * height * channels);
    for (float &v : pixels) {
        v = unit(rng);
        if (quantized) v = float(int(v * 255.0f)) / 255.0f;
        else v *= 4.0f;
    }
    return pixels;
}

OIIO::ImageSpec textureSpec(int width, int height, int channels)
{
    OIIO::ImageSpec spec(width, height, channels, OIIO::TypeDesc::FLOAT);
    if (channels == 2 || channels == 4) spec.alpha_channel = channels - 1;
    spec.tile_width = spec.tile_height = 64;
    spec.attribute("compression", prism::texture_writer::PreparedCompression());
    spec.attribute("planarconfig", "contig");
    spec.attribute("wrapmodes", "black,black");
    spec.attribute("textureformat", "Plain Texture");
    spec.attribute("fovcot", float(width) / float(height));
    spec.attribute("openexr:roundingmode", 0);
    return spec;
}

// make_texture as TextureService called it before texture_writer.
bool makeTexture(std::vector<float> &pixels, int width, int height, int channels,
                 std::filesystem::path const &path)
{
    OIIO::ImageSpec spec(width, height, channels, OIIO::TypeDesc::FLOAT);
    if (channels == 2 || channels == 4) spec.alpha_channel = channels - 1;
    OIIO::ImageBuf image(spec);
    if (!image.set_pixels(OIIO::ROI(0, width, 0, height, 0, 1, 0, channels), OIIO::TypeDesc::FLOAT, pixels.data()))
        return false;
    OIIO::ImageSpec config;
    config.format = OIIO::TypeDesc::FLOAT;
    config.tile_width = config.tile_height = 64;
    config.attribute("maketx:resize", 0);
    config.attribute("maketx:forcefloat", 1);
    config.attribute("maketx:fileformatname", "openexr");
    config.attribute("maketx:nomipmap", 0);
    return OIIO::ImageBufAlgo::make_texture(OIIO::ImageBufAlgo::MakeTxTexture, image, path.string(), config);
}

std::vector<std::vector<float>> readLevels(std::filesystem::path const &path, OIIO::ImageSpec *top)
{
    std::vector<std::vector<float>> levels;
    auto input = OIIO::ImageInput::open(path.string());
    if (!input) return levels;
    if (top) *top = input->spec();
    for (int level = 0; input->seek_subimage(0, level); ++level) {
        OIIO::ImageSpec const &spec = input->spec();
        std::vector<float> pixels(size_t(spec.width) * spec.height * spec.nchannels);
        if (!input->read_image(0, level, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, pixels.data())) break;
        levels.push_back(std::move(pixels));
    }
    return levels;
}

void compareWithMakeTexture(std::filesystem::path const &dir, int width, int height, int channels, bool quantized)
{
    const std::string name = std::to_string(width) + "x" + std::to_string(height) + "x" + std::to_string(channels);
    std::vector<float> pixels = randomImage(width, height, channels, unsigned(width * 31 + height * 7 + channels), quantized);
    std::vector<float> copy = pixels;
    const auto reference = dir / ("make_" + name + ".exr");
    const auto written = dir / ("ours_" + name + ".exr");
    check(makeTexture(copy, width, height, channels, reference), name + ": make_texture failed: " + OIIO::geterror());
    std::vector<prism::texture_writer::Level> levels(1);
    levels[0] = {width, height, pixels};
    prism::texture_writer::BuildMipChain(levels, channels);
    std::string error;
    check(prism::texture_writer::WriteMipmappedExr(written, textureSpec(width, height, channels), levels, &error),
          name + ": write failed: " + error);
    OIIO::ImageSpec a, b;
    const auto expected = readLevels(reference, &a);
    const auto actual = readLevels(written, &b);
    check(!expected.empty() && expected.size() == actual.size(),
          name + ": level count " + std::to_string(expected.size()) + " vs " + std::to_string(actual.size()));
    check(levels.size() == expected.size(), name + ": built level count");
    // make_texture takes one bilinear sample per texel below a level of an odd
    // size (texture_mip_rounding.cpp checks those levels).
    auto odd = [](int size) { return size > 1 && size % 2 != 0; };
    size_t shared = 1;
    while (shared < levels.size() && !odd(levels[shared - 1].width) && !odd(levels[shared - 1].height)) ++shared;
    for (size_t l = 0; l < std::min({expected.size(), actual.size(), shared}); ++l) {
        check(expected[l].size() == actual[l].size(), name + ": level size " + std::to_string(l));
        if (expected[l].size() != actual[l].size()) continue;
        size_t differ = 0;
        for (size_t i = 0; i < expected[l].size(); ++i)
            if (std::memcmp(&expected[l][i], &actual[l][i], sizeof(float)) != 0) ++differ;
        check(differ == 0, name + ": level " + std::to_string(l) + " differs in " + std::to_string(differ) + " values");
    }
    // The file holds every level as built.
    for (size_t l = 0; l < std::min(levels.size(), actual.size()); ++l)
        check(actual[l].size() == levels[l].pixels.size() &&
                  std::memcmp(actual[l].data(), levels[l].pixels.data(), actual[l].size() * sizeof(float)) == 0,
              name + ": the file's level " + std::to_string(l) + " is not the one built");
    check(a.tile_width == b.tile_width && a.tile_height == b.tile_height, name + ": tile size");
    check(a.alpha_channel == b.alpha_channel, name + ": alpha channel");
    check(a.channelnames == b.channelnames, name + ": channel names");
    for (char const *attribute : {"wrapmodes", "textureformat", "openexr:roundingmode"})
        check(a.get_string_attribute(attribute) == b.get_string_attribute(attribute),
              name + ": attribute " + attribute + " '" + std::string(a.get_string_attribute(attribute)) +
              "' vs '" + std::string(b.get_string_attribute(attribute)) + "'");
    check(a.get_float_attribute("fovcot") == b.get_float_attribute("fovcot"), name + ": fovcot");

    if (shared < levels.size()) return;
    // The texture system's filtered lookups agree exactly.
    auto system = OIIO::TextureSystem::create(false);
    OIIO::TextureOpt options;
    options.mipmode = OIIO::TextureOpt::MipModeAniso;
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> unit(-0.25f, 1.25f), footprint(0.0f, 0.05f);
    size_t lookupsDiffer = 0;
    for (int i = 0; i < 2000; ++i) {
        const float s = unit(rng), t = unit(rng);
        const float dsdx = footprint(rng), dtdx = footprint(rng) * 0.3f, dsdy = footprint(rng) * 0.2f,
                    dtdy = footprint(rng);
        float ra[4]{}, rb[4]{};
        system->texture(OIIO::ustring(reference.string()), options, s, t, dsdx, dtdx, dsdy, dtdy, channels, ra);
        system->texture(OIIO::ustring(written.string()), options, s, t, dsdx, dtdx, dsdy, dtdy, channels, rb);
        if (std::memcmp(ra, rb, sizeof(float) * channels) != 0) ++lookupsDiffer;
    }
    check(lookupsDiffer == 0, name + ": " + std::to_string(lookupsDiffer) + " of 2000 lookups differ");
    OIIO::TextureSystem::destroy(system);
}

} // namespace

int main()
{
    const auto dir = std::filesystem::temp_directory_path() / "prism_texture_writer_test";
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
    std::filesystem::create_directories(dir);
    setEnv("PRISM_TEST_TEXTURE_WRITE_FAIL_AFTER", nullptr);

    // Even sizes (the 2x2 average), odd and one-texel-wide levels, channel
    // counts 1-4, quantized and float data.
    compareWithMakeTexture(dir, 256, 256, 3, true);
    compareWithMakeTexture(dir, 512, 128, 4, false);
    compareWithMakeTexture(dir, 300, 200, 1, true);
    compareWithMakeTexture(dir, 257, 129, 2, false);
    compareWithMakeTexture(dir, 1, 77, 3, false);
    compareWithMakeTexture(dir, 130, 1, 4, true);
    compareWithMakeTexture(dir, 1000, 750, 3, false);

    // A write that fails part way returns an error, quickly, instead of
    // hanging in OpenEXR's tile writer; many at once, as UDIM families do.
    std::atomic<bool> done{false};
    std::thread watchdog([&] {
        for (int i = 0; i < 1200 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (!done) {
            std::cerr << "FAIL: failing texture writes did not return within 60 s\n";
            std::fflush(stderr);
            std::_Exit(2);
        }
    });
    std::vector<prism::texture_writer::Level> levels(1);
    levels[0] = {1024, 1024, randomImage(1024, 1024, 4, 3, false)};
    prism::texture_writer::BuildMipChain(levels, 4);
    const OIIO::ImageSpec spec = textureSpec(1024, 1024, 4);
    for (char const *limit : {"0", "65536", "1048576", "4194304"}) {
        setEnv("PRISM_TEST_TEXTURE_WRITE_FAIL_AFTER", limit);
        std::atomic<int> failed{0}, succeeded{0};
        tbb::parallel_for(0, 32, [&](int i) {
            std::string error;
            const auto path = dir / ("fail_" + std::string(limit) + "_" + std::to_string(i) + ".exr");
            if (prism::texture_writer::WriteMipmappedExr(path, spec, levels, &error)) ++succeeded;
            else ++failed;
        });
        check(failed == 32 && succeeded == 0,
              std::string("injected failure after ") + limit + " bytes: " + std::to_string(failed) + " failed, " +
              std::to_string(succeeded) + " succeeded");
    }
    setEnv("PRISM_TEST_TEXTURE_WRITE_FAIL_AFTER", nullptr);
    // And concurrent successful writes, through the same OpenEXR pool.
    std::atomic<int> written{0};
    tbb::parallel_for(0, 32, [&](int i) {
        std::string error;
        if (prism::texture_writer::WriteMipmappedExr(dir / ("ok_" + std::to_string(i) + ".exr"), spec, levels, &error))
            ++written;
    });
    check(written == 32, "concurrent writes: " + std::to_string(written) + " of 32 succeeded");
    done = true;
    watchdog.join();

    // GPU-ready copies: a round trip, then a damaged payload and a cut file
    // are rejected.
    {
        std::vector<uint8_t> texels(97 * 33 * 3);
        for (size_t i = 0; i < texels.size(); ++i) texels[i] = uint8_t(i * 7);
        const auto path = dir / "copy.gpu";
        std::string error;
        const auto header = prism::gpu_texture::MakeHeader(97, 33, 3, prism::gpu_texture::Component::Unorm8, 0, 0.0f);
        check(prism::gpu_texture::Write(path, header, texels.data(), &error), "GPU copy write: " + error);
        prism::gpu_texture::Header read{};
        std::vector<uint8_t> payload;
        check(prism::gpu_texture::Read(path, &read, &payload, &error) && payload == texels &&
                  read.width == 97 && read.height == 33 && read.channels == 3,
              "GPU copy round trip: " + error);
        check(read.version == 7 && read.frameCount == 1 && read.fileBytes == std::filesystem::file_size(path) &&
                  read.fileBytes < sizeof(prism::gpu_texture::Header) + texels.size(),
              "GPU copy is compressed in frames");
        {
            std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
            file.seekg(std::streamoff(read.levels[0].fileOffset + read.levels[0].fileBytes / 2));
            const char byte = char(file.get());
            file.seekp(std::streamoff(read.levels[0].fileOffset + read.levels[0].fileBytes / 2));
            file.put(char(byte ^ 0x5a));
        }
        check(!prism::gpu_texture::Read(path, &read, &payload, &error), "damaged GPU copy was accepted");
        std::filesystem::resize_file(path, read.fileBytes - 3);
        check(!prism::gpu_texture::Read(path, &read, nullptr, &error), "truncated GPU copy was accepted");
    }

    // sRGB codes have three or four channels: the devices' sRGB formats decode
    // the first three, and an alpha is the fourth.
    for (uint32_t channels : {1u, 2u, 3u, 4u}) {
        const uint32_t w = 5, h = 4;
        std::vector<uint8_t> texels(size_t(w) * h * channels, 77);
        const auto component = prism::gpu_texture::Component::Srgb8;
        const auto payload = prism::gpu_texture::BuildMipChain(texels.data(), w, h, channels, component);
        const auto path = dir / ("srgb" + std::to_string(channels) + ".gpu");
        std::string error;
        prism::gpu_texture::Header read{};
        const bool accepted =
            prism::gpu_texture::Write(path, prism::gpu_texture::MakeHeader(w, h, channels, component, 0, 0.0f, 0),
                                      payload.data(), &error) &&
            prism::gpu_texture::Read(path, &read, nullptr, &error);
        check(accepted == (channels >= 3) && (accepted || error == "GPU texture component"),
              "sRGB codes of " + std::to_string(channels) + " channels: " + error);
    }

    // Compressed frames: a level spans several, ranges decode exactly, a
    // damaged frame or frame table is detected, and files of the previous
    // (uncompressed) version are rejected so they are written again.
    {
        const uint32_t w = 700, h = 300, channels = 4;
        const auto component = prism::gpu_texture::Component::Float32;
        std::vector<float> texels(size_t(w) * h * channels);
        std::mt19937 random(7);
        std::uniform_real_distribution<float> noise(0.0f, 1.0f);
        for (size_t i = 0; i < texels.size(); ++i)
            texels[i] = (i / channels) % 3 == 0 ? noise(random) : float((i / channels) % w) / float(w);
        const auto payload = prism::gpu_texture::BuildMipChain(texels.data(), w, h, channels, component);
        const auto header = prism::gpu_texture::MakeHeader(w, h, channels, component, 0, 1.0f, 0);
        const auto path = dir / "frames.gpu";
        std::string error;
        uint64_t written = 0;
        check(prism::gpu_texture::Write(path, header, payload.data(), &error, &written), "frames write: " + error);
        prism::gpu_texture::Header read{};
        check(prism::gpu_texture::Read(path, &read, nullptr, &error), "frames header: " + error);
        check(written == read.fileBytes && read.levels[0].frameCount ==
                  (read.levels[0].bytes + prism::gpu_texture::kFrameBytes - 1) / prism::gpu_texture::kFrameBytes &&
                  read.levels[0].frameCount > 4 && read.frameCount > read.levels[0].frameCount,
              "levels span frames: " + std::to_string(read.levels[0].frameCount));
        std::vector<uint8_t> all;
        check(prism::gpu_texture::Read(path, &read, &all, &error) && all == payload, "frames round trip: " + error);
        for (uint32_t first : {0u, 1u, 3u})
            for (uint32_t count : {1u, 2u}) {
                std::vector<uint8_t> range(size_t(prism::gpu_texture::LevelRangeBytes(read, first, count)));
                check(prism::gpu_texture::ReadLevels(path, read, first, count, range.data(), &error) &&
                          std::equal(range.begin(), range.end(),
                                     payload.begin() + ptrdiff_t(read.levels[first].offset)),
                      "frame range " + std::to_string(first) + "+" + std::to_string(count) + ": " + error);
            }
        // A damaged frame in the middle of level 0.
        const auto damaged = dir / "frames_damaged.gpu";
        std::filesystem::copy_file(path, damaged, std::filesystem::copy_options::overwrite_existing);
        {
            std::fstream file(damaged, std::ios::in | std::ios::out | std::ios::binary);
            const auto at = std::streamoff(read.levels[0].fileOffset + read.levels[0].fileBytes / 2);
            file.seekg(at);
            const char byte = char(file.get());
            file.seekp(at);
            file.put(char(byte ^ 0x01));
        }
        std::vector<uint8_t> level0(size_t(read.levels[0].bytes));
        check(!prism::gpu_texture::ReadLevels(damaged, read, 0, 1, level0.data(), &error),
              "a damaged frame was accepted");
        std::vector<uint8_t> level1(size_t(read.levels[1].bytes));
        check(prism::gpu_texture::ReadLevels(damaged, read, 1, 1, level1.data(), &error),
              "an intact level beside a damaged frame was rejected: " + error);
        // A damaged frame table.
        std::filesystem::copy_file(path, damaged, std::filesystem::copy_options::overwrite_existing);
        {
            std::fstream file(damaged, std::ios::in | std::ios::out | std::ios::binary);
            file.seekp(std::streamoff(sizeof(prism::gpu_texture::Header) + 4));
            file.put(char(0x7f));
        }
        check(!prism::gpu_texture::Read(damaged, &read, nullptr, &error), "a damaged frame table was accepted");
        // An uncompressed copy of the previous version.
        {
            prism::gpu_texture::Header old = header;
            old.version = 2;
            std::ofstream file(damaged, std::ios::binary | std::ios::trunc);
            file.write(reinterpret_cast<char const *>(&old), sizeof(old));
            file.write(reinterpret_cast<char const *>(payload.data()), std::streamsize(payload.size()));
        }
        check(!prism::gpu_texture::Read(damaged, &read, nullptr, &error) && error == "GPU texture file version",
              "a version 2 copy was accepted: " + error);
    }

    // The conversion back from the float .tx.exr texels is exact for every
    // texel value the source decode keeps (gpu_prepared.h): 8-bit,
    // 8-bit in 16-bit, 16-bit and half (NaNs aside), through OIIO's
    // conversion to float as the decode does it.
    {
        using prism::gpu_texture::Component;
        auto through = [](OIIO::TypeDesc type, void const *native, size_t count) {
            std::vector<float> floats(count);
            OIIO::convert_pixel_values(type, native, OIIO::TypeDesc::FLOAT, floats.data(), int(count));
            return floats;
        };
        std::vector<uint8_t> bytes(256);
        for (int k = 0; k < 256; ++k) bytes[size_t(k)] = uint8_t(k);
        std::vector<uint8_t> back(256);
        prism::gpu_texture::EncodeExact(Component::Unorm8, through(OIIO::TypeDesc::UINT8, bytes.data(), 256).data(),
                                        256, back.data(), 1);
        check(back == bytes, "8-bit texels convert back exactly");
        std::vector<uint16_t> words257(256);
        for (int k = 0; k < 256; ++k) words257[size_t(k)] = uint16_t(k * 257);
        prism::gpu_texture::EncodeExact(Component::Unorm8,
                                        through(OIIO::TypeDesc::UINT16, words257.data(), 256).data(), 256,
                                        back.data(), 1);
        check(back == bytes, "8-bit texels stored in 16 bits convert back exactly");
        std::vector<uint16_t> words(65536), wordsBack(65536);
        for (int k = 0; k < 65536; ++k) words[size_t(k)] = uint16_t(k);
        prism::gpu_texture::EncodeExact(Component::Unorm16,
                                        through(OIIO::TypeDesc::UINT16, words.data(), 65536).data(), 65536,
                                        reinterpret_cast<uint8_t *>(wordsBack.data()), 1);
        check(wordsBack == words, "16-bit texels convert back exactly");
        const auto halfFloats = through(OIIO::TypeDesc::HALF, words.data(), 65536);
        prism::gpu_texture::EncodeExact(Component::Float16, halfFloats.data(), 65536,
                                        reinterpret_cast<uint8_t *>(wordsBack.data()), 1);
        size_t halfMismatches = 0;
        for (size_t k = 0; k < 65536; ++k)
            if (!std::isnan(halfFloats[k]) && wordsBack[k] != words[k]) ++halfMismatches;
        check(halfMismatches == 0, "half texels convert back exactly: " + std::to_string(halfMismatches) + " differ");
    }

    // GPU-ready copies with their mip chain: a texel is the average of its
    // area in the level above, and a range of levels reads without the others.
    {
        const uint32_t w = 6, h = 3;
        std::vector<uint8_t> texels(w * h);
        for (size_t i = 0; i < texels.size(); ++i) texels[i] = uint8_t(i * 13);
        const auto payload = prism::gpu_texture::BuildMipChain(texels.data(), w, h, 1,
                                                               prism::gpu_texture::Component::Unorm8);
        const auto header = prism::gpu_texture::MakeHeader(w, h, 1, prism::gpu_texture::Component::Unorm8, 0, 0.0f, 0);
        check(header.levelCount == 3 && header.levels[1].width == 3 && header.levels[1].height == 1 &&
                  header.levels[2].width == 1 && payload.size() == header.payloadBytes,
              "mip chain level table");
        // Level 1 texel 0: columns 0 and 1 of rows 0..2, whose average is row 1's (even steps);
        // 84.5, rounded to the nearest step as in every level this small, a tie to the even one.
        check(payload[header.levels[1].offset] == 84,
              "mip chain filter: " + std::to_string(payload[header.levels[1].offset]));
        const auto path = dir / "mips.gpu";
        std::string error;
        check(prism::gpu_texture::Write(path, header, payload.data(), &error), "mip chain write: " + error);
        prism::gpu_texture::Header read{};
        check(prism::gpu_texture::Read(path, &read, nullptr, &error), "mip chain header: " + error);
        std::vector<uint8_t> tail(size_t(prism::gpu_texture::LevelRangeBytes(read, 1, 2)));
        check(prism::gpu_texture::ReadLevels(path, read, 1, 2, tail.data(), &error) &&
                  std::equal(tail.begin(), tail.end(), payload.begin() + ptrdiff_t(read.levels[1].offset)),
              "mip level range read: " + error);
        {
            // The last byte of level 2's frame: its checksum.
            std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
            const auto at = std::streamoff(read.levels[2].fileOffset + read.levels[2].fileBytes - 1);
            file.seekg(at);
            const char byte = char(file.get());
            file.seekp(at);
            file.put(char(byte ^ 0x5a));
        }
        std::vector<uint8_t> level0(size_t(read.levels[0].bytes));
        check(prism::gpu_texture::ReadLevels(path, read, 0, 1, level0.data(), &error),
              "an intact level of a damaged copy was rejected: " + error);
        check(!prism::gpu_texture::ReadLevels(path, read, 1, 2, tail.data(), &error),
              "a damaged level was accepted");
        // Half texels round to nearest even both ways.
        for (float v : {0.0f, 1.0f, -2.5f, 65504.0f, 6.1e-5f, 3.0e-7f, 0.333333f})
            check(prism::gpu_texture::HalfToFloat(prism::gpu_texture::FloatToHalf(v)) ==
                      prism::gpu_texture::HalfToFloat(prism::gpu_texture::FloatToHalf(
                          prism::gpu_texture::HalfToFloat(prism::gpu_texture::FloatToHalf(v)))),
                  "half round trip");
    }

    // Fingerprint records: a rewrite that restores the size and modification
    // time still changes the file's stamp, so its record no longer applies.
    {
        const auto source = dir / "source.bin";
        { std::ofstream(source, std::ios::binary) << "first contents"; }
        const auto stamp = prism::fingerprint_records::FileStamp(source);
        prism::fingerprint_records::Write(dir, "identity\nsecond line", {"digest-1", "source.bin", stamp});
        prism::fingerprint_records::Record record;
        check(prism::fingerprint_records::Read(dir, "identity\nsecond line", &record) &&
                  record.fingerprint == "digest-1" && record.artifactStamp == stamp,
              "fingerprint record round trip");
        check(!prism::fingerprint_records::Read(dir, "other identity", &record), "record found for another identity");
        const auto time = std::filesystem::last_write_time(source);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        { std::ofstream(source, std::ios::binary) << "other contents"; }
        std::filesystem::last_write_time(source, time);
        check(prism::fingerprint_records::FileStamp(source) != stamp,
              "same-size, same-time rewrite kept the file's stamp");
        {
            std::ofstream(prism::fingerprint_records::RecordPath(dir, "identity\nsecond line"),
                          std::ios::binary | std::ios::app) << "x";
        }
        check(!prism::fingerprint_records::Read(dir, "identity\nsecond line", &record), "damaged record was accepted");
    }

    std::filesystem::remove_all(dir, ignored);
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "texture writer: ok\n";
    return 0;
}
