// DocumentLoader's repair registry and switch (repairs/registry.h): the
// syntax of the enabled set (all, none, -name,+name; unknown names warn), the
// registry's names, and per repair a document it changes: with the repair the
// document has the repaired form, without it (all others on) it does not. With
// none the loaded document is the authored one; with all it is what the
// loader gives without a set. The repair cases use MaterialX's own library;
// they are skipped without it.

#include "material/materialx/loader.h"
#include <MaterialXCore/Node.h>
#include <MaterialXCore/Util.h>
#include <MaterialXFormat/Util.h>
#include <MaterialXFormat/XmlIo.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace {
void require(bool condition, const std::string& message)
{
    if (!condition) throw std::runtime_error(message);
}

using materialx_repairs::Registry;

void Syntax()
{
    require(MaterialXRepairs().all() && MaterialXRepairs::All().all(), "the default set is all");
    require(MaterialXRepairs().enabled("layer-split") && !MaterialXRepairs::Parse("-layer-split").enabled("layer-split") &&
                MaterialXRepairs::Parse("-layer-split").spec() == "-layer-split" &&
                MaterialXRepairs::Parse("+layer-split").all(),
            "the layer split is on by default, named to disable");
    require(MaterialXRepairs::None().none() && !MaterialXRepairs::None().all(), "none is empty");
    for (const char* spec : {"", "all", " all ", ",", "none,all", "-thin-walled,all", "+thin-walled"})
        require(MaterialXRepairs::Parse(spec).all(), std::string("'") + spec + "' is all");
    for (const char* spec : {"none", " none ", "all,none", "-thin-walled,none"})
        require(MaterialXRepairs::Parse(spec).none(), std::string("'") + spec + "' is none");
    require(MaterialXRepairs::All().spec() == "all" && MaterialXRepairs::None().spec() == "none",
            "the specs of all and none");

    auto one = MaterialXRepairs::Parse("-thin-walled");
    require(!one.enabled("thin-walled") && one.enabled("connection-types") && !one.all() && !one.none(),
            "-thin-walled disables only thin-walled");
    require(one.spec() == "-thin-walled", "the spec of all but one: " + one.spec());
    auto spaced = MaterialXRepairs::Parse(" -thin-walled , - black-bases ,+thin-walled,  -black-bases");
    require(spaced.enabled("thin-walled") && !spaced.enabled("black-bases"), "items apply in order, spaces ignored");
    auto only = MaterialXRepairs::Parse("none,+connection-types,declared-input-types");
    require(only.enabled("connection-types") && only.enabled("declared-input-types") && !only.enabled("thin-walled"),
            "none,+a,b enables a and b");
    require(only.spec() == "none,+declared-input-types,+connection-types", "the spec of two: " + only.spec());
    require(MaterialXRepairs::Parse("-connection-types,-thin-walled").spec() == "-connection-types,-thin-walled" &&
                MaterialXRepairs::Parse("-thin-walled,-connection-types").spec() == "-connection-types,-thin-walled",
            "specs list repairs in registry order");

    std::vector<std::string> warnings;
    auto unknown = MaterialXRepairs::Parse("-bogus,+thin-walled,-nope,-black-bases", &warnings);
    require(warnings.size() == 2 && warnings[0].find("'bogus'") != std::string::npos &&
                warnings[1].find("'nope'") != std::string::npos,
            "unknown names warn, one line each");
    require(!unknown.enabled("black-bases") && unknown.enabled("thin-walled") && !unknown.enabled("bogus"),
            "unknown names are ignored, the others apply");
    warnings.clear();
    MaterialXRepairs::Parse("all,-thin-walled,none,+black-bases", &warnings);
    require(warnings.empty(), "known names do not warn");

    // Equal sets have equal specs, and specs parse back to the set.
    for (size_t first = 0; first < Registry().size(); ++first) {
        MaterialXRepairs set;
        for (size_t i = first; i < Registry().size(); i += 3) set.set(Registry()[i].name, false);
        require(MaterialXRepairs::Parse(set.spec()) == set, "spec round trip: " + set.spec());
        MaterialXRepairs inverse = MaterialXRepairs::None();
        for (size_t i = first; i < Registry().size(); i += 3) inverse.set(Registry()[i].name, true);
        require(MaterialXRepairs::Parse(inverse.spec()) == inverse, "spec round trip: " + inverse.spec());
    }
}

void Names()
{
    std::set<std::string_view> names;
    for (auto const& repair : Registry()) {
        const std::string name(repair.name);
        require(!name.empty() && name.front() != '-' && name.back() != '-' && name != "all" && name != "none",
                "a repair name: '" + name + "'");
        for (char c : name)
            require(std::islower(static_cast<unsigned char>(c)) || std::isdigit(static_cast<unsigned char>(c)) ||
                        c == '-',
                    "not kebab-case: " + name);
        require(names.insert(repair.name).second, "duplicate repair name " + name);
        require(!repair.description.empty() && repair.run, name + " has a description and a function");
        require(materialx_repairs::FindRepair(repair.name) == &repair, name + " is found by name");
    }
    require(materialx_repairs::FindRepair("bogus") == nullptr, "an unknown name is not found");
}

MaterialX::DocumentPtr gLibrary;

struct Options {
    bool clamp = false;
    bool distribute = false, unitIor = false; // the older MaterialX library's repairs
    bool autoUnits = false;                    // auto media units (openpbr-length-units)
};

// A stand-in for the working space (as materialx_loader_uniform_color).
DocumentLoader::UniformColorConversion Conversion()
{
    return {"acescg", [](const std::string&, std::array<float, 3>& rgb) {
                rgb = {rgb[0] * 2, rgb[1] * 3, rgb[2] * 4};
                return true;
            }};
}

std::string Xml(const std::string& body)
{
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n" + body + "</materialx>\n";
}

// Loads `body` with `repairs` (none given: the loader's default).
MaterialX::DocumentPtr Load(const std::string& name, const std::string& body, const Options& options,
                            const MaterialXRepairs* repairs)
{
    const auto path = std::filesystem::current_path() / ("repairs_" + name + ".mtlx");
    { std::ofstream out(path); out << Xml(body); }
    DocumentLoader loader(gLibrary, options.clamp, false);
    // Checks the repairs' graphs: no pruning (repairs/prune.cpp) on top.
    loader.setPruneRules(DocumentLoader::PruneRules::None());
    // The repairs alone: untagged colours stay as authored (the "working"
    // untagged colour policy), so "none" is the authored document.
    loader.setUntaggedColorPolicy(prism::color::UntaggedColorPolicy::MaterialsInWorkingSpace);
    loader.setUniformColorConversion(Conversion());
    loader.setDistributeLibraryLayers(options.distribute);
    loader.setZeroUnitIorReflections(options.unitIor);
    if (options.autoUnits) loader.setMediaUnits(prism::materials::MediaUnits::Auto);
    if (repairs) loader.setRepairs(*repairs);
    auto doc = loader.load(path.string());
    std::filesystem::remove(path);
    require(bool(doc), name + ": load failed");
    return doc;
}

std::string Text(const MaterialX::DocumentPtr& doc) { return MaterialX::writeToXmlString(doc); }

std::string Input(const std::string& name, const std::string& type, const std::string& value)
{
    return "    <input name=\"" + name + "\" type=\"" + type + "\" value=\"" + value + "\" />\n";
}

std::string Shader(const std::string& category, const std::string& inputs)
{
    return "  <" + category + " name=\"S\" type=\"surfaceshader\">\n" + inputs + "  </" + category + ">\n"
           "  <surfacematerial name=\"M\" type=\"material\">\n"
           "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"S\" />\n"
           "  </surfacematerial>\n";
}

const std::string kSurfaceOfL = "  <surface name=\"S\" type=\"surfaceshader\">\n"
                                "    <input name=\"bsdf\" type=\"BSDF\" nodename=\"L\" />\n  </surface>\n";

// The nodes of the document and of the repairs' private graphs (NG_prism_*).
std::vector<MaterialX::NodePtr> Find(const MaterialX::DocumentPtr& doc,
                                     const std::function<bool(const MaterialX::NodePtr&)>& match)
{
    std::vector<MaterialX::NodePtr> found;
    auto scan = [&](const MaterialX::GraphElementPtr& graph) {
        for (auto const& node : graph->getNodes())
            if (match(node)) found.push_back(node);
    };
    scan(doc);
    for (auto const& graph : doc->getNodeGraphs())
        if (graph->getName().rfind("NG_prism_", 0) == 0) scan(graph);
    return found;
}

MaterialX::NodePtr Upstream(const MaterialX::NodePtr& node, const char* input)
{
    auto port = node ? node->getInput(input) : nullptr;
    return port ? port->getConnectedNode() : nullptr;
}

size_t RtLobes(const MaterialX::DocumentPtr& doc)
{
    return Find(doc, [](const MaterialX::NodePtr& node) {
               auto mode = node->getInput("scatter_mode");
               return node->getCategory() == "dielectric_bsdf" && mode && mode->getValueString() == "RT" &&
                   !node->getDownstreamPorts().empty();
           }).size();
}

MaterialX::NodeGraphPtr Graph(const MaterialX::DocumentPtr& doc, const std::string& node)
{
    auto implementation = doc->getNode(node)->getImplementation("genmdl");
    require(implementation && implementation->isA<MaterialX::NodeGraph>(), node + " has no genmdl graph");
    return implementation->asA<MaterialX::NodeGraph>();
}

std::string ColorSpace(const MaterialX::DocumentPtr& doc, const std::string& node, const std::string& input)
{
    auto port = doc->getNode(node)->getInput(input);
    return port ? port->getColorSpace() : std::string("(no input)");
}

// Some graph reads the path's wavelength (the dispersion repair).
bool Dispersive(const MaterialX::DocumentPtr& doc)
{
    return !Find(doc, [](const MaterialX::NodePtr& node) {
                auto geomprop = node->getInput("geomprop");
                return node->getCategory() == "geompropvalue" && geomprop &&
                    geomprop->getValueString() == "prism:dispersion_wavelength";
            }).empty();
}
struct Case {
    std::string repair;
    std::string body;
    // The document has the repaired form.
    std::function<bool(const MaterialX::DocumentPtr&)> repaired;
    Options options;
    // The MaterialX version whose libraries have the repaired form
    // themselves, or empty: from it on, the form is there without the repair,
    // and the repair changes nothing.
    std::string fixedIn = {};
};

// The linked MaterialX is older than `version` ("1.39.6").
bool MaterialXOlderThan(const std::string& version)
{
    int major = 0, minor = 0, patch = 0;
    std::sscanf(version.c_str(), "%d.%d.%d", &major, &minor, &patch);
    const auto [linkedMajor, linkedMinor, linkedPatch] = MaterialX::getVersionIntegers();
    return std::tuple(linkedMajor, linkedMinor, linkedPatch) < std::tuple(major, minor, patch);
}

// A volume material over the VDF node `vdf`, and the VDF V0.
std::string VolumeOf(const std::string& vdf)
{
    return "  <anisotropic_vdf name=\"V0\" type=\"VDF\">\n" + Input("anisotropy", "float", "0.5") +
           "  </anisotropic_vdf>\n"
           "  <volume name=\"V\" type=\"volumeshader\">\n"
           "    <input name=\"vdf\" type=\"VDF\" nodename=\"" + vdf + "\" />\n  </volume>\n"
           "  <volumematerial name=\"VM\" type=\"material\">\n"
           "    <input name=\"volumeshader\" type=\"volumeshader\" nodename=\"V\" />\n  </volumematerial>\n";
}

std::vector<Case> Cases()
{
    const std::string glass = Input("base_weight", "float", "0") + Input("specular_roughness", "float", "0") +
                              Input("transmission_weight", "float", "1");
    std::vector<Case> cases = {
        {"color-space-names",
         "  <constant name=\"C\" type=\"color3\">\n"
         "    <input name=\"value\" type=\"color3\" value=\"0.5, 0.5, 0.5\" colorspace=\"srgb_tx\" />\n"
         "  </constant>\n",
         [](auto const& doc) { return ColorSpace(doc, "C", "value") == "srgb_texture"; }},
        {"unique-graph-node-names",
         "  <nodegraph name=\"G1\">\n"
         "    <constant name=\"N\" type=\"color3\">\n" + Input("value", "color3", "1, 0, 0") +
             "    </constant>\n"
             "    <output name=\"out\" type=\"color3\" nodename=\"N\" />\n"
             "  </nodegraph>\n"
             "  <nodegraph name=\"G2\">\n"
             "    <constant name=\"N\" type=\"color3\">\n" + Input("value", "color3", "0, 1, 0") +
             "    </constant>\n"
             "    <output name=\"out\" type=\"color3\" nodename=\"N\" />\n"
             "  </nodegraph>\n",
         [](auto const& doc) {
             auto out = doc->getNodeGraph("G2")->getOutput("out");
             return doc->getNodeGraph("G1")->getNode("N") && out && out->getNodeName() != "N" &&
                 doc->getNodeGraph("G2")->getNode(out->getNodeName());
         }},
        // One new name is taken; an identifier and a node with one output
        // keep their names, and a graph's input follows a top-level node.
        {"multi-output-node-names",
         "  <separate2 name=\"_Tex\" type=\"multioutput\" />\n"
         "  <separate2 name=\"2nd\" type=\"multioutput\" />\n"
         "  <separate2 name=\"color\" type=\"multioutput\" />\n"
         "  <constant name=\"n_Tex\" type=\"float\" />\n"
         "  <constant name=\"_one\" type=\"float\" />\n"
         "  <output name=\"o\" type=\"float\" nodename=\"_Tex\" output=\"outy\" />\n"
         "  <nodegraph name=\"G\">\n"
         "    <input name=\"x\" type=\"float\" nodename=\"2nd\" output=\"outx\" />\n"
         "    <separate2 name=\"_Graph\" type=\"multioutput\" />\n"
         "    <add name=\"_sum\" type=\"float\">\n"
         "      <input name=\"in1\" type=\"float\" nodename=\"_Graph\" output=\"outx\" />\n"
         "    </add>\n"
         "    <output name=\"out\" type=\"float\" nodename=\"_sum\" />\n"
         "  </nodegraph>\n",
         [](auto const& doc) {
             auto graph = doc->getNodeGraph("G");
             require(doc->getNode("color") && doc->getNode("n_Tex")->getCategory() == "constant" &&
                         doc->getNode("_one") && graph->getNode("_sum") &&
                         graph->getOutput("out")->getNodeName() == "_sum",
                     "multi-output-node-names renamed a node the generator can use");
             return doc->getOutput("o")->getNodeName() == "n_Tex_" && doc->getNode("n_Tex_") &&
                 graph->getInput("x")->getNodeName() == "n2nd" && doc->getNode("n2nd") &&
                 graph->getNode("_sum")->getInput("in1")->getNodeName() == "n_Graph" && graph->getNode("n_Graph");
         }},
        {"one-output-color-transform",
         "  <triplanarprojection name=\"T\" type=\"color3\">\n"
         "    <input name=\"filex\" type=\"filename\" value=\"x.png\" colorspace=\"srgb_texture\" />\n"
         "    <input name=\"filey\" type=\"filename\" value=\"y.png\" colorspace=\"srgb_texture\" />\n"
         "  </triplanarprojection>\n",
         [](auto const& doc) {
             return ColorSpace(doc, "T", "filex") == "srgb_texture" && ColorSpace(doc, "T", "filey") == "none";
         }},
        {"empty-image-color-space",
         "  <image name=\"I\" type=\"color3\">\n"
         "    <input name=\"file\" type=\"filename\" value=\"\" colorspace=\"srgb_texture\" />\n"
         "    <input name=\"default\" type=\"color3\" value=\"0.2, 0.6, 0.9\" colorspace=\"lin_rec709\" />\n"
         "  </image>\n",
         [](auto const& doc) {
             return ColorSpace(doc, "I", "file") == "none" && ColorSpace(doc, "I", "default") == "lin_rec709";
         }},
        {"matrix-primvar-readers",
         "  <surface name=\"P\" type=\"surfaceshader\" nodedef=\"ND_UsdPrimvarReader_matrix\">\n"
         "    <input name=\"varname\" type=\"string\" value=\"xf\" />\n"
         "  </surface>\n",
         [](auto const& doc) { return doc->getNode("P")->getCategory() == "constant"; }},
        {"declared-input-types", Shader("open_pbr_surface", Input("base_weight", "integer", "1")),
         [](auto const& doc) { return doc->getNode("S")->getInput("base_weight")->getType() == "float"; }},
        {"connection-types",
         "  <constant name=\"Col\" type=\"color3\">\n" + Input("value", "color3", "0.5, 0.5, 0.5") +
             "  </constant>\n"
             "  <standard_surface name=\"S\" type=\"surfaceshader\">\n"
             "    <input name=\"base\" type=\"float\" nodename=\"Col\" />\n"
             "  </standard_surface>\n",
         [](auto const& doc) { return doc->getNode("S")->getInput("base")->getNodeName() != "Col"; }},
        {"layers-over-mixes",
         "  <dielectric_bsdf name=\"R1\" type=\"BSDF\">\n" + Input("scatter_mode", "string", "R") +
             "  </dielectric_bsdf>\n"
             "  <dielectric_bsdf name=\"R2\" type=\"BSDF\">\n" +
             Input("scatter_mode", "string", "R") + Input("roughness", "float", "0.5") +
             "  </dielectric_bsdf>\n"
             "  <mix name=\"Top\" type=\"BSDF\">\n"
             "    <input name=\"fg\" type=\"BSDF\" nodename=\"R1\" />\n"
             "    <input name=\"bg\" type=\"BSDF\" nodename=\"R2\" />\n" +
             Input("mix", "float", "0.5") +
             "  </mix>\n"
             "  <oren_nayar_diffuse_bsdf name=\"D\" type=\"BSDF\" />\n"
             "  <layer name=\"L\" type=\"BSDF\">\n"
             "    <input name=\"top\" type=\"BSDF\" nodename=\"Top\" />\n"
             "    <input name=\"base\" type=\"BSDF\" nodename=\"D\" />\n"
             "  </layer>\n" +
             kSurfaceOfL,
         [](auto const& doc) { return doc->getNode("L")->getCategory() == "mix"; }},
        // OpenPBR's depth in centimetres (auto media units only).
        {"openpbr-length-units", Shader("open_pbr_surface", Input("transmission_depth", "float", "2")),
         [](auto const& doc) {
             auto depth = doc->getNode("S")->getInput("transmission_depth");
             return depth->getUnit() == "centimeter" && depth->getUnitType() == "distance";
         },
         Options{.autoUnits = true}},
        {"standard-surface-conductor-clamp",
         Shader("standard_surface", Input("specular_color", "color3", "1.001, 0.9, 0.5")),
         [](auto const& doc) {
             return doc->getNode("S")->getInput("specular_color")->getValueString().rfind("0.9999", 0) == 0;
         },
         Options{.clamp = true}},
        {"uniform-colors",
         Shader("gltf_pbr", "    <input name=\"attenuation_color\" type=\"color3\" value=\"0.5, 0.5, 0.5\" "
                            "colorspace=\"srgb_texture\" />\n"),
         [](auto const& doc) { return ColorSpace(doc, "S", "attenuation_color") == "acescg"; }},
        // The default, in the stand-in working space, is (0.25, 1/6, 0.125) in
        // lin_rec709; stored sRGB-encoded so the file's transform restores it.
        {"constant-address-defaults",
         "  <image name=\"I\" type=\"color3\">\n"
         "    <input name=\"file\" type=\"filename\" value=\"x.png\" colorspace=\"srgb_texture\" />\n"
         "    <input name=\"default\" type=\"color3\" value=\"0.5, 0.5, 0.5\" />\n"
         "    <input name=\"uaddressmode\" type=\"string\" value=\"constant\" />\n"
         "  </image>\n",
         [](auto const& doc) {
             auto input = doc->getNode("I")->getInput("default");
             const auto c = input->getValue()->template asA<MaterialX::Color3>();
             return input->getColorSpace() == "acescg" && std::abs(c[0] - 0.5371) < 1e-3 &&
                 std::abs(c[2] - (1.055 * std::pow(0.125, 1 / 2.4) - 0.055)) < 1e-4;
         }},
        {"thin-walled", Shader("open_pbr_surface", Input("geometry_thin_walled", "boolean", "true")),
         [](auto const& doc) { return bool(doc->getNode("M")->getInput("backsurfaceshader")); }},
        {"gltf-pbr-unit-ior-specular", Shader("gltf_pbr", Input("ior", "float", "1")),
         [](auto const& doc) {
             auto specular = doc->getNode("S")->getInput("specular");
             return specular && specular->getValueString() == "0";
         }},
        {"gltf-pbr-volume",
         Shader("gltf_pbr", Input("roughness", "float", "0") + Input("transmission", "float", "1") +
                                Input("thickness", "float", "1") + Input("attenuation_distance", "float", "1") +
                                Input("attenuation_color", "color3", "0.5, 0.8, 0.9")),
         [](auto const& doc) {
             return !Find(doc, [](const MaterialX::NodePtr& node) {
                         auto base = Upstream(node, "base");
                         return node->getCategory() == "layer" && base && base->getCategory() == "anisotropic_vdf";
                     }).empty();
         }},
        {"gltf-pbr-thin-walled", Shader("gltf_pbr", Input("transmission", "float", "1")),
         [](auto const& doc) {
             if (!doc->getNode("M")->getInput("backsurfaceshader")) return false;
             auto graph = Graph(doc, "S");
             if (!graph) return false;
             for (auto const& surface : graph->getNodes("surface"))
                 if (auto thin = surface->getInput("thin_walled"); !thin || thin->getValueString() != "true")
                     return false;
             return !graph->getNodes("surface").empty();
         }},
        // As the glTF loader writes IOR 1 (specular 0: not coupled).
        {"gltf-pbr-unit-ior",
         Shader("gltf_pbr", Input("roughness", "float", "0") + Input("transmission", "float", "1") +
                                Input("thickness", "float", "1") + Input("ior", "float", "1") +
                                Input("specular", "float", "0")),
         [](auto const& doc) {
             auto graph = Graph(doc, "S");
             if (!graph) return false;
             size_t zeroed = 0;
             // the layer split replaces a reflection lobe over a base by its split node, of the same weight
             for (const char* category : {"generalized_schlick_bsdf", "prism_schlick_layer_split"})
                 for (auto const& lobe : graph->getNodes(category)) {
                     auto weight = Upstream(lobe, "weight");
                     if (weight && weight->getCategory() == "ifgreater") ++zeroed;
                 }
             return zeroed == 2;
         }},
        {"transmission-fresnel", Shader("open_pbr_surface", glass),
         [](auto const& doc) { return RtLobes(doc) == 1; }},
        {"usd-preview-transmission",
         Shader("UsdPreviewSurface", Input("opacity", "float", "0.5") + Input("roughness", "float", "0")),
         [](auto const& doc) { return RtLobes(doc) == 1; }},
        {"lama-dielectric",
         "  <LamaDielectric name=\"L\" type=\"BSDF\">\n" + Input("roughness", "float", "0.2") +
             "  </LamaDielectric>\n" + kSurfaceOfL,
         [](auto const& doc) { return RtLobes(doc) == 1; }},
        {"lama-generalized-schlick",
         "  <LamaGeneralizedSchlick name=\"L\" type=\"BSDF\">\n" + Input("reflectivity", "color3", "0.04, 0.04, 0.04") +
             "  </LamaGeneralizedSchlick>\n" + kSurfaceOfL,
         [](auto const& doc) { return RtLobes(doc) == 1; }},
        {"black-bases", Shader("open_pbr_surface", Input("base_weight", "float", "0")),
         [](auto const& doc) { return !Graph(doc, "S")->getNode("dielectric_base"); }},
        {"dispersion",
         Shader("gltf_pbr", Input("roughness", "float", "0") + Input("transmission", "float", "1") +
                                Input("thickness", "float", "1") + Input("dispersion", "float", "1")),
         [](auto const& doc) { return Dispersive(doc); }},
        // The sheet mixes its lobes by 0.5 + g/2, transmission over reflection.
        {"thin-walled-subsurface-color",
         Shader("open_pbr_surface", Input("geometry_thin_walled", "boolean", "true") +
                                        Input("subsurface_weight", "float", "1")),
         [](auto const& doc) {
             auto mix = Graph(doc, "S")->getNode("subsurface_thin_walled");
             auto fg = Upstream(mix, "fg"), bg = Upstream(mix, "bg"), weight = Upstream(mix, "mix");
             return fg && bg && weight && fg->getName() == "subsurface_thin_walled_transmission_bsdf" &&
                    bg->getName() == "subsurface_thin_walled_reflection_bsdf" && weight->getCategory() == "add";
         },
         {},
         "1.39.6"},
        {"oren-nayar-energy",
         "  <oren_nayar_diffuse_bsdf name=\"On\" type=\"BSDF\">\n" + Input("roughness", "float", "1") +
             Input("energy_compensation", "boolean", "true") + "  </oren_nayar_diffuse_bsdf>\n",
         [](auto const& doc) { return doc->getNode("On")->getCategory() == "prism_oren_nayar_diffuse_bsdf"; }},
        // An authored position on noise3d: read from a constant node, not Pobject.
        {"geomprop-values",
         "  <noise3d name=\"N\" type=\"float\">\n" + Input("position", "vector3", "1, 2, 3") + "  </noise3d>\n",
         [](auto const& doc) {
             auto constant = Upstream(doc->getNode("N"), "position");
             return constant && constant->getCategory() == "constant" &&
                    constant->getInput("value")->getValueString() == "1, 2, 3";
         }},
        // A colour4 remap computes in vector4, between converts.
        {"remap-color4",
         "  <remap name=\"R\" type=\"color4\">\n" + Input("in", "color4", "0.5, 0.5, 0.5, 1") +
             Input("outlow", "color4", "0.1, 0.2, 0.3, 0.4") + "  </remap>\n",
         [](auto const& doc) {
             auto r = doc->getNode("R");
             auto compute = Upstream(r, "in");
             auto in = compute ? Upstream(compute, "in") : nullptr;
             return r->getCategory() == "convert" && compute && compute->getNodeDefString() == "ND_remap_vector4" &&
                    in && in->getCategory() == "convert" &&
                    in->getInput("in")->getValueString() == "0.5, 0.5, 0.5, 1";
         }},
        // bump over a scaled height of the texture coordinates: its graph
        // inline, the heighttonormal central differences of four offset copies.
        {"height-gradients",
         "  <texcoord name=\"Tc\" type=\"vector2\" />\n"
         "  <dotproduct name=\"H\" type=\"float\">\n"
         "    <input name=\"in1\" type=\"vector2\" nodename=\"Tc\" />\n" + Input("in2", "vector2", "0.3, 0.2") +
             "  </dotproduct>\n"
             "  <bump name=\"N\" type=\"vector3\">\n"
             "    <input name=\"height\" type=\"float\" nodename=\"H\" />\n"
             "  </bump>\n",
         [](auto const& doc) {
             auto n = doc->getNode("N");
             auto gradient = Upstream(n, "in");
             return n->getCategory() == "normalmap" && gradient && gradient->getCategory() == "add" &&
                    doc->getNodes("dotproduct").size() == 5 && doc->getNodes("floor").size() == 1 &&
                    doc->getNodes("heighttonormal").empty();
         }},
        // splittb splits on v: splitlr of v read twice, values swapped to left/right.
        {"splittb-axis",
         "  <splittb name=\"S\" type=\"color3\">\n" + Input("valuet", "color3", "1, 0, 0") +
             Input("valueb", "color3", "0, 0, 1") + Input("texcoord", "vector2", "0.2, 0.8") + "  </splittb>\n",
         [](auto const& doc) {
             auto s = doc->getNode("S");
             auto swap = Upstream(s, "texcoord");
             auto v = Upstream(swap, "in");
             auto uv = Upstream(v, "in"); // with geomprop-values, a constant holds the authored texcoord
             return s->getCategory() == "splitlr" && s->getNodeDefString() == "ND_splitlr_color3" &&
                    s->getInput("valuer")->getValueString() == "1, 0, 0" &&
                    s->getInput("valuel")->getValueString() == "0, 0, 1" && swap &&
                    swap->getCategory() == "convert" && v && v->getCategory() == "extract" &&
                    v->getInput("index")->getValueString() == "1" &&
                    (uv ? uv->getInput("value")->getValueString() : v->getInput("in")->getValueString()) ==
                        "0.2, 0.8";
         }},
        // A surface over a hair BSDF keeps the hair slot: prism_hair_surface.
        {"hair-slot",
         "  <chiang_hair_bsdf name=\"H\" type=\"BSDF\" />\n"
         "  <surface name=\"S\" type=\"surfaceshader\">\n"
         "    <input name=\"bsdf\" type=\"BSDF\" nodename=\"H\" />\n  </surface>\n",
         [](auto const& doc) {
             auto s = doc->getNode("S");
             return s->getCategory() == "prism_hair_surface" && s->getNodeDefString() == "ND_prism_hair_surface" &&
                    doc->getNodeDef("ND_prism_hair_surface");
         }},
        // The hair BSDF remaps its cuticle angle to radians: prism_chiang_hair_bsdf.
        {"hair-cuticle-angle",
         "  <chiang_hair_bsdf name=\"H\" type=\"BSDF\">\n" + Input("cuticle_angle", "float", "0.6") +
             "  </chiang_hair_bsdf>\n",
         [](auto const& doc) {
             auto h = doc->getNode("H");
             auto def = doc->getNodeDef("ND_prism_chiang_hair_bsdf");
             return h->getCategory() == "prism_chiang_hair_bsdf" && def && def->getInput("roughness_TRT") &&
                    h->getInput("cuticle_angle")->getValueString() == "0.6";
         }},
        // The volume and its material become a surface pair that generates MDL.
        {"volume-shader", VolumeOf("V0"),
         [](auto const& doc) {
             return doc->getNode("V")->getCategory() == "prism_volume" && doc->getNodeDef("ND_prism_volume") &&
                    doc->getNode("VM")->getCategory() == "surfacematerial" && doc->getNode("VM")->getInput("surfaceshader");
         }},
        // A weighted VDF weighs both coefficients.
        {"volume-vdf-multiply",
         VolumeOf("W") + "  <multiply name=\"W\" type=\"VDF\">\n"
                         "    <input name=\"in1\" type=\"VDF\" nodename=\"V0\" />\n" +
             Input("in2", "float", "2") + "  </multiply>\n",
         [](auto const& doc) { return doc->getNode("W")->getCategory() == "prism_multiply_vdf_float"; }},
        // The library's open_pbr_surface layers its reflection, a mix of two
        // lobes, over its substrate.
        {"old-mdl-layers-over-mixes", Shader("open_pbr_surface", ""),
         [](auto const& doc) {
             for (auto const& node : Graph(doc, "S")->getNodes("layer")) {
                 auto top = Upstream(node, "top");
                 if (top && top->getCategory() == "mix" && top->getType() == "BSDF") return false;
             }
             return true;
         },
         Options{.distribute = true}},
        // The coat and both specular layers (thin film and plain, distributed
        // over their mix) are split (those without a thin film with the rough
        // dielectric curve, the coat as coat-layering writes it).
        {"layer-split", Shader("open_pbr_surface", Input("coat_weight", "float", "1")),
         [](auto const& doc) {
             auto graph = Graph(doc, "S");
             return graph->getNodes("prism_dielectric_layer_split").size() +
                        graph->getNodes("prism_dielectric_reflection_split").size() +
                        graph->getNodes("prism_coat_reflection_split").size() +
                        graph->getNodes("prism_specular_reflection_split").size() +
                        graph->getNodes("prism_specular_reflection_split_mixed").size() ==
                    3;
         }},
        // The coat attenuates its base by the lobe's measured albedo at the
        // outgoing direction, with the IOR-scaled exponent.
        {"coat-layering", Shader("open_pbr_surface", Input("coat_weight", "float", "1")),
         [](auto const& doc) {
             auto coats = Graph(doc, "S")->getNodes("prism_coat_reflection_split");
             if (coats.size() != 1) return false;
             auto attenuation = Upstream(coats[0], "attenuation");
             auto exponent = Upstream(coats[0], "exponent");
             return attenuation && attenuation->getCategory() == "prism_coat_albedo" && exponent &&
                    exponent->getCategory() == "prism_coat_exponent";
         }},
        // The specular layer attenuates its diffuse base by the lobe's albedo
        // at the outgoing direction (measured for the rough-dielectric-
        // reflection curve, estimated for the library's); the transmission
        // part of the base keeps the library's curve layer (the rest of the
        // base).
        {"specular-layering", Shader("open_pbr_surface", Input("transmission_weight", "float", "0.5")),
         [](auto const& doc) {
             auto splits = Graph(doc, "S")->getNodes("prism_specular_reflection_split_mixed");
             if (splits.empty()) return false;
             for (auto const& split : splits) {
                 auto attenuation = Upstream(split, "attenuation");
                 auto diffuse = Upstream(split, "diffuse");
                 auto rest = Upstream(split, "base");
                 if (!attenuation ||
                     (attenuation->getCategory() != "prism_specular_albedo" &&
                      attenuation->getCategory() != "prism_coat_attenuation") ||
                     !diffuse ||
                     diffuse->getCategory().find("oren_nayar") == std::string::npos || !rest ||
                     rest->getCategory() != "mix" || rest->getName().find("_specular_rest") == std::string::npos ||
                     !Upstream(split, "diffuse_share"))
                     return false;
             }
             return true;
         }},
        // A coated metal's darkening reads K = lerp(K_s, K_r, r_b), clamped,
        // K_s the coat's albedo at the outgoing direction.
        {"coat-darkening",
         Shader("open_pbr_surface", Input("coat_weight", "float", "1") + Input("base_metalness", "float", "1")),
         [](auto const& doc) {
             auto graph = Graph(doc, "S");
             auto product = graph->getNode("Ebase_Kcoat");
             auto clamped = Upstream(product, "in2");
             auto k = Upstream(clamped, "in");
             auto ks = Upstream(k, "bg");
             auto kr = Upstream(k, "fg");
             return clamped && clamped->getCategory() == "clamp" && k && k->getCategory() == "mix" && ks &&
                    // the coat layering's measured albedo, or alone the library's smooth curve
                    (ks->getCategory() == "prism_coat_albedo" || ks->getCategory() == "prism_coat_attenuation") &&
                    kr && kr->getName() == "Kcoat" &&
                    Upstream(graph->getNode("one_minus_Kcoat"), "in2") == clamped;
         }},
        // A bare rough reflection lobe takes the rough dielectric curve: a
        // prism_dielectric_reflection fed by the curve's nodes.
        {"rough-dielectric-reflection",
         "  <dielectric_bsdf name=\"R\" type=\"BSDF\">\n" + Input("scatter_mode", "string", "R") +
             Input("roughness", "vector2", "0.5, 0.5") + "  </dielectric_bsdf>\n" +
             "  <surface name=\"S\" type=\"surfaceshader\">\n"
             "    <input name=\"bsdf\" type=\"BSDF\" nodename=\"R\" />\n  </surface>\n",
         [](auto const& doc) {
             auto lobe = Upstream(doc->getNode("S"), "bsdf");
             return lobe && lobe->getCategory() == "prism_dielectric_reflection" && !doc->getNode("R") &&
                    Upstream(lobe, "normal_reflectivity") && Upstream(lobe, "exponent");
         }},
        {"old-mdl-unit-ior-reflections",
         "  <dielectric_bsdf name=\"R\" type=\"BSDF\">\n" + Input("scatter_mode", "string", "R") +
             Input("ior", "float", "1") + "  </dielectric_bsdf>\n",
         [](auto const& doc) { return doc->getNode("R")->getInput("weight") &&
                                      doc->getNode("R")->getInput("weight")->hasNodeName(); },
         Options{.unitIor = true}},
    };
    return cases;
}

void Repairs()
{
    const std::vector<Case> cases = Cases();
    for (auto const& repair : Registry()) {
        const bool covered = std::any_of(cases.begin(), cases.end(), [&](auto const& c) { return c.repair == repair.name; });
        require(covered, "no case for the repair " + std::string(repair.name));
    }
    const MaterialXRepairs all = MaterialXRepairs::All(), none = MaterialXRepairs::None();
    for (auto const& c : cases) {
        require(materialx_repairs::FindRepair(c.repair) != nullptr, "a case for an unknown repair " + c.repair);
        MaterialXRepairs without;
        without.set(c.repair, false);
        // The layer split, the rough dielectric reflection and the specular layering distribute
        // the layers over mixes of dielectric tops they rewrite (in the document and in library
        // graphs), as these repairs do: off too to see them disabled.
        if (c.repair == "layers-over-mixes" || c.repair == "old-mdl-layers-over-mixes") {
            without.set("layer-split", false);
            without.set("rough-dielectric-reflection", false);
            without.set("specular-layering", false);
        }
        if (!c.fixedIn.empty() && !MaterialXOlderThan(c.fixedIn)) {
            MaterialXRepairs with = all;
            with.set(c.repair, true);
            auto off = Load(c.repair, c.body, c.options, &without);
            require(c.repaired(off), c.repair + ": MaterialX " + MaterialX::getVersionString() +
                                         " lacks the form its libraries have since " + c.fixedIn);
            require(Text(Load(c.repair, c.body, c.options, &with)) == Text(off),
                    c.repair + ": changes the document although MaterialX " + c.fixedIn + " has its form");
            continue;
        }
        MaterialXRepairs alone = MaterialXRepairs::None();
        alone.set(c.repair, true);
        // Opt-in repairs are off in all and the default: on with all plus it.
        const bool optIn = materialx_repairs::FindRepair(c.repair)->optIn;
        MaterialXRepairs with = all;
        with.set(c.repair, true);

        auto on = Load(c.repair, c.body, c.options, &with);
        require(c.repaired(on), c.repair + ": not repaired with all repairs");
        if (optIn)
            require(!c.repaired(Load(c.repair, c.body, c.options, nullptr)), c.repair + ": opt-in but on by default");
        else
            require(Text(on) == Text(Load(c.repair, c.body, c.options, nullptr)),
                    c.repair + ": all differs from the loader's default");
        auto off = Load(c.repair, c.body, c.options, &without);
        require(!c.repaired(off), c.repair + ": repaired although disabled");
        require(Text(on) != Text(off), c.repair + ": disabling it changes nothing");
        // Repairs that do not need another one (the couplings take the
        // uncoated IOR, the declared types precede the connection types).
        if (c.repair != "connection-types")
            require(c.repaired(Load(c.repair, c.body, c.options, &alone)), c.repair + ": not repaired alone");

        // None: the document as authored.
        auto authored = MaterialX::createDocument();
        MaterialX::readFromXmlString(authored, Xml(c.body));
        require(Text(Load(c.repair, c.body, c.options, &none)) == Text(authored),
                c.repair + ": none changes the document");
    }
}

// The coat repairs on a program that keeps inputs as runtime arguments (a
// template's kept values: materials sharing one program bind their own
// values). A kept input's value in the compiled document is one material's,
// so it must not skip a rewrite the other materials need. With the default
// pruning, which removes a unit-IOR specular reflection.
MaterialX::DocumentPtr LoadPruned(const std::string& name, const std::string& body)
{
    const auto path = std::filesystem::current_path() / ("repairs_" + name + ".mtlx");
    { std::ofstream out(path); out << Xml(body); }
    DocumentLoader loader(gLibrary, false, false);
    auto doc = loader.load(path.string());
    std::filesystem::remove(path);
    require(bool(doc), name + ": load failed");
    return doc;
}

// declared-input-types reads a value written as a number for an integer
// input; a number no int holds (or NaN, inf) is left as authored.
void IntegerValuesInRange()
{
    auto load = [](const std::string& value) {
        auto doc = Load("int_" + value, Shader("UsdPreviewSurface", Input("useSpecularWorkflow", "float", value)), {},
                        nullptr);
        auto input = doc->getNode("S")->getInput("useSpecularWorkflow");
        return input->getType() + " " + input->getValueString();
    };
    require(load("1.0") == "integer 1", "1.0 reads as the integer 1: " + load("1.0"));
    for (const char* value : {"1e20", "-1e20", "nan", "inf", "-inf"})
        require(load(value) == std::string("float ") + value, std::string(value) + " stays as authored: " + load(value));
}

void CoatRepairsKeepArguments()
{
    // A dielectric base (base_metalness 0) under a coat of the specular IOR:
    // the specular reflection folds to IOR 1 and is pruned with xi_s F_s.
    // Folded, r_b = 1 and the darkening keeps the library's K; with
    // base_metalness kept (another material is a metal), K must follow it.
    const std::string dielectric =
        Shader("open_pbr_surface", Input("base_metalness", "float", "0") + Input("specular_roughness", "float", "0.1") +
                                       Input("coat_weight", "float", "1") + Input("coat_ior", "float", "1.5"));
    auto darkened = [](const MaterialX::DocumentPtr& doc) {
        auto clamped = Upstream(Graph(doc, "S")->getNode("Ebase_Kcoat"), "in2");
        return clamped && clamped->getCategory() == "clamp";
    };
    {
        auto folded = LoadPruned("coat_darkening_folded", dielectric);
        require(!Graph(folded, "S")->getNode("scaled_specular_F0_clamped"),
                "coat-darkening (kept): the unit-IOR specular reflection was not pruned");
        require(!darkened(folded), "coat-darkening (kept): a folded dielectric base was rewritten");
    }
    {
        DocumentLoader::PruneKeep keep({"base_metalness", "specular_roughness"});
        require(darkened(LoadPruned("coat_darkening_kept", dielectric)),
                "coat-darkening (kept): a kept base_metalness skipped the rewrite");
    }
    // A coat of weight 0 in the compiled document, kept: another material
    // binds a coat_weight of 1 to the same program.
    const std::string uncoated = Shader("open_pbr_surface", Input("coat_weight", "float", "0"));
    auto layered = [](const MaterialX::DocumentPtr& doc) {
        return !Graph(doc, "S")->getNodes("prism_coat_reflection_split").empty();
    };
    require(!layered(LoadPruned("coat_layering_folded", uncoated)), "coat-layering (kept): a folded weight 0 was layered");
    {
        DocumentLoader::PruneKeep keep({"coat_weight"});
        require(layered(LoadPruned("coat_layering_kept", uncoated)),
                "coat-layering (kept): a kept coat_weight of 0 skipped the rewrite");
    }
    // An opaque dielectric: its specular layer over the diffuse lobe alone.
    // With transmission_weight kept (another material transmits), over the
    // diffuse lobe and the rest of the base, weighted by the runtime value.
    const std::string opaque = Shader("open_pbr_surface", Input("transmission_weight", "float", "0"));
    auto specular = [](const MaterialX::DocumentPtr& doc, const std::string& category) {
        return !Graph(doc, "S")->getNodes(category).empty();
    };
    {
        auto folded = LoadPruned("specular_layering_folded", opaque);
        require(specular(folded, "prism_specular_reflection_split") &&
                    !specular(folded, "prism_specular_reflection_split_mixed"),
                "specular-layering (kept): a folded opaque base was not layered over its diffuse lobe alone");
    }
    {
        DocumentLoader::PruneKeep keep({"transmission_weight"});
        auto kept = LoadPruned("specular_layering_kept", opaque);
        require(specular(kept, "prism_specular_reflection_split_mixed") &&
                    !specular(kept, "prism_specular_reflection_split"),
                "specular-layering (kept): a kept transmission_weight was not layered over the mixed base");
    }
    // The attenuation's node: the isotropic one for a folded zero anisotropy
    // (open_pbr_surface's specular_roughness_anisotropy, standard_surface's
    // specular_anisotropy, both by default), the anisotropic one otherwise.
    for (const char* surface : {"open_pbr_surface", "standard_surface"}) {
        const std::string name = std::string(surface) == "standard_surface" ? "specular_anisotropy"
                                                                             : "specular_roughness_anisotropy";
        auto isotropic = LoadPruned(std::string("specular_isotropic_") + surface, Shader(surface, ""));
        require(specular(isotropic, "prism_specular_albedo") && !specular(isotropic, "prism_specular_albedo_anisotropic"),
                std::string("specular-layering: ") + surface + " without anisotropy took the anisotropic node");
        auto anisotropic = LoadPruned(std::string("specular_anisotropic_") + surface,
                                      Shader(surface, Input(name, "float", "0.5")));
        require(specular(anisotropic, "prism_specular_albedo_anisotropic"),
                std::string("specular-layering: ") + surface + " with anisotropy took the isotropic node");
    }
    // standard_surface's sheen over a kept subsurface mix: distributed over
    // the mix, so the sheen over the diffuse lobe is the opaque part.
    {
        DocumentLoader::PruneKeep keep({"subsurface"});
        auto kept = LoadPruned("specular_layering_sheen",
                               Shader("standard_surface", Input("sheen", "float", "0.5")));
        require(specular(kept, "prism_specular_reflection_split_mixed"),
                "specular-layering (kept): a sheen over a kept subsurface mix was not layered");
    }
}

// The layer split rewrites the document's graphs and private copies, never
// the shared standard library (whose standard_surface graph names no node
// definition, as the document's own graphs do not).
void LayerSplitKeepsLibrary()
{
    const std::string before = Text(gLibrary);
    MaterialXRepairs repairs;
    repairs.set("layer-split", true);
    repairs.set("specular-layering", false); // rewrites the specular layer's split
    auto doc = Load("layer_split_library",
                    Shader("standard_surface", Input("coat", "float", "1")) , Options{}, &repairs);
    require(Text(gLibrary) == before, "layer-split: the standard library changed");
    require(!Find(doc, [](const MaterialX::NodePtr& node) {
                 return node->getCategory() == "prism_dielectric_layer_split" ||
                        node->getCategory() == "prism_dielectric_reflection_split";
             }).empty(),
            "layer-split: standard_surface's coat not split");
}

// Layers over a VDF base (ND_layer_vdf: the top's surface with the base's
// medium). The layer split leaves them alone (there is no base lobe to
// sample), and the layers distributed over a mix of tops, or reassociated,
// keep a VDF base on ND_layer_vdf. Each repaired document validates.
void LayersOverVdfBases()
{
    const std::string vdf = "  <anisotropic_vdf name=\"V\" type=\"VDF\">\n" +
                            Input("absorption", "vector3", "1, 0.35, 0.74") +
                            Input("scattering", "vector3", "0.18, 1, 0.06") + "  </anisotropic_vdf>\n";
    auto lobe = [](const std::string& name, const std::string& mode) {
        return "  <dielectric_bsdf name=\"" + name + "\" type=\"BSDF\">\n" + Input("scatter_mode", "string", mode) +
               Input("roughness", "vector2", "0.05, 0.05") + "  </dielectric_bsdf>\n";
    };
    auto layer = [](const std::string& name, const std::string& top, const std::string& base,
                    const std::string& baseType) {
        return "  <layer name=\"" + name + "\" type=\"BSDF\">\n    <input name=\"top\" type=\"BSDF\" nodename=\"" + top +
               "\" />\n    <input name=\"base\" type=\"" + baseType + "\" nodename=\"" + base + "\" />\n  </layer>\n";
    };
    const std::string mix = "  <mix name=\"Top\" type=\"BSDF\">\n"
                            "    <input name=\"fg\" type=\"BSDF\" nodename=\"R\" />\n"
                            "    <input name=\"bg\" type=\"BSDF\" nodename=\"T\" />\n" +
                            Input("mix", "float", "0.5") + "  </mix>\n";
    auto valid = [](const std::string& name, const MaterialX::DocumentPtr& doc) {
        std::string errors;
        require(doc->validate(&errors), name + ": the repaired document is invalid: " + errors);
    };
    auto splits = [](const MaterialX::DocumentPtr& doc) {
        return Find(doc, [](const MaterialX::NodePtr& node) {
                   return node->getCategory() == "prism_dielectric_layer_split" ||
                          node->getCategory() == "prism_dielectric_reflection_split";
               }).size();
    };
    // Every layer whose base is V reads it as a VDF.
    auto vdfBases = [](const std::string& name, const MaterialX::DocumentPtr& doc, size_t expected) {
        auto layers = Find(doc, [](const MaterialX::NodePtr& node) {
            auto base = Upstream(node, "base");
            return node->getCategory() == "layer" && base && base->getName() == "V";
        });
        require(layers.size() == expected, name + ": " + std::to_string(layers.size()) + " layers over the VDF, not " +
                                               std::to_string(expected));
        for (auto const& node : layers)
            require(node->getInput("base")->getType() == "VDF" && node->getNodeDef() &&
                        node->getNodeDef()->getName() == "ND_layer_vdf",
                    name + ": " + node->getName() + " does not layer over a VDF");
    };

    // A reflection over a medium: no split (it compiled to the error material).
    auto reflection = Load("vdf_reflection", lobe("R", "R") + vdf + layer("L", "R", "V", "VDF") + kSurfaceOfL,
                           Options{}, nullptr);
    valid("vdf_reflection", reflection);
    require(splits(reflection) == 0, "vdf_reflection: the layer over a VDF is split");
    require(reflection->getNode("L")->getCategory() == "layer", "vdf_reflection: the layer is rewritten");
    vdfBases("vdf_reflection", reflection, 1);

    // A mix of tops over a medium, distributed by layers-over-mixes and, with
    // it disabled, by the layer split's own distribution (which runs where
    // the graph has a layer to split: a coat over a diffuse beside it).
    const std::string mixed = lobe("R", "R") + lobe("T", "T") + mix + vdf + layer("L", "Top", "V", "VDF") + kSurfaceOfL;
    const std::string coat = lobe("C", "R") + "  <oren_nayar_diffuse_bsdf name=\"D\" type=\"BSDF\" />\n" +
                             layer("Coated", "C", "D", "BSDF");
    MaterialXRepairs splitOnly;
    splitOnly.set("layers-over-mixes", false);
    const std::vector<const MaterialXRepairs*> sets = {nullptr, &splitOnly};
    for (auto const* repairs : sets) {
        const std::string name = repairs ? "vdf_mix_split_only" : "vdf_mix";
        auto doc = Load(name, mixed + coat, Options{}, repairs);
        valid(name, doc);
        require(doc->getNode("L")->getCategory() == "mix", name + ": the layer is not distributed");
        require(splits(doc) == 1, name + ": " + std::to_string(splits(doc)) + " layers split, not the coat alone");
        vdfBases(name, doc, 2);
    }

    // A layer over a medium whose top is a layer over a mix: reassociated,
    // the medium stays the base of the lowest layer.
    const std::string nested = lobe("C", "R") + lobe("R", "R") + lobe("T", "T") + mix +
                               layer("Inner", "C", "Top", "BSDF") + vdf + layer("L", "Inner", "V", "VDF") +
                               kSurfaceOfL;
    auto reassociated = Load("vdf_nested", nested, Options{}, nullptr);
    valid("vdf_nested", reassociated);
    vdfBases("vdf_nested", reassociated, 2);
}

// gltf_pbr is thin-walled iff it transmits (transmission non-zero or
// connected) and its thickness is unconnected and 0; everything else keeps
// the closed surface.
void GltfThinWallRule()
{
    const std::string image = "  <image name=\"Tex\" type=\"float\">\n" + Input("file", "filename", "t.png") +
                              "  </image>\n";
    auto thin = [](const std::string& name, const std::string& body) {
        auto doc = Load(name, body, Options{}, nullptr);
        return bool(doc->getNode("M")->getInput("backsurfaceshader"));
    };
    const std::string transmissive = Input("transmission", "float", "0.8");
    require(thin("gltf_thin_default", Shader("gltf_pbr", transmissive)), "gltf_pbr thin wall: default thickness");
    require(thin("gltf_thin_zero", Shader("gltf_pbr", transmissive + Input("thickness", "float", "0"))),
            "gltf_pbr thin wall: thickness 0");
    require(thin("gltf_thin_textured_transmission",
                 image + Shader("gltf_pbr", "    <input name=\"transmission\" type=\"float\" nodename=\"Tex\" />\n")),
            "gltf_pbr thin wall: connected transmission");
    require(!thin("gltf_solid_thickness", Shader("gltf_pbr", transmissive + Input("thickness", "float", "0.5"))),
            "gltf_pbr thin wall: non-zero thickness stays solid");
    require(!thin("gltf_solid_textured_thickness",
                  image + Shader("gltf_pbr", transmissive +
                                                 "    <input name=\"thickness\" type=\"float\" nodename=\"Tex\" />\n")),
            "gltf_pbr thin wall: connected thickness stays solid");
    require(!thin("gltf_opaque", Shader("gltf_pbr", Input("transmission", "float", "0"))),
            "gltf_pbr thin wall: no transmission is unchanged");
    // Without transmission the document is as without the repair.
    MaterialXRepairs without;
    without.set("gltf-pbr-thin-walled", false);
    const std::string opaque = Shader("gltf_pbr", Input("roughness", "float", "0.3"));
    require(Text(Load("gltf_opaque_on", opaque, Options{}, nullptr)) ==
                Text(Load("gltf_opaque_off", opaque, Options{}, &without)),
            "gltf_pbr thin wall: an opaque surface changes");
    // The thin wall's glass is coupled into one RT dielectric (as solid
    // glass), unless transmission-fresnel is disabled.
    const std::string thinGlass = Shader("gltf_pbr", Input("roughness", "float", "0.5") + transmissive);
    require(RtLobes(Load("gltf_thin_coupled", thinGlass, Options{}, nullptr)) == 1,
            "gltf_pbr thin wall: the glass is not coupled");
    MaterialXRepairs uncoupled;
    uncoupled.set("transmission-fresnel", false);
    require(RtLobes(Load("gltf_thin_uncoupled", thinGlass, Options{}, &uncoupled)) == 0,
            "gltf_pbr thin wall: coupled although transmission-fresnel is disabled");
    // A thin wall has no medium, even with a finite attenuation distance.
    auto doc = Load("gltf_thin_attenuated",
                    Shader("gltf_pbr", transmissive + Input("attenuation_distance", "float", "1") +
                                           Input("attenuation_color", "color3", "0.5, 0.8, 0.9")),
                    Options{}, nullptr);
    require(Find(doc, [](const MaterialX::NodePtr& node) {
                auto base = Upstream(node, "base");
                return node->getCategory() == "layer" && base && base->getCategory() == "anisotropic_vdf";
            }).empty(),
            "gltf_pbr thin wall: a medium under a thin wall");
}
// Only refracting surfaces with a positive dispersion disperse; OpenPBR's
// uncoated glass refracts with coat_ior, which then takes the dispersive IOR.
void DispersionRule()
{
    auto dispersive = [](const std::string& name, const std::string& body) {
        return Dispersive(Load(name, body, Options{}, nullptr));
    };
    const std::string gltf = Input("transmission", "float", "1") + Input("thickness", "float", "0.5");
    require(dispersive("gltf_dispersive", Shader("gltf_pbr", gltf + Input("dispersion", "float", "0.5"))),
            "dispersion: gltf_pbr glass");
    require(!dispersive("gltf_zero", Shader("gltf_pbr", gltf + Input("dispersion", "float", "0"))),
            "dispersion: gltf_pbr dispersion 0");
    require(!dispersive("gltf_thin", Shader("gltf_pbr", Input("transmission", "float", "1") +
                                                            Input("dispersion", "float", "1"))),
            "dispersion: thin-walled gltf_pbr");
    require(!dispersive("gltf_opaque", Shader("gltf_pbr", Input("thickness", "float", "0.5") +
                                                              Input("dispersion", "float", "1"))),
            "dispersion: opaque gltf_pbr");
    const std::string glass = Input("base_weight", "float", "0") + Input("specular_roughness", "float", "0") +
                              Input("transmission_weight", "float", "1") + Input("specular_ior", "float", "1.5");
    const std::string scale = Input("transmission_dispersion_scale", "float", "1");
    require(!dispersive("openpbr_default", Shader("open_pbr_surface", glass)),
            "dispersion: open_pbr_surface without a dispersion scale");
    require(!dispersive("openpbr_thin", Shader("open_pbr_surface", glass + scale +
                                                   Input("geometry_thin_walled", "boolean", "true"))),
            "dispersion: thin-walled open_pbr_surface");
    require(!dispersive("openpbr_no_abbe", Shader("open_pbr_surface", glass + scale +
                                                      Input("transmission_dispersion_abbe_number", "float", "0"))),
            "dispersion: open_pbr_surface with an Abbe number 0");
    auto doc = Load("openpbr_dispersive", Shader("open_pbr_surface", glass + scale), Options{}, nullptr);
    require(Dispersive(doc), "dispersion: open_pbr_surface glass");
    // Only the repair's own nodes read the constant IOR. (coat_ior stays: the
    // material refracts with the base's IOR, coated or not.)
    for (auto const& node : Graph(doc, "S")->getNodes())
        if (node->getName().rfind("dispersion_", 0) != 0)
            for (auto const& input : node->getInputs())
                require(input->getInterfaceName() != "specular_ior",
                        "dispersion: " + node->getName() + "." + input->getName() + " reads the constant IOR");
    // Without the repair the document is unchanged.
    MaterialXRepairs without;
    without.set("dispersion", false);
    const std::string plain = Shader("gltf_pbr", gltf + Input("dispersion", "float", "0"));
    require(Text(Load("gltf_zero_on", plain, Options{}, nullptr)) ==
                Text(Load("gltf_zero_off", plain, Options{}, &without)),
            "dispersion: dispersion 0 changes the document");
}
// gltf-pbr-unit-ior edits solid transmissive gltf_pbr of IOR 1 only: not an
// IOR above 1, a thin wall, an opaque surface or coupled glass.
void GltfUnitIorRule()
{
    auto edited = [](const std::string& name, const std::string& inputs) {
        auto doc = Load(name, Shader("gltf_pbr", inputs), Options{}, nullptr);
        return !Find(doc, [](const MaterialX::NodePtr& node) {
                    return node->getCategory() == "ifgreater" &&
                        node->getName().find("_unit_ior_weight") != std::string::npos;
                }).empty();
    };
    const std::string solid = Input("transmission", "float", "1") + Input("thickness", "float", "1") +
                              Input("specular", "float", "0");
    require(edited("gltf_unit_ior", solid + Input("ior", "float", "1")), "gltf_pbr unit IOR: solid glass of IOR 1");
    require(edited("gltf_unit_ior_attenuated", solid + Input("ior", "float", "1") +
                                                   Input("attenuation_distance", "float", "1") +
                                                   Input("attenuation_color", "color3", "0.5, 0.8, 0.9")),
            "gltf_pbr unit IOR: attenuated solid glass of IOR 1");
    require(!edited("gltf_ior_1_2", solid + Input("ior", "float", "1.2")), "gltf_pbr unit IOR: IOR 1.2 unchanged");
    require(!edited("gltf_unit_ior_thin",
                    Input("transmission", "float", "1") + Input("specular", "float", "0") + Input("ior", "float", "1")),
            "gltf_pbr unit IOR: a thin wall unchanged");
    require(!edited("gltf_unit_ior_opaque", Input("thickness", "float", "1") + Input("ior", "float", "1")),
            "gltf_pbr unit IOR: an opaque surface unchanged");
    require(!edited("gltf_unit_ior_coupled", Input("transmission", "float", "1") + Input("thickness", "float", "1") +
                                                 Input("ior", "float", "1") + Input("specular", "float", "1")),
            "gltf_pbr unit IOR: coupled glass (specular 1) unchanged");
    // Without a specular input, IOR 1 has specular 0 (gltf-pbr-unit-ior-specular).
    require(edited("gltf_unit_ior_no_specular",
                   Input("transmission", "float", "1") + Input("thickness", "float", "1") + Input("ior", "float", "1")),
            "gltf_pbr unit IOR: solid glass of IOR 1 without a specular input");
}
// gltf-pbr-unit-ior-specular gives specular 0 to gltf_pbr of a constant IOR of
// at most 1 without a specular input, right after its ior input (as the glTF
// loader wrote it); an IOR above 1, a connected IOR and an authored specular
// stay as they are.
void GltfUnitIorSpecularRule()
{
    const std::string image = "  <image name=\"Tex\" type=\"float\">\n" + Input("file", "filename", "t.png") +
                              "  </image>\n";
    auto specular = [](const std::string& name, const std::string& body) {
        auto input = Load(name, body, Options{}, nullptr)->getNode("S")->getInput("specular");
        return input ? (input->hasNodeName() ? std::string("connected") : input->getValueString()) : std::string();
    };
    const std::string base = Input("base_color", "color3", "0.8, 0.2, 0.1") + Input("roughness", "float", "0.4");
    require(specular("gltf_ior_1", Shader("gltf_pbr", base + Input("ior", "float", "1"))) == "0",
            "gltf_pbr IOR 1 specular: IOR 1 without specular gets specular 0");
    require(specular("gltf_ior_below_1", Shader("gltf_pbr", base + Input("ior", "float", "0.9"))) == "0",
            "gltf_pbr IOR 1 specular: an IOR below 1 gets specular 0");
    require(specular("gltf_ior_1_5", Shader("gltf_pbr", base + Input("ior", "float", "1.5"))).empty(),
            "gltf_pbr IOR 1 specular: IOR 1.5 unchanged");
    require(specular("gltf_ior_default", Shader("gltf_pbr", base)).empty(),
            "gltf_pbr IOR 1 specular: the default IOR unchanged");
    require(specular("gltf_ior_1_specular", Shader("gltf_pbr", base + Input("ior", "float", "1") +
                                                                  Input("specular", "float", "0.5"))) == "0.5",
            "gltf_pbr IOR 1 specular: an authored specular is kept");
    require(specular("gltf_ior_1_specular_map",
                     image + Shader("gltf_pbr", base + Input("ior", "float", "1") +
                                                    "    <input name=\"specular\" type=\"float\" nodename=\"Tex\" />\n")) ==
                "connected",
            "gltf_pbr IOR 1 specular: a connected specular is kept");
    require(specular("gltf_ior_connected",
                     image + Shader("gltf_pbr", base + "    <input name=\"ior\" type=\"float\" nodename=\"Tex\" />\n"))
                .empty(),
            "gltf_pbr IOR 1 specular: a connected IOR unchanged");
    // The input order of the glTF loader's documents: specular right after ior.
    auto doc = Load("gltf_ior_order", Shader("gltf_pbr", base + Input("ior", "float", "1") +
                                                             Input("transmission", "float", "0.5")),
                    Options{}, nullptr);
    auto node = doc->getNode("S");
    require(node->getChildIndex("specular") == node->getChildIndex("ior") + 1,
            "gltf_pbr IOR 1 specular: specular follows ior");
    // Disabled, the document keeps no specular input.
    MaterialXRepairs without;
    without.set("gltf-pbr-unit-ior-specular", false);
    require(!Load("gltf_ior_1_off", Shader("gltf_pbr", base + Input("ior", "float", "1")), Options{}, &without)
                 ->getNode("S")
                 ->getInput("specular"),
            "gltf_pbr IOR 1 specular: written although disabled");
}
} // namespace

int main()
{
    try {
        Syntax();
        Names();
#ifndef PRISM_TEST_MATERIALX_ROOT
        std::cout << "no MaterialX libraries\n";
        return 77;
#else
        const std::filesystem::path root = PRISM_TEST_MATERIALX_ROOT;
        if (!std::filesystem::exists(root / "libraries" / "bxdf" / "open_pbr_surface.mtlx")) {
            std::cout << "no MaterialX libraries at " << root.string() << "\n";
            return 77;
        }
        gLibrary = MaterialX::createDocument();
        MaterialX::loadLibraries({"libraries"}, MaterialX::FileSearchPath(root.string()), gLibrary);
        Repairs();
        IntegerValuesInRange();
        CoatRepairsKeepArguments();
        GltfThinWallRule();
        LayerSplitKeepsLibrary();
        LayersOverVdfBases();
        DispersionRule();
        GltfUnitIorRule();
        GltfUnitIorSpecularRule();
        std::cout << "materialx_loader_repairs passed\n";
        return 0;
#endif
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
