#include "cutout_textures.h"

#include "cache/cache.h"
#include "cache/disk_guard.h"
#include "cache/policy.h"
#include "core/utf8_path.h"
#include "material_udim.h"

#include <MaterialXCore/Material.h>
#include <MaterialXCore/Node.h>

#include <map>
#include <system_error>

namespace prism::materialx {
namespace {

namespace fs = std::filesystem;

// Gives `source` a second name. Its content never changes, so a file already
// there is the same one.
bool PublishAs(fs::path const& source, fs::path const& target)
{
    std::error_code error;
    const auto bytes = fs::file_size(source, error);
    if (error) return false;
    // Listed before it is looked at, so that no trim removes it before it is
    // used (src/cache/store.h).
    prism::cache::MarkUsed(target);
    if (fs::is_regular_file(target, error) && fs::file_size(target, error) == bytes) return true;
    fs::create_hard_link(source, target, error);
    if (!error) return true;
    if (fs::is_regular_file(target, error) && fs::file_size(target, error) == bytes) return true;
    auto ticket = prism::cache::BeginListedWrite(target, bytes, prism::cache::WriteClass::Required);
    if (!ticket.write()) return false;
    const fs::path temporary = Utf8Path(Utf8(target) + "." + std::to_string(prism::cache::CurrentProcessId()) + "." +
                                        std::to_string(prism::NextTemporaryFileSerial()) + ".tmp");
    fs::copy_file(source, temporary, fs::copy_options::overwrite_existing, error);
    if (!error) fs::rename(temporary, target, error);
    if (error) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        return fs::is_regular_file(target, ignored);
    }
    ticket.Written(bytes);
    return true;
}

struct DocumentGraph {
    using Node = MaterialX::NodePtr;

    static MaterialX::InputPtr input(Node const& node, char const* name)
    {
        MaterialX::InputPtr result = node->getInput(name);
        for (int depth = 0; result && result->hasInterfaceName() && depth < 16; ++depth)
            result = result->getInterfaceInput();
        return result;
    }
    static std::string category(Node const& node) { return node->getCategory(); }
    static std::pair<Node, std::string> source(Node const& node, char const* name)
    {
        const MaterialX::InputPtr from = input(node, name);
        if (!from) return {};
        if (from->hasNodeGraphString()) {
            const MaterialX::OutputPtr output = from->getConnectedOutput();
            return output ? std::pair{output->getConnectedNode(), output->getOutputString()}
                          : std::pair<Node, std::string>{};
        }
        return {from->getConnectedNode(), from->getOutputString()};
    }
    static bool has(Node const& node, char const* name) { return input(node, name) != nullptr; }
    // Of a colour with alpha, that alpha.
    static std::optional<float> number(Node const& node, char const* name)
    {
        const MaterialX::InputPtr from = input(node, name);
        const MaterialX::ValuePtr value = from && !source(node, name).first ? from->getValue() : nullptr;
        if (value && value->isA<float>()) return value->asA<float>();
        if (value && value->isA<int>()) return float(value->asA<int>());
        if (value && value->isA<MaterialX::Color4>()) return value->asA<MaterialX::Color4>()[3];
        if (value && value->isA<MaterialX::Vector4>()) return value->asA<MaterialX::Vector4>()[3];
        return std::nullopt;
    }
    static std::string text(Node const& node, char const* name)
    {
        const MaterialX::InputPtr from = input(node, name);
        return from ? from->getValueString() : std::string();
    }
    static std::string file(Node const& node) { return text(node, "file"); }
};

} // namespace

std::string PublishCutoutResource(fs::path const& directory, std::string const& name)
{
    std::string marked = cache::CutoutFileName(name);
    if (marked.empty()) return {};
    auto publish = [](fs::path const& file) {
        return PublishAs(file, file.parent_path() / Utf8Path(cache::CutoutFileName(Utf8(file.filename()))));
    };
    const fs::path file = directory / Utf8Path(name.substr(name.front() == '/' ? 1 : 0));
    if (name.find("<UDIM>") == std::string::npos) {
        if (!publish(file)) return {};
    } else {
        const auto tiles = FindUdimFiles(Utf8(file));
        if (tiles.empty()) return {};
        for (auto const& [tile, path] : tiles)
            if (!publish(path)) return {};
    }
    return marked;
}

size_t MarkCutoutTextures(MaterialX::DocumentPtr const& doc, std::string const& material,
                          std::function<std::string(std::string const&)> const& publish)
{
    const MaterialX::NodePtr node = doc ? doc->getNode(material) : nullptr;
    if (!node) return 0;
    std::set<std::string> files;
    for (auto const& shader : MaterialX::getShaderNodes(node)) CollectCutoutFiles(DocumentGraph{}, shader, &files);
    if (files.empty()) return 0;
    std::map<std::string, std::string> names;
    for (auto const& file : files)
        if (std::string name = publish(file); !name.empty()) names[file] = std::move(name);
    size_t changed = 0;
    for (auto const& element : doc->traverseTree()) {
        const auto input = element->asA<MaterialX::Input>();
        if (!input || input->getType() != MaterialX::FILENAME_TYPE_STRING) continue;
        const auto found = names.find(input->getValueString());
        if (found == names.end()) continue;
        input->setValueString(found->second);
        ++changed;
    }
    return changed;
}

} // namespace prism::materialx
