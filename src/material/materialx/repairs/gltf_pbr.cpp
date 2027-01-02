// gltf_pbr repairs: glTF material extensions whose inputs MaterialX's gltf_pbr
// graph takes but does not (fully) render. Each extension is one entry of a
// table (kExtensions): which gltf_pbr nodes use it and the edit of the node's
// private genmdl graph that renders it. The nodes get one private copy of the
// graph (ClonePrivateGraph) with every applicable edit, and the coupling of
// their reflection and transmission (CoupleSurfaceTransmissionFresnel's, which
// no longer sees the renamed node) is done on that copy.
#include "repairs.h"

namespace materialx_repairs {

namespace {

// A gltf_pbr node's private graph, as the extension edits see it.
struct GltfPbrGraphEdit {
    MaterialX::NodePtr node;         // the gltf_pbr node (its inputs are the graph's interface)
    MaterialX::NodeGraphPtr graph;   // its private copy of the genmdl graph
    std::string name;                // the node's name, for messages
    // The transmission lobe the coupling rewrites (an edit that rewires it
    // sets it; otherwise the graph's scatter_mode "T" dielectric_bsdf).
    MaterialX::NodePtr transmission;
    bool thinWalled = false; // an edit made the surface thin-walled
};

struct GltfPbrExtension {
    const char* extension; // the glTF extension
    const char* repair;    // its name in the repair registry (registry.cpp)
    const char* lost;      // what renders without the edit, for warnings
    // The node's inputs use the extension.
    bool (*uses)(const MaterialX::NodePtr& node);
    // Edits the graph; false (after a warning, the graph unchanged) when it
    // does not have the expected shape.
    bool (*edit)(GltfPbrGraphEdit& edit);
};

// The graph's scatter_mode "T" dielectric_bsdf and its anisotropic_vdf (the
// last of each).
void FindTransmission(const MaterialX::NodeGraphPtr& graph, MaterialX::NodePtr* transmission,
                      MaterialX::NodePtr* volume)
{
    for (auto const& added : graph->getNodes()) {
        if (added->getCategory() == "anisotropic_vdf") {
            if (volume) *volume = added;
        } else if (added->getCategory() == "dielectric_bsdf") {
            auto mode = added->getInput("scatter_mode");
            if (mode && mode->getValueString() == "T" && transmission) *transmission = added;
        }
    }
}

// KHR_materials_volume: MaterialX 1.39.5's gltf_pbr graph builds the medium
// (an anisotropic_vdf absorbing attenuation_coeff) but never connects it, so
// attenuation is dropped and thick glTF glass renders clear. open_pbr_surface
// layers its transmission over its VDF, which the MDL generator turns into the
// material's volume. Nodes with a finite attenuation distance get that layer.
bool UsesVolume(const MaterialX::NodePtr& node)
{
    auto distance = node->getInput("attenuation_distance");
    if (!distance) return false;
    if (!IsBound(distance)) {
        try {
            const float value = std::stof(distance->getValueString());
            if (!(value > 0.0f && value < 1e29f)) return false; // no attenuation
        } catch (...) { return false; }
    }
    return true;
}

bool LayerVolume(GltfPbrGraphEdit& edit)
{
    MaterialX::NodePtr transmission, volume;
    FindTransmission(edit.graph, &transmission, &volume);
    if (!transmission || !volume) {
        std::cerr << "[MaterialX] WARNING: " << edit.name << "'s graph has no transmission BSDF and"
                  << " volume; its volume attenuation is ignored\n";
        return false;
    }
    const MaterialX::NodeGraphPtr& graph = edit.graph;
    const std::vector<MaterialX::PortElementPtr> consumers = transmission->getDownstreamPorts();
    auto layer = graph->addNode("layer", graph->createValidChildName(transmission->getName() + "_volume"), "BSDF");
    layer->addInput("top", "BSDF")->setNodeName(transmission->getName());
    layer->addInput("base", "VDF")->setNodeName(volume->getName());
    for (auto const& port : consumers) port->setNodeName(layer->getName());
    if (VerboseMdl())
        std::cout << "[MaterialX] " << edit.name << ": transmission layered over its volume ("
                  << consumers.size() << " consumers)\n";
    edit.transmission = transmission;
    return true;
}

// KHR_materials_transmission without KHR_materials_volume (or with a
// thicknessFactor of 0) is a thin wall: light passes through without
// refraction, tinted, and keeps its Fresnel reflection. MaterialX 1.39.5's
// gltf_pbr declares thickness (default 0) but its graph never reads it, so
// every transmissive gltf_pbr is a closed dielectric that refracts like solid
// glass. This is the one place that decides thin or solid: a transmissive node
// (transmission non-zero or connected) whose thickness is unconnected and the
// constant 0 is thin-walled; a connected or non-zero thickness is a solid. The
// glTF loader writes no thickness without a volume and a constant 0 for a
// thicknessFactor of 0 (whatever its texture), and the value never shades.
//
// A material that names the node as both its surfaceshader and its
// backsurfaceshader asks for back faces shaded like front faces (the glTF
// loader writes this for double-sided emissive and unlit materials). MDL
// ignores a backface, and emits from the front side only, unless the
// material is thin-walled, so with the same thickness rule such a node is
// thin-walled too, whatever its transmission.
bool SharesBackSurface(const MaterialX::NodePtr& node)
{
    for (auto const& material : node->getDocument()->getMaterialNodes()) {
        auto front = material->getInput("surfaceshader");
        auto back = material->getInput("backsurfaceshader");
        if (front && back && front->getConnectedNode() == node && back->getConnectedNode() == node) return true;
    }
    return false;
}

bool UsesThinWall(const MaterialX::NodePtr& node)
{
    auto transmission = node->getInput("transmission");
    const bool transmissive = transmission && (IsBound(transmission) || !IsZero(transmission->getValueString()));
    if (!transmissive && !SharesBackSurface(node)) return false;
    auto thickness = node->getInput("thickness");
    if (thickness && IsBound(thickness)) return false;
    return IsZero(ConstantOrDefault(node, "thickness"));
}

// The surface becomes thin-walled like a thin-walled open_pbr_surface
// (ExpandThinWalledOpenPbr): libbsdf transmits a thin-walled material's
// smooth transmission straight through (and flips the reflected direction of
// a rough one to the back side), and the back face gets the same shader.
bool MakeThinWall(GltfPbrGraphEdit& edit)
{
    if (!MakeSurfacesThinWalled(edit.graph)) {
        std::cerr << "[MaterialX] WARNING: " << edit.name << "'s graph has no surface constructor; it renders as a "
                  << "closed surface\n";
        return false;
    }
    if (VerboseMdl()) std::cout << "[MaterialX] " << edit.name << ": thin-walled transmission (no volume)\n";
    edit.thinWalled = true;
    return true;
}

// KHR_materials_ior 1 on solid glass bounds no change of medium: the
// background behind it should stay in place. MaterialX's MDL library gives a
// material the IOR of its outermost weighted lobe: a reflection-only
// generalized_schlick_bsdf (gltf_pbr's dielectric reflection) keeps its base's
// IOR only where that is above 1 (pbrlib preserve_volume_ior) and otherwise
// takes the IOR of its F0, which mx_f0_to_ior clamps to F0 >= 0.01, an IOR of
// 1.22. Over a transmission lobe of IOR 1, transmissive gltf_pbr thus refracted
// at 1.22 (an IOR of 1.2 is unaffected: its base's IOR is above 1). At IOR 1
// the dielectric's F0 is 0, so the reflection lobes over the transmission get
// weight 0 where the IOR is at most 1 and the material keeps the
// transmission's IOR. Without a specular input such a node has specular 0
// (ZeroUnitIorSpecular), so the lobes reflect nothing there; with one, only
// the Schlick curve's grazing F90 is lost. Thin walls refract nothing (the
// lobes stay), and coupled glass (transmission-fresnel) reflects and
// transmits through one dielectric of the transmission's IOR.
bool UsesUnitIor(const MaterialX::NodePtr& node)
{
    auto transmission = node->getInput("transmission");
    if (!transmission || (!IsBound(transmission) && IsZero(transmission->getValueString()))) return false;
    auto ior = node->getInput("ior");
    if (ior && IsBound(ior)) return false;
    try {
        return std::stof(ConstantOrDefault(node, "ior")) <= 1.0f;
    } catch (...) {
        return false;
    }
}

// `node` is `target` or reads it through its inputs.
bool Reads(const MaterialX::NodePtr& node, const MaterialX::NodePtr& target, std::set<std::string>& visited)
{
    if (!node) return false;
    if (node == target) return true;
    if (!visited.insert(node->getName()).second) return false;
    for (auto const& input : node->getInputs())
        if (Reads(input->getConnectedNode(), target, visited)) return true;
    return false;
}

// The reflection-only generalized_schlick_bsdf lobes of a layer's top (a
// lobe or mixes of lobes).
void CollectReflections(const MaterialX::NodePtr& node, std::vector<MaterialX::NodePtr>& lobes)
{
    if (!node) return;
    if (node->getCategory() == "generalized_schlick_bsdf") {
        if (ConstantOrDefault(node, "scatter_mode") == "R") lobes.push_back(node);
    } else if (node->getCategory() == "mix") {
        CollectReflections(node->getConnectedNode("fg"), lobes);
        CollectReflections(node->getConnectedNode("bg"), lobes);
    }
}

bool DropUnitIorReflections(GltfPbrGraphEdit& edit)
{
    const MaterialX::NodeGraphPtr& graph = edit.graph;
    MaterialX::NodePtr transmission;
    FindTransmission(graph, &transmission, nullptr);
    std::vector<MaterialX::NodePtr> lobes;
    if (transmission)
        for (auto const& layer : graph->getNodes("layer")) {
            std::set<std::string> visited;
            if (Reads(layer->getConnectedNode("base"), transmission, visited))
                CollectReflections(layer->getConnectedNode("top"), lobes);
        }
    if (lobes.empty()) {
        std::cerr << "[MaterialX] WARNING: " << edit.name << "'s graph has no reflection layered over its"
                  << " transmission; its IOR of 1 refracts\n";
        return false;
    }
    for (auto const& lobe : lobes) {
        auto select = graph->addNode("ifgreater", graph->createValidChildName(lobe->getName() + "_unit_ior_weight"),
                                     "float");
        select->addInput("value1", "float")->setInterfaceName("ior");
        select->setInputValue("value2", 1.0f);
        auto weight = select->addInput("in1", "float");
        if (auto source = lobe->getInput("weight")) weight->copyContentFrom(source);
        else weight->setValue(1.0f);
        select->setInputValue("in2", 0.0f);
        auto input = lobe->getInput("weight");
        if (!input) input = lobe->addInput("weight", "float");
        for (const char* attribute : {"value", "nodename", "nodegraph", "output", "interfacename"})
            input->removeAttribute(attribute);
        input->setNodeName(select->getName());
    }
    if (VerboseMdl())
        std::cout << "[MaterialX] " << edit.name << ": no reflection at IOR 1 over its transmission (" << lobes.size()
                  << " lobes)\n";
    return true;
}

constexpr const char* kThinWallRepair = "gltf-pbr-thin-walled";

// The extensions whose gltf_pbr inputs need a graph edit, in the order the
// edits run. KHR_materials_dispersion is the dispersion repair's (dispersion.cpp),
// which rewrites the graph these edits leave.
constexpr GltfPbrExtension kExtensions[] = {
    {"KHR_materials_volume", "gltf-pbr-volume", "its volume attenuation", UsesVolume, LayerVolume},
    {"KHR_materials_transmission", kThinWallRepair, "its thin wall", UsesThinWall, MakeThinWall},
    {"KHR_materials_ior", "gltf-pbr-unit-ior", "its IOR of 1 (it refracts at 1.22)", UsesUnitIor,
     DropUnitIorReflections},
};

} // namespace

// KHR_materials_ior 1 without KHR_materials_specular: an interface between
// equal media reflects nothing. gltf_pbr keeps the dielectric's Schlick
// reflectance at `specular` (default 1) whatever the IOR, and libbsdf weights
// the diffuse base by one minus that curve at the exit direction, so the base
// would still darken (most at grazing angles). A gltf_pbr whose `ior` is a
// constant of at most 1 and that has no `specular` input gets specular 0,
// placed after `ior` as the glTF loader wrote it. A connected IOR, or an
// authored specular (any value, connected or not), is left as it is. The
// decision reads the document's own value: template bindings keep an IOR of
// at most 1 structural (prepared_template.h), so no program decided for one
// IOR is bound to another.
void ZeroUnitIorSpecular(const MaterialX::DocumentPtr& doc)
{
    for (auto element : doc->traverseTree()) {
        auto node = element->asA<MaterialX::Node>();
        if (!node || node->getCategory() != "gltf_pbr" || node->getInput("specular")) continue;
        auto ior = node->getInput("ior");
        if (!ior || IsBound(ior)) continue;
        try {
            if (!(std::stof(ior->getValueString()) <= 1.0f)) continue;
        } catch (...) {
            continue;
        }
        node->setInputValue("specular", 0.0f);
        node->setChildIndex("specular", node->getChildIndex("ior") + 1);
        if (VerboseMdl()) std::cout << "[MaterialX] " << node->getName() << ": no specular reflection at IOR 1\n";
    }
}

void RepairGltfPbrExtensions(const MaterialX::DocumentPtr& doc, bool couple, const MaterialXRepairs& repairs)
{
    std::vector<std::pair<MaterialX::NodePtr, std::vector<const GltfPbrExtension*>>> nodes;
    for (auto element : doc->traverseTree()) {
        auto node = element->asA<MaterialX::Node>();
        if (!node || node->getCategory() != "gltf_pbr") continue;
        std::vector<const GltfPbrExtension*> used;
        for (auto const& extension : kExtensions)
            if (repairs.enabled(extension.repair) && extension.uses(node)) used.push_back(&extension);
        // A thin wall has no interior: no medium. Its glass is still coupled
        // (as a thin-walled open_pbr_surface's, ExpandThinWalledOpenPbr): the
        // layered lobes lose energy when rough.
        const bool thin = std::any_of(used.begin(), used.end(), [](auto const* e) { return e->edit == MakeThinWall; });
        if (thin)
            std::erase_if(used, [](auto const* e) { return e->edit == LayerVolume || e->edit == DropUnitIorReflections; });
        if (!used.empty()) nodes.emplace_back(node, std::move(used));
    }
    for (auto& [node, used] : nodes) {
        const std::string name = node->getName();
        const bool thin = std::any_of(used.begin(), used.end(), [](auto const* e) { return e->edit == MakeThinWall; });
        DielectricPlan plan = couple ? PlanDielectric(node, thin) : DielectricPlan{};
        // Coupled glass takes its IOR from the one dielectric (see UsesUnitIor);
        // without another edit the coupling pass handles the node.
        if (plan.couple) std::erase_if(used, [](auto const* e) { return e->edit == DropUnitIorReflections; });
        if (used.empty()) continue;
        PrivateGraph clone = ClonePrivateGraph(node);
        if (!clone) {
            for (auto const* extension : used)
                std::cerr << "[MaterialX] WARNING: no graph for " << node->getNamePath() << "; " << extension->lost
                          << " is ignored\n";
            continue;
        }
        GltfPbrGraphEdit edit{node, clone.graph, name, nullptr};
        if (plan.couple) FactorSharedLayerBases(edit.graph);
        bool edited = false;
        for (auto const* extension : used) edited = extension->edit(edit) || edited;
        if (!edited) {
            DiscardPrivateGraph(node, clone);
            continue;
        }
        const MaterialX::NodeGraphPtr& graph = edit.graph;
        if (plan.couple) {
            if (!edit.transmission) FindTransmission(graph, &edit.transmission, nullptr);
            if (!RepairExpandedDielectric(graph, edit.transmission, ExpandedSurfaces(graph, OutputPorts(graph)), node,
                                          plan))
                std::cerr << "[MaterialX] WARNING: " << name
                          << ": no layered transmission lobe; its glass may lose energy\n";
        }
        PruneExpansion(graph, {});
        PublishPrivateGraph(node, clone);
        if (edit.thinWalled) ShareBackSurface(node);
        ReportPartialRepair(name, plan);
    }
}

} // namespace materialx_repairs
