// The class analysis of compiled MDL materials (src/material/mdl/class_programs.h)
// and the class observer's registration.

#include "backend_compiler.h"
#include "class_programs.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <cstring>
#include <iostream>
#include <limits>
#include <set>
#include <vector>
#include <cstdlib>
#include <mutex>
#include <string_view>
#include <optional>

namespace mdl {

namespace {
std::mutex gClassObserverMutex;
std::shared_ptr<const ClassObserver> gClassObserver;

thread_local int tClassObserverPauses = 0;

std::string UuidText(const mi::base::Uuid& hash)
{
    return std::format("{:08x}{:08x}{:08x}{:08x}",
        hash.m_id1, hash.m_id2, hash.m_id3, hash.m_id4);
}

// True if a type is or holds an EDF (edf, edf_component, arrays of them).
bool ContainsEdf(const mi::neuraylib::IType* type, int depth = 0)
{
    if (!type || depth > 16) return false;
    using T = mi::neuraylib::IType;
    mi::base::Handle<const T> skipped(type->skip_all_type_aliases());
    switch (skipped->get_kind()) {
    case T::TK_EDF:
        return true;
    case T::TK_ARRAY: {
        mi::base::Handle<const mi::neuraylib::IType_array> array(
            skipped->get_interface<mi::neuraylib::IType_array>());
        mi::base::Handle<const T> element(array->get_element_type());
        return ContainsEdf(element.get(), depth + 1);
    }
    case T::TK_STRUCT: {
        mi::base::Handle<const mi::neuraylib::IType_struct> structure(
            skipped->get_interface<mi::neuraylib::IType_struct>());
        for (mi::Size i = 0; i < structure->get_size(); ++i) {
            mi::base::Handle<const T> field(structure->get_field_type(i));
            if (ContainsEdf(field.get(), depth + 1)) return true;
        }
        return false;
    }
    default:
        return false;
    }
}

// True if a type is or holds a BSDF (bsdf, bsdf_component, arrays of them).
bool ContainsBsdf(const mi::neuraylib::IType* type, int depth = 0)
{
    if (!type || depth > 16) return false;
    using T = mi::neuraylib::IType;
    mi::base::Handle<const T> skipped(type->skip_all_type_aliases());
    switch (skipped->get_kind()) {
    case T::TK_BSDF:
        return true;
    case T::TK_ARRAY: {
        mi::base::Handle<const mi::neuraylib::IType_array> array(
            skipped->get_interface<mi::neuraylib::IType_array>());
        mi::base::Handle<const T> element(array->get_element_type());
        return ContainsBsdf(element.get(), depth + 1);
    }
    case T::TK_STRUCT: {
        mi::base::Handle<const mi::neuraylib::IType_struct> structure(
            skipped->get_interface<mi::neuraylib::IType_struct>());
        for (mi::Size i = 0; i < structure->get_size(); ++i) {
            mi::base::Handle<const T> field(structure->get_field_type(i));
            if (ContainsBsdf(field.get(), depth + 1)) return true;
        }
        return false;
    }
    default:
        return false;
    }
}

// A constant float or colour argument that is zero (a layer or mix component
// of weight zero never scatters, whatever its BSDF).
bool IsZeroWeight(const mi::neuraylib::IExpression* expression)
{
    if (!expression || expression->get_kind() != mi::neuraylib::IExpression::EK_CONSTANT) return false;
    mi::base::Handle<const mi::neuraylib::IExpression_constant> constant(
        expression->get_interface<mi::neuraylib::IExpression_constant>());
    mi::base::Handle<const mi::neuraylib::IValue> value(constant->get_value());
    if (!value) return false;
    if (mi::base::Handle<const mi::neuraylib::IValue_float> number(value->get_interface<mi::neuraylib::IValue_float>());
        number)
        return number->get_value() == 0.0f;
    if (mi::base::Handle<const mi::neuraylib::IValue_color> color(value->get_interface<mi::neuraylib::IValue_color>());
        color) {
        for (mi::Size i = 0; i < color->get_size(); ++i) {
            mi::base::Handle<const mi::neuraylib::IValue_float> c(color->get_value(i));
            if (!c || c->get_value() != 0.0f) return false;
        }
        return true;
    }
    return false;
}

// The definition name of a direct call at `path` ("" if none).
std::string CallDefinition(const mi::neuraylib::ICompiled_material* material, const std::string& path)
{
    mi::base::Handle<const mi::neuraylib::IExpression> expression(material->lookup_sub_expression(path.c_str()));
    if (!expression || expression->get_kind() != mi::neuraylib::IExpression::EK_DIRECT_CALL) return {};
    mi::base::Handle<const mi::neuraylib::IExpression_direct_call> call(
        expression->get_interface<mi::neuraylib::IExpression_direct_call>());
    const char* definition = call->get_definition();
    return definition ? definition : "";
}

// A float constant at `path`, if it is one.
std::optional<float> ConstantFloat(const mi::neuraylib::ICompiled_material* material, const std::string& path)
{
    mi::base::Handle<const mi::neuraylib::IExpression> expression(material->lookup_sub_expression(path.c_str()));
    if (!expression || expression->get_kind() != mi::neuraylib::IExpression::EK_CONSTANT) return std::nullopt;
    mi::base::Handle<const mi::neuraylib::IExpression_constant> constant(
        expression->get_interface<mi::neuraylib::IExpression_constant>());
    mi::base::Handle<const mi::neuraylib::IValue> value(constant->get_value());
    mi::base::Handle<const mi::neuraylib::IValue_float> number(
        value ? value->get_interface<mi::neuraylib::IValue_float>() : nullptr);
    if (!number) return std::nullopt;
    return number->get_value();
}

// True if a sub-expression is a constant whose components are all zero
// (colors), or a constant EDF (no EDF at all).
bool IsConstantZero(const mi::neuraylib::IExpression* expression)
{
    if (!expression) return true;
    if (expression->get_kind() != mi::neuraylib::IExpression::EK_CONSTANT) return false;
    mi::base::Handle<const mi::neuraylib::IExpression_constant> constant(
        expression->get_interface<mi::neuraylib::IExpression_constant>());
    mi::base::Handle<const mi::neuraylib::IValue> value(constant->get_value());
    mi::base::Handle<const mi::neuraylib::IValue_compound> compound(
        value ? value->get_interface<mi::neuraylib::IValue_compound>() : nullptr);
    if (!compound) return value && value->get_kind() == mi::neuraylib::IValue::VK_INVALID_DF;
    for (mi::Size i = 0; i < compound->get_size(); ++i) {
        mi::base::Handle<const mi::neuraylib::IValue_float> component(
            compound->get_value<mi::neuraylib::IValue_float>(i));
        if (!component || component->get_value() != 0.0f) return false;
    }
    return true;
}

}

namespace detail {

std::shared_ptr<const ClassObserver> CurrentClassObserver()
{
    if (tClassObserverPauses > 0) return nullptr;
    std::lock_guard lock(gClassObserverMutex);
    return gClassObserver;
}

std::string ClassProgramHash(
    const mi::neuraylib::ICompiled_material* material,
    mi::neuraylib::IMdl_factory* factory,
    mi::neuraylib::ITransaction* transaction)
{
    // The compiled class hash retains generated-module identity and excludes
    // argument values. Combine it with the exact ordered argument interface
    // used by the target block.
    std::string key = UuidText(material->get_hash());

    mi::base::Handle<mi::neuraylib::IType_factory> typeFactory(
        factory->create_type_factory(transaction));
    key += ":" + std::to_string(material->get_parameter_count());
    for (mi::Size i = 0; i < material->get_parameter_count(); ++i) {
        const char* name = material->get_parameter_name(i);
        mi::base::Handle<const mi::neuraylib::IValue> value(material->get_argument(i));
        mi::base::Handle<const mi::neuraylib::IType> type(
            value ? value->get_type() : nullptr);
        mi::base::Handle<const mi::IString> typeName(
            typeFactory && type ? typeFactory->get_mdl_type_name(type.get()) : nullptr);
        key += ":";
        key += name ? name : "";
        key += "=";
        key += typeName ? typeName->get_c_str() : "<unknown>";
    }
    return key;
}

// True if an expression of a compiled material depends only on its arguments:
// constants, parameters and calls of uniform functions (state and texture
// functions are varying, as are functions using them).
bool IsUniformExpression(const mi::neuraylib::IExpression* expression,
                         const mi::neuraylib::ICompiled_material* material,
                         mi::neuraylib::ITransaction* transaction, int depth)
{
    if (!expression || depth > 256) return false;
    using E = mi::neuraylib::IExpression;
    switch (expression->get_kind()) {
    case E::EK_CONSTANT:
    case E::EK_PARAMETER:
        return true;
    case E::EK_TEMPORARY: {
        mi::base::Handle<const mi::neuraylib::IExpression_temporary> temporary(
            expression->get_interface<mi::neuraylib::IExpression_temporary>());
        mi::base::Handle<const E> value(material->get_temporary(temporary->get_index()));
        return IsUniformExpression(value.get(), material, transaction, depth + 1);
    }
    case E::EK_DIRECT_CALL: {
        mi::base::Handle<const mi::neuraylib::IExpression_direct_call> call(
            expression->get_interface<mi::neuraylib::IExpression_direct_call>());
        mi::base::Handle<const mi::neuraylib::IFunction_definition> definition(
            transaction->access<mi::neuraylib::IFunction_definition>(call->get_definition()));
        if (!definition || !definition->is_uniform()) return false;
        mi::base::Handle<const mi::neuraylib::IExpression_list> arguments(call->get_arguments());
        for (mi::Size i = 0; arguments && i < arguments->get_size(); ++i) {
            mi::base::Handle<const E> argument(arguments->get_expression(i));
            if (!IsUniformExpression(argument.get(), material, transaction, depth + 1)) return false;
        }
        return true;
    }
    default:
        return false;
    }
}

// True if a BSDF expression of a compiled material scatters the same way at
// every shading point up to its frame: uniform expressions, and BSDF calls
// (elemental BSDFs, layers, mixes, modifiers and selections) whose arguments
// are such BSDFs or uniform values. The normal and tangent_u arguments of the
// BSDF calls are left out: they turn the lobes with the shading frame
// (state::normal(), normal maps) but never decide whether the BSDF
// transmits. A texture lookup or a state function anywhere else, such as in
// a weight or a tint, makes the scattering vary over the surface.
bool IsUniformScattering(const mi::neuraylib::IExpression* expression,
                         const mi::neuraylib::ICompiled_material* material,
                         mi::neuraylib::ITransaction* transaction, int depth)
{
    if (!expression || depth > 256) return false;
    using E = mi::neuraylib::IExpression;
    switch (expression->get_kind()) {
    case E::EK_CONSTANT:
    case E::EK_PARAMETER:
        return true;
    case E::EK_TEMPORARY: {
        mi::base::Handle<const mi::neuraylib::IExpression_temporary> temporary(
            expression->get_interface<mi::neuraylib::IExpression_temporary>());
        mi::base::Handle<const E> value(material->get_temporary(temporary->get_index()));
        return IsUniformScattering(value.get(), material, transaction, depth + 1);
    }
    case E::EK_DIRECT_CALL: {
        mi::base::Handle<const mi::neuraylib::IExpression_direct_call> call(
            expression->get_interface<mi::neuraylib::IExpression_direct_call>());
        mi::base::Handle<const mi::neuraylib::IFunction_definition> definition(
            transaction->access<mi::neuraylib::IFunction_definition>(call->get_definition()));
        mi::base::Handle<const mi::neuraylib::IType> type(expression->get_type());
        const bool bsdf = type && ContainsBsdf(type.get());
        if (!definition || (!bsdf && !definition->is_uniform())) return false;
        mi::base::Handle<const mi::neuraylib::IExpression_list> arguments(call->get_arguments());
        for (mi::Size i = 0; arguments && i < arguments->get_size(); ++i) {
            if (bsdf) {
                const char* name = arguments->get_name(i);
                if (name && (std::strcmp(name, "normal") == 0 || std::strcmp(name, "tangent_u") == 0)) continue;
            }
            mi::base::Handle<const E> argument(arguments->get_expression(i));
            if (!IsUniformScattering(argument.get(), material, transaction, depth + 1)) return false;
        }
        return true;
    }
    default:
        return false;
    }
}

// Whether the functions of a second group of a material read their
// arguments from the same argument block as the first group's, or from an
// identical one (same layout and bytes).
bool SameArgumentBlocks(const mi::neuraylib::ITarget_code* code,
                        std::vector<mi::neuraylib::Target_function_description> const& first,
                        std::vector<mi::neuraylib::Target_function_description> const& second)
{
    auto blockOf = [](std::vector<mi::neuraylib::Target_function_description> const& descs) {
        mi::Size block = ~mi::Size(0);
        for (auto const& desc : descs)
            if (desc.argument_block_index != ~mi::Size(0)) block = desc.argument_block_index;
        return block;
    };
    const mi::Size a = blockOf(first), b = blockOf(second);
    if (b == ~mi::Size(0) || a == b) return true;
    if (a == ~mi::Size(0) || a >= code->get_argument_block_count() || b >= code->get_argument_block_count())
        return false;
    mi::base::Handle<const mi::neuraylib::ITarget_argument_block> x(code->get_argument_block(a));
    mi::base::Handle<const mi::neuraylib::ITarget_argument_block> y(code->get_argument_block(b));
    return x && y && x->get_size() == y->get_size() &&
        (x->get_size() == 0 || std::memcmp(x->get_data(), y->get_data(), x->get_size()) == 0);
}

// A diffuse EDF with uniform arguments (or none at all): its radiance does
// not depend on the shading point or the direction. Mixes, tints and uniform
// selections of such EDFs qualify too: class compilation keeps them where
// folding the arguments reduces them to a single diffuse_edf. A
// directional_factor with uniform arguments sets *directional: the EDF is
// then isotropic only for arguments whose tints agree, which each binding
// checks by evaluating it.
bool IsUniformDiffuseEdf(const mi::neuraylib::IExpression* expression,
                         const mi::neuraylib::ICompiled_material* material,
                         mi::neuraylib::ITransaction* transaction, bool* directional,
                         int depth)
{
    if (!expression || depth > 256) return false;
    using E = mi::neuraylib::IExpression;
    using F = mi::neuraylib::IFunction_definition;
    switch (expression->get_kind()) {
    case E::EK_CONSTANT:
        return true; // no EDF
    case E::EK_TEMPORARY: {
        mi::base::Handle<const mi::neuraylib::IExpression_temporary> temporary(
            expression->get_interface<mi::neuraylib::IExpression_temporary>());
        mi::base::Handle<const E> value(material->get_temporary(temporary->get_index()));
        return IsUniformDiffuseEdf(value.get(), material, transaction, directional, depth + 1);
    }
    case E::EK_DIRECT_CALL: {
        mi::base::Handle<const mi::neuraylib::IExpression_direct_call> call(
            expression->get_interface<mi::neuraylib::IExpression_direct_call>());
        mi::base::Handle<const F> definition(
            transaction->access<F>(call->get_definition()));
        if (!definition) return false;
        switch (definition->get_semantic()) {
        case F::DS_INTRINSIC_DF_DIRECTIONAL_FACTOR:
            if (!directional) return false;
            *directional = true;
            break;
        case F::DS_INTRINSIC_DF_DIFFUSE_EDF:
        case F::DS_INTRINSIC_DF_NORMALIZED_MIX:
        case F::DS_INTRINSIC_DF_CLAMPED_MIX:
        case F::DS_INTRINSIC_DF_UNBOUNDED_MIX:
        case F::DS_INTRINSIC_DF_COLOR_NORMALIZED_MIX:
        case F::DS_INTRINSIC_DF_COLOR_CLAMPED_MIX:
        case F::DS_INTRINSIC_DF_COLOR_UNBOUNDED_MIX:
        case F::DS_INTRINSIC_DF_TINT:
        case F::DS_INTRINSIC_DAG_ARRAY_CONSTRUCTOR:
        case F::DS_ELEM_CONSTRUCTOR:
        case F::DS_TERNARY:
            break;
        default:
            return false;
        }
        // EDF-valued arguments must themselves qualify; the others (weights,
        // tints, exponents, the selector) must be uniform values.
        mi::base::Handle<const mi::neuraylib::IExpression_list> arguments(call->get_arguments());
        for (mi::Size i = 0; arguments && i < arguments->get_size(); ++i) {
            mi::base::Handle<const E> argument(arguments->get_expression(i));
            mi::base::Handle<const mi::neuraylib::IType> type(
                argument ? argument->get_type() : nullptr);
            if (!type) return false;
            if (ContainsEdf(type.get())
                    ? !IsUniformDiffuseEdf(argument.get(), material, transaction, directional, depth + 1)
                    : !IsUniformExpression(argument.get(), material, transaction, depth + 1))
                return false;
        }
        return true;
    }
    default:
        return false;
    }
}

// A BSDF that only reflects: every elemental BSDF in it is a reflection-only
// one or has the constant scatter mode df::scatter_reflect, and every layer,
// mix, modifier and selection combines such BSDFs (an invalid BSDF scatters
// nothing). Anything else, or a mode that is not a constant (a class
// parameter), may transmit. Dome sampling folds directions below the
// geometric surface into the hemisphere above it for such materials
// (prism:paths:domeFolding), so this must not answer true for a BSDF that can
// transmit. With `refraction`, specular and microfacet BSDFs may also transmit.
bool IsReflectionOnlyBsdf(const mi::neuraylib::IExpression* expression,
                          const mi::neuraylib::ICompiled_material* material,
                          mi::neuraylib::ITransaction* transaction, int depth, bool refraction)
{
    if (!expression || depth > 256) return false;
    using E = mi::neuraylib::IExpression;
    using F = mi::neuraylib::IFunction_definition;
    switch (expression->get_kind()) {
    case E::EK_CONSTANT:
        return true; // the invalid BSDF, or a value argument
    case E::EK_TEMPORARY: {
        mi::base::Handle<const mi::neuraylib::IExpression_temporary> temporary(
            expression->get_interface<mi::neuraylib::IExpression_temporary>());
        mi::base::Handle<const E> value(material->get_temporary(temporary->get_index()));
        return IsReflectionOnlyBsdf(value.get(), material, transaction, depth + 1, refraction);
    }
    case E::EK_DIRECT_CALL: {
        mi::base::Handle<const mi::neuraylib::IExpression_direct_call> call(
            expression->get_interface<mi::neuraylib::IExpression_direct_call>());
        mi::base::Handle<const F> definition(transaction->access<F>(call->get_definition()));
        if (!definition) return false;
        bool needsReflectMode = false;
        switch (definition->get_semantic()) {
        case F::DS_INTRINSIC_DF_DIFFUSE_REFLECTION_BSDF:
        case F::DS_INTRINSIC_DF_DUSTY_DIFFUSE_REFLECTION_BSDF:
        case F::DS_INTRINSIC_DF_BACKSCATTERING_GLOSSY_REFLECTION_BSDF:
        case F::DS_INTRINSIC_DF_SHEEN_BSDF:
        case F::DS_INTRINSIC_DF_MICROFLAKE_SHEEN_BSDF:
        case F::DS_INTRINSIC_DF_WARD_GEISLER_MORODER_BSDF:
            break;
        case F::DS_INTRINSIC_DF_SPECULAR_BSDF:
        case F::DS_INTRINSIC_DF_SIMPLE_GLOSSY_BSDF:
        case F::DS_INTRINSIC_DF_MICROFACET_BECKMANN_SMITH_BSDF:
        case F::DS_INTRINSIC_DF_MICROFACET_GGX_SMITH_BSDF:
        case F::DS_INTRINSIC_DF_MICROFACET_BECKMANN_VCAVITIES_BSDF:
        case F::DS_INTRINSIC_DF_MICROFACET_GGX_VCAVITIES_BSDF:
            needsReflectMode = !refraction;
            break;
        case F::DS_INTRINSIC_DF_MEASURED_BSDF:
            needsReflectMode = true;
            break;
        case F::DS_INTRINSIC_DF_TINT:
        case F::DS_INTRINSIC_DF_THIN_FILM:
        case F::DS_INTRINSIC_DF_DIRECTIONAL_FACTOR:
        case F::DS_INTRINSIC_DF_FRESNEL_FACTOR:
        case F::DS_INTRINSIC_DF_MEASURED_CURVE_FACTOR:
        case F::DS_INTRINSIC_DF_MEASURED_FACTOR:
        case F::DS_INTRINSIC_DF_COAT_ABSORPTION_FACTOR:
        case F::DS_INTRINSIC_DF_NORMALIZED_MIX:
        case F::DS_INTRINSIC_DF_CLAMPED_MIX:
        case F::DS_INTRINSIC_DF_UNBOUNDED_MIX:
        case F::DS_INTRINSIC_DF_COLOR_NORMALIZED_MIX:
        case F::DS_INTRINSIC_DF_COLOR_CLAMPED_MIX:
        case F::DS_INTRINSIC_DF_COLOR_UNBOUNDED_MIX:
        case F::DS_INTRINSIC_DF_WEIGHTED_LAYER:
        case F::DS_INTRINSIC_DF_COLOR_WEIGHTED_LAYER:
        case F::DS_INTRINSIC_DF_FRESNEL_LAYER:
        case F::DS_INTRINSIC_DF_COLOR_FRESNEL_LAYER:
        case F::DS_INTRINSIC_DF_CUSTOM_CURVE_LAYER:
        case F::DS_INTRINSIC_DF_COLOR_CUSTOM_CURVE_LAYER:
        case F::DS_INTRINSIC_DF_MEASURED_CURVE_LAYER:
        case F::DS_INTRINSIC_DF_COLOR_MEASURED_CURVE_LAYER:
        case F::DS_INTRINSIC_DAG_ARRAY_CONSTRUCTOR:
        case F::DS_ELEM_CONSTRUCTOR:
        case F::DS_TERNARY:
            break;
        default:
            return false;
        }
        mi::base::Handle<const mi::neuraylib::IExpression_list> arguments(call->get_arguments());
        // A layer, or a mix component, of constant weight zero: its BSDF never scatters.
        mi::base::Handle<const E> weight(arguments ? arguments->get_expression("weight") : nullptr);
        const bool zeroWeight = IsZeroWeight(weight.get());
        for (mi::Size i = 0; arguments && i < arguments->get_size(); ++i) {
            mi::base::Handle<const E> argument(arguments->get_expression(i));
            if (!argument) return false;
            mi::base::Handle<const mi::neuraylib::IType> type(argument->get_type());
            mi::base::Handle<const mi::neuraylib::IType> skipped(type ? type->skip_all_type_aliases() : nullptr);
            if (!skipped) return false;
            const char* name = arguments->get_name(i);
            if (zeroWeight && name &&
                (std::string_view(name) == "layer" || std::string_view(name) == "component"))
                continue;
            if (needsReflectMode && name && std::string_view(name) == "mode") {
                // df::scatter_mode: scatter_reflect is 0.
                if (argument->get_kind() != E::EK_CONSTANT) return false;
                mi::base::Handle<const mi::neuraylib::IExpression_constant> constant(
                    argument->get_interface<mi::neuraylib::IExpression_constant>());
                mi::base::Handle<const mi::neuraylib::IValue> value(constant->get_value());
                mi::base::Handle<const mi::neuraylib::IValue_enum> mode(
                    value ? value->get_interface<mi::neuraylib::IValue_enum>() : nullptr);
                if (!mode || mode->get_value() != 0) return false;
                continue;
            }
            if (ContainsBsdf(skipped.get()) &&
                !IsReflectionOnlyBsdf(argument.get(), material, transaction, depth + 1, refraction))
                return false;
        }
        return true;
    }
    default:
        return false;
    }
}

// Whether the emission of one side is provably zero: no EDF, or a constant
// black intensity.
bool EmissionIsZero(const mi::neuraylib::ICompiled_material* material, const char* side)
{
    const std::string prefix = side;
    mi::base::Handle<const mi::neuraylib::IExpression> intensity(
        material->lookup_sub_expression((prefix + ".emission.intensity").c_str()));
    mi::base::Handle<const mi::neuraylib::IExpression> edf(
        material->lookup_sub_expression((prefix + ".emission.emission").c_str()));
    return IsConstantZero(intensity.get()) || IsConstantZero(edf.get());
}

} // namespace detail

void SetClassObserver(ClassObserver observer)
{
    std::lock_guard lock(gClassObserverMutex);
    gClassObserver = observer ? std::make_shared<const ClassObserver>(std::move(observer)) : nullptr;
}

ClassObserverPause::ClassObserverPause() { ++tClassObserverPauses; }
ClassObserverPause::~ClassObserverPause() { --tClassObserverPauses; }

bool ClassObserverBesideJit()
{
    static const bool beside = [] {
        const char* value = std::getenv("PRISM_MDL_OBSERVE_BESIDE_JIT");
        return !value || std::string_view(value) != "0";
    }();
    return beside;
}

namespace {

// The components of a volume's VDF below `path` that can scatter, with their
// weights: the anisotropic and fog VDFs whose weights are not the constant 0.
void CollectPhase(const mi::neuraylib::ICompiled_material* material, const std::string& path, int depth,
                  PhaseFunction::Component const& around, float weight,
                  std::vector<std::pair<PhaseFunction::Component, float>>& found)
{
    if (depth > 4) return;
    const std::string definition = CallDefinition(material, path);
    const bool fog = definition.find("::df::fog_vdf(") != std::string::npos;
    if (fog || definition.find("::df::anisotropic_vdf(") != std::string::npos) {
        PhaseFunction::Component component = around;
        component.fog = fog;
        component.value = path + (fog ? ".particle_size" : ".directional_bias");
        mi::base::Handle<const mi::neuraylib::IExpression> value(
            material->lookup_sub_expression(component.value.c_str()));
        if (!value) component.value.clear();
        if (!component.value.empty()) found.emplace_back(std::move(component), weight);
        return;
    }
    // df::*_mix(vdf_component[N] components): the elements are
    // "components.value<i>", each with a weight and a component.
    if (definition.find("::df::") == std::string::npos || definition.find("_mix(") == std::string::npos) return;
    for (int i = 0; i < 16; ++i) {
        const std::string element = path + ".components.value" + std::to_string(i);
        mi::base::Handle<const mi::neuraylib::IExpression> exists(material->lookup_sub_expression(element.c_str()));
        if (!exists) break;
        const std::string weightPath = element + ".weight";
        const std::optional<float> constant = ConstantFloat(material, weightPath);
        if (constant && *constant <= 0.0f) continue;
        PhaseFunction::Component component = around;
        if (!constant || *constant != 1.0f) {
            mi::base::Handle<const mi::neuraylib::IExpression> expression(
                material->lookup_sub_expression(weightPath.c_str()));
            mi::base::Handle<const mi::neuraylib::IType> type(expression ? expression->get_type() : nullptr);
            mi::base::Handle<const mi::neuraylib::IType> plain(type ? type->skip_all_type_aliases() : nullptr);
            component.weights.push_back(weightPath);
            component.colorWeights.push_back(plain && plain->get_kind() == mi::neuraylib::IType::TK_COLOR);
        }
        CollectPhase(material, element + ".component", depth + 1, component,
                     constant && weight >= 0.0f ? weight * *constant : -1.0f, found);
    }
}

// Whether a df::tint(color, vdf) (MDL 1.7) wraps a VDF below `path`:
// CollectPhase stops at it, so neither its tint nor the anisotropy of the VDF
// inside is followed.
bool ReachesTint(const mi::neuraylib::ICompiled_material* material, const std::string& path, int depth)
{
    if (depth > 4) return false;
    const std::string definition = CallDefinition(material, path);
    if (definition.find("::df::tint(") != std::string::npos) return true;
    if (definition.find("::df::") == std::string::npos || definition.find("_mix(") == std::string::npos) return false;
    for (int i = 0; i < 16; ++i) {
        const std::string element = path + ".components.value" + std::to_string(i);
        mi::base::Handle<const mi::neuraylib::IExpression> exists(material->lookup_sub_expression(element.c_str()));
        if (!exists) break;
        const std::optional<float> constant = ConstantFloat(material, element + ".weight");
        if (constant && *constant <= 0.0f) continue;
        if (ReachesTint(material, element + ".component", depth + 1)) return true;
    }
    return false;
}

} // namespace

PhaseFunction PhaseFunctionOf(mi::neuraylib::ICompiled_material const* material)
{
    PhaseFunction phase;
    if (!material) return phase;
    std::vector<std::pair<PhaseFunction::Component, float>> found;
    CollectPhase(material, "volume.scattering", 0, {}, 1.0f, found);
    // Components that scatter alike are one: their constant anisotropies (or
    // particle sizes) are equal.
    for (size_t i = 0; i < found.size(); ++i)
        for (size_t k = found.size(); k-- > i + 1;) {
            const std::optional<float> a = ConstantFloat(material, found[i].first.value);
            const std::optional<float> b = ConstantFloat(material, found[k].first.value);
            if (!a || !b || *a != *b || found[i].first.fog != found[k].first.fog) continue;
            if (found[i].second >= 0.0f && found[k].second >= 0.0f) found[i].second += found[k].second;
            else if (found.size() > 2) continue; // their weights would have to be added
            found.erase(found.begin() + std::ptrdiff_t(k));
        }
    if (found.size() > 2) {
        phase.notes.push_back("the volume mixes " + std::to_string(found.size()) +
                              " VDFs; it scatters with the two heaviest (of constant weights; else the first two)");
        std::stable_sort(found.begin(), found.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
        found.resize(2);
    }
    for (size_t i = 0; i < found.size(); ++i) {
        PhaseFunction::Component& component = phase.components[i];
        component = std::move(found[i].first);
        if (component.weights.size() > PhaseFunction::Component::kMaxWeights) {
            phase.notes.push_back("the volume nests mixes of VDFs more than two deep; the innermost weights are dropped");
            component.weights.resize(PhaseFunction::Component::kMaxWeights);
            component.colorWeights.resize(PhaseFunction::Component::kMaxWeights);
        }
        if (component.fog) phase.kind |= i == 0 ? 1u : 2u;
        if (found.size() == 2 && component.fog)
            phase.notes.push_back("a df::fog_vdf mixed with another VDF scatters with one Henyey-Greenstein lobe of "
                                  "its mean cosine");
        if (found.size() == 2 && std::find(component.colorWeights.begin(), component.colorWeights.end(), true) !=
                                     component.colorWeights.end())
            phase.notes.push_back("the volume mixes VDFs with colour weights; the phase function takes their averages");
    }
    if (found.size() == 2) phase.kind |= 4u;
    else phase.components[0].weights.clear();
    return phase;
}

std::vector<std::string> VolumePhaseWarnings(mi::neuraylib::ICompiled_material const* material)
{
    if (!material) return {};
    // A volume that scatters nothing has no phase function to follow.
    mi::base::Handle<const mi::neuraylib::IExpression> scattering(
        material->lookup_sub_expression("volume.scattering_coefficient"));
    if (IsConstantZero(scattering.get())) return {};
    std::vector<std::string> notes = PhaseFunctionOf(material).notes;
    std::vector<std::string> warnings;
    for (auto& note : notes)
        if (std::find(warnings.begin(), warnings.end(), note) == warnings.end()) warnings.push_back(std::move(note));
    if (ReachesTint(material, "volume.scattering", 0))
        warnings.push_back("the volume's df::tint around a VDF is not followed: its tint and the anisotropy of "
                           "the VDF inside are dropped (it scatters isotropically with the untinted scattering "
                           "coefficient)");
    return warnings;
}

std::string DirectionalBiasPath(mi::neuraylib::ICompiled_material const* material)
{
    if (!material) return {};
    return PhaseFunctionOf(material).components[0].value;
}

bool HasHairBsdf(mi::neuraylib::ICompiled_material const* material)
{
    if (!material) return false;
    mi::base::Handle<const mi::neuraylib::IExpression> hair(material->lookup_sub_expression("hair"));
    if (!hair) return false;
    if (hair->get_kind() != mi::neuraylib::IExpression::EK_CONSTANT) return true;
    mi::base::Handle<const mi::neuraylib::IExpression_constant> constant(
        hair->get_interface<mi::neuraylib::IExpression_constant>());
    mi::base::Handle<const mi::neuraylib::IValue> value(constant->get_value());
    return value && value->get_kind() != mi::neuraylib::IValue::VK_INVALID_DF;
}

} // namespace mdl
