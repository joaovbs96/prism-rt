#include "material/mdl/gpu/hlsl_dispatch_codegen.h"

#include "material/mdl/texture_runtime.h"
#include "material/program/gpu_program_code.h"
#include "material/program/texcoord_sets.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <regex>
#include "core/numeric_locale.h"

namespace prism::material::mdl_gpu {

std::string const& HlslBackendOptionOverrides()
{
    static const std::string text = [] {
        const char* value = std::getenv("PRISM_MDL_HLSL_OPTIONS");
        return std::string(value ? value : "");
    }();
    return text;
}

void ConfigureHlslBackend(mi::neuraylib::IMdl_backend* backend, int textureSpaces, bool setsNormals, bool hair)
{
    backend->set_option("num_texture_spaces", std::to_string(textureSpaces).c_str());
    backend->set_option("num_texture_results", std::to_string(kGpuTextureResults).c_str());
    backend->set_option("enable_auxiliary", "off");
    backend->set_option("texture_runtime_with_derivs", "on");
    backend->set_option("enable_ro_segment", "on");
    backend->set_option("max_const_data", "0");
    backend->set_option("df_handle_slot_mode", "none");
    backend->set_option("libbsdf_flags_in_bsdf_data", "off");
    // mdl_adapt_normal (gpu/material/mdl_runtime.hlsl) adapts the normal a material sets.
    backend->set_option("use_renderer_adapt_normal", setsNormals ? "on" : "off");
    // libbsdf's hair code tests an angle for NaN before a loop that a NaN may never leave. The backend
    // drops math::isfinite(float) from the fast-math code but keeps a function that replaces it.
    if (hair) backend->set_option("hlsl_remap_functions", "_ZN4math8isfiniteEf=prism_mdl_isfinite");
    // PRISM_MDL_HLSL_OPTIONS="name=value;name=value" (a diagnostic switch).
    if (const std::string& text = HlslBackendOptionOverrides(); !text.empty()) {
        for (size_t start = 0; start < text.size();) {
            const size_t end = std::min(text.find(';', start), text.size());
            const std::string item = text.substr(start, end - start);
            const size_t eq = item.find('=');
            if (eq != std::string::npos) {
                const mi::Sint32 r = backend->set_option(item.substr(0, eq).c_str(), item.substr(eq + 1).c_str());
                fprintf(stderr, "PrismRT: HLSL backend option %s -> %d\n", item.c_str(), int(r));
            }
            start = end + 1;
        }
    }
}

std::string GenerateSceneData(mi::neuraylib::ITarget_code const* code)
{
    std::string s = "bool prism_scene_data_is_texcoord(int id)\n{\n";
    for (mi::Size i = 1; code && i < code->get_string_constant_count(); ++i)
        if (mdl::NativeTextureRuntime::IsTexcoordPrimvarName(code->get_string_constant(i)))
            s += std::format("    if (id == {}) return true;\n", i);
    s += "    return false;\n}\n\nbool prism_scene_data_is_camera_position(int id)\n{\n";
    for (mi::Size i = 1; code && i < code->get_string_constant_count(); ++i)
        if (mdl::NativeTextureRuntime::IsCameraPositionName(code->get_string_constant(i)))
            s += std::format("    if (id == {}) return true;\n", i);
    s += "    return false;\n}\n\n";
    // The vertex's outgoing direction (the layer-split repair): code that
    // reads it gets the global gpu_build_mdl_state and the BSDF calls set
    // (PRISM_OUTGOING_PROGRAMS); other code answers no id.
    if (const unsigned outgoing = mdl::NativeTextureRuntime::OutgoingDirectionId(code))
        s += std::format("#define PRISM_OUTGOING_PROGRAMS 1\n"
                         "static float3 g_prism_outgoing_direction = (float3)0.0;\n"
                         "bool prism_scene_data_outgoing_direction(int id, out float3 value)\n{{\n"
                         "    value = g_prism_outgoing_direction;\n"
                         "    return id == {} && any(value != (float3)0.0);\n}}\n\n",
                         outgoing);
    else
        s += "bool prism_scene_data_outgoing_direction(int id, out float3 value)\n{\n"
             "    value = (float3)0.0;\n    return false;\n}\n\n";
    // The path's wavelength (shaders/integrator/dispersion.h): code that reads
    // it gets the global the backend sets before the material runs
    // (PRISM_DISPERSIVE_PROGRAMS); other code answers no id.
    const unsigned wavelength = mdl::NativeTextureRuntime::DispersionWavelengthId(code);
    if (!wavelength)
        return s + "bool prism_scene_data_dispersion_wavelength(int id, out float value)\n{\n"
                   "    value = 0.0;\n    return false;\n}\n\n";
    return s + std::format("#define PRISM_DISPERSIVE_PROGRAMS 1\n"
                           "static float g_prism_dispersion_wavelength = 0.0;\n"
                           "bool prism_scene_data_dispersion_wavelength(int id, out float value)\n{{\n"
                           "    value = g_prism_dispersion_wavelength;\n"
                           "    return id == {} && value > 0.0;\n}}\n\n",
                           wavelength);
}

// The prism_mdl_* dispatch functions. With `single`, of one program
// translated alone: its functions are prism_p_*, and the dispatch reaches
// them whatever the program index (the callable shader of that program).
//
// The prism_mdl_*_emitter functions (init, thin_walled, cutout,
// emission_intensity, edf_evaluate) dispatch to the programs `emitters`
// marks only: those of materials with varying emission, whose emission light
// samples evaluate (gpu_mdl_emitter_emission). Their code is inlined there a
// second time, the other programs' is not. With `single`, `emitters` is
// ignored: the program is marked if it has an EDF (its callable answers
// kMaterialCallEmitted whatever the scene).
//
// The prism_mdl_*_thin functions (init, cutout, bsdf_sample) dispatch to the
// programs `thinWalls` marks only: those of thin transmissive materials,
// which shadow rays sample (gpu_mdl_thin_sample). Without `single` only:
// called programs answer shadow rays through their own shade call.
std::string GenerateDispatch(std::vector<std::array<bool, kEntryPointCount>> const& present,
                             std::vector<ProgramTraits> const& traits, std::vector<bool> const& emitters,
                             bool single, std::vector<bool> const& thinWalls)
{
    const char* state = "Shading_state_material";
    const char* inoutState = "inout";
    const char* selector = single ? "    switch (0u) {\n" : "    switch (program) {\n";
    auto ProgramFunction = [single](uint32_t program, EntryIndex entry) {
        return single ? SingleProgramFunction(entry) : mdl_gpu::ProgramFunction(program, entry);
    };
    // Programs of the function being generated (all, the emitters or the thin walls).
    bool emitterOnly = false, thinOnly = false;
    auto included = [&](size_t p) {
        if (thinOnly) return p < thinWalls.size() && thinWalls[p];
        if (!emitterOnly) return true;
        if (single) return present[p][E_EDF] || present[p][E_BACK_EDF];
        return p < emitters.size() && emitters[p];
    };
    std::string s;
    auto cases = [&](EntryIndex entry, const char* call, const char* fallback) {
        std::string body = selector;
        for (size_t p = 0; p < present.size(); ++p) {
            if (!present[p][entry] || !included(p)) continue;
            const std::string function = ProgramFunction(uint32_t(p), entry);
            body += std::format("    case {}u: {}\n", p,
                std::vformat(call, std::make_format_args(function)));
        }
        body += std::format("    default: {}\n    }}\n", fallback);
        return body;
    };
    auto init = [&](const char* name) {
        s += std::format("void {}(uint program, {} {} state)\n{{\n", name, inoutState, state);
        s += cases(E_INIT, "{}(state); break;", "break;");
        s += "}\n\n";
    };
    auto thinWalled = [&](const char* name) {
        s += std::format("bool {}(uint program, {} {} state)\n{{\n", name, inoutState, state);
        std::string body = selector;
        for (size_t p = 0; p < present.size(); ++p) {
            if (!included(p)) continue;
            if (present[p][E_THIN_WALLED])
                body += std::format("    case {}u: return {}(state);\n", p, ProgramFunction(uint32_t(p), E_THIN_WALLED));
            else if (traits[p].thinWalled == 1)
                body += std::format("    case {}u: return true;\n", p);
        }
        s += body + "    default: return false;\n    }\n}\n\n";
    };
    auto cutout = [&](const char* name) {
        s += std::format("float {}(uint program, {} {} state)\n{{\n", name, inoutState, state);
        s += cases(E_CUTOUT, "return {}(state);", "return 1.0;");
        s += "}\n\n";
    };
    auto intensity = [&](const char* name) {
        s += std::format("float3 {}(uint program, bool backface, {} {} state)\n{{\n", name, inoutState, state);
        s += "    if (backface) {\n" + cases(E_BACK_INTENSITY, "return {}(state);", "break;") + "    }\n";
        s += "    else {\n" + cases(E_INTENSITY, "return {}(state);", "break;") + "    }\n";
        s += "    return float3(0.0, 0.0, 0.0);\n}\n\n";
    };
    // DF entry points report whether the selected side has a function.
    auto dfDispatch = [&](const char* name, const char* dataType, EntryIndex front,
                          EntryIndex back, const char* suffix) {
        std::string call = std::string("{}") + suffix + "(data, state); return true;";
        s += std::format("bool {}(uint program, bool backface, inout {} data, {} {} state)\n{{\n",
                         name, dataType, inoutState, state);
        // Programs whose backface scatters with the surface's function
        // (backfaceScatteringIsSurface) reach it from the surface's call
        // site: DXC inlines every call of a program's code.
        auto aliased = [&](size_t p) {
            return back == E_BACK_BSDF && included(p) && !present[p][back] && present[p][front] &&
                   traits[p].backfaceScatteringIsSurface;
        };
        bool anyAliased = false;
        for (size_t p = 0; p < present.size(); ++p) anyAliased = anyAliased || aliased(p);
        if (!anyAliased) {
            s += "    if (backface) {\n" + cases(back, call.c_str(), "break;") + "    }\n";
            s += "    else {\n" + cases(front, call.c_str(), "break;") + "    }\n";
            s += "    return false;\n}\n\n";
            return;
        }
        std::string backCases = selector;
        for (size_t p = 0; p < present.size(); ++p) {
            if (!included(p)) continue;
            if (aliased(p)) {
                backCases += std::format("    case {}u: useSurface = true; break;\n", p);
            } else if (present[p][back]) {
                const std::string function = ProgramFunction(uint32_t(p), back);
                backCases += std::format("    case {}u: {}\n", p, std::vformat(call, std::make_format_args(function)));
            }
        }
        backCases += "    default: break;\n    }\n";
        s += "    bool useSurface = !backface;\n";
        s += "    if (backface) {\n" + backCases + "    }\n";
        s += "    if (useSurface) {\n" + cases(front, call.c_str(), "break;") + "    }\n";
        s += "    return false;\n}\n\n";
    };
    init("prism_mdl_init");
    // The cutout path's own init: only programs with a varying cutout.
    s += std::format("void prism_mdl_init_cutout(uint program, {} {} state)\n{{\n", inoutState, state);
    {
        std::string body = selector;
        for (size_t p = 0; p < present.size(); ++p)
            if (present[p][E_CUTOUT])
                body += std::format("    case {}u: {}(state); break;\n", p, ProgramFunction(uint32_t(p), E_INIT));
        s += body + "    default: break;\n    }\n}\n\n";
    }
    thinWalled("prism_mdl_thin_walled");
    cutout("prism_mdl_cutout");
    intensity("prism_mdl_emission_intensity");
    s += std::format("float3 prism_mdl_volume_absorption(uint program, {} {} state)\n{{\n", inoutState, state);
    s += cases(E_VOLUME_ABSORPTION, "return {}(state);", "return float3(0.0, 0.0, 0.0);");
    s += "}\n\n";
    s += std::format("float3 prism_mdl_volume_scattering(uint program, {} {} state)\n{{\n", inoutState, state);
    s += cases(E_VOLUME_SCATTERING, "return {}(state);", "return float3(0.0, 0.0, 0.0);");
    s += "}\n\n";
    s += std::format("float prism_mdl_volume_anisotropy(uint program, {} {} state)\n{{\n", inoutState, state);
    s += cases(E_VOLUME_ANISOTROPY, "return {}(state);", "return 0.0;");
    s += "}\n\n";
    // Phase functions of two lobes (shaders/integrator/phase.h): the kind,
    // the second component's value and the components' weights. Only code
    // that has one gets the function.
    std::string phases;
    for (size_t p = 0; p < present.size(); ++p) {
        if (!traits[p].phase.kind || !present[p][E_VOLUME_SCATTERING] || traits[p].scatteringZero) continue;
        auto product = [&](size_t c) {
            std::string text;
            for (size_t w = 0; w < 2; ++w) {
                const EntryIndex entry = EntryIndex(E_PHASE_WEIGHT00 + c * 2 + w);
                if (!present[p][entry]) continue;
                const std::string call = ProgramFunction(uint32_t(p), entry) + "(state)";
                if (!text.empty()) text += " * ";
                text += traits[p].phase.components[c].colorWeights[w] ? "dot(" + call + ", (float3)(1.0 / 3.0))" : call;
            }
            return text.empty() ? std::string("1.0") : text;
        };
        phases += std::format("    case {}u:\n", p);
        if (present[p][E_PHASE_SECOND])
            phases += std::format("        value1 = {}(state);\n        weight0 = {};\n        weight1 = {};\n",
                                  ProgramFunction(uint32_t(p), E_PHASE_SECOND), product(0), product(1));
        phases += std::format("        return {}u;\n", traits[p].phase.kind);
    }
    if (!phases.empty())
        s += std::format("#define PRISM_PHASE_LOBE_PROGRAMS 1\n"
                         "uint prism_mdl_volume_phase(uint program, {} {} state, out float value1, out float weight0, "
                         "out float weight1)\n{{\n    value1 = 0.0;\n    weight0 = 1.0;\n    weight1 = 0.0;\n{}{}"
                         "    default: return 0u;\n    }}\n}}\n\n",
                         inoutState, state, selector, phases);
    s += std::format("float3 prism_mdl_ior(uint program, {} {} state)\n{{\n", inoutState, state);
    s += cases(E_IOR, "return {}(state);", "return float3(1.0, 1.0, 1.0);");
    s += "}\n\n";
    dfDispatch("prism_mdl_bsdf_sample", "Bsdf_sample_data", E_BSDF, E_BACK_BSDF, "_sample");
    dfDispatch("prism_mdl_bsdf_evaluate", "Bsdf_evaluate_data", E_BSDF, E_BACK_BSDF, "_evaluate");
    // The density MIS weighs light samples with (gpu_mdl_evaluate): the generated pdf functions'.
    dfDispatch("prism_mdl_bsdf_pdf", "Bsdf_pdf_data", E_BSDF, E_BACK_BSDF, "_pdf");
    dfDispatch("prism_mdl_edf_evaluate", "Edf_evaluate_data", E_EDF, E_BACK_EDF, "_evaluate");
    // Hair BSDFs (curve hits, gpu_mdl_hair_*): only code with one gets them.
    bool anyHair = false;
    for (size_t p = 0; p < present.size(); ++p) anyHair = anyHair || present[p][E_HAIR];
    if (anyHair) {
        s += "#define PRISM_HAIR_PROGRAMS 1\n";
        s += "bool prism_mdl_has_hair(uint program)\n{\n";
        s += cases(E_HAIR, "return true;", "return false;");
        s += "}\n\n";
        for (const char* df : {"sample", "evaluate"}) {
            const std::string call = std::string("{}_") + df + "(data, state); return true;";
            s += std::format("bool prism_mdl_hair_{}(uint program, inout Bsdf_{}_data data, {} {} state)\n{{\n", df,
                             df, inoutState, state);
            s += cases(E_HAIR, call.c_str(), "break;") + "    return false;\n}\n\n";
        }
    }
    // Light samples on triangles of varying emission.
    emitterOnly = true;
    init("prism_mdl_init_emitter");
    thinWalled("prism_mdl_thin_walled_emitter");
    cutout("prism_mdl_cutout_emitter");
    intensity("prism_mdl_emission_intensity_emitter");
    dfDispatch("prism_mdl_edf_evaluate_emitter", "Edf_evaluate_data", E_EDF, E_BACK_EDF, "_evaluate");
    if (single) return s;
    // Shadow rays through thin walls (gpu_mdl_thin_sample).
    emitterOnly = false;
    thinOnly = true;
    init("prism_mdl_init_thin");
    cutout("prism_mdl_cutout_thin");
    dfDispatch("prism_mdl_bsdf_sample_thin", "Bsdf_sample_data", E_BSDF, E_BACK_BSDF, "_sample");
    return s;
}

// The code of one program translated alone, with its entry points named
// as program 0, plus its own resources and read-only data. Programs whose
// MDL classes differ only in names (MaterialX node names become parameter
// names) produce equal keys and can share one program in the link unit:
// their argument blocks then have the same layout.
std::string StructuralKey(mi::neuraylib::IMdl_backend* backend, mi::neuraylib::ITransaction* transaction,
                          mi::neuraylib::IMdl_execution_context* context,
                          mi::neuraylib::ICompiled_material const* compiled, ProgramTraits const& traits)
{
    prism::ScopedCNumericLocale numericLocale;
    mi::base::Handle<mi::neuraylib::ILink_unit> unit(backend->create_link_unit(transaction, context));
    if (!unit) return {};
    std::vector<std::string> names;
    std::vector<mi::neuraylib::Target_function_description> descs;
    names.reserve(kEntryPointCount);
    for (size_t e = 0; e < kEntryPointCount; ++e) {
        if (!NeedsEntry(traits, e)) continue;
        names.push_back(ProgramFunction(0, EntryIndex(e)));
        descs.emplace_back(EntryPath(traits, e), names.back().c_str());
    }
    if (unit->add_material(compiled, descs.data(), descs.size(), context) != 0) return {};
    mi::base::Handle<const mi::neuraylib::ITarget_code> code(backend->translate_link_unit(unit.get(), context));
    if (!code) return {};
    std::string key = code->get_code();
    for (size_t e = 0; e < descs.size(); ++e) key += std::format("|{}", descs[e].function_index);
    // Image textures reached through arguments are rebound per material;
    // only images the code names by a literal index identify the program.
    static const std::regex literalTexture(
        R"(tex_[a-z0-9_]*_2d\(\s*\d)");
    const bool literalImages = std::regex_search(key, literalTexture);
    for (mi::Size i = 1; i < code->get_texture_count(); ++i) {
        const auto shape = code->get_texture_shape(i);
        const char* name = code->get_texture(i);
        const bool image = shape == mi::neuraylib::ITarget_code::Texture_shape_2d;
        key += std::format("|t{}:{}", int(shape), image && !literalImages ? "" : (name ? name : ""));
    }
    for (mi::Size i = 0; i < code->get_ro_data_segment_count(); ++i)
        key.append(code->get_ro_data_segment_data(i), code->get_ro_data_segment_size(i));
    for (mi::Size i = 1; i < code->get_string_constant_count(); ++i)
        if (const char* name = code->get_string_constant(i)) key += std::format("|s{}", name);
    mi::base::Handle<mi::neuraylib::ITarget_value_layout const> layout(code->get_argument_block_layout(0));
    key += std::format("|args{}", layout ? layout->get_size() : 0);
    return key;
}

} // namespace prism::material::mdl_gpu
