// The texture service's keys: the content key of a preparation, the
// source stamps and the trusted fingerprints.
#include "texture_service_impl.h"

namespace prism {
using namespace texture_detail;

namespace {

// File time ticks as a 64-bit integer. libc++ stores file times as __int128
// nanoseconds, which streams and std::to_string do not accept.
long long fileTimeTicks(std::filesystem::file_time_type const &time)
{
    return static_cast<long long>(time.time_since_epoch().count());
}

} // namespace

namespace texture_detail {

// PRISM_CACHE_FORMAT(textures.content-key) begin
std::string contentKey(std::filesystem::path const &path,
                       TexturePrepareOptions const &options,
                       std::string const &trustedFingerprint = {},
                       uint64_t generation = 0)
{
    OIIO::SHA1 hash;
    const std::string recipe = std::string("PrismTextureService-v") +
        std::to_string(prism::cache::format::kTextures) + ";OIIO-" +
        OIIO_VERSION_STRING + ";64;float;mips;noresize;openexr;";
    hash.append(recipe.data(), recipe.size());
    if (!trustedFingerprint.empty()) {
        hash.append(trustedFingerprint.data(), trustedFingerprint.size());
    } else {
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("cannot read texture source: " + Utf8(path));
        std::array<char, 64 * 1024> buffer{};
        while (input) {
            input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            const auto count = input.gcount();
            if (count > 0) hash.append(buffer.data(), static_cast<size_t>(count));
        }
        if (!input.eof()) throw std::runtime_error("error reading texture source: " + Utf8(path));
    }
    hash.append(&generation, sizeof(generation));
    hash.append(&options.gamma, sizeof(options.gamma));
    hash.append(&options.exposure, sizeof(options.exposure));
    hash.append(&options.firstChannel, sizeof(options.firstChannel));
    hash.append(&options.channelCount, sizeof(options.channelCount));
    hash.append(&options.wrapS, sizeof(options.wrapS));
    hash.append(&options.wrapT, sizeof(options.wrapT));
    hash.append(&options.alphaChannel, sizeof(options.alphaChannel));
    hash.append(&options.unassociateAlpha, sizeof(options.unassociateAlpha));
    auto appendString = [&hash](std::string const &value) {
        const uint64_t size = value.size();
        hash.append(&size, sizeof(size));
        hash.append(value.data(), value.size());
    };
    appendString(options.resolverIdentity);
    appendString(options.sourceVersion);
    appendString(options.colorSpace);
    // Absent before colour conversion: unconverted textures keep their digests.
    if (!options.workingSpace.empty()) appendString(options.workingSpace);
    // Absent without a transfer decode: those textures keep their digests.
    if (options.transfer != TextureTransfer::None) appendString("transfer:srgb");
    // Absent without weighted levels: those textures keep their digests.
    if (options.alphaWeightedLevels) appendString("levels:alpha-weighted");
    return hash.digest();
}

// PRISM_CACHE_FORMAT(textures.content-key) end

std::string sourceStamp(std::filesystem::path const &path,
                        TexturePrepareOptions const &options, uint64_t generation)
{
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) throw std::runtime_error("cannot stat texture source: " + Utf8(path));
    const auto modified = std::filesystem::last_write_time(path, ec);
    if (ec) throw std::runtime_error("cannot stat texture source time: " + Utf8(path));
    std::ostringstream out;
    out << Utf8Generic(std::filesystem::weakly_canonical(path)) << '\n'
        << options.resolverIdentity << '\n' << options.sourceVersion << '\n'
        << size << '\n' << fileTimeTicks(modified) << '\n' << generation << '\n'
        << std::setprecision(9) << options.gamma << ',' << options.exposure << ','
        << options.firstChannel << ',' << options.channelCount << ','
        << static_cast<int>(options.wrapS) << ',' << static_cast<int>(options.wrapT) << ','
        << options.alphaChannel << ',' << options.unassociateAlpha << ',' << options.colorSpace;
    if (!options.workingSpace.empty()) out << '\n' << options.workingSpace;
    if (options.transfer != TextureTransfer::None) out << "\ntransfer:srgb";
    if (options.alphaWeightedLevels) out << "\nlevels:alpha-weighted";
    return out.str();
}

std::string fileMetadataKey(std::filesystem::path const &path)
{
    std::error_code ec;
    const auto canonical = std::filesystem::weakly_canonical(path);
    const auto size = std::filesystem::file_size(canonical, ec);
    if (ec) throw std::runtime_error("cannot stat trusted texture source: " + Utf8(canonical));
    const auto modified = std::filesystem::last_write_time(canonical, ec);
    if (ec) throw std::runtime_error("cannot stat trusted texture source time: " + Utf8(canonical));
    return Utf8Generic(canonical) + "\n" + std::to_string(size) + "\n" +
        std::to_string(fileTimeTicks(modified));
}

std::string trustedFingerprintToken(TrustedTextureFingerprint const &fingerprint)
{
    std::string algorithm = fingerprint.algorithm;
    std::transform(algorithm.begin(), algorithm.end(), algorithm.begin(),
        [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
    if (algorithm == "sha1" && fingerprint.version == "1")
        return "sha1:v1:" + fingerprint.digest;
    return "trusted:" + algorithm + ":" + fingerprint.version + ":" + fingerprint.digest;
}

std::string rawSourceStamp(std::filesystem::path const &path,
                           TexturePrepareOptions const &options, uint64_t generation)
{
    return fileMetadataKey(path) + "\n" + options.resolverIdentity + "\n" +
        options.sourceVersion + "\n" + std::to_string(generation);
}

} // namespace texture_detail
} // namespace prism
