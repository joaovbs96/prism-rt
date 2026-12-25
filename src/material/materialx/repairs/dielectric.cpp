// Dielectric repairs: thin walls, and reflection and transmission lobes
// coupled into one Fresnel dielectric
// (OpenPBR, standard_surface, gltf_pbr, UsdPreviewSurface, Lama). The gltf_pbr
// extension repairs are in gltf_pbr.cpp.
#include "repairs.h"

namespace materialx_repairs {

namespace {
MaterialX::NodePtr AddedTransmission(const MaterialX::GraphElementPtr& graph, const std::set<std::string>& before);
} // namespace

// MaterialX 1.39.4's open_pbr_surface graphs (genmdl variant included) never
// connect geometry_thin_walled to their <surface> constructor, so the MDL
// material is always closed: thin-walled glass refracts like a solid and
// fills with the transmission_depth medium. 1.39.5 (OpenPBR 1.1.1, a single
// graph) connects it, but the material still has no backface shader and keeps
// the depth. Such nodes get a private copy of their genmdl graph
// (ClonePrivateGraph) whose constructor is thin-walled; a thin-walled MDL
// material scatters with its backface BSDF from the back, so the material gets
// the same shader there (whose scattering the backends then compile once).
//
// OpenPBR's thin wall is an infinitesimal sheet whose transmittance at normal
// incidence is transmission_color, whatever transmission_depth says. The
// graph uses transmission_color as the tint only when the depth is zero
// (otherwise it becomes the volume's absorption, which a thin-walled MDL
// material ignores), so the depth is cleared as well.
//
// standard_surface's graph only uses thin_walled to pick translucency over
// subsurface scattering and has no thin_walled on its constructor, so its
// thin-walled glass refracts like a solid (and loses energy leaving it, R + T
// 0.64 at 41 degrees inside). Autodesk Standard Surface defines a thin wall
// as an infinitely thin shell that transmits without refraction, so such
// nodes get the same thin-walled graph when they transmit or scatter (an opaque one
// renders the same either way); standard_surface has no transmission medium.
//
// With `couple`, the thin-walled glass is coupled as well
// (RepairExpandedDielectric): the graphs layer a reflection-only dielectric
// over a transmission-only one, and libbsdf compensates multiple scattering
// for neither the custom-curve layering nor a transmission-only microfacet
// lobe, so rough thin walls lost energy at every crossing (R + T 0.57 at 85
// degrees for roughness 0.5). A thin-walled RT lobe compensates it and
// conserves energy. The thin-walled graph is coupled here because it becomes
// a private copy, which the coupling pass leaves alone.
void ExpandThinWalledOpenPbr(const MaterialX::DocumentPtr& doc, bool couple)
{
    std::vector<MaterialX::NodePtr> nodes;
    for (auto element : doc->traverseTree()) {
        auto node = element->asA<MaterialX::Node>();
        if (!node) continue;
        if (node->getCategory() == "open_pbr_surface" && IsTrueConstant(node->getInput("geometry_thin_walled")))
            nodes.push_back(node);
        else if (node->getCategory() == "standard_surface" && IsTrueConstant(node->getInput("thin_walled")) &&
                 (!IsZero(ConstantOrDefault(node, "transmission")) || !IsZero(ConstantOrDefault(node, "subsurface"))))
            nodes.push_back(node);
    }
    if (nodes.empty()) return;

    for (auto const& node : nodes) {
        if (node->getCategory() == "open_pbr_surface") {
            auto depth = node->getInput("transmission_depth");
            if (!depth) depth = node->addInput("transmission_depth", "float");
            for (const char* attribute : {"nodename", "nodegraph", "output", "interfacename"})
                depth->removeAttribute(attribute);
            depth->setValue(0.0f);
        }
        // Planned before cloning, while the node still has its library category.
        DielectricPlan plan = couple ? PlanDielectric(node, true) : DielectricPlan{};
        // A private copy of the MDL generator's own choice of implementation
        // (ClonePrivateGraph).
        PrivateGraph clone = ClonePrivateGraph(node);
        if (!clone) {
            std::cerr << "[MaterialX] WARNING: no graph for thin-walled " << node->getNamePath()
                      << "; it renders as a closed surface\n";
            continue;
        }
        const size_t surfaces = MakeSurfacesThinWalled(clone.graph);
        if (!surfaces) {
            DiscardPrivateGraph(node, clone);
            std::cerr << "[MaterialX] WARNING: no surface constructor for thin-walled " << node->getNamePath()
                      << "; it renders as a closed surface\n";
            continue;
        }
        const std::string name = node->getName();
        if (plan.couple) {
            FactorSharedLayerBases(clone.graph);
            if (RepairExpandedDielectric(clone.graph, AddedTransmission(clone.graph, {}),
                                         ExpandedSurfaces(clone.graph, OutputPorts(clone.graph)), node, plan))
                PruneExpansion(clone.graph, {});
            else
                std::cerr << "[MaterialX] WARNING: " << name << "'s thin-walled graph has no layered transmission"
                          << " lobe; its glass may lose energy\n";
        }
        PublishPrivateGraph(node, clone);
        ShareBackSurface(node);
        ReportPartialRepair(name, plan);
        if (VerboseMdl())
            std::cout << "[MaterialX] thin-walled " << name << " as " << node->getCategory() << " (" << surfaces
                      << " surface constructor)\n";
    }
}

size_t MakeSurfacesThinWalled(const MaterialX::NodeGraphPtr& graph)
{
    const std::vector<MaterialX::NodePtr> surfaces = ExpandedSurfaces(graph, OutputPorts(graph));
    for (auto const& surface : surfaces) {
        auto thin = surface->getInput("thin_walled");
        if (!thin) thin = surface->addInput("thin_walled", "boolean");
        for (const char* attribute : {"nodename", "nodegraph", "output", "interfacename"})
            thin->removeAttribute(attribute);
        thin->setValue(true);
    }
    return surfaces.size();
}

void ShareBackSurface(const MaterialX::NodePtr& node)
{
    for (auto const& material : node->getDocument()->getMaterialNodes()) {
        auto front = material->getInput("surfaceshader");
        if (!front || front->getConnectedNode() != node) continue;
        auto back = material->getInput("backsurfaceshader");
        if (back && (back->hasNodeName() || back->hasNodeGraphString())) continue;
        if (!back) back = material->addInput("backsurfaceshader", "surfaceshader");
        back->copyContentFrom(front);
    }
}

namespace {

// MaterialX's surface graphs (open_pbr_surface, standard_surface, gltf_pbr)
// build a dielectric as a reflection-only lobe layered over a mix of a
// transmission-only lobe and the opaque base:
//
//     layer(R, mix(T [over its VDF], opaque, transmission))
//
// MaterialX's MDL dielectric_bsdf turns the layer into df::custom_curve_layer
// (a Schlick curve). libbsdf weights a custom-curve base by
// 1 - max(curve(cos k1), curve(cos k2)) and, as the curve has no IOR, takes
// k2's cosine as is: for light leaving the medium k2 is the refracted
// direction, more grazing than k1, so the base loses curve(k2) - curve(k1).
// Smooth glass at 40 degrees inside keeps only R + T = 0.795, and a closed
// glass sphere in a white furnace renders 3% dark. The reflection-and-
// transmission dielectric (scatter_mode RT) splits by its exact Fresnel term
// and conserves energy; layering distributes over the mix, so the graph is
// rewritten as
//
//     mix(RT [over its VDF], layer(R, opaque), transmission)
//
// which is the same where R and T agree (callers check that the lobes have
// the same IOR and roughness). `transmission` is the expanded graph's
// scatter_mode "T" dielectric_bsdf (`mix` its substrate's port: "fg" in
// open_pbr_surface, standard_surface and gltf_pbr, "bg" in UsdPreviewSurface).
//
// Thin films: the reflection lobe (or, in open_pbr_surface and gltf_pbr, the
// thin-film side of a mix of reflection lobes) carries the film, and libbsdf
// applies a film around an RT lobe to its Fresnel term with R + T = 1, so the
// RT lobe gets the same film (a mix of filmed and plain RT lobes by the
// film's weight).
//
// Tints: with `split`, reflection and transmission are tinted differently
// (OpenPBR's transmission_color at depth 0, glTF's base_color, a tinted
// specular_color): RT stays untinted and prism_dielectric_split weights it by
// both tints. Callers don't combine a split with a thin film.
//
// `coupled` (optional) receives the new mix and the input that reads the
// glass ("fg" or "bg").
bool CoupleTransmissionFresnel(const MaterialX::GraphElementPtr& graph, const MaterialX::NodePtr& transmission,
                               const MaterialX::NodePtr& instance, bool split = false,
                               std::pair<MaterialX::NodePtr, std::string>* coupled = nullptr)
{
    auto mode = transmission->getInput("scatter_mode");
    if (!mode || IsBound(mode) || mode->getValueString() != "T") return false;
    MaterialX::NodePtr carrier = transmission; // T, or the layer of T over its VDF
    auto [consumer, port] = SoleConsumer(transmission);
    if (consumer && consumer->getCategory() == "layer" && port == "top") {
        carrier = consumer;
        std::tie(consumer, port) = SoleConsumer(carrier);
    }
    if (!consumer || consumer->getCategory() != "mix" || (port != "fg" && port != "bg")) return false;
    const MaterialX::NodePtr substrate = consumer;
    const std::string carrierSide = port, opaqueSide = port == "fg" ? "bg" : "fg";
    auto [layer, layerPort] = SoleConsumer(substrate);
    auto opaque = substrate->getInput(opaqueSide);
    if (!layer || layer->getCategory() != "layer" || layerPort != "base" || !opaque || !opaque->hasNodeName())
        return false;
    auto top = Producer(layer, "top");
    if (!top) return false;
    // The plain reflection lobe, and the thin-film one with its weight.
    MaterialX::NodePtr plain = top, filmed;
    MaterialX::InputPtr filmWeight;
    if (top->getCategory() == "mix") {
        filmed = Producer(top, "fg");
        plain = Producer(top, "bg");
        filmWeight = top->getInput("mix");
        if (!plain || !filmed) return false;
        if (!filmWeight || IsZero(ResolvedConstant(filmWeight, instance))) filmed = nullptr;
    } else if (auto film = top->getInput("thinfilm_thickness");
               film && !IsZero(ResolvedConstant(film, instance))) {
        filmed = top;
    }

    const std::vector<MaterialX::PortElementPtr> consumers = layer->getDownstreamPorts();
    mode->setValueString("RT");
    if (split) {
        EnsureHelperBsdf(graph->getDocument(), kDielectricSplit);
        auto node = graph->addNode(kDielectricSplit, graph->createValidChildName(transmission->getName() + "_split"),
                                   "BSDF");
        for (const char* input : {"weight", "roughness", "normal", "tangent"}) CopyInput(node, transmission, input);
        if (plain->getCategory() == "dielectric_bsdf") CopyInput(node, plain, "tint", "reflection_tint");
        CopyInput(node, transmission, "tint", "transmission_tint");
        auto tint = transmission->getInput("tint");
        if (!tint) tint = transmission->addInput("tint", "color3");
        for (const char* attribute : {"nodename", "nodegraph", "output", "interfacename"}) tint->removeAttribute(attribute);
        tint->setValueString("1, 1, 1");
        node->addInput("rt", "BSDF")->setNodeName(carrier->getName());
        carrier = node;
    } else if (filmed == top) {
        for (const char* input : {"thinfilm_thickness", "thinfilm_ior"}) CopyInput(transmission, filmed, input);
    } else if (filmed) {
        auto filmedT = graph->addNode("dielectric_bsdf", graph->createValidChildName(transmission->getName() + "_tf"),
                                      "BSDF");
        filmedT->copyContentFrom(transmission);
        for (const char* input : {"thinfilm_thickness", "thinfilm_ior"}) CopyInput(filmedT, filmed, input);
        MaterialX::NodePtr filmedCarrier = filmedT;
        if (carrier != transmission) {
            filmedCarrier = graph->addNode("layer", graph->createValidChildName(carrier->getName() + "_tf"), "BSDF");
            filmedCarrier->copyContentFrom(carrier);
            filmedCarrier->getInput("top")->setNodeName(filmedT->getName());
        }
        auto films = graph->addNode("mix", graph->createValidChildName(carrier->getName() + "_films"), "BSDF");
        films->addInput("fg", "BSDF")->setNodeName(filmedCarrier->getName());
        films->addInput("bg", "BSDF")->setNodeName(carrier->getName());
        if (filmWeight) films->addInput("mix", "float")->copyContentFrom(filmWeight);
        carrier = films;
    }
    layer->getInput("base")->setNodeName(opaque->getNodeName());
    auto mix = graph->addNode("mix", graph->createValidChildName(layer->getName() + "_fresnel_coupled"), "BSDF");
    mix->addInput(carrierSide, "BSDF")->setNodeName(carrier->getName());
    mix->addInput(opaqueSide, "BSDF")->setNodeName(layer->getName());
    if (auto weight = substrate->getInput("mix")) mix->addInput("mix", "float")->copyContentFrom(weight);
    RedirectConsumers(consumers, mix);
    graph->removeNode(substrate->getName());
    if (coupled) *coupled = {mix, carrierSide};
    return true;
}

// The coat of an expanded surface graph whose glass was coupled: the first
// layer under the surface constructor (below a sheen) with a reflection-only
// dielectric_bsdf on top. A smooth coat over smooth glass becomes a Fresnel
// layer (prism_fresnel_layer) with the coat's IOR and weight: MDL refracts
// the glass with the material IOR, and a Fresnel layer of the same IOR keeps
// exactly 1 - F for the refracted light (custom_curve_layer loses
// curve(k2) - curve(k1) of it leaving the medium, R + T 0.78 at 41 degrees
// inside). Rough coats or glass are left alone: the Fresnel layer's base
// weighting gains or loses more there than the curve layer does.
// `coatLobe` (optional) receives the coat's dielectric_bsdf.
bool ReplaceSmoothCoat(const MaterialX::GraphElementPtr& graph, const MaterialX::NodePtr& surface,
                       MaterialX::NodePtr* coatLobe = nullptr)
{
    MaterialX::NodePtr node = Producer(surface, "bsdf");
    for (int depth = 0; node && node->getCategory() == "layer" && depth < 4; ++depth) {
        auto top = Producer(node, "top");
        if (top && top->getCategory() == "sheen_bsdf") {
            node = Producer(node, "base");
            continue;
        }
        if (!top || top->getCategory() != "dielectric_bsdf") return false;
        if (ConstantOrDefault(top, "scatter_mode") != "R") return false;
        auto tint = top->getInput("tint");
        if (tint && (IsBound(tint) || !IsWhite(tint->getValueString()))) return false;
        auto base = node->getInput("base");
        if (!base || !base->hasNodeName()) return false;
        EnsureHelperBsdf(graph->getDocument(), kFresnelLayer);
        const std::vector<MaterialX::PortElementPtr> consumers = node->getDownstreamPorts();
        auto layer = graph->addNode(kFresnelLayer, graph->createValidChildName(node->getName() + "_fresnel"), "BSDF");
        for (const char* input : {"ior", "weight", "normal"}) CopyInput(layer, top, input);
        layer->addInput("coat", "BSDF")->setNodeName(BareReflection(graph, top, top->getName() + "_bare")->getName());
        layer->addInput("substrate", "BSDF")->copyContentFrom(base);
        RedirectConsumers(consumers, layer);
        if (coatLobe) *coatLobe = top;
        return true;
    }
    return false;
}

} // namespace

DielectricPlan PlanDielectric(const MaterialX::NodePtr& node, bool thinWalled)
{
    DielectricPlan plan;
    auto value = [&](const char* name) { return ConstantOrDefault(node, name); };
    auto declared = [&](const char* name) {
        auto nodedef = node->getNodeDef();
        return node->getInput(name) || (nodedef && nodedef->getActiveInput(name));
    };
    // Inputs the definition doesn't declare are zero.
    auto nonzero = [&](const char* name) { return declared(name) && !IsZero(value(name)); };
    auto transmissive = [&](const char* name) {
        auto input = node->getInput(name);
        return input && (IsBound(input) || !IsZero(input->getValueString()));
    };
    // A thin film needs untinted lobes; a coat is replaced when it and the
    // glass are smooth and share one IOR (MDL refracts with a single IOR; a
    // Fresnel layer of another IOR reflects totally inside at angles the
    // glass transmits, trapping light in closed glass).
    // Tints the definition doesn't declare leave the surface alone (a graph
    // other than MaterialX's).
    auto decide = [&](bool film, bool tinted, const char* coatWeight, const char* coatRoughness,
                      const char* roughness, const std::string& coatIor, const std::string& ior,
                      std::initializer_list<const char*> tints) {
        for (const char* tint : tints)
            if (!declared(tint)) return;
        if (film && tinted) {
            plan.partial.push_back("thin film over tinted glass");
            return;
        }
        bool sameIor = false;
        try { sameIor = !coatIor.empty() && !ior.empty() && std::stod(coatIor) == std::stod(ior); } catch (...) {}
        // Not coupled: MaterialX's own layering stays.
        if (tinted && nonzero(coatWeight) && !sameIor) {
            plan.partial.push_back("tinted glass under a coat of another IOR");
            return;
        }
        plan.couple = true;
        plan.split = tinted;
        if (nonzero(coatWeight)) {
            if (nonzero(coatRoughness) || nonzero(roughness)) plan.partial.push_back("rough coat");
            // A smooth coat's curve layer loses nothing over a thin wall,
            // which leaves at the angle it entered: it stays.
            else if (thinWalled) {}
            else if (!sameIor) plan.partial.push_back("coat of another IOR");
            else plan.coat = true;
        }
    };
    const std::string& category = node->getCategory();
    if (category == "open_pbr_surface") {
        if (!transmissive("transmission_weight") || (!thinWalled && value("geometry_thin_walled") != "false"))
            return plan;
        plan.transmissive = true;
        const bool tinted = !IsWhite(value("specular_color")) ||
                            !(IsWhite(value("transmission_color")) || IsPositive(value("transmission_depth")));
        decide(nonzero("thin_film_weight"), tinted, "coat_weight", "coat_roughness", "specular_roughness",
               value("coat_ior"), value("specular_ior"), {"specular_color", "transmission_color"});
        plan.matchedCoat = plan.coat && !nonzero("thin_film_weight");
        if (nonzero("coat_weight") && nonzero("coat_darkening")) plan.partial.push_back("coat darkening");
        if (nonzero("fuzz_weight")) plan.partial.push_back("fuzz");
    } else if (category == "standard_surface") {
        if (!transmissive("transmission") || (!thinWalled && value("thin_walled") != "false")) return plan;
        plan.transmissive = true;
        if (!IsOne(value("specular")) || nonzero("transmission_extra_roughness")) {
            plan.partial.push_back("specular weight or transmission_extra_roughness");
            return plan;
        }
        const bool tinted = !IsWhite(value("specular_color")) || !IsWhite(value("transmission_color"));
        decide(nonzero("thin_film_thickness"), tinted, "coat", "coat_roughness", "specular_roughness", value("coat_IOR"),
               value("specular_IOR"), {"specular_color", "transmission_color"});
    } else if (category == "gltf_pbr") {
        if (!transmissive("transmission")) return plan;
        plan.transmissive = true;
        if (!IsOne(value("specular")) || !IsWhite(value("specular_color"))) {
            plan.partial.push_back("specular or specular_color");
            return plan;
        }
        decide(nonzero("iridescence"), !IsWhite(value("base_color")), "clearcoat", "clearcoat_roughness", "roughness",
               "1.5", value("ior"), {"base_color"}); // gltf_pbr's clearcoat has IOR 1.5
        if (!IsBlack(value("sheen_color"))) plan.partial.push_back("sheen");
    }
    return plan;
}

void ReportPartialRepair(const std::string& name, const DielectricPlan& plan)
{
    if (plan.partial.empty()) return;
    std::string reasons;
    for (auto const& reason : plan.partial) reasons += (reasons.empty() ? "" : ", ") + reason;
    std::cerr << "[MaterialX] WARNING: " << (tMaterialLabel.empty() ? "" : tMaterialLabel + ": ") << name
              << ": layered transmission only partly repaired (not: " << reasons << "); its glass may lose energy\n";
}

namespace {

// The scatter_mode "T" dielectric_bsdf among a graph's nodes (but `before`).
MaterialX::NodePtr AddedTransmission(const MaterialX::GraphElementPtr& graph, const std::set<std::string>& before)
{
    MaterialX::NodePtr found;
    for (auto const& added : graph->getNodes()) {
        if (before.contains(added->getName()) || added->getCategory() != "dielectric_bsdf") continue;
        auto mode = added->getInput("scatter_mode");
        if (!mode || mode->getValueString() != "T") continue;
        if (found) return nullptr; // ambiguous
        found = added;
    }
    return found;
}

} // namespace

// MaterialX 1.39.3's gltf_pbr graph writes its dielectric as a mix of two
// layers over one base (the plain and the iridescent reflection, "the base
// layer BSDF is duplicated" for the code generators of the time); 1.39.5's,
// which the coupling matches, layers the mix of the two reflections over
// the base. mix(layer(a, X), layer(b, X), m) becomes layer(mix(a, b, m), X)
// (the mix node becomes the layer, so its consumers are unchanged) where both
// layers feed only the mix. Graphs without the shape are unchanged.
void FactorSharedLayerBases(const MaterialX::GraphElementPtr& graph)
{
    for (auto const& mix : graph->getNodes()) {
        if (mix->getCategory() != "mix" || mix->getType() != "BSDF") continue;
        auto fg = Producer(mix, "fg"), bg = Producer(mix, "bg");
        if (!fg || !bg || fg == bg || fg->getCategory() != "layer" || bg->getCategory() != "layer") continue;
        auto base = Producer(fg, "base");
        if (!base || base != Producer(bg, "base") || SoleConsumer(fg).first != mix ||
            SoleConsumer(bg).first != mix)
            continue;
        auto tops = graph->addNode("mix", graph->createValidChildName(mix->getName() + "_tops"), "BSDF");
        tops->addInput("fg", "BSDF")->copyContentFrom(fg->getInput("top"));
        tops->addInput("bg", "BSDF")->copyContentFrom(bg->getInput("top"));
        if (auto weight = mix->getInput("mix")) tops->addInput("mix", "float")->copyContentFrom(weight);
        for (const char* input : {"fg", "bg", "mix"}) mix->removeInput(input);
        mix->setCategory("layer");
        if (mix->hasNodeDefString()) mix->setNodeDefString("ND_layer_bsdf");
        mix->addInput("top", "BSDF")->setNodeName(tops->getName());
        mix->addInput("base", "BSDF")->setNodeName(base->getName());
        graph->removeNode(fg->getName());
        graph->removeNode(bg->getName());
        if (VerboseMdl())
            std::cout << "[MaterialX] " << mix->getNamePath() << ": mix of layers over one base factored\n";
        return FactorSharedLayerBases(graph); // the node list changed
    }
}

// Couple (and replace the smooth coat of) a surface's private graph by its
// plan; false when the graph didn't have the expected shape. `instance` is
// the surface node (the values of the graph's interface inputs).
bool RepairExpandedDielectric(const MaterialX::GraphElementPtr& graph, const MaterialX::NodePtr& transmission,
                              const std::vector<MaterialX::NodePtr>& surfaces, const MaterialX::NodePtr& instance,
                              DielectricPlan& plan)
{
    if (!transmission) return false;
    // OpenPBR layers its coat over glass with the IOR relative to the coat
    // (eta_s = specular_ior / coat_ior, 1 when they match), but an RT lobe
    // reflects with the material IOR: coupled, the glass under a coat of its
    // own IOR reflected again (R 0.078 at normal incidence instead of 0.04).
    // Under a matched coat the glass is a transmission-only lobe (the Fresnel
    // layer above it keeps exactly 1 - F), copied here before the coupling
    // makes it RT, and mixed with the RT glass by the coat's weight (the
    // uncoated part reflects at the glass). Both refract with specular_ior,
    // which the coat shares, for any coat weight (eta_s would make a partial
    // coat refract with a mix of the two).
    MaterialX::NodePtr bareCarrier;
    if (plan.matchedCoat) {
        auto ior = transmission->getInput("ior");
        if (!ior) ior = transmission->addInput("ior", "float");
        for (const char* attribute : {"nodename", "nodegraph", "output", "value"}) ior->removeAttribute(attribute);
        ior->setInterfaceName("specular_ior");
        auto bare = graph->addNode("dielectric_bsdf", graph->createValidChildName(transmission->getName() + "_coated"),
                                   "BSDF");
        bare->copyContentFrom(transmission);
        bareCarrier = bare;
        auto [carrier, port] = SoleConsumer(transmission);
        if (carrier && carrier->getCategory() == "layer" && port == "top") {
            bareCarrier = graph->addNode("layer", graph->createValidChildName(carrier->getName() + "_coated"), "BSDF");
            bareCarrier->copyContentFrom(carrier);
            bareCarrier->getInput("top")->setNodeName(bare->getName());
        }
    }
    std::pair<MaterialX::NodePtr, std::string> coupled;
    if (!CoupleTransmissionFresnel(graph, transmission, instance, plan.split, &coupled)) return false;
    if (plan.coat) {
        bool replaced = !surfaces.empty();
        MaterialX::NodePtr coat;
        for (auto const& surface : surfaces) replaced = ReplaceSmoothCoat(graph, surface, &coat) && replaced;
        if (!replaced) plan.partial.push_back("coat");
        auto glass = coupled.first ? coupled.first->getInput(coupled.second) : nullptr;
        if (replaced && bareCarrier && coat && glass) {
            auto mix = graph->addNode("mix", graph->createValidChildName(transmission->getName() + "_under_coat"), "BSDF");
            mix->addInput("fg", "BSDF")->setNodeName(bareCarrier->getName());
            mix->addInput("bg", "BSDF")->setNodeName(glass->getNodeName());
            auto weight = mix->addInput("mix", "float");
            if (auto coatWeight = coat->getInput("weight")) weight->copyContentFrom(coatWeight);
            else weight->setValue(1.0f);
            glass->setNodeName(mix->getName());
        }
    }
    return true;
}

void CoupleSurfaceTransmissionFresnel(const MaterialX::DocumentPtr& doc)
{
    std::vector<std::pair<MaterialX::NodePtr, DielectricPlan>> nodes;
    for (auto element : doc->traverseTree())
        if (auto node = element->asA<MaterialX::Node>()) {
            DielectricPlan plan = PlanDielectric(node);
            if (plan.couple || !plan.partial.empty()) nodes.emplace_back(node, plan);
        }
    for (auto& [node, plan] : nodes) {
        const std::string name = node->getName();
        PrivateGraph clone = plan.couple ? ClonePrivateGraph(node) : PrivateGraph{};
        if (!clone) {
            ReportPartialRepair(name, plan);
            continue;
        }
        FactorSharedLayerBases(clone.graph);
        const bool coupled = RepairExpandedDielectric(clone.graph, AddedTransmission(clone.graph, {}),
                                                      ExpandedSurfaces(clone.graph, OutputPorts(clone.graph)), node,
                                                      plan);
        if (!coupled) {
            DiscardPrivateGraph(node, clone);
            std::cerr << "[MaterialX] WARNING: " << name << "'s graph has no layered transmission"
                      << " lobe; its glass may lose energy\n";
        } else {
            PruneExpansion(clone.graph, {});
            PublishPrivateGraph(node, clone);
        }
        if (coupled && VerboseMdl())
            std::cout << "[MaterialX] " << name << ": reflection and transmission share one Fresnel"
                      << " dielectric" << (plan.split ? " (split by tint)" : "")
                      << (plan.coat ? ", smooth coat as a Fresnel layer" : "") << "\n";
        ReportPartialRepair(name, plan);
    }
}


namespace {

std::vector<MaterialX::NodePtr> AddedNodes(const MaterialX::GraphElementPtr& graph, const std::set<std::string>& before,
                                           const std::string& category, const char* mode = nullptr)
{
    std::vector<MaterialX::NodePtr> found;
    for (auto const& added : graph->getNodes()) {
        if (before.contains(added->getName()) || added->getCategory() != category) continue;
        if (mode) {
            auto input = added->getInput("scatter_mode");
            if (!input || input->getValueString() != mode) continue;
        }
        found.push_back(added);
    }
    return found;
}

std::vector<MaterialX::NodePtr> NodesOf(const MaterialX::DocumentPtr& doc, const std::string& category)
{
    std::vector<MaterialX::NodePtr> nodes;
    for (auto element : doc->traverseTree())
        if (auto node = element->asA<MaterialX::Node>(); node && node->getCategory() == category)
            nodes.push_back(node);
    return nodes;
}

bool SameColor(const std::string& a, const std::string& b)
{
    if (a.empty() || b.empty()) return false;
    try {
        MaterialX::Color3 x = MaterialX::fromValueString<MaterialX::Color3>(a);
        MaterialX::Color3 y = MaterialX::fromValueString<MaterialX::Color3>(b);
        return x == y;
    } catch (...) { return false; }
}

} // namespace

// UsdPreviewSurface with opacity < 1 in "transparent" mode (opacityMode 0,
// no opacityThreshold) refracts: MaterialX's graph (the one USD ships) is
//
//     layer(generalized_schlick R (F0 from ior), mix(diffuse, T (ior, smooth), opacity))
//
// and loses energy leaving the medium like the other surfaces (R + T 0.64 at
// 41 degrees inside). Its transmission is always smooth, so only a smooth
// specular lobe (roughness 0) agrees with it: such surfaces are rewritten as
//
//     mix(layer(R, diffuse), RT, opacity)
//
// (the opaque part keeps its Schlick reflection; the transparent part
// reflects with Fresnel's). A rough specular over the smooth transmission has
// no exact form (an RT lobe would blur the refraction), and neither do the
// metallic and specular workflows' tinted reflections or the clearcoat.
void CoupleUsdPreviewTransmission(const MaterialX::DocumentPtr& doc)
{
    for (auto const& node : NodesOf(doc, "UsdPreviewSurface")) {
        auto opacity = node->getInput("opacity");
        if (!opacity) continue;
        if (!IsBound(opacity)) {
            try { if (!(std::stod(opacity->getValueString()) < 1.0)) continue; } catch (...) { continue; }
        }
        auto value = [&](const char* name) { return ConstantOrDefault(node, name); };
        // A threshold makes opacity a cutout; presence mode a coverage.
        if (!IsZero(value("opacityThreshold")) || (!value("opacityMode").empty() && value("opacityMode") != "0"))
            continue;
        DielectricPlan plan;
        plan.transmissive = true;
        if (!IsZero(value("roughness"))) plan.partial.push_back("rough specular over smooth transmission");
        if (!IsZero(value("metallic"))) plan.partial.push_back("metallic");
        if (value("useSpecularWorkflow") != "0") plan.partial.push_back("specular workflow");
        if (!IsZero(value("clearcoat"))) plan.partial.push_back("clearcoat");
        const std::string name = node->getName();
        if (!plan.partial.empty()) {
            ReportPartialRepair(name, plan);
            continue;
        }
        const std::set<std::string> before;
        PrivateGraph clone = ClonePrivateGraph(node);
        if (!clone) continue;
        const MaterialX::NodeGraphPtr graph = clone.graph;
        auto transmissions = AddedNodes(graph, before, "dielectric_bsdf", "T");
        bool coupled = false;
        if (transmissions.size() == 1) {
            auto transmission = transmissions.front();
            auto [mixture, port] = SoleConsumer(transmission);
            auto diffuse = mixture ? mixture->getInput("fg") : nullptr;
            if (mixture && mixture->getCategory() == "mix" && port == "bg" && diffuse && diffuse->hasNodeName()) {
                transmission->setInputValue("scatter_mode", std::string("RT"));
                for (auto const& use : mixture->getDownstreamPorts()) {
                    auto layer = use->getParent() ? use->getParent()->asA<MaterialX::Node>() : nullptr;
                    if (!layer || layer->getCategory() != "layer" || use->getName() != "base") continue;
                    const std::vector<MaterialX::PortElementPtr> consumers = layer->getDownstreamPorts();
                    auto opaque = graph->addNode("layer", graph->createValidChildName(layer->getName() + "_opaque"), "BSDF");
                    opaque->addInput("top", "BSDF")->copyContentFrom(layer->getInput("top"));
                    opaque->addInput("base", "BSDF")->setNodeName(diffuse->getNodeName());
                    auto coupledMix =
                        graph->addNode("mix", graph->createValidChildName(layer->getName() + "_fresnel_coupled"), "BSDF");
                    coupledMix->addInput("fg", "BSDF")->setNodeName(opaque->getName());
                    coupledMix->addInput("bg", "BSDF")->setNodeName(transmission->getName());
                    if (auto weight = mixture->getInput("mix")) coupledMix->addInput("mix", "float")->copyContentFrom(weight);
                    RedirectConsumers(consumers, coupledMix);
                    coupled = true;
                }
            }
        }
        FinishPrivateGraph(node, clone, coupled);
        if (!coupled)
            std::cerr << "[MaterialX] WARNING: " << name << "'s graph has no layered transmission"
                      << " lobe; its glass may lose energy\n";
        else if (VerboseMdl())
            std::cout << "[MaterialX] " << name << ": transparent UsdPreviewSurface as an RT dielectric\n";
    }
}

// LamaDielectric layers its reflection over its transmission (over the
// interior VDF), both dielectric_bsdf with the same IOR, roughness and frame:
// layer(R, layer(T, VDF)) loses the energy of light leaving the medium. With
// equal tints (Lama's reflectionTint and transmissionTint are meant for
// external reflection and inward transmission; MaterialX applies each to its
// lobe on both sides) it is layer(RT, VDF).
void CoupleLamaDielectric(const MaterialX::DocumentPtr& doc)
{
    for (auto const& node : NodesOf(doc, "LamaDielectric")) {
        const std::string name = node->getName();
        if (!SameColor(ConstantOrDefault(node, "reflectionTint"), ConstantOrDefault(node, "transmissionTint"))) {
            DielectricPlan plan;
            plan.partial.push_back("reflectionTint other than transmissionTint");
            ReportPartialRepair(name, plan);
            continue;
        }
        const std::set<std::string> before;
        PrivateGraph clone = ClonePrivateGraph(node);
        if (!clone) continue;
        const MaterialX::NodeGraphPtr graph = clone.graph;
        auto transmissions = AddedNodes(graph, before, "dielectric_bsdf", "T");
        auto reflections = AddedNodes(graph, before, "dielectric_bsdf", "R");
        bool coupled = false;
        if (transmissions.size() == 1 && reflections.size() == 1) {
            auto [interior, port] = SoleConsumer(transmissions.front());
            auto [layer, layerPort] = SoleConsumer(reflections.front());
            if (interior && interior->getCategory() == "layer" && port == "top" && layer &&
                layer->getCategory() == "layer" && layerPort == "top" && Producer(layer, "base") == interior) {
                transmissions.front()->setInputValue("scatter_mode", std::string("RT"));
                RedirectConsumers(layer->getDownstreamPorts(), interior);
                coupled = true;
            }
        }
        FinishPrivateGraph(node, clone, coupled);
        if (!coupled)
            std::cerr << "[MaterialX] WARNING: " << name << "'s graph has no layered transmission"
                      << " lobe; its glass may lose energy\n";
        else if (VerboseMdl())
            std::cout << "[MaterialX] " << name << ": LamaDielectric as an RT dielectric\n";
    }
}

namespace {

// LamaGeneralizedSchlick layers multiply(R, reflectionTint) over its
// transmission; MaterialX's MDL generator threads a layer's base only into a
// top BSDF with a base input ("TODO handle mix, add, and multiply" in
// ClosureLayerNodeMdl), so the transmission is dropped and the surface only
// reflects. A Schlick curve is linear in its colors, so the tint moves into
// the reflection lobe's color0 and color90 and the lobe becomes the top. The
// Schlick layer over the refracting base keeps its exit loss (a Schlick curve
// has no IOR), and its transmission lobe carries a Schlick weight of its own
// on top of the layer's (T 0.92 at normal incidence), which is logged.
//
// When the curve is Fresnel's Schlick approximation (reflectivity90 white,
// reflectivityProfile 0.2, a gray constant reflectivity or IOR) and both
// tints agree, the node is instead the RT dielectric of that IOR over its
// interior, which conserves energy (its reflection becomes Fresnel's).
std::optional<float> LamaSchlickIor(const MaterialX::NodePtr& node)
{
    auto value = [&](const char* name) { return ConstantOrDefault(node, name); };
    if (!IsWhite(value("reflectivity90")) || !SameColor(value("reflectionTint"), value("transmissionTint")))
        return std::nullopt;
    try {
        if (std::abs(std::stod(value("reflectivityProfile")) - 0.2) > 1e-6) return std::nullopt;
        const std::string mode = value("fresnelMode");
        const MaterialX::Color3 c = MaterialX::fromValueString<MaterialX::Color3>(
            value(mode == "1" ? "IOR" : "reflectivity"));
        if (c[0] != c[1] || c[1] != c[2]) return std::nullopt;
        if (mode == "1") return c[0] > 1.0f ? std::optional<float>(c[0]) : std::nullopt;
        if (mode != "0" || !(c[0] > 0.0f && c[0] < 1.0f)) return std::nullopt;
        const float root = std::sqrt(c[0]);
        return (1.0f + root) / (1.0f - root);
    } catch (...) { return std::nullopt; }
}

bool LamaSchlickAsRt(const MaterialX::GraphElementPtr& graph, const std::set<std::string>& before, float ior)
{
    auto transmissions = AddedNodes(graph, before, "generalized_schlick_bsdf", "T");
    if (transmissions.size() != 1) return false;
    auto transmission = transmissions.front();
    auto [interior, port] = SoleConsumer(transmission);
    if (!interior || interior->getCategory() != "layer" || port != "top") return false;
    auto [tinted, tintPort] = SoleConsumer(interior);
    if (!tinted || tinted->getCategory() != "multiply" || tintPort != "in1") return false;
    auto [layer, layerPort] = SoleConsumer(tinted);
    if (!layer || layer->getCategory() != "layer" || layerPort != "base") return false;
    auto rt = graph->addNode("dielectric_bsdf", graph->createValidChildName(transmission->getName() + "_rt"), "BSDF");
    rt->setInputValue("ior", ior);
    CopyInput(rt, tinted, "in2", "tint");
    for (const char* input : {"roughness", "normal", "tangent", "distribution"}) CopyInput(rt, transmission, input);
    rt->setInputValue("scatter_mode", std::string("RT"));
    auto volume = graph->addNode("layer", graph->createValidChildName(interior->getName() + "_rt"), "BSDF");
    volume->addInput("top", "BSDF")->setNodeName(rt->getName());
    volume->addInput("base", "VDF")->copyContentFrom(interior->getInput("base"));
    RedirectConsumers(layer->getDownstreamPorts(), volume);
    return true;
}

} // namespace

void RepairLamaGeneralizedSchlick(const MaterialX::DocumentPtr& doc)
{
    for (auto const& node : NodesOf(doc, "LamaGeneralizedSchlick")) {
        const std::string name = node->getName();
        const std::optional<float> ior = LamaSchlickIor(node);
        const std::set<std::string> before;
        PrivateGraph clone = ClonePrivateGraph(node);
        if (!clone) continue;
        const MaterialX::NodeGraphPtr graph = clone.graph;
        if (ior && LamaSchlickAsRt(graph, before, *ior)) {
            FinishPrivateGraph(node, clone, true);
            if (VerboseMdl())
                std::cout << "[MaterialX] " << name << ": LamaGeneralizedSchlick as an RT dielectric of IOR " << *ior
                          << "\n";
            continue;
        }
        bool repaired = false;
        for (auto const& multiply : AddedNodes(graph, before, "multiply")) {
            if (multiply->getType() != "BSDF") continue;
            auto lobe = Producer(multiply, "in1");
            auto [layer, port] = SoleConsumer(multiply);
            auto tint = multiply->getInput("in2");
            if (!lobe || lobe->getCategory() != "generalized_schlick_bsdf" || !tint || !layer ||
                layer->getCategory() != "layer" || port != "top")
                continue;
            for (const char* color : {"color0", "color90"}) {
                auto tinted = graph->addNode("multiply", graph->createValidChildName(lobe->getName() + "_" + color),
                                             "color3");
                auto in1 = tinted->addInput("in1", "color3");
                if (auto source = lobe->getInput(color)) in1->copyContentFrom(source);
                else in1->setValueString("1, 1, 1");
                tinted->addInput("in2", "color3")->copyContentFrom(tint);
                auto input = lobe->getInput(color);
                if (!input) input = lobe->addInput(color, "color3");
                for (const char* attribute : {"value", "nodename", "nodegraph", "output", "interfacename"})
                    input->removeAttribute(attribute);
                input->setNodeName(tinted->getName());
            }
            layer->getInput("top")->setNodeName(lobe->getName());
            repaired = true;
        }
        FinishPrivateGraph(node, clone, repaired);
        if (!repaired) {
            std::cerr << "[MaterialX] WARNING: " << name << ": no tinted reflection over its transmission; "
                      << "MDL renders its reflection only\n";
            continue;
        }
        DielectricPlan plan;
        plan.partial.push_back("Schlick reflection over refraction");
        ReportPartialRepair(name, plan);
    }
}
} // namespace materialx_repairs
