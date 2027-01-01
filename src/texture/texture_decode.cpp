// Decoding a texture source for preparation: opening it (JPEG files OIIO
// rejects through a copy), the normalized float texels and the GPU copy's
// native storage, and the GPU copy written from them.
#include "texture_service_impl.h"

#include <limits>
#include <new>

namespace prism {
using namespace texture_detail;

namespace {

// The sRGB EOTF, odd-extended below zero; the values of 8-bit sources
// (code k as k * (1/255.f), as OIIO converts it) are those of their codes.
float SrgbToLinear(float v)
{
    const float a = std::abs(v);
    if (a <= 1.0f) {
        const int code = static_cast<int>(a * 255.0f + 0.5f);
        if (static_cast<float>(code) * (1.0f / 255.0f) == a) {
            const float linear = gpu_texture::Srgb8ToLinear(uint8_t(code));
            return v < 0.0f ? -linear : linear;
        }
    }
    const float linear = a <= 0.04045f ? a / 12.92f : std::pow((a + 0.055f) / 1.055f, 2.4f);
    return v < 0.0f ? -linear : linear;
}

// OIIO rejects JPEGs whose first Photoshop resource is not IPTC ("Corrupted
// IPTC data"), although the image data is fine. Returns the file with every
// APP13 segment removed, or empty if it is not a JPEG, has none, or is malformed.
std::vector<unsigned char> jpegWithoutApp13(std::filesystem::path const &path)
{
    std::ifstream in(path, std::ios::binary);
    const std::vector<unsigned char> data{std::istreambuf_iterator<char>(in),
                                          std::istreambuf_iterator<char>()};
    if (data.size() < 4 || data[0] != 0xFF || data[1] != 0xD8) return {};
    std::vector<unsigned char> out(data.begin(), data.begin() + 2);
    bool removed = false;
    size_t pos = 2;
    while (pos < data.size()) {
        if (pos + 4 > data.size() || data[pos] != 0xFF) return {};
        const unsigned char marker = data[pos + 1];
        if (marker == 0xFF) return {};
        const size_t length = (static_cast<size_t>(data[pos + 2]) << 8) | data[pos + 3];
        if (length < 2 || pos + 2 + length > data.size()) return {};
        const size_t end = pos + 2 + length;
        if (marker == 0xED) removed = true;
        else out.insert(out.end(), data.begin() + pos, data.begin() + end);
        pos = end;
        if (marker == 0xDA) {
            // Entropy-coded data follows the scan header; copy it verbatim.
            out.insert(out.end(), data.begin() + pos, data.end());
            return removed ? out : std::vector<unsigned char>{};
        }
    }
    return {};
}

} // namespace

void RequireImageFits(std::string const &name, OIIO::ImageSpec const &spec)
{
    if (spec.width < 1 || spec.height < 1 || spec.nchannels < 1)
        throw ImageTooLarge(name, "its header claims " + std::to_string(spec.width) + " x " + std::to_string(spec.height) +
                                      " pixels in " + std::to_string(spec.nchannels) + " channels");
    // In double: a header's width * height * channels can exceed 64 bits.
    const bool display = double(spec.full_width) * spec.full_height > double(spec.width) * spec.height;
    const int width = display ? spec.full_width : spec.width, height = display ? spec.full_height : spec.height;
    const double needed = double(width) * height * spec.nchannels * sizeof(float);
    double limit = std::numeric_limits<double>::infinity();
    if (const uint64_t physical = physicalMemoryMB()) limit = double(physical << 20) / 2;
    // OpenImageIO's limit counts the values as the file stores them.
    int stored = 0;
    if (OIIO::getattribute("limits:imagesize_MB", stored) && stored > 0 && spec.format.size() > 0)
        limit = std::min(limit, double(stored) * (1 << 20) * sizeof(float) / double(spec.format.size()));
    if (needed <= limit) return;
    char text[160];
    std::snprintf(text, sizeof(text), "its header claims %d x %d pixels, which need %.1f GB of memory (the limit here is %.1f GB)",
                  width, height, needed / (1 << 30), limit / (1 << 30));
    throw ImageTooLarge(name, text);
}

namespace texture_detail {

SourceImage OpenSource(std::filesystem::path const &absolute)
{
    SourceImage source;
    source.input = OIIO::ImageInput::open(Utf8(absolute));
    if (!source.input) {
        const std::string inspectError = OIIO::geterror();
        source.strippedJpeg = jpegWithoutApp13(absolute);
        if (!source.strippedJpeg.empty()) {
            source.strippedReader = std::make_unique<OIIO::Filesystem::IOMemReader>(
                source.strippedJpeg.data(), source.strippedJpeg.size());
            source.input = OIIO::ImageInput::open(Utf8(absolute), nullptr, source.strippedReader.get());
            if (!source.input) (void)OIIO::geterror();
        }
        if (!source.input)
            throw std::runtime_error("cannot inspect texture " + Utf8(absolute) + ": " + inspectError);
    }
    source.spec = source.input->spec();
    source.format = source.input->format_name();
    return source;
}

} // namespace texture_detail

std::string TextureFileProblem(std::filesystem::path const &path)
{
    try {
        (void)OpenSource(path);
        return {};
    } catch (std::exception const &error) {
        return error.what();
    }
}

namespace texture_detail {

uint64_t PreparationBytes(OIIO::ImageSpec const &spec)
{
    return static_cast<uint64_t>(std::max(spec.width, spec.full_width)) *
        static_cast<uint64_t>(std::max(spec.height, spec.full_height)) *
        static_cast<uint64_t>(spec.nchannels) * sizeof(float) * 5 / 2;
}

DecodedImage DecodeSource(std::filesystem::path const &absolute, TexturePrepareOptions const &options,
                          SourceImage &source)
try {
    DecodedImage result;
    OIIO::ImageSpec const &spec = source.spec;
    RequireImageFits(Utf8(absolute), spec);
    auto stageStart = std::chrono::steady_clock::now();
    std::unique_ptr<OIIO::ImageInput> decodeInput;
    if (source.input) {
        decodeInput = std::move(source.input);
    } else if (source.strippedReader) {
        OIIO::ImageSpec config;
        if (options.unassociateAlpha) config.attribute("oiio:UnassociatedAlpha", 1);
        // With a config, the reader takes its proxy from this hint.
        OIIO::Filesystem::IOProxy *proxy = source.strippedReader.get();
        config.attribute("oiio:ioproxy", OIIO::TypeDesc::PTR, &proxy);
        source.strippedReader->seek(0);
        decodeInput = OIIO::ImageInput::open(Utf8(absolute), &config, source.strippedReader.get());
        if (!decodeInput)
            throw std::runtime_error("cannot read texture " + Utf8(absolute) + ": " + OIIO::geterror());
    } else {
        // Exactly what an image-cache backed ImageBuf read passes to the
        // reader: the cache's unassociatedalpha setting as an explicit
        // hint. Reading directly skips the cache's own header parse.
        OIIO::ImageSpec config;
        config.attribute("oiio:UnassociatedAlpha", options.unassociateAlpha ? 1 : 0);
        decodeInput = OIIO::ImageInput::open(Utf8(absolute), &config);
        if (!decodeInput)
            throw std::runtime_error("cannot read texture " + Utf8(absolute) + ": " + OIIO::geterror());
    }
    // Decoded in the source's own storage when the GPU copy can keep it.
    // read_image converts to float with OIIO's convert_pixel_values after
    // decoding natively, so converting here gives the same floats.
    const OIIO::TypeDesc stored = spec.format;
    const bool keepNative = spec.channelformats.empty() &&
        (stored == OIIO::TypeDesc::UINT8 || stored == OIIO::TypeDesc::UINT16 || stored == OIIO::TypeDesc::HALF);
    const OIIO::TypeDesc decodeType = keepNative ? stored : OIIO::TypeDesc::FLOAT;
    const size_t values = static_cast<size_t>(spec.width) * spec.height * spec.nchannels;
    std::vector<float> sourcePixels(values);
    std::vector<uint8_t> native;
    if (keepNative) native.resize(values * decodeType.size());
    void *decodeBuffer = keepNative ? static_cast<void *>(native.data()) : sourcePixels.data();
    if (!decodeInput->read_image(0, 0, 0, spec.nchannels, decodeType, decodeBuffer)) {
        const std::string error = decodeInput->geterror();
        throw std::runtime_error("cannot decode texture " + Utf8(absolute) + ": " + error);
    }
    decodeInput->close();
    if (keepNative) {
        constexpr size_t chunk = size_t(1) << 18;
        tbb::parallel_for(size_t(0), (values + chunk - 1) / chunk, [&](size_t c) {
            const size_t begin = c * chunk, count = std::min(chunk, values - begin);
            OIIO::convert_pixel_values(decodeType, native.data() + begin * decodeType.size(),
                                       OIIO::TypeDesc::FLOAT, sourcePixels.data() + begin, static_cast<int>(count));
        });
    }
    result.decodeNanoseconds = elapsedNanoseconds(stageStart);
    stageStart = std::chrono::steady_clock::now();
    const int displayWidth = spec.full_width > 0 ? spec.full_width : spec.width;
    const int displayHeight = spec.full_height > 0 ? spec.full_height : spec.height;
    const int outChannels = options.channelCount ? options.channelCount
        : spec.nchannels - options.firstChannel;
    OIIO::ImageSpec normalizedSpec(displayWidth, displayHeight, outChannels, OIIO::TypeDesc::FLOAT);
    normalizedSpec.full_x = normalizedSpec.x = 0;
    normalizedSpec.full_y = normalizedSpec.y = 0;
    normalizedSpec.full_width = displayWidth;
    normalizedSpec.full_height = displayHeight;
    const int originX = spec.x - spec.full_x;
    const int originY = spec.y - spec.full_y;
    int sourceAlpha = options.alphaChannel;
    if (sourceAlpha == -1) {
        sourceAlpha = spec.alpha_channel;
        if (sourceAlpha < 0 && spec.nchannels == 2) sourceAlpha = 1;
    }
    // OIIO's unassociatedalpha read hint above keeps straight-alpha data
    // from being premultiplied during decode. PNG uses straight alpha by
    // format convention; other sources are governed by explicit metadata.
    const bool inputUnassociated =
        spec.get_int_attribute("oiio:UnassociatedAlpha", 0) != 0 || source.format == "png";
    const bool unassociateAlpha = options.unassociateAlpha && sourceAlpha >= 0 && !inputUnassociated;
    const int outputAlpha = sourceAlpha >= options.firstChannel &&
        sourceAlpha < options.firstChannel + outChannels
            ? sourceAlpha - options.firstChannel : -1;
    normalizedSpec.alpha_channel = outputAlpha;
    if (outputAlpha >= 0 && (unassociateAlpha || inputUnassociated))
        normalizedSpec.attribute("oiio:UnassociatedAlpha", 1);
    const std::string sourceColorSpace = options.colorSpace.empty()
        ? std::string(spec.get_string_attribute("oiio:ColorSpace", "")) : options.colorSpace;
    // Colour conversion into the working space (TexturePrepareOptions::workingSpace).
    std::shared_ptr<const prism::color::ColorManagement> conversion;
    if (!options.workingSpace.empty() && !options.colorSpace.empty()) {
        conversion = options.colorManagement;
        if (!conversion || conversion->identity() != options.workingSpace)
            throw std::runtime_error("texture working space has no matching colour management: " +
                                     Utf8(absolute));
        if (!conversion->NeedsConversion(options.colorSpace)) {
            if (conversion->Resolve(options.colorSpace).empty())
                throw std::runtime_error("unknown texture colour space '" + options.colorSpace + "': " +
                                         Utf8(absolute));
            conversion.reset();
        }
    }
    if (conversion)
        normalizedSpec.attribute("oiio:ColorSpace", conversion->workingSpace());
    else if (options.transfer == TextureTransfer::Srgb)
        normalizedSpec.attribute("oiio:ColorSpace", "lin_rec709");
    else if (!sourceColorSpace.empty())
        normalizedSpec.attribute("oiio:ColorSpace", sourceColorSpace);
    normalizedSpec.channelnames.clear();
    for (int c = 0; c < outChannels; ++c) {
        const int sourceChannel = options.firstChannel + c;
        normalizedSpec.channelnames.push_back(sourceChannel < spec.nchannels
            ? std::string(spec.channel_name(sourceChannel)) : "channel" + std::to_string(c));
    }
    // Without a channel, window or value change the loop below would
    // copy every decoded value unchanged; use the decoded buffer instead.
    const bool srgb = options.transfer == TextureTransfer::Srgb;
    const bool identity = !conversion && !unassociateAlpha && !srgb && options.gamma == 1.0f &&
        options.exposure == 0.0f && options.firstChannel == 0 &&
        outChannels == spec.nchannels && originX == 0 && originY == 0 &&
        spec.width == displayWidth && spec.height == displayHeight;
    std::vector<float> outputPixels;
    if (!identity) {
        outputPixels.assign(static_cast<size_t>(displayWidth) * displayHeight * outChannels, 0.0f);
        const int alpha = sourceAlpha;
        const int colorChannels = std::max(1, std::min(3, spec.nchannels - (alpha >= 0 ? 1 : 0)));
        const float gain = std::exp2(options.exposure);
        // Every source row writes its own destination row with the same
        // per-value arithmetic, so the result does not depend on threads.
        tbb::parallel_for(tbb::blocked_range<int>(0, spec.height),
            [&](tbb::blocked_range<int> const &rows) {
            for (int srcY = rows.begin(); srcY < rows.end(); ++srcY) {
                const int dstY = originY + srcY;
                if (dstY < 0 || dstY >= displayHeight) continue;
                for (int srcX = 0; srcX < spec.width; ++srcX) {
                    const int dstX = originX + srcX;
                    if (dstX < 0 || dstX >= displayWidth) continue;
                    const size_t p = static_cast<size_t>(srcY) * spec.width + srcX;
                    for (int c = 0; c < outChannels; ++c) {
                        const int sourceChannel = options.firstChannel + c;
                        if (sourceChannel >= spec.nchannels) continue;
                        float value = sourcePixels[p * spec.nchannels + sourceChannel];
                        const bool color = sourceChannel != alpha &&
                            sourceChannel - (alpha >= 0 && sourceChannel > alpha ? 1 : 0) < colorChannels;
                        if (color) {
                            if (unassociateAlpha) {
                                const float alphaValue = sourcePixels[p * spec.nchannels + alpha];
                                value = alphaValue != 0.0f ? value / alphaValue : 0.0f;
                            }
                            if (srgb) value = SrgbToLinear(value);
                            if (options.gamma != 1.0f)
                                value = std::pow(std::max(0.0f, value), options.gamma);
                            if (options.exposure != 0.0f) value *= gain;
                        }
                        outputPixels[(static_cast<size_t>(dstY) * displayWidth + dstX) * outChannels + c] = value;
                    }
                }
            }
        });
        std::vector<float>().swap(sourcePixels);
        // RGB in the first three output channels (alpha, if any, after them).
        if (conversion && outChannels >= 3 && (outputAlpha < 0 || outputAlpha >= 3))
            conversion->ToWorkingSpace(options.colorSpace, outputPixels.data(),
                                  static_cast<size_t>(displayWidth) * displayHeight, outChannels);
    }
    result.pixels = identity ? std::move(sourcePixels) : std::move(outputPixels);
    // The GPU copy: unchanged 8- and 16-bit integer and half texels keep
    // their storage. 16-bit texels that are all multiples of 257 hold 8-bit
    // values (k * 257 / 65535 == k / 255), which 8 bits store exactly.
    // 8-bit colours decoded from sRGB and changed in no other way keep their
    // codes too, which the devices' sRGB formats decode; an alpha must be the
    // fourth channel, the one those formats leave linear.
    const bool srgbCodes = srgb && keepNative && !conversion && !unassociateAlpha && options.gamma == 1.0f &&
        options.exposure == 0.0f && options.firstChannel == 0 && outChannels == spec.nchannels &&
        (outChannels == 3 || outChannels == 4) && (outputAlpha < 0 || outputAlpha == 3) && originX == 0 &&
        originY == 0 && spec.width == displayWidth && spec.height == displayHeight;
    bool eightBit = keepNative && decodeType == OIIO::TypeDesc::UINT8;
    if ((identity || srgbCodes) && keepNative && decodeType == OIIO::TypeDesc::UINT16) {
        auto const *words = reinterpret_cast<uint16_t const *>(native.data());
        eightBit = tbb::parallel_reduce(
            tbb::blocked_range<size_t>(0, values, size_t(1) << 16), true,
            [&](tbb::blocked_range<size_t> const &range, bool all) {
                for (size_t i = range.begin(); all && i != range.end(); ++i) all = words[i] % 257 == 0;
                return all;
            },
            [](bool a, bool b) { return a && b; });
        if (eightBit) {
            std::vector<uint8_t> bytes(values);
            tbb::parallel_for(size_t(0), values, [&](size_t i) { bytes[i] = uint8_t(words[i] / 257); });
            native = std::move(bytes);
        }
    }
    if (eightBit && (identity || srgbCodes)) {
        result.component = identity ? gpu_texture::Component::Unorm8 : gpu_texture::Component::Srgb8;
        result.gpuNative = std::move(native);
    } else if (identity && keepNative && decodeType == OIIO::TypeDesc::UINT16) {
        result.component = gpu_texture::Component::Unorm16;
        result.gpuNative = std::move(native);
    } else if (identity && keepNative && decodeType == OIIO::TypeDesc::HALF) {
        result.component = gpu_texture::Component::Float16;
        result.gpuNative = std::move(native);
    } else if (srgb && keepNative && !conversion) {
        // Other decoded sRGB texels (16-bit sources, one or two channels,
        // whose 8-bit sRGB formats not every device has or which would decode
        // the alpha) need more than 8 linear bits near black (the first 8-bit
        // step is 0.0003); half floats keep their precision at half the size
        // of float. LevelZeroFromPrepared encodes the .tx.exr's floats
        // the same way, so both GPU copies agree.
        result.component = gpu_texture::Component::Float16;
        result.gpuNative.resize(result.pixels.size() * 2);
        const size_t chunk = (size_t(1) << 16) * size_t(outChannels); // whole texels
        const size_t count = result.pixels.size();
        tbb::parallel_for(size_t(0), (count + chunk - 1) / chunk, [&](size_t c) {
            const size_t begin = c * chunk, n = std::min(chunk, count - begin);
            gpu_texture::EncodeExact(gpu_texture::Component::Float16, result.pixels.data() + begin, n,
                                     result.gpuNative.data() + begin * 2, uint32_t(outChannels));
        });
    }
    if (result.component == gpu_texture::Component::Float16 || result.component == gpu_texture::Component::Float32)
        gpu_texture::FloatStatistics(result.pixels.data(), result.pixels.size(), &result.gpuFlags, &result.gpuPeak);
    if (options.alphaWeightedLevels) result.gpuFlags |= gpu_texture::kAlphaWeighted;
    result.width = displayWidth;
    result.height = displayHeight;
    result.channels = outChannels;
    result.normalizedSpec = std::move(normalizedSpec);
    result.unassociateAlpha = unassociateAlpha;
    result.pixelNanoseconds = elapsedNanoseconds(stageStart);
    return result;
} catch (std::exception const &failure) {
    if (!dynamic_cast<std::bad_alloc const *>(&failure) && !dynamic_cast<std::length_error const *>(&failure)) throw;
    throw ImageTooLarge(Utf8(absolute), "not enough memory for its " + std::to_string(source.spec.width) + " x " +
                                            std::to_string(source.spec.height) + " pixels");
}

bool WriteGpuFile(std::filesystem::path const &path, DecodedImage const &decoded, std::string *error,
                  uint64_t *fileBytes)
{
    // The whole mip chain, so devices can read only the levels they need.
    const auto width = static_cast<uint32_t>(decoded.width), height = static_cast<uint32_t>(decoded.height);
    const auto channels = static_cast<uint32_t>(decoded.channels);
    const auto header = gpu_texture::MakeHeader(width, height, channels, decoded.component, decoded.gpuFlags,
                                                decoded.gpuPeak, 0);
    const void *level0 = decoded.component == gpu_texture::Component::Float32
        ? static_cast<const void *>(decoded.pixels.data()) : static_cast<const void *>(decoded.gpuNative.data());
    const std::vector<uint8_t> payload = gpu_texture::BuildMipChain(level0, width, height, channels,
                                                                    decoded.component,
                                                                    decoded.gpuFlags & gpu_texture::kAlphaWeighted);
    return gpu_texture::Write(path, header, payload.data(), error, fileBytes);
}

// What the prepared .tx.exr records of a decode so a GPU copy can be made
// from it later, exactly as from the decode (gpu_prepared.h).
void AddGpuAttributes(OIIO::ImageSpec &spec, DecodedImage const &decoded)
{
    std::string names;
    bool listable = true;
    for (size_t c = 0; c < decoded.normalizedSpec.channelnames.size(); ++c) {
        std::string const &name = decoded.normalizedSpec.channelnames[c];
        if (name.find(',') != std::string::npos) listable = false;
        names += (c ? "," : "") + name;
    }
    // Without a usable channel list the attributes are left out, and a GPU
    // copy comes from the source.
    if (!listable) return;
    spec.attribute(gpu_texture::kComponentAttribute, static_cast<int>(decoded.component));
    spec.attribute(gpu_texture::kFlagsAttribute, static_cast<int>(decoded.gpuFlags));
    spec.attribute(gpu_texture::kPeakAttribute, decoded.gpuPeak);
    spec.attribute(gpu_texture::kChannelsAttribute, names);
}

} // namespace texture_detail
} // namespace prism
