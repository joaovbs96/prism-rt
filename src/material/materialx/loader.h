#pragma once

#include "core/internal_export.h"
#include "color/untagged_color.h"
#include "material/materialx/media_units.h"
#include "material/materialx/repairs/registry.h"
#include <MaterialXCore/Document.h>
#include <array>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

class PRISM_INTERNAL_API DocumentLoader
{
public:
    // On an image's default that the constant-address-defaults repair stored
    // in its file's colour space: that space (the default is not converted on
    // its own; the file's transform converts it).
    static constexpr const char* kFileSpaceDefaultAttribute = "prism_file_space_default";

    // The name the multi-output-node-names repair gives a node: `name` when it
    // is an MDL identifier. Underscores follow where another node has it.
    static std::string MultiOutputNodeName(const std::string& name);

    // Takes the stdlib from MDLGenerator so both share the same instance
    // clamp: limit standard_surface base_color / specular_color to [0, 0.9999]
    // (upstream MaterialX conductor-IOR bug). Other shading models and inputs
    // are left untouched, so HDR emission etc. is preserved.
    //
    // fallback_sss_to_diffuse replaces the SSS weight with zero before code
    // generation, restoring the shader's diffuse lobe instead of the random
    // walk through the MDL volume (shaders/integrator/path_tracer.h). Off by
    // default; the renderer's material settings (prism:materials:sssFallback,
    // PRISM_SSS_FALLBACK=1) turn it on. Independent of the color clamp.
    explicit DocumentLoader(MaterialX::DocumentPtr stdlib, bool clamp = false,
                            bool fallback_sss_to_diffuse = false);

    // Constant colours on uniform inputs (gltf_pbr's attenuation_color,
    // UsdUVTexture's scale and bias) in a colour space other than the working
    // space: the transform MaterialX generates for them is varying, which MDL
    // rejects for a uniform parameter (C219). load() converts such a value
    // with `convert` and tags it `target` (the working space's MaterialX name,
    // the generator's target), so no transform is generated. `convert` returns
    // false for a space it cannot convert; the value is then left as authored.
    // Without a conversion (the default) the values are left as authored.
    struct UniformColorConversion {
        std::string target;
        std::function<bool(const std::string& space, std::array<float, 3>& rgb)> convert;
    };
    void setUniformColorConversion(UniformColorConversion conversion) { m_uniformColors = std::move(conversion); }
    // Prints what load() repairs (the renderer's "mdl" debug output,
    // PRISM_MDL_VERBOSE). Off by default.
    void setVerbose(bool verbose) { m_verbose = verbose; }
    // Distribute the layers whose top is a mix of BSDFs in the graphs of the
    // library nodes the document uses (open_pbr_surface's dielectric), for
    // an MDL generator that drops the base of such a layer (MaterialX 1.39.3;
    // MDLGenerator::dropsLayerBaseUnderMix). Off by default.
    void setDistributeLibraryLayers(bool distribute) { m_distributeLibraryLayers = distribute; }
    // Give reflection-only dielectric_bsdf lobes weight 0 where their IOR is
    // 1, for a MaterialX MDL library whose mx_dielectric_bsdf still reflects
    // there at grazing angles (before 1.39.5; MDLGenerator::reflectsAtUnitIor).
    // Off by default.
    void setZeroUnitIorReflections(bool zero) { m_zeroUnitIorReflections = zero; }
    // Image nodes (any `filename` value) whose value is a key of `images` read
    // the mapped file name instead, as if authored with it, with no file
    // prefix; `colorSpace`, when set, tags the value unless it names one.
    // Matching is exact. Only the in-memory document changes.
    struct ImageSubstitution {
        std::string file, colorSpace;
    };
    void setImageSubstitutions(std::map<std::string, ImageSubstitution> images) { m_images = std::move(images); }
    // Textures (`filename` values) the material reads: `resolve` gives the
    // name that replaces one (empty: none, the node uses its default), or
    // nothing to leave it. It gets the name with the file prefixes applied,
    // the file that holds the element (an included one) and the document.
    // Substituted images are not resolved. Only the in-memory document changes.
    using TextureResolver = std::function<std::optional<std::string>(
        const std::string& name, const std::string& source, const std::string& document)>;
    void setTextureResolver(TextureResolver resolve) { m_resolveTexture = std::move(resolve); }
    // The material whose textures are resolved (default: the first).
    void setMaterial(std::string name) { m_material = std::move(name); }
    // The repairs load() applies (default: all of them; registry.h). With none,
    // the document is compiled as MaterialX's MDL generator alone would; the
    // clamp and the old-library repairs above still apply only where enabled
    // here and by their own switches. The SSS fallback is not a repair.
    void setRepairs(MaterialXRepairs repairs) { m_enabledRepairs = repairs; }
    MaterialXRepairs const& enabledRepairs() const { return m_enabledRepairs; }
    // Pruning of the closure branches a surface's constant inputs disable
    // (repairs/prune.cpp), after the repairs. Not a repair: the rendered
    // material is the same, its program smaller. The default (a
    // default-constructed PruneRules) is mix, sheen, unit-ior and multiply:
    // bit-identical for folded parameters (the MDL compiler removes the same
    // lobes), at the rounding level in a class-compiled program (the removed
    // lobe's arithmetic no longer runs with a runtime weight of 0). `layer`
    // changes the sampling (not the expectation) and is opt-in.
    // PRISM_MATERIALX_PRUNE: a comma list applied to the default in order:
    // 0, off or none (no rule), 1, on or default (the default rules), all
    // (also layer), a rule name or +name (enable), -name (disable); "log"
    // adds a line per pruned surface.
    struct PRISM_INTERNAL_API PruneRules {
        bool mix = true, sheen = true, layer = false, unitIor = true, multiply = true, log = false;
        bool any() const { return mix || sheen || layer || unitIor || multiply; }
        static PruneRules None();
        static PruneRules Parse(const std::string& spec);
        // PRISM_MATERIALX_PRUNE (unset or empty: the default), read once per
        // process.
        static PruneRules const& FromEnvironment();
    };
    // The node definition of a pruned copy of a library graph names the
    // library definition it was cloned from in this attribute.
    static constexpr const char* kPrunedFromAttribute = "prism_prunedfrom";
    // The rules load() prunes with (default: PruneRules::FromEnvironment()).
    void setPruneRules(PruneRules rules) { m_pruneRules = rules; }
    PruneRules const& pruneRules() const { return m_pruneRules; }
    // While one lives on a thread, load() on that thread treats the named
    // surface inputs as varying (they stay runtime arguments other materials
    // bind their own values to: a template's kept values), or prunes nothing
    // at all (`all`: every input is an argument, class compilation).
    class PRISM_INTERNAL_API PruneKeep
    {
    public:
        explicit PruneKeep(std::set<std::string> inputs, bool all = false);
        ~PruneKeep();
        PruneKeep(const PruneKeep&) = delete;
        PruneKeep& operator=(const PruneKeep&) = delete;
        // Whether pruning is off on this thread, and whether `input` (a
        // surface input name) is kept.
        static bool all();
        static bool kept(const std::string& input);

    private:
        const std::set<std::string>* m_previousInputs;
        bool m_previousAll;
        std::set<std::string> m_inputs;
    };
    // What load() tags untagged colours with (color/untagged_color.h;
    // default kDefaultUntaggedColorPolicy, linear Rec.709). Like the SSS
    // fallback it is not a repair: it applies with none of them.
    void setUntaggedColorPolicy(prism::color::UntaggedColorPolicy policy) { m_untaggedColors = policy; }
    prism::color::UntaggedColorPolicy untaggedColorPolicy() const { return m_untaggedColors; }
    // How media lengths are read (material/materialx/media_units.h; default scene). In
    // auto mode load() runs the openpbr-length-units repair (when enabled):
    // OpenPBR's lengths are tagged in centimetres, which MaterialX's unit
    // system (MDLGenerator::generate in auto mode) converts to metres.
    void setMediaUnits(prism::materials::MediaUnits units) { m_mediaUnits = units; }
    prism::materials::MediaUnits mediaUnits() const { return m_mediaUnits; }
    // Whether `doc` has an input of a node (not a definition) tagged with a
    // unit and a unit type the document defines: MaterialX's unit system
    // converts its value in auto mode.
    static bool HasUnitConversions(const MaterialX::DocumentPtr& doc);
    // The material name load()'s summary line shows (default: the file).
    void setLabel(std::string label) { m_label = std::move(label); }

    // The repairs load() counts. Without verbose output, it prints one line
    // with their counts instead of one per repair.
    struct RepairCounts {
        // convert/extract nodes inserted where an output feeds an input of
        // another type (old MaterialX and Houdini assets)
        int connectionTypes = 0;
        // standard_surface base_color / specular_color clamps (see clamp)
        int clamps = 0;
    };
    // The last load()'s repairs.
    RepairCounts const& repairs() const { return m_repairs; }

    // The MaterialX versions the repairs were written and tested against
    // (inclusive, major.minor.patch): the standalone loader tests and the
    // renderer's albedo tests pass on 1.39.3 to 1.39.6
    // (docs/deployment.md). Their graph patterns follow 1.39.5's library,
    // with the older graphs and MDL generator repaired to match; 1.39.6's
    // library fixes some of those graphs itself, which those repairs then
    // leave as they are. Other versions may not match, or may match wrongly.
    static constexpr int kTestedMaterialXMin[3] = {1, 39, 3};
    static constexpr int kTestedMaterialXMax[3] = {1, 39, 6};
    // Empty when the version is inside the tested range, else the warning text.
    static std::string materialXVersionWarning(int major, int minor, int patch);
    // Prints materialXVersionWarning for the linked MaterialX library, at most
    // once per process (load() calls it). Returns whether it printed.
    static bool warnOnceIfUntestedMaterialX();

    // Tags the untagged colour inputs of `doc` with the space the renderer
    // reads them in (color/untagged_color.h): `colorSpace` on unconnected
    // color3/color4 values, `imageSpace` on the filename values of
    // colour-typed nodes, wherever no colorspace applies yet (the input's,
    // its node's, its graph's or the document's). An empty space leaves those
    // inputs as they are, as does MaterialX: the generator converts nothing
    // without a source space, so they are working-space values. Returns the
    // inputs tagged. load() applies the spaces of its untaggedColorPolicy()
    // before the repairs, which then see the tags.
    static size_t TagUntaggedColors(const MaterialX::DocumentPtr& doc, const std::string& colorSpace,
                                    const std::string& imageSpace);

    MaterialX::DocumentPtr load(const std::string& filepath);
    // The diffuse albedo the last load()'s material `material` clearly has
    // (a constant base colour times its weight on an opaque dielectric
    // open_pbr_surface, standard_surface, gltf_pbr or UsdPreviewSurface, at
    // least 0.05), as authored; empty otherwise. The renderer checks the
    // compiled material against it (a lost diffuse lobe).
    std::optional<std::array<float, 3>> baseAlbedo(const std::string& material) const;
    MaterialX::DocumentPtr create_empty();
    MaterialX::DocumentPtr get_stdlib() const { return m_stdlib; }

private:
    MaterialX::DocumentPtr m_stdlib;
    bool m_clamp;
    bool m_fallback_sss_to_diffuse;
    bool m_verbose = false;
    bool m_distributeLibraryLayers = false;
    bool m_zeroUnitIorReflections = false;
    std::string m_label;
    MaterialXRepairs m_enabledRepairs;
    PruneRules m_pruneRules = PruneRules::FromEnvironment();
    prism::color::UntaggedColorPolicy m_untaggedColors = prism::color::kDefaultUntaggedColorPolicy;
    prism::materials::MediaUnits m_mediaUnits = prism::materials::kDefaultMediaUnits;
    RepairCounts m_repairs;
    std::vector<std::pair<std::string, std::array<float, 3>>> m_baseAlbedos;
    UniformColorConversion m_uniformColors;
    std::map<std::string, ImageSubstitution> m_images;
    TextureResolver m_resolveTexture;
    std::string m_material;
};
