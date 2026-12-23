// Repairs where MaterialX's MDL generator or MDL library computes something
// other than the MaterialX specification (repairs.h): authored values on
// inputs with a default geometric property, the colour4 remap, splittb, the
// thin-walled subsurface colour of open_pbr_surface and the height gradient
// of bump and heighttonormal.
#include "repairs.h"

#include <array>
#include <map>

namespace materialx_repairs {

namespace {

// Every node of the document and of its node graphs.
std::vector<MaterialX::NodePtr> AllNodes(const MaterialX::DocumentPtr& doc)
{
    std::vector<MaterialX::NodePtr> nodes;
    for (auto const& element : doc->traverseTree())
        if (auto node = element->asA<MaterialX::Node>()) nodes.push_back(node);
    return nodes;
}

bool Unconnected(const MaterialX::InputPtr& input)
{
    return !input->hasNodeName() && !input->hasNodeGraphString() && !input->hasInterfaceName() &&
           !input->hasOutputString();
}

// The input's value, colour space and unit move onto `to`'s value input.
void MoveValue(const MaterialX::InputPtr& from, const MaterialX::InputPtr& to)
{
    to->copyContentFrom(from);
    for (const char* attribute : {MaterialX::ValueElement::VALUE_ATTRIBUTE.c_str(),
                                  MaterialX::Element::COLOR_SPACE_ATTRIBUTE.c_str(),
                                  MaterialX::ValueElement::UNIT_ATTRIBUTE.c_str(),
                                  MaterialX::ValueElement::UNITTYPE_ATTRIBUTE.c_str()})
        from->removeAttribute(attribute);
}

} // namespace

// The specification: an input's default geometric property applies where the
// input is not connected and has no value. MaterialX's shader generator
// (ShaderGraph::createNode) connects the property to every unconnected input
// whose definition has one, so an authored value there is lost. The value
// moves onto a constant node the input reads.
void ConnectGeomPropValues(const MaterialX::DocumentPtr& doc)
{
    for (auto const& node : AllNodes(doc)) {
        auto def = node->getNodeDef();
        auto graph = node->getParent() ? node->getParent()->asA<MaterialX::GraphElement>() : nullptr;
        if (!def || !graph) continue;
        for (auto const& input : node->getInputs()) {
            auto declared = def->getActiveInput(input->getName());
            if (!declared || !declared->hasDefaultGeomPropString() || !input->hasValueString() ||
                !Unconnected(input))
                continue;
            auto constant = graph->addNode("constant", graph->createValidChildName(node->getName() + "_" +
                                                                                    input->getName() + "_value"),
                                           input->getType());
            MoveValue(input, constant->addInput("value", input->getType()));
            input->setConnectedNode(constant);
            if (VerboseMdl())
                std::cout << "[MaterialX] " << input->getNamePath() << ": the authored value, not "
                          << declared->getDefaultGeomPropString() << "\n";
        }
    }
}

// MaterialX's MDL library computes the colour4 remap (mx_remap_color4 and
// mx_remap_color4FA, also under range's colour4 graphs) as
// (outlow + in - inlow) * (outhigh - outlow) / (inhigh - inlow), adding outlow
// before it scales. The vector4 forms follow the specification, and colour4
// and vector4 convert component for component: such nodes compute in vector4
// between converts. The node keeps its name as the convert back to colour4,
// so its consumers stay connected.
void RemapColor4InVector4(const MaterialX::DocumentPtr& doc)
{
    static const std::set<std::string> kNodeDefs = {"ND_remap_color4", "ND_remap_color4FA", "ND_range_color4",
                                                    "ND_range_color4FA"};
    for (auto const& node : AllNodes(doc)) {
        auto def = node->getNodeDef();
        auto graph = node->getParent() ? node->getParent()->asA<MaterialX::GraphElement>() : nullptr;
        if (!def || !graph || !kNodeDefs.count(def->getName())) continue;
        std::string target = def->getName();
        target.replace(target.find("color4"), 6, "vector4");
        if (!doc->getNodeDef(target)) continue;
        auto compute = graph->addNode(node->getCategory(), graph->createValidChildName(node->getName() + "_vector4"),
                                      "vector4");
        compute->setNodeDefString(target);
        const std::string colorSpace = node->getColorSpace();
        for (auto const& input : node->getInputs()) {
            if (input->getType() != "color4") {
                CopyInput(compute, node, input->getName());
                continue;
            }
            auto convert = graph->addNode("convert",
                                          graph->createValidChildName(node->getName() + "_" + input->getName() +
                                                                      "_vector4"),
                                          "vector4");
            convert->setNodeDefString("ND_convert_color4_vector4");
            if (!colorSpace.empty()) convert->setColorSpace(colorSpace);
            CopyInput(convert, node, input->getName(), "in");
            compute->addInput(input->getName(), "vector4")->setConnectedNode(convert);
        }
        for (auto const& input : node->getInputs()) node->removeInput(input->getName());
        node->removeAttribute(MaterialX::Element::COLOR_SPACE_ATTRIBUTE);
        node->setCategory("convert");
        node->setNodeDefString("ND_convert_vector4_color4");
        node->addInput("in", "vector4")->setConnectedNode(compute);
        if (VerboseMdl())
            std::cout << "[MaterialX] " << node->getNamePath() << ": " << def->getName() << " computed as " << target
                      << "\n";
    }
}

// OpenPBR's thin-walled subsurface (specification, "Thin-walled mode") is a
// sheet that scatters the fraction S = subsurface_color of the light, split
// by g = subsurface_scatter_anisotropy into albedo-1 diffuse lobes:
//     f_R = 1/2 S (1 - g) f+,   f_T = 1/2 S (1 + g) f-,   E_R + E_T = S.
// MaterialX 1.39.5's open_pbr_surface graph gives each lobe the colour S,
// scales it by subsurface_thin_walled_brdf_factor (S (1 - g)) and
// subsurface_thin_walled_btdf_factor (S (1 + g)) and mixes the two by 0.5:
// the sheet scatters S^2, and MDL clamps the factor above 1 (g != 0 lost
// its weight on one side). OpenPBR's reference graph and later MaterialX
// graphs mix the lobes of colour S by 0.5 + g/2 (transmission over
// reflection). Each open_pbr_surface that may be thin-walled
// (geometry_thin_walled not the constant false) and has subsurface
// (subsurface_weight not the constant 0) gets that mix in a private copy of
// its graph. A graph without the two factors reading subsurface_color (a
// fixed library) is left as it is.
void ThinWalledSubsurfaceColorOnce(const MaterialX::DocumentPtr& doc)
{
    static const char* const kFactors[] = {"subsurface_thin_walled_brdf_factor",
                                           "subsurface_thin_walled_btdf_factor"};
    auto readsColor = [](const MaterialX::NodePtr& factor) {
        auto in1 = factor ? factor->getInput("in1") : nullptr;
        return in1 && in1->getInterfaceName() == "subsurface_color";
    };
    // The library's sheet: mix(fg: reflection, bg: transmission, 0.5), each
    // a BSDF scaled by its factor; returns the two unscaled lobes.
    auto lobes = [&](const MaterialX::NodeGraphPtr& graph) -> std::pair<MaterialX::NodePtr, MaterialX::NodePtr> {
        auto mix = graph->getNode("subsurface_thin_walled");
        if (!mix || mix->getCategory() != "mix" || !readsColor(graph->getNode(kFactors[0])) ||
            !readsColor(graph->getNode(kFactors[1])))
            return {};
        auto reflection = Producer(mix, "fg"), transmission = Producer(mix, "bg");
        if (!reflection || !transmission || reflection->getCategory() != "multiply" ||
            transmission->getCategory() != "multiply")
            return {};
        auto r = Producer(reflection, "in1"), t = Producer(transmission, "in1");
        if (!r || !t || Producer(reflection, "in2") != graph->getNode(kFactors[0]) ||
            Producer(transmission, "in2") != graph->getNode(kFactors[1]))
            return {};
        return {r, t};
    };
    std::vector<MaterialX::NodePtr> nodes;
    for (auto const& node : AllNodes(doc)) {
        if (LibraryCategory(node->getCategory()) != "open_pbr_surface") continue;
        // Nodes in implementation graphs (private copies) belong to the node
        // that uses the graph.
        auto parent = node->getParent() ? node->getParent()->asA<MaterialX::NodeGraph>() : nullptr;
        if (parent && parent->hasNodeDefString()) continue;
        if (ConstantOrDefault(node, "geometry_thin_walled") == "false" ||
            IsZero(ConstantOrDefault(node, "subsurface_weight")))
            continue;
        auto implementation = node->getImplementation("genmdl");
        auto graph = implementation ? implementation->asA<MaterialX::NodeGraph>() : nullptr;
        if (!graph || !lobes(graph).first) continue;
        nodes.push_back(node);
    }
    for (auto const& node : nodes) {
        const std::string name = node->getNamePath();
        PrivateGraph clone = ClonePrivateGraph(node);
        if (!clone) continue;
        auto [reflection, transmission] = lobes(clone.graph);
        if (reflection) {
            auto half = clone.graph->addNode("multiply", clone.graph->createValidChildName("prism_subsurface_g_half"),
                                             "float");
            half->addInput("in1", "float")->setInterfaceName("subsurface_scatter_anisotropy");
            half->addInput("in2", "float")->setValueString("0.5");
            auto weight = clone.graph->addNode("add", clone.graph->createValidChildName("prism_subsurface_mix"),
                                               "float");
            weight->addInput("in1", "float")->setValueString("0.5");
            weight->addInput("in2", "float")->setConnectedNode(half);
            auto mix = clone.graph->getNode("subsurface_thin_walled");
            mix->getInput("fg")->setConnectedNode(transmission);
            mix->getInput("bg")->setConnectedNode(reflection);
            auto amount = mix->getInput("mix");
            amount->removeAttribute("value");
            amount->setConnectedNode(weight);
        }
        FinishPrivateGraph(node, clone, bool(reflection));
        if (reflection && VerboseMdl())
            std::cout << "[MaterialX] " << name << ": thin-walled subsurface colour applied once, as "
                      << node->getCategory() << "\n";
    }
}

namespace {

// A node definition MaterialX's MDL generator samples at offset texture
// coordinates when it feeds heighttonormal directly (ConvolutionNode: the
// SAMPLE2D classification of 2D texture and procedural nodes with a vector2
// texcoord, called as one MDL function rather than a graph).
bool GeneratorSamples(const MaterialX::NodeDefPtr& def)
{
    if (!def) return false;
    const std::string group = def->getNodeGroup();
    auto texcoord = def->getActiveInput("texcoord");
    if ((group != "texture2d" && group != "procedural2d") || !texcoord || texcoord->getType() != "vector2")
        return false;
    auto impl = def->getImplementation("genmdl");
    return !(impl && impl->isA<MaterialX::NodeGraph>());
}

// A node that reads the surface's 2D texture coordinates.
bool TexcoordSource(const MaterialX::NodePtr& node)
{
    const std::string& category = node->getCategory();
    return node->getType() == "vector2" &&
           (category == "texcoord" || category == "geompropvalue" || category == "UsdPrimvarReader");
}

// An input left to its definition's default UV0 texture coordinates.
bool ReadsDefaultTexcoord(const MaterialX::NodeDefPtr& def, const MaterialX::InputPtr& input,
                          const std::string& name)
{
    auto declared = def ? def->getActiveInput(name) : nullptr;
    if (!declared || declared->getDefaultGeomPropString() != "UV0") return false;
    return !input || (Unconnected(input) && !input->hasValueString());
}

// The texture-coordinate step of the height samples: a quarter of a texel of
// a 1024 texture. MaterialX's MDL library samples at 0.001 (its
// mx_compute_sample_size_uv with constant derivatives), about a texel there,
// and its Sobel filter over three rows and columns of such samples smooths the
// height over about three texels, so bumps finer than that are lost.
constexpr float kHeightStep = 2.5e-4f;
// The z of the unnormalised normal (dh at -u minus dh at +u, the same for v,
// scaled): the library's Sobel filter at 0.001 gives z = 0.125 against eight
// times the slope's step 0.001, so z = 0.125 * 2 step / (8 * 0.001) keeps the
// tilt per unit of slope (about 0.064 dh/du) independent of the step.
constexpr float kHeightNormalZ = 0.125f * 2.0f * kHeightStep / (8.0f * 0.001f);
// Height samples read their texture coordinates quantised to 1/65536 (well
// below a texel of any texture), through floor, whose derivative is zero.
constexpr float kTexcoordQuantum = 65536.0f;

// The height-to-normal rewrite of one graph (HeightToNormal below).
class HeightGradient
{
public:
    HeightGradient(const MaterialX::GraphElementPtr& graph, std::set<std::string>& names)
        : m_graph(graph), m_names(names)
    {
    }

    // Replaces heighttonormal `node` by the central differences of its
    // height at offset texture coordinates; false when its height cannot be
    // followed. `direct`: the height is a texture or procedural node the
    // generator would sample itself, whose own texcoord input is offset (the
    // gradient stays in its texture coordinates).
    bool rewrite(const MaterialX::NodePtr& node, bool direct)
    {
        auto in = node->getInput("in");
        if (!in || !in->hasNodeName()) return false;
        auto source = m_graph->getNode(in->getNodeName());
        if (!source || (!direct && !followable(source))) return false;
        m_prefix = node->getName();
        const std::string output = in->getOutputString();
        // Samples at -u, +u, -v, +v (kHeightStep).
        constexpr std::array<std::array<float, 2>, 4> kOffsets{
            {{-kHeightStep, 0.0f}, {kHeightStep, 0.0f}, {0.0f, -kHeightStep}, {0.0f, kHeightStep}}};
        std::array<MaterialX::NodePtr, 4> s{};
        for (int index = 0; index < 4; ++index) {
            m_offset = kOffsets[index];
            m_sample = index;
            m_clones.clear();
            s[index] = direct ? cloneDirect(source) : clone(source);
            m_outputs[index] = output;
        }
        auto nx = binary("subtract", s[0], 0, s[1], 1), ny = binary("subtract", s[2], 2, s[3], 3);
        auto scale = node->getInput("scale");
        auto scaled = [&](const MaterialX::NodePtr& value) {
            auto product = add("multiply", "float");
            product->addInput("in1", "float")->setConnectedNode(value);
            auto in2 = product->addInput("in2", "float");
            if (scale) in2->copyContentFrom(scale);
            else in2->setValueString("1.0");
            return product;
        };
        auto combined = add("combine3", "vector3");
        combined->addInput("in1", "float")->setConnectedNode(scaled(nx));
        combined->addInput("in2", "float")->setConnectedNode(scaled(ny));
        combined->addInput("in3", "float")->setValueString(std::format("{}", kHeightNormalZ));
        auto unit = add("normalize", "vector3");
        unit->addInput("in", "vector3")->setConnectedNode(combined);
        auto half = add("multiply", "vector3", "ND_multiply_vector3FA");
        half->addInput("in1", "vector3")->setConnectedNode(unit);
        half->addInput("in2", "float")->setValueString("0.5");
        // The node keeps its name as the encoding's last step, so its
        // consumers stay connected.
        for (auto const& input : node->getInputs()) node->removeInput(input->getName());
        node->setCategory("add");
        node->setNodeDefString("ND_add_vector3FA");
        node->addInput("in1", "vector3")->setConnectedNode(half);
        node->addInput("in2", "float")->setValueString("0.5");
        return true;
    }

private:
    // Whether the height's graph stays in this graph (no other node graph's
    // outputs, whose nodes it could not offset).
    bool followable(const MaterialX::NodePtr& node)
    {
        if (!m_visiting.insert(node.get()).second) return true;
        for (auto const& input : node->getInputs()) {
            if (input->hasNodeGraphString()) return false;
            if (!input->hasNodeName()) continue;
            auto upstream = m_graph->getNode(input->getNodeName());
            if (!upstream || !followable(upstream)) return false;
        }
        return true;
    }

    // Whether `node` varies with the texture coordinates.
    bool dependent(const MaterialX::NodePtr& node)
    {
        if (auto found = m_dependent.find(node.get()); found != m_dependent.end()) return found->second;
        m_dependent[node.get()] = false; // a cycle does not depend through itself
        bool result = TexcoordSource(node);
        auto def = node->getNodeDef();
        if (def)
            for (auto const& declared : def->getActiveInputs())
                if (ReadsDefaultTexcoord(def, node->getInput(declared->getName()), declared->getName()))
                    result = true;
        for (auto const& input : node->getInputs())
            if (input->hasNodeName())
                if (auto upstream = m_graph->getNode(input->getNodeName()); upstream && dependent(upstream))
                    result = true;
        m_dependent[node.get()] = result;
        return result;
    }

    std::string name(const std::string& base)
    {
        std::string unique = m_graph->createValidChildName(base);
        while (!m_names.insert(unique).second || m_graph->getChild(unique))
            unique = m_graph->createValidChildName(unique + "_");
        return unique;
    }

    MaterialX::NodePtr add(const std::string& category, const std::string& type,
                           const std::string& nodedef = std::string())
    {
        auto node = m_graph->addNode(category, name(m_prefix + "_" + category), type);
        if (!nodedef.empty()) node->setNodeDefString(nodedef);
        return node;
    }

    // `a - b` or `a + b` of two float samples (index: the sample whose
    // output the connection names; -1 for a node made here).
    MaterialX::NodePtr binary(const std::string& op, const MaterialX::NodePtr& a, int ia,
                              const MaterialX::NodePtr& b, int ib)
    {
        auto node = add(op, "float");
        connect(node->addInput("in1", "float"), a, ia);
        connect(node->addInput("in2", "float"), b, ib);
        return node;
    }

    void connect(const MaterialX::InputPtr& input, const MaterialX::NodePtr& from, int index)
    {
        input->setConnectedNode(from);
        if (index >= 0 && !m_outputs[index].empty()) input->setOutputString(m_outputs[index]);
    }

    // The texture coordinates `source` gives, moved by this sample's offset.
    MaterialX::NodePtr offset(const MaterialX::NodePtr& source)
    {
        auto moved = add("add", "vector2", "ND_add_vector2");
        moved->addInput("in1", "vector2")->setConnectedNode(quantised(source));
        moved->addInput("in2", "vector2")->setValueString(std::format("{}, {}", m_offset[0], m_offset[1]));
        return moved;
    }

    // floor(t * kTexcoordQuantum) / kTexcoordQuantum of the texture
    // coordinates `source` gives (or of `input`'s connection or value): the
    // same coordinates to within 1/kTexcoordQuantum, with zero derivatives,
    // so the samples read the full-resolution level of a texture instead of
    // the one the ray footprint selects. Shared by the samples.
    MaterialX::NodePtr quantised(const MaterialX::NodePtr& source, const MaterialX::InputPtr& input = nullptr)
    {
        MaterialX::Element const* key = input ? static_cast<MaterialX::Element const*>(input.get()) : source.get();
        if (auto found = m_quantised.find(key); found != m_quantised.end()) return found->second;
        auto up = add("multiply", "vector2", "ND_multiply_vector2FA");
        auto in1 = up->addInput("in1", "vector2");
        if (input) in1->copyContentFrom(input);
        else in1->setConnectedNode(source);
        up->addInput("in2", "float")->setValueString(std::format("{}", kTexcoordQuantum));
        auto down = add("floor", "vector2", "ND_floor_vector2");
        down->addInput("in", "vector2")->setConnectedNode(up);
        // A division: the generated MDL writes a constant as small as
        // 1/65536 with too few digits.
        auto back = add("divide", "vector2", "ND_divide_vector2FA");
        back->addInput("in1", "vector2")->setConnectedNode(down);
        back->addInput("in2", "float")->setValueString(std::format("{}", kTexcoordQuantum));
        m_quantised[key] = back;
        return back;
    }

    // This sample's copy of a texture or procedural node the generator
    // samples itself, its texcoord input (connected, a value or the default
    // UV0) moved by the sample's offset.
    MaterialX::NodePtr cloneDirect(const MaterialX::NodePtr& node)
    {
        auto copy = m_graph->addNode(node->getCategory(),
                                     name(node->getName() + "_s" + std::to_string(m_sample)), node->getType());
        copy->copyContentFrom(node);
        auto texcoord = copy->getInput("texcoord");
        MaterialX::NodePtr base;
        if (texcoord && (!Unconnected(texcoord) || texcoord->hasValueString())) {
            base = quantised(nullptr, node->getInput("texcoord"));
        } else {
            if (!m_texcoord) {
                m_texcoord = add("texcoord", "vector2", "ND_texcoord_vector2");
                m_texcoord->addInput("index", "integer")->setValueString("0");
            }
            base = quantised(m_texcoord);
        }
        if (!texcoord) texcoord = copy->addInput("texcoord", "vector2");
        for (auto const& attribute : {"nodename", "nodegraph", "output", "interfacename", "value"})
            texcoord->removeAttribute(attribute);
        auto moved = add("add", "vector2", "ND_add_vector2");
        moved->addInput("in1", "vector2")->setConnectedNode(base);
        moved->addInput("in2", "vector2")->setValueString(std::format("{}, {}", m_offset[0], m_offset[1]));
        texcoord->setConnectedNode(moved);
        return copy;
    }

    // This sample's copy of `node`: nodes that vary with the texture
    // coordinates are copied with them offset; the others are shared.
    MaterialX::NodePtr clone(const MaterialX::NodePtr& node)
    {
        if (!dependent(node)) return node;
        if (TexcoordSource(node)) return offset(node);
        if (auto found = m_clones.find(node.get()); found != m_clones.end()) return found->second;
        auto copy = m_graph->addNode(node->getCategory(),
                                     name(node->getName() + "_s" + std::to_string(m_sample)), node->getType());
        copy->copyContentFrom(node);
        m_clones[node.get()] = copy;
        auto def = node->getNodeDef();
        for (auto const& input : copy->getInputs()) {
            if (!input->hasNodeName()) continue;
            auto upstream = m_graph->getNode(input->getNodeName());
            if (!upstream) continue;
            auto copied = clone(upstream);
            if (copied != upstream) {
                input->setNodeName(copied->getName());
                if (copied->getCategory() == "add" && TexcoordSource(upstream)) input->removeAttribute("output");
            }
        }
        if (def)
            for (auto const& declared : def->getActiveInputs()) {
                if (!ReadsDefaultTexcoord(def, copy->getInput(declared->getName()), declared->getName())) continue;
                if (!m_texcoord) {
                    m_texcoord = add("texcoord", "vector2", "ND_texcoord_vector2");
                    m_texcoord->addInput("index", "integer")->setValueString("0");
                }
                auto input = copy->getInput(declared->getName());
                if (!input) input = copy->addInput(declared->getName(), "vector2");
                input->setConnectedNode(offset(m_texcoord));
            }
        return copy;
    }

    MaterialX::GraphElementPtr m_graph;
    std::set<std::string>& m_names;
    std::string m_prefix;
    std::array<float, 2> m_offset{};
    int m_sample = 0;
    std::array<std::string, 4> m_outputs;
    std::map<MaterialX::Element const*, MaterialX::NodePtr> m_quantised;
    std::map<MaterialX::Node const*, MaterialX::NodePtr> m_clones;
    std::map<MaterialX::Node const*, bool> m_dependent;
    std::set<MaterialX::Node const*> m_visiting;
    MaterialX::NodePtr m_texcoord;
};

// A bump node as its library graph (NG_bump_vector3): heighttonormal of the
// height into normalmap. The node keeps its name as the normalmap.
MaterialX::NodePtr ExpandBump(const MaterialX::GraphElementPtr& graph, const MaterialX::NodePtr& node,
                              std::set<std::string>& names)
{
    std::string name = graph->createValidChildName(node->getName() + "_heighttonormal");
    while (!names.insert(name).second) name = graph->createValidChildName(name + "_");
    auto gradient = graph->addNode("heighttonormal", name, "vector3");
    gradient->setNodeDefString("ND_heighttonormal_vector3");
    if (auto height = node->getInput("height")) {
        gradient->addInput("in", "float")->copyContentFrom(height);
        node->removeInput("height");
    }
    node->setCategory("normalmap");
    node->setNodeDefString("ND_normalmap_float");
    node->addInput("in", "vector3")->setConnectedNode(gradient);
    return gradient;
}

} // namespace

// The specification computes heighttonormal (and bump, a heighttonormal into
// a normalmap) from the gradient of its height. MaterialX's MDL generator has
// no derivatives: its convolution samples the height at offset texture
// coordinates only when a 2D texture or procedural node feeds heighttonormal
// directly, by calling that node again; any other height (arithmetic over a
// texture, as a scaled or luminance height is, and bump always, whose graph
// receives its height as a parameter) gives nine equal samples and the
// unbumped normal. Where it does sample, it smooths the height over about
// three of its 0.001 steps, and the texture is read at the level of detail
// of the ray's footprint, which blurs it again. Bump nodes are expanded into
// their graph, and every heighttonormal becomes central differences over
// four copies of its height graph, each reading the texture coordinates
// (texcoord and vector2 primvar nodes, and inputs left to their default UV0;
// for a texture node read directly, its own texcoord input) moved by
// kHeightStep and quantised, which gives them zero derivatives: the samples
// read a texture's full resolution. Nodes that do not vary with the texture
// coordinates are shared, not copied.
void SampleHeightGradients(const MaterialX::DocumentPtr& doc)
{
    std::set<std::string> names;
    std::vector<MaterialX::GraphElementPtr> graphs{doc};
    for (auto const& graph : doc->getNodeGraphs())
        if (graph->getNodeDefString().empty()) graphs.push_back(graph); // not a definition's implementation
    for (auto const& graph : graphs)
        for (auto const& node : graph->getNodes()) names.insert(node->getName());
    for (auto const& graph : graphs) {
        std::vector<MaterialX::NodePtr> gradients;
        for (auto const& node : graph->getNodes()) {
            auto def = node->getNodeDef();
            if (!def) continue;
            if (def->getName() == "ND_bump_vector3") {
                gradients.push_back(ExpandBump(graph, node, names));
                if (VerboseMdl()) std::cout << "[MaterialX] " << node->getNamePath() << ": bump expanded\n";
            } else if (def->getName() == "ND_heighttonormal_vector3") {
                gradients.push_back(node);
            }
        }
        for (auto const& node : gradients) {
            auto in = node->getInput("in");
            if (!in || !in->hasNodeName()) {
                if (in && in->hasNodeGraphString())
                    std::cerr << "[MaterialX] WARNING: " << node->getNamePath()
                              << ": a height from another node graph is not sampled (flat normal)\n";
                continue;
            }
            auto source = graph->getNode(in->getNodeName());
            const bool direct =
                source && in->getOutputString().empty() && GeneratorSamples(source->getNodeDef());
            HeightGradient rewrite(graph, names);
            if (rewrite.rewrite(node, direct)) {
                if (VerboseMdl())
                    std::cout << "[MaterialX] " << node->getNamePath()
                              << ": height gradient sampled at offset texture coordinates\n";
            } else {
                std::cerr << "[MaterialX] WARNING: " << node->getNamePath()
                          << ": a height reading another node graph is not sampled (flat normal)\n";
            }
        }
    }
}

// The specification and MaterialX's GLSL generator split splittb on the
// texcoord's v (the top where v >= center); MaterialX's MDL library
// (mx_splittb_*) splits on u, like splitlr. The node becomes splitlr of the
// same type, whose MDL is correct, reading v as its u (a
// vector2 of v twice). valuet is the right value
// (v >= center), valueb the left. The node keeps its name, so whatever reads
// it stays connected.
void SplitTopBottomOnV(const MaterialX::DocumentPtr& doc)
{
    for (auto const& node : AllNodes(doc)) {
        auto def = node->getNodeDef();
        auto graph = node->getParent() ? node->getParent()->asA<MaterialX::GraphElement>() : nullptr;
        if (!graph || node->getCategory() != "splittb" || (def && def->getNodeString() != "splittb")) continue;
        const std::string type = node->getType();
        const std::string target = "ND_splitlr_" + type;
        if (!doc->getNodeDef(target)) continue;

        // v of the texcoord, as the u of a vector2 (MaterialX 1.39 has no vector2 swizzle definition).
        auto v = graph->addNode("extract", graph->createValidChildName(node->getName() + "_v"), "float");
        v->setNodeDefString("ND_extract_vector2");
        auto in = v->addInput("in", "vector2");
        if (auto texcoord = node->getInput("texcoord")) {
            in->copyContentFrom(texcoord);
            node->removeInput("texcoord");
        }
        if (!in->hasValueString() && Unconnected(in)) {
            // Unconnected and unvalued: the definition's default geometric property (UV0).
            auto uv = graph->addNode("texcoord", graph->createValidChildName(node->getName() + "_uv"), "vector2");
            uv->setNodeDefString("ND_texcoord_vector2");
            in->setConnectedNode(uv);
        }
        v->addInput("index", "integer")->setValueString("1");
        auto swap = graph->addNode("convert", graph->createValidChildName(node->getName() + "_vv"), "vector2");
        swap->setNodeDefString("ND_convert_float_vector2");
        swap->addInput("in", "float")->setConnectedNode(v);

        if (auto top = node->getInput("valuet")) top->setName("valuer");
        if (auto bottom = node->getInput("valueb")) bottom->setName("valuel");
        node->setCategory("splitlr");
        node->setNodeDefString(target);
        node->addInput("texcoord", "vector2")->setConnectedNode(swap);
        if (VerboseMdl())
            std::cout << "[MaterialX] " << node->getNamePath() << ": splittb split on v\n";
    }
}

namespace {

// Whether a chiang_hair_bsdf feeds `node`'s BSDF inputs (through mixes and
// other BSDF nodes).
bool ReadsHairBsdf(const MaterialX::NodePtr& node, std::set<MaterialX::NodePtr>& seen)
{
    if (!node || !seen.insert(node).second) return false;
    if (node->getCategory() == "chiang_hair_bsdf" || node->getCategory() == "prism_chiang_hair_bsdf")
        return true;
    for (auto const& input : node->getInputs())
        if (input->getType() == "BSDF" && ReadsHairBsdf(input->getConnectedNode(), seen)) return true;
    return false;
}

const std::string kHairSurface = "prism_hair_surface";

// ND_surface with pbrlib_1_6's mx_surface as its genmdl source, which keeps
// the BSDF's hair slot.
void EnsureHairSurface(const MaterialX::DocumentPtr& doc)
{
    const std::string name = "ND_" + kHairSurface;
    if (doc->getNodeDef(name)) return;
    auto nodedef = doc->addNodeDef(name, "surfaceshader", kHairSurface);
    nodedef->setNodeGroup("pbr");
    nodedef->addInput("bsdf", "BSDF");
    nodedef->addInput("edf", "EDF");
    nodedef->setInputValue("opacity", 1.0f);
    nodedef->setInputValue("thin_walled", false)->setIsUniform(true);
    auto implementation = doc->addImplementation("IM_" + kHairSurface + "_genmdl");
    implementation->setNodeDefString(name);
    implementation->setTarget("genmdl");
    implementation->setAttribute(
        "sourcecode", "material(thin_walled: {{thin_walled}}, surface: material_surface(scattering: "
                      "{{bsdf}}.surface.scattering, emission: {{edf}}.surface.emission), hair: {{bsdf}}.hair, "
                      "ior: {{bsdf}}.ior, volume: {{bsdf}}.volume, geometry: material_geometry(cutout_opacity: "
                      "{{opacity}}))");
}

} // namespace

// MaterialX's MDL library for MDL 1.9+ (pbrlib_1_9 mx_surface) drops the BSDF's
// hair slot. Surfaces over a hair BSDF become prism_hair_surface (pbrlib_1_6's).
void KeepHairSlot(const MaterialX::DocumentPtr& doc)
{
    for (auto const& node : AllNodes(doc)) {
        if (node->getCategory() != "surface") continue;
        std::set<MaterialX::NodePtr> seen;
        if (!ReadsHairBsdf(node, seen)) continue;
        EnsureHairSurface(doc);
        node->setCategory(kHairSurface);
        node->setNodeDefString("ND_" + kHairSurface);
        if (VerboseMdl()) std::cout << "[MaterialX] " << node->getNamePath() << ": surface keeps its hair BSDF\n";
    }
}

// cuticle_angle in [0, 1] (0.5: no tilt) maps to [-pi/2, pi/2] radians, as in the
// specification; MaterialX's MDL library passes it unmapped. The node becomes
// prism_chiang_hair_bsdf: the library's call with the angle remapped.
void RemapHairCuticleAngle(const MaterialX::DocumentPtr& doc)
{
    const std::string category = "prism_chiang_hair_bsdf", name = "ND_" + category;
    for (auto const& node : AllNodes(doc)) {
        if (node->getCategory() != "chiang_hair_bsdf") continue;
        auto def = node->getNodeDef();
        if (!def) continue;
        if (!doc->getNodeDef(name)) {
            auto nodedef = doc->addNodeDef(name, "BSDF", category);
            nodedef->setNodeGroup("pbr");
            for (auto const& input : def->getActiveInputs())
                nodedef->addInput(input->getName(), input->getType())->copyContentFrom(input);
            auto implementation = doc->addImplementation("IM_" + category + "_genmdl");
            implementation->setNodeDefString(name);
            implementation->setTarget("genmdl");
            implementation->setAttribute(
                "sourcecode",
                "material(hair: df::chiang_hair_bsdf(diffuse_reflection_weight: 0.0, diffuse_reflection_tint: "
                "color(0.0), roughness_R: {{roughness_R}}, roughness_TT: {{roughness_TT}}, roughness_TRT: "
                "{{roughness_TRT}}, cuticle_angle: ({{cuticle_angle}} - 0.5) * math::PI, absorption_coefficient: "
                "color({{absorption_coefficient}}), ior: {{ior}}))");
        }
        node->setCategory(category);
        node->setNodeDefString(name);
        if (VerboseMdl()) std::cout << "[MaterialX] " << node->getNamePath() << ": cuticle angle in radians\n";
    }
}

namespace {

// The node takes `category` and `type`, defined as its own definition with MDL source `source`.
void Redefine(const MaterialX::NodePtr& node, const std::string& category, const std::string& type,
              const std::string& source)
{
    auto doc = node->getDocument();
    const std::string name = "ND_" + category;
    if (!doc->getNodeDef(name)) {
        auto def = node->getNodeDef();
        if (!def) return;
        auto nodedef = doc->addNodeDef(name, type, category);
        nodedef->setNodeGroup(def->getNodeGroup());
        for (auto const& input : def->getActiveInputs())
            nodedef->addInput(input->getName(), input->getType())->copyContentFrom(input);
        auto implementation = doc->addImplementation("IM_" + category + "_genmdl");
        implementation->setNodeDefString(name);
        implementation->setTarget("genmdl");
        implementation->setAttribute("sourcecode", source);
    }
    node->setCategory(category);
    node->setType(type);
    node->setNodeDefString(name);
}

// The VDF multiplies that feed `node`'s VDF inputs.
void CollectVdfMultiplies(const MaterialX::NodePtr& node, std::set<MaterialX::NodePtr>& seen,
                          std::vector<MaterialX::NodePtr>& found)
{
    if (!node || !seen.insert(node).second) return;
    if (node->getCategory() == "multiply" && node->getType() == "VDF") found.push_back(node);
    for (auto const& input : node->getInputs())
        if (input->getType() == "VDF") CollectVdfMultiplies(input->getConnectedNode(), seen, found);
}

} // namespace

// MaterialX's MDL library drops the VDF's phase function in mx_volume and takes
// the EDF's exitance (pi times its radiance) as the radiance per distance;
// volumematerial has no MDL source. Its MDL generator emits only surface
// shaders under a material, so the pair becomes a surface shader and material.
void KeepVolumeShader(const MaterialX::DocumentPtr& doc)
{
    for (auto const& node : AllNodes(doc)) {
        if (node->getCategory() != "volumematerial") continue;
        auto shader = node->getInput("volumeshader");
        auto volume = shader ? shader->getConnectedNode() : nullptr;
        if (!volume || (volume->getCategory() != "volume" && volume->getCategory() != "prism_volume")) continue;
        Redefine(volume, "prism_volume", "surfaceshader",
                 "material(volume: material_volume(scattering: {{vdf}}.volume.scattering, absorption_coefficient: "
                 "{{vdf}}.volume.absorption_coefficient, scattering_coefficient: {{vdf}}.volume.scattering_coefficient, "
                 "emission_intensity: {{edf}}.surface.emission.intensity / math::PI))");
        shader->setName("surfaceshader");
        shader->setType("surfaceshader");
        if (shader->hasNodeGraphString())
            if (auto output = shader->getConnectedOutput()) output->setType("surfaceshader");
        node->setCategory("surfacematerial");
        node->setNodeDefString("ND_surfacematerial");
        if (VerboseMdl()) std::cout << "[MaterialX] " << node->getNamePath() << ": volume keeps its phase function\n";
    }
}

// A weighted VDF weighs both coefficients; MaterialX's MDL library computes the
// absorption as 1 - w (1 - a). Under volume shaders only.
void ScaleVolumeAbsorption(const MaterialX::DocumentPtr& doc)
{
    std::set<MaterialX::NodePtr> seen;
    std::vector<MaterialX::NodePtr> multiplies;
    for (auto const& node : AllNodes(doc))
        if (node->getType() == "volumeshader") CollectVdfMultiplies(node, seen, multiplies);
    for (auto const& node : multiplies) {
        auto def = node->getNodeDef();
        auto weight = def ? def->getActiveInput("in2") : nullptr;
        if (!weight) continue;
        Redefine(node, "prism_multiply_vdf_" + weight->getType(), "VDF",
                 "material(ior: {{in1}}.ior, volume: material_volume(scattering: {{in1}}.volume.scattering, "
                 "absorption_coefficient: {{in2}} * {{in1}}.volume.absorption_coefficient, scattering_coefficient: "
                 "{{in2}} * {{in1}}.volume.scattering_coefficient))");
        if (VerboseMdl()) std::cout << "[MaterialX] " << node->getNamePath() << ": absorption scaled by the weight\n";
    }
}
} // namespace materialx_repairs
