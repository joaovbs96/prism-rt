// Repairs of values and types: colour-space names, inputs whose type or name
// contradicts their definition, connections between types, matrix primvar
// readers, colour transforms of several filename inputs, image defaults,
// uniform colours.
#include "repairs.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <format>
#include <optional>
#include <set>

namespace materialx_repairs {

namespace {

// MaterialX names for the color spaces assets spell after OCIO configs
// (ACES studio config roles, Houdini, RenderMan); unknown names would leave
// their textures unconverted.
std::string CanonicalColorSpace(std::string const& name)
{
    std::string key;
    for (char c : name) key += char(std::tolower(static_cast<unsigned char>(c)));
    static const std::pair<const char*, const char*> aliases[] = {
        {"srgb_tx", "srgb_texture"}, {"srgb", "srgb_texture"}, {"srgb - texture", "srgb_texture"},
        {"utility - srgb - texture", "srgb_texture"}, {"srgb texture", "srgb_texture"},
        {"srgb_rec709_scene", "srgb_texture"}, {"srgb encoded rec.709 (srgb)", "srgb_texture"},
        // Data is never converted: MaterialX has no transform from "none" into
        // any working space (lin_rec709 would convert into ACEScg).
        {"raw", "none"}, {"utility - raw", "none"}, {"non-color", "none"},
        {"data", "none"}, {"linear", "lin_rec709"}, {"lin_srgb", "lin_rec709"},
        {"lin_rec709_srgb", "lin_rec709"},
        {"linear rec.709 (srgb)", "lin_rec709"}, {"lin_rec709_scene", "lin_rec709"},
        {"utility - linear - srgb", "lin_rec709"}, {"scene-linear rec.709-srgb", "lin_rec709"},
        {"acescg", "acescg"}, {"aces - acescg", "acescg"}, {"lin_ap1", "acescg"},
        {"lin_ap1_scene", "acescg"}, {"acescg (lin_ap1)", "acescg"},
        {"g22_rec709", "g22_rec709"}, {"g18_rec709", "g18_rec709"},
        {"lin_displayp3", "lin_displayp3"}, {"srgb_displayp3", "srgb_displayp3"},
        {"lin_p3d65", "lin_displayp3"}, {"lin_p3d65_scene", "lin_displayp3"},
        {"linear p3-d65", "lin_displayp3"}, {"linear display p3", "lin_displayp3"},
        {"lin_rec2020", "lin_rec2020"}, {"lin_rec2020_scene", "lin_rec2020"}, {"linear rec.2020", "lin_rec2020"},
        {"utility - linear - rec.2020", "lin_rec2020"},
        {"lin_ap0", "lin_ap0"}, {"lin_ap0_scene", "lin_ap0"}, {"aces2065-1", "lin_ap0"},
        {"aces - aces2065-1", "lin_ap0"},
        // MaterialX's own aliases (its default colour management remaps them
        // when it generates; canonical here, so they count as known).
        {"gamma18", "g18_rec709"}, {"gamma22", "g22_rec709"}, {"gamma24", "rec709_display"},
        {"g18_rec709_scene", "g18_rec709"}, {"g22_rec709_scene", "g22_rec709"},
        {"g24_rec709_scene", "rec709_display"}, {"g22_ap1_scene", "g22_ap1"},
        {"srgb_p3d65_scene", "srgb_displayp3"}, {"lin_adobergb_scene", "lin_adobergb"},
        {"g22_adobergb_scene", "adobergb"},
    };
    for (auto const& [alias, canonical] : aliases)
        if (key == alias) return canonical;
    return name;
}

// Inputs connected to a node output of another type (for example a color3
// image driving open_pbr_surface.geometry_opacity) fail validation; insert
// the extract/convert node the connection implies.
MaterialX::NodePtr AddAdapter(MaterialX::GraphElementPtr const& graph, std::string const& from,
                              std::string const& to, std::string const& upstream, std::string const& baseName)
{
    static const std::vector<std::string> vectors = {"color3", "color4", "vector2", "vector3", "vector4"};
    const bool fromVector = std::find(vectors.begin(), vectors.end(), from) != vectors.end();
    const bool extract = to == "float" && fromVector;
    const bool scalar = from == "float" || from == "integer" || from == "boolean";
    const bool convert = (std::find(vectors.begin(), vectors.end(), to) != vectors.end() &&
                          (scalar || fromVector)) ||
        (to == "float" && (from == "integer" || from == "boolean"));
    if (!extract && !convert) return nullptr;
    auto adapter = graph->addNode(extract ? "extract" : "convert",
                                  graph->createValidChildName(baseName + "_as_" + to), to);
    adapter->addInput("in", from)->setNodeName(upstream);
    if (extract) adapter->setInputValue("index", 0);
    return adapter;
}

int ComponentCount(std::string const& type)
{
    if (type == "float" || type == "integer" || type == "boolean") return 1;
    if (type == "vector2") return 2;
    if (type == "color3" || type == "vector3") return 3;
    if (type == "color4" || type == "vector4") return 4;
    return 0;
}

// A value written for another type, read as `type` (empty: not convertible).
std::string ConvertValueString(std::string const& value, std::string const& type)
{
    std::vector<std::string> parts;
    size_t begin = 0;
    for (;;) {
        const size_t comma = value.find(',', begin);
        std::string part = value.substr(begin, comma == std::string::npos ? std::string::npos : comma - begin);
        part.erase(0, part.find_first_not_of(" \t"));
        part.erase(part.find_last_not_of(" \t") + 1);
        parts.push_back(part);
        if (comma == std::string::npos) break;
        begin = comma + 1;
    }
    if (type == "boolean") {
        if (parts.size() != 1) return {};
        if (parts[0] == "true" || parts[0] == "false") return parts[0];
        try { return std::stod(parts[0]) != 0.0 ? "true" : "false"; } catch (...) { return {}; }
    }
    if (type == "integer") {
        if (parts.size() != 1) return {};
        // Out of an int's range (or NaN, inf) is not an integer: converting it is undefined.
        try {
            const double number = std::stod(parts[0]);
            if (!(number > double(INT_MIN) - 1.0 && number < double(INT_MAX) + 1.0)) return {};
            return std::to_string(int(number));
        } catch (...) { return {}; }
    }
    const int count = ComponentCount(type);
    if (!count) return {};
    for (auto const& part : parts) {
        try { (void)std::stod(part); } catch (...) { return {}; }
    }
    if (int(parts.size()) == count) return value;
    if (parts.size() == 1) {
        std::string result = parts[0];
        for (int i = 1; i < count; ++i) result += ", " + parts[0];
        return result;
    }
    if (count == 1) return parts[0];
    return {};
}

// An integer input's value named by its declaration's enum (UsdPreviewSurface's
// opacityMode "transparent" / "presence", which USD authors as a token and
// MaterialX declares as an integer with enum names and enumvalues).
std::string EnumValueString(const MaterialX::InputPtr& declared, const std::string& name)
{
    const std::vector<std::string> names =
        MaterialX::splitString(declared->getAttribute(MaterialX::ValueElement::ENUM_ATTRIBUTE), ",");
    const std::vector<std::string> values =
        MaterialX::splitString(declared->getAttribute(MaterialX::ValueElement::ENUM_VALUES_ATTRIBUTE), ",");
    const std::string key = MaterialX::trimSpaces(name);
    for (size_t i = 0; i < names.size(); ++i) {
        if (MaterialX::trimSpaces(names[i]) != key) continue;
        if (values.empty()) return std::to_string(i);
        return i < values.size() ? MaterialX::trimSpaces(values[i]) : std::string();
    }
    return {};
}

// The definition a node without an explicit (or known) nodedef gets, as
// Node::getNodeDef picks it: its category and output type, and its version
// (the default version when it names none); empty when that is ambiguous
// (convert has one definition per input type for the same output type).
MaterialX::NodeDefPtr DeclaredNodeDef(const MaterialX::DocumentPtr& doc, const MaterialX::DocumentPtr& library,
                                      const MaterialX::NodePtr& node)
{
    if (node->hasNodeDefString()) {
        if (auto nodedef = library->getNodeDef(node->getNodeDefString())) return nodedef;
        if (auto nodedef = doc->getNodeDef(node->getNodeDefString())) return nodedef;
    }
    std::vector<MaterialX::NodeDefPtr> candidates = library->getMatchingNodeDefs(node->getCategory());
    auto local = doc->getMatchingNodeDefs(node->getCategory());
    candidates.insert(candidates.end(), local.begin(), local.end());
    MaterialX::NodeDefPtr nodedef;
    int matches = 0;
    for (auto const& candidate : candidates)
        if (candidate->getType() == node->getType() && candidate->isVersionCompatible(node->getVersionString())) {
            nodedef = candidate;
            ++matches;
        }
    return matches == 1 ? nodedef : nullptr;
}

} // namespace

// USD's UsdPrimvarReader_matrix has no MaterialX counterpart (MaterialX
// 1.39.5 leaves ND_UsdPrimvarReader_matrix44 commented out: "Getting primvar
// of matrix type is not supported"). hdMtlx then finds no definition for
// ND_UsdPrimvarReader_matrix and writes a node of another category and type
// ("surface", surfaceshader) that nothing can generate, and the material
// renders as the error material. Such a reader becomes a constant of its
// fallback (identity by default), as when the primvar is missing, with a
// warning.
void ReplaceMatrixPrimvarReaders(const MaterialX::DocumentPtr& doc, const MaterialX::DocumentPtr& library)
{
    if (!library) return;
    const std::string name = "ND_UsdPrimvarReader_matrix";
    if (library->getNodeDef(name) || doc->getNodeDef(name) || !library->getNodeDef("ND_constant_matrix44")) return;
    std::vector<MaterialX::NodePtr> nodes;
    for (auto element : doc->traverseTree())
        if (auto node = element->asA<MaterialX::Node>(); node && node->getNodeDefString() == name)
            nodes.push_back(node);
    for (auto const& node : nodes) {
        std::string fallback = "1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1";
        // An authored fallback: a constant matrix (sixteen numbers).
        if (auto input = node->getInput("fallback"); input && input->hasValueString() && !input->hasNodeName() &&
            !input->hasNodeGraphString() && !input->hasInterfaceName()) {
            const std::string value = input->getValueString();
            if (std::count(value.begin(), value.end(), ',') == 15) fallback = value;
        }
        for (auto const& input : node->getInputs()) node->removeInput(input->getName());
        node->setCategory("constant");
        node->setType("matrix44");
        node->setNodeDefString("ND_constant_matrix44");
        node->addInput("value", "matrix44")->setValueString(fallback);
        std::cerr << "[MaterialX] WARNING: " << node->getNamePath()
                  << ": MaterialX cannot read matrix primvars (UsdPrimvarReader_matrix); using its fallback\n";
    }
}

// Inputs whose type contradicts their node definition (hdMtlx types a
// shader input after the graph output feeding it, and some exporters write
// vector parameters as strings, flags as integers or enum names for
// integers) get their declared type; values are converted, and a graph
// output feeding them gets the extract/convert node the connection implies.
//
// Inputs the definition does not declare make MaterialX find no definition
// for a node that does not name one (Node::getNodeDef matches the inputs),
// and the material fails. open_pbr_surface's geometry inputs
// written under standard_surface's names (normal, tangent, coat_normal,
// thin_walled) take OpenPBR's names (the Typhoon suite's bump test connects
// `normal`, and Typhoon renders its bump); other undeclared inputs are
// dropped with a warning.
void FixDeclaredInputTypes(const MaterialX::DocumentPtr& doc, const MaterialX::DocumentPtr& library)
{
    if (!library) return;
    std::vector<MaterialX::NodePtr> nodes;
    for (auto element : doc->traverseTree())
        if (auto node = element->asA<MaterialX::Node>()) nodes.push_back(node);
    for (auto const& node : nodes) {
        MaterialX::NodeDefPtr nodedef = DeclaredNodeDef(doc, library, node);
        if (!nodedef) continue;
        for (auto input : node->getInputs()) {
            auto declared = nodedef->getActiveInput(input->getName());
            // (A node naming its definition gets it whatever its inputs.)
            if (!declared && node->hasNodeDefString()) continue;
            if (!declared) {
                const std::string name = input->getName();
                const std::string renamed = "geometry_" + name;
                auto geometry = node->getCategory() == "open_pbr_surface" &&
                        (name == "normal" || name == "tangent" || name == "coat_normal" || name == "thin_walled")
                    ? nodedef->getActiveInput(renamed) : nullptr;
                if (geometry && !node->getInput(renamed)) {
                    input->setName(renamed);
                    declared = geometry;
                    std::cerr << "[MaterialX] " << node->getNamePath() << ": input '" << name << "' read as '"
                              << renamed << "'\n";
                } else {
                    std::cerr << "[MaterialX] WARNING: " << node->getNamePath() << " has no input '" << name
                              << "' (" << nodedef->getName() << "); ignored\n";
                    node->removeInput(name);
                    continue;
                }
            }
            if (declared->getType() == input->getType()) continue;
            const std::string from = input->getType(), to = declared->getType();
            auto graphElement = node->getParent() ? node->getParent()->asA<MaterialX::GraphElement>() : nullptr;
            auto graph = input->hasNodeGraphString() ? doc->getNodeGraph(input->getNodeGraphString()) : nullptr;
            auto output = graph && input->hasOutputString() ? graph->getOutput(input->getOutputString()) : nullptr;
            if (output && output->getType() == from && output->hasNodeName()) {
                auto adapter = AddAdapter(graph, from, to, output->getNodeName(), output->getNodeName());
                if (!adapter) continue;
                // The output of a node with several moves to the adapter's input.
                if (output->hasOutputString()) {
                    adapter->getInput("in")->setOutputString(output->getOutputString());
                    output->removeAttribute(MaterialX::PortElement::OUTPUT_ATTRIBUTE);
                }
                output->setNodeName(adapter->getName());
                output->setType(to);
                ++tRepairs.connectionTypes;
            } else if (input->hasNodeName()) {
                // Connected within the graph: FixConnectionTypes then adapts
                // an upstream of another type.
                auto upstream = graphElement ? graphElement->getNode(input->getNodeName()) : nullptr;
                if (!upstream) continue;
            } else if (input->hasValueString()) {
                std::string value = ConvertValueString(input->getValueString(), to);
                if (value.empty() && to == "integer") value = EnumValueString(declared, input->getValueString());
                if (value.empty()) continue;
                input->setValueString(value);
            } else if (input->hasInterfaceName()) {
                continue;
            }
            input->setType(to);
            if (VerboseMdl())
                std::cout << "[MaterialX] " << from << " input " << input->getNamePath()
                          << " retyped to its declared " << to << "\n";
        }
    }
}

void FixConnectionTypes(const MaterialX::DocumentPtr& doc)
{
    struct Fix {
        MaterialX::InputPtr input;
        MaterialX::NodePtr upstream;
        MaterialX::ElementPtr graph;
    };
    std::vector<Fix> fixes;
    for (auto element : doc->traverseTree()) {
        auto input = element->asA<MaterialX::Input>();
        if (!input || !input->hasNodeName() || input->hasOutputString()) continue;
        auto node = input->getParent() ? input->getParent()->asA<MaterialX::Node>() : nullptr;
        if (!node) continue;
        auto graph = node->getParent();
        auto graphElement = graph ? graph->asA<MaterialX::GraphElement>() : nullptr;
        auto upstream = graphElement ? graphElement->getNode(input->getNodeName()) : nullptr;
        if (!upstream || upstream->getType() == input->getType() ||
            upstream->getType() == MaterialX::MULTI_OUTPUT_TYPE_STRING) continue;
        fixes.push_back({input, upstream, graph});
    }
    for (auto const& fix : fixes) {
        const std::string from = fix.upstream->getType(), to = fix.input->getType();
        auto adapter = AddAdapter(fix.graph->asA<MaterialX::GraphElement>(), from, to, fix.upstream->getName(),
                                  fix.upstream->getName());
        if (!adapter) continue;
        fix.input->setNodeName(adapter->getName());
        ++tRepairs.connectionTypes;
        if (VerboseMdl())
            std::cout << "[MaterialX] " << from << " output of " << fix.upstream->getNamePath() << " feeds "
                      << to << " input " << fix.input->getNamePath() << "; inserted " << adapter->getCategory()
                      << "\n";
    }
}

void NormalizeColorSpaces(const MaterialX::DocumentPtr& doc, const MaterialX::DocumentPtr& library)
{
    const std::string& attribute = MaterialX::Element::COLOR_SPACE_ATTRIBUTE;
    // The spaces the colour management library converts (its
    // <space>_to_lin_rec709 transforms) and the two it needs none for. A tag
    // outside them is not converted: it becomes "none", which every MaterialX
    // version passes through (1.39.6's generator fails on a transform it does
    // not know; 1.39.5's left it out), and is reported once per input.
    std::set<std::string> known{"lin_rec709", "none"};
    if (library) {
        const std::string suffix = "_to_lin_rec709";
        for (auto const& nodeDef : library->getNodeDefs()) {
            const std::string node = nodeDef->getNodeString();
            if (node.size() > suffix.size() && node.ends_with(suffix))
                known.insert(node.substr(0, node.size() - suffix.size()));
        }
    }
    // A library without colour transforms (no colour management library
    // loaded) cannot tell which spaces convert: tags are only canonicalised.
    const bool judged = known.size() > 2;
    std::set<std::string> warned;
    // The canonical name of `value`, or "none" for a space the library does
    // not convert (reported).
    auto resolve = [&](std::string const& value, MaterialX::ElementPtr const& element) {
        std::string space = CanonicalColorSpace(value);
        if (!judged || space.empty() || known.count(space)) return space;
        if (warned.insert(space + "|" + element->getNamePath()).second)
            std::cerr << "[MaterialX] WARNING: unknown colour space '" << space << "' on " << element->getNamePath()
                      << ": its values are not converted (known spaces: lin_rec709, lin_rec2020, lin_p3d65, "
                         "lin_ap0, acescg, lin_adobergb, srgb_texture, g22_rec709, ...)\n";
        return std::string("none");
    };
    if (doc->hasAttribute(attribute)) doc->setAttribute(attribute, resolve(doc->getAttribute(attribute), doc));
    for (auto element : doc->traverseTree()) {
        if (!element->hasAttribute(attribute)) continue;
        const std::string value = element->getAttribute(attribute);
        const std::string canonical = resolve(value, element);
        if (canonical != value) {
            element->setAttribute(attribute, canonical);
            if (VerboseMdl())
                std::cout << "[MaterialX] color space '" << value << "' read as '" << canonical
                          << "' at " << element->getNamePath() << "\n";
        }
    }
}

// MaterialX 1.39.5's shader generator converts the colour output of a node
// whose filename inputs carry a colour space (the node is converted as a
// whole, not image by image), and it does so once per such input
// (ShaderGraph::applyInputTransforms). A node with several, such as
// triplanarprojection (filex, filey, filez), gets several transform nodes
// with one name; adding the second frees the first while the output still
// lists its input, and ShaderGraph::finalize crashes (use after free in
// ShaderInput::breakConnection). Upstream MaterialX keeps the first request
// for an output since then. Do the same: the first filename input keeps its
// colour space, the others are tagged "none", which the generator skips.
void KeepOneOutputColorTransform(const MaterialX::DocumentPtr& doc)
{
    std::vector<MaterialX::NodePtr> nodes;
    for (auto element : doc->traverseTree())
        if (auto node = element->asA<MaterialX::Node>()) nodes.push_back(node);
    for (auto const& node : nodes) {
        const std::string& type = node->getType();
        if (type != "color3" && type != "color4" && type != MaterialX::MULTI_OUTPUT_TYPE_STRING) continue;
        std::vector<MaterialX::InputPtr> tagged;
        for (auto const& input : node->getInputs()) {
            if (input->getType() != MaterialX::FILENAME_TYPE_STRING) continue;
            if (!input->hasValueString() && !input->hasInterfaceName()) continue;
            const std::string space = input->getActiveColorSpace();
            if (!space.empty() && space != "none") tagged.push_back(input);
        }
        if (tagged.size() < 2) continue;
        const std::string kept = tagged.front()->getActiveColorSpace();
        for (size_t i = 1; i < tagged.size(); ++i) {
            const std::string space = tagged[i]->getActiveColorSpace();
            if (space != kept)
                std::cerr << "[MaterialX] WARNING: " << node->getNamePath() << " converts its output from '" << kept
                          << "' (its " << tagged.front()->getName() << "), not from " << tagged[i]->getName()
                          << "'s '" << space << "'\n";
            tagged[i]->setColorSpace("none");
        }
        if (VerboseMdl())
            std::cout << "[MaterialX] " << node->getNamePath() << ": one colour transform from '" << kept
                      << "' for its " << tagged.size() << " filename inputs\n";
    }
}

// The specification gives an image's default value its own colour space,
// converted into the working space on its own, apart from the file's. MaterialX
// 1.39.5's shader generator converts the node's output from the file's colour
// space instead (ShaderGraph::applyInputTransforms), so a default is
// converted once from its own space and again from the file's. A node with an
// empty file (one the loaders could not find or read) has no image to decode:
// its filename inputs are tagged "none", which the generator skips, and its
// output is the default converted once.
void SkipEmptyImageColorTransform(const MaterialX::DocumentPtr& doc)
{
    for (auto element : doc->traverseTree()) {
        auto node = element->asA<MaterialX::Node>();
        if (!node) continue;
        const std::string& type = node->getType();
        if (type != "color3" && type != "color4" && type != MaterialX::MULTI_OUTPUT_TYPE_STRING) continue;
        for (auto const& input : node->getInputs()) {
            if (input->getType() != MaterialX::FILENAME_TYPE_STRING || !input->hasValueString() ||
                input->hasInterfaceName() || !input->getValueString().empty())
                continue;
            const std::string space = input->getActiveColorSpace();
            if (space.empty() || space == "none") continue;
            input->setColorSpace("none");
            if (VerboseMdl())
                std::cout << "[MaterialX] " << input->getNamePath() << " is empty: no colour transform from '"
                          << space << "' on its node's output\n";
        }
    }
}

namespace {

// A 3 x 3 matrix, row-major, multiplying a row vector as MaterialX's
// transformmatrix does: out[i] = sum_j in[j] * m[j * 3 + i].
using Matrix3d = std::array<double, 9>;
constexpr Matrix3d kIdentity3{1, 0, 0, 0, 1, 0, 0, 0, 1};

std::array<double, 3> Times(std::array<double, 3> const& v, Matrix3d const& m)
{
    return {v[0] * m[0] + v[1] * m[3] + v[2] * m[6], v[0] * m[1] + v[1] * m[4] + v[2] * m[7],
            v[0] * m[2] + v[1] * m[5] + v[2] * m[8]};
}

std::optional<Matrix3d> Inverse(Matrix3d const& m)
{
    const double c00 = m[4] * m[8] - m[5] * m[7], c01 = m[5] * m[6] - m[3] * m[8], c02 = m[3] * m[7] - m[4] * m[6];
    const double det = m[0] * c00 + m[1] * c01 + m[2] * c02;
    if (!(std::abs(det) > 1e-12)) return std::nullopt;
    const double s = 1.0 / det;
    return Matrix3d{c00 * s, (m[2] * m[7] - m[1] * m[8]) * s, (m[1] * m[5] - m[2] * m[4]) * s,
                    c01 * s, (m[0] * m[8] - m[2] * m[6]) * s, (m[2] * m[3] - m[0] * m[5]) * s,
                    c02 * s, (m[1] * m[6] - m[0] * m[7]) * s, (m[0] * m[4] - m[1] * m[3]) * s};
}

// The colour management library's decode of a space into lin_rec709
// (cmlib's NG_<space>_to_lin_rec709_color3): a curve per channel, then the
// matrix of the named graph (none: identity).
struct CmlibDecode {
    enum class Curve { Linear, Srgb, Gamma } curve = Curve::Linear;
    double gamma = 1.0;
    const char* matrixGraph = nullptr;
};

std::optional<CmlibDecode> FindCmlibDecode(std::string const& space)
{
    using C = CmlibDecode::Curve;
    if (space == "lin_rec709") return CmlibDecode{};
    if (space == "acescg") return CmlibDecode{C::Linear, 1.0, "NG_acescg_to_lin_rec709_color3"};
    if (space == "lin_adobergb") return CmlibDecode{C::Linear, 1.0, "NG_lin_adobergb_to_lin_rec709_color3"};
    if (space == "lin_displayp3") return CmlibDecode{C::Linear, 1.0, "NG_lin_displayp3_to_lin_rec709_color3"};
    if (space == "lin_rec2020") return CmlibDecode{C::Linear, 1.0, "NG_lin_rec2020_to_lin_rec709_color3"};
    if (space == "lin_ap0") return CmlibDecode{C::Linear, 1.0, "NG_lin_ap0_to_lin_rec709_color3"};
    if (space == "srgb_texture") return CmlibDecode{C::Srgb, 1.0, nullptr};
    if (space == "srgb_displayp3") return CmlibDecode{C::Srgb, 1.0, "NG_lin_displayp3_to_lin_rec709_color3"};
    if (space == "g18_rec709") return CmlibDecode{C::Gamma, 1.8, nullptr};
    if (space == "g22_rec709") return CmlibDecode{C::Gamma, 2.2, nullptr};
    if (space == "rec709_display") return CmlibDecode{C::Gamma, 2.4, nullptr};
    if (space == "g22_ap1") return CmlibDecode{C::Gamma, 2.2, "NG_acescg_to_lin_rec709_color3"};
    if (space == "adobergb") return CmlibDecode{C::Gamma, 563.0 / 256.0, "NG_lin_adobergb_to_lin_rec709_color3"};
    return std::nullopt;
}

// The matrix constant of a library graph (the graphs above have one).
std::optional<Matrix3d> GraphMatrix(MaterialX::DocumentPtr const& library, const char* graphName)
{
    if (!graphName) return kIdentity3;
    auto graph = library ? library->getNodeGraph(graphName) : nullptr;
    if (!graph) return std::nullopt;
    for (auto const& node : graph->getNodes()) {
        if (node->getCategory() != "constant" || node->getType() != "matrix33") continue;
        auto value = node->getInputValue("value");
        if (!value) continue;
        const auto m = value->asA<MaterialX::Matrix33>();
        Matrix3d out{};
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) out[r * 3 + c] = m[r][c];
        return out;
    }
    return std::nullopt;
}

// `space` to lin_rec709, as the library decodes it.
bool DecodeToRec709(MaterialX::DocumentPtr const& library, std::string const& space, std::array<double, 3>& rgb)
{
    const auto decode = FindCmlibDecode(space);
    const auto matrix = decode ? GraphMatrix(library, decode->matrixGraph) : std::nullopt;
    if (!matrix) return false;
    for (double& c : rgb) {
        if (decode->curve == CmlibDecode::Curve::Srgb)
            c = c > 0.04045 ? std::pow(std::max(c + 0.055, 0.0) / 1.055, 2.4) : c / 12.92;
        else if (decode->curve == CmlibDecode::Curve::Gamma)
            c = std::pow(std::max(c, 0.0), decode->gamma);
    }
    rgb = Times(rgb, *matrix);
    return true;
}

// lin_rec709 to `space`: the value the library decodes into `rgb`. False
// when there is none (a gamma curve cannot reach a negative value).
bool EncodeFromRec709(MaterialX::DocumentPtr const& library, std::string const& space, std::array<double, 3>& rgb)
{
    const auto decode = FindCmlibDecode(space);
    const auto matrix = decode ? GraphMatrix(library, decode->matrixGraph) : std::nullopt;
    const auto inverse = matrix ? Inverse(*matrix) : std::nullopt;
    if (!inverse) return false;
    rgb = Times(rgb, *inverse);
    for (double& c : rgb) {
        if (decode->curve == CmlibDecode::Curve::Srgb) {
            c = c > 0.04045 / 12.92 ? 1.055 * std::pow(c, 1.0 / 2.4) - 0.055 : c * 12.92;
        } else if (decode->curve == CmlibDecode::Curve::Gamma) {
            if (c < -1e-7) return false;
            c = std::pow(std::max(c, 0.0), 1.0 / decode->gamma);
        }
    }
    return true;
}

} // namespace

// An image whose address mode is "constant" returns its default outside
// [0, 1] (MaterialX's mx_image_* in MDL), and the generator converts that
// default from the file's colour space on the node's output as well as from
// its own (see SkipEmptyImageColorTransform). The specification converts it
// from its own only. The default is a constant, so it is stored as the value
// the file's transform turns into the default converted from its own space,
// tagged with the working space (no transform of its own): the generator's
// transforms are the library's decode into lin_rec709 followed by the working
// space's matrix, so in lin_rec709 terms that value is the file space's
// encoding of the default's decode. The stored default names the file's
// space in DocumentLoader::kFileSpaceDefaultAttribute, for a reader that
// changes the file's tag (MDLGenerator::predecodeSrgbImages). Defaults the
// library cannot reach (a gamma-encoded file below zero) and connected
// defaults are left as they are.
void ConvertConstantAddressDefaults(const MaterialX::DocumentPtr& doc, const MaterialX::DocumentPtr& library,
                                    const DocumentLoader::UniformColorConversion& conversion)
{
    if (!conversion.convert || conversion.target.empty()) return;
    const std::string& target = conversion.target;
    // The working space's matrix to lin_rec709 (the inverse of the unit
    // colours converted from it), when a default in the working space needs it.
    std::optional<std::optional<Matrix3d>> toRec709;
    auto workingToRec709 = [&]() -> std::optional<Matrix3d> {
        if (toRec709) return *toRec709;
        Matrix3d fromRec709{};
        bool converted = true;
        for (int k = 0; k < 3 && converted; ++k) {
            std::array<float, 3> unit{};
            unit[k] = 1.0f;
            converted = conversion.convert("lin_rec709", unit);
            for (int i = 0; i < 3; ++i) fromRec709[k * 3 + i] = unit[i];
        }
        toRec709 = converted ? Inverse(fromRec709) : std::nullopt;
        return *toRec709;
    };
    for (auto element : doc->traverseTree()) {
        auto node = element->asA<MaterialX::Node>();
        if (!node) continue;
        const std::string& type = node->getType();
        if (type != "color3" && type != "color4") continue;
        bool constantMode = false;
        for (const char* mode : {"uaddressmode", "vaddressmode"}) {
            auto input = node->getInput(mode);
            constantMode = constantMode || (input && input->getValueString() == "constant");
        }
        auto fallback = node->getInput("default");
        if (!constantMode || !fallback || fallback->getType() != type || IsBound(fallback) || !fallback->getValue())
            continue;
        MaterialX::InputPtr file;
        for (auto const& input : node->getInputs())
            if (input->getType() == MaterialX::FILENAME_TYPE_STRING) file = input;
        if (!file || file->hasInterfaceName() || file->getValueString().empty()) continue;
        const std::string fileSpace = file->getActiveColorSpace();
        if (fileSpace.empty() || fileSpace == "none" || fileSpace == target) continue;

        std::array<double, 3> rgb{};
        float alpha = 1.0f;
        if (type == "color3") {
            const auto value = fallback->getValue()->asA<MaterialX::Color3>();
            rgb = {value[0], value[1], value[2]};
        } else {
            const auto value = fallback->getValue()->asA<MaterialX::Color4>();
            rgb = {value[0], value[1], value[2]};
            alpha = value[3];
        }
        const std::array<double, 3> authored = rgb;
        // The default in lin_rec709 as the specification converts it.
        const std::string ownSpace = fallback->getActiveColorSpace();
        bool decoded = false;
        if (ownSpace.empty() || ownSpace == "none" || ownSpace == target) {
            const auto matrix = workingToRec709();
            if (matrix) rgb = Times(rgb, *matrix);
            decoded = matrix.has_value();
        } else {
            decoded = DecodeToRec709(library, ownSpace, rgb);
        }
        if (!decoded || !EncodeFromRec709(library, fileSpace, rgb)) {
            std::cerr << "[MaterialX] WARNING: " << fallback->getNamePath() << " cannot be stored in '" << fileSpace
                      << "': outside [0, 1] the image returns it converted from '" << fileSpace << "' as well\n";
            continue;
        }
        if (type == "color3") fallback->setValue(MaterialX::Color3(float(rgb[0]), float(rgb[1]), float(rgb[2])));
        else fallback->setValue(MaterialX::Color4(float(rgb[0]), float(rgb[1]), float(rgb[2]), alpha));
        fallback->setColorSpace(target);
        fallback->setAttribute(DocumentLoader::kFileSpaceDefaultAttribute, fileSpace);
        if (VerboseMdl())
            std::cout << std::format("[MaterialX] {} stored in {}: ({:.9g}, {:.9g}, {:.9g}) -> ({:.9g}, {:.9g}, {:.9g})\n",
                                     fallback->getNamePath(), fileSpace, authored[0], authored[1], authored[2], rgb[0],
                                     rgb[1], rgb[2]);
    }
}

// A constant colour on a uniform input (by the node's definition) that the
// generator would transform into the working space: the generated transform
// is varying and cannot feed the uniform MDL parameter. Convert the value
// here and tag it with the working space instead. The generator transforms
// lin_rec709 and the spaces of the library's <space>_to_lin_rec709 nodes
// (ColorTransformLibrary in mdl_generator.cpp); others it leaves as they are,
// and so does this.
void ConvertUniformColors(const MaterialX::DocumentPtr& doc,
                          const DocumentLoader::UniformColorConversion& conversion)
{
    if (!conversion.convert || conversion.target.empty()) return;
    std::vector<MaterialX::NodePtr> nodes;
    for (auto element : doc->traverseTree())
        if (auto node = element->asA<MaterialX::Node>()) nodes.push_back(node);
    for (auto const& node : nodes) {
        const MaterialX::NodeDefPtr definition = node->getNodeDef();
        if (!definition) continue;
        for (auto const& input : node->getInputs()) {
            const std::string& type = input->getType();
            if ((type != "color3" && type != "color4") || IsBound(input) || !input->getValue()) continue;
            const MaterialX::InputPtr declaration = definition->getActiveInput(input->getName());
            if (!declaration || !declaration->getIsUniform()) continue;
            const std::string space = input->getActiveColorSpace();
            if (space.empty() || space == "none" || space == conversion.target) continue;
            if (space != "lin_rec709" &&
                doc->getMatchingNodeDefs(space + "_to_lin_rec709").empty())
                continue;
            std::array<float, 3> rgb{};
            float alpha = 1.0f;
            if (type == "color3") {
                const auto value = input->getValue()->asA<MaterialX::Color3>();
                rgb = {value[0], value[1], value[2]};
            } else {
                const auto value = input->getValue()->asA<MaterialX::Color4>();
                rgb = {value[0], value[1], value[2]};
                alpha = value[3];
            }
            const std::array<float, 3> authored = rgb;
            if (!conversion.convert(space, rgb)) {
                std::cerr << "[MaterialX] WARNING: cannot convert " << input->getNamePath() << " from '" << space
                          << "' to the working space; it is a uniform input, so its colour transform will "
                             "not compile\n";
                continue;
            }
            if (type == "color3") input->setValue(MaterialX::Color3(rgb[0], rgb[1], rgb[2]));
            else input->setValue(MaterialX::Color4(rgb[0], rgb[1], rgb[2], alpha));
            input->setColorSpace(conversion.target);
            if (VerboseMdl())
                std::cout << std::format("[MaterialX] uniform colour {} converted from {} to {}: "
                                         "({:.9g}, {:.9g}, {:.9g}) -> ({:.9g}, {:.9g}, {:.9g})\n",
                                         input->getNamePath(), space, conversion.target, authored[0],
                                         authored[1], authored[2], rgb[0], rgb[1], rgb[2]);
        }
    }
}

// Upstream MaterialX bug: standard_surface feeds base_color (reflectivity) and
// specular_color (edge colour) into artistic_ior, whose MDL translation clamps
// the reflectivity but not the edge colour, so values above one (e.g.
// physicallybased.info gold, specular_color.R = 1.001) extrapolate the
// conductor IOR below zero: a green disk at normal incidence. Both inputs are
// limited to [0, 0.9999]. open_pbr_surface uses a Schlick conductor and does
// not need this.
void ClampStandardSurfaceConductor(const MaterialX::DocumentPtr& doc)
{
    std::vector<MaterialX::NodePtr> surface_nodes;
    for (auto element : doc->traverseTree()) {
        auto node = element->asA<MaterialX::Node>();
        if (node && node->getCategory() == "standard_surface")
            surface_nodes.push_back(node);
    }
    for (auto node : surface_nodes) {
        for (const char* name : {"base_color", "specular_color"}) {
            auto input = node->getInput(name);
            if (!input) continue; // library defaults are in range

            const bool connected = input->hasAttribute("nodename") ||
                input->hasAttribute("nodegraph") || input->hasAttribute("interfacename");
            // Empty: an untagged value that DocumentLoader::TagUntaggedColors
            // left in the working space (the "working" untagged colour
            // policy); the default policy tagged it lin_rec709.
            const std::string& space = input->getActiveColorSpace();
            const bool working_space = space.empty() || space == "none" || space == "lin_rec709";

            if (!connected && working_space) {
                // Constant already in the working space: clamp in place.
                if (!input->getValue() || !input->getValue()->isA<MaterialX::Color3>())
                    continue;
                const MaterialX::Color3 orig = input->getValue()->asA<MaterialX::Color3>();
                MaterialX::Color3 c = orig;
                for (size_t i = 0; i < 3; ++i)
                    c[i] = std::clamp(c[i], 0.0f, 0.9999f);
                if (c != orig) {
                    input->setValue(c);
                    ++tRepairs.clamps;
                    if (VerboseMdl())
                        std::cout << std::format(
                            "[MaterialX] Clamped '{}.{}': ({:.4f},{:.4f},{:.4f}) -> ({:.4f},{:.4f},{:.4f})\n",
                            node->getNamePath(), name, orig[0], orig[1], orig[2], c[0], c[1], c[2]);
                }
                continue;
            }

            // Textures, graph connections, and constants that color
            // management will still transform (e.g. acescg) are only
            // known at shading time: move the binding onto a clamp
            // node so the limit applies after the conversion.
            auto parent = node->getParent()->asA<MaterialX::GraphElement>();
            if (!parent) continue;
            auto clamp = parent->addNode("clamp",
                parent->createValidChildName(node->getName() + "_" + name + "_clamp"), "color3");
            auto in = clamp->addInput("in", "color3");
            for (const char* attribute : {"value", "colorspace", "nodename", "nodegraph", "output", "interfacename"}) {
                if (input->hasAttribute(attribute)) {
                    in->setAttribute(attribute, input->getAttribute(attribute));
                    input->removeAttribute(attribute);
                }
            }
            clamp->setInputValue("high", MaterialX::Color3(0.9999f));
            input->setNodeName(clamp->getName());
            ++tRepairs.clamps;
            if (VerboseMdl())
                std::cout << "[MaterialX] Inserted clamp node on "
                          << node->getNamePath() << "." << name << "\n";
        }
    }
}
} // namespace materialx_repairs
