#include "obj/mtl_library.h"

#include "core/utf8_path.h"
#include "material/materialx/cached_document.h"
#include "material/materialx/material_resource.h"

#include <MaterialXFormat/XmlIo.h>
#include <OpenImageIO/imagebuf.h>
#include <OpenImageIO/imageio.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>

namespace prism::obj {

namespace {
// A map no image reader takes, or whose pixels cannot be read.
struct UnreadableMap : std::runtime_error {
    using std::runtime_error::runtime_error;
};
} // namespace

bool MaterialFiles::operator()(const std::string& name, std::vector<tinyobj::material_t>* materials,
                               std::map<std::string, int>* matMap, std::string* warn, std::string* err)
{
    std::filesystem::path path = Utf8Path(name);
    if (path.is_relative()) path = m_base / path;
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (warn) *warn += "Material file [ " + name + " ] not found in " + Utf8(m_base) + "\n";
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    for (auto& [material, authored] : ScanMtlStatements(text))
        statements[material].insert(authored.begin(), authored.end());
    std::istringstream mtl(text);
    tinyobj::LoadMtl(matMap, materials, &mtl, warn, err);
    directories.resize(materials->size(), path.parent_path());
    return true;
}

std::set<std::string> const& MaterialFiles::statementsOf(std::string const& material) const
{
    static const std::set<std::string> none;
    auto found = statements.find(material);
    return found != statements.end() ? found->second : none;
}

std::filesystem::path LocateMap(std::string const& map, std::vector<std::filesystem::path> const& directories)
{
    std::string name = map;
    std::replace(name.begin(), name.end(), '\\', '/');
    std::filesystem::path path = Utf8Path(name);
    if (path.is_absolute()) return std::filesystem::exists(path) ? path : std::filesystem::path();
    for (auto const& base : directories)
        if (std::filesystem::exists(base / path)) return base / path;
    return {};
}

MaterialConversion MtlConverter::convert(tinyobj::material_t const& material, std::set<std::string> const& statements,
                                         std::vector<std::filesystem::path> const& directories)
{
    MaterialConversionOptions options;
    options.statements = &statements;
    options.imageFile = [&](const std::string& map) -> std::string {
        const std::filesystem::path path = LocateMap(map, directories);
        if (path.empty()) return {};
        // A damaged map is ignored with a warning, whichever of the two finds it:
        // the image reader or PrismRT's own size limit.
        try {
            return publishMap(path);
        } catch (prism::ImageTooLarge const& refused) {
            std::cerr << "PrismRT OBJ: " << refused.what() << '\n';
        } catch (UnreadableMap const& unreadable) {
            std::cerr << "PrismRT OBJ: " << unreadable.what() << '\n';
        }
        return {};
    };
    auto headerOf = [&](const std::string& map) -> ImageHeader {
        const std::filesystem::path path = LocateMap(map, directories);
        return path.empty() ? ImageHeader{} : header(path);
    };
    options.hasAlpha = [&](const std::string& map) { return headerOf(map).alpha; };
    options.imageSize = [&](const std::string& map) { return headerOf(map).size; };
    return ConvertObjMaterial(material, options);
}

std::filesystem::path MtlConverter::sourceOf(std::string const& published) const
{
    auto found = m_sources.find(published);
    return found != m_sources.end() ? found->second : std::filesystem::path();
}

MaterialDesc MtlConverter::publish(MaterialConversion const& conversion, std::string const& name) const
{
    MaterialDesc desc;
    desc.kind = MaterialDesc::Kind::MaterialXFile;
    desc.path = Utf8(prism::materialx::PublishMaterialXDocument(MaterialX::writeToXmlString(conversion.document),
                                                                m_cache, "obj_"));
    desc.materialName = kMaterialName;
    // Maps resolve beside the cached documents (as for USD and glTF).
    desc.searchPath = Utf8(m_cache);
    desc.name = "'" + name + "'";
    return desc;
}

// A map's header: alpha channel and size.
MtlConverter::ImageHeader MtlConverter::header(std::filesystem::path const& path)
{
    const std::string key = Utf8Generic(path.lexically_normal());
    if (auto found = m_headers.find(key); found != m_headers.end()) return found->second;
    ImageHeader result;
    if (auto input = OIIO::ImageInput::open(Utf8(path))) {
        result.alpha = input->spec().alpha_channel >= 0 || input->spec().nchannels == 4;
        result.size = {input->spec().width, input->spec().height};
        input->close();
    }
    m_headers.emplace(key, result);
    return result;
}

// A map published content-addressed into the material cache (beside
// the documents); its file name there. Formats MDL's image plugin
// cannot read (TGA, BMP, ... in older OBJ assets) are transcoded to
// PNG first; the file itself is never touched.
std::string MtlConverter::publishMap(std::filesystem::path const& path)
{
    const std::string key = Utf8Generic(path.lexically_normal());
    if (auto found = m_published.find(key); found != m_published.end()) return found->second;
    auto publish = [&]() -> std::string {
        std::string extension = Utf8(path.extension());
        for (char& c : extension) c = char(std::tolower(static_cast<unsigned char>(c)));
        static const std::set<std::string> readable = {".png", ".jpg", ".jpeg", ".exr", ".tif", ".tiff", ".hdr"};
        if (readable.contains(extension)) {
            auto resource = prism::materialx::PrepareMaterialResource(
                prism::materialx::FileResourceReader(std::filesystem::absolute(path)), "",
                m_cache, extension).resource;
            return resource ? Utf8Generic(resource->path.filename()) : "";
        }
        OIIO::ImageBuf image(Utf8(path));
        const OIIO::ImageSpec& claimed = image.spec();
        if (image.has_error()) (void)image.geterror(); // no header; read() gives the error again
        else prism::RequireImageFits(Utf8(path), claimed);
        if (!image.read(0, 0, true, OIIO::TypeDesc::UINT8))
            throw UnreadableMap("cannot read map " + Utf8(path) + ": " + image.geterror());
        std::filesystem::create_directories(m_cache);
        const std::filesystem::path staging = m_cache /
            Utf8Path(Utf8(path.filename()) + ".transcode-" + std::to_string(std::hash<std::string>{}(Utf8(path))) + "-" +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".png");
        prism::cache::MarkUsed(staging); // no trim removes it before it is read
        if (!image.write(Utf8(staging), OIIO::TypeDesc::UINT8, "png"))
            throw std::runtime_error("cannot transcode map " + Utf8(path) + ": " + image.geterror());
        std::ifstream in(staging, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        std::error_code ignored;
        std::filesystem::remove(staging, ignored);
        return Utf8Generic(prism::materialx::PublishMaterialResourceBytes(bytes.data(), bytes.size(), ".png", m_cache)
                               ->path.filename());
    };
    const std::string name = publish();
    m_published.emplace(key, name);
    m_sources.emplace(name, path);
    return name;
}

} // namespace prism::obj
