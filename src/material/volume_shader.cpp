#include "material/volume_shader.h"

#include "core/numeric_locale.h"
#include "core/utf8_path.h"
#include "material/mdl/backend_compiler.h"
#include "material/mdl/context.h"
#include "material/mdl/material_compiler.h"
#include "material/mdl/mdl_material.h"
#include "material/materialx/loader.h"
#include "material/materialx/mdl_generator.h"

#include <MaterialXFormat/XmlIo.h>

#include <mi/mdl_sdk.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <stdexcept>

namespace prism::material {

namespace {

using namespace mi::neuraylib;

MaterialX::NodePtr SelectedMaterial(MaterialX::DocumentPtr const& doc, std::string const& name)
{
    const auto materials = doc->getMaterialNodes();
    for (auto const& material : materials)
        if (name.empty() || material->getName() == name) return material;
    return nullptr;
}

// Answers the generated code's scene data lookups with one field value.
struct FieldHandler : Texture_handler_base {
    float const* value = nullptr;
    mutable bool otherType = false;  // a lookup that is not a float

    static FieldHandler const& Of(Texture_handler_base const* base) { return *static_cast<FieldHandler const*>(base); }
    template <int N, class T>
    static void Default(T* result, Texture_handler_base const* self, Shading_state_material*, tct_uint, T const* fallback,
                        tct_bool)
    {
        Of(self).otherType = true;
        std::copy(fallback, fallback + N, result);
    }
    static Texture_handler_vtable const& Vtable()
    {
        static const Texture_handler_vtable table = [] {
            Texture_handler_vtable v{};
            v.m_scene_data_isvalid = [](Texture_handler_base const* self, Shading_state_material*, tct_uint) -> tct_bool {
                return Of(self).value != nullptr;
            };
            v.m_scene_data_lookup_float = [](Texture_handler_base const* self, Shading_state_material*, tct_uint,
                                             tct_float fallback, tct_bool) -> tct_float {
                return Of(self).value ? *Of(self).value : fallback;
            };
            v.m_scene_data_lookup_int = [](Texture_handler_base const* self, Shading_state_material*, tct_uint,
                                           tct_int fallback, tct_bool) -> tct_int {
                Of(self).otherType = true;
                return fallback;
            };
            v.m_scene_data_lookup_float2 = Default<2, tct_float>;
            v.m_scene_data_lookup_float3 = Default<3, tct_float>;
            v.m_scene_data_lookup_float4 = Default<4, tct_float>;
            v.m_scene_data_lookup_int2 = Default<2, tct_int>;
            v.m_scene_data_lookup_int3 = Default<3, tct_int>;
            v.m_scene_data_lookup_int4 = Default<4, tct_int>;
            v.m_scene_data_lookup_color = Default<3, tct_float>;
            v.m_scene_data_lookup_float4x4 = Default<16, tct_float>;
            return v;
        }();
        return table;
    }
    explicit FieldHandler(float const* fieldValue) : value(fieldValue) { vtable = &Vtable(); }
};

// One expression of the material: a constant, or native code.
struct Expression {
    std::array<float, 3> constant{};
    mi::base::Handle<const ITarget_code> code;
    bool scalar = false;
    std::set<std::string> fields;

    // `otherType`: set by a scene data lookup that is not a float.
    std::array<float, 3> evaluate(float const* value, bool* otherType = nullptr) const
    {
        if (!code) return constant;
        const FieldHandler handler(value);
        const tct_float3 coordinates[4]{};
        const tct_float4_a16 identity[4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
        Shading_state_material state{};
        state.text_coords = state.tangent_u = state.tangent_v = coordinates;
        state.world_to_object = state.object_to_world = identity;
        state.meters_per_scene_unit = 1.0f;
        alignas(16) float result[16]{};
        const bool executed =
            code->execute(0, state, const_cast<FieldHandler*>(&handler), nullptr, result) == 0;
        if (otherType) *otherType = *otherType || handler.otherType;
        if (!executed) return {};
        if (scalar) return {result[0], result[0], result[0]};
        return {result[0], result[1], result[2]};
    }
};

// A constant float, float3 or colour.
bool ReadConstant(IExpression const* expression, Expression& out)
{
    if (expression->get_kind() != IExpression::EK_CONSTANT) return false;
    mi::base::Handle<const IExpression_constant> constant(expression->get_interface<IExpression_constant>());
    mi::base::Handle<const IValue> value(constant->get_value());
    if (mi::base::Handle<const IValue_float> number(value->get_interface<IValue_float>()); number) {
        out.constant.fill(number->get_value());
        out.scalar = true;
        return true;
    }
    mi::base::Handle<const IValue_compound> compound(value->get_interface<IValue_compound>());
    if (!compound || compound->get_size() != 3) throw std::runtime_error("a coefficient is not a colour");
    for (mi::Size i = 0; i < 3; ++i) {
        mi::base::Handle<const IValue> element(compound->get_value(i));
        mi::base::Handle<const IValue_float> number(element->get_interface<IValue_float>());
        if (!number) throw std::runtime_error("a coefficient is not a colour");
        out.constant[size_t(i)] = number->get_value();
    }
    return true;
}

// What an expression reads that a volume cannot give it (empty: nothing).
std::string UnsupportedReads(ITarget_code const* code)
{
    if (code->get_texture_count() > 1) return "reads a texture";  // index 0 is the invalid texture
    const unsigned used = unsigned(code->get_render_state_usage());
    if (used & unsigned(ITarget_code::SU_POSITION)) return "reads the position";
    if (used & unsigned(ITarget_code::SU_TEXTURE_COORDINATE)) return "reads texture coordinates";
    if (used & unsigned(ITarget_code::SU_ANIMATION_TIME)) return "reads the time";
    if (used) return "reads surface or object state";
    return {};
}

float Clean(float value) { return std::isfinite(value) && value > 0.0f ? value : 0.0f; }

std::array<float, 3> Clean(std::array<float, 3> value)
{
    for (float& c : value) c = Clean(c);
    return value;
}

} // namespace

struct VolumeShader::Impl {
    Expression absorption, scattering, emission;
    // The phase function: up to two Henyey-Greenstein lobes and their weights.
    struct Lobe {
        Expression bias;
        std::vector<Expression> weights;
    };
    std::vector<Lobe> lobes;

    float anisotropy(float const* value) const
    {
        float sum = 0.0f, total = 0.0f;
        for (Lobe const& lobe : lobes) {
            float weight = 1.0f;
            for (Expression const& factor : lobe.weights) {
                const std::array<float, 3> w = Clean(factor.evaluate(value));
                weight *= (w[0] + w[1] + w[2]) / 3.0f;
            }
            const float bias = lobe.bias.evaluate(value)[0];
            sum += weight * (std::isfinite(bias) ? bias : 0.0f);
            total += weight;
        }
        return total > 0.0f ? std::clamp(sum / total, -0.99f, 0.99f) : 0.0f;
    }
};

VolumeShader::VolumeShader() : m_impl(std::make_unique<Impl>()) {}
VolumeShader::~VolumeShader() = default;

bool VolumeShader::IsVolumeMaterial(std::string const& document, std::string const& name)
{
    if (document.find("volumematerial") == std::string::npos) return false;
    try {
        ScopedCNumericLocale numericLocale;
        auto doc = MaterialX::createDocument();
        MaterialX::readFromXmlString(doc, document);
        const auto material = SelectedMaterial(doc, name);
        return material && material->getCategory() == "volumematerial";
    } catch (std::exception const&) {
        return false;
    }
}

bool VolumeShader::IsVolumeMaterialFile(std::string const& path, std::string const& name)
{
    std::ifstream in(Utf8Path(path), std::ios::binary);
    return in && IsVolumeMaterial({std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()}, name);
}

std::shared_ptr<const VolumeShader> VolumeShader::Compile(std::string const& path, std::string const& name,
                                                          mdl::Context& context, std::string const& librariesPath,
                                                          std::string const& mdlPath, MaterialSettings const& settings,
                                                          std::string const& label)
{
    ScopedCNumericLocale numericLocale;
    logging::Bind logBinding(settings.logger ? settings.logger : &logging::Current());
    if (!settings.color) throw std::invalid_argument("a volume material needs a colour management");
    MDLGenerator& generator = *MDLGenerator::workerLocal(librariesPath, settings.color.get());
    DocumentLoader loader(generator.get_stdlib(), true, settings.sssFallback);
    MDLMaterial::ConfigureLoader(loader, settings, librariesPath, mdlPath, label);
    loader.setMaterial(name);
    auto doc = loader.load(path);
    if (!doc) throw std::runtime_error("the document does not load");
    const auto material = SelectedMaterial(doc, name);
    if (!material) throw std::runtime_error("the document has no material" + (name.empty() ? "" : " named " + name));
    // One name for every material, as the surface materials' (the shared caches).
    material->setName("PrismMaterial");
    const GeneratedMDL generated = generator.generate(doc, material->getName(), *settings.color,
                                                      settings.generationCache, settings.mediaUnits);
    if (!generated.success) throw std::runtime_error(generated.error_message);

    mdl::MaterialCompiler compiler(context, mdlPath);
    mdl::CompiledMaterial compiled = compiler.compile(generated, path);
    if (!compiled.success) throw std::runtime_error(compiled.error_message);
    struct Release {
        mdl::CompiledMaterial& compiled;
        ~Release() { compiled.release(); }
    } release{compiled};
    mi::base::Handle<IMdl_execution_context> execution(context.get_factory()->create_execution_context());
    // Every parameter baked in: an instance compilation.
    mi::base::Handle<const ICompiled_material> instance(
        compiler.compile_instance(compiled.transaction.get(), compiled.instance_db_name, execution.get(), false));
    if (!instance) throw std::runtime_error("the material does not compile");

    mi::base::Handle<IMdl_backend_api> backends(context.get_neuray()->get_api_component<IMdl_backend_api>());
    mi::base::Handle<IMdl_backend> backend(backends->get_backend(IMdl_backend_api::MB_NATIVE));
    if (!backend) throw std::runtime_error("no native MDL backend");
    backend->set_option("num_texture_spaces", "4");
    backend->set_option("num_texture_results", "0");
    backend->set_option("use_builtin_resource_handler", "off");

    // Appends to `problem` what of the expression cannot be followed.
    auto translate = [&](std::string const& at, std::string const& what, std::string& problem) {
        Expression result;
        mi::base::Handle<const IExpression> expression(instance->lookup_sub_expression(at.c_str()));
        if (!expression) throw std::runtime_error("the material has no " + at);
        if (ReadConstant(expression.get(), result)) return result;
        mi::base::Handle<const IType> type(expression->get_type());
        mi::base::Handle<const IType> plain(type->skip_all_type_aliases());
        result.scalar = plain->get_kind() == IType::TK_FLOAT;
        result.code = backend->translate_material_expression(compiled.transaction.get(), instance.get(), at.c_str(),
                                                             "volume_coefficient", execution.get());
        if (!result.code) throw std::runtime_error("its " + what + " does not compile");
        if (std::string reads = UnsupportedReads(result.code.get()); !reads.empty() && problem.empty())
            problem = "its " + what + " " + reads;
        for (mi::Size i = 1; i < result.code->get_string_constant_count(); ++i)
            if (char const* field = result.code->get_string_constant(i); field && *field) result.fields.insert(field);
        bool otherType = false;
        for (float value : {0.0f, 0.5f, 1.0f}) result.evaluate(&value, &otherType);
        if (otherType && problem.empty()) problem = "its " + what + " reads a field that is not a float";
        return result;
    };
    // The one field a part reads.
    auto fieldOf = [](std::set<std::string> const& fields, std::string const& what, std::string& problem) {
        if (fields.size() > 1 && problem.empty()) {
            problem = "its " + what + " reads more than one field (";
            for (std::string const& field : fields) problem += (field == *fields.begin() ? "" : ", ") + field;
            problem += ")";
        }
        return fields.size() == 1 ? *fields.begin() : std::string();
    };

    std::shared_ptr<VolumeShader> shader(new VolumeShader);
    Impl& impl = *shader->m_impl;
    impl.absorption = translate("volume.absorption_coefficient", "absorption", shader->m_extinctionProblem);
    impl.scattering = translate("volume.scattering_coefficient", "scattering", shader->m_extinctionProblem);
    impl.emission = translate("volume.emission_intensity", "emission", shader->m_emissionProblem);
    std::set<std::string> fields = impl.absorption.fields;
    fields.insert(impl.scattering.fields.begin(), impl.scattering.fields.end());
    const mdl::PhaseFunction phase = mdl::PhaseFunctionOf(instance.get());
    for (auto const& component : phase.components) {
        if (component.value.empty()) continue;
        if (component.fog && shader->m_extinctionProblem.empty())
            shader->m_extinctionProblem = "its phase function is not a Henyey-Greenstein one";
        Impl::Lobe lobe;
        lobe.bias = translate(component.value, "anisotropy", shader->m_extinctionProblem);
        fields.insert(lobe.bias.fields.begin(), lobe.bias.fields.end());
        for (std::string const& weight : component.weights) {
            lobe.weights.push_back(translate(weight, "scattering", shader->m_extinctionProblem));
            fields.insert(lobe.weights.back().fields.begin(), lobe.weights.back().fields.end());
        }
        impl.lobes.push_back(std::move(lobe));
    }
    for (std::string const& note : phase.notes) shader->m_notes.push_back(note);
    if (impl.lobes.size() > 1)
        shader->m_notes.push_back("its two phase functions scatter as one Henyey-Greenstein lobe of their mean cosine");
    shader->m_extinctionField = fieldOf(fields, "absorption, scattering and anisotropy", shader->m_extinctionProblem);
    shader->m_emissionField = fieldOf(impl.emission.fields, "emission", shader->m_emissionProblem);
    return shader;
}

VolumeShader::Coefficients VolumeShader::extinction(float const* value) const
{
    Coefficients result;
    result.sigmaA = Clean(m_impl->absorption.evaluate(value));
    result.sigmaS = Clean(m_impl->scattering.evaluate(value));
    result.g = m_impl->anisotropy(value);
    return result;
}

std::array<float, 3> VolumeShader::emission(float const* value) const { return Clean(m_impl->emission.evaluate(value)); }

} // namespace prism::material
