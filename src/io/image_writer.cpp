#include "image_writer.h"

#include "color/color_management.h"
#include "core/utf8_path.h"

#include <prism/types.h>

#include <OpenImageIO/imagebuf.h>
#include <OpenImageIO/imageio.h>
#include <OpenImageIO/strutil.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>

namespace prism::output {
namespace {

// EXR chromaticities of the working spaces MaterialX names (OpenEXR's
// red, green, blue and white xy).
std::optional<std::array<float, 8>> Chromaticities(std::string const &space)
{
    if (space == "acescg") return std::array<float, 8>{0.713f, 0.293f, 0.165f, 0.830f, 0.128f, 0.044f, 0.32168f, 0.33767f};
    if (space == "lin_rec709") return std::array<float, 8>{0.64f, 0.33f, 0.30f, 0.60f, 0.15f, 0.06f, 0.3127f, 0.3290f};
    if (space == "lin_displayp3") return std::array<float, 8>{0.680f, 0.320f, 0.265f, 0.690f, 0.150f, 0.060f, 0.3127f, 0.3290f};
    if (space == "lin_adobergb") return std::array<float, 8>{0.64f, 0.33f, 0.21f, 0.71f, 0.15f, 0.06f, 0.3127f, 0.3290f};
    return std::nullopt;
}

std::string Lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// Attributes PrismRT sets itself; a user value for one is ignored.
bool OwnedAttribute(std::string const &name)
{
    return name == "oiio:ColorSpace" || name == "chromaticities" || name == "oiio:UnassociatedAlpha" ||
           name == "oiio:subimagename" || name == "DateTime";
}

// The user's attributes on `spec`, after the defaults and before the ones
// PrismRT owns (those are skipped, with one warning per name and process).
void ApplyAttributes(OIIO::ImageSpec &spec, std::vector<OiioAttribute> const &attributes,
                     std::vector<std::string> *warnings)
{
    static std::mutex mutex;
    static std::set<std::string> warned;
    for (auto const &attribute : attributes) {
        if (OwnedAttribute(attribute.name)) {
            bool first;
            {
                std::lock_guard<std::mutex> lock(mutex);
                first = warned.insert(attribute.name).second;
            }
            if (first && warnings)
                warnings->push_back("Output attribute '" + attribute.name + "' is set by PrismRT; ignored");
            continue;
        }
        if (auto const *number = std::get_if<int>(&attribute.value)) spec.attribute(attribute.name, *number);
        else if (auto const *real = std::get_if<float>(&attribute.value)) spec.attribute(attribute.name, *real);
        else spec.attribute(attribute.name, std::get<std::string>(attribute.value));
    }
}

void Check(Image const &image)
{
    if (image.width <= 0 || image.height <= 0) throw std::runtime_error("Image has no pixels");
    const size_t pixels = size_t(image.width) * image.height;
    for (auto const &layer : image.layers)
        if (layer.channels.empty() || layer.pixels.size() != pixels * layer.channels.size())
            throw std::runtime_error("Image layer '" + layer.name + "' has the wrong size");
}

void SetWindow(OIIO::ImageSpec &spec, Image const &image)
{
    if (image.fullWidth <= 0 || image.fullHeight <= 0) return;
    spec.x = image.x;
    spec.y = image.y;
    spec.full_x = 0;
    spec.full_y = 0;
    spec.full_width = image.fullWidth;
    spec.full_height = image.fullHeight;
}

// The header holds only what the image is: OpenImageIO stamps the write time
// into EXR (capDate) and TIFF headers unless DateTime is set, and an empty
// value writes none, so two renders of one scene give the same header.
void OmitWriteTime(OIIO::ImageSpec &spec) { spec.attribute("DateTime", ""); }

// The writer of the format the file's ending names, with the file's folder made.
std::unique_ptr<OIIO::ImageOutput> OpenWriter(std::string const &path)
{
    auto output = OIIO::ImageOutput::create(path);
    if (!output)
        throw Error(ErrorCode::InvalidArgument, "Cannot write image " + path + ": " + OIIO::geterror());
    const auto parent = Utf8Path(path).parent_path();
    std::error_code error;
    if (!parent.empty() && !std::filesystem::is_directory(parent, error)) {
        std::filesystem::create_directories(parent, error);
        if (std::error_code ignored; !std::filesystem::is_directory(parent, ignored))
            throw Error(ErrorCode::NotFound, "Cannot write image " + path + ": its folder does not exist and cannot be "
                                             "made" + (error ? " (" + error.message() + ")" : std::string()));
    }
    return output;
}

// Writes interleaved float pixels straight from `pixels` (no ImageBuf copy).
void Write(std::string const &path, OIIO::ImageSpec spec, float const *pixels)
{
    OmitWriteTime(spec);
    auto output = OpenWriter(path);
    if (!output->open(path, spec) || !output->write_image(OIIO::TypeDesc::FLOAT, pixels) || !output->close())
        throw std::runtime_error("Cannot write image " + path + ": " + output->geterror());
}

// The EXR header of channels `names`: alpha and depth channels, the data
// window and the colour space tags.
OIIO::ImageSpec ExrSpec(Image const &image, std::vector<std::string> const &names,
                        prism::color::ColorManagement const &color, std::vector<std::string> *warnings)
{
    OIIO::ImageSpec spec(image.width, image.height, int(names.size()), OIIO::TypeDesc::FLOAT);
    spec.channelnames = names;
    const auto alpha = std::find(names.begin(), names.end(), "A");
    spec.alpha_channel = alpha == names.end() ? -1 : int(alpha - names.begin());
    const auto depth = std::find(names.begin(), names.end(), "Z");
    spec.z_channel = depth == names.end() ? -1 : int(depth - names.begin());
    SetWindow(spec, image);
    ApplyAttributes(spec, image.oiioAttributes, warnings);
    // Float and half pixels hold data as it is: nothing is dithered.
    spec.erase_attribute("oiio:dither");
    spec.attribute("oiio:ColorSpace", image.colorSpace.empty() ? color.workingSpace() : image.colorSpace);
    if (auto xy = Chromaticities(image.colorSpace.empty() ? color.materialXSpace() : image.colorSpaceMaterialX))
        spec.attribute("chromaticities", OIIO::TypeDesc(OIIO::TypeDesc::FLOAT, 8), xy->data());
    return spec;
}

// A multi-part EXR: a part per layer, named after it (made unique).
void WriteParts(std::string const &path, Image const &image, prism::color::ColorManagement const &color,
                std::vector<std::string> *warnings)
{
    std::vector<OIIO::ImageSpec> specs;
    std::vector<std::string> parts;
    for (auto const &layer : image.layers) {
        std::string name = layer.name.empty() ? std::string("layer") : layer.name;
        for (int n = 2; std::find(parts.begin(), parts.end(), name) != parts.end(); ++n)
            name = layer.name + "_" + std::to_string(n);
        parts.push_back(name);
        specs.push_back(ExrSpec(image, layer.channels, color, warnings));
        specs.back().attribute("oiio:subimagename", name); // the part name
        OmitWriteTime(specs.back());
    }
    auto output = OpenWriter(path);
    if (!output->supports("multiimage"))
        throw std::runtime_error("Cannot write a multi-part image " + path);
    if (!output->open(path, int(specs.size()), specs.data()))
        throw std::runtime_error("Cannot write image " + path + ": " + output->geterror());
    for (size_t i = 0; i < specs.size(); ++i) {
        if (i > 0 && !output->open(path, specs[i], OIIO::ImageOutput::AppendSubimage))
            throw std::runtime_error("Cannot write image " + path + ": " + output->geterror());
        if (!output->write_image(OIIO::TypeDesc::FLOAT, image.layers[i].pixels.data()))
            throw std::runtime_error("Cannot write image " + path + ": " + output->geterror());
    }
    if (!output->close()) throw std::runtime_error("Cannot write image " + path + ": " + output->geterror());
}

} // namespace

OiioAttribute ParseOiioAttribute(std::string const &text)
{
    const auto equals = text.find('=');
    if (equals == std::string::npos) throw std::runtime_error("Output attribute needs NAME=VALUE: " + text);
    if (equals == 0) throw std::runtime_error("Output attribute has an empty name: " + text);
    OiioAttribute attribute;
    attribute.name = text.substr(0, equals);
    const std::string value = text.substr(equals + 1);
    // Numbers only: a leading digit, sign or point (not "nan" or "inf").
    const char first = value.empty() ? 'x' : value.front();
    const bool numeric = std::isdigit(static_cast<unsigned char>(first)) || first == '-' || first == '+' || first == '.';
    if (numeric) {
        const char *begin = value.data() + (first == '+' ? 1 : 0);
        const char *end = value.data() + value.size();
        int integer = 0;
        auto parsedInt = std::from_chars(begin, end, integer);
        if (begin != end && parsedInt.ec == std::errc() && parsedInt.ptr == end) {
            attribute.value = integer;
            return attribute;
        }
        // Floating-point std::from_chars needs macOS 26; OpenImageIO's parser is
        // locale-independent too. It reads hex floats and skips leading space,
        // which from_chars does not: those stay strings.
        const OIIO::string_view digits(begin, size_t(end - begin));
        const bool plain = !digits.empty() && !std::isspace(static_cast<unsigned char>(digits.front())) &&
                           digits.find_first_of("xXpP") == OIIO::string_view::npos;
        size_t used = 0;
        const float real = plain ? OIIO::Strutil::stof(digits, &used) : 0.0f;
        if (plain && used == digits.size() && std::isfinite(real)) {
            attribute.value = real;
            return attribute;
        }
    }
    attribute.value = value;
    return attribute;
}

void MergeOiioAttributes(std::vector<OiioAttribute> &base, std::vector<OiioAttribute> const &overrides)
{
    for (auto const &attribute : overrides) {
        auto found = std::find_if(base.begin(), base.end(),
                                  [&](OiioAttribute const &other) { return other.name == attribute.name; });
        if (found != base.end()) found->value = attribute.value;
        else base.push_back(attribute);
    }
}

void EncodeForDisplay(float *pixels, size_t count, int channels, prism::color::ColorManagement const &color)
{
    // The renderer's colour is premultiplied by alpha (coverage): the view
    // applies to the unpremultiplied colour, and the result keeps it so.
    if (channels == 4)
        for (size_t p = 0; p < count; ++p) {
            const float alpha = pixels[p * 4 + 3];
            if (alpha > 0.0f && alpha != 1.0f)
                for (int c = 0; c < 3; ++c) pixels[p * 4 + c] /= alpha;
        }
    color.ApplyView(pixels, count, channels);
}

std::vector<std::string> LayerChannels(std::string const &layer, AovKind kind,
                                       int components, bool beauty)
{
    static const char *const color[] = {"R", "G", "B", "A"};
    static const char *const vector[] = {"X", "Y", "Z", "W"};
    static const char *const coordinates[] = {"U", "V"};
    std::vector<std::string> names;
    const std::string prefix = beauty ? std::string() : layer + ".";
    for (int c = 0; c < components; ++c) {
        const char *suffix = nullptr;
        if (ColorAov(kind) || LightAov(kind)) suffix = color[std::min(c, 3)];
        else if (kind == AovKind::St && components == 2) suffix = coordinates[c];
        else if (components == 1)
            suffix = kind == AovKind::Depth || kind == AovKind::CameraDepth ? "Z" : "id";
        else suffix = vector[std::min(c, 3)];
        names.push_back(prefix + suffix);
    }
    return names;
}

bool HoldsAlpha(std::string const &path)
{
    auto const output = OIIO::ImageOutput::create(path);
    return !output || output->supports("alpha");
}

bool IsMultiChannelFormat(std::string const &path)
{
    return Lower(Utf8(Utf8Path(path).extension())) == ".exr";
}

void WriteImage(std::string const &path, Image const &image,
                prism::color::ColorManagement const &color,
                std::vector<std::string> *warnings)
{
    Check(image);
    const size_t pixels = size_t(image.width) * image.height;
    if (IsMultiChannelFormat(path)) {
        // Linear working space, every layer, tagged.
        std::vector<std::string> names;
        for (auto const &layer : image.layers)
            names.insert(names.end(), layer.channels.begin(), layer.channels.end());
        if (names.empty()) throw std::runtime_error("Image has no channels: " + path);
        for (size_t i = 0; i < names.size(); ++i)
            if (std::count(names.begin(), names.end(), names[i]) != 1)
                throw std::runtime_error("Duplicate image channel '" + names[i] + "' in " + path);
        if (image.multiPart) {
            WriteParts(path, image, color, warnings);
            return;
        }
        const OIIO::ImageSpec spec = ExrSpec(image, names, color, warnings);
        // One layer is already interleaved: written from its own pixels.
        if (image.layers.size() == 1) {
            Write(path, spec, image.layers.front().pixels.data());
            return;
        }
        std::vector<float> interleaved(pixels * names.size());
        size_t offset = 0;
        for (auto const &layer : image.layers) {
            const size_t count = layer.channels.size();
            for (size_t p = 0; p < pixels; ++p)
                std::copy_n(layer.pixels.data() + p * count, count,
                            interleaved.data() + p * names.size() + offset);
            offset += count;
        }
        Write(path, spec, interleaved.data());
        return;
    }
    // Display-encoded through the view, exactly once: the colour layer only.
    const auto source = std::find_if(image.layers.begin(), image.layers.end(),
                                     [](ImageLayer const &layer) { return layer.color; });
    if (source == image.layers.end())
        throw std::runtime_error("No colour output for " + path + " (only EXR holds other AOVs)");
    int channels = int(source->channels.size());
    if (channels < 3) throw std::runtime_error("Colour output needs three channels: " + path);
    if (warnings)
        for (auto const &layer : image.layers)
            if (&layer != &*source)
                warnings->push_back("'" + layer.name + "' is not written to " + path +
                                    " (only EXR holds other AOVs)");
    std::vector<float> encoded = source->pixels;
    if (channels == 4 && !HoldsAlpha(path)) {
        // Premultiplied colour without its alpha is the image over black.
        bool transparent = false;
        for (size_t p = 0; p < pixels; ++p) {
            transparent |= encoded[p * 4 + 3] < 1.0f;
            for (int c = 0; c < 3; ++c) encoded[p * 3 + c] = encoded[p * 4 + c];
        }
        encoded.resize(pixels * 3);
        channels = 3;
        if (transparent && warnings)
            warnings->push_back("transparent parts are black in " + path + " (EXR and PNG hold alpha)");
    }
    // A float TIFF holds data like an EXR: scene-linear, no view. Only integer
    // files are display-encoded.
    const int fileBits = [&] {
        int bits = 0;
        for (auto const &attribute : image.oiioAttributes)
            if (attribute.name == "oiio:BitsPerSample")
                if (auto const *number = std::get_if<int>(&attribute.value)) bits = *number;
        return bits;
    }();
    const std::string extension = Lower(Utf8(Utf8Path(path).extension()));
    const bool floatFile = (extension == ".tif" || extension == ".tiff") && (fileBits == 0 || fileBits == 32);
    if (!floatFile) EncodeForDisplay(encoded.data(), pixels, channels, color);
    // Radiance files are usually read as scene-linear light, an environment's for example.
    if ((extension == ".hdr" || extension == ".rgbe") && warnings)
        warnings->push_back(path + " holds the display colours, clipped at 1, not scene-linear values (EXR and float TIFF do)");
    // 8-bit formats hold no data window: a crop is written as its pixels.
    OIIO::ImageSpec spec(image.width, image.height, channels, OIIO::TypeDesc::FLOAT);
    // OpenImageIO applies the dither only where it converts to 8 bits; a data
    // layer never gets it.
    if (source->color && !floatFile) spec.attribute("oiio:dither", 1);
    ApplyAttributes(spec, image.oiioAttributes, warnings);
    if (!source->color || floatFile) spec.erase_attribute("oiio:dither");
    // The file's sample type follows oiio:BitsPerSample: the writers read the
    // type of the spec, not the attribute, so a float spec would be stored as
    // 8 bits whatever was asked. Float output (32) and the default keep the
    // behaviour they had.
    const int bits = spec.get_int_attribute("oiio:BitsPerSample", 0);
    if (bits > 8 && bits <= 16) {
        spec.set_format(OIIO::TypeDesc::UINT16);
        spec.erase_attribute("oiio:dither"); // only 8-bit output is dithered
    }
    if (channels == 4) {
        spec.alpha_channel = 3;
        // Display-encoded colour is unassociated; linear float colour stays
        // premultiplied, as in EXR.
        if (!floatFile) spec.attribute("oiio:UnassociatedAlpha", 1);
    }
    if (floatFile) spec.attribute("oiio:ColorSpace", color.workingSpace());
    Write(path, spec, encoded.data());
}

} // namespace prism::output
