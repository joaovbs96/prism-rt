#include "startup_banner.h"

#include <prism/version.h>

#include "core/utf8_path.h"
#include "texture/ktx2_image.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <regex>
#include <set>

#include <OpenImageIO/imageio.h>
#include <pxr/usd/sdf/fileFormat.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace prism::cli {

namespace {

constexpr const char* kSeparator = " \xC2\xB7 "; // " · " (U+00B7)
constexpr const char* kTitleSeparator = "  \xC2\xB7  ";
constexpr size_t kLabelWidth = 13; // "Image outputs"
const std::string kIndent(2, ' ');

std::string Join(std::vector<std::string> const& parts, std::string const& separator)
{
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) out += (i ? separator : std::string()) + parts[i];
    return out;
}

std::vector<std::string> Split(std::string const& text, char separator)
{
    std::vector<std::string> parts;
    size_t start = 0;
    for (size_t at; (at = text.find(separator, start)) != std::string::npos; start = at + 1)
        if (at > start) parts.push_back(text.substr(start, at - start));
    if (start < text.size()) parts.push_back(text.substr(start));
    return parts;
}

// Columns of a UTF-8 string (code points, not bytes).
size_t Columns(std::string const& text)
{
    size_t columns = 0;
    for (unsigned char c : text) columns += (c & 0xC0) != 0x80;
    return columns;
}

// The items joined by the separator, wrapped at `width` columns (values start at the value column).
std::vector<std::string> WrapList(std::vector<std::string> const& items, size_t width = 80)
{
    const size_t valueColumn = kIndent.size() + kLabelWidth + 2;
    std::vector<std::string> lines;
    std::string line;
    for (auto const& item : items) {
        if (!line.empty() && valueColumn + Columns(line) + Columns(kSeparator) + Columns(item) > width) {
            lines.push_back(line);
            line.clear();
        }
        line += (line.empty() ? std::string() : std::string(kSeparator)) + item;
    }
    if (!line.empty()) lines.push_back(line);
    return lines;
}

// Four-part versions print as three when the last part is zero ("3.1.14.0"), as the other libraries do.
std::string ShortVersion(std::string version)
{
    size_t dots = std::count(version.begin(), version.end(), '.');
    if (dots == 3 && version.size() > 2 && version.compare(version.size() - 2, 2, ".0") == 0)
        version.resize(version.size() - 2);
    return version;
}

std::string ShortLibraryName(std::string const& name)
{
    if (name == "OpenColorIO") return "OCIO";
    if (name == "OpenImageIO") return "OIIO";
    return name;
}

std::string Replace(std::string text, std::string const& from, std::string const& to)
{
    for (size_t at = 0; (at = text.find(from, at)) != std::string::npos; at += to.size()) text.replace(at, from.size(), to);
    return text;
}

} // namespace

std::string ShortColorName(std::string const& name)
{
    std::string shortened = std::regex_replace(name, std::regex(R"(\s*\([^()]*\)\s*$)"), "");
    shortened = Replace(shortened, " - ", " ");
    return shortened.empty() ? name : shortened;
}

std::string ShortDisplayName(std::string const& name)
{
    static const std::string suffix = " - Display";
    if (name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0)
        return ShortColorName(name.substr(0, name.size() - suffix.size()));
    return ShortColorName(name);
}

std::string ShortConfigName(std::string const& name)
{
    static const std::regex pattern(R"(^(.+)_aces-v([0-9][0-9.]*)_ocio-v[0-9][0-9.]*$)");
    std::smatch match;
    if (std::regex_match(name, match, pattern)) return match[1].str() + " (ACES " + match[2].str() + ")";
    return name;
}

std::vector<std::string> SceneFormats()
{
    // The loaders' own extensions, then every other format OpenUSD has registered.
    std::vector<std::string> extensions = {"usd", "usda", "usdc", "usdz", "gltf", "glb", "obj", "mtlx", "mtl"};
    std::set<std::string> known(extensions.begin(), extensions.end());
    std::vector<std::string> extra;
    for (auto const& extension : PXR_NS::SdfFileFormat::FindAllFileFormatExtensions())
        if (known.insert(extension).second) extra.push_back(extension);
    std::sort(extra.begin(), extra.end());
    extensions.insert(extensions.end(), extra.begin(), extra.end());
    return extensions;
}

namespace {

// The first extension of each OpenImageIO format named in `formatList`
// ("input_format_list" or "output_format_list"), the usual ones first.
std::vector<std::string> ImageFormats(const char* formatList)
{
    std::set<std::string> wanted;
    for (auto const& format : Split(OIIO::get_string_attribute(formatList), ',')) wanted.insert(format);
    std::vector<std::string> all;
    // "extension_list" is "openexr:exr;png:png;jpeg:jpg,jpe,jpeg;...".
    for (auto const& entry : Split(OIIO::get_string_attribute("extension_list"), ';')) {
        const size_t colon = entry.find(':');
        if (colon == std::string::npos) continue;
        const std::string format = entry.substr(0, colon);
        const std::string first = entry.substr(colon + 1, entry.find(',', colon) - colon - 1);
        if (format == "null" || format == "zfile" || format == "term" || first.empty() || !wanted.count(format)) continue;
        all.push_back(first);
    }
    std::vector<std::string> ordered, rest;
    for (auto const& preferred : {"exr", "png", "jpg", "tif", "hdr"})
        if (std::find(all.begin(), all.end(), preferred) != all.end()) ordered.push_back(preferred);
    for (auto const& extension : all)
        if (std::find(ordered.begin(), ordered.end(), extension) == ordered.end()) rest.push_back(extension);
    std::sort(rest.begin(), rest.end());
    ordered.insert(ordered.end(), rest.begin(), rest.end());
    return ordered;
}

} // namespace

std::vector<std::string> ImageInputFormats()
{
    std::vector<std::string> formats = ImageFormats("input_format_list");
    // Read through libktx rather than OpenImageIO, when the build has it.
    if (prism::ktx2::Supported()) formats.push_back("ktx2");
    return formats;
}
std::vector<std::string> ImageOutputFormats() { return ImageFormats("output_format_list"); }

std::string FormatRow(std::string const& label, std::vector<std::string> const& lines)
{
    std::string out;
    for (size_t i = 0; i < lines.size(); ++i)
        out += (i ? std::string(kIndent.size() + kLabelWidth + 2, ' ')
                  : kIndent + label + std::string(kLabelWidth - label.size() + 2, ' ')) + lines[i] + '\n';
    return out;
}

std::string SdkWarningRows(MdlSdkDescription const& sdk, std::string const& builtAgainst)
{
    std::string out;
    if (!sdk.found) {
        out += FormatRow("Warning", {"MDL SDK not loaded (" + sdk.error + ")"});
    } else {
        const std::string file = sdk.path.empty() ? "(unknown file)" : Utf8(Utf8Path(sdk.path).filename());
        const size_t build = sdk.version.find(", build ");
        const std::string loaded = sdk.version.substr(0, build);
        if (!builtAgainst.empty() && !loaded.empty() && loaded != builtAgainst)
            out += FormatRow("Warning", {"MDL SDK " + file + " is " + loaded + ", this build was made against " + builtAgainst});
        if (sdk.fixesKnown && !sdk.fixes.empty())
            out += FormatRow("Warning", {"MDL SDK " + file + " has fixes: " + Join(sdk.fixes, ", ")});
    }
    return out;
}

std::string BannerBuildBlock()
{
    const BuildDescription info = BuildInfo();
    std::vector<std::string> title = {"PrismRT " + info.version, info.gitHash + (info.gitDirty ? "-dirty" : "")};
    if (info.commitDate != "unknown") title.push_back(info.commitDate);
    title.push_back(info.buildType);
    std::string out = Join(title, kTitleSeparator) + "\n\n";

    out += FormatRow("Devices", {Join(info.devices, ", ")});

    // The MDL SDK entry shows the library the process loaded (its build number),
    // and a warning row follows when it is not the SDK this build was made
    // against or it carries fixes.
    const MdlSdkDescription sdk = MdlSdk();
    std::string builtAgainst;
    std::vector<std::string> firstLine, secondLine;
    for (auto const& dependency : info.dependencies) {
        const std::string name = ShortLibraryName(dependency.name);
        std::string entry = name + " " + ShortVersion(dependency.version);
        if (dependency.name == "MDL SDK") {
            builtAgainst = dependency.version;
            if (sdk.found) {
                const size_t build = sdk.version.find(", build ");
                const std::string loaded = sdk.version.substr(0, build);
                entry = "MDL SDK " + (loaded.empty() ? dependency.version : loaded);
                if (build != std::string::npos) entry += " (" + sdk.version.substr(build + 8) + ")";
            }
        }
        if (dependency.name == "OpenUSD" || dependency.name == "MaterialX" || dependency.name == "MDL SDK")
            firstLine.push_back(entry);
        else if (dependency.name == "OpenColorIO" || dependency.name == "OpenImageIO" || dependency.name == "Embree" ||
                 dependency.name == "oneTBB" || dependency.name == "OIDN")
            secondLine.push_back(entry);
    }
    out += FormatRow("Libraries", {Join(firstLine, kSeparator), Join(secondLine, kSeparator)});

    out += FormatRow("3D inputs", WrapList(SceneFormats()));
    out += FormatRow("Image inputs", WrapList(ImageInputFormats()));
    out += FormatRow("Image outputs", WrapList(ImageOutputFormats()));

    out += SdkWarningRows(sdk, builtAgainst);
    return out;
}

std::string BannerColorBlock(ColorInfo const& color)
{
    std::string out = FormatRow("Colour",
        {"working " + ShortColorName(color.workingSpace) + kSeparator + "view " + ShortColorName(color.view),
         "display " + ShortDisplayName(color.display) + kSeparator + "config " + ShortConfigName(color.configName)});
    return out + "\n";
}

void WriteBanner(std::string const& utf8)
{
    std::cout.flush();
#ifdef _WIN32
    HANDLE handle = GetStdHandle(STD_ERROR_HANDLE);
    DWORD mode = 0;
    if (handle != INVALID_HANDLE_VALUE && GetConsoleMode(handle, &mode)) {
        const int wide = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        std::wstring text(static_cast<size_t>(wide), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), text.data(), wide);
        // A bare newline is enough: the console translates it.
        DWORD written = 0;
        if (wide > 0 && WriteConsoleW(handle, text.data(), static_cast<DWORD>(text.size()), &written, nullptr)) return;
    }
#endif
    std::cerr << utf8 << std::flush;
}

} // namespace prism::cli
