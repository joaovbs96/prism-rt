// The CPU side of MDL's adapt_normal hook: the generated init function calls
// the texture handler's m_adapt_normal before it sets a material's normal.
// The rule itself is the integrator's (shaders/integrator/shading_normal.h),
// shared with the GPU programs; this file only maps the MDL state onto it.

#include "adapt_normal.h"
#include "texture_runtime.h"

#include "integrator/cpp/hlsl_math.h"
#include "integrator/shading_normal.h"

#include <cmath>
#include <set>
#include <string_view>
#include <vector>

namespace mdl {

bool SetsNormals(mi::neuraylib::ICompiled_material const* material)
{
    using E = mi::neuraylib::IExpression;
    if (!material) return true;
    auto resolved = [&](mi::base::Handle<const E> expression) {
        for (int depth = 0; expression && depth < 64 && expression->get_kind() == E::EK_TEMPORARY; ++depth) {
            mi::base::Handle<const mi::neuraylib::IExpression_temporary> temporary(
                expression->get_interface<mi::neuraylib::IExpression_temporary>());
            expression = mi::base::Handle<const E>(material->get_temporary(temporary->get_index()));
        }
        return expression;
    };
    // Whether an expression names the internal or the world space, directly or through MaterialX's mapping
    // of its space names (mx_map_space).
    auto isWorldSpace = [&](mi::base::Handle<const E> expression) {
        expression = resolved(expression);
        bool mapped = false;
        if (expression && expression->get_kind() == E::EK_DIRECT_CALL) {
            mi::base::Handle<const mi::neuraylib::IExpression_direct_call> call(
                expression->get_interface<mi::neuraylib::IExpression_direct_call>());
            if (std::string_view(call->get_definition()).find("::mx_map_space(") == std::string_view::npos)
                return false;
            mi::base::Handle<const mi::neuraylib::IExpression_list> arguments(call->get_arguments());
            if (!arguments || arguments->get_size() != 1) return false;
            expression = resolved(mi::base::Handle<const E>(arguments->get_expression(mi::Size(0))));
            mapped = true;
        }
        if (!expression || expression->get_kind() != E::EK_CONSTANT) return false;
        mi::base::Handle<const mi::neuraylib::IExpression_constant> constant(
            expression->get_interface<mi::neuraylib::IExpression_constant>());
        mi::base::Handle<const mi::neuraylib::IValue> value(constant->get_value());
        mi::base::Handle<const mi::neuraylib::IValue_enum> space(value->get_interface<mi::neuraylib::IValue_enum>());
        const std::string_view name = space && space->get_name() ? space->get_name() : "";
        return mapped ? name == "mx_coordinatespace_type_world"
                      : name == "coordinate_internal" || name == "coordinate_world";
    };
    // Whether an expression is the state's own normal.
    auto isStateNormal = [&](mi::base::Handle<const E> expression) {
        for (int depth = 0; depth < 64; ++depth) {
            expression = resolved(expression);
            if (!expression || expression->get_kind() != E::EK_DIRECT_CALL) return false;
            mi::base::Handle<const mi::neuraylib::IExpression_direct_call> call(
                expression->get_interface<mi::neuraylib::IExpression_direct_call>());
            const std::string_view definition = call->get_definition();
            if (definition.find("::state::normal(") != std::string_view::npos) return true;
            // Normalised again (UsdPreviewSurface without a normal map).
            if (definition.find("::math::normalize(float3)") != std::string_view::npos) {
                mi::base::Handle<const mi::neuraylib::IExpression_list> arguments(call->get_arguments());
                expression = mi::base::Handle<const E>(arguments->get_expression(mi::Size(0)));
                continue;
            }
            // Its transform between the internal and the world space, which are one here: the code the
            // SDK generates for it is the state's normal.
            if (definition.find("::state::transform_normal(") == std::string_view::npos) return false;
            mi::base::Handle<const mi::neuraylib::IExpression_list> arguments(call->get_arguments());
            if (!arguments || arguments->get_size() != 3) return false;
            for (mi::Size space = 0; space < 2; ++space)
                if (!isWorldSpace(mi::base::Handle<const E>(arguments->get_expression(space)))) return false;
            expression = mi::base::Handle<const E>(arguments->get_expression(2));
        }
        return false;
    };
    std::set<mi::Size> temporaries;
    std::vector<mi::base::Handle<const E>> stack;
    mi::base::Handle<const mi::neuraylib::IExpression_direct_call> body(material->get_body());
    stack.emplace_back(body->get_interface<const E>());
    while (!stack.empty()) {
        auto expression = stack.back();
        stack.pop_back();
        if (!expression) continue;
        if (expression->get_kind() == E::EK_TEMPORARY) {
            mi::base::Handle<const mi::neuraylib::IExpression_temporary> temporary(
                expression->get_interface<mi::neuraylib::IExpression_temporary>());
            if (temporaries.insert(temporary->get_index()).second)
                stack.emplace_back(material->get_temporary(temporary->get_index()));
            continue;
        }
        if (expression->get_kind() != E::EK_DIRECT_CALL) continue;
        mi::base::Handle<const mi::neuraylib::IExpression_direct_call> call(
            expression->get_interface<mi::neuraylib::IExpression_direct_call>());
        const std::string_view definition = call->get_definition();
        const bool takesNormal = definition.find("::df::") != std::string_view::npos ||
            definition.find("material_geometry(") != std::string_view::npos;
        mi::base::Handle<const mi::neuraylib::IExpression_list> arguments(call->get_arguments());
        for (mi::Size i = 0; arguments && i < arguments->get_size(); ++i) {
            mi::base::Handle<const E> argument(arguments->get_expression(i));
            const char* name = arguments->get_name(i);
            if (takesNormal && name && std::string_view(name) == "normal" && !isStateNormal(argument)) return true;
            stack.push_back(argument);
        }
    }
    return false;
}

bool TransmissionCrossesTriangle(mi::Float32_3 const& n, mi::Float32_3 const& ng, mi::Float32_3 const& k1,
                                 mi::Float32_3 const& k2)
{
    const auto vector = [](mi::Float32_3 const& v) { return float3(v.x, v.y, v.z); };
    return transmissionCrossesTriangle(vector(n), vector(ng), vector(k1), vector(k2));
}

void NativeTextureRuntime::AdaptNormal(float out[3],
                                       mi::neuraylib::Shading_state_material_with_derivs const* state,
                                       float const normal[3])
{
    const float3 n(normal[0], normal[1], normal[2]);
    float3 result = n;
    // The state's own normal is not one the material sets.
    const bool own = state && n.x == state->normal.x && n.y == state->normal.y && n.z == state->normal.z;
    auto& thread = Thread();
    const float* input = thread.capturedInput;
    if (state && !own && thread.overridesGeometry && n.x == input[0] && n.y == input[1] && n.z == input[2]) {
        // The recording call adapted this normal at this point already.
        const float* c = thread.capturedNormal;
        result = float3(c[0], c[1], c[2]);
    } else if (state && !own) {
        // Towards the viewer: the shading thread's ray origin, as the GPU
        // programs take it from their state's view_origin.
        const float* origin = thread.viewOrigin;
        const auto& p = state->position.val;
        const float3 view(origin[0] - p.x, origin[1] - p.y, origin[2] - p.z);
        const float viewSquared = dot(view, view);
        if (viewSquared > 0.0f && isfinite(viewSquared)) {
            const float* s = thread.shadingNormal;
            const float* t = thread.geometryNormal;
            const auto& g = state->geom_normal;
            const float3 shading = thread.overridesGeometry ? float3(s[0], s[1], s[2]) : float3(g.x, g.y, g.z);
            result = adaptMappedNormal(n, shading, float3(t[0], t[1], t[2]), view / (float3)std::sqrt(viewSquared));
        }
    } else if (state && thread.overridesGeometry) {
        // A lobe that keeps the interpolated normal beside a mapped one takes
        // the mapped one where its own faces away from the viewer.
        const float* origin = thread.viewOrigin;
        const float* c = thread.capturedNormal;
        const auto& p = state->position.val;
        const float3 view(origin[0] - p.x, origin[1] - p.y, origin[2] - p.z);
        const float3 mapped(c[0], c[1], c[2]);
        if (dot(n, view) * dot(mapped, view) < 0.0f) result = mapped;
    }
    if (state && !own && thread.captureNormals) {
        float* c = thread.capturedNormal;
        if (thread.capturedNormals++ == 0) {
            c[0] = result.x; c[1] = result.y; c[2] = result.z;
            thread.capturedInput[0] = n.x; thread.capturedInput[1] = n.y; thread.capturedInput[2] = n.z;
        } else if (std::abs(c[0] - result.x) + std::abs(c[1] - result.y) + std::abs(c[2] - result.z) > 1e-5f) {
            thread.capturedSeveral = true;
        }
        const float* t = thread.geometryNormal;
        const auto& g = state->geom_normal;
        if (dot(result, float3(t[0], t[1], t[2]) - float3(g.x, g.y, g.z)) > 0.0f) thread.capturedTriangle = true;
    }
    out[0] = result.x;
    out[1] = result.y;
    out[2] = result.z;
}

mi::neuraylib::Texture_handler_base* NativeTextureRuntime::AdaptNormalHandler()
{
    static const mi::neuraylib::Texture_handler_deriv_vtable vtable = [] {
        mi::neuraylib::Texture_handler_deriv_vtable v{};
        v.m_adapt_normal = [](float out[3], mi::neuraylib::Texture_handler_base const*,
                              mi::neuraylib::Shading_state_material_with_derivs* state, float const n[3]) {
            AdaptNormal(out, state, n);
        };
        return v;
    }();
    static mi::neuraylib::Texture_handler_deriv_base handler{&vtable};
    return reinterpret_cast<mi::neuraylib::Texture_handler_base*>(&handler);
}

} // namespace mdl
