// DWA-compressed EXR files (dwaa, dwab) written and read back through
// OpenImageIO, scanline and tiled, with sizes that are not multiples of the
// 8x8 DWA block. Run only against OpenEXR older than 3.2, the versions some host
// applications ship; with newer OpenEXR the test reports itself skipped.

#include <OpenEXRConfig.h>

#include <cstdio>

#if OPENEXR_VERSION_MAJOR > 3 || (OPENEXR_VERSION_MAJOR == 3 && OPENEXR_VERSION_MINOR >= 2)

int main()
{
    std::printf("skipped: OpenEXR %d.%d is not older than 3.2\n", OPENEXR_VERSION_MAJOR, OPENEXR_VERSION_MINOR);
    return 77;
}

#else

#include <OpenImageIO/imagebuf.h>
#include <OpenImageIO/imageio.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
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

// A smooth gradient: DWA is lossy, and smooth content is what it keeps closely.
std::vector<float> gradient(int width, int height)
{
    std::vector<float> pixels(size_t(width) * height * 3);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            float *p = &pixels[(size_t(y) * width + x) * 3];
            p[0] = 0.1f + 0.8f * float(x) / float(width - 1);
            p[1] = 0.1f + 0.8f * float(y) / float(height - 1);
            p[2] = 0.5f;
        }
    return pixels;
}

void roundTrip(std::filesystem::path const &directory, std::string const &compression, bool tiled)
{
    constexpr int width = 83, height = 51;
    const std::string label = compression + (tiled ? " tiled" : " scanline");
    const std::filesystem::path path = directory / ("dwa_" + std::to_string(tiled) + compression.substr(0, 4) + ".exr");
    const std::vector<float> source = gradient(width, height);

    {
        auto out = OIIO::ImageOutput::create(path.string());
        check(out != nullptr, label + ": no EXR writer");
        if (!out) return;
        OIIO::ImageSpec spec(width, height, 3, OIIO::TypeDesc::FLOAT);
        spec.attribute("compression", compression);
        if (tiled) {
            spec.tile_width = 32;
            spec.tile_height = 32;
        }
        check(out->open(path.string(), spec), label + ": open: " + out->geterror());
        check(out->write_image(OIIO::TypeDesc::FLOAT, source.data()), label + ": write: " + out->geterror());
        check(out->close(), label + ": close: " + out->geterror());
    }

    OIIO::ImageBuf read(path.string());
    check(read.read(0, 0, true, OIIO::TypeDesc::FLOAT), label + ": read: " + read.geterror());
    check(read.spec().width == width && read.spec().height == height && read.nchannels() == 3,
          label + ": size or channels differ");
    if (read.spec().width != width || read.spec().height != height || read.nchannels() != 3) return;
    check(std::string(read.spec().get_string_attribute("compression")).rfind(compression.substr(0, 4), 0) == 0,
          label + ": the file's compression is " + std::string(read.spec().get_string_attribute("compression")));

    std::vector<float> decoded(source.size());
    check(read.get_pixels(OIIO::ROI::All(), OIIO::TypeDesc::FLOAT, decoded.data()), label + ": get_pixels");
    float worst = 0.0f;
    for (size_t i = 0; i < source.size(); ++i) worst = std::max(worst, std::abs(decoded[i] - source[i]));
    check(worst < 0.05f, label + ": largest error " + std::to_string(worst));
    std::filesystem::remove(path);
}

} // namespace

int main()
{
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / "prism_dwa_older_openexr";
    std::filesystem::create_directories(directory);
    for (const bool tiled : {false, true})
        for (const char *compression : {"dwaa:45", "dwab:45"}) roundTrip(directory, compression, tiled);
    std::filesystem::remove_all(directory);
    if (failures == 0) std::printf("dwa round trips pass (OpenEXR %d.%d)\n", OPENEXR_VERSION_MAJOR, OPENEXR_VERSION_MINOR);
    return failures == 0 ? 0 : 1;
}

#endif
