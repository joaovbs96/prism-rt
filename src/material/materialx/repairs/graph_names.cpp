// Node names the MDL generator cannot use: ones that repeat across the
// document's node graphs (and its top level), and ones that are no MDL
// identifiers.
#include "repairs.h"

#include <set>
#include <string>

std::string DocumentLoader::MultiOutputNodeName(const std::string& name)
{
    auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    std::string result = name;
    for (char& c : result)
        if (!letter(c) && !(c >= '0' && c <= '9')) c = '_';
    return result.empty() || letter(result.front()) ? result : "n" + result;
}

namespace materialx_repairs {

namespace {

// Renames nodes of `scope`, with the connections inside it following (a
// graph's own inputs are connected outside it).
void RenameNodes(const MaterialX::GraphElementPtr& scope,
                 const std::vector<std::pair<std::string, std::string>>& renames)
{
    for (auto const& [from, to] : renames) {
        scope->getNode(from)->setName(to);
        for (auto const& child : scope->getChildren()) {
            if (auto output = child->asA<MaterialX::Output>(); output && output->getNodeName() == from)
                output->setNodeName(to);
            if (auto element = child->asA<MaterialX::InterfaceElement>())
                for (auto const& input : element->getInputs())
                    if (input->getNodeName() == from) input->setNodeName(to);
        }
    }
}

} // namespace

// MaterialX's MDL generator keys the nodes it emits by name over the whole
// document, so two graphs that each hold a node of the same name (two "ramp4"
// nodes of a compound definition, say) make it emit one call that refers to
// the other graph's node and crash. Each later duplicate is renamed, with the
// connections inside its graph following; a graph's interface is untouched.
void MakeGraphNodeNamesUnique(const MaterialX::DocumentPtr& doc)
{
    std::set<std::string> used;
    for (auto const& node : doc->getNodes()) used.insert(node->getName());

    for (auto const& graph : doc->getNodeGraphs()) {
        if (!graph->getNodeDefString().empty()) continue;      // a definition's implementation has its own scope
        std::vector<std::pair<std::string, std::string>> renames;
        for (auto const& node : graph->getNodes()) {
            const std::string name = node->getName();
            if (!used.insert(name).second) {
                std::string unique = name + "__" + graph->getName();
                while (!used.insert(unique).second) unique += "_";
                renames.emplace_back(name, unique);
            }
        }
        RenameNodes(graph, renames);
    }
}

// MaterialX's MDL generator writes the result of a node with several outputs
// to a variable named after the node as it is ("_MainTex_result"), where it
// makes an identifier of every other name. Nodes with one output keep theirs.
void RenameMultiOutputNodes(const MaterialX::DocumentPtr& doc)
{
    std::vector<MaterialX::GraphElementPtr> scopes{doc};
    for (auto const& graph : doc->getNodeGraphs()) scopes.push_back(graph);
    std::set<std::string> used;
    for (auto const& scope : scopes)
        for (auto const& child : scope->getChildren()) used.insert(child->getName());

    for (auto const& scope : scopes) {
        std::vector<std::pair<std::string, std::string>> renames;
        for (auto const& node : scope->getNodes()) {
            if (node->getType() != MaterialX::MULTI_OUTPUT_TYPE_STRING) continue;
            std::string name = DocumentLoader::MultiOutputNodeName(node->getName());
            if (name == node->getName()) continue;
            while (!used.insert(name).second) name += "_";
            renames.emplace_back(node->getName(), name);
        }
        RenameNodes(scope, renames);
    }
}

} // namespace materialx_repairs
