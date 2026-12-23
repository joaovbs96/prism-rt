// The repair registry (registry.h): DocumentLoader's repairs by name, in the
// order load() runs them, and the enabled set's syntax.
#include "repairs.h"

namespace materialx_repairs {

namespace {

constexpr std::string_view kTransmissionFresnel = "transmission-fresnel";
constexpr std::string_view kOldMdlLayers = "old-mdl-layers-over-mixes";
constexpr std::string_view kOldMdlUnitIor = "old-mdl-unit-ior-reflections";

// Passes several repairs share (each runs once; see Repair::run).
void GltfPbrPass(RepairContext& c)
{
    RepairGltfPbrExtensions(c.doc, c.repairs.enabled(kTransmissionFresnel), c.repairs);
}

// Both apply only where the linked MaterialX needs them (DocumentLoader's
// setDistributeLibraryLayers and setZeroUnitIorReflections).
void OldMdlLibraryPass(RepairContext& c)
{
    RepairForOldMdlLibrary(c.doc, c.distributeLibraryLayers && c.repairs.enabled(kOldMdlLayers),
                           c.zeroUnitIorReflections && c.repairs.enabled(kOldMdlUnitIor));
}

// Names are stable: settings, tests and documentation refer to them.
constexpr Repair kRegistry[] = {
    {"color-space-names", "colour-space aliases of OCIO configs (srgb_tx, ACEScg, Raw, ...) take MaterialX's names",
     RepairStage::Authored, false, [](RepairContext& c) { NormalizeColorSpaces(c.doc, c.library); }},
    {"unique-graph-node-names",
     "nodes of one name in several node graphs are renamed apart (the MDL generator crashes on the repeat)",
     RepairStage::Authored, true, [](RepairContext& c) { MakeGraphNodeNamesUnique(c.doc); }},
    {"multi-output-node-names",
     "nodes with several outputs whose names are no MDL identifiers (_MainTex) are renamed (the MDL generator uses "
     "those names as they are)",
     RepairStage::Authored, true, [](RepairContext& c) { RenameMultiOutputNodes(c.doc); }},
    {"one-output-color-transform",
     "a node with several colour-tagged filename inputs keeps one output colour transform (the generator crashes "
     "on several)",
     RepairStage::Authored, true, [](RepairContext& c) { KeepOneOutputColorTransform(c.doc); }},
    {"empty-image-color-space",
     "an image node with an empty file converts its default from the default's colour space only, not the "
     "file's as well",
     RepairStage::Authored, false, [](RepairContext& c) { SkipEmptyImageColorTransform(c.doc); }},
    {"matrix-primvar-readers", "UsdPrimvarReader_matrix (no MaterialX definition) becomes a constant of its fallback",
     RepairStage::Authored, true, [](RepairContext& c) { ReplaceMatrixPrimvarReaders(c.doc, c.library); }},
    {"declared-input-types",
     "inputs typed, named or valued unlike their node definition are retyped, renamed or dropped; nodes naming no "
     "definition get the one MaterialX picks",
     RepairStage::Authored, true, [](RepairContext& c) { FixDeclaredInputTypes(c.doc, c.library); }},
    {"connection-types", "convert/extract nodes where an output feeds an input of another type",
     RepairStage::Authored, true, [](RepairContext& c) { FixConnectionTypes(c.doc); }},
    {"layers-over-mixes", "layers whose top is a mix of BSDFs are distributed over the mix (the MDL generator drops "
                          "their base)",
     RepairStage::Authored, false, [](RepairContext& c) { DistributeLayersOverMixes(c.doc); }},
    {"openpbr-length-units",
     "in auto media units, open_pbr_surface subsurface_radius and transmission_depth without a unit are tagged "
     "centimetres (OpenPBR's default unit), so MaterialX's unit system converts them to metres; a connected input "
     "is multiplied by a tagged 1",
     RepairStage::Authored, false,
     [](RepairContext& c) {
         if (c.specMediaUnits) TagOpenPbrLengthUnits(c.doc, c.library);
     }},
    {"standard-surface-conductor-clamp",
     "standard_surface base_color and specular_color limited to [0, 0.9999] (a negative conductor IOR above one)",
     RepairStage::Authored, false,
     [](RepairContext& c) {
         if (c.clamp) ClampStandardSurfaceConductor(c.doc);
     }},

    {"geomprop-values",
     "an unconnected input with an authored value reads the value where its definition has a default geometric "
     "property (MaterialX's MDL generator reads the property)",
     RepairStage::Library, false, [](RepairContext& c) { ConnectGeomPropValues(c.doc); }},
    {"remap-color4",
     "remap and range of colour4 compute in vector4 (MaterialX's MDL library adds outlow before it scales)",
     RepairStage::Library, false, [](RepairContext& c) { RemapColor4InVector4(c.doc); }},
    {"height-gradients",
     "bump and heighttonormal over a height other than a texture node sample copies of it at offset texture "
     "coordinates (MaterialX's MDL generator samples only a texture node feeding heighttonormal directly)",
     RepairStage::Library, false, [](RepairContext& c) { SampleHeightGradients(c.doc); }},
    {"splittb-axis",
     "splittb splits on v, as the specification and MaterialX's GLSL do (MaterialX's MDL library splits on u)",
     RepairStage::Library, false, [](RepairContext& c) { SplitTopBottomOnV(c.doc); }},
    {"hair-slot",
     "surfaces over chiang_hair_bsdf keep the BSDF's hair slot (MaterialX's MDL library drops it from the surface "
     "material for MDL 1.9 and later)",
     RepairStage::Library, false, [](RepairContext& c) { KeepHairSlot(c.doc); }},
    {"hair-cuticle-angle",
     "chiang_hair_bsdf reads its cuticle_angle in [0, 1] (0.5 for no tilt), remapped to radians, as the specification "
     "and MaterialX's GLSL do (MaterialX's MDL library passes it to MDL as radians)",
     RepairStage::Library, false, [](RepairContext& c) { RemapHairCuticleAngle(c.doc); }},
    {"volume-vdf-multiply",
     "a VDF multiplied by a weight under a volume shader scales its absorption by the weight (MaterialX's MDL library "
     "computes 1 - w (1 - a))",
     RepairStage::Library, false, [](RepairContext& c) { ScaleVolumeAbsorption(c.doc); }},
    {"volume-shader",
     "volume shaders keep their VDF's phase function and emit their EDF's radiance per distance, and volumematerial "
     "generates MDL (MaterialX's MDL library drops the phase function, emits pi times more and has no volumematerial)",
     RepairStage::Library, false, [](RepairContext& c) { KeepVolumeShader(c.doc); }},
    {"uniform-colors",
     "colour-tagged constants on uniform inputs converted into the working space (MDL rejects their varying "
     "transform)",
     RepairStage::Library, true,
     [](RepairContext& c) {
         static const DocumentLoader::UniformColorConversion none;
         ConvertUniformColors(c.doc, c.uniformColors ? *c.uniformColors : none);
     }},
    {"constant-address-defaults",
     "the default of an image with a constant address mode is stored in its file's colour space, so outside [0, 1] "
     "it converts once, from its own colour space",
     RepairStage::Library, false,
     [](RepairContext& c) {
         if (c.uniformColors) ConvertConstantAddressDefaults(c.doc, c.library, *c.uniformColors);
     }},
    {"thin-walled", "thin-walled open_pbr_surface and standard_surface become thin-walled MDL materials with a "
                    "backface (and no transmission depth)",
     RepairStage::Library, false,
     [](RepairContext& c) { ExpandThinWalledOpenPbr(c.doc, c.repairs.enabled(kTransmissionFresnel)); }},
    // Before the extension table: its unit-IOR edit and the coupling read
    // the specular weight.
    {"gltf-pbr-unit-ior-specular",
     "gltf_pbr with a constant IOR of at most 1 and no specular input gets specular 0 (the graph keeps the "
     "Schlick reflectance at specular whatever the IOR, which darkens the base)",
     RepairStage::Library, false, [](RepairContext& c) { ZeroUnitIorSpecular(c.doc); }},
    // gltf_pbr's extension table (gltf_pbr.cpp): one entry per extension.
    {"gltf-pbr-volume",
     "gltf_pbr's transmission layered over its KHR_materials_volume attenuation medium (the graph leaves it "
     "unconnected)",
     RepairStage::Library, false, GltfPbrPass},
    {"gltf-pbr-thin-walled",
     "transmissive gltf_pbr with a constant zero thickness (glTF transmission without KHR_materials_volume) becomes "
     "a thin-walled MDL material with a backface (the graph ignores thickness)",
     RepairStage::Library, false, GltfPbrPass},
    {"gltf-pbr-unit-ior",
     "solid transmissive gltf_pbr of IOR 1 keeps that IOR: its reflection lobes over the transmission get weight 0 "
     "(the MDL library otherwise takes the IOR of their F0, at least 1.22)",
     RepairStage::Library, false, GltfPbrPass},
    {kTransmissionFresnel,
     "layered dielectrics (open_pbr_surface, standard_surface, gltf_pbr) reflect and transmit through one Fresnel "
     "dielectric (no energy loss leaving glass)",
     RepairStage::Library, false, [](RepairContext& c) { CoupleSurfaceTransmissionFresnel(c.doc); }},
    {"usd-preview-transmission", "transparent smooth UsdPreviewSurface reflects and transmits through one Fresnel "
                                 "dielectric",
     RepairStage::Library, false, [](RepairContext& c) { CoupleUsdPreviewTransmission(c.doc); }},
    {"lama-dielectric", "LamaDielectric's reflection and transmission of equal tints become one Fresnel dielectric",
     RepairStage::Library, false, [](RepairContext& c) { CoupleLamaDielectric(c.doc); }},
    {"lama-generalized-schlick", "LamaGeneralizedSchlick's layered reflection and transmission become one Fresnel "
                                 "dielectric",
     RepairStage::Library, false, [](RepairContext& c) { RepairLamaGeneralizedSchlick(c.doc); }},
    {"black-bases", "a dielectric layered over a black base becomes its reflection lobe alone",
     RepairStage::Library, false, [](RepairContext& c) { DropBlackBases(c.doc); }},
    {"oren-nayar-energy", "EON energy compensation tinted by the albedo (MaterialX's MDL library leaves it white)",
     RepairStage::Library, false, [](RepairContext& c) { CompensateOrenNayarEnergy(c.doc); }},
    {"dispersion",
     "transmissive gltf_pbr (KHR_materials_dispersion) and open_pbr_surface with a transmission dispersion "
     "refract with the IOR of the path's wavelength (Cauchy fit through their Abbe number; the graphs ignore it)",
     RepairStage::Library, false, [](RepairContext& c) { DisperseIor(c.doc); }},
    {"thin-walled-subsurface-color",
     "thin-walled open_pbr_surface scatters subsurface_color, not its square, through its subsurface sheet (the "
     "graph applies the colour twice)",
     RepairStage::Library, false, [](RepairContext& c) { ThinWalledSubsurfaceColorOnce(c.doc); }},
    {kOldMdlLayers,
     "with an MDL generator that drops a layer's base under a mix (MaterialX 1.39.3), those layers of library "
     "graphs are distributed",
     RepairStage::Library, false, OldMdlLibraryPass},
    {kOldMdlUnitIor,
     "with an MDL library whose reflection reflects at IOR 1 (before MaterialX 1.39.5), such lobes get weight 0",
     RepairStage::Library, false, OldMdlLibraryPass},
    {"layer-split",
     "dielectric and generalized Schlick layers over a base are split into their layer and base parts in an "
     "unbounded mix sampled by the parts' albedos at the outgoing direction (same BSDF, other densities)",
     RepairStage::Pruned, false, [](RepairContext& c) { SplitCurveLayers(c.doc); }},
    {"rough-dielectric-reflection",
     "reflection-only dielectric_bsdf without a thin film reflects as a rough dielectric: its curve's normal "
     "reflectivity falls with the roughness, its grazing reflectivity is 1 and its exponent 5 - alpha (MaterialX's "
     "MDL library keeps the smooth F0 head-on and 1 - roughness at grazing)",
     RepairStage::Pruned, false, [](RepairContext& c) { CorrectRoughDielectricReflection(c.doc); }},
    {"coat-layering",
     "the coats of open_pbr_surface and standard_surface attenuate their base by the coat's curve at the outgoing "
     "direction only, as OpenPBR layers a coat, with an exponent fitted to the coat IOR's Fresnel albedo "
     "(MaterialX's MDL library attenuates by the curve in and out, counting the entry loss twice)",
     RepairStage::Pruned, false, [](RepairContext& c) { LayerCoatsBySpecification(c.doc); }},
    {"coat-darkening",
     "open_pbr_surface's coat darkening takes the internal reflection coefficient K = lerp(K_s, K_r, r_b) of the "
     "OpenPBR specification: the coat's albedo at the outgoing direction for a smooth base, blended toward the "
     "rough-base K_r by the base roughness estimate r_b (MaterialX's graph always uses K_r)",
     RepairStage::Pruned, false, [](RepairContext& c) { DarkenCoatsBySpecification(c.doc); }},
    {"specular-layering",
     "the specular layers of open_pbr_surface and standard_surface attenuate their diffuse base by the specular "
     "lobe's albedo at the outgoing direction only, as OpenPBR layers it (MaterialX's MDL library attenuates by "
     "the curve in and out, counting the entry loss twice); transmission and subsurface keep the library's layering",
     RepairStage::Pruned, false, [](RepairContext& c) { LayerSpecularBySpecification(c.doc); }},
};

constexpr size_t kRepairCount = sizeof(kRegistry) / sizeof(kRegistry[0]);
static_assert(kRepairCount <= MaterialXRepairs::kMaxRepairs);

size_t IndexOf(std::string_view name)
{
    for (size_t i = 0; i < kRepairCount; ++i)
        if (kRegistry[i].name == name) return i;
    return kRepairCount;
}

std::string_view Trimmed(std::string_view text)
{
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return text;
}

} // namespace

std::span<const Repair> Registry() { return kRegistry; }

Repair const* FindRepair(std::string_view name)
{
    const size_t index = IndexOf(name);
    return index < kRepairCount ? &kRegistry[index] : nullptr;
}

void RunRepairs(RepairStage stage, RepairContext& context)
{
    std::vector<void (*)(RepairContext&)> ran;
    for (auto const& repair : kRegistry) {
        if (repair.stage != stage || !context.repairs.enabled(repair.name)) continue;
        if (std::find(ran.begin(), ran.end(), repair.run) != ran.end()) continue;
        ran.push_back(repair.run);
        repair.run(context);
    }
}

} // namespace materialx_repairs

using namespace materialx_repairs;

MaterialXRepairs::MaterialXRepairs()
{
    for (size_t i = 0; i < kRepairCount; ++i) m_enabled.set(i, !kRegistry[i].optIn);
}

MaterialXRepairs MaterialXRepairs::All() { return {}; }

MaterialXRepairs MaterialXRepairs::None()
{
    MaterialXRepairs result;
    result.m_enabled.reset();
    return result;
}

MaterialXRepairs MaterialXRepairs::Parse(std::string_view spec, std::vector<std::string>* warnings)
{
    MaterialXRepairs result;
    while (!spec.empty()) {
        const size_t comma = spec.find(',');
        std::string_view item = Trimmed(spec.substr(0, comma));
        spec = comma == std::string_view::npos ? std::string_view() : spec.substr(comma + 1);
        if (item.empty()) continue;
        if (item == "all") {
            result = All();
            continue;
        }
        if (item == "none") {
            result = None();
            continue;
        }
        bool enable = true;
        if (item.front() == '+' || item.front() == '-') {
            enable = item.front() == '+';
            item = Trimmed(item.substr(1));
        }
        const size_t index = IndexOf(item);
        if (index == kRepairCount) {
            if (warnings)
                warnings->push_back("unknown MaterialX repair '" + std::string(item) +
                                    "' ignored (the names are in docs/materialx_compatibility.md)");
            continue;
        }
        result.m_enabled.set(index, enable);
    }
    return result;
}

bool MaterialXRepairs::enabled(std::string_view name) const
{
    const size_t index = IndexOf(name);
    return index < kRepairCount && m_enabled.test(index);
}

void MaterialXRepairs::set(std::string_view name, bool enabled)
{
    const size_t index = IndexOf(name);
    if (index < kRepairCount) m_enabled.set(index, enabled);
}

bool MaterialXRepairs::all() const { return m_enabled == MaterialXRepairs().m_enabled; }

bool MaterialXRepairs::none() const { return m_enabled.none(); }

std::string MaterialXRepairs::spec() const
{
    if (all()) return "all";
    if (none()) return "none";
    std::string changed, enabled = "none";
    for (size_t i = 0; i < kRepairCount; ++i) {
        const std::string name(kRegistry[i].name);
        if (m_enabled.test(i)) enabled += ",+" + name;
        if (m_enabled.test(i) != !kRegistry[i].optIn)
            changed += (changed.empty() ? "" : ",") + std::string(m_enabled.test(i) ? "+" : "-") + name;
    }
    return changed.size() <= enabled.size() ? changed : enabled;
}
