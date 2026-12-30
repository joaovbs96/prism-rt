#include "device/gpu/program_set_code.h"

#include "device/gpu/gpu_device.h"
#include "device/gpu/program_set_cache.h"
#include "device/gpu/link_unit.h"
#include "device/gpu/shader_sources.h"
#include "core/load_profile.h"
#include "material/program/planner.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <format>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <string_view>

namespace prism::device::gpu {

MdlShaderCode GenerateProgramShaderCode(std::vector<Material const*> const& materials)
{
    MdlShaderCode result;
    result.perProgram = true;
    result.materials.resize(materials.size());
    result.textures.resize(1); // invalid texture
    result.textureResults = kGpuTextureResults;
    result.stringConstants.assign(1, std::string());
    const auto start = std::chrono::steady_clock::now();

    std::vector<std::shared_ptr<const MdlProgramCode>> codes = ProgramCodes(materials);
    void const* context = nullptr;
    // Distinct programs by digest, in first-use order.
    std::map<std::string, uint32_t> programIndex;
    for (size_t i = 0; i < materials.size(); ++i) {
        auto& record = result.materials[i];
        const auto material = prism::material::ProgramSetMaterialOf(materials[i]);
        if (!material.error.empty()) { record.error = material.error; continue; }
        if (context && material.owner != context) { record.error = "materials of different MDL contexts"; continue; }
        if (!codes[i] || !codes[i]->success) {
            record.error = codes[i] ? codes[i]->error : std::string("no program code");
            continue;
        }
        context = material.owner;
        static const bool merge = [] {
            const char* value = std::getenv("PRISM_GPU_MERGE_PROGRAMS");
            return !value || std::string_view(value) != "0";
        }();
        auto [found, inserted] = programIndex.emplace(
            merge ? codes[i]->digest : std::format("{}", static_cast<const void*>(codes[i].get())),
            uint32_t(result.programs.size()));
        if (inserted) {
            result.programs.push_back(codes[i]);
            result.media = result.media || ProgramUsesMedium(*codes[i]);
            result.mediumScattering = result.mediumScattering || ProgramUsesScattering(*codes[i]);
            result.phaseLobes = result.phaseLobes || prism::material::GeneratesPhaseLobes(codes[i]->code);
            result.textureSpaces = std::max(result.textureSpaces, codes[i]->textureSpaces);
        }
        record.program = found->second;
        record.valid = true;
        record.constantCutout = material.constantCutout;
        record.reflectionOnly = material.reflectionOnly;
        record.refractionOnly = material.refractionOnly;
        record.setsNormals = material.setsNormals;
        record.dispersive = material.dispersive;
        record.thinWall = material.thinWall;
        record.mayMatchIndex = material.mayMatchIndex;
        record.smoothGlassIor = material.smoothGlassIor;
        record.diffuseEmission = material.diffuseEmission;
        record.smoothLobes = material.smoothLobes;
        record.smoothRefractionIor = material.smoothRefractionIor;
        record.smoothRefractionDispersion = material.smoothRefractionDispersion;
        result.varyingEmitters = result.varyingEmitters || material.variesEmission;
        result.nestedDielectrics = result.nestedDielectrics || material.mayEnterInterior;
    }
    result.programCount = uint32_t(result.programs.size());
    result.success = true;
    if (result.programs.empty()) {
        result.argumentBlocks.resize(16);
        result.roData.resize(16);
        return result;
    }

    // Global texture indices of each program's own textures.
    std::map<std::vector<const void*>, uint32_t> imageIndex;
    std::map<std::string, uint32_t> dataIndex;
    auto addView = [&](prism::material::ProgramTextureRef const& view) -> uint32_t {
        if (view.key.empty()) return 0;
        auto [found, inserted] = imageIndex.emplace(view.key, uint32_t(result.textures.size()));
        if (inserted) result.textures.push_back(view.texture);
        return found->second;
    };
    std::vector<std::vector<uint32_t>> programTextures(result.programs.size());
    std::vector<std::vector<prism::material::ProgramImage>> images;
    const bool stale = !prism::material::ResolveProgramImages(context, result.programs, &images);
    for (size_t p = 0; p < result.programs.size(); ++p) {
        for (size_t t = 0; t < result.programs[p]->textures.size(); ++t) {
            auto const& texture = result.programs[p]->textures[t];
            uint32_t global = 0;
            if (texture.image) {
                // A stored translation that names an image this process does
                // not have was marked stale: the set is assembled again below.
                auto const& image = images[p][t];
                if (image.resolved)
                    global = addView(image.ref);
                else if (!result.programs[p]->fromDisk && GpuVerbose())
                    std::cerr << "PrismRT GPU: texture " << texture.name << " of an MDL program: " << image.error << '\n';
            } else if (texture.values) {
                const std::string key = std::format("{}|{}x{}x{}x{}", texture.name, texture.width, texture.height,
                                                    texture.depth, texture.components);
                auto [found, inserted] = dataIndex.emplace(key, uint32_t(result.textures.size()));
                if (inserted) {
                    MdlTexture data;
                    data.kind = MdlTexture::Kind::BsdfData;
                    data.owner = texture.values;
                    data.values = texture.values->data();
                    data.width = texture.width; data.height = texture.height;
                    data.depth = texture.depth; data.components = texture.components;
                    result.textures.push_back(std::move(data));
                }
                global = found->second;
            }
            programTextures[p].push_back(global);
        }
    }
    // Once more with those classes translated anew (they are not read again).
    if (stale) return GenerateProgramShaderCode(materials);

    // Read-only data: a zero header, then each program's segment.
    result.roData.assign(16, 0);
    std::vector<uint32_t> roOffset(result.programs.size());
    for (size_t p = 0; p < result.programs.size(); ++p) {
        result.roData.resize((result.roData.size() + 15) & ~size_t(15));
        roOffset[p] = uint32_t(result.roData.size());
        result.roData.insert(result.roData.end(), result.programs[p]->roData.begin(), result.programs[p]->roData.end());
    }
    result.roData.resize((result.roData.size() + 15) & ~size_t(15));
    // Tables follow as 32-bit words: each program's string ids, each
    // material's texture indices.
    std::vector<uint32_t> tables;
    const uint32_t tableBase = uint32_t(result.roData.size() / 4);
    std::map<std::string, uint32_t> stringIds;
    std::vector<uint32_t> stringTable(result.programs.size());
    for (size_t p = 0; p < result.programs.size(); ++p) {
        auto const& names = result.programs[p]->stringConstants;
        stringTable[p] = tableBase + uint32_t(tables.size());
        tables.push_back(0);
        for (size_t s = 1; s < names.size(); ++s) {
            uint32_t id = 0;
            if (!names[s].empty()) {
                auto [found, inserted] = stringIds.emplace(names[s], uint32_t(result.stringConstants.size()));
                if (inserted) result.stringConstants.push_back(names[s]);
                id = found->second;
            }
            tables.push_back(id);
        }
    }

    for (size_t i = 0; i < materials.size(); ++i) {
        auto& record = result.materials[i];
        if (!record.valid) continue;
        const uint32_t p = record.program;
        record.roDataOffset = roOffset[p];
        record.stringTable = stringTable[p];
        // The material's texture table: the program's own textures (indices
        // 1..n of its code), then its argument textures, which the argument
        // block names by their index in this table.
        std::vector<uint32_t> table(1, 0u);
        table.insert(table.end(), programTextures[p].begin(), programTextures[p].end());
        result.argumentBlocks.resize((result.argumentBlocks.size() + 15) & ~size_t(15));
        record.argBlockOffset = uint32_t(result.argumentBlocks.size());
        auto arguments = prism::material::ProgramArgumentsOf(materials[i]);
        if (!arguments.bytes.empty()) {
            std::vector<char>& bytes = arguments.bytes;
            bool resourcesOk = true;
            std::map<uint32_t, uint32_t> local;
            for (auto const& resource : arguments.resources) {
                uint32_t slot = 0;
                if (resource.index == 0) {
                    slot = 0;
                } else if (!resource.usable) {
                    resourcesOk = false;
                } else if (auto found = local.find(resource.index); found != local.end()) {
                    slot = found->second;
                } else {
                    const uint32_t global = addView(resource.ref);
                    if (!global) resourcesOk = false;
                    slot = uint32_t(table.size());
                    table.push_back(global);
                    local.emplace(resource.index, slot);
                }
                std::memcpy(bytes.data() + resource.offset, &slot, sizeof(slot));
            }
            if (!resourcesOk) {
                record.valid = false;
                record.error = "argument resource without a prepared texture";
                continue;
            }
            result.argumentBlocks.insert(result.argumentBlocks.end(), bytes.begin(), bytes.end());
        }
        record.textureTable = tableBase + uint32_t(tables.size());
        tables.insert(tables.end(), table.begin(), table.end());
    }
    result.argumentBlocks.resize(std::max<size_t>(16, (result.argumentBlocks.size() + 15) & ~size_t(15)));
    const size_t tableBytes = tables.size() * 4;
    result.roData.resize(result.roData.size() + tableBytes);
    std::memcpy(result.roData.data() + size_t(tableBase) * 4, tables.data(), tableBytes);
    result.roData.resize((result.roData.size() + 15) & ~size_t(15));
    for (auto const& program : result.programs) result.translateSeconds += program->translateSeconds;
    if (prism::load_profile::Enabled())
        prism::load_profile::Mark("gpu.program_layout",
            std::format("programs={} textures={} ro_kb={} assemble_ms={:.1f}", result.programs.size(),
                        result.textures.size() - 1, result.roData.size() >> 10,
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()));
    return result;
}

namespace {

// The parameter names of a declaration list: the last identifier of each
// comma-separated declaration.
std::string ArgumentNames(std::string const& params)
{
    std::string args;
    for (size_t at = 0; at <= params.size();) {
        size_t comma = params.find(',', at);
        if (comma == std::string::npos) comma = params.size();
        std::string decl = params.substr(at, comma - at);
        while (!decl.empty() && std::isspace(static_cast<unsigned char>(decl.back()))) decl.pop_back();
        size_t s = decl.size();
        while (s > 0 && (std::isalnum(static_cast<unsigned char>(decl[s - 1])) || decl[s - 1] == '_')) --s;
        args += (args.empty() ? "" : ", ") + decl.substr(s);
        at = comma + 1;
    }
    return args;
}

// What a dispatch function returns for a program without the function, as
// GenerateDispatch's fallbacks (hlsl_dispatch_codegen.cpp); null for a
// function this assembly does not know.
const char* DispatchFallback(std::string_view name)
{
    static const std::map<std::string_view, const char*> fallbacks = {
        {"prism_mdl_init", "break;"},
        {"prism_mdl_init_cutout", "break;"},
        {"prism_mdl_init_emitter", "break;"},
        {"prism_mdl_thin_walled", "return false;"},
        {"prism_mdl_thin_walled_emitter", "return false;"},
        {"prism_mdl_cutout", "return 1.0;"},
        {"prism_mdl_cutout_emitter", "return 1.0;"},
        {"prism_mdl_emission_intensity", "return float3(0.0, 0.0, 0.0);"},
        {"prism_mdl_emission_intensity_emitter", "return float3(0.0, 0.0, 0.0);"},
        {"prism_mdl_volume_absorption", "return float3(0.0, 0.0, 0.0);"},
        {"prism_mdl_volume_scattering", "return float3(0.0, 0.0, 0.0);"},
        {"prism_mdl_volume_anisotropy", "return 0.0;"},
        {"prism_mdl_volume_phase", "value1 = 0.0; weight0 = 1.0; weight1 = 0.0; return 0u;"},
        {"prism_mdl_ior", "return float3(1.0, 1.0, 1.0);"},
        {"prism_mdl_bsdf_sample", "return false;"},
        {"prism_mdl_bsdf_evaluate", "return false;"},
        {"prism_mdl_bsdf_pdf", "return false;"},
        {"prism_mdl_edf_evaluate", "return false;"},
        {"prism_mdl_edf_evaluate_emitter", "return false;"},
        {"prism_mdl_has_hair", "return false;"},
        {"prism_mdl_hair_sample", "return false;"},
        {"prism_mdl_hair_evaluate", "return false;"},
        {"prism_scene_data_is_texcoord", "return false;"},
        {"prism_scene_data_is_camera_position", "return false;"},
        {"prism_scene_data_outgoing_direction", "value = (float3)0.0; return false;"},
        {"prism_scene_data_dispersion_wavelength", "value = 0.0; return false;"},
    };
    auto found = fallbacks.find(name);
    return found == fallbacks.end() ? nullptr : found->second;
}

bool IdentifierChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// A top-level declaration of generated code without the comments and space before it.
std::string_view DeclarationText(std::string_view chunk)
{
    for (;;) {
        while (!chunk.empty() && std::isspace(static_cast<unsigned char>(chunk.front()))) chunk.remove_prefix(1);
        if (chunk.starts_with("//")) {
            const size_t end = chunk.find('\n');
            chunk.remove_prefix(end == std::string_view::npos ? chunk.size() : end + 1);
        } else if (chunk.starts_with("/*")) {
            const size_t end = chunk.find("*/");
            chunk.remove_prefix(end == std::string_view::npos ? chunk.size() : end + 2);
        } else {
            return chunk;
        }
    }
}

// The name a declaration defines: a function's (the identifier before its
// parameter list, `function` set), a macro's, else the identifier before the
// first '=', '[', '{' or ';'.
std::string DeclaredName(std::string_view text, bool* function)
{
    *function = false;
    if (text.starts_with("#")) {
        if (!text.starts_with("#define")) return {};
        size_t b = 7;
        while (b < text.size() && std::isspace(static_cast<unsigned char>(text[b]))) ++b;
        size_t e = b;
        while (e < text.size() && IdentifierChar(text[e])) ++e;
        return std::string(text.substr(b, e - b));
    }
    const size_t stop = text.find_first_of("(=[{;");
    if (stop == std::string_view::npos) return {};
    *function = text[stop] == '(' && text.back() == '}';
    size_t e = stop;
    while (e > 0 && std::isspace(static_cast<unsigned char>(text[e - 1]))) --e;
    size_t b = e;
    while (b > 0 && IdentifierChar(text[b - 1])) --b;
    return std::string(text.substr(b, e - b));
}

// Functions every program that defines them defines with the same text, and
// whose code only names such functions among the programs' own declarations,
// once before the programs' namespaces (as a link unit shares them): `codes`
// lose them, the result holds them in the programs' order.
std::string HoistSharedFunctions(std::vector<std::string>& codes)
{
    struct Chunk {
        size_t begin, end;
        std::string name;
        bool function;
    };
    std::vector<std::vector<Chunk>> chunks(codes.size());
    std::map<std::string, std::set<std::string_view>> texts; // per defined name
    std::map<std::string, size_t> definers;                  // programs defining the name
    std::set<std::string> repeated;                          // defined twice in one program
    for (size_t p = 0; p < codes.size(); ++p) {
        std::set<std::string> seen;
        for (auto const& [begin, end] : TopLevelDeclarations(codes[p])) {
            const std::string_view text = DeclarationText(std::string_view(codes[p]).substr(begin, end - begin));
            Chunk chunk{begin, end, {}, false};
            chunk.name = DeclaredName(text, &chunk.function);
            chunks[p].push_back(chunk);
            if (chunk.name.empty()) continue;
            if (!seen.insert(chunk.name).second) repeated.insert(chunk.name);
            if (!chunk.function) repeated.insert(chunk.name); // only functions move
            texts[chunk.name].insert(text);
            ++definers[chunk.name];
        }
    }
    std::set<std::string> shared;
    for (auto const& [name, set] : texts)
        if (set.size() == 1 && definers[name] > 1 && !repeated.contains(name) && !name.starts_with("prism_mdl_") &&
            !name.starts_with("prism_scene_data_") && !name.starts_with("prism_p_"))
            shared.insert(name);
    // Drop those naming a program's own declaration that does not move.
    for (bool changed = true; changed;) {
        changed = false;
        for (auto it = shared.begin(); it != shared.end();) {
            const std::string_view text = *texts[*it].begin();
            bool keep = true;
            for (size_t i = 0; i < text.size() && keep;) {
                if (!IdentifierChar(text[i]) || std::isdigit(static_cast<unsigned char>(text[i]))) {
                    while (i < text.size() && IdentifierChar(text[i])) ++i;
                    ++i;
                    continue;
                }
                size_t e = i;
                while (e < text.size() && IdentifierChar(text[e])) ++e;
                const std::string word(text.substr(i, e - i));
                if (word != *it && texts.contains(word) && !shared.contains(word)) keep = false;
                i = e;
            }
            if (keep) {
                ++it;
            } else {
                it = shared.erase(it);
                changed = true;
            }
        }
    }
    std::string hoisted;
    std::set<std::string> emitted;
    for (size_t p = 0; p < codes.size(); ++p) {
        std::string kept;
        size_t at = 0;
        for (auto const& chunk : chunks[p]) {
            if (!chunk.function || !shared.contains(chunk.name)) continue;
            kept += codes[p].substr(at, chunk.begin - at);
            if (emitted.insert(chunk.name).second)
                hoisted += std::string(DeclarationText(std::string_view(codes[p]).substr(chunk.begin, chunk.end - chunk.begin))) + "\n\n";
            at = chunk.end;
        }
        codes[p] = kept + codes[p].substr(at);
    }
    return hoisted;
}

} // namespace

bool ProgramKernelSource(std::vector<std::string> const& codes, std::vector<bool> const& emitters, std::string* out,
                         std::string* reason, std::vector<bool> const& thinWalls)
{
    // Globals the integrator sets (gpu_mdl_shading.hlsl, gpu_backend.hlsl):
    // one for every program, outside their namespaces.
    const std::string outgoing = "static float3 g_prism_outgoing_direction = (float3)0.0;\n";
    const std::string wavelength = "static float g_prism_dispersion_wavelength = 0.0;\n";
    bool hasOutgoing = false, hasWavelength = false;
    struct Function {
        std::string result, params;
        std::vector<bool> programs;
    };
    std::map<std::string, Function> functions; // by name, in name order
    std::vector<std::string> own = codes;
    for (auto& code : own)
        for (auto [global, seen] : {std::pair{&outgoing, &hasOutgoing}, std::pair{&wavelength, &hasWavelength}})
            for (size_t at; (at = code.find(*global)) != std::string::npos;) {
                code.erase(at, global->size());
                *seen = true;
            }
    const std::string shared = HoistSharedFunctions(own);
    // Every program declares every dispatch function (the integrator calls them all).
    const std::vector<std::string> declared = own;
    // The emitter functions of programs the dispatch does not reach for light samples.
    for (size_t p = 0; p < own.size(); ++p) {
        if (p < emitters.size() && emitters[p]) continue;
        std::string kept;
        size_t at = 0;
        for (auto const& [begin, end] : TopLevelDeclarations(own[p])) {
            bool function = false;
            const std::string name =
                DeclaredName(DeclarationText(std::string_view(own[p]).substr(begin, end - begin)), &function);
            if (!function || !name.starts_with("prism_mdl_") || !name.ends_with("_emitter")) continue;
            kept += own[p].substr(at, begin - at);
            at = end;
        }
        own[p] = kept + own[p].substr(at);
    }
    std::string bodies;
    for (size_t p = 0; p < codes.size(); ++p) {
        std::string const& code = declared[p];
        // Dispatch and scene data functions: "<result> <name>(<params>)" alone on a line.
        for (size_t line = 0; line < code.size();) {
            size_t end = code.find('\n', line);
            if (end == std::string::npos) end = code.size();
            const std::string_view text(code.data() + line, end - line);
            line = end + 1;
            if (text.empty() || text.back() != ')') continue;
            const size_t space = text.find(' '), open = text.find('(');
            if (space == std::string_view::npos || open == std::string_view::npos || open < space) continue;
            const std::string name(text.substr(space + 1, open - space - 1));
            if (!name.starts_with("prism_mdl_") && !name.starts_with("prism_scene_data_")) continue;
            if (name == "prism_scene_data_global_id") continue;
            if (!DispatchFallback(name)) {
                *reason = "unknown generated function " + name;
                return false;
            }
            Function& function = functions[name];
            const std::string result(text.substr(0, space)), params(text.substr(open + 1, text.size() - open - 2));
            if (function.programs.empty()) {
                function.result = result;
                function.params = params;
                function.programs.assign(codes.size(), false);
            } else if (function.result != result || function.params != params) {
                *reason = "programs declare " + name + " differently";
                return false;
            }
            function.programs[p] = true;
        }
        bodies += std::format("namespace prism_program{} {{\n{}\n}} // namespace prism_program{}\n\n", p, own[p], p);
    }
    std::string s = "static uint g_prism_scene_program = 0u;\n";
    if (hasOutgoing) s += outgoing;
    if (hasWavelength) s += wavelength;
    s += "\n" + shared + bodies + "// ---- Prism material dispatch: programs translated alone ----\n";
    for (auto const& [name, function] : functions) {
        const bool scene = name.starts_with("prism_scene_data_");
        const bool emitterOnly = name.ends_with("_emitter");
        const bool returns = function.result != "void";
        s += std::format("{} {}({})\n{{\n    switch ({}) {{\n", function.result, name, function.params,
                         scene ? "g_prism_scene_program" : "program");
        const std::string args = ArgumentNames(function.params);
        for (size_t p = 0; p < codes.size(); ++p) {
            if (!function.programs[p] || (emitterOnly && !(p < emitters.size() && emitters[p]))) continue;
            const std::string call = std::format("prism_program{}::{}({})", p, name, args);
            if (scene) s += std::format("    case {}u: return {};\n", p, call);
            else if (returns) s += std::format("    case {}u: g_prism_scene_program = {}u; return {};\n", p, p, call);
            else s += std::format("    case {}u: g_prism_scene_program = {}u; {}; break;\n", p, p, call);
        }
        s += std::format("    default: {}\n    }}\n}}\n\n", DispatchFallback(name));
    }
    // Shadow rays through thin walls (gpu_mdl_thin_sample): a second call site
    // of the thin walls' programs only, as a link unit's prism_mdl_*_thin.
    struct ThinFunction {
        const char *base, *result, *params;
    };
    static const ThinFunction thin[] = {
        {"prism_mdl_init", "void", "uint program, inout Shading_state_material state"},
        {"prism_mdl_cutout", "float", "uint program, inout Shading_state_material state"},
        {"prism_mdl_bsdf_sample", "bool",
         "uint program, bool backface, inout Bsdf_sample_data data, inout Shading_state_material state"},
    };
    for (auto const& function : thin) {
        const bool returns = std::string_view(function.result) != "void";
        s += std::format("{} {}_thin({})\n{{\n    switch (program) {{\n", function.result, function.base,
                         function.params);
        auto found = functions.find(function.base);
        if (found != functions.end() && found->second.params == function.params) {
            const std::string args = ArgumentNames(function.params);
            for (size_t p = 0; p < codes.size(); ++p) {
                if (!found->second.programs[p] || !(p < thinWalls.size() && thinWalls[p])) continue;
                const std::string call = std::format("prism_program{}::{}({})", p, function.base, args);
                if (returns) s += std::format("    case {}u: g_prism_scene_program = {}u; return {};\n", p, p, call);
                else s += std::format("    case {}u: g_prism_scene_program = {}u; {}; break;\n", p, p, call);
            }
        }
        s += std::format("    default: {}\n    }}\n}}\n\n", DispatchFallback(function.base));
    }
    *out = std::move(s);
    return true;
}

std::shared_ptr<const MdlShaderCode> CachedProgramKernelCode(std::vector<Material const*> const& materials,
                                                             std::string* reason)
{
    auto base = CachedProgramShaderCode(materials);
    if (!base || !base->success || base->programs.empty()) {
        *reason = base && !base->success ? base->error : "no programs";
        return nullptr;
    }
    for (auto const& program : base->programs)
        if (program->form != prism::material::ProgramForm::HlslSource) {
            *reason = "a program not in HLSL";
            return nullptr;
        }
    static std::mutex mutex;
    static auto& cache = *new std::vector<std::pair<std::shared_ptr<const MdlShaderCode>, std::shared_ptr<const MdlShaderCode>>>();
    {
        std::lock_guard lock(mutex);
        for (auto const& [b, code] : cache)
            if (b == base) return code;
    }
    // Programs whose emission light samples evaluate (prism_mdl_*_emitter), as a link unit marks them.
    std::vector<bool> emitters(base->programs.size(), false);
    for (size_t i = 0; i < materials.size(); ++i)
        if (base->materials[i].valid && base->materials[i].program < emitters.size() &&
            prism::material::ProgramSetMaterialOf(materials[i]).variesEmission)
            emitters[base->materials[i].program] = true;
    // Programs of thin walls and smooth glass, which shadow rays and
    // manifold next-event estimation sample (prism_mdl_*_thin).
    std::vector<bool> thinWalls(base->programs.size(), false);
    for (size_t i = 0; i < materials.size(); ++i)
        if (base->materials[i].valid && (base->materials[i].thinWall || base->materials[i].smoothGlassIor > 0.0f) &&
            base->materials[i].program < thinWalls.size())
            thinWalls[base->materials[i].program] = true;
    std::vector<std::string> codes;
    codes.reserve(base->programs.size());
    for (auto const& program : base->programs) codes.push_back(program->code);
    std::string source;
    if (!ProgramKernelSource(codes, emitters, &source, reason, thinWalls)) return nullptr;
    auto code = std::make_shared<MdlShaderCode>(*base);
    code->perProgram = false;
    code->form = prism::material::ProgramForm::HlslPrograms;
    code->programSet = base;
    code->programCount = uint32_t(base->programs.size());
    code->code = std::move(source);
    if (code->varyingEmitters) code->code = "#define PRISM_VARYING_EMITTERS 1\n" + code->code;
    if (!code->nestedDielectrics) code->code = "#define PRISM_NESTED_DIELECTRICS 0\n" + code->code;
    std::lock_guard lock(mutex);
    if (cache.size() >= 4) cache.erase(cache.begin());
    cache.emplace_back(base, code);
    return code;
}

std::shared_ptr<const MdlShaderCode> CallableFallbackCode(std::shared_ptr<const MdlShaderCode> const& kernel)
{
    if (!kernel || !kernel->programSet) return kernel;
    // The program set is shared (CachedProgramKernelCode's cache) and keeps
    // the defaults: every feature, no light AOVs.
    auto const& set = kernel->programSet;
    if (set->kernelFeatures == kernel->kernelFeatures && set->lightAovs == kernel->lightAovs) return set;
    auto code = std::make_shared<MdlShaderCode>(*set);
    code->kernelFeatures = kernel->kernelFeatures;
    code->lightAovs = kernel->lightAovs;
    return code;
}

} // namespace prism::device::gpu
