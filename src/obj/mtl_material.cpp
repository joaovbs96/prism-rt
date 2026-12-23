#include <prism/obj.h>

#include "core/utf8_path.h"
#include "obj/mtl_library.h"
#include "renderer/logger.h"
#include "renderer/renderer_context.h"
#include "scene/scene_internal.h"

#include <MaterialXFormat/XmlIo.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iostream>
#include <system_error>

namespace prism::obj {

namespace {

// A map as the exported document names it: relative to the document's
// directory, absolute when there is no such path (another drive).
std::string ExportedMap(std::filesystem::path const& map, std::filesystem::path const& directory)
{
    const std::filesystem::path file = std::filesystem::absolute(map).lexically_normal();
    const std::filesystem::path relative = file.lexically_relative(directory);
    return Utf8Generic(relative.empty() ? file : relative);
}

// Writes the converted document with its maps named as the MTL's files, not
// as their copies in the cache, and its material named after the MTL's.
void ExportDocument(std::filesystem::path const& file, std::filesystem::path const& source,
                    std::string const& name, MaterialConversion const& conversion, MtlConverter const& converter)
{
    std::error_code error;
    if (std::filesystem::equivalent(file, source, error))
        throw Error(ErrorCode::InvalidArgument, "the exported document would replace '" + Utf8(source) + "'");
    const std::filesystem::path directory = std::filesystem::absolute(file).lexically_normal().parent_path();
    std::filesystem::create_directories(directory, error);
    MaterialX::DocumentPtr document = MaterialX::createDocument();
    document->copyContentFrom(conversion.document);
    for (MaterialX::ElementPtr element : document->traverseTree()) {
        auto input = element->asA<MaterialX::Input>();
        if (!input || input->getType() != MaterialX::FILENAME_TYPE_STRING) continue;
        if (const auto map = converter.sourceOf(input->getValueString()); !map.empty())
            input->setValueString(ExportedMap(map, directory));
    }
    // A valid MaterialX name no other node of the document has. A leading
    // digit, which MaterialX accepts, is no identifier in generated code.
    if (auto node = document->getNode(kMaterialName)) {
        const bool digit = !name.empty() && std::isdigit(static_cast<unsigned char>(name.front()));
        node->setName(document->createValidChildName(digit ? "_" + name : name));
    }
    const std::string xml = MaterialX::writeToXmlString(document);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << xml;
    out.close();
    if (!out) throw Error(ErrorCode::InvalidArgument, "cannot write the MaterialX document '" + Utf8(file) + "'");
}

} // namespace

bool IsMtlFile(std::filesystem::path const& path)
{
    std::string extension = Utf8(path.extension());
    for (char& c : extension) c = char(std::tolower(static_cast<unsigned char>(c)));
    return extension == ".mtl";
}

MtlMaterial LoadMtlMaterial(Scene& scene, std::filesystem::path const& path, MtlMaterialOptions const& options)
{
    RendererContext& renderer = detail::SceneAccess::context(scene);
    // Material problems go to the scene's renderer (strict mode).
    prism::logging::Bind logBinding(&renderer.logger());
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error))
        throw Error(ErrorCode::NotFound, "MTL file '" + Utf8(path) + "' does not exist");
    const std::filesystem::path file = std::filesystem::absolute(path);
    MaterialFiles reader(file.parent_path());
    std::vector<tinyobj::material_t> materials;
    std::map<std::string, int> indices;
    std::string warnings, errors;
    if (!reader(Utf8(file), &materials, &indices, &warnings, &errors))
        throw Error(ErrorCode::InvalidArgument, "cannot read the MTL file '" + Utf8(path) + "'");
    // The parser returns one unnamed material for a file without newmtl.
    std::erase_if(materials, [](tinyobj::material_t const& material) { return material.name.empty(); });
    MtlMaterial result;
    for (auto const& material : materials)
        if (std::find(result.names.begin(), result.names.end(), material.name) == result.names.end())
            result.names.push_back(material.name);
    if (materials.empty())
        throw Error(ErrorCode::InvalidArgument, "the MTL file '" + Utf8(path) + "' has no material");
    auto material = materials.begin();
    if (!options.name.empty()) {
        material = std::find_if(materials.begin(), materials.end(),
                                [&](tinyobj::material_t const& m) { return m.name == options.name; });
        if (material == materials.end()) {
            std::string names;
            for (auto const& name : result.names) names += (names.empty() ? "" : ", ") + name;
            throw Error(ErrorCode::NotFound, "the MTL file '" + Utf8(path) + "' has no material '" + options.name +
                        "' (its materials: " + names + ")");
        }
    }
    result.name = material->name;

    std::vector<std::filesystem::path> directories{file.parent_path()};
    if (!options.searchPath.empty()) directories.push_back(std::filesystem::absolute(options.searchPath));
    MtlConverter converter(renderer.materialSettings().cacheDirectory / "materials");
    try {
        // Maps the conversion cannot use name this material (strict mode).
        prism::logging::ProblemScope problemScope("'" + material->name + "'");
        const MaterialConversion conversion = converter.convert(*material, reader.statementsOf(material->name), directories);
        for (auto const& warning : conversion.warnings) std::cerr << "PrismRT OBJ: " << Utf8Text(warning) << "\n";
        for (auto const& statement : conversion.unsupported)
            std::cerr << "PrismRT OBJ: MTL " << statement << " is not supported; ignored (first in material '"
                      << material->name << "')\n";
        result.desc = converter.publish(conversion, material->name);
        if (!options.exportFile.empty())
            ExportDocument(options.exportFile, file, material->name, conversion, converter);
    } catch (Error const&) {
        throw;
    } catch (std::exception const& failure) {
        throw Error(ErrorCode::InvalidArgument, "cannot convert material '" + material->name + "' of '" +
                    Utf8(path) + "': " + failure.what());
    }
    return result;
}

} // namespace prism::obj
