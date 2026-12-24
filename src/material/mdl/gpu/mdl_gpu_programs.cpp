#include "material/mdl/adapt_normal.h"
#include "material/mdl/gpu/mdl_gpu_programs.h"

#include "material/mdl/gpu/hlsl_dispatch_codegen.h"
#include "material/mdl/gpu/program_disk_cache.h"
#include "material/mdl/gpu/program_traits.h"
#include "material/program/texcoord_sets.h"
#include "material/mdl/context.h"
#include "material/program/program_events.h"
#include "core/load_profile.h"

#include <chrono>
#include <exception>
#include <format>
#include <future>
#include <map>
#include <mutex>
#include <regex>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "core/numeric_locale.h"

namespace prism::material::mdl_gpu {

namespace {

// Translates one compiled class alone: entry functions prism_p_*, its own
// texture indices, read-only data and string ids. Valid in any transaction
// that can access the material (and the module database elements it uses).
std::shared_ptr<MdlProgramCode> TranslateProgram(mdl::Context const& context,
                                                 mi::neuraylib::ITransaction* transaction,
                                                 mi::neuraylib::ICompiled_material const* compiled,
                                                 int textureSpaces)
{
    prism::ScopedCNumericLocale numericLocale;
    auto result = std::make_shared<MdlProgramCode>();
    const auto start = std::chrono::steady_clock::now();
    auto fail = [&](std::string message) {
        result->success = false;
        result->error = std::move(message);
        return result;
    };
    mi::base::Handle<mi::neuraylib::IMdl_execution_context> executionContext(
        context.get_factory()->create_execution_context());
    mi::base::Handle<mi::neuraylib::IMdl_backend_api> backendApi(
        context.get_neuray()->get_api_component<mi::neuraylib::IMdl_backend_api>());
    mi::base::Handle<mi::neuraylib::IMdl_backend> backend(
        backendApi ? backendApi->get_backend(mi::neuraylib::IMdl_backend_api::MB_HLSL) : nullptr);
    if (!backend) return fail("HLSL backend unavailable");
    const ProgramTraits traits = TraitsOf(compiled);
    ConfigureHlslBackend(backend.get(), textureSpaces, mdl::SetsNormals(compiled), traits.hair);
    result->mediumScattering = !traits.scatteringZero;
    std::vector<std::string> names;
    std::vector<mi::neuraylib::Target_function_description> descs;
    std::vector<size_t> entries;
    names.reserve(kEntryPointCount);
    for (size_t e = 0; e < kEntryPointCount; ++e) {
        if (!NeedsEntry(traits, e)) continue;
        names.push_back(SingleProgramFunction(EntryIndex(e)));
        descs.emplace_back(EntryPath(traits, e), names.back().c_str());
        entries.push_back(e);
    }
    mi::base::Handle<const mi::neuraylib::ITarget_code> code;
    {
        mi::base::Handle<mi::neuraylib::ILink_unit> unit(backend->create_link_unit(transaction, executionContext.get()));
        if (!unit) return fail("cannot create link unit: " + MessagesOf(executionContext.get()));
        if (unit->add_material(compiled, descs.data(), descs.size(), executionContext.get()) != 0)
            return fail("add_material failed: " + MessagesOf(executionContext.get()));
        code = mi::base::Handle<const mi::neuraylib::ITarget_code>(
            backend->translate_link_unit(unit.get(), executionContext.get()));
    }
    if (!code) return fail("translate_link_unit failed: " + MessagesOf(executionContext.get()));
    if (code->get_light_profile_count() > 1 || code->get_bsdf_measurement_count() > 1)
        return fail("light profiles and measured BSDFs are not supported on GPU devices");
    if (code->get_ro_data_segment_count() > 1) return fail("multiple read-only data segments");
    std::vector<std::array<bool, kEntryPointCount>> present(1);
    present[0].fill(false);
    for (size_t i = 0; i < entries.size(); ++i) present[0][entries[i]] = descs[i].function_index != ~mi::Size(0);
    for (mi::Size i = 1; i < code->get_texture_count(); ++i) {
        MdlProgramCode::Texture texture;
        const auto shape = code->get_texture_shape(i);
        const char* name = code->get_texture(i);
        texture.name = name ? name : "";
        if (shape == mi::neuraylib::ITarget_code::Texture_shape_bsdf_data) {
            mi::Size w = 0, h = 0, d = 0;
            const char* pixelType = nullptr;
            const float* data = code->get_texture_df_data(i, w, h, d, pixelType);
            const size_t components = pixelType && std::strcmp(pixelType, "Float32<3>") == 0 ? 3 : 1;
            texture.image = false;
            texture.values = std::make_shared<const std::vector<float>>(
                data, data + (data ? size_t(w) * h * d * components : 0));
            texture.width = w; texture.height = h; texture.depth = d;
            texture.components = components;
        } else if (shape != mi::neuraylib::ITarget_code::Texture_shape_2d) {
            return fail(UnsupportedTextureShape(shape, name));
        }
        result->textures.push_back(std::move(texture));
    }
    if (code->get_ro_data_segment_count() == 1) {
        const char* data = code->get_ro_data_segment_data(0);
        result->roData.assign(data, data + code->get_ro_data_segment_size(0));
    }
    result->stringConstants.assign(code->get_string_constant_count(), std::string());
    for (mi::Size i = 1; i < code->get_string_constant_count(); ++i)
        if (const char* name = code->get_string_constant(i)) result->stringConstants[i] = name;
    std::string dispatch = GenerateDispatch(present, std::vector<ProgramTraits>{traits}, {}, true);
    result->code = code->get_code();
    result->targetCodeBytes = result->code.size();
    result->textureSpaces = uint32_t(textureSpaces);
    result->code += "\n// ---- Prism material dispatch ----\n" + dispatch + GenerateSceneData(code.get());
    // Equal code, textures named by literal index, read-only data and argument
    // layout make interchangeable programs (StructuralKey).
    std::string key = result->code;
    static const std::regex literalTexture(R"(tex_[a-z0-9_]*_2d\(\s*\d)");
    const bool literalImages = std::regex_search(result->code, literalTexture);
    for (auto const& texture : result->textures)
        key += std::format("|t{}:{}", texture.image ? 1 : 0, texture.image && !literalImages ? "" : texture.name);
    key.append(result->roData.begin(), result->roData.end());
    // The code names scene data and strings by index: programs that read other
    // names (a geomprop) are not interchangeable.
    for (size_t i = 1; i < result->stringConstants.size(); ++i) key += "|s" + result->stringConstants[i];
    mi::base::Handle<mi::neuraylib::ITarget_value_layout const> layout(code->get_argument_block_layout(0));
    key += std::format("|args{}", layout ? layout->get_size() : 0);
    result->digest = Digest(key);
    result->translateSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    result->success = true;
    return result;
}

using ProgramFuture = std::shared_future<std::shared_ptr<const MdlProgramCode>>;
std::mutex gProgramsMutex;
// Context and class key -> translation (in flight or done). Translations
// hold no SDK objects, so they may outlive the SDK.
auto& gPrograms = *new std::unordered_map<std::string, ProgramFuture>();

std::string RegistryKey(mdl::Context const* context, std::string const& classKey)
{
    return std::format("{}|{}", static_cast<const void*>(context), classKey);
}

// Class keys whose stored translation named an image the scene could not
// resolve: translated anew from then on.
auto& gStaleProgramFiles = *new std::unordered_set<std::string>();

// The stored translation of a class, unless marked stale.
std::shared_ptr<MdlProgramCode> StoredProgram(std::string const& classKey)
{
    {
        std::lock_guard lock(gProgramsMutex);
        if (gStaleProgramFiles.contains(classKey)) return nullptr;
    }
    auto code = LoadProgram(classKey);
    if (code) code->classKey = classKey;
    return code;
}

void ObserveClass(mdl::Context const& context, std::string const& classKey, mi::neuraylib::ITransaction* transaction,
                  mi::neuraylib::ICompiled_material const* material, ProgramEvents* events)
{
    const std::string key = RegistryKey(&context, classKey);
    std::promise<std::shared_ptr<const MdlProgramCode>> promise;
    {
        std::lock_guard lock(gProgramsMutex);
        if (gPrograms.contains(key)) return;
        gPrograms.emplace(key, promise.get_future().share());
    }
    std::shared_ptr<const MdlProgramCode> code;
    try {
        code = StoredProgram(classKey);
        if (!code) {
            auto translated = TranslateProgram(context, transaction, material, TextureSpacesOfClassKey(classKey));
            translated->classKey = classKey;
            SaveProgram(classKey, *translated);
            code = translated;
        }
    } catch (std::exception const& e) {
        auto failed = std::make_shared<MdlProgramCode>();
        failed->error = e.what();
        code = failed;
    }
    promise.set_value(code);
    if (prism::load_profile::Enabled()) {
        size_t lookups = 0;
        for (size_t at = code->code.find("_3d("); at != std::string::npos; at = code->code.find("_3d(", at + 4))
            ++lookups;
        prism::load_profile::Mark("gpu.program",
            std::format("translate_ms={:.1f} code_kb={} ok={} early=1 disk={} lookups_3d={} digest={}",
                        code->translateSeconds * 1e3, code->code.size() >> 10, code->success ? 1 : 0,
                        code->fromDisk ? 1 : 0, lookups,
                        code->digest.substr(0, 12)));
    }
    if (!code->success || !events) return;
    events->ready(code);
}

// Classes are translated early while some renderer's device listens.
[[maybe_unused]] const bool gEarlyTranslationHook = [] {
    ProgramEvents::SetActivityHook([](bool active) {
        if (active) mdl::SetClassObserver(ObserveClass);
        else mdl::SetClassObserver(nullptr);
    });
    return true;
}();

} // namespace

std::shared_ptr<const MdlProgramCode> ProgramCodeFor(mdl::CompiledProgram const& program)
{
    const std::string key = program.class_key.empty() ? std::string()
                                                      : RegistryKey(program.owner_identity, program.class_key);
    std::promise<std::shared_ptr<const MdlProgramCode>> promise;
    if (!key.empty()) {
        ProgramFuture found;
        {
            std::lock_guard lock(gProgramsMutex);
            if (auto it = gPrograms.find(key); it != gPrograms.end()) found = it->second;
            else gPrograms.emplace(key, promise.get_future().share());
        }
        if (found.valid()) {
            auto code = found.get();
            if (code && code->success) return code;
            // A failed early translation is tried again from the stored class.
            std::lock_guard lock(gProgramsMutex);
            gPrograms.erase(key);
            return ProgramCodeFor(program);
        }
    }
    auto translate = [&]() -> std::shared_ptr<const MdlProgramCode> {
        auto failed = std::make_shared<MdlProgramCode>();
        mdl::Context const* context = program.owner_identity;
        if (!context || program.compiled_material_name.empty()) {
            failed->error = "program has no compiled class";
            return failed;
        }
        mi::base::Handle<mi::neuraylib::IScope> scope(context->get_database()->get_global_scope());
        mi::base::Handle<mi::neuraylib::ITransaction> transaction(scope->create_transaction());
        std::shared_ptr<const MdlProgramCode> code;
        {
            mi::base::Handle<const mi::neuraylib::ICompiled_material> compiled(
                transaction->access<mi::neuraylib::ICompiled_material>(program.compiled_material_name.c_str()));
            if (!compiled) failed->error = "compiled class missing";
            else if (!(code = StoredProgram(program.class_key))) {
                auto translated = TranslateProgram(*context, transaction.get(), compiled.get(),
                                                   TextureSpacesOfClassKey(program.class_key));
                translated->classKey = program.class_key;
                SaveProgram(program.class_key, *translated);
                code = translated;
            }
        }
        transaction->commit();
        if (prism::load_profile::Enabled() && code)
            prism::load_profile::Mark("gpu.program", std::format("translate_ms={:.1f} code_kb={} ok={} early=0",
                                                                 code->translateSeconds * 1e3, code->code.size() >> 10,
                                                                 code->success ? 1 : 0));
        return code ? code : failed;
    };
    std::shared_ptr<const MdlProgramCode> code;
    try {
        code = translate();
    } catch (std::exception const& e) {
        auto failed = std::make_shared<MdlProgramCode>();
        failed->error = e.what();
        code = failed;
    }
    if (!key.empty()) {
        promise.set_value(code);
        if (!code->success) {
            std::lock_guard lock(gProgramsMutex);
            gPrograms.erase(key);
        }
    }
    return code;
}

void MarkStale(mdl::Context const* context, std::string const& classKey)
{
    std::lock_guard lock(gProgramsMutex);
    gStaleProgramFiles.insert(classKey);
    gPrograms.erase(RegistryKey(context, classKey));
}

} // namespace prism::material::mdl_gpu
