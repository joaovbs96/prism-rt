#pragma once

// DocumentLoader's in-memory repairs (loader.h), by kind: values and types
// (value_types.cpp), private graph copies and the helpers they share
// (private_graphs.cpp), layers (layers.cpp), dielectrics (dielectric.cpp),
// gltf_pbr's extensions (gltf_pbr.cpp), energy (energy.cpp), dispersion
// (dispersion.cpp), the library's departures from the specification
// (library_semantics.cpp), rough dielectric reflection (rough_reflection.cpp)
// and coat layering and darkening (coat_layering.cpp); the registry
// that names them and runs them in order (registry.h, registry.cpp). No
// renderer or MDL includes: tests compile them directly.
#include "material/materialx/loader.h"
#include "material/materialx/repairs/registry.h"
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

namespace materialx_repairs {

// The load running on this thread (loader.cpp).
bool VerboseMdl();
extern thread_local DocumentLoader::RepairCounts tRepairs;
extern thread_local std::string tMaterialLabel;

// Constants, graph queries and private graph copies (private_graphs.cpp).
bool IsTrueConstant(const MaterialX::InputPtr& input);
bool IsBound(const MaterialX::InputPtr& input);
std::string ConstantOrDefault(const MaterialX::NodePtr& node, const std::string& name);
bool IsZero(const std::string& value);
std::string ResolvedConstant(const MaterialX::InputPtr& input, const MaterialX::NodePtr& instance);
// ResolvedConstant, empty for an interface input a template keeps as a
// runtime argument (DocumentLoader::PruneKeep): a rewrite that depends on the
// value must not be decided from one material's document.
std::string FoldedConstant(const MaterialX::InputPtr& input, const MaterialX::NodePtr& instance);
bool IsWhite(const std::string& value);
bool IsOne(const std::string& value);
bool IsPositive(const std::string& value);
bool IsBlack(const std::string& value);

// Repairs rewrite a private copy of a node's genmdl graph implementation
// instead of flattening the graph into the material. MaterialX's MDL
// generator emits a graph implementation as an MDL function whose internal
// constants are literals, but publishes every unconnected input of the
// material's own nodes as a material parameter: a flattened open_pbr_surface
// turned its ~100 internal constants into class-compilation arguments, the
// uniform scatter modes among them, so every dielectric_bsdf kept all three of
// its lobe variants (mx_dielectric_bsdf selects R, T or RT by scatter_mode)
// and the GPU programs of repaired glass grew. The copy has a nodedef
// and category of its own, named by its content once rewritten, so materials
// with the same repair share one MDL function (and class program) and keep
// the surface's inputs as their parameters.
struct PrivateGraph {
    MaterialX::NodeGraphPtr graph;
    MaterialX::NodeDefPtr nodedef;
    std::string category, nodedefString; // the node's, before
    std::string source;                  // the library nodedef
    explicit operator bool() const { return bool(graph); }
};

PrivateGraph ClonePrivateGraph(const MaterialX::NodePtr& node);
void DiscardPrivateGraph(const MaterialX::NodePtr& node, PrivateGraph& clone);
std::string LibraryCategory(const std::string& category);
void PublishPrivateGraph(const MaterialX::NodePtr& node, PrivateGraph& clone);
void FinishPrivateGraph(const MaterialX::NodePtr& node, PrivateGraph& clone, bool repaired);
void PruneExpansion(const MaterialX::GraphElementPtr& graph, const std::set<std::string>& before);
std::vector<MaterialX::PortElementPtr> OutputPorts(const MaterialX::NodeGraphPtr& graph);
std::vector<MaterialX::NodePtr> ExpandedSurfaces(const MaterialX::GraphElementPtr& graph,
                                                 const std::vector<MaterialX::PortElementPtr>& downstream);

// The helper BSDFs (EnsureHelperBsdf) and the graph edits the repairs share.
extern const std::string kFresnelLayer;
extern const std::string kDielectricSplit;
extern const std::string kOrenNayarCompensated;
void EnsureHelperBsdf(const MaterialX::DocumentPtr& doc, const std::string& category);
void CopyInput(const MaterialX::NodePtr& to, const MaterialX::NodePtr& from, const std::string& name,
               const std::string& as = std::string());
MaterialX::NodePtr BareReflection(const MaterialX::GraphElementPtr& graph, const MaterialX::NodePtr& lobe,
                                  const std::string& name);
MaterialX::NodePtr Producer(const MaterialX::NodePtr& node, const char* input);
void RedirectConsumers(const std::vector<MaterialX::PortElementPtr>& consumers, const MaterialX::NodePtr& node);
std::pair<MaterialX::NodePtr, std::string> SoleConsumer(const MaterialX::NodePtr& node);

// What the coupling of reflection and transmission (dielectric.cpp) does with
// a surface node's dielectric: couple its reflection and transmission lobes
// (they share IOR and roughness), through prism_dielectric_split when their
// tints differ; replace a smooth coat over smooth glass; and the layers it
// leaves lossy (`partial`, logged once per material). Inputs that are bound
// count as non-zero (and non-white).
struct DielectricPlan {
    bool transmissive = false, couple = false, split = false, coat = false;
    // OpenPBR's smooth coat over glass of its IOR (and no thin film): the
    // glass under it reflects nothing (RepairExpandedDielectric).
    bool matchedCoat = false;
    std::vector<std::string> partial;
};
// `thinWalled`: plan the node's thin-walled graph (ExpandThinWalledOpenPbr,
// gltf_pbr's thin wall) rather than skipping a thin-walled node.
DielectricPlan PlanDielectric(const MaterialX::NodePtr& node, bool thinWalled = false);
void ReportPartialRepair(const std::string& name, const DielectricPlan& plan);
void FactorSharedLayerBases(const MaterialX::GraphElementPtr& graph);
// Couple (and replace the smooth coat of) a surface's private graph by its
// plan; false when the graph didn't have the expected shape. `instance` is
// the surface node (the values of the graph's interface inputs).
bool RepairExpandedDielectric(const MaterialX::GraphElementPtr& graph, const MaterialX::NodePtr& transmission,
                              const std::vector<MaterialX::NodePtr>& surfaces, const MaterialX::NodePtr& instance,
                              DielectricPlan& plan);

// What a registered repair (registry.h) works on: the document being loaded
// and the loader's settings.
struct RepairContext {
    MaterialX::DocumentPtr doc;
    MaterialX::DocumentPtr library;  // the standard library
    MaterialXRepairs const& repairs; // the enabled repairs
    bool clamp = false;              // DocumentLoader's clamp
    bool distributeLibraryLayers = false, zeroUnitIorReflections = false;
    DocumentLoader::UniformColorConversion const* uniformColors = nullptr;
    // Media lengths are read in their specifications' units
    // (DocumentLoader::setMediaUnits, auto mode).
    bool specMediaUnits = false;
};
// Runs the enabled repairs of `stage`, in registry order.
void RunRepairs(RepairStage stage, RepairContext& context);

// The repairs DocumentLoader::load runs, in the files above.
void NormalizeColorSpaces(const MaterialX::DocumentPtr& doc, const MaterialX::DocumentPtr& library = nullptr);
void MakeGraphNodeNamesUnique(const MaterialX::DocumentPtr& doc);
void RenameMultiOutputNodes(const MaterialX::DocumentPtr& doc);
void KeepOneOutputColorTransform(const MaterialX::DocumentPtr& doc);
void SkipEmptyImageColorTransform(const MaterialX::DocumentPtr& doc);
void ConvertConstantAddressDefaults(const MaterialX::DocumentPtr& doc, const MaterialX::DocumentPtr& library,
                                    const DocumentLoader::UniformColorConversion& conversion);
void ReplaceMatrixPrimvarReaders(const MaterialX::DocumentPtr& doc, const MaterialX::DocumentPtr& library);
void FixDeclaredInputTypes(const MaterialX::DocumentPtr& doc, const MaterialX::DocumentPtr& library);
void FixConnectionTypes(const MaterialX::DocumentPtr& doc);
void ClampStandardSurfaceConductor(const MaterialX::DocumentPtr& doc);
size_t TagOpenPbrLengthUnits(const MaterialX::DocumentPtr& doc, const MaterialX::DocumentPtr& library);
void ConvertUniformColors(const MaterialX::DocumentPtr& doc,
                          const DocumentLoader::UniformColorConversion& conversion);
void DistributeLayersOverMixes(const MaterialX::ElementPtr& root);
void RepairForOldMdlLibrary(const MaterialX::DocumentPtr& doc, bool distribute, bool unitIor);
// `couple`: the transmission-fresnel repair is enabled (the thin-walled graph
// is coupled as it is made).
void ExpandThinWalledOpenPbr(const MaterialX::DocumentPtr& doc, bool couple);
// The thin-walled edits ExpandThinWalledOpenPbr and gltf_pbr's thin wall
// share: every surface constructor of a node's private graph gets a constant
// true thin_walled (returns their number), and the materials whose front
// surface is `node` (its graph published) get it as their back surface too.
size_t MakeSurfacesThinWalled(const MaterialX::NodeGraphPtr& graph);
void ShareBackSurface(const MaterialX::NodePtr& node);
// gltf_pbr of a constant IOR of at most 1 without a specular input gets
// specular 0 (gltf_pbr.cpp).
void ZeroUnitIorSpecular(const MaterialX::DocumentPtr& doc);
// The gltf_pbr extension table's edits that `repairs` enables (gltf_pbr.cpp);
// `couple` also couples the edited nodes' reflection and transmission (the
// transmission-fresnel repair).
void RepairGltfPbrExtensions(const MaterialX::DocumentPtr& doc, bool couple, const MaterialXRepairs& repairs);
void CoupleSurfaceTransmissionFresnel(const MaterialX::DocumentPtr& doc);
void CoupleUsdPreviewTransmission(const MaterialX::DocumentPtr& doc);
void CoupleLamaDielectric(const MaterialX::DocumentPtr& doc);
void RepairLamaGeneralizedSchlick(const MaterialX::DocumentPtr& doc);
void DropBlackBases(const MaterialX::DocumentPtr& doc);
void CompensateOrenNayarEnergy(const MaterialX::DocumentPtr& doc);
std::optional<std::array<float, 3>> ClearBaseAlbedo(const MaterialX::NodePtr& material);
void DisperseIor(const MaterialX::DocumentPtr& doc);
// Where MaterialX's MDL generator or library departs from the specification
// (library_semantics.cpp).
void ConnectGeomPropValues(const MaterialX::DocumentPtr& doc);
void RemapColor4InVector4(const MaterialX::DocumentPtr& doc);
void ThinWalledSubsurfaceColorOnce(const MaterialX::DocumentPtr& doc);
void SampleHeightGradients(const MaterialX::DocumentPtr& doc);
void SplitTopBottomOnV(const MaterialX::DocumentPtr& doc);
void KeepHairSlot(const MaterialX::DocumentPtr& doc);
void RemapHairCuticleAngle(const MaterialX::DocumentPtr& doc);
void KeepVolumeShader(const MaterialX::DocumentPtr& doc);
void ScaleVolumeAbsorption(const MaterialX::DocumentPtr& doc);
void SplitCurveLayers(const MaterialX::DocumentPtr& doc);
void CorrectRoughDielectricReflection(const MaterialX::DocumentPtr& doc);
void LayerCoatsBySpecification(const MaterialX::DocumentPtr& doc);
void DarkenCoatsBySpecification(const MaterialX::DocumentPtr& doc);
void LayerSpecularBySpecification(const MaterialX::DocumentPtr& doc);
// The pruning load() runs after the repairs (prune.cpp; not a repair).
void PruneConstantBranches(const MaterialX::DocumentPtr& doc, const DocumentLoader::PruneRules& rules);

} // namespace materialx_repairs
