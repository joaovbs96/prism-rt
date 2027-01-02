#pragma once

#include "core/internal_export.h"
#include "core/sized_thread.h"
#include "context.h"
#include "material_compiler.h"
#include "material/program/argument_layout.h"

#include <mi/mdl_sdk.h>
#include <functional>
#include <string>
#include <vector>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace prism { class VaryingEmitterSignal; }
namespace prism::material { class ProgramEvents; }

namespace mdl {
class NativeTextureRuntime;

// Releases process cache entries before an MDL SDK context shuts down.
PRISM_INTERNAL_API void ClearTargetCodeCache(const Context* context = nullptr);

// Called on the compiling thread with each compiled class, before its
// native code is generated, so GPU devices can translate it for their shading
// language while the material's native code and textures are still being
// prepared. `key` identifies the class's code (CompiledProgram::class_key):
// classes with equal keys compile to the same program. The transaction and
// the material are valid only during the call, which must not commit or
// abort the transaction. `events`: the compiling renderer's program
// announcements (null: none). Empty observer: none.
using ClassObserver = std::function<void(Context const& context, std::string const& key,
                                         mi::neuraylib::ITransaction* transaction,
                                         mi::neuraylib::ICompiled_material const* material,
                                         prism::material::ProgramEvents* events)>;
PRISM_INTERNAL_API void SetClassObserver(ClassObserver observer);
// While one exists, the calling thread's compiles skip the class observer:
// programs no GPU device renders (material output programs) stay out of
// their translation and kernels.
class PRISM_INTERNAL_API ClassObserverPause {
public:
    ClassObserverPause();
    ~ClassObserverPause();
    ClassObserverPause(ClassObserverPause const&) = delete;
    ClassObserverPause& operator=(ClassObserverPause const&) = delete;
};
// Whether the class observer runs beside the native code generation (on its
// own thread, the default) or before it on the compiling thread
// (PRISM_MDL_OBSERVE_BESIDE_JIT=0). Read once.
PRISM_INTERNAL_API bool ClassObserverBesideJit();
// One call of the class observer. `beside`: on its own thread, which carries
// the caller's logger and material label, so that the native code generation
// runs meanwhile; else at once on the calling thread. The destructor (or
// wait) returns once the call has: the transaction and the material it reads
// stay valid until then. A failure on its own thread is logged, not thrown.
class PRISM_INTERNAL_API ClassObserverCall {
public:
    ClassObserverCall(std::function<void()> call, bool beside);
    ~ClassObserverCall();
    void wait();
    ClassObserverCall(ClassObserverCall const&) = delete;
    ClassObserverCall& operator=(ClassObserverCall const&) = delete;

private:
    // The translation recurses with the material's graph: a main thread's stack.
    std::optional<prism::SizedThread> m_thread;
};

// A compile pool's hook around a thread's wait for a program that another
// thread generates (materials of one class share its native code): the pool
// can run another material meanwhile. `waiting` is called before the wait,
// `resumed` after it, both on the waiting thread and without any compiler
// lock held by `resumed` (it may block until the pool lets the thread go on).
class PRISM_INTERNAL_API ProgramWaitHook {
public:
    virtual ~ProgramWaitHook() = default;
    virtual void waiting() = 0;
    virtual void resumed() = 0;
};
// Sets the calling thread's hook (null: none); returns the previous one.
PRISM_INTERNAL_API ProgramWaitHook* SetProgramWaitHook(ProgramWaitHook* hook);

// The phase function of a compiled material's volume, which the MDL SDK
// generates no code for (its VDFs have no distribution kind): the
// expressions of up to two components, compiled as functions of their own, as
// the SDK's examples compile directional_bias. The shared integrator
// evaluates them (shaders/integrator/phase.h).
struct PhaseFunction {
    struct Component {
        // The directional_bias of an anisotropic_vdf or the particle_size of a
        // fog_vdf; empty: none.
        std::string value;
        bool fog = false;
        // The component's weights in the mixes around it, outermost first
        // (kMaxWeights at most), and which of them are colours.
        std::vector<std::string> weights;
        std::vector<bool> colorWeights;
        static constexpr size_t kMaxWeights = 2;
    };
    Component components[2];
    // kPhaseFog0, kPhaseFog1, kPhaseSecond (phase.h); 0: one anisotropic_vdf,
    // or nothing addressable (isotropic).
    unsigned kind = 0;
    // What the two components cannot follow, one line each.
    std::vector<std::string> notes;
};
PRISM_INTERNAL_API PhaseFunction PhaseFunctionOf(mi::neuraylib::ICompiled_material const* material);

// The path of the phase function's anisotropy in a compiled material:
// "volume.scattering.directional_bias" when the volume's VDF is a
// df::anisotropic_vdf, else that of the anisotropic_vdf inside a mix of VDFs
// (MaterialX's open_pbr_surface and standard_surface mix their transmission
// and subsurface volumes; a constant weight picks the heaviest component).
// Empty when the material has no addressable anisotropy.
PRISM_INTERNAL_API std::string DirectionalBiasPath(mi::neuraylib::ICompiled_material const* material);
// What the phase function (PhaseFunctionOf) cannot follow in a scattering
// volume, one line each: its notes (more than two VDFs, a df::fog_vdf in a
// mix, colour weights) and a df::tint around a VDF (its anisotropy and tint
// are dropped). Kept on the program
// (CompiledProgram::volume_notes); each material with a medium reports them
// once (MDLMaterial::volumeNotes).
PRISM_INTERNAL_API std::vector<std::string> VolumePhaseWarnings(mi::neuraylib::ICompiled_material const* material);
// A hair BSDF other than the empty hair_bsdf(): curve hits scatter with it.
PRISM_INTERNAL_API bool HasHairBsdf(mi::neuraylib::ICompiled_material const* material);

// Stores the function indices for the generated target code.
// These indices are used with ITarget_code::execute_*() methods.
//
// For distribution functions (BSDF/EDF), the stored index is the BASE index
// (pointing to the _sample function). The sub-functions are at offsets:
//   base + 0 = _sample   -> use with execute_bsdf_sample() / execute_edf_sample()
//   base + 1 = _evaluate -> use with execute_bsdf_evaluate() / execute_edf_evaluate()
//   base + 2 = _pdf      -> use with execute_bsdf_pdf() / execute_edf_pdf()
//   base + 3 = _auxiliary -> use with execute_bsdf_auxiliary() / execute_edf_auxiliary()
struct MaterialFunctions {
    // Common init function (single-init mode).
    // Must be called once per shading point before any other function.
    mi::Size init_function_index = ~mi::Size(0);

    // Surface BSDF base index (_sample). Add offsets for evaluate/pdf/auxiliary.
    mi::Size surface_bsdf_function_index = ~mi::Size(0);

    // Surface EDF base index (_sample). Add offsets for evaluate/pdf/auxiliary.
    mi::Size surface_edf_function_index = ~mi::Size(0);

    // Surface emission intensity (scalar expression, not a DF — no offsets)
    mi::Size surface_emission_intensity_function_index = ~mi::Size(0);

    // Backface BSDF base index (only relevant if thin_walled == true)
    mi::Size backface_bsdf_function_index = ~mi::Size(0);

    // Backface EDF base index
    mi::Size backface_edf_function_index = ~mi::Size(0);

    // Backface emission intensity (scalar, no offsets)
    mi::Size backface_emission_intensity_function_index = ~mi::Size(0);

    // geometry.cutout_opacity (scalar, no offsets)
    mi::Size cutout_opacity_function_index = ~mi::Size(0);

    // geometry.cutout_opacity on its own: an init of its own (the texture
    // results the cutout reads, and the shading normal, as the shared init
    // computes them) and the cutout after it. Generated for cutouts that vary
    // over the surface, so a shadow ray crossing one does not run the shared
    // init's every texture lookup (MDLMaterial::cutoutOpacity).
    mi::Size cutout_init_function_index = ~mi::Size(0);
    mi::Size cutout_only_function_index = ~mi::Size(0);

    // thin_walled (scalar bool, no offsets)
    mi::Size thin_walled_function_index = ~mi::Size(0);

    // volume.absorption_coefficient / volume.scattering_coefficient (colors,
    // per metre in MDL's terms; the integrator reads them per scene unit in
    // scene media units) and the anisotropy of the volume's phase function when
    // it is a single anisotropic_vdf (else isotropic).
    mi::Size volume_absorption_function_index = ~mi::Size(0);
    mi::Size volume_scattering_function_index = ~mi::Size(0);
    mi::Size volume_anisotropy_function_index = ~mi::Size(0);
    // The rest of the phase function (PhaseFunction): the second component's
    // value and the components' weights.
    unsigned phase_kind = 0;
    mi::Size phase_second_function_index = ~mi::Size(0);
    mi::Size phase_weight_function_index[2][2] = {{~mi::Size(0), ~mi::Size(0)}, {~mi::Size(0), ~mi::Size(0)}};
    bool phase_weight_color[2][2] = {};

    // ior (color): the refraction IOR, for the IOR outside a nested dielectric.
    mi::Size ior_function_index = ~mi::Size(0);

    // geometry.displacement (float3 offset of the position; CPU only, applied
    // to geometry at load time).
    mi::Size displacement_function_index = ~mi::Size(0);

    // The material's hair BSDF base index (curve hits; absent when hair is hair_bsdf()).
    mi::Size hair_bsdf_function_index = ~mi::Size(0);

    // Convenience: DF sub-function offset constants
    static constexpr mi::Size DF_SAMPLE    = 0;
    static constexpr mi::Size DF_EVALUATE  = 1;
    static constexpr mi::Size DF_PDF       = 2;
    static constexpr mi::Size DF_AUXILIARY = 3;
};

// Published components are immutable. A binding always retains its program so
// resource handlers and argument bytes cannot outlive their native ABI.
struct CompiledProgram {
    struct Parameter { std::string name; std::string type_name; };
    mi::base::Handle<const mi::neuraylib::ITarget_code> target_code;
    MaterialFunctions functions;
    const char* ro_data_segment = nullptr;
    mi::Size ro_data_segment_size = 0;
    std::shared_ptr<const NativeTextureRuntime> resource_prefix;
    // Ordered resource capabilities of the compiled material arguments. This
    // deliberately excludes resource values, which belong to MaterialBinding,
    // but prevents a program compiled for one resource ABI from accepting a
    // differently shaped argument interface.
    std::string resource_interface;
    std::vector<Parameter> parameters;
    const Context* owner_identity = nullptr;
    std::string identity;
    bool builtin_resources = false;
    // Database name of the compiled class this program was generated from.
    // GPU devices compile it again for their shading language; argument
    // blocks share the layout. Empty if the class could not be stored.
    std::string compiled_material_name;
    // The key the class observer saw for this program's class (stable across
    // processes).
    std::string class_key;
    // geometry.cutout_opacity depends only on the arguments (no state or
    // textures): each binding can evaluate it once.
    bool uniform_cutout = false;
    // thin_walled depends only on the arguments: each binding can evaluate
    // it once (MDLMaterial::evaluateUniformThinWalled).
    bool uniform_thin_walled = false;
    // surface.emission is a diffuse EDF and intensity depending only on the
    // arguments: the front-face radiance is one constant per binding.
    bool uniform_emission = false;
    // With uniform_emission: the EDF has a df::directional_factor, so it is
    // diffuse only for bindings whose tints agree (checked per binding).
    bool directional_emission = false;
    // The BSDF only reflects (IsReflectionOnlyBsdf): light from below the geometric surface never scatters.
    bool reflection_only = false;
    // Solid, the BSDF transmits by refraction alone: RefractionScale applies to its density too.
    bool refraction_only = false;
    // surface.scattering, backface.scattering and ior do not vary over the
    // surface (IsUniformScattering): what the load-time probes of one shading
    // point find about transmission holds at every point.
    bool uniform_scattering = false;
    // A BSDF takes a normal other than the state's (SetsNormals): the
    // renderer's adapt_normal hook sees it.
    bool sets_normals = false;
    // The code reads the path's wavelength (scene data
    // prism::kDispersionWavelengthName): its IOR disperses.
    bool dispersive = false;
    // The code transforms between spaces (state::transform_*(): object-space
    // MaterialX nodes): its shading state carries the hit's object transforms.
    // Also set by MaterialX's world-space normals and tangents, which transform
    // from the internal space (world space here): ReadsObjectSpace tells them apart.
    bool uses_transforms = false;
    // The functions of the native code, one list of (path, base name) per
    // add_material group: ReadsObjectSpace translates the same ones.
    std::vector<std::vector<std::pair<std::string, std::string>>> function_groups;
    // ReadsObjectSpace, computed once.
    mutable std::once_flag object_space_once;
    mutable bool object_space_reads = true;
    // The texture coordinate sets the code reads (1 .. kMaxTextureSpaces):
    // build_shading_state fills sets 1 .. texture_spaces - 1.
    int texture_spaces = prism::material::kMaxTextureSpaces;
    // surface.emission is provably zero (no EDF, or a constant black intensity).
    bool emission_zero = false;
    // The back face may emit: thin_walled is not the constant false and
    // backface.emission is not provably zero.
    bool backface_emission = false;
    // backface.emission is the surface.emission of the same class (the same
    // EDF, intensity and mode): the back face emits when the front does.
    bool backface_emission_matches_surface = false;
    // geometry.displacement is not the constant zero.
    bool has_displacement = false;
    // What the renderer's phase function cannot follow in the volume
    // (VolumePhaseWarnings), one line each.
    std::vector<std::string> volume_notes;
    // The layout of argument block 0 (null without one): the native layout,
    // which the HLSL backend shares.
    std::shared_ptr<const prism::material::ArgumentLayout> arguments;
};

// The layout's fields named by the class parameters (null when the counts differ).
PRISM_INTERNAL_API std::shared_ptr<const prism::material::ArgumentLayout> MakeArgumentLayout(
    mi::neuraylib::ITarget_value_layout const* layout, std::vector<CompiledProgram::Parameter> const& parameters);

struct MaterialBinding {
    std::shared_ptr<const CompiledProgram> program;
    mi::base::Handle<const mi::neuraylib::ITarget_argument_block> argument_block;
    std::shared_ptr<const NativeTextureRuntime> texture_runtime;
    bool is_thin_walled = false;
    std::optional<float> constant_cutout_opacity;
};

struct PRISM_INTERNAL_API TargetCode {
    std::shared_ptr<const CompiledProgram> program;
    std::shared_ptr<const MaterialBinding> binding;
    std::string textureFallbackReason;
    mi::neuraylib::Texture_handler_base* texture_handler() const;
    const mi::neuraylib::ITarget_argument_block* argument_data() const {
        return binding ? binding->argument_block.get() : nullptr;
    }
    bool success = false;
    bool cacheHit = false;
    bool cacheReuseRejected = false;
    // Actual SDK calls, including failed/custom discovery translations.
    uint64_t translationCalls = 0;
    uint64_t fallbackTranslations = 0;
    double programWaitSeconds = 0.0;
    double nativeJitSeconds = 0.0;
    std::string error_message;
};

// Compiles a CompiledMaterial to native CPU code using the
// MDL SDK's LLVM-based native backend.
class PRISM_INTERNAL_API BackendCompiler {
public:
    // resourceMode (MaterialOptions::mdlResourceMode): how compiled code
    // reads textures, auto, custom or builtin; any other value fails every
    // compile with a message.
    // varyingEmitters: the renderer's note of varying emission, made as soon
    // as a program is classified (null: none). programEvents: passed to the
    // class observer (null: none).
    explicit BackendCompiler(Context& ctx, std::string resourceMode = "auto",
                             prism::VaryingEmitterSignal* varyingEmitters = nullptr,
                             prism::material::ProgramEvents* programEvents = nullptr);

    // Full pipeline: CompiledMaterial -> native target code with callable functions
    TargetCode generate_target_code(const CompiledMaterial& compiled);
    TargetCode bind_arguments(const TargetCode& prototype,
        const mi::neuraylib::IValue_list* overrides,
        mi::neuraylib::ITransaction* transaction);

private:
    void print_context_messages(mi::neuraylib::IMdl_execution_context* context);

    Context& m_ctx;
    std::string m_resourceMode;
    prism::VaryingEmitterSignal* m_varyingEmitters = nullptr;
    prism::material::ProgramEvents* m_programEvents = nullptr;
};

// Whether the program's code may read object space: transforms involving
// state::coordinate_object or the object id. False only when uses_transforms is
// false or an HLSL translation of the program's functions from its stored class
// reads neither the state's object matrices nor its object id; any failure
// counts as a read. Translates once per program, on the first call.
PRISM_INTERNAL_API bool ReadsObjectSpace(CompiledProgram const& program);

} // namespace mdl
