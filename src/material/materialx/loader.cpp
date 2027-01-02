#include "loader.h"
#include "document_file.h"
#include "repairs/repairs.h"
#include "color/untagged_color.h"
#include <MaterialXFormat/XmlIo.h>
#include <MaterialXFormat/Util.h>
#include <MaterialXCore/Traversal.h>
#include <MaterialXCore/Util.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <format>
#include <iostream>
#include <mutex>
#include <set>
#include <tuple>
#include <vector>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string_view>

namespace {

// The verbosity of the DocumentLoader::load running on this thread
// (DocumentLoader::setVerbose: the renderer's "mdl" debug output).
thread_local bool tVerbose = false;

struct VerboseScope {
    bool previous;
    explicit VerboseScope(bool verbose) : previous(tVerbose) { tVerbose = verbose; }
    ~VerboseScope() { tVerbose = previous; }
};

// The inputs holding the textures `material` reads (non-empty filename
// values): of the nodes upstream of it, of the graph interfaces they read and
// of the document's own definitions and graphs that implement them.
std::vector<MaterialX::InputPtr> TextureInputs(const MaterialX::NodePtr& material)
{
    std::vector<MaterialX::InputPtr> result;
    std::set<MaterialX::ConstElementPtr> seen;
    std::vector<MaterialX::NodePtr> pending;
    if (material) pending.push_back(material);
    auto reach = [&](const MaterialX::InputPtr& input) {
        if (!input || !seen.insert(input).second) return;
        if (auto node = input->getConnectedNode()) pending.push_back(node);
        if (input->getType() == MaterialX::FILENAME_TYPE_STRING && !input->getValueString().empty())
            result.push_back(input);
    };
    while (!pending.empty()) {
        const MaterialX::NodePtr node = pending.back();
        pending.pop_back();
        if (!seen.insert(node).second) continue;
        for (auto const& input : node->getInputs()) {
            reach(input);
            if (input->hasInterfaceName()) reach(input->getInterfaceInput());
        }
        // Definitions of the document (the standard library is not attached).
        auto definition = node->getNodeDef();
        if (!definition) continue;
        for (auto const& input : definition->getActiveInputs()) reach(input);
        if (auto implementation = definition->getImplementation())
            if (auto graph = implementation->asA<MaterialX::NodeGraph>())
                for (auto const& output : graph->getOutputs())
                    if (auto inner = output->getConnectedNode()) pending.push_back(inner);
    }
    return result;
}

void AttachLibrary(const MaterialX::DocumentPtr& doc,
                   const MaterialX::DocumentPtr& library)
{
    if (!doc || !library) return;

    // A data-library reference avoids deep-copying the complete standard
    // library into every material.  importLibrary gives authored top-level
    // elements precedence, whereas data-library lookup checks the library
    // first, so retain the copying path for the uncommon override case.
    for (const auto& child : library->getChildren()) {
        const std::string name = child->getQualifiedName(child->getName());
        if (doc->getChild(name)) {
            doc->importLibrary(library);
            return;
        }
    }
    doc->setDataLibrary(library);
}
} // namespace

namespace materialx_repairs {

bool VerboseMdl() { return tVerbose; }

// What the DocumentLoader::load running on this thread repaired, for its
// one-line summary (the details are verbose output).
thread_local DocumentLoader::RepairCounts tRepairs;
// The material the load running on this thread belongs to, for its warnings.
thread_local std::string tMaterialLabel;

} // namespace materialx_repairs

using namespace materialx_repairs;

DocumentLoader::DocumentLoader(MaterialX::DocumentPtr stdlib, bool clamp,
                               bool fallback_sss_to_diffuse)
    : m_stdlib(stdlib), m_clamp(clamp),
      m_fallback_sss_to_diffuse(fallback_sss_to_diffuse)
{}

namespace {
thread_local bool tPruneAll = false;
thread_local const std::set<std::string>* tPruneKept = nullptr;
} // namespace

DocumentLoader::PruneRules DocumentLoader::PruneRules::None()
{
    PruneRules rules;
    rules.mix = rules.sheen = rules.layer = rules.unitIor = rules.multiply = false;
    return rules;
}

DocumentLoader::PruneRules DocumentLoader::PruneRules::Parse(const std::string& spec)
{
    PruneRules rules;
    size_t start = 0;
    while (start <= spec.size()) {
        const size_t end = std::min(spec.find(',', start), spec.size());
        std::string item = spec.substr(start, end - start);
        std::erase_if(item, [](unsigned char c) { return std::isspace(c); });
        start = end + 1;
        if (item.empty()) continue;
        if (item == "1" || item == "on" || item == "default") {
            const bool log = rules.log;
            rules = PruneRules{};
            rules.log = log;
            continue;
        }
        if (item == "log") {
            rules.log = true;
            continue;
        }
        if (item == "0" || item == "off" || item == "none") {
            const bool log = rules.log;
            rules = None();
            rules.log = log;
            continue;
        }
        if (item == "all") {
            rules.mix = rules.sheen = rules.layer = rules.unitIor = rules.multiply = true;
            continue;
        }
        bool enable = true;
        std::string name = item;
        if (name[0] == '+' || name[0] == '-') {
            enable = name[0] == '+';
            name.erase(0, 1);
        }
        bool* rule = name == "mix" ? &rules.mix
                     : name == "sheen" ? &rules.sheen
                     : name == "layer" ? &rules.layer
                     : name == "unit-ior" ? &rules.unitIor
                     : name == "multiply" ? &rules.multiply
                     : nullptr;
        if (rule) *rule = enable;
        else std::cerr << "[MaterialX] unknown PRISM_MATERIALX_PRUNE rule '" << item << "' ignored\n";
    }
    return rules;
}

DocumentLoader::PruneRules const& DocumentLoader::PruneRules::FromEnvironment()
{
    static const PruneRules rules = [] {
        const char* value = std::getenv("PRISM_MATERIALX_PRUNE");
        return value ? Parse(value) : PruneRules{};
    }();
    return rules;
}

DocumentLoader::PruneKeep::PruneKeep(std::set<std::string> inputs, bool all)
    : m_previousInputs(tPruneKept), m_previousAll(tPruneAll), m_inputs(std::move(inputs))
{
    tPruneKept = &m_inputs;
    tPruneAll = tPruneAll || all;
}
DocumentLoader::PruneKeep::~PruneKeep()
{
    tPruneKept = m_previousInputs;
    tPruneAll = m_previousAll;
}
bool DocumentLoader::PruneKeep::all() { return tPruneAll; }
bool DocumentLoader::PruneKeep::kept(const std::string& input) { return tPruneKept && tPruneKept->contains(input); }

std::string DocumentLoader::materialXVersionWarning(int major, int minor, int patch)
{
    using Version = std::tuple<int, int, int>;
    const Version version{major, minor, patch};
    const Version lo{kTestedMaterialXMin[0], kTestedMaterialXMin[1], kTestedMaterialXMin[2]};
    const Version hi{kTestedMaterialXMax[0], kTestedMaterialXMax[1], kTestedMaterialXMax[2]};
    if (version >= lo && version <= hi) return {};
    auto text = [](Version const& v) { return std::format("{}.{}.{}", std::get<0>(v), std::get<1>(v), std::get<2>(v)); };
    std::string range = text(lo);
    if (hi != lo) range += " to " + text(hi);
    return std::format("[MaterialX] WARNING: MaterialX {} is outside the tested range ({}); the compatibility "
                       "repairs target the graphs and MDL generators of those versions and may not apply or may apply "
                       "wrongly (docs/deployment.md)\n",
                       text(version), range);
}

bool DocumentLoader::warnOnceIfUntestedMaterialX()
{
    static std::once_flag once;
    bool printed = false;
    std::call_once(once, [&] {
        const auto [major, minor, patch] = MaterialX::getVersionIntegers();
        const std::string warning = materialXVersionWarning(major, minor, patch);
        if (!warning.empty()) {
            std::cerr << warning;
            printed = true;
        }
    });
    return printed;
}

bool DocumentLoader::HasUnitConversions(const MaterialX::DocumentPtr& doc)
{
    if (!doc) return false;
    for (const auto& element : doc->traverseTree()) {
        auto input = element->asA<MaterialX::Input>();
        if (!input || !input->hasUnit()) continue;
        auto parent = input->getParent();
        if (parent && parent->isA<MaterialX::Node>() && doc->getUnitTypeDef(input->getUnitType())) return true;
    }
    return false;
}

size_t DocumentLoader::TagUntaggedColors(const MaterialX::DocumentPtr& doc, const std::string& colorSpace,
                                         const std::string& imageSpace)
{
    if (!doc || (colorSpace.empty() && imageSpace.empty())) return 0;
    std::vector<std::pair<MaterialX::InputPtr, std::string>> tags;
    for (auto element : doc->traverseTree()) {
        auto input = element->asA<MaterialX::Input>();
        if (!input || !input->hasValueString()) continue;
        auto parent = input->getParent();
        // Values of nodes and of node graph interfaces; not the defaults of
        // node definitions, which the inputs that use them inherit.
        if (!parent || (!parent->isA<MaterialX::Node>() && !parent->isA<MaterialX::NodeGraph>())) continue;
        bool connected = false;
        for (const char* attribute : {"nodename", "nodegraph", "output", "interfacename"})
            connected = connected || input->hasAttribute(attribute);
        if (connected || !input->getActiveColorSpace().empty()) continue;
        const std::string& type = input->getType();
        if (type == "color3" || type == "color4") {
            if (!colorSpace.empty()) tags.emplace_back(input, colorSpace);
        } else if (type == MaterialX::FILENAME_TYPE_STRING && !imageSpace.empty()) {
            // MaterialX converts a filename's colour space on the output of
            // its node, so only colour-typed image nodes take one.
            auto node = parent->asA<MaterialX::Node>();
            const std::string nodeType = node ? node->getType() : std::string();
            if (nodeType == "color3" || nodeType == "color4") tags.emplace_back(input, imageSpace);
        }
    }
    for (auto const& [input, space] : tags) input->setColorSpace(space);
    if (VerboseMdl() && !tags.empty())
        std::cout << "[MaterialX] " << tags.size() << " untagged colour input(s) read as '"
                  << (colorSpace.empty() ? imageSpace : colorSpace) << "'\n";
    return tags.size();
}

MaterialX::DocumentPtr DocumentLoader::load(const std::string& filepath)
{
    warnOnceIfUntestedMaterialX();
    VerboseScope verbose(m_verbose);
    tRepairs = {};
    tMaterialLabel = m_label.empty() ? filepath : m_label;
    m_repairs = {};
    m_baseAlbedos.clear();
    MaterialX::DocumentPtr doc = MaterialX::createDocument();

    try {
        prism::materialx::ReadDocumentFile(doc, filepath);

        // Registered images (Scene::setImage): the file names they stand for.
        std::set<MaterialX::ConstElementPtr> substituted;
        if (!m_images.empty()) {
            for (auto element : doc->traverseTree()) {
                auto value = element->asA<MaterialX::ValueElement>();
                if (!value || value->getType() != "filename") continue;
                auto found = m_images.find(value->getValueString());
                if (found == m_images.end()) continue;
                value->setValueString(found->second.file);
                value->setFilePrefix("");
                substituted.insert(value);
                if (!found->second.colorSpace.empty() && !value->hasColorSpace())
                    value->setColorSpace(found->second.colorSpace);
            }
        }

        if (m_resolveTexture) {
            MaterialX::NodePtr material;
            for (auto const& node : doc->getMaterialNodes())
                if (!material && (m_material.empty() || node->getName() == m_material)) material = node;
            for (auto const& input : TextureInputs(material)) {
                if (substituted.contains(input)) continue;
                const auto name = m_resolveTexture(input->getResolvedValueString(), input->getActiveSourceUri(), filepath);
                if (!name) continue;
                input->setValueString(*name);
                input->setFilePrefix("");
            }
        }

        // Untagged colours, as the renderer reads them; before the repairs,
        // which convert or clamp colours by their colour space.
        using prism::color::UntaggedColorInput;
        TagUntaggedColors(
            doc, std::string(prism::color::UntaggedColorSpace(UntaggedColorInput::MaterialColor, m_untaggedColors)),
            std::string(prism::color::UntaggedColorSpace(UntaggedColorInput::MaterialImage, m_untaggedColors)));

        // Renderer compatibility preprocessing: the enabled repairs of the
        // registry (repairs/registry.h), in its order. Those of the authored
        // document run before importing stdlib so library implementations are
        // not rewritten. Only this in-memory document changes, never the asset
        // file.
        // OpenPBR's lengths in auto media units (openpbr-length-units, an
        // authored-stage repair) are tagged before the library is attached.
        RepairContext context{doc, m_stdlib, m_enabledRepairs, m_clamp, m_distributeLibraryLayers,
                              m_zeroUnitIorReflections, &m_uniformColors,
                              m_mediaUnits == prism::materials::MediaUnits::Auto};
        RunRepairs(RepairStage::Authored, context);

        // The opt-in SSS fallback (not a repair: its own setting), on the
        // authored document.
        if (m_fallback_sss_to_diffuse) {
            // Collect first: adding an absent weight input mutates the tree.
            std::vector<MaterialX::NodePtr> surface_nodes;
            for (auto element : doc->traverseTree()) {
                auto node = element->asA<MaterialX::Node>();
                if (node && (node->getCategory() == "standard_surface" ||
                             node->getCategory() == "open_pbr_surface"))
                    surface_nodes.push_back(node);
            }
            for (auto node : surface_nodes) {
                const std::string weight = node->getCategory() == "standard_surface"
                    ? "subsurface" : "subsurface_weight";
                auto input = node->getInput(weight);
                bool authoredUnsupportedSss = false;
                if (input) {
                    authoredUnsupportedSss = input->hasAttribute("nodename") ||
                        input->hasAttribute("nodegraph") ||
                        input->hasAttribute("output") ||
                        input->hasAttribute("interfacename");
                    if (!authoredUnsupportedSss && !input->getValueString().empty()) {
                        try {
                            authoredUnsupportedSss = std::stof(input->getValueString()) != 0.0f;
                        } catch (...) {
                            authoredUnsupportedSss = true;
                        }
                    }
                }
                if (!input) input = node->addInput(weight, "float");

                // A value does not override a connection. Remove every binding
                // form, including graph outputs and inherited graph interfaces.
                for (const char* attribute : {"nodename", "nodegraph", "output", "interfacename"})
                    input->removeAttribute(attribute);
                input->setValue(0.0f);
                if (authoredUnsupportedSss)
                    std::cerr << "[MaterialX] WARNING: unsupported authored SSS disabled at "
                              << node->getNamePath() << "." << weight << "\n";
                else if (VerboseMdl())
                    std::cout << "[MaterialX] SSS-to-diffuse fallback: "
                              << node->getNamePath() << "." << weight << " = 0\n";
            }
        }

        // Attach after preprocessing so shared standard-library graphs retain
        // their original behavior. Validate the final document used for generation.
        AttachLibrary(doc, m_stdlib);
        // Before the repairs rename the surfaces' categories.
        for (auto const& material : doc->getMaterialNodes())
            if (auto albedo = ClearBaseAlbedo(material)) m_baseAlbedos.emplace_back(material->getName(), *albedo);
        // These need the library (declared defaults, graph implementations).
        RunRepairs(RepairStage::Library, context);
        // Pruning (not a repair: its own setting), on the repaired document.
        // An older MDL library reflects at IOR 1 unless its repair zeroes
        // those lobes, so unit-ior then needs that repair to be exact.
        PruneRules prune = m_pruneRules;
        if (m_zeroUnitIorReflections && !m_enabledRepairs.enabled("old-mdl-unit-ior-reflections"))
            prune.unitIor = false;
        if (prune.any() && !PruneKeep::all()) PruneConstantBranches(doc, prune);
        // Repairs of the graphs pruning leaves.
        RunRepairs(RepairStage::Pruned, context);
        std::string validation_errors;
        if (!doc->validate(&validation_errors)) {
            std::cerr << "[WARN] Document validation issues: " << validation_errors << "\n";
        }
        m_repairs = tRepairs;
        if (m_repairs.connectionTypes || m_repairs.clamps) {
            std::string summary;
            if (m_repairs.connectionTypes)
                summary = std::to_string(m_repairs.connectionTypes) + " type repair" +
                    (m_repairs.connectionTypes == 1 ? "" : "s");
            if (m_repairs.clamps)
                summary += (summary.empty() ? "" : ", ") + std::to_string(m_repairs.clamps) + " clamp" +
                    (m_repairs.clamps == 1 ? "" : "s");
            std::cout << "[MaterialX] " << (m_label.empty() ? filepath : m_label) << ": " << summary
                      << (m_verbose ? "\n" : " (details: PRISM_MDL_VERBOSE=1)\n");
        }
        return doc;
    } catch (const std::exception& e) {
        std::cerr << "[ERROR] Failed to load '" << filepath << "': " << e.what() << "\n";
        return nullptr;
    }
}

std::optional<std::array<float, 3>> DocumentLoader::baseAlbedo(const std::string& material) const
{
    for (auto const& [name, albedo] : m_baseAlbedos)
        if (name == material) return albedo;
    return std::nullopt;
}

MaterialX::DocumentPtr DocumentLoader::create_empty()
{
    MaterialX::DocumentPtr doc = MaterialX::createDocument();
    AttachLibrary(doc, m_stdlib);
    return doc;
}
