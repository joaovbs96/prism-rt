// The native texture sampler (TextureServiceOptions::nativeSampler) against
// OpenImageIO's texture system: every lookup bit for bit, over prepared
// textures of 1 to 5 channels, even, odd and power-of-two sizes, every wrap
// mode, closest and bilinear probes, no MIP, zero, degenerate, tiny and huge
// derivatives and anisotropy beyond the clamp, channel offsets and counts.
// A table of OpenImageIO's results on x86-64 for fixed lookups
// (native_sampler_lookups.txt) pins the filter itself: when OpenImageIO's
// lookup changes, both samplers still agree but the table no longer does.
// Lookups that start below the finest level (TextureLookup::finestLevel, the
// texture size limit) are compared bit for bit with a texture system that has
// OpenImageIO's own limit, max_mip_res.
//
// prism_native_sampler_test <fixtures dir> <lookup table> [--compare | --write]
// --compare: compare the table with any OpenImageIO version. After an update,
// run it on x86-64; when it passes, raise the version in kPinnedTableHolds.
// --write: record the table from OpenImageIO, after a change of its lookup that
// the native sampler follows.
// On x86-64 with a version the table was not checked with, the test ends as
// skipped (77) after its other checks.
#include "texture/texture_service.h"
#include "texture/texture_size_limit.h"
#include "core/resource_limits.h"

#include <OpenImageIO/imagebuf.h>
#include <OpenImageIO/imagebufalgo.h>
#include <OpenImageIO/texture.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition, std::string const &message)
{
    if (!condition) throw std::runtime_error(message);
}

std::shared_ptr<prism::TextureService> serviceAt(std::filesystem::path const &root, bool native)
{
    prism::TextureServiceOptions options;
    options.cacheDirectory = root;
    options.diskBudgetBytes = prism::TextureArtifactBudgetBytes(prism::PersistentDiskBudgetBytes(20.0));
    options.backgroundWrites = false;
    options.nativeSampler = native;
    return prism::TextureService::Create(options);
}

struct Random {
    uint64_t state;
    float next()
    {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return float((state >> 40) & 0xffffff) / 16777216.0f;
    }
};

// A query of the kinds the filter branches on.
prism::TextureLookup RandomQuery(Random &random)
{
    prism::TextureLookup q;
    q.s = random.next() * 6.0f - 3.0f;
    q.t = random.next() * 6.0f - 3.0f;
    const float scale = std::pow(10.0f, random.next() * 7.0f - 6.0f);
    q.dsdx = (random.next() - 0.5f) * scale;
    q.dtdx = (random.next() - 0.5f) * scale;
    q.dsdy = (random.next() - 0.5f) * scale;
    q.dtdy = (random.next() - 0.5f) * scale;
    switch (int(random.next() * 7.0f)) {
    case 0: q.dsdy = q.dsdx * 1.001f; q.dtdy = q.dtdx * 0.999f; break; // nearly parallel
    case 1: q.dsdx = q.dtdx = 0.0f; break;                             // one degenerate
    case 2: q.dsdx = q.dtdx = q.dsdy = q.dtdy = 0.0f; break;           // both
    case 3: q.dsdy *= 1e-3f; q.dtdy *= 1e-3f; break;                   // anisotropy far over 16
    case 4: q.s = random.next(); q.t = random.next(); break;           // inside the image
    default: break;
    }
    static const prism::TextureWrap wraps[] = {
        prism::TextureWrap::Default, prism::TextureWrap::Black, prism::TextureWrap::Clamp,
        prism::TextureWrap::Periodic, prism::TextureWrap::Mirror, prism::TextureWrap::Shadow};
    q.wrapS = wraps[int(random.next() * 6.0f) % 6];
    q.wrapT = random.next() < 0.5f ? q.wrapS : wraps[int(random.next() * 6.0f) % 6];
    q.filtering = random.next() < 0.1f ? prism::TextureFiltering::Bilinear : prism::TextureFiltering::Filtered;
    q.nearest = random.next() < 0.1f;
    q.firstChannel = random.next() < 0.8f ? 0 : int(random.next() * 3.0f);
    return q;
}

// An in-memory image of `channels` smooth and noisy values, deterministic.
OIIO::ImageBuf Synthetic(int width, int height, int channels, uint64_t seed)
{
    OIIO::ImageBuf image(OIIO::ImageSpec(width, height, channels, OIIO::TypeDesc::FLOAT));
    Random random{seed};
    std::vector<float> pixel(static_cast<size_t>(channels), 0.0f);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            for (int c = 0; c < channels; ++c)
                pixel[size_t(c)] = 0.5f + 0.4f * std::sin(0.3f * x * (c + 1) + 0.2f * y) + 0.1f * random.next();
            image.setpixel(x, y, pixel.data());
        }
    return image;
}

std::string Hex(float v)
{
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    char text[16];
    std::snprintf(text, sizeof text, "%08x", bits);
    return text;
}

// The pinned values come from one OpenImageIO build; another compiler or C library can move a texel of the mip chain by a few units in the last place. The two samplers above are still compared bit for bit.
bool WithinUlps(std::string const &a, std::string const &b, int maxUlps)
{
    std::istringstream sa(a), sb(b);
    std::string ta, tb;
    sa >> ta >> ta;
    sb >> tb >> tb;
    while (sa >> ta) {
        if (!(sb >> tb)) return false;
        const uint32_t x = uint32_t(std::stoul(ta, nullptr, 16)), y = uint32_t(std::stoul(tb, nullptr, 16));
        if ((x ^ y) >> 31) { if ((x | y) << 1) return false; continue; }
        if ((x > y ? x - y : y - x) > uint32_t(maxUlps)) return false;
    }
    return !(sb >> tb);
}

float FromHex(std::string const &text)
{
    const uint32_t bits = uint32_t(std::stoul(text, nullptr, 16));
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
}

// The pinned table holds on x86-64 with OpenImageIO 3.1.20 only: on other
// targets the prepared textures' texels themselves round differently (even
// closest-texel lookups of the finest level differ in the last digits), so
// the table is not compared there; the two samplers still must agree.
#if defined(__x86_64__) || defined(_M_X64)
constexpr bool kPinnedTableHolds = OIIO_VERSION == 30120;
constexpr bool kTableTarget = true;
#else
constexpr bool kPinnedTableHolds = false;
constexpr bool kTableTarget = false;
#endif

struct Texture {
    std::string name;
    std::shared_ptr<const prism::TextureResource> oiio, native;
};

OIIO::TextureOpt::Wrap OiioWrap(prism::TextureWrap wrap)
{
    switch (wrap) {
    case prism::TextureWrap::Black:
    case prism::TextureWrap::Shadow: return OIIO::TextureOpt::WrapBlack;
    case prism::TextureWrap::Clamp: return OIIO::TextureOpt::WrapClamp;
    case prism::TextureWrap::Periodic: return OIIO::TextureOpt::WrapPeriodic;
    case prism::TextureWrap::Mirror: return OIIO::TextureOpt::WrapMirror;
    default: return OIIO::TextureOpt::WrapDefault;
    }
}

// The service's lookups with a size limit, with either sampler, against a
// texture system limited as a whole.
size_t CompareLimited(prism::TextureService const &oiio, prism::TextureService const &native,
                      std::vector<Texture> const &textures)
{
    size_t lookups = 0;
    Random random{777};
    for (int limit : {1, 40, 64}) {
#ifdef OIIO_TEXTURESYSTEM_CREATE_SHARED
        auto system = OIIO::TextureSystem::create(false);
#else
        std::shared_ptr<OIIO::TextureSystem> system(OIIO::TextureSystem::create(false),
                                                    [](OIIO::TextureSystem *s) { OIIO::TextureSystem::destroy(s); });
#endif
        require(system->attribute("max_mip_res", limit), "OpenImageIO has no max_mip_res");
        for (auto const &texture : textures) {
            const int finest = prism::FinestLevelWithin(texture.oiio->width(), texture.oiio->height(), limit);
            const OIIO::ustring name(texture.oiio->preparedPath().string());
            for (int i = 0; i < 4000; ++i) {
                prism::TextureLookup q = RandomQuery(random);
                q.finestLevel = finest;
                const int count = 1 + int(random.next() * 4.0f);
                OIIO::TextureOpt options;
                options.swrap = OiioWrap(q.wrapS);
                options.twrap = OiioWrap(q.wrapT);
                options.firstchannel = q.firstChannel;
                options.mipmode = q.filtering == prism::TextureFiltering::Bilinear ? OIIO::TextureOpt::MipModeNoMIP
                                                                                  : OIIO::TextureOpt::MipModeAniso;
                options.anisotropic = prism::kMaxTextureAnisotropy;
                options.interpmode = q.nearest ? OIIO::TextureOpt::InterpClosest : OIIO::TextureOpt::InterpBilinear;
                float expected[4] = {}, a[4] = {}, b[4] = {};
                require(system->texture(name, options, q.s, q.t, q.dsdx, q.dtdx, q.dsdy, q.dtdy, count, expected),
                        "OpenImageIO cannot read " + texture.name + ": " + system->geterror());
                require(oiio.lookup(*texture.oiio, q, count, a) && native.lookup(*texture.native, q, count, b),
                        "limited lookup failed on " + texture.name + ": " + prism::TextureService::lastError());
                for (float const *got : {a, b})
                    if (std::memcmp(expected, got, sizeof expected) != 0) {
                        std::ostringstream message;
                        message.precision(9);
                        message << texture.name << " limited to " << limit << " texels (level " << finest << "), lookup "
                                << i << (got == a ? "" : " with the native sampler") << ": got";
                        for (int c = 0; c < count; ++c) message << " " << got[c];
                        message << ", OpenImageIO";
                        for (int c = 0; c < count; ++c) message << " " << expected[c];
                        throw std::runtime_error(message.str());
                    }
                ++lookups;
            }
        }
    }
    return lookups;
}

} // namespace

int main(int argc, char **argv)
{
    try {
        require(argc >= 3, "usage: prism_native_sampler_test <fixtures dir> <lookup table> [--compare | --write]");
        const std::filesystem::path fixtures = argv[1], table = argv[2];
        const std::string option = argc > 3 ? argv[3] : "";
        require(option.empty() || option == "--compare" || option == "--write", "unknown option " + option);
        const bool write = option == "--write", compare = kPinnedTableHolds || option == "--compare";
        const auto root = std::filesystem::temp_directory_path() /
            ("prism_native_sampler_test_" +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::remove_all(root);
        auto oiio = serviceAt(root, false);
        auto native = serviceAt(root, true);

        std::vector<Texture> textures;
        for (char const *file : {"texture_mips_noise.ppm", "textured_emitter_checker.ppm"}) {
            prism::TexturePrepareOptions options = prism::MdlTexturePrepareOptions(2.2f);
            textures.push_back({file, oiio->prepare(fixtures / file, options), native->prepare(fixtures / file, options)});
        }
        // Sizes: odd, even, power of two and one texel wide; 1 to 5 channels.
        const int shapes[][3] = {{77, 45, 4}, {130, 67, 1}, {33, 200, 2}, {65, 65, 3}, {50, 31, 5}, {1, 9, 3}, {256, 64, 4}};
        uint64_t seed = 7;
        for (auto const &shape : shapes) {
            const OIIO::ImageBuf image = Synthetic(shape[0], shape[1], shape[2], seed++);
            textures.push_back({"synthetic " + std::to_string(shape[0]) + "x" + std::to_string(shape[1]) + "x" +
                                    std::to_string(shape[2]),
                                oiio->prepare(image), native->prepare(image)});
        }
        for (auto const &texture : textures) require(texture.oiio && texture.native, "cannot prepare " + texture.name);

        // Both samplers, every lookup bit for bit.
        Random random{12345};
        size_t lookups = 0;
        for (auto const &texture : textures) {
            const int channels = texture.oiio->channels();
            for (int i = 0; i < 40000; ++i) {
                prism::TextureLookup q = RandomQuery(random);
                const int count = 1 + int(random.next() * (channels > 4 ? 5.0f : 4.0f));
                float a[8] = {}, b[8] = {};
                const bool okA = oiio->lookup(*texture.oiio, q, count, a);
                const bool okB = native->lookup(*texture.native, q, count, b);
                require(okA && okB, "lookup failed on " + texture.name + ": " + prism::TextureService::lastError());
                if (std::memcmp(a, b, sizeof a) != 0) {
                    std::ostringstream message;
                    message.precision(9);
                    message << texture.name << " lookup " << i << " differs: st " << q.s << " " << q.t << " d "
                            << q.dsdx << " " << q.dtdx << " " << q.dsdy << " " << q.dtdy << " wrap "
                            << int(q.wrapS) << " " << int(q.wrapT) << " filtering " << int(q.filtering)
                            << " nearest " << q.nearest << " first " << q.firstChannel << " count " << count
                            << ": native";
                    for (int c = 0; c < count; ++c) message << " " << b[c];
                    message << ", OpenImageIO";
                    for (int c = 0; c < count; ++c) message << " " << a[c];
                    throw std::runtime_error(message.str());
                }
                ++lookups;
            }
        }
        const auto stats = native->stats();
        require(stats.nativeTileBytesRead > 0, "the native sampler read no tiles");
        require(stats.nativeTextures == textures.size() && stats.nativeFallbacks == 0,
                "a texture was left to OpenImageIO");

        const size_t limited = CompareLimited(*oiio, *native, textures);

        // The pinned table: fixed lookups of the noise texture and the first
        // synthetic one, as OpenImageIO 3.1 computes them.
        Random fixed{2024};
        std::vector<std::string> lines;
        for (int t : {0, 2})
            for (int i = 0; i < 128; ++i) {
                prism::TextureLookup q = RandomQuery(fixed);
                // Mostly inside the image, where the filter's values are not zero.
                q.s = q.s * 0.25f + 0.5f;
                q.t = q.t * 0.25f + 0.5f;
                float a[4] = {}, b[4] = {};
                require(oiio->lookup(*textures[size_t(t)].oiio, q, 4, a) &&
                            native->lookup(*textures[size_t(t)].native, q, 4, b),
                        "table lookup failed");
                require(std::memcmp(a, b, sizeof a) == 0, "table lookup differs between the samplers");
                std::string line = std::to_string(t) + " " + std::to_string(i);
                for (float v : a) line += " " + Hex(v);
                lines.push_back(line);
            }
        if (write) {
            std::ofstream out(table);
            out << "# texture query r g b a: OpenImageIO 3.1's results (hex floats) for "
                   "prism_native_sampler_test's fixed lookups\n";
            for (auto const &line : lines) out << line << '\n';
            require(bool(out), "cannot write the lookup table");
        } else if (!compare && kTableTarget) {
            std::cerr << "native sampler: WARNING: pinned table NOT compared: it was checked with OpenImageIO 3.1.20 "
                         "and this build has " << OIIO_VERSION_STRING << "; run this test with --compare\n";
        } else if (!compare) {
            std::cout << "native sampler: pinned table not compared: it holds the results on x86-64, and this build "
                         "is for another target\n";
        } else {
            std::ifstream in(table);
            require(bool(in), "cannot read the lookup table " + table.string());
            std::string line;
            size_t row = 0;
            while (std::getline(in, line)) {
                if (line.empty() || line[0] == '#') continue;
                require(row < lines.size(), "the lookup table has more rows than lookups");
                if (line != lines[row] && !WithinUlps(line, lines[row], 4)) {
                    std::istringstream expected(line), got(lines[row]);
                    std::string tag;
                    std::ostringstream message;
                    message.precision(9);
                    message << "OpenImageIO's lookups differ from the pinned table (a new version or other "
                               "floating-point options?) at row " << row << ": expected";
                    expected >> tag >> tag;
                    while (expected >> tag) message << " " << FromHex(tag);
                    message << ", got";
                    got >> tag >> tag;
                    while (got >> tag) message << " " << FromHex(tag);
                    throw std::runtime_error(message.str());
                }
                ++row;
            }
            require(row == lines.size(), "the lookup table has fewer rows than lookups");
        }
        textures.clear();
        oiio.reset();
        native.reset();
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
        std::cout << "native sampler: " << lookups + limited << " lookups bit-identical to OpenImageIO, " << limited << " of them limited in size; "
                  << lines.size() << " pinned lookups "
                  << (write ? "written" : compare ? "match" : "not compared") << '\n';
        return kTableTarget && !write && !compare ? 77 : 0;
    } catch (std::exception const &error) {
        std::cerr << "prism_native_sampler_test: " << error.what() << '\n';
        return 1;
    }
}
