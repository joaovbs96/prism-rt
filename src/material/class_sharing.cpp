#include "class_sharing.h"

#include "material/materialx/document_file.h"

#include <MaterialXCore/Document.h>

#include <algorithm>

namespace prism::material {

namespace {

std::string InputName(std::string const& path)
{
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

} // namespace

std::vector<SharedClasses::Kept> SharedClasses::assign(std::vector<Unit> const& units)
{
    std::lock_guard lock(m_mutex);
    std::vector<Kept> result(units.size());
    // The group a unit compiles in.
    struct Place {
        std::string key;
        size_t group = 0;
        bool placed = false;
    };
    std::vector<Place> places(units.size());
    std::map<std::string, std::vector<size_t>> fresh;
    for (size_t u = 0; u < units.size(); ++u) {
        auto const* probe = units[u].probe;
        if (!probe) continue;
        places[u].key = probe->key;
        auto const& parameters = probe->parameters;
        auto& groups = m_groups[probe->key];
        for (size_t g = 0; g < groups.size() && !places[u].placed; ++g) {
            bool agrees = groups[g].kept.size() == parameters.size();
            for (size_t i = 0; agrees && i < parameters.size(); ++i)
                agrees = groups[g].kept[i] || (parameters[i].value == groups[g].folded[i] &&
                                               !units[u].varying.contains(parameters[i].name));
            if (!agrees) continue;
            places[u].group = g;
            places[u].placed = result[u].joined = true;
        }
        if (!places[u].placed) fresh[probe->key].push_back(u);
    }
    for (auto const& [key, members] : fresh) {
        auto const& first = units[members.front()].probe->parameters;
        Group group;
        group.kept.assign(first.size(), 0);
        for (auto const& parameter : first) group.folded.push_back(parameter.value);
        for (size_t u : members)
            for (size_t i = 0; i < first.size(); ++i) {
                auto const& parameter = units[u].probe->parameters[i];
                if (parameter.resource || parameter.value != first[i].value ||
                    units[u].varying.contains(parameter.name))
                    group.kept[i] = 1;
            }
        auto& groups = m_groups[key];
        for (size_t u : members) {
            places[u].group = groups.size();
            places[u].placed = true;
            result[u].joined = members.size() > 1;
        }
        groups.push_back(std::move(group));
    }
    for (size_t u = 0; u < units.size(); ++u) {
        if (!places[u].placed) continue;
        Group const& group = m_groups[places[u].key][places[u].group];
        for (size_t i = 0; i < group.kept.size(); ++i) {
            if (!group.kept[i]) continue;
            auto const& parameter = units[u].probe->parameters[i];
            result[u].uniforms.insert(parameter.name);
            if (!parameter.path.empty()) result[u].inputs.insert(InputName(parameter.path));
        }
    }
    return result;
}

std::string ClassSignature(const std::string& mtlxPath)
{
    try {
        auto doc = MaterialX::createDocument();
        materialx::ReadDocumentFile(doc, mtlxPath);
        std::vector<std::string> lines;
        for (auto element : doc->traverseTree()) {
            auto node = element->asA<MaterialX::Node>();
            if (!node) continue;
            std::vector<std::string> connected;
            for (auto const& input : node->getInputs())
                if (input->hasNodeName() || input->hasNodeGraphString() || input->hasInterfaceName() ||
                    input->hasOutputString())
                    connected.push_back(input->getName());
            std::sort(connected.begin(), connected.end());
            std::string line = node->getCategory() + ":" + node->getType();
            for (auto const& name : connected) line += "," + name;
            lines.push_back(std::move(line));
        }
        std::sort(lines.begin(), lines.end());
        std::string signature;
        for (auto const& line : lines) signature += line + "\n";
        return signature;
    } catch (std::exception const&) {
        return {};
    }
}

} // namespace prism::material
