// Pruning of the closure branches a surface's constant inputs disable
// (DocumentLoader::PruneRules, PRISM_MATERIALX_PRUNE; docs/materialx_compatibility.md).
// Not a repair: the material keeps its scattering, only its graph becomes
// less code. The default rules leave images bit for bit as they were
// (DocumentLoader::PruneRules says which apply where); `layer` is opt-in.
//
// MaterialX's MDL generator publishes every input of the material's surface
// node as a material parameter, so with every class parameter a runtime
// argument (class compilation) the program keeps each lobe a zero weight
// disables: the coat, fuzz, transmission and subsurface code of an opaque
// plastic. With the parameters folded the MDL compiler drops most of them
// itself (df::weighted_layer, custom_curve_layer and fresnel_layer of weight
// 0 reduce to their base), but not a reflection layer whose Fresnel curve is
// zero, which is what open_pbr_surface's specular_weight 0 makes of its
// dielectric reflection (its IOR becomes exactly 1).
//
// The pass works on a private copy of the surface's genmdl graph
// (ClonePrivateGraph), with the surface's unbound inputs (authored constants
// or declared defaults) as constants:
//   mix       a BSDF/EDF/VDF mix of constant weight 0 is its bg, of weight 1
//             its fg (mx_mix_bsdf is df::weighted_layer(saturate(mix), fg, bg)
//             and mixes the IOR and the volume by the same weight);
//   sheen     a layer whose top is a sheen of constant weight 0 or a black
//             colour is its base (gltf_pbr's sheen colour normalised by its
//             zero maximum is NaN, so its weight never folds to 0 in MDL);
//   layer     a layer whose other top has a constant weight of 0 is its base
//             (the weight scales the whole top, whose IOR the library's
//             preserve_volume_ior ignores at weight 0). The scattering is the
//             same, its sampling not bit for bit: the library wraps a
//             dielectric's reflection layer in df::thin_film, which stays
//             around the base when only the layer folds away (opt-in);
//   unit-ior  a layer whose top is a reflection-only dielectric_bsdf of
//             constant IOR exactly 1 and no thin film is its base (the
//             library's mx_dielectric_bsdf reflects normal_refl
//             ((ior-1)/(ior+1))^2 = 0 and grazing_refl 0 there: a zero curve);
//   multiply  a BSDF multiplied by a constant white is the BSDF.
// Nodes no output reads any more are removed. The copy is named by its
// content (PublishPrivateGraph), so surfaces with the same pruned set share
// one MDL function and one class program.
#include "repairs.h"

#include <cmath>
#include <map>
#include <sstream>

namespace materialx_repairs {

namespace {

using Value = std::optional<std::vector<double>>;

Value ParseValue(const std::string& type, const std::string& text)
{
    if (text.empty()) return std::nullopt;
    if (type == "boolean") {
        if (text == "true") return std::vector<double>{1.0};
        if (text == "false") return std::vector<double>{0.0};
        return std::nullopt;
    }
    size_t components = 0;
    if (type == "float" || type == "integer") components = 1;
    else if (type == "vector2") components = 2;
    else if (type == "color3" || type == "vector3") components = 3;
    else if (type == "color4" || type == "vector4") components = 4;
    else return std::nullopt;
    std::vector<double> result;
    std::stringstream stream(text);
    std::string item;
    try {
        while (std::getline(stream, item, ',')) result.push_back(std::stod(item));
    } catch (...) {
        return std::nullopt;
    }
    if (result.size() != components) return std::nullopt;
    return result;
}

bool AllEqual(const Value& value, double expected)
{
    if (!value || value->empty()) return false;
    for (double v : *value)
        if (!(v == expected)) return false;
    return true;
}

// Constants of a private graph's nodes, given the surface instance's inputs.
class Evaluator
{
public:
    Evaluator(MaterialX::NodeGraphPtr graph, MaterialX::NodePtr instance)
        : m_graph(std::move(graph)), m_instance(std::move(instance))
    {
    }

    // The constant an input of a graph node carries, its declared default
    // when absent; empty when it is bound to anything not constant.
    Value input(const MaterialX::NodePtr& node, const std::string& name, int depth = 0)
    {
        if (depth > 64) return std::nullopt;
        auto port = node->getInput(name);
        if (!port) {
            auto nodedef = node->getNodeDef();
            auto declared = nodedef ? nodedef->getActiveInput(name) : nullptr;
            if (!declared || declared->hasDefaultGeomPropString()) return std::nullopt;
            return ParseValue(declared->getType(), declared->getValueString());
        }
        if (port->hasInterfaceName()) {
            if (!m_instance || DocumentLoader::PruneKeep::kept(port->getInterfaceName())) return std::nullopt;
            auto authored = m_instance->getInput(port->getInterfaceName());
            if (authored && IsBound(authored)) return std::nullopt;
            if (!authored) {
                auto nodedef = m_instance->getNodeDef();
                auto declared = nodedef ? nodedef->getActiveInput(port->getInterfaceName()) : nullptr;
                if (!declared || declared->hasDefaultGeomPropString()) return std::nullopt;
                return ParseValue(declared->getType(), declared->getValueString());
            }
            return ParseValue(authored->getType(), authored->getValueString());
        }
        if (port->hasNodeName()) {
            if (port->hasOutputString()) return std::nullopt;
            auto upstream = m_graph->getNode(port->getNodeName());
            return upstream ? evaluate(upstream, depth + 1) : std::nullopt;
        }
        if (IsBound(port)) return std::nullopt;
        return ParseValue(port->getType(), port->getValueString());
    }

private:
    Value evaluate(const MaterialX::NodePtr& node, int depth)
    {
        if (auto found = m_cache.find(node->getName()); found != m_cache.end()) return found->second;
        Value result = compute(node, depth);
        m_cache[node->getName()] = result;
        return result;
    }

    static Value Binary(const Value& a, const Value& b, double (*op)(double, double))
    {
        if (!a || !b) return std::nullopt;
        const size_t n = std::max(a->size(), b->size());
        if ((a->size() != n && a->size() != 1) || (b->size() != n && b->size() != 1)) return std::nullopt;
        std::vector<double> out(n);
        for (size_t i = 0; i < n; ++i) out[i] = op((*a)[a->size() == 1 ? 0 : i], (*b)[b->size() == 1 ? 0 : i]);
        return out;
    }

    static Value Unary(const Value& a, double (*op)(double))
    {
        if (!a) return std::nullopt;
        std::vector<double> out(*a);
        for (double& v : out) v = op(v);
        return out;
    }

    Value compute(const MaterialX::NodePtr& node, int depth)
    {
        const std::string& category = node->getCategory();
        const std::string& type = node->getType();
        if (type != "float" && type != "color3" && type != "vector3" && type != "integer" && type != "boolean")
            return std::nullopt;
        auto in = [&](const char* name) { return input(node, name, depth); };
        Value result;
        if (category == "constant" || category == "dot") result = in(category == "constant" ? "value" : "in");
        else if (category == "multiply") result = Binary(in("in1"), in("in2"), [](double a, double b) { return a * b; });
        else if (category == "divide") result = Binary(in("in1"), in("in2"), [](double a, double b) { return a / b; });
        else if (category == "add") result = Binary(in("in1"), in("in2"), [](double a, double b) { return a + b; });
        else if (category == "subtract") result = Binary(in("in1"), in("in2"), [](double a, double b) { return a - b; });
        else if (category == "min") result = Binary(in("in1"), in("in2"), [](double a, double b) { return std::min(a, b); });
        else if (category == "max") result = Binary(in("in1"), in("in2"), [](double a, double b) { return std::max(a, b); });
        else if (category == "power") result = Binary(in("in1"), in("in2"), [](double a, double b) { return std::pow(a, b); });
        else if (category == "sqrt") result = Unary(in("in"), [](double a) { return std::sqrt(a); });
        else if (category == "absval") result = Unary(in("in"), [](double a) { return std::abs(a); });
        else if (category == "sign")
            result = Unary(in("in"), [](double a) { return a > 0.0 ? 1.0 : (a < 0.0 ? -1.0 : 0.0); });
        else if (category == "clamp") {
            Value low = in("low"), high = in("high");
            result = Binary(Binary(in("in"), low, [](double a, double b) { return std::max(a, b); }), high,
                            [](double a, double b) { return std::min(a, b); });
        } else if (category == "mix") {
            // MDL's math::lerp(bg, fg, mix): bg * (1 - mix) + fg * mix.
            Value mix = in("mix");
            Value weighted = Binary(in("fg"), mix, [](double a, double m) { return a * m; });
            Value base = Binary(in("bg"), mix, [](double a, double m) { return a * (1.0 - m); });
            result = Binary(base, weighted, [](double a, double b) { return a + b; });
        } else if (category == "ifgreater") {
            Value value1 = in("value1"), value2 = in("value2");
            if (value1 && value2 && value1->size() == 1 && value2->size() == 1)
                result = (*value1)[0] > (*value2)[0] ? in("in1") : in("in2");
        } else if (category == "extract") {
            Value value = in("in"), index = in("index");
            if (value && index && index->size() == 1) {
                const size_t i = size_t((*index)[0]);
                if (i < value->size()) result = std::vector<double>{(*value)[i]};
            }
        } else if (category == "maxcomponent") {
            // MaterialX 1.39.6's gltf_pbr reads its sheen intensity with it
            // (1.39.5: extract and max).
            Value value = in("in");
            if (value && !value->empty())
                result = std::vector<double>{*std::max_element(value->begin(), value->end())};
        } else if (category == "convert") {
            result = in("in");
            if (result && result->size() == 1 && (type == "color3" || type == "vector3"))
                result = std::vector<double>(3, (*result)[0]);
        }
        return result;
    }

    MaterialX::NodeGraphPtr m_graph;
    MaterialX::NodePtr m_instance;
    std::map<std::string, Value> m_cache;
};

bool IsClosure(const std::string& type) { return type == "BSDF" || type == "EDF" || type == "VDF"; }

// The node an input of `node` reads (null: not a single node output).
MaterialX::NodePtr Upstream(const MaterialX::NodeGraphPtr& graph, const MaterialX::NodePtr& node, const char* name)
{
    auto port = node->getInput(name);
    if (!port || !port->hasNodeName() || port->hasOutputString()) return nullptr;
    return graph->getNode(port->getNodeName());
}

// Every reader of `from` reads `to` instead.
void Replace(const MaterialX::NodeGraphPtr& graph, const MaterialX::NodePtr& from, const MaterialX::NodePtr& to)
{
    for (auto const& node : graph->getNodes())
        for (auto const& port : node->getInputs())
            if (port->getNodeName() == from->getName()) port->setNodeName(to->getName());
    for (auto const& output : graph->getOutputs())
        if (output->getNodeName() == from->getName()) output->setNodeName(to->getName());
}

// Removes the nodes no output reads; returns how many.
size_t RemoveUnread(const MaterialX::NodeGraphPtr& graph)
{
    std::set<std::string> live;
    std::vector<std::string> work;
    for (auto const& output : graph->getOutputs())
        if (output->hasNodeName()) work.push_back(output->getNodeName());
    while (!work.empty()) {
        const std::string name = work.back();
        work.pop_back();
        if (!live.insert(name).second) continue;
        if (auto node = graph->getNode(name))
            for (auto const& port : node->getInputs())
                if (port->hasNodeName()) work.push_back(port->getNodeName());
    }
    std::vector<std::string> dead;
    for (auto const& node : graph->getNodes())
        if (!live.contains(node->getName())) dead.push_back(node->getName());
    for (auto const& name : dead) graph->removeNode(name);
    return dead.size();
}

// Applies the enabled rules to a private graph until none applies; returns
// the rules' edits.
size_t PruneGraph(const MaterialX::NodeGraphPtr& graph, const MaterialX::NodePtr& instance,
                  const DocumentLoader::PruneRules& rules, std::string* applied)
{
    size_t edits = 0;
    for (bool changed = true; changed;) {
        changed = false;
        Evaluator constants(graph, instance);
        for (auto const& node : graph->getNodes()) {
            const std::string& category = node->getCategory();
            MaterialX::NodePtr replacement;
            const char* rule = nullptr;
            if (rules.mix && category == "mix" && IsClosure(node->getType())) {
                Value mix = constants.input(node, "mix");
                if (mix && mix->size() == 1 && (*mix)[0] <= 0.0) replacement = Upstream(graph, node, "bg");
                else if (mix && mix->size() == 1 && (*mix)[0] >= 1.0) replacement = Upstream(graph, node, "fg");
                rule = "mix";
            } else if (category == "layer" && node->getType() == "BSDF") {
                auto top = Upstream(graph, node, "top");
                auto base = Upstream(graph, node, "base");
                const bool sheen = top && top->getCategory() == "sheen_bsdf";
                if (top && base && base->getType() == "BSDF") {
                    if (sheen && rules.sheen &&
                        (AllEqual(constants.input(top, "weight"), 0.0) || AllEqual(constants.input(top, "color"), 0.0))) {
                        replacement = base;
                        rule = "sheen";
                    } else if (!sheen && rules.layer && AllEqual(constants.input(top, "weight"), 0.0)) {
                        replacement = base;
                        rule = "layer";
                    } else if (rules.unitIor && top->getCategory() == "dielectric_bsdf" &&
                               ConstantOrDefault(top, "scatter_mode") == "R" &&
                               AllEqual(constants.input(top, "ior"), 1.0) &&
                               AllEqual(constants.input(top, "thinfilm_thickness"), 0.0)) {
                        replacement = base;
                        rule = "unit-ior";
                    }
                }
            } else if (rules.multiply && category == "multiply" && node->getType() == "BSDF" &&
                       AllEqual(constants.input(node, "in2"), 1.0)) {
                replacement = Upstream(graph, node, "in1");
                rule = "multiply";
            }
            if (!replacement || !rule) continue;
            Replace(graph, node, replacement);
            if (applied) *applied += std::string(applied->empty() ? "" : " ") + rule + ":" + node->getName();
            ++edits;
            changed = true;
            RemoveUnread(graph);
            break; // the node list changed
        }
    }
    return edits;
}

bool PrunableCategory(const std::string& category)
{
    const std::string library = LibraryCategory(category);
    return library == "open_pbr_surface" || library == "standard_surface" || library == "gltf_pbr";
}

} // namespace

void PruneConstantBranches(const MaterialX::DocumentPtr& doc, const DocumentLoader::PruneRules& rules)
{
    std::vector<MaterialX::NodePtr> nodes;
    for (auto element : doc->traverseTree())
        if (auto node = element->asA<MaterialX::Node>(); node && PrunableCategory(node->getCategory()))
            nodes.push_back(node);
    for (auto const& node : nodes) {
        PrivateGraph clone = ClonePrivateGraph(node);
        if (!clone) continue;
        std::string applied;
        const size_t before = clone.graph->getNodes().size();
        const size_t edits = PruneGraph(clone.graph, node, rules, &applied);
        if (!edits) {
            DiscardPrivateGraph(node, clone);
            continue;
        }
        const size_t after = clone.graph->getNodes().size();
        // A copy of the library's own graph (no repair rewrote it) says so:
        // rules keyed on the library node (tangent_rules.h) follow it.
        if (LibraryCategory(clone.category) == clone.category)
            clone.nodedef->setAttribute(DocumentLoader::kPrunedFromAttribute, clone.source);
        PublishPrivateGraph(node, clone);
        if (VerboseMdl() || rules.log)
            std::cout << std::format("[MaterialX] pruned {}: {} of {} graph nodes ({})\n", node->getNamePath(),
                                     before - after, before, applied);
    }
}

} // namespace materialx_repairs
