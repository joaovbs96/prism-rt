#include "material/mdl/gpu/program_traits.h"

#include "material/mdl/backend_compiler.h"

#include <cmath>
#include <format>

namespace prism::material::mdl_gpu {

namespace {

mi::base::Handle<const mi::neuraylib::IValue> ConstantValue(
    mi::neuraylib::ICompiled_material const* material, const char* path)
{
    mi::base::Handle<const mi::neuraylib::IExpression> expression(material->lookup_sub_expression(path));
    if (!expression || expression->get_kind() != mi::neuraylib::IExpression::EK_CONSTANT) return {};
    mi::base::Handle<const mi::neuraylib::IExpression_constant> constant(
        expression->get_interface<mi::neuraylib::IExpression_constant>());
    return mi::base::Handle<const mi::neuraylib::IValue>(constant->get_value());
}

bool IsConstantBlack(mi::neuraylib::ICompiled_material const* material, const char* path)
{
    auto value = ConstantValue(material, path);
    mi::base::Handle<const mi::neuraylib::IValue_compound> compound(
        value ? value->get_interface<mi::neuraylib::IValue_compound>() : nullptr);
    if (!compound) return false;
    for (mi::Size i = 0; i < compound->get_size(); ++i) {
        mi::base::Handle<const mi::neuraylib::IValue_float> component(
            compound->get_value<mi::neuraylib::IValue_float>(i));
        if (!component || component->get_value() != 0.0f) return false;
    }
    return true;
}

} // namespace

ProgramTraits TraitsOf(mi::neuraylib::ICompiled_material const* material)
{
    ProgramTraits traits;
    if (auto value = ConstantValue(material, "geometry.cutout_opacity")) {
        mi::base::Handle<const mi::neuraylib::IValue_float> opacity(
            value->get_interface<mi::neuraylib::IValue_float>());
        traits.cutoutConstant = opacity && std::isfinite(opacity->get_value());
    }
    if (auto value = ConstantValue(material, "thin_walled")) {
        mi::base::Handle<const mi::neuraylib::IValue_bool> thin(
            value->get_interface<mi::neuraylib::IValue_bool>());
        if (thin) traits.thinWalled = thin->get_value() ? 1 : 0;
    }
    traits.emissionZero = IsConstantBlack(material, "surface.emission.intensity");
    traits.backfaceEmissionZero = IsConstantBlack(material, "backface.emission.intensity");
    traits.volumeZero = IsConstantBlack(material, "volume.absorption_coefficient") &&
        IsConstantBlack(material, "volume.scattering_coefficient");
    traits.scatteringZero = IsConstantBlack(material, "volume.scattering_coefficient");
    traits.anisotropyPath = mdl::DirectionalBiasPath(material);
    traits.phase = mdl::PhaseFunctionOf(material);
    traits.backfaceScatteringIsSurface = material->get_slot_hash(mi::neuraylib::SLOT_BACKFACE_SCATTERING) ==
                                         material->get_slot_hash(mi::neuraylib::SLOT_SURFACE_SCATTERING);
    traits.hair = mdl::HasHairBsdf(material);
    return traits;
}

bool NeedsEntry(ProgramTraits const& t, size_t entry)
{
    switch (entry) {
    case E_EDF: case E_INTENSITY: return !t.emissionZero;
    case E_CUTOUT: return !t.cutoutConstant;
    case E_THIN_WALLED: return t.thinWalled < 0;
    case E_BACK_BSDF: return t.thinWalled != 0 && !t.backfaceScatteringIsSurface;
    case E_BACK_EDF: case E_BACK_INTENSITY: return t.thinWalled != 0 && !t.backfaceEmissionZero;
    case E_VOLUME_ABSORPTION: case E_VOLUME_SCATTERING: return !t.volumeZero && t.thinWalled != 1;
    case E_VOLUME_ANISOTROPY: return !t.volumeZero && t.thinWalled != 1 && !t.anisotropyPath.empty();
    case E_PHASE_SECOND: return !t.scatteringZero && t.thinWalled != 1 && !t.phase.components[1].value.empty();
    case E_PHASE_WEIGHT00: case E_PHASE_WEIGHT01: case E_PHASE_WEIGHT10: case E_PHASE_WEIGHT11: {
        const size_t index = entry - E_PHASE_WEIGHT00;
        return NeedsEntry(t, E_PHASE_SECOND) && index % 2 < t.phase.components[index / 2].weights.size();
    }
    case E_IOR: return t.thinWalled != 1; // nested dielectrics: the IOR of an interior
    case E_HAIR: return t.hair;
    default: return true;
    }
}

const char* EntryPath(ProgramTraits const& t, size_t entry)
{
    if (entry == E_VOLUME_ANISOTROPY) return t.anisotropyPath.c_str();
    if (entry == E_PHASE_SECOND) return t.phase.components[1].value.c_str();
    if (entry >= E_PHASE_WEIGHT00 && entry <= E_PHASE_WEIGHT11) {
        const size_t index = entry - E_PHASE_WEIGHT00;
        return t.phase.components[index / 2].weights[index % 2].c_str();
    }
    return kEntryPoints[entry].path;
}

std::string ProgramFunction(uint32_t program, EntryIndex entry)
{
    return std::format("prism_p{}_{}", program, kEntryPoints[entry].name);
}

std::string SingleProgramFunction(EntryIndex entry)
{
    return std::format("prism_p_{}", kEntryPoints[entry].name);
}

std::string MessagesOf(mi::neuraylib::IMdl_execution_context* context)
{
    std::string text;
    for (mi::Size i = 0; i < context->get_messages_count(); ++i) {
        mi::base::Handle<const mi::neuraylib::IMessage> message(context->get_message(i));
        if (message->get_severity() <= mi::base::MESSAGE_SEVERITY_ERROR) {
            if (!text.empty()) text += "; ";
            text += message->get_string();
        }
    }
    return text;
}

} // namespace prism::material::mdl_gpu
