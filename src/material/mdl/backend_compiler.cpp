#include "adapt_normal.h"
#include "backend_compiler.h"
#include "class_programs.h"
#include "resource_callbacks.h"
#include "renderer/logger.h"
#include "texture_runtime.h"
#include "material/program/texcoord_sets.h"
#include "scene/varying_emitter_signal.h"

#include <format>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <string_view>
#include <iostream>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>
#include <mi/base/interface_implement.h>
#include "core/numeric_locale.h"
#include "core/exit_guard.h"
#include "core/load_profile.h"

namespace mdl {

mi::neuraylib::Texture_handler_base* TargetCode::texture_handler() const
{
    // Target code on the SDK's built-in texture runtime still calls the
    // handler's adapt_normal (backend option use_renderer_adapt_normal).
    return binding && binding->texture_runtime ? binding->texture_runtime->handler()
                                               : NativeTextureRuntime::AdaptNormalHandler();
}

using namespace detail;

namespace {
std::mutex gTargetCodeCacheMutex;
// Target-code handles depend on process-lifetime MDL SDK state in Hydra.
// Deliberately retain the cache so static destruction never releases SDK
// objects after INeuray shutdown in standalone clients.
auto& gTargetCodeCache =
    *new std::unordered_map<std::string, TargetCode>();
struct ProgramJob {
    std::condition_variable ready;
    bool done = false;
    std::string binding_signature;
    std::string failure;
};
auto& gProgramJobs = *new std::unordered_map<std::string, std::shared_ptr<ProgramJob>>;
auto& gCapabilities = *new std::unordered_map<std::string, std::string>;
// Wakes waiters on every exit, including SDK failures and exceptions. No SDK
// call or resource preparation executes while the cache mutex is held.
struct ProgramJobOwner {
    std::string key;
    std::shared_ptr<ProgramJob> job;
    TargetCode* result = nullptr;
    ~ProgramJobOwner() {
        if (!job) return;
        std::lock_guard lock(gTargetCodeCacheMutex);
        if (!result || !result->success)
            job->failure = result && !result->error_message.empty()
                ? result->error_message : "native program preparation failed";
        job->done = true;
        gProgramJobs.erase(key);
        job->ready.notify_all();
    }
};

// The calling thread's logger shows "mdl" debug output (PRISM_MDL_VERBOSE).
bool VerboseMdl()
{
    return prism::logging::Debug("mdl");
}

}

void ClearTargetCodeCache(const Context* context)
{
    std::lock_guard<std::mutex> lock(gTargetCodeCacheMutex);
    if (!context) {
        gTargetCodeCache.clear();
        gCapabilities.clear();
        return;
    }
    const std::string prefix = std::format("{}:", static_cast<const void*>(context));
    for (auto it = gCapabilities.begin(); it != gCapabilities.end();) {
        if (it->first.starts_with(prefix)) it = gCapabilities.erase(it);
        else ++it;
    }
    for (auto it = gTargetCodeCache.begin(); it != gTargetCodeCache.end();) {
        if (it->first.starts_with(prefix)) it = gTargetCodeCache.erase(it);
        else ++it;
    }
}

BackendCompiler::BackendCompiler(Context& ctx, std::string resourceMode,
                                 prism::VaryingEmitterSignal* varyingEmitters,
                                 prism::material::ProgramEvents* programEvents)
    : m_ctx(ctx), m_resourceMode(std::move(resourceMode)), m_varyingEmitters(varyingEmitters),
      m_programEvents(programEvents)
{}

void BackendCompiler::print_context_messages(mi::neuraylib::IMdl_execution_context* context) {
    for (mi::Size i = 0; i < context->get_messages_count(); ++i) {
        mi::base::Handle<const mi::neuraylib::IMessage> msg(context->get_message(i));

        const char* severity_str = "INFO";
        switch (msg->get_severity()) {
            case mi::base::MESSAGE_SEVERITY_ERROR:   severity_str = "ERROR"; break;
            case mi::base::MESSAGE_SEVERITY_WARNING: severity_str = "WARNING"; break;
            case mi::base::MESSAGE_SEVERITY_INFO:    severity_str = "INFO"; break;
            case mi::base::MESSAGE_SEVERITY_VERBOSE: severity_str = "VERBOSE"; break;
            case mi::base::MESSAGE_SEVERITY_DEBUG:   severity_str = "DEBUG"; break;
            default: break;
        }

        if (VerboseMdl() || msg->get_severity() <= mi::base::MESSAGE_SEVERITY_WARNING)
            std::cerr << std::format("  [MDL {}] {}\n", severity_str, msg->get_string());
    }
}

namespace {
thread_local ProgramWaitHook* tProgramWaitHook = nullptr;
}

ProgramWaitHook* SetProgramWaitHook(ProgramWaitHook* hook)
{
    return std::exchange(tProgramWaitHook, hook);
}

ClassObserverCall::ClassObserverCall(std::function<void()> call, bool beside)
{
    if (!beside) {
        call();
        return;
    }
    // The observer may report to the material's logger, under its label.
    prism::Logger const* logger = &prism::logging::Current();
    std::optional<std::string> label;
    if (prism::logging::ProblemScope::Active()) label = prism::logging::ProblemScope::Label();
    m_thread.emplace([call = std::move(call), logger, label = std::move(label)] {
        prism::logging::Bind logBinding(logger);
        std::optional<prism::logging::ProblemScope> scope;
        if (label) scope.emplace(*label);
        try {
            call();
        } catch (std::exception const& error) {
            std::cerr << "[MDL] the class observer failed: " << error.what() << "\n";
        } catch (...) {
            std::cerr << "[MDL] the class observer failed\n";
        }
    });
}

ClassObserverCall::~ClassObserverCall() { wait(); }

void ClassObserverCall::wait()
{
    if (m_thread) {
        m_thread->join();
        m_thread.reset();
    }
}

namespace {

prism::material::ArgumentKind ArgumentKindOf(mi::neuraylib::IValue::Kind kind)
{
    using K = prism::material::ArgumentKind;
    switch (kind) {
    case mi::neuraylib::IValue::VK_BOOL: return K::Bool;
    case mi::neuraylib::IValue::VK_INT: return K::Int;
    case mi::neuraylib::IValue::VK_ENUM: return K::Enum;
    case mi::neuraylib::IValue::VK_FLOAT: return K::Float;
    case mi::neuraylib::IValue::VK_DOUBLE: return K::Double;
    case mi::neuraylib::IValue::VK_STRING: return K::String;
    case mi::neuraylib::IValue::VK_VECTOR: return K::Vector;
    case mi::neuraylib::IValue::VK_MATRIX: return K::Matrix;
    case mi::neuraylib::IValue::VK_COLOR: return K::Color;
    case mi::neuraylib::IValue::VK_ARRAY: return K::Array;
    case mi::neuraylib::IValue::VK_STRUCT: return K::Struct;
    case mi::neuraylib::IValue::VK_TEXTURE: return K::Texture;
    case mi::neuraylib::IValue::VK_LIGHT_PROFILE: return K::LightProfile;
    case mi::neuraylib::IValue::VK_BSDF_MEASUREMENT: return K::BsdfMeasurement;
    default: return K::Invalid;
    }
}

bool AddArgumentFields(mi::neuraylib::ITarget_value_layout const* layout,
                       mi::neuraylib::Target_value_layout_state state, std::string path, uint16_t depth,
                       prism::material::ArgumentLayout& out)
{
    mi::neuraylib::IValue::Kind kind = mi::neuraylib::IValue::VK_INVALID_DF;
    mi::Size size = 0;
    const mi::Size offset = layout->get_layout(kind, size, state);
    if (offset == ~mi::Size(0) || offset > UINT32_MAX || size > UINT32_MAX) return false;
    prism::material::ArgumentField field;
    field.path = std::move(path);
    field.offset = uint32_t(offset);
    field.size = uint32_t(size);
    field.kind = ArgumentKindOf(kind);
    field.depth = depth;
    if (prism::material::IsCompound(field.kind)) field.elements = uint32_t(layout->get_num_elements(state));
    const size_t at = out.fields.size();
    out.fields.push_back(field);
    for (uint32_t i = 0; i < out.fields[at].elements; ++i)
        if (!AddArgumentFields(layout, layout->get_nested_state(i, state),
                               prism::material::ElementPath(out.fields[at].path, i), uint16_t(depth + 1), out))
            return false;
    return true;
}

} // namespace

std::shared_ptr<const prism::material::ArgumentLayout> MakeArgumentLayout(
    mi::neuraylib::ITarget_value_layout const* layout, std::vector<CompiledProgram::Parameter> const& parameters)
{
    if (!layout || layout->get_num_elements() != parameters.size()) return nullptr;
    auto result = std::make_shared<prism::material::ArgumentLayout>();
    result->blockSize = uint32_t(layout->get_size());
    for (size_t p = 0; p < parameters.size(); ++p)
        if (!AddArgumentFields(layout, layout->get_nested_state(p), parameters[p].name, 0, *result)) return nullptr;
    result->digest = prism::material::ComputeDigest(*result);
    return result;
}

TargetCode BackendCompiler::generate_target_code(const CompiledMaterial& compiled) {
    prism::ScopedCNumericLocale numericLocale;
    TargetCode result;
    auto program = std::make_shared<CompiledProgram>();
    program->owner_identity=&m_ctx;
    auto binding = std::make_shared<MaterialBinding>();
    binding->program = program;
    result.program = program;
    result.binding = binding;
    result.success = false;

    if (!compiled.success || !compiled.compiled_material) {
        result.error_message = "Input CompiledMaterial is not valid";
        return result;
    }

    if (!compiled.transaction) {
        result.error_message = "CompiledMaterial transaction is null (already released?)";
        return result;
    }

    // ================================================================
    // Get the native backend and configure it
    // ================================================================
    if (VerboseMdl()) std::cout << "\n--- Acquiring the native backend ---\n";

    mi::base::Handle<mi::neuraylib::IMdl_backend_api> backend_api(
        m_ctx.get_neuray()->get_api_component<mi::neuraylib::IMdl_backend_api>());

    if (!backend_api) {
        result.error_message = "Failed to get IMdl_backend_api";
        return result;
    }

    mi::base::Handle<mi::neuraylib::IMdl_backend> backend(
        backend_api->get_backend(mi::neuraylib::IMdl_backend_api::MB_NATIVE));

    if (!backend) {
        result.error_message = "Failed to get native backend";
        return result;
    }

    // Configure backend options
    backend->set_option("num_texture_spaces", std::to_string(prism::material::kMaxTextureSpaces).c_str());
    backend->set_option("num_texture_results", "128");
    backend->set_option("enable_auxiliary", "off");
    backend->set_option("texture_runtime_with_derivs", "on");
    backend->set_option("use_builtin_resource_handler", "off");
    // The renderer adapts the normal a material sets (TargetCode::texture_handler).
    const bool setsNormals = SetsNormals(compiled.compiled_material.get());
    backend->set_option("use_renderer_adapt_normal", setsNormals ? "on" : "off");

    if (VerboseMdl()) std::cout << "[OK] Native backend acquired and configured\n";

    // ================================================================
    // Create execution context and inspect compiled material
    // ================================================================
    if (VerboseMdl()) std::cout << "\n--- Inspecting the compiled material ---\n";

    mi::base::Handle<mi::neuraylib::IMdl_execution_context> context(
        m_ctx.get_factory()->create_execution_context());

    if (!context) {
        result.error_message = "Failed to create execution context";
        return result;
    }

    // Check if material is thin-walled (determines if backface expressions matter)
    // For instance compilation, we can look at the compiled material's thin_walled slot
    mi::base::Handle<const mi::neuraylib::IExpression> thin_walled_expr(
        compiled.compiled_material->lookup_sub_expression("thin_walled"));

    // For a simple check, we try to evaluate thin_walled as a constant
    binding->is_thin_walled = false;
    if (thin_walled_expr) {
        mi::base::Handle<const mi::neuraylib::IExpression_constant> tw_const(
            thin_walled_expr->get_interface<const mi::neuraylib::IExpression_constant>());
        if (tw_const) {
            mi::base::Handle<const mi::neuraylib::IValue_bool> tw_val(
                tw_const->get_value<mi::neuraylib::IValue_bool>());
            if (tw_val) {
                binding->is_thin_walled = tw_val->get_value();
            }
        }
    }
    mi::base::Handle<const mi::neuraylib::IExpression> cutoutExpr(
        compiled.compiled_material->lookup_sub_expression("geometry.cutout_opacity"));
    if (cutoutExpr) {
        mi::base::Handle<const mi::neuraylib::IExpression_constant> constant(
            cutoutExpr->get_interface<const mi::neuraylib::IExpression_constant>());
        if (constant) {
            mi::base::Handle<const mi::neuraylib::IValue_float> value(
                constant->get_value<mi::neuraylib::IValue_float>());
            if (value && std::isfinite(value->get_value()))
                binding->constant_cutout_opacity=std::clamp(value->get_value(),0.0f,1.0f);
        }
    }

    if (VerboseMdl()) std::cout << std::format("  thin_walled: {}\n", binding->is_thin_walled ? "true" : "false");
    const bool uniformCutout = cutoutExpr && !binding->constant_cutout_opacity &&
        IsUniformExpression(cutoutExpr.get(), compiled.compiled_material.get(), compiled.transaction.get());
    const bool uniformThinWalled = thin_walled_expr &&
        IsUniformExpression(thin_walled_expr.get(), compiled.compiled_material.get(), compiled.transaction.get());

    // Displacement other than the constant zero.
    bool hasDisplacement = false;
    {
        mi::base::Handle<const mi::neuraylib::IExpression> displacement(
            compiled.compiled_material->lookup_sub_expression("geometry.displacement"));
        hasDisplacement = bool(displacement);
        if (displacement && displacement->get_kind() == mi::neuraylib::IExpression::EK_CONSTANT) {
            mi::base::Handle<const mi::neuraylib::IExpression_constant> constant(
                displacement->get_interface<mi::neuraylib::IExpression_constant>());
            mi::base::Handle<const mi::neuraylib::IValue_compound> value(
                constant->get_value<mi::neuraylib::IValue_compound>());
            bool zero = bool(value);
            for (mi::Size i = 0; value && i < value->get_size(); ++i) {
                mi::base::Handle<const mi::neuraylib::IValue_float> component(
                    value->get_value<mi::neuraylib::IValue_float>(i));
                zero = zero && component && component->get_value() == 0.0f;
            }
            hasDisplacement = !zero;
        }
    }

    // Emission that is the same everywhere: emissive triangles become lights.
    mi::base::Handle<const mi::neuraylib::IExpression> emissionIntensity(
        compiled.compiled_material->lookup_sub_expression("surface.emission.intensity"));
    mi::base::Handle<const mi::neuraylib::IExpression> emissionEdf(
        compiled.compiled_material->lookup_sub_expression("surface.emission.emission"));
    mi::base::Handle<const mi::neuraylib::IExpression> emissionMode(
        compiled.compiled_material->lookup_sub_expression("surface.emission.mode"));
    bool directionalEmission = false;
    const bool uniformEmission = emissionIntensity && emissionEdf &&
        IsUniformExpression(emissionIntensity.get(), compiled.compiled_material.get(), compiled.transaction.get()) &&
        IsUniformDiffuseEdf(emissionEdf.get(), compiled.compiled_material.get(), compiled.transaction.get(),
                            &directionalEmission) &&
        (!emissionMode || IsUniformExpression(emissionMode.get(), compiled.compiled_material.get(),
                                              compiled.transaction.get()));
    const bool emissionZero = EmissionIsZero(compiled.compiled_material.get(), "surface");
    bool thinWalledNever = false;
    if (thin_walled_expr && thin_walled_expr->get_kind() == mi::neuraylib::IExpression::EK_CONSTANT)
        thinWalledNever = !binding->is_thin_walled;
    const bool backfaceEmission = !thinWalledNever && !EmissionIsZero(compiled.compiled_material.get(), "backface");
    // Reflection only, on both sides when the material may be thin-walled.
    mi::base::Handle<const mi::neuraylib::IExpression> surfaceScattering(
        compiled.compiled_material->lookup_sub_expression("surface.scattering"));
    mi::base::Handle<const mi::neuraylib::IExpression> backfaceScattering(
        compiled.compiled_material->lookup_sub_expression("backface.scattering"));
    // A hair BSDF other than the empty hair_bsdf(): curve hits scatter with it.
    bool hasHair = false;
    {
        mi::base::Handle<const mi::neuraylib::IExpression> hair(
            compiled.compiled_material->lookup_sub_expression("hair"));
        hasHair = bool(hair);
        if (hair && hair->get_kind() == mi::neuraylib::IExpression::EK_CONSTANT) {
            mi::base::Handle<const mi::neuraylib::IExpression_constant> constant(
                hair->get_interface<mi::neuraylib::IExpression_constant>());
            mi::base::Handle<const mi::neuraylib::IValue> value(constant->get_value());
            hasHair = value && value->get_kind() != mi::neuraylib::IValue::VK_INVALID_DF;
        }
    }
    const bool reflectionOnly = !hasHair && surfaceScattering &&
        IsReflectionOnlyBsdf(surfaceScattering.get(), compiled.compiled_material.get(), compiled.transaction.get()) &&
        (thinWalledNever || !backfaceScattering ||
         IsReflectionOnlyBsdf(backfaceScattering.get(), compiled.compiled_material.get(), compiled.transaction.get()));
    // Scattering that does not vary over the surface (both sides when the
    // material may be thin-walled, and the IOR): the load-time probes of one
    // shading point (MDLMaterial::evaluateTransmission) hold everywhere.
    mi::base::Handle<const mi::neuraylib::IExpression> iorExpr(
        compiled.compiled_material->lookup_sub_expression("ior"));
    const bool uniformScattering = surfaceScattering &&
        IsUniformScattering(surfaceScattering.get(), compiled.compiled_material.get(), compiled.transaction.get()) &&
        (thinWalledNever || !backfaceScattering ||
         IsUniformScattering(backfaceScattering.get(), compiled.compiled_material.get(), compiled.transaction.get())) &&
        (!iorExpr || IsUniformExpression(iorExpr.get(), compiled.compiled_material.get(), compiled.transaction.get()));
    const auto* classMaterial = compiled.compiled_material.get();
    const bool backfaceEmissionMatchesSurface =
        classMaterial->get_slot_hash(mi::neuraylib::SLOT_BACKFACE_EMISSION_EDF_EMISSION) ==
            classMaterial->get_slot_hash(mi::neuraylib::SLOT_SURFACE_EMISSION_EDF_EMISSION) &&
        classMaterial->get_slot_hash(mi::neuraylib::SLOT_BACKFACE_EMISSION_INTENSITY) ==
            classMaterial->get_slot_hash(mi::neuraylib::SLOT_SURFACE_EMISSION_INTENSITY) &&
        classMaterial->get_slot_hash(mi::neuraylib::SLOT_BACKFACE_EMISSION_MODE) ==
            classMaterial->get_slot_hash(mi::neuraylib::SLOT_SURFACE_EMISSION_MODE);

    const std::string classHash = ClassProgramHash(compiled.compiled_material.get(), m_ctx.get_factory(),
                                                   compiled.transaction.get()) +
        prism::material::TextureSpacesClassSuffix(compiled.texture_spaces);
    const std::string materialHash = std::format("{}:{}", static_cast<const void*>(&m_ctx), classHash) +
        ":native-deriv-textures-v3:mdl-" MI_NEURAYLIB_PRODUCT_VERSION_STRING
        ":callables-init-bsdf-edf-cutout-thin-volume-displacement-cutoutinit-v5:spaces-1:results-128" +
        std::string(hasHair ? ":hair" : "");
    if (VerboseMdl())
        std::cout << "  class cache key: " << materialHash
                  << " reusable=" << compiled.allowTargetCodeReuse << "\n";
    // The class hash covers folded constants too, so it identifies the code
    // of classes the native cache does not keep (allowTargetCodeReuse).
    program->class_key = classHash;
    // GPU devices translate the class for their shading language beside its
    // native code generation below (both read the class in this transaction,
    // which the SDK allows from several threads); every return of this
    // function waits for it, so the transaction outlives it, and so does the
    // store of the class below.
    std::optional<ClassObserverCall> observed;
    if (auto observer = CurrentClassObserver())
        observed.emplace([observer, this, &classHash, &compiled] {
            (*observer)(m_ctx, classHash, compiled.transaction.get(), compiled.compiled_material.get(),
                        m_programEvents);
        }, ClassObserverBesideJit());
    ResourceRequirements requirements;
    mi::base::Handle<mi::neuraylib::IValue_factory> values(
        m_ctx.get_factory()->create_value_factory(compiled.transaction.get()));
    for (mi::Size i=0; i<compiled.compiled_material->get_parameter_count(); ++i) {
        mi::base::Handle<const mi::neuraylib::IValue> value(
            compiled.compiled_material->get_argument(i));
        CaptureResources(value.get(), values.get(), requirements);
    }
    {
        mi::base::Handle<mi::neuraylib::IType_factory> types(
            m_ctx.get_factory()->create_type_factory(compiled.transaction.get()));
        program->parameters.reserve(compiled.compiled_material->get_parameter_count());
        for(mi::Size i=0;i<compiled.compiled_material->get_parameter_count();++i) {
            const char* name=compiled.compiled_material->get_parameter_name(i);
            mi::base::Handle<const mi::neuraylib::IValue> value(
                compiled.compiled_material->get_argument(i));
            mi::base::Handle<const mi::neuraylib::IType> type(value?value->get_type():nullptr);
            mi::base::Handle<const mi::IString> typeName(
                types&&type?types->get_mdl_type_name(type.get()):nullptr);
            program->parameters.push_back({name?name:"",typeName?typeName->get_c_str():""});
        }
    }
    const std::string capabilityKey = materialHash + requirements.capabilities;
    const std::string& mode = m_resourceMode;
    if (mode != "auto" && mode != "custom" && mode != "builtin") {
        result.error_message = "PRISM_MDL_RESOURCE_MODE must be auto, custom, or builtin";
        return result;
    }
    bool builtin = mode == "builtin";
    NativeTextureRuntime::ArgumentResourcePreflight preflight;
    std::string argumentResourceFailure;
    if (!builtin && requirements.unsupported.empty()) {
        for (const auto& resource : requirements.arguments) {
            if (!NativeTextureRuntime::PreflightArgumentResource(
                    resource.get(), compiled.transaction.get(), preflight,
                    &argumentResourceFailure))
                break;
        }
        if (!argumentResourceFailure.empty() && mode == "custom") {
            result.textureFallbackReason = argumentResourceFailure;
            result.error_message = "forced custom runtime unsupported: " + argumentResourceFailure;
            return result;
        }
    }
    std::string cacheKey;
    std::optional<TargetCode> cachedTarget;
    ProgramJobOwner jobOwner;
    jobOwner.result = &result;
    for (;;) {
        std::unique_lock lock(gTargetCodeCacheMutex);
        auto capability = gCapabilities.find(capabilityKey);
        if (mode == "auto") {
            result.textureFallbackReason = !requirements.unsupported.empty()
                ? requirements.unsupported : capability != gCapabilities.end()
                ? capability->second : argumentResourceFailure;
            builtin = !result.textureFallbackReason.empty();
        }
        cacheKey = materialHash + (builtin ? ":builtin:" + requirements.signature
                                           : ":custom:" + requirements.capabilities +
                                             (mode=="custom" ? ":"+requirements.signature : ""));
        if (!compiled.allowTargetCodeReuse) break;
        auto found = gTargetCodeCache.find(cacheKey);
        if (found != gTargetCodeCache.end()) { cachedTarget = found->second; break; }
        auto pending = gProgramJobs.find(cacheKey);
        if (pending == gProgramJobs.end()) {
            jobOwner.key = cacheKey;
            jobOwner.job = std::make_shared<ProgramJob>();
            jobOwner.job->binding_signature=requirements.signature;
            gProgramJobs.emplace(cacheKey, jobOwner.job);
            break;
        }
        auto job = pending->second;
        const auto start = std::chrono::steady_clock::now();
        ProgramWaitHook* const hook = tProgramWaitHook;
        if (hook) hook->waiting();
        job->ready.wait(lock, [&] { return job->done; });
        if (hook) {
            lock.unlock();
            hook->resumed();
            lock.lock();
        }
        result.programWaitSeconds += std::chrono::duration<double>(
            std::chrono::steady_clock::now() - start).count();
        if (!job->failure.empty() && job->binding_signature==requirements.signature) {
            result.error_message = job->failure; return result;
        }
    }
    backend->set_option("use_builtin_resource_handler", builtin ? "on" : "off");
    if(cachedTarget) {
            TargetCode reused = std::move(*cachedTarget);
            auto reusedBinding = std::make_shared<MaterialBinding>();
            reusedBinding->program = reused.program;
            reusedBinding->constant_cutout_opacity = binding->constant_cutout_opacity;
            reusedBinding->is_thin_walled = binding->is_thin_walled;
            std::shared_ptr<NativeTextureRuntime> mutableRuntime;
            if (reused.program->resource_interface != requirements.capabilities) {
                // Defensive guard for cache entries produced by an older or
                // colliding resource interface. The key normally prevents it.
                result.cacheReuseRejected = true;
                cachedTarget.reset();
            } else {
                if (reused.program->resource_prefix)
                    mutableRuntime = reused.program->resource_prefix->clone();
                reusedBinding->texture_runtime = mutableRuntime;
            }
            if (!cachedTarget) {
                // Continue below and publish a program with the exact current
                // resource prefix rather than binding against a mismatched ABI.
            } else {
            reused.binding = reusedBinding;
            reused.translationCalls = reused.fallbackTranslations = 0;
            // Each argument block gets its own immutable extension of the
            // cached target's resource table. Published materials therefore
            // share code without sharing mutable texture-index state.
            if (VerboseMdl()) std::cout << "  class target-code cache hit\n";
            reused.cacheHit = true;
            reused.nativeJitSeconds = 0.0;
            reused.programWaitSeconds = result.programWaitSeconds;
            reusedBinding->argument_block.reset();
            if (reused.program->target_code->get_argument_block_count() > 0) {
                mi::base::Handle<KnownResourceCallback> resources(
                    new KnownResourceCallback(reused.program->target_code.get(),
                                              compiled.transaction.get(),mutableRuntime));
                mi::base::Handle<const mi::neuraylib::ITarget_argument_block> sdkBlock(
                    reused.program->target_code->create_argument_block(
                        0, compiled.compiled_material.get(), resources.get()));
                if (!sdkBlock || resources->failed()) {
                    // Resource-valued arguments need a resource callback. Fall
                    // through and generate self-contained target code for them.
                    result.cacheReuseRejected = true;
                    if (VerboseMdl()) std::cout << "  argument-block creation failed; regenerating\n";
                } else {
                    reusedBinding->argument_block = mi::base::Handle<
                        const mi::neuraylib::ITarget_argument_block>(
                            new OwnedArgumentBlock(sdkBlock.get()));
                    sdkBlock.reset();
                    return reused;
                }
            } else {
                return reused;
            }
            }
    }

    // ================================================================
    // Create link unit and add material sub-expressions
    // ================================================================
    if (VerboseMdl()) std::cout << "\n--- Creating the link unit ---\n";

    mi::base::Handle<mi::neuraylib::ILink_unit> link_unit(
        backend->create_link_unit(compiled.transaction.get(), context.get()));

    if (!link_unit) {
        result.error_message = "Failed to create link unit";
        print_context_messages(context.get());
        return result;
    }

    // Build the list of sub-expressions to compile.
    // Using single-init mode ("init" as first entry) so the init function
    // pre-computes shared values used by all subsequent functions.
    std::vector<mi::neuraylib::Target_function_description> descs;

    // Index 0: init (enables single-init mode)
    descs.push_back(mi::neuraylib::Target_function_description("init"));

    // Index 1: surface BSDF
    descs.push_back(mi::neuraylib::Target_function_description("surface.scattering"));

    // Index 2: surface EDF
    descs.push_back(mi::neuraylib::Target_function_description("surface.emission.emission"));

    // Index 3: surface emission intensity
    descs.push_back(mi::neuraylib::Target_function_description("surface.emission.intensity"));

    // Index 4: geometry.cutout_opacity
    descs.push_back(mi::neuraylib::Target_function_description("geometry.cutout_opacity"));

    // Index 5: thin_walled
    descs.push_back(mi::neuraylib::Target_function_description("thin_walled"));

    // Index 6, 7: the volume coefficients (subsurface scattering, absorbing
    // transmission); 8: the phase function's anisotropy, when addressable.
    descs.push_back(mi::neuraylib::Target_function_description("volume.absorption_coefficient"));
    descs.push_back(mi::neuraylib::Target_function_description("volume.scattering_coefficient"));
    size_t volume_anisotropy_idx = 0;
    const std::string biasPath = DirectionalBiasPath(compiled.compiled_material.get());
    if (!biasPath.empty()) {
        volume_anisotropy_idx = descs.size();
        descs.push_back(mi::neuraylib::Target_function_description(biasPath.c_str()));
    }
    const PhaseFunction phase = PhaseFunctionOf(compiled.compiled_material.get());
    size_t phase_second_idx = 0;
    size_t phase_weight_idx[2][2] = {};
    if (!phase.components[1].value.empty()) {
        phase_second_idx = descs.size();
        descs.push_back(mi::neuraylib::Target_function_description(phase.components[1].value.c_str()));
        for (size_t c = 0; c < 2; ++c)
            for (size_t w = 0; w < phase.components[c].weights.size(); ++w) {
                phase_weight_idx[c][w] = descs.size();
                descs.push_back(mi::neuraylib::Target_function_description(phase.components[c].weights[w].c_str()));
            }
    }
    // The refraction IOR (nested dielectrics: the IOR of the medium a path is in).
    const size_t ior_idx = descs.size();
    descs.push_back(mi::neuraylib::Target_function_description("ior"));

    // Then geometry.displacement.
    const size_t displacement_idx = descs.size();
    descs.push_back(mi::neuraylib::Target_function_description("geometry.displacement"));

    // Conditionally add backface expressions if the material is thin-walled
    // Class arguments may change thin_walled without changing the compiled
    // class hash. Generate both sides and select at runtime per argument block.
    bool has_backface = true;
    size_t backface_bsdf_idx = 0;
    size_t backface_edf_idx = 0;
    size_t backface_emission_intensity_idx = 0;
    // A thin wall with the same shader on both sides (DocumentLoader's
    // thin-walled repair) scatters its backface with the surface's function
    // rather than a second copy of the same code.
    const bool backfaceScatteringIsSurface =
        classMaterial->get_slot_hash(mi::neuraylib::SLOT_BACKFACE_SCATTERING) ==
        classMaterial->get_slot_hash(mi::neuraylib::SLOT_SURFACE_SCATTERING);

    if (has_backface) {
        if (backfaceScatteringIsSurface) {
            backface_bsdf_idx = 1;
        } else {
            backface_bsdf_idx = descs.size();
            descs.push_back(mi::neuraylib::Target_function_description("backface.scattering"));
        }

        backface_edf_idx = descs.size();
        descs.push_back(mi::neuraylib::Target_function_description("backface.emission.emission"));

        backface_emission_intensity_idx = descs.size();
        descs.push_back(mi::neuraylib::Target_function_description("backface.emission.intensity"));
    }

    // The hair BSDF (curve hits), last, so programs without one keep their functions.
    size_t hair_idx = 0;
    if (hasHair) {
        hair_idx = descs.size();
        descs.push_back(mi::neuraylib::Target_function_description("hair"));
    }

    if (VerboseMdl()) std::cout << std::format("  Registering {} sub-expressions with link unit\n", descs.size());

    // A cutout that varies over the surface gets its own init and function
    // (MaterialFunctions::cutout_init_function_index), added as a second
    // group of the same material: a second single-init group computes only
    // what its functions read.
    const bool cutoutGroup = cutoutExpr && !binding->constant_cutout_opacity && !uniformCutout;
    std::vector<mi::neuraylib::Target_function_description> cutoutDescs;
    if (cutoutGroup) {
        cutoutDescs.push_back(mi::neuraylib::Target_function_description("init", "prism_cutout_init"));
        cutoutDescs.push_back(mi::neuraylib::Target_function_description("geometry.cutout_opacity",
                                                                         "prism_cutout_opacity"));
    }
    auto addMaterial = [&](mi::neuraylib::ILink_unit* unit) -> mi::Sint32 {
        const mi::Sint32 added = unit->add_material(compiled.compiled_material.get(), descs.data(), descs.size(),
                                                    context.get());
        if (added != 0 || cutoutDescs.empty()) return added;
        // Without it the shared init serves the cutout, as before.
        if (unit->add_material(compiled.compiled_material.get(), cutoutDescs.data(), cutoutDescs.size(),
                               context.get()) != 0) {
            if (VerboseMdl()) print_context_messages(context.get());
            cutoutDescs.clear();
            program->functions.cutout_init_function_index = ~mi::Size(0);
            program->functions.cutout_only_function_index = ~mi::Size(0);
        }
        return 0;
    };

    // Add the compiled material with all sub-expressions to the link unit
    mi::Sint32 add_result = addMaterial(link_unit.get());

    if (add_result != 0) {
        result.error_message = std::format("add_material failed (code: {})", add_result);
        print_context_messages(context.get());

        // Print per-function return codes for debugging
        for (size_t i = 0; i < descs.size(); ++i) {
            if (descs[i].return_code != 0) {
                std::cerr << std::format("  desc[{}] '{}': return_code = {}\n",
                    i, descs[i].path, descs[i].return_code);
            }
        }
        return result;
    }

    // Store the function indices from the descs array
    program->functions.init_function_index = descs[0].function_index;
    program->functions.surface_bsdf_function_index = descs[1].function_index;
    program->functions.surface_edf_function_index = descs[2].function_index;
    program->functions.surface_emission_intensity_function_index = descs[3].function_index;
    program->functions.cutout_opacity_function_index = descs[4].function_index;
    program->functions.thin_walled_function_index = descs[5].function_index;
    program->functions.volume_absorption_function_index = descs[6].function_index;
    program->functions.volume_scattering_function_index = descs[7].function_index;
    if (volume_anisotropy_idx)
        program->functions.volume_anisotropy_function_index = descs[volume_anisotropy_idx].function_index;
    program->volume_notes = VolumePhaseWarnings(compiled.compiled_material.get());
    program->functions.phase_kind = phase.kind;
    if (phase_second_idx) program->functions.phase_second_function_index = descs[phase_second_idx].function_index;
    for (size_t c = 0; c < 2; ++c)
        for (size_t w = 0; w < 2; ++w) {
            if (!phase_weight_idx[c][w]) continue;
            program->functions.phase_weight_function_index[c][w] = descs[phase_weight_idx[c][w]].function_index;
            program->functions.phase_weight_color[c][w] = phase.components[c].colorWeights[w];
        }
    program->functions.ior_function_index = descs[ior_idx].function_index;
    program->functions.displacement_function_index = descs[displacement_idx].function_index;

    if (!cutoutDescs.empty()) {
        program->functions.cutout_init_function_index = cutoutDescs[0].function_index;
        program->functions.cutout_only_function_index = cutoutDescs[1].function_index;
    }

    if (has_backface) {
        program->functions.backface_bsdf_function_index = descs[backface_bsdf_idx].function_index;
        program->functions.backface_edf_function_index = descs[backface_edf_idx].function_index;
        program->functions.backface_emission_intensity_function_index =
            descs[backface_emission_intensity_idx].function_index;
    }
    if (hair_idx) program->functions.hair_bsdf_function_index = descs[hair_idx].function_index;

    if (VerboseMdl()) std::cout << "[OK] All sub-expressions added to link unit\n";

    // Print function indices
    if (VerboseMdl()) {
        std::cout << "  Function indices:\n";
        std::cout << std::format("    init:                  {}\n", static_cast<size_t>(program->functions.init_function_index));
        std::cout << std::format("    surface.scattering:    {}\n", static_cast<size_t>(program->functions.surface_bsdf_function_index));
        std::cout << std::format("    surface.emission:      {}\n", static_cast<size_t>(program->functions.surface_edf_function_index));
        std::cout << std::format("    emission intensity:    {}\n", static_cast<size_t>(program->functions.surface_emission_intensity_function_index));
        std::cout << std::format("    cutout_opacity:        {}\n", static_cast<size_t>(program->functions.cutout_opacity_function_index));
        std::cout << std::format("    thin_walled:           {}\n", static_cast<size_t>(program->functions.thin_walled_function_index));
    }

    // ================================================================
    // Translate link unit to native target code
    // ================================================================
    if (VerboseMdl()) std::cout << "\n--- Generating native code ---\n";

    context->clear_messages();
    const auto nativeJitStart = std::chrono::steady_clock::now();
    ++result.translationCalls;
    if (builtin) ++result.fallbackTranslations;
    program->target_code = mi::base::Handle<const mi::neuraylib::ITarget_code>(
        backend->translate_link_unit(link_unit.get(), context.get()));
    result.nativeJitSeconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - nativeJitStart).count();

    if (!program->target_code) {
        result.error_message = "translate_link_unit failed";
        print_context_messages(context.get());
        return result;
    }

    // Translation is complete. Release the link unit before resolving target
    // resources through the same transaction; the native backend may retain
    // its transaction/database lock for the link unit lifetime.
    link_unit.reset();

    std::shared_ptr<NativeTextureRuntime> mutableRuntime;
    if (!builtin) try {
        mutableRuntime = NativeTextureRuntime::Create(
            program->target_code.get(), compiled.transaction.get(),
            &result.textureFallbackReason);
        binding->texture_runtime = mutableRuntime;
    } catch (std::exception const &error) {
        binding->texture_runtime.reset();
        result.textureFallbackReason=error.what();
    }
    if (!builtin && !binding->texture_runtime) {
        if (mode == "custom") {
            result.error_message = "forced custom runtime unsupported: " + result.textureFallbackReason;
            return result;
        }
        {
            std::lock_guard lock(gTargetCodeCacheMutex);
            if (IsProgramCapabilityFailure(result.textureFallbackReason))
                gCapabilities[capabilityKey] = result.textureFallbackReason;
        }
        cacheKey = materialHash + ":builtin:" + requirements.signature;
        std::cerr << "PrismRT: MDL target uses SDK texture fallback: "
                  << result.textureFallbackReason << '\n';
        // Unsupported resources retain SDK behavior as one coherent target;
        // custom and built-in resource handling cannot be mixed per lookup.
        backend->set_option("use_builtin_resource_handler", "on");
        link_unit = mi::base::Handle<mi::neuraylib::ILink_unit>(
            backend->create_link_unit(compiled.transaction.get(), context.get()));
        if (!link_unit || addMaterial(link_unit.get()) != 0) {
            result.error_message = "builtin-resource fallback link unit failed";
            return result;
        }
        const auto fallbackStart=std::chrono::steady_clock::now();
        ++result.translationCalls;
        ++result.fallbackTranslations;
        program->target_code = mi::base::Handle<const mi::neuraylib::ITarget_code>(
            backend->translate_link_unit(link_unit.get(), context.get()));
        result.nativeJitSeconds+=std::chrono::duration<double>(
            std::chrono::steady_clock::now()-fallbackStart).count();
        if (!program->target_code) {
            result.error_message = "builtin-resource fallback translation failed";
            return result;
        }
    }

    link_unit.reset();
    if (program->target_code->get_argument_block_count() > 0) {
        binding->argument_block = mi::base::Handle<const mi::neuraylib::ITarget_argument_block>(
            program->target_code->get_argument_block(0));
        mi::base::Handle<mi::neuraylib::ITarget_value_layout const> layout(
            program->target_code->get_argument_block_layout(0));
        program->arguments = MakeArgumentLayout(layout.get(), program->parameters);
    }
    // The cutout group's functions read the material's arguments through the
    // argument block of its first group (the only one a binding creates): it
    // must be the same block or an identical one.
    if (program->functions.cutout_only_function_index != ~mi::Size(0) &&
        !SameArgumentBlocks(program->target_code.get(), descs, cutoutDescs)) {
        if (VerboseMdl()) std::cout << "  cutout group: argument blocks differ; using the shared init\n";
        program->functions.cutout_init_function_index = ~mi::Size(0);
        program->functions.cutout_only_function_index = ~mi::Size(0);
    }
    if (VerboseMdl() && !cutoutDescs.empty())
        std::cout << std::format("  cutout group: init {} cutout {} (argument blocks {} and {}, {} in all)\n",
            static_cast<size_t>(program->functions.cutout_init_function_index),
            static_cast<size_t>(program->functions.cutout_only_function_index),
            static_cast<size_t>(descs[4].argument_block_index), static_cast<size_t>(cutoutDescs[1].argument_block_index),
            static_cast<size_t>(program->target_code->get_argument_block_count()));

    if (context->get_messages_count() > 0) {
        if (VerboseMdl()) std::cout << "  Messages from translate_link_unit:\n";
        print_context_messages(context.get());
    }

    if (VerboseMdl()) std::cout << "[OK] Native code generated\n";

    // Print target code info
    if (VerboseMdl()) {
        std::cout << std::format("  Code size:       {} bytes\n", static_cast<size_t>(program->target_code->get_code_size()));
        std::cout << std::format("  Callable functions: {}\n", static_cast<size_t>(program->target_code->get_callable_function_count()));
        std::cout << std::format("  Textures:        {}\n", static_cast<size_t>(program->target_code->get_texture_count()));
        std::cout << std::format("  RO data segments: {}\n", static_cast<size_t>(program->target_code->get_ro_data_segment_count()));
    }

    // List all callable functions
    for (mi::Size i = 0; i < program->target_code->get_callable_function_count(); ++i) {
        if (VerboseMdl()) std::cout << std::format("    function[{}]: {}\n",
            static_cast<size_t>(i), program->target_code->get_callable_function(i));
    }

    // Get read-only data segment if available
    if (program->target_code->get_ro_data_segment_count() > 0) {
        program->ro_data_segment = program->target_code->get_ro_data_segment_data(0);
        program->ro_data_segment_size = program->target_code->get_ro_data_segment_size(0);
        if (VerboseMdl()) std::cout << std::format("  RO data segment 0: {} bytes\n", static_cast<size_t>(program->ro_data_segment_size));
    }

    // List textures used by the material
    if (program->target_code->get_texture_count() > 1) {
        if (VerboseMdl()) std::cout << "  Textures used:\n";
        // Index 0 is always the invalid texture, start from 1
        for (mi::Size i = 1; i < program->target_code->get_texture_count(); ++i) {
            if (VerboseMdl()) std::cout << std::format("    texture[{}]: {}\n",
                static_cast<size_t>(i), program->target_code->get_texture(i));
        }
    }

    program->resource_prefix = binding->texture_runtime;
    program->resource_interface = requirements.capabilities;
    {
        // Store the class for GPU devices. The caller releases its handle and
        // commits right after target generation, so it is not used again.
        // The store ends every use of the class's handle, the observer's
        // included (it may still be reading the class): wait for it first.
        if (observed) observed->wait();
        static std::atomic<uint64_t> storedClasses{0};
        std::string name = std::format("prism::gpu_class::{}", ++storedClasses);
        if (compiled.transaction->store(const_cast<mi::neuraylib::ICompiled_material*>(
                compiled.compiled_material.get()), name.c_str()) == 0)
            program->compiled_material_name = std::move(name);
    }
    program->uniform_cutout = uniformCutout;
    program->uniform_thin_walled = uniformThinWalled;
    program->uniform_emission = uniformEmission;
    program->directional_emission = uniformEmission && directionalEmission;
    program->reflection_only = reflectionOnly;
    program->uniform_scattering = uniformScattering;
    program->sets_normals = setsNormals;
    program->dispersive = NativeTextureRuntime::DispersionWavelengthId(program->target_code.get()) != 0;
    program->texture_spaces = compiled.texture_spaces;
    program->uses_transforms =
        (program->target_code->get_render_state_usage() & mi::neuraylib::ITarget_code::SU_TRANSFORMS) != 0;
    for (auto const* group : {&descs, &cutoutDescs}) {
        if (group->empty()) continue;
        auto& functions = program->function_groups.emplace_back();
        for (auto const& description : *group)
            functions.emplace_back(description.path ? description.path : "",
                                   description.base_fname ? description.base_fname : "");
    }
    program->emission_zero = emissionZero;
    program->backface_emission = backfaceEmission;
    program->backface_emission_matches_surface = backfaceEmissionMatchesSurface;
    program->has_displacement = hasDisplacement;
    {
        // MDLMaterial::evaluateUniformEmission classifies a program whose emission is
        // not provably uniform as varying: note it now, long before its materials
        // exist, so a device can prepare for textured emitters (varying_emitter_signal.h).
        auto const& f = program->functions;
        const bool surfaceEmits = !emissionZero && f.surface_edf_function_index != ~mi::Size(0);
        const bool backEmits = backfaceEmission && f.backface_edf_function_index != ~mi::Size(0);
        if (m_varyingEmitters && ((surfaceEmits && !uniformEmission) || (!surfaceEmits && backEmits)))
            m_varyingEmitters->Note();
    }
    program->builtin_resources = !binding->texture_runtime;
    program->identity = cacheKey;
    // The program count decides the GPU raygen's reorder mode (varying_emitter_signal.h).
    if (m_varyingEmitters) m_varyingEmitters->NoteProgram(cacheKey);
    result.success = true;
    {
        std::lock_guard<std::mutex> lock(gTargetCodeCacheMutex);
        if (compiled.allowTargetCodeReuse) {
            TargetCode cached = result;
            cached.binding.reset();
            cached.cacheReuseRejected = false;
            constexpr size_t maxCachedPrograms=128;
            if (gTargetCodeCache.size()>=maxCachedPrograms &&
                !gTargetCodeCache.contains(cacheKey))
                gTargetCodeCache.erase(gTargetCodeCache.begin());
            // TargetCode's argument block and texture handler refer into its
            // target code. Replacing an existing mapped value via assignment
            // releases members in declaration order (target code first),
            // violating that lifetime dependency. Erase uses destruction
            // order, then construct the replacement in an empty slot.
            gTargetCodeCache.erase(cacheKey);
            gTargetCodeCache.emplace(cacheKey,std::move(cached));
            if (VerboseMdl()) std::cout << "  cached class target code\n";
        }
    }
    return result;
}

namespace {

// HLSL generated for the same functions reads the state's object matrices
// only for transforms that may involve object space (a constant object space or
// a space chosen at run time), and its object id only where the code reads it.
bool TranslationReadsObjectSpace(CompiledProgram const& program)
{
    Context const* context = program.owner_identity;
    if (!context || program.compiled_material_name.empty() || program.function_groups.empty() ||
        prism::exit_guard::Exiting())
        return true;
    prism::ScopedCNumericLocale numericLocale;
    mi::base::Handle<mi::neuraylib::IMdl_backend_api> backendApi(
        context->get_neuray()->get_api_component<mi::neuraylib::IMdl_backend_api>());
    mi::base::Handle<mi::neuraylib::IMdl_backend> hlsl(
        backendApi ? backendApi->get_backend(mi::neuraylib::IMdl_backend_api::MB_HLSL) : nullptr);
    mi::base::Handle<mi::neuraylib::IMdl_execution_context> executionContext(
        context->get_factory()->create_execution_context());
    if (!hlsl || !executionContext) return true;
    hlsl->set_option("num_texture_spaces", std::to_string(prism::material::kMaxTextureSpaces).c_str());
    hlsl->set_option("num_texture_results", "128");
    hlsl->set_option("enable_auxiliary", "off");
    mi::base::Handle<mi::neuraylib::IScope> scope(context->get_database()->get_global_scope());
    mi::base::Handle<mi::neuraylib::ITransaction> transaction(scope->create_transaction());
    bool reads = true;
    {
        mi::base::Handle<const mi::neuraylib::ICompiled_material> compiled(
            transaction->access<mi::neuraylib::ICompiled_material>(program.compiled_material_name.c_str()));
        mi::base::Handle<mi::neuraylib::ILink_unit> unit(
            compiled ? hlsl->create_link_unit(transaction.get(), executionContext.get()) : nullptr);
        bool added = unit.is_valid_interface();
        for (auto const& group : program.function_groups) {
            if (!added) break;
            std::vector<mi::neuraylib::Target_function_description> functions;
            for (auto const& [path, name] : group)
                functions.emplace_back(path.c_str(), name.empty() ? nullptr : name.c_str());
            added = unit->add_material(compiled.get(), functions.data(), functions.size(),
                                       executionContext.get()) == 0;
        }
        if (added) {
            mi::base::Handle<const mi::neuraylib::ITarget_code> code(
                hlsl->translate_link_unit(unit.get(), executionContext.get()));
            if (code && code->get_code()) {
                const std::string_view text(code->get_code(), code->get_code_size());
                reads = text.find("world_to_object") != std::string_view::npos ||
                        text.find("object_to_world") != std::string_view::npos ||
                        text.find("object_id") != std::string_view::npos;
            }
        }
    }
    transaction->commit();
    return reads;
}

} // namespace

bool ReadsObjectSpace(CompiledProgram const& program)
{
    if (!program.uses_transforms) return false;
    std::call_once(program.object_space_once, [&] {
        const auto start = std::chrono::steady_clock::now();
        bool reads = true;
        try {
            reads = TranslationReadsObjectSpace(program);
        } catch (...) {
            reads = true;
        }
        program.object_space_reads = reads;
        if (prism::load_profile::Enabled())
            prism::load_profile::Mark("mdl.object_space_probe",
                std::format("reads={} ms={:.1f}", reads ? 1 : 0,
                            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() * 1e3));
    });
    return program.object_space_reads;
}

TargetCode BackendCompiler::bind_arguments(const TargetCode& prototype,
    const mi::neuraylib::IValue_list* overrides,
    mi::neuraylib::ITransaction* transaction)
{
    prism::ScopedCNumericLocale numericLocale;
    TargetCode result;
    if(!prototype.success || !prototype.program || !prototype.binding || !transaction ||
       prototype.program->owner_identity!=&m_ctx) {
        result.error_message="invalid prototype binding or transaction";return result;
    }
    result.program=prototype.program;
    result.textureFallbackReason=prototype.textureFallbackReason;
    auto binding=std::make_shared<MaterialBinding>();
    binding->program=prototype.program;
    binding->is_thin_walled=prototype.binding->is_thin_walled;
    binding->constant_cutout_opacity=prototype.binding->constant_cutout_opacity;
    if(!overrides || overrides->get_size()==0) {
        binding->argument_block=prototype.binding->argument_block;
        binding->texture_runtime=prototype.binding->texture_runtime;
        result.binding=std::move(binding);result.success=true;result.cacheHit=true;return result;
    }
    if(!prototype.binding->argument_block ||
       prototype.program->target_code->get_argument_block_count()==0) {
        result.error_message="prototype has no class argument block";return result;
    }
    mi::base::Handle<const mi::neuraylib::ITarget_value_layout> layout(
        prototype.program->target_code->get_argument_block_layout(0));
    if(!layout || layout->get_num_elements()!=prototype.program->parameters.size()) {
        result.error_message="prototype argument layout does not match published parameters";
        return result;
    }
    mi::base::Handle<OwnedArgumentBlock> block(
        new OwnedArgumentBlock(prototype.binding->argument_block.get()));
    std::shared_ptr<NativeTextureRuntime> mutableRuntime;
    if(prototype.binding->texture_runtime)
        mutableRuntime=prototype.binding->texture_runtime->clone();
    mi::base::Handle<KnownResourceCallback> resources(new KnownResourceCallback(
        prototype.program->target_code.get(),transaction,mutableRuntime));
    mi::base::Handle<mi::neuraylib::IType_factory> types(
        m_ctx.get_factory()->create_type_factory(transaction));
    for(mi::Size i=0;i<overrides->get_size();++i) {
        const char* name=overrides->get_name(i);
        mi::base::Handle<const mi::neuraylib::IValue> value(overrides->get_value(i));
        if(!name||!value){result.error_message="null argument override";return result;}
        auto found=std::find_if(prototype.program->parameters.begin(),
            prototype.program->parameters.end(),[&](auto const& p){return p.name==name;});
        if(found==prototype.program->parameters.end()) {
            result.error_message="unknown argument override: "+std::string(name);return result;
        }
        mi::base::Handle<const mi::neuraylib::IType> type(value->get_type());
        mi::base::Handle<const mi::IString> typeName(
            types&&type?types->get_mdl_type_name(type.get()):nullptr);
        if(!typeName || found->type_name!=typeName->get_c_str()) {
            result.error_message="argument override type mismatch: "+std::string(name);return result;
        }
        const mi::Size index=static_cast<mi::Size>(found-prototype.program->parameters.begin());
        if(layout->set_value(block->get_data(),value.get(),resources.get(),
                             layout->get_nested_state(index))!=0 || resources->failed()) {
            result.error_message="argument override cannot use prototype resource table: "+
                std::string(name);return result;
        }
    }
    binding->argument_block=std::move(block);
    binding->texture_runtime=std::move(mutableRuntime);
    result.binding=binding;
    result.success=true;result.cacheHit=true;return result;
}

} // namespace mdl
