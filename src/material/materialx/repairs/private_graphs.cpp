// What the graph repairs share: constant queries, private copies of a node's
// genmdl graph (ClonePrivateGraph .. PublishPrivateGraph), the helper BSDFs
// and small graph edits.
#include "repairs.h"

namespace materialx_repairs {

namespace {

// Make an element and its descendants the document's own: copies keep the
// library file's source URI, and MaterialX writes such elements as an
// XInclude of that file instead of their content (the generation cache keys
// and PublishPrivateGraph's name read the written document).
void ClearSourceUris(const MaterialX::ElementPtr& element)
{
    element->setSourceUri("");
    for (auto const& child : element->getChildren()) ClearSourceUris(child);
}

} // namespace

bool IsTrueConstant(const MaterialX::InputPtr& input)
{
    if (!input || input->hasNodeName() || input->hasNodeGraphString() || input->hasOutputString() ||
        input->hasInterfaceName())
        return false;
    return input->getValueString() == "true";
}

bool IsBound(const MaterialX::InputPtr& input)
{
    return input->hasNodeName() || input->hasNodeGraphString() || input->hasOutputString() ||
           input->hasInterfaceName();
}

// The constant value of an input, or the declared default when it is absent
// (empty: bound or unknown).
std::string ConstantOrDefault(const MaterialX::NodePtr& node, const std::string& name)
{
    if (auto input = node->getInput(name)) return IsBound(input) ? std::string() : input->getValueString();
    auto nodedef = node->getNodeDef();
    auto declared = nodedef ? nodedef->getActiveInput(name) : nullptr;
    return declared ? declared->getValueString() : std::string();
}

bool IsZero(const std::string& value)
{
    try { return !value.empty() && std::stod(value) == 0.0; } catch (...) { return false; }
}

// The constant an input of a node inside `instance`'s graph implementation
// takes: its value, or the instance's for an interface input (empty when
// bound to a node, or when the instance's input is).
std::string ResolvedConstant(const MaterialX::InputPtr& input, const MaterialX::NodePtr& instance)
{
    if (!input) return {};
    if (input->hasInterfaceName()) return instance ? ConstantOrDefault(instance, input->getInterfaceName()) : "";
    return IsBound(input) ? std::string() : input->getValueString();
}

// ResolvedConstant, empty for an interface input a template keeps as a
// runtime argument: its program is compiled from one material's document and
// bound to the other materials' values. A class compilation keeps the
// document's own value here: the rewrite decides the generated code, so
// documents that differ in it get different programs.
std::string FoldedConstant(const MaterialX::InputPtr& input, const MaterialX::NodePtr& instance)
{
    if (input && input->hasInterfaceName() && DocumentLoader::PruneKeep::kept(input->getInterfaceName()))
        return {};
    return ResolvedConstant(input, instance);
}

// Copy the node's genmdl graph implementation under a draft name and point
// the node at it (its inputs are unchanged).
PrivateGraph ClonePrivateGraph(const MaterialX::NodePtr& node)
{
    const std::string target = "genmdl";
    auto doc = node->getDocument();
    auto nodedef = node->getNodeDef(target);
    auto implementation = node->getImplementation(target);
    auto source = implementation ? implementation->asA<MaterialX::NodeGraph>() : nullptr;
    if (!doc || !nodedef || !source) return {};
    PrivateGraph clone;
    clone.category = node->getCategory();
    clone.nodedefString = node->getNodeDefString();
    clone.source = nodedef->getName();
    const std::string draft = doc->createValidChildName("ND_prism_" + clone.category + "_draft");
    const std::string category = draft.substr(3);
    clone.nodedef = doc->addNodeDef(draft, "", category);
    clone.nodedef->copyContentFrom(nodedef);
    clone.nodedef->setNodeString(category);
    clone.graph = doc->addNodeGraph(doc->createValidChildName("NG_" + category));
    clone.graph->copyContentFrom(source);
    clone.graph->setNodeDefString(draft);
    clone.graph->removeAttribute(MaterialX::InterfaceElement::TARGET_ATTRIBUTE);
    ClearSourceUris(clone.nodedef);
    ClearSourceUris(clone.graph);
    node->setCategory(category);
    node->setNodeDefString(draft);
    return clone;
}

// Undo ClonePrivateGraph: the node uses the library's graph again.
void DiscardPrivateGraph(const MaterialX::NodePtr& node, PrivateGraph& clone)
{
    auto doc = node->getDocument();
    doc->removeNodeGraph(clone.graph->getName());
    doc->removeNodeDef(clone.nodedef->getName());
    node->setCategory(clone.category);
    if (clone.nodedefString.empty()) node->removeAttribute(MaterialX::InterfaceElement::NODE_DEF_ATTRIBUTE);
    else node->setNodeDefString(clone.nodedefString);
    clone = {};
}

// The library category of a node category, also when that is already a
// published private copy's (prism_<category>_<16 hex digits>): a repair that
// rewrites a copy another repair made names its result after the library
// node too.
std::string LibraryCategory(const std::string& category)
{
    const std::string prefix = "prism_";
    if (category.size() > prefix.size() + 17 && category.rfind(prefix, 0) == 0 &&
        category[category.size() - 17] == '_' &&
        category.find_first_not_of("0123456789abcdef", category.size() - 16) == std::string::npos)
        return category.substr(prefix.size(), category.size() - prefix.size() - 17);
    return category;
}

// Name a rewritten copy by its content (FNV-1a of its XML): one definition
// per distinct repair, shared by every node that needs it.
void PublishPrivateGraph(const MaterialX::NodePtr& node, PrivateGraph& clone)
{
    auto doc = node->getDocument();
    auto scratch = MaterialX::createDocument();
    auto copy = scratch->addNodeGraph("graph");
    copy->copyContentFrom(clone.graph);
    copy->removeAttribute(MaterialX::InterfaceElement::NODE_DEF_ATTRIBUTE);
    MaterialX::XmlWriteOptions options;
    options.writeXIncludeEnable = false;
    uint64_t hash = 1469598103934665603ull;
    for (unsigned char c : clone.source + "|" + MaterialX::writeToXmlString(scratch, &options)) {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    const std::string category = std::format("prism_{}_{:016x}", LibraryCategory(clone.category), hash);
    const std::string nodedefName = "ND_" + category;
    if (doc->getNodeDef(nodedefName)) {
        doc->removeNodeGraph(clone.graph->getName());
        doc->removeNodeDef(clone.nodedef->getName());
    } else {
        clone.nodedef->setName(nodedefName);
        clone.nodedef->setNodeString(category);
        clone.graph->setName("NG_" + category);
        clone.graph->setNodeDefString(nodedefName);
    }
    node->setCategory(category);
    node->setNodeDefString(nodedefName);
    // A copy this one rewrote goes when no node uses it any more.
    const std::string previous = clone.nodedefString;
    if (previous != nodedefName && LibraryCategory(clone.category) != clone.category) {
        bool used = false;
        for (auto element : doc->traverseTree())
            if (auto other = element->asA<MaterialX::Node>(); other && other->getNodeDefString() == previous) {
                used = true;
                break;
            }
        if (!used) {
            for (auto const& graph : doc->getNodeGraphs())
                if (graph->getNodeDefString() == previous) doc->removeNodeGraph(graph->getName());
            doc->removeNodeDef(previous);
        }
    }
    clone = {};
}

// The ports reading a graph's result: its outputs.
std::vector<MaterialX::PortElementPtr> OutputPorts(const MaterialX::NodeGraphPtr& graph)
{
    std::vector<MaterialX::PortElementPtr> ports;
    for (auto const& output : graph->getOutputs()) ports.push_back(output);
    return ports;
}

// The surface constructors a graph's outputs read.
std::vector<MaterialX::NodePtr> ExpandedSurfaces(const MaterialX::GraphElementPtr& graph,
                                                 const std::vector<MaterialX::PortElementPtr>& downstream)
{
    std::vector<MaterialX::NodePtr> surfaces;
    for (auto const& port : downstream) {
        auto surface = graph->getNode(port->getNodeName());
        if (surface && surface->getCategory() == "surface" &&
            std::find(surfaces.begin(), surfaces.end(), surface) == surfaces.end())
            surfaces.push_back(surface);
    }
    return surfaces;
}

bool IsWhite(const std::string& value)
{
    if (value.empty()) return false;
    size_t start = 0, count = 0;
    try {
        while (start <= value.size()) {
            const size_t end = std::min(value.find(',', start), value.size());
            if (std::stod(value.substr(start, end - start)) != 1.0) return false;
            ++count;
            start = end + 1;
        }
    } catch (...) { return false; }
    return count == 3;
}

bool IsOne(const std::string& value)
{
    try { return !value.empty() && std::stod(value) == 1.0; } catch (...) { return false; }
}

bool IsPositive(const std::string& value)
{
    try { return !value.empty() && std::stod(value) > 0.0; } catch (...) { return false; }
}

bool IsBlack(const std::string& value)
{
    if (value.empty()) return false;
    size_t start = 0, count = 0;
    try {
        while (start <= value.size()) {
            const size_t end = std::min(value.find(',', start), value.size());
            if (std::stod(value.substr(start, end - start)) != 0.0) return false;
            ++count;
            start = end + 1;
        }
    } catch (...) { return false; }
    return count == 3;
}

// Two helper BSDFs with inline genmdl implementations, added to a document
// that uses them (MaterialX has no node for an MDL Fresnel layer):
//
// prism_fresnel_layer: df::fresnel_layer(ior, weight, layer: coat, base:
//   substrate). libbsdf weights its base by 1 - weight * max(F(k1), F(k2'))
//   where k2' is k2 reflected about the half vector of the refraction, so a
//   base refracting with the same IOR keeps exactly 1 - F (no exit loss).
//   The coat is a bare reflection lobe (generalized_schlick with color0 =
//   color90 = 1). The material IOR follows the reflection-only
//   dielectric_bsdf it replaces (pbrlib's preserve_volume_ior: the base's when
//   above one, else the layer's): OpenPBR's coated glass refracts with
//   coat_ior, its base carrying specular_ior relative to the coat.
//
// prism_dielectric_split: a dielectric whose reflection and transmission are
//   tinted differently: one reflect-and-transmit lobe with a tint for each
//   side, and the IOR and volume of `rt`. Not a mix of lobes of different
//   tints, which is right in the mean while each sample takes the colour of one
//   of them. libbsdf scatters a rough lobe's multiple-scattering part to the
//   reflection side only: it takes both tints.
//
// prism_oren_nayar_diffuse_bsdf: oren_nayar_diffuse_bsdf with
//   energy_compensation, its multiple-scattering lobe tinted as the EON model
//   (OpenPBR; MaterialX's GLSL mx_oren_nayar_compensated_diffuse) has it:
//     rho_ms = rho^2 E_avg / (1 - rho (1 - E_avg)),
//     E_avg = A (1 + C2 r), A = 1 / (1 + C1 r),
//   C1 = 1/2 - 2/(3 pi), C2 = 2/3 - 28/(15 pi). MaterialX's MDL library
//   (pbrlib_1_10 mx_oren_nayar_diffuse_bsdf) passes multiscatter_tint
//   color(1.0), which libbsdf adds untinted (diffuse_sample/_evaluate:
//   tint * f_ss + multiscatter_tint * f_ms), so only white albedo was right.
//   libbsdf's lobe is the same fit (eval_oren_nayar: rho_avg = A + C2 B with
//   B = A r), and it saturates the tint and the roughness, so does rho_ms here.
const std::string kFresnelLayer = "prism_fresnel_layer";
const std::string kDielectricSplit = "prism_dielectric_split";
const std::string kOrenNayarCompensated = "prism_oren_nayar_diffuse_bsdf";

void EnsureHelperBsdf(const MaterialX::DocumentPtr& doc, const std::string& category)
{
    const std::string name = "ND_" + category;
    if (doc->getNodeDef(name)) return;
    auto nodedef = doc->addNodeDef(name, "BSDF", category);
    nodedef->setNodeGroup("pbr");
    std::string code;
    if (category == kOrenNayarCompensated) {
        nodedef->setInputValue("weight", 1.0f);
        nodedef->setInputValue("color", MaterialX::Color3(0.18f));
        nodedef->setInputValue("roughness", 0.0f);
        const std::string rho = "math::saturate({{color}})";
        const std::string r = "math::saturate({{roughness}})";
        const std::string average = "((1.0 + 0.07248831 * " + r + ") / (1.0 + 0.28779340 * " + r + "))";
        code = "material(surface: material_surface(scattering: df::weighted_layer(weight: {{weight}}, "
               "layer: df::diffuse_reflection_bsdf(tint: {{color}}, roughness: {{roughness}}, "
               "multiscatter_tint: " + rho + " * " + rho + " * " + average + " / (color(1.0) - " + rho +
               " * (1.0 - " + average + "))), normal: {{normal}})))";
    } else if (category == kFresnelLayer) {
        nodedef->setInputValue("ior", 1.5f);
        nodedef->setInputValue("weight", 1.0f);
        nodedef->addInput("coat", "BSDF");
        nodedef->addInput("substrate", "BSDF");
        code = "material(surface: material_surface(scattering: df::fresnel_layer(ior: {{ior}}, weight: {{weight}}, "
               "layer: {{coat}}.surface.scattering, base: {{substrate}}.surface.scattering, normal: {{normal}})), "
               "ior: ({{weight}} <= 0.0 || math::max_value({{substrate}}.ior) > 1.0) ? {{substrate}}.ior : "
               "color({{ior}}), volume: {{substrate}}.volume)";
    } else {
        nodedef->setInputValue("reflection_tint", MaterialX::Color3(1.0f));
        nodedef->setInputValue("transmission_tint", MaterialX::Color3(1.0f));
        nodedef->setInputValue("weight", 1.0f);
        nodedef->setInputValue("roughness", MaterialX::Vector2(0.05f, 0.05f));
        auto tangent = nodedef->addInput("tangent", "vector3");
        if (doc->getGeomPropDef("Tworld")) tangent->setDefaultGeomPropString("Tworld");
        nodedef->addInput("rt", "BSDF");
        code = "material(surface: material_surface(scattering: df::tint(reflection_tint: {{reflection_tint}}, "
               "transmission_tint: {{transmission_tint}}, base: df::weighted_layer(weight: {{weight}}, "
               "layer: df::microfacet_ggx_smith_bsdf(roughness_u: {{roughness}}.x, roughness_v: {{roughness}}.y, "
               "tint: color(1.0), multiscatter_tint: {{transmission_tint}}, tangent_u: {{tangent}}, "
               "mode: df::scatter_reflect_transmit), normal: {{normal}}))), ior: {{rt}}.ior, volume: {{rt}}.volume)";
    }
    auto normal = nodedef->addInput("normal", "vector3");
    if (doc->getGeomPropDef("Nworld")) normal->setDefaultGeomPropString("Nworld");
    auto implementation = doc->addImplementation("IM_" + category + "_genmdl");
    implementation->setNodeDefString(name);
    implementation->setTarget("genmdl");
    implementation->setAttribute("sourcecode", code);
}

// Copy an input (value or connection) from one node to another.
void CopyInput(const MaterialX::NodePtr& to, const MaterialX::NodePtr& from, const std::string& name,
               const std::string& as)
{
    auto source = from ? from->getInput(name) : nullptr;
    if (!source) return;
    const std::string target = as.empty() ? name : as;
    auto input = to->getInput(target);
    if (!input) input = to->addInput(target, source->getType());
    input->copyContentFrom(source);
}

// A reflection lobe without Fresnel weighting (a constant Schlick curve of 1),
// with the roughness and frame of `lobe`.
MaterialX::NodePtr BareReflection(const MaterialX::GraphElementPtr& graph, const MaterialX::NodePtr& lobe,
                                  const std::string& name)
{
    auto bare = graph->addNode("generalized_schlick_bsdf", graph->createValidChildName(name), "BSDF");
    bare->setInputValue("color0", MaterialX::Color3(1.0f));
    bare->setInputValue("color90", MaterialX::Color3(1.0f));
    for (const char* input : {"roughness", "normal", "tangent", "distribution"}) CopyInput(bare, lobe, input);
    return bare;
}

// The node connected to an input.
MaterialX::NodePtr Producer(const MaterialX::NodePtr& node, const char* input)
{
    auto port = node ? node->getInput(input) : nullptr;
    return port ? port->getConnectedNode() : nullptr;
}

void RedirectConsumers(const std::vector<MaterialX::PortElementPtr>& consumers, const MaterialX::NodePtr& node)
{
    for (auto const& port : consumers) {
        port->setNodeName(node->getName());
        port->removeAttribute("output");
    }
}

// The single node connected to a node's output: (consumer, input name).
std::pair<MaterialX::NodePtr, std::string> SoleConsumer(const MaterialX::NodePtr& node)
{
    const std::vector<MaterialX::PortElementPtr> ports = node->getDownstreamPorts();
    if (ports.size() != 1) return {};
    auto consumer = ports[0]->getParent() ? ports[0]->getParent()->asA<MaterialX::Node>() : nullptr;
    return {consumer, consumer ? ports[0]->getName() : std::string()};
}

// Remove the nodes an expansion added that nothing reads (gltf_pbr's
// unconnected volume divides by an absent attenuation_distance and fails
// validation).
void PruneExpansion(const MaterialX::GraphElementPtr& graph, const std::set<std::string>& before)
{
    for (bool pruned = true; pruned;) {
        pruned = false;
        for (auto const& added : graph->getNodes())
            if (!before.contains(added->getName()) && added->getDownstreamPorts().empty()) {
                graph->removeNode(added->getName());
                pruned = true;
            }
    }
}

// Finish a repair of a private graph: publish it when `repaired`, else
// return the node to the library's graph.
void FinishPrivateGraph(const MaterialX::NodePtr& node, PrivateGraph& clone, bool repaired)
{
    if (!repaired) {
        DiscardPrivateGraph(node, clone);
        return;
    }
    PruneExpansion(clone.graph, {});
    PublishPrivateGraph(node, clone);
}

} // namespace materialx_repairs
