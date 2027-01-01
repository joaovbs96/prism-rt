#pragma once

#include <atomic>
#include "material/builtin_materials.h"
#include "scene/geometry.h"
#include "material/program/texcoord_sets.h"
#include "material/mdl/context.h"
#include "material/mdl/material_compiler.h"
#include "material/mdl/backend_compiler.h"
#include "material/mdl/texture_runtime.h"
#include "color/color_management.h"
#include "renderer/material_settings.h"
#include "material/materialx/loader.h"
#include "material/materialx/tangent_rules.h"
#include "material/materialx/mdl_generator.h"
#include "material/materialx/material_outputs.h"
#include "material/material_output_values.h"
#include "core/internal_export.h"
#include "core/resource_limits.h"
#include "scene/varying_emitter_signal.h"
#include "core/load_profile.h"
#include "renderer/logger.h"

#include <mi/mdl_sdk.h>
#include <MaterialXCore/Util.h>
#include <array>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <type_traits>

// Element types of the MDL state's matrix and texture-result pointers. MDL SDK
// 2026 uses the aligned tct_float4_a16 here, earlier releases tct_float4.
using MdlStateFloat4 = std::remove_const_t<std::remove_pointer_t<
    decltype(mi::neuraylib::Shading_state_material_with_derivs::text_results)>>;
using MdlStateMatrixRow = std::remove_const_t<std::remove_pointer_t<
    decltype(mi::neuraylib::Shading_state_material_with_derivs::world_to_object)>>;
#include <iostream>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <string_view>
#include <new>

// The calling thread's logger shows "mdl" debug output (PRISM_MDL_VERBOSE).
inline bool PrismMdlVerbose()
{
    return prism::logging::Debug("mdl");
}

// The transforms of a hit's object space; false: world space (identity).
PRISM_INTERNAL_API bool ResolveObjectSpace(prism::ObjectSpace const& space, prism::ObjectTransform* out);

// Self-contained MDL material that takes a .mtlx file path, compiles
// it through the full MaterialX -> MDL -> native CPU pipeline, and
// provides PrismRT's Material interface for path tracing.
class PRISM_INTERNAL_CLASS MDLMaterial : public Material {
    struct ShadingStateData;
public:
    struct CompilationTimings {
        double generationSeconds = 0.0;
        // Part of generationSeconds: loading and preprocessing the document.
        double loadSeconds = 0.0;
        double classCompilationSeconds = 0.0;
        double nativeJitSeconds = 0.0;
        bool persistentGenerationCacheHit = false;
        uint64_t generationCalls = 0;
        bool templateCacheHit = false;
        bool foldedParameters = false;
    };
    // Chooses the compile specification once generation has published the
    // material's uniforms. Empty: every class parameter but strings is a runtime argument.
    using CompileSelector =
        std::function<mdl::CompileSpecification(const GeneratedMDL&)>;
    // Construct a material from an already validated immutable native program
    // and a freshly bound argument/resource block. The binding retains its
    // program and runtime, so no generator or SDK transaction is needed here.
    // `varyingEmitters`: the renderer's note of varying emission (null: none).
    PRISM_INTERNAL_API explicit MDLMaterial(mdl::TargetCode boundTarget,
                                            prism::VaryingEmitterSignal* varyingEmitters = nullptr);
    // Compiles a .mtlx file into a callable MDL material.
    //   mtlx_path:         path to the .mtlx file
    //   mdl_context:       initialized MDL SDK context (from main)
    //   mx_libraries_path: path to MaterialX install libraries/
    //   mx_mdl_path:       path to MaterialX install libraries/mdl/
    //   settings:          the renderer's colour management (the working
    //                      space colours convert into) and SSS fallback
    //   material_name:     name of the material node (empty = use first material found)
    //   select:            which class parameters to fold (empty = none)
    //   log_label:         the material's name in the log (empty = mtlx_path)
    //   outputs:           declared material outputs (material AOVs), compiled
    //                      after the render program into programs of their own
    //   scene_outputs:     outputs declared for every material of the scene
    //                      (SceneOptions::materialOutputs): those whose source
    //                      the document has and whose name `outputs` lacks
    PRISM_INTERNAL_API
    MDLMaterial(const std::string& mtlx_path,
                mdl::Context& mdl_context,
                const std::string& mx_libraries_path,
                const std::string& mx_mdl_path,
                const prism::MaterialSettings& settings,
                const std::string& material_name = "",
                CompilationTimings* timings = nullptr,
                const CompileSelector& select = {},
                const std::string& log_label = "",
                const std::vector<prism::MaterialOutputDesc>& outputs = {},
                const std::vector<prism::MaterialOutputDesc>& scene_outputs = {});

    PRISM_INTERNAL_API ~MDLMaterial();

    // The outputs a material compiles: its own (`declared`, each one, failing
    // when its source does not resolve), then the scene's (`sceneLevel`,
    // SceneOptions::materialOutputs) whose name it does not declare and whose
    // source its document has (the others do not apply to it).
    static PRISM_INTERNAL_API std::vector<prism::MaterialOutputDesc> DeclaredOutputs(
        const std::vector<prism::MaterialOutputDesc>& declared,
        const std::vector<prism::MaterialOutputDesc>& sceneLevel, const MaterialX::DocumentPtr& doc,
        const std::string& materialName);

    // The scene-level outputs (SceneOptions::materialOutputs) of a material
    // compiled elsewhere (MaterialService: a template binding, a shared
    // program, a cached material), from its document: loaded and repaired as
    // the constructor loads it, then compiled into output programs only. No
    // render program is built or touched. Null when no output applies or the
    // document does not load.
    static PRISM_INTERNAL_API std::shared_ptr<prism::MaterialOutputs> CompileOutputs(
        const std::string& mtlx_path, mdl::Context& mdl_context, const std::string& mx_libraries_path,
        const std::string& mx_mdl_path, const prism::MaterialSettings& settings, const std::string& material_name,
        const std::vector<prism::MaterialOutputDesc>& scene_outputs, const std::string& log_label);

    // A material's class as it compiles with no parameter folded and nothing
    // pruned (SharedClasses): the program key, and the class parameters in
    // order with the values of this material.
    struct ClassProbe {
        struct Parameter {
            std::string name, path; // of its generated uniform (path empty: none)
            std::string value;
            bool resource = false;  // always an argument
        };
        std::string key;
        std::vector<Parameter> parameters;
        std::vector<GeneratedUniform> uniforms;
    };
    // Null when the material does not compile as a class; no native code is
    // generated.
    static PRISM_INTERNAL_API std::unique_ptr<ClassProbe> ProbeClass(
        const std::string& mtlx_path, mdl::Context& mdl_context, const std::string& mx_libraries_path,
        const std::string& mx_mdl_path, const prism::MaterialSettings& settings, const std::string& material_name,
        const std::string& log_label);

    bool is_valid() const { return m_valid; }
    bool transmissive() const override { return m_transmissive; }
    // The material may bound an interior a path enters (nested dielectrics,
    // PRISM_NESTED_DIELECTRICS): it transmits and is not always thin-walled.
    bool mayEnterInterior() const { return m_transmissive && !(m_uniformThinWalled && *m_uniformThinWalled); }
    bool hasMedium() const override { return m_hasMedium; }
    bool scatteringMedium() const override { return m_scatteringMedium; }
    bool mayMatchIndex() const override { return m_mayMatchIndex; }
    // What the random walk cannot follow in this material's volume, one line
    // each (reported once per material at load, reportVolumeNotes): the
    // program's (mdl::VolumePhaseWarnings) and coefficients that change with
    // the position, which the walk freezes at the point where the path enters.
    PRISM_INTERNAL_API std::vector<std::string> volumeNotes() const;

    // Accessor for the target code (needed by MaterialXTest scene)
    const mdl::TargetCode& get_target_code() const { return m_target; }
    bool hasClassParameters() const
    {
        return m_target.program && !m_target.program->parameters.empty();
    }
    const std::vector<GeneratedUniform>& get_generated_uniforms() const {
        return m_generated_uniforms;
    }
    // True when some class parameters were baked into the program, so a
    // generated uniform missing from its parameters is a folded constant.
    bool has_folded_parameters() const { return m_foldedParameters; }
    // Their names. Empty also when the material compiled without a class.
    const std::vector<std::string>& folded_parameters() const { return m_compiled.folded_parameters; }

    // ----------------------------------------------------------------
    // PrismRT Material interface
    // ----------------------------------------------------------------

    BRDFSample sample(const RayHit& ray_hit, unsigned int& seed) override
    { return sampleWithState(ray_hit,seed,nullptr); }

    bool prepare(const RayHit& hit, PreparedShadingContext& context) const override;

    BRDFSample samplePrepared(const RayHit& hit,unsigned int& seed,
                              PreparedShadingContext& context) override;

    // The reflection at normal incidence of a compiled surface whose document
    // clearly has a diffuse albedo (DocumentLoader::baseAlbedo), from 64
    // samples: under a fifth of that albedo, the code generation lost the
    // diffuse lobe (MaterialX 1.39.3's MDL generator once dropped
    // open_pbr_surface's), and the material is reported instead of rendering
    // dark with no failure. Untextured materials only, so no texture loads.
    // Returns the measured albedo.
    PRISM_INTERNAL_API Color3 checkBaseAlbedo(const std::array<float, 3>& expected, const std::string& label);

private:
    BRDFSample sampleWithState(const RayHit& ray_hit, unsigned int& seed,
                               ShadingStateData* prepared, const float* xi = nullptr,
                               float outsideIor = 1.0f);

public:

    BRDFEvaluation evaluate(const RayHit& ray_hit, const Float3& wi) override
    { return evaluateWithState(ray_hit,wi,nullptr); }

    BRDFEvaluation evaluatePrepared(const RayHit& hit,const Float3& wi,
        PreparedShadingContext& context) override;

private:
    BRDFEvaluation evaluateWithState(const RayHit& ray_hit,const Float3& wi,
                                     ShadingStateData* prepared, float outsideIor = 1.0f,
                                     bool misDensity = true);
    // The hair BSDF's base index (mdl::MaterialFunctions::hair_bsdf_function_index).
    mi::Size hairIndex() const
    {
        return m_valid && m_target.program ? m_target.program->functions.hair_bsdf_function_index : ~mi::Size(0);
    }
    // A curve hit's state for the hair BSDF: the fibre axis as texture tangent
    // u, the normal across the fibre.
    static void HairFrame(const RayHit& hit, ShadingStateData& ss);
public:
    bool supportsNee(const RayHit&) const override { return m_valid; }
    bool hairBsdf() const override { return hairIndex() != ~mi::Size(0); }

    // The cutout at the hit, with textures at their finest level: its own init
    // and function when the program has them
    // (mdl::MaterialFunctions::cutout_init_function_index).
    float cutoutOpacity(const RayHit& ray_hit) override;
    bool reflectionOnly() const override { return m_valid && m_target.program && m_target.program->reflection_only; }
    bool dispersive() const override { return m_valid && m_target.program && m_target.program->dispersive; }
    // What selects raygen variants (VaryingEmitterSignal::NoteMaterial).
    prism::MaterialTraits traits() const;
    PRISM_INTERNAL_API void noteTraits(prism::VaryingEmitterSignal& signal) const;

    bool provenOpaque() const override {
        const auto constant = constant_cutout();
        return constant && *constant >= 1.0f && !m_thinTransmissive;
    }
    bool thinTransmissive() const override { return m_thinTransmissive; }
    float smoothGlassIor() const override { return m_smoothGlassIor; }
    bool smoothLobes() const override { return m_smoothLobes; }
    float smoothRefractionIor() const override { return m_smoothRefractionIor; }
    bool noCutout() const override {
        const auto constant = constant_cutout();
        return constant && *constant >= 1.0f;
    }
    bool diffuseEmission() const override { return m_diffuseEmission; }

    // The cutout opacity when it is the same everywhere on the material:
    // constant in the class, or depending only on the material's arguments.
    std::optional<ConstantEmission> constantEmission() const override { return m_uniformEmission; }
    bool variesEmission() const override { return m_varyingEmission; }
    bool mayEmitBackFace() const override { return m_varyingEmission && m_target.program->backface_emission; }
    // Light samples evaluate the emitter between the shading point's prepare
    // and its BSDF: that point's texture-runtime context is kept.
    Color3 emittedRadiance(const RayHit& hit) override;

    // geometry.displacement: the offset of a surface point (in the space of
    // the hit, which is the geometry's own space when building it).
    // Set by the material service from the captured network (src/material/materialx/tangent_frame.h):
    // true only while every network that produced this material is free of the tangent frame.
    bool tangentIndependent() const override { return m_tangentFree.load() == 1; }
    // Whether the loaded MaterialX document is free of the tangent frame (src/material/materialx/tangent_rules.h);
    // for materials made from a document, which the material service does not classify.
    bool documentTangentFree() const { return m_documentTangentFree == 1; }
    void markTangentFrame(bool free) {
        signed char expected = -1;
        if (!m_tangentFree.compare_exchange_strong(expected, free ? 1 : 0) && !free) m_tangentFree.store(0);
    }
    bool hasDisplacement() const override {
        return m_valid && m_target.program && m_target.program->has_displacement &&
            m_target.program->functions.displacement_function_index != ~mi::Size(0);
    }
    Float3 displacement(const RayHit& hit) const override;
    PRISM_INTERNAL_API bool readsObjectSpace() const override;

    std::optional<SurfaceMedium> medium(const RayHit& hit, PreparedShadingContext& context) const override;

    // The material's refraction IOR (MDL's `ior`, its first component; MDL
    // refracts with one IOR for all channels unless dispersive), or none for
    // thin-walled materials.
    std::optional<float> interiorIor(const RayHit& hit, PreparedShadingContext& context) const override;

    std::optional<float> constant_cutout() const {
        if (m_target.binding && m_target.binding->constant_cutout_opacity)
            return m_target.binding->constant_cutout_opacity;
        return m_uniformCutout;
    }

    // Required stubs (issue 7 — needed for NEE, not in scope here)
    Float3 sample_direction(const RayHit& ray_hit, unsigned int& seed) override {
        return Float3(0.0f);
    }

    Color3 evaluate_color(const Float3& p, const Float3& n, const Float3& wo,
                          Float3& wi, float u, float v, unsigned int& seed) override {
        return Color3(0.0f);
    }

    Color3 evaluate_emission(const RayHit& ray_hit) override;

private:
    // thin_walled at a shading point: the material's constant when it depends
    // only on the arguments (m_uniformThinWalled), else evaluated once per
    // shading state (sample, evaluate, medium and emission share it).
    bool get_thin_walled(ShadingStateData& ss) const;
    bool evaluate_thin_walled(mi::neuraylib::Shading_state_material& state) const;
    static BRDFSample error_sample() {
        BRDFSample s;
        s.scattered = false;
        s.color = Color3(0.0f);
        s.emission = Color3(1.0f, 0.0f, 1.0f);
        s.wi = Float3(0.0f);
        return s;
    }

    static bool finite3(const mi::Float32_3& v) {
        return isFinite(v.x) && isFinite(v.y) && isFinite(v.z);
    }

    // libbsdf's rough diffuse (df::diffuse_reflection_bsdf with roughness > 0:
    // Oren-Nayar, OpenPBR's base_diffuse_roughness) returns NaN when a
    // direction's cosine to the normal rounds above 1: oren_nayar_albedo takes
    // acos(cos) unclamped, and the NaN reaches the result through the
    // multiscatter term even when its tint is 0. Two near-parallel unit
    // vectors give such a cosine (a view ray along the normal, about 1 in 1e7
    // samples), and libbsdf also samples directions it then evaluates itself,
    // so no input can rule it out. A non-finite result from finite inputs
    // (the directions given, the normals after init) is libbsdf's: the
    // callers drop that sample or evaluation. Non-finite inputs are our bug
    // and keep their NaN. Upstream: MDL SDK libbsdf_utilities.h,
    // oren_nayar_albedo (docs/materialx_compatibility_details.md).
    static bool bsdf_inputs_finite(mi::neuraylib::Shading_state_material const& state,
                                   const mi::Float32_3& k1) {
        return finite3(k1) && finite3(state.normal) && finite3(state.geom_normal);
    }

    float get_opacity(mi::neuraylib::Shading_state_material& state) const;

    struct ShadingStateData {
        mi::neuraylib::Shading_state_material_with_derivs state;
        // Texture coordinate sets (num_texture_spaces): set 0 is the hit's;
        // the others come from the mesh's primvars tagged with the set
        // (Mesh::Primvar::texcoordSet), zero where it has none.
        mi::neuraylib::tct_deriv_float3 tex_coord[prism::material::kMaxTextureSpaces];
        mi::Float32_3 tangent_u[prism::material::kMaxTextureSpaces];
        mi::Float32_3 tangent_v[prism::material::kMaxTextureSpaces];
        MdlStateMatrixRow identity[4];
        // get_thin_walled's value at this state: 0 not evaluated, 1 false, 2 true.
        int thinWalled;
        // Written by init before any read (MDL's single-init mode), so
        // build_shading_state leaves them uncleared.
        alignas(16) MdlStateFloat4 text_results[128];
        // The hit's object transforms, for programs that read them
        // (BuildShadingState's objectSpace); the state points at identity
        // otherwise. Written before any read, so left uncleared.
        MdlStateMatrixRow objectToWorld[4];
        MdlStateMatrixRow worldToObject[4];
        mi::neuraylib::Shading_state_material &base() {
            return reinterpret_cast<mi::neuraylib::Shading_state_material &>(state);
        }
    };
    static_assert(alignof(ShadingStateData) >= 16);

    // The host implementation of prism::MaterialOutputs: each declared output
    // becomes a MaterialX output element of the repaired document
    // (materialx/material_outputs.h), generated by MaterialX's MDL generator
    // as an emission-only material, compiled to native CPU code apart from
    // the render program (no class observer: GPU devices never see it), and
    // evaluated as its surface.emission.intensity.
    class OutputPrograms;
    std::unique_ptr<OutputPrograms> m_outputs;

public:
    // The document loader's set-up of every material (the constructor,
    // CompileOutputs and volume shaders load a document alike).
    static void ConfigureLoader(DocumentLoader& doc_loader, const prism::MaterialSettings& settings,
                                const std::string& mx_libraries_path, const std::string& mx_mdl_path,
                                const std::string& log_label);
    PRISM_INTERNAL_API prism::MaterialOutputs const* outputs() const override;
    // Found by running the material's code at a few points of the texture space
    // with a texture runtime that notes the coordinates instead of reading texels.
    PRISM_INTERNAL_API std::vector<prism::TextureUse> textureUses() const override;
    // Compile seconds of declared output k (tests and measurements).
    PRISM_INTERNAL_API double outputSeconds(size_t k) const;
private:

    // Build the MDL shading state.
    //
    // Normals: RayHit already orients both the shading and geometric
    // normal toward the incoming ray, which is the convention MDL's
    // generated code expects — they are used as-is here. The only
    // correction applied is clamping the interpolated shading normal
    // onto the geometric side (smoothed normals can straddle the true
    // surface near silhouettes, which corrupts hemisphere tests).
    //
    // Tangents: hit.tangent is the UV-aligned dP/du supplied by
    // RayHit (Embree vertex attribute slot 2, or analytic for spheres),
    // Gram-Schmidt-orthonormalized against the shading normal, with
    // tangent_v respecting the UV handedness. Falls back to the old
    // normal-derived frame when no tangent is available or it
    // degenerates (poles, broken UVs).
    void build_shading_state(const RayHit& hit, ShadingStateData& ss) const;
    // `roData`: the read-only data segment of the program the state is for;
    // `textureSpaces`: the texture coordinate sets it reads (sets 1 ..
    // textureSpaces - 1 are filled from the mesh's tagged primvars);
    // `objectSpace`: it transforms into object space (CompiledProgram::
    // uses_transforms), so the state carries the hit's object transforms.
    static void BuildShadingState(const RayHit& hit, ShadingStateData& ss, const char* roData,
                                  int textureSpaces = 1, bool objectSpace = false);

    // EDF k1 is the direction toward the observer (-ray.d), not
    // the surface normal. With the normal, every EDF was evaluated at
    // exactly normal incidence: hemisphere tests always passed and
    // directional EDFs (spot_edf, measured) were flat-out wrong.
    //
    // Backface gating: MDL defines surface.emission for the front side
    // only; only thin-walled materials emit from the back (via
    // backface.*). Since RayHit flips normals toward
    // the ray, evaluating the surface EDF on a backface hit would make
    // the inside of an emissive shell glow — return black instead.
    Color3 get_emission(ShadingStateData& ss,
                        const mi::Float32_3& wo,
                        bool backface) const;

    // Which sides may emit (evaluateUniformEmission's predicates).
    void evaluateEmittingSides();

    // thin_walled depending only on the arguments is evaluated once, at an
    // arbitrary shading point.
    void evaluateUniformThinWalled();

    // A cutout depending only on the arguments is evaluated once, at an
    // arbitrary shading point.
    void evaluateUniformCutout();

    // Whether the BSDF transmits: a few samples from each side at two angles
    // of incidence, at the centre of the texture space, see a transmission
    // event (refraction, thin-walled translucency). Cutout holes do not count.
    // A material thin-walled everywhere is also thin transmissive when one of
    // those transmissions keeps the direction (smooth thin glass).
    void evaluateTransmission();

    // The medium behind the front face (after evaluateTransmission): whether
    // a path may enter one that absorbs or scatters, and whether its
    // coefficients change with the position (two shading points that differ
    // only in position). Then reports volumeNotes() to the calling thread's
    // logger, once per material (the problem scope's label names it).
    void evaluateVolume();

    // With a medium (after evaluateVolume): whether its boundary may be
    // index-matched. The interior IOR at a few points: one within
    // kIndexMatchTolerance of 1, IORs that differ, or one that cannot be
    // evaluated all count, so a kernel without the matched-boundary code is
    // only chosen when every point refracts by the same IOR away from 1.
    void evaluateIndexMatch();

    // Material::smoothGlassIor (after evaluateVolume): samples from each side at
    // three angles of incidence and two points of the texture space; every
    // event must leave within kSmoothGlassSharp of the mirror or Snell
    // direction for the IOR, which must be the same at both points.
    void evaluateSmoothGlass();

    // Material::smoothLobes and smoothRefractionIor (after evaluateSmoothGlass):
    // the same probe hits and sample points; a reflection within
    // kSmoothGlassSharp of the mirror direction, or a transmission within it of
    // Snell's direction for one interior IOR, makes the material smooth.
    void evaluateSmoothLobes();

    // Material::diffuseEmission (after evaluateUniformEmission): at five
    // points of the texture space where the front face emits, the emission
    // at three angles from the normal must be the normal's, scaled by one
    // grey factor between 0.75 and 1 (a diffuse EDF, possibly under a
    // dielectric layer).
    void evaluateDiffuseEmission();

    // Uniform emission is evaluated once, toward the normal of the front face.
    // Other emission that is not provably zero varies (m_varyingEmission):
    // textures, a varying cutout, or a directional EDF.
    void evaluateUniformEmission();

    // The constant front-face emission of a uniform EDF; false if it is zero,
    // not finite, or directional (m_directionalEmission).
    bool constantEmissionValue(float cutout);

    std::optional<float> m_uniformCutout;
    std::optional<bool> m_uniformThinWalled;
    bool m_surfaceEmits = false;
    bool m_backEmits = false;
    std::optional<ConstantEmission> m_uniformEmission;
    bool m_varyingEmission = false;
    bool m_directionalEmission = false;
    bool m_transmissive = false;
    bool m_thinTransmissive = false;
    float m_smoothGlassIor = 0.0f;
    bool m_smoothLobes = false;
    float m_smoothRefractionIor = 0.0f;
    bool m_diffuseEmission = false;
    bool m_hasMedium = false;
    bool m_scatteringMedium = false;
    bool m_positionDependentMedium = false;
    bool m_mayMatchIndex = false;

    // MDL pipeline objects — kept alive for the material's lifetime
    std::unique_ptr<mdl::MaterialCompiler> m_compiler;
    mdl::CompiledMaterial m_compiled;
    mdl::TargetCode m_target;
    std::vector<GeneratedUniform> m_generated_uniforms;
    bool m_foldedParameters = false;
    bool m_valid = false;
    std::atomic<signed char> m_tangentFree{-1};  // -1 unknown, 0 reads the frame, 1 free of it
    // textureUses' probes of the texture runtime's resources, run once.
    struct TextureReads {
        prism::TextureUse::Kind kind = prism::TextureUse::Kind::Unknown;
        std::vector<std::array<float, 6>> maps; // Mapped
        bool reached = false; // the material may read it
    };
    std::vector<TextureReads> probeTextures() const;
    mutable std::once_flag m_textureReadsOnce;
    mutable std::vector<TextureReads> m_textureReads;
    signed char m_documentTangentFree = 0;  // FreeDocument of the loaded document (the document-made materials' answer)
};

#include "material/mdl/mdl_material_shading.h"
