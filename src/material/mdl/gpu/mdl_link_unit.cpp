// The link unit of a material set: every distinct compiled class translated
// together with the HLSL backend, with a dispatch on the program index
// (MdlShaderCode with perProgram false).

#include "material/mdl/adapt_normal.h"
#include "material/mdl/gpu/hlsl_dispatch_codegen.h"
#include "material/mdl/gpu/link_unit_reuse.h"
#include "material/mdl/gpu/mdl_gpu_programs.h"
#include "material/mdl/gpu/program_disk_cache.h"
#include "material/mdl/gpu/program_traits.h"
#include "material/mdl/mdl_material.h"
#include "material/mdl/texture_runtime.h"
#include "material/program/gpu_program_code.h"
#include "material/program/program_producers.h"
#include "cache/cache.h"
#include "cache/disk_guard.h"
#include "cache/store.h"
#include "core/utf8_path.h"

#include <tbb/parallel_for.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <optional>
#include <mutex>
#include <unordered_map>
#include "core/numeric_locale.h"

namespace prism::material::mdl_gpu {

namespace {

std::mutex gStructuralKeysMutex;
// Program identity -> structural key. Programs are immutable.
auto& gStructuralKeys = *new std::map<std::pair<std::string, int>, std::string>();

// Link-unit translations kept in this process (StoredLinkUnit): what the
// programs decide, none of their materials' arguments.
std::mutex gUnitsMutex;
auto& gUnits = *new std::vector<std::pair<std::string, std::shared_ptr<const StoredLinkUnit>>>();
constexpr size_t kMaxUnits = 4;

// The programs a translation depends on, in order; empty: not cached (a
// program without a class key).
std::string UnitKey(mdl::Context const* context, std::vector<mdl::CompiledProgram const*> const& programs,
                    int textureSpaces)
{
    std::string key = std::format("{}|{}", static_cast<const void*>(context), textureSpaces);
    for (auto const* program : programs) {
        if (program->class_key.empty()) return {};
        key += std::format("|{}:{}", program->class_key.size(), program->class_key);
    }
    return key;
}

std::shared_ptr<const StoredLinkUnit> FindUnit(std::string const& key)
{
    // The translations name the database's textures; a new database keeps none.
    static std::once_flag hookRegistered;
    std::call_once(hookRegistered, [] {
        AddProgramShutdownHook([] {
            std::lock_guard lock(gUnitsMutex);
            gUnits.clear();
        });
    });
    std::lock_guard lock(gUnitsMutex);
    for (auto it = gUnits.begin(); it != gUnits.end(); ++it)
        if (it->first == key) {
            std::rotate(it, it + 1, gUnits.end()); // the last used go last
            return gUnits.back().second;
        }
    return nullptr;
}

void KeepUnit(std::string const& key, std::shared_ptr<const StoredLinkUnit> unit)
{
    std::lock_guard lock(gUnitsMutex);
    if (gUnits.size() >= kMaxUnits) gUnits.erase(gUnits.begin());
    gUnits.emplace_back(key, std::move(unit));
}

void DropUnit(std::string const& key)
{
    std::lock_guard lock(gUnitsMutex);
    std::erase_if(gUnits, [&](auto const& entry) { return entry.first == key; });
}

MdlShaderCode LinkUnitCode(std::vector<MDLMaterial const*> const& materials)
{
    prism::ScopedCNumericLocale numericLocale;
    MdlShaderCode result;
    result.materials.resize(materials.size());
    result.textures.resize(1); // invalid texture
    result.textureResults = kGpuTextureResults;

    // Distinct programs, in first-use order.
    std::vector<mdl::CompiledProgram const*> programs;
    std::unordered_map<mdl::CompiledProgram const*, uint32_t> programIndex;
    mdl::Context const* context = nullptr;
    for (size_t i = 0; i < materials.size(); ++i) {
        auto& record = result.materials[i];
        MDLMaterial const* material = materials[i];
        if (!material || !material->is_valid()) { record.error = kInvalidMdlMaterialError; continue; }
        auto const& target = material->get_target_code();
        auto const* program = target.program.get();
        if (!program || program->compiled_material_name.empty()) {
            record.error = "program has no compiled class";
            continue;
        }
        if (program->builtin_resources) {
            record.error = "program uses the SDK resource handler";
            continue;
        }
        if (context && program->owner_identity != context) {
            record.error = "materials of different MDL contexts";
            continue;
        }
        context = program->owner_identity;
        auto [found, inserted] = programIndex.emplace(program, uint32_t(programs.size()));
        if (inserted) programs.push_back(program);
        record.program = found->second;
        record.valid = true;
        record.constantCutout = material->constant_cutout();
        record.reflectionOnly = material->reflectionOnly();
        record.refractionOnly = program->refraction_only;
        record.setsNormals = program->sets_normals;
        record.dispersive = material->dispersive();
        record.thinWall = material->thinTransmissive();
        record.mayMatchIndex = material->mayMatchIndex();
        record.smoothGlassIor = material->smoothGlassIor();
        record.diffuseEmission = material->diffuseEmission();
        record.smoothLobes = material->smoothLobes();
        record.smoothRefractionIor = material->smoothRefractionIor();
        record.smoothRefractionDispersion = material->smoothRefractionDispersion();
    }
    result.programCount = uint32_t(programs.size());
    if (programs.empty()) {
        result.code = GenerateDispatch({}, {}, {}) + GenerateSceneData(nullptr);
        result.success = true;
        return result;
    }

    mi::base::Handle<mi::neuraylib::IScope> scope(context->get_database()->get_global_scope());
    mi::base::Handle<mi::neuraylib::ITransaction> transaction(scope->create_transaction());
    mi::base::Handle<mi::neuraylib::IMdl_execution_context> executionContext(
        context->get_factory()->create_execution_context());
    mi::base::Handle<mi::neuraylib::IMdl_backend_api> backendApi(
        context->get_neuray()->get_api_component<mi::neuraylib::IMdl_backend_api>());
    mi::base::Handle<mi::neuraylib::IMdl_backend> backend(backendApi->get_backend(
        mi::neuraylib::IMdl_backend_api::MB_HLSL));
    // The programs' compiled classes, read from the transaction: released
    // before it commits or aborts, as the database requires of its elements.
    std::vector<mi::base::Handle<const mi::neuraylib::ICompiled_material>> compiledClasses;
    auto fail = [&](std::string message) {
        result.success = false;
        result.error = std::move(message);
        // Shaders still need the dispatch functions; every material is invalid.
        result.code = GenerateDispatch({}, {}, {}) + GenerateSceneData(nullptr);
        compiledClasses.clear();
        transaction->abort();
        return result;
    };
    if (!backend) return fail("HLSL backend unavailable");
    // The sets the programs read: a link unit translates them all for the most.
    int textureSpaces = 1;
    for (auto const* program : programs) textureSpaces = std::max(textureSpaces, TextureSpacesOfClassKey(program->class_key));
    bool setsNormals = false, hair = false;
    for (auto const* program : programs) {
        mi::base::Handle<const mi::neuraylib::ICompiled_material> compiled(
            transaction->access<mi::neuraylib::ICompiled_material>(program->compiled_material_name.c_str()));
        setsNormals = setsNormals || mdl::SetsNormals(compiled.get());
        hair = hair || mdl::HasHairBsdf(compiled.get());
    }
    ConfigureHlslBackend(backend.get(), textureSpaces, setsNormals, hair);
    result.textureSpaces = uint32_t(textureSpaces);

    // Merge structurally identical programs; their structural keys, in order.
    std::vector<std::string> uniqueKeys;
    {
        // Programs whose structural key is neither known nor stored are
        // translated alone for it: all at once (as ProgramCodes does), not
        // one after the other in the loop below, which then finds them done.
        {
            std::vector<mdl::CompiledProgram const*> unkeyed;
            for (auto const* program : programs) {
                const auto cacheKey = std::make_pair(program->identity + "|" + program->compiled_material_name, 0);
                {
                    std::lock_guard lock(gStructuralKeysMutex);
                    if (gStructuralKeys.contains(cacheKey)) continue;
                }
                std::error_code ignored;
                if (program->identity.find(':') != std::string::npos &&
                    std::filesystem::exists(StructuralKeyFile(program->identity), ignored))
                    continue;
                unkeyed.push_back(program);
            }
            if (unkeyed.size() > 1)
                tbb::parallel_for(size_t(0), unkeyed.size(), [&](size_t i) { (void)ProgramCodeFor(*unkeyed[i]); });
        }
        std::map<std::string, uint32_t> canonical;
        std::vector<uint32_t> remap(programs.size());
        std::vector<mdl::CompiledProgram const*> unique;
        uniqueKeys.clear();
        for (size_t p = 0; p < programs.size(); ++p) {
            const auto cacheKey = std::make_pair(programs[p]->identity + "|" +
                programs[p]->compiled_material_name, 0);
            std::string key;
            {
                std::lock_guard lock(gStructuralKeysMutex);
                if (auto found = gStructuralKeys.find(cacheKey); found != gStructuralKeys.end())
                    key = found->second;
            }
            const auto keyFile = StructuralKeyFile(programs[p]->identity);
            const bool persistent = programs[p]->identity.find(':') != std::string::npos;
            if (key.empty() && persistent) {
                std::ifstream file(keyFile);
                std::getline(file, key);
                if (!key.empty()) {
                    prism::cache::Touch(keyFile);
                    std::lock_guard lock(gStructuralKeysMutex);
                    gStructuralKeys.emplace(cacheKey, key);
                }
            }
            if (key.empty()) {
                // The program translated alone (usually early, while its
                // material compiled) gives the structural key.
                auto alone = ProgramCodeFor(*programs[p]);
                if (alone && alone->success) {
                    key = alone->digest;
                    if (const char* dir = Utf8Getenv("PRISM_GPU_DUMP_PROGRAMS"); dir && *dir)
                        std::ofstream(Utf8Path(dir) / std::format("program{}.hlsl", p)) << alone->code;
                } else {
                    mi::base::Handle<const mi::neuraylib::ICompiled_material> compiled(
                        transaction->access<mi::neuraylib::ICompiled_material>(
                            programs[p]->compiled_material_name.c_str()));
                    if (compiled)
                        key = StructuralKey(backend.get(), transaction.get(), executionContext.get(),
                                            compiled.get(), TraitsOf(compiled.get()));
                    if (!key.empty()) key = Digest(key);
                }
                if (key.empty()) key = "unique:" + programs[p]->compiled_material_name;
                else {
                    if (persistent) {
                        // Optional: a missing key file only costs a
                        // translation on the next run. Written under a
                        // temporary name and renamed into place.
                        const std::string line = key + '\n';
                        auto ticket = prism::cache::BeginListedWrite(keyFile, line.size(),
                                                                     prism::cache::WriteClass::Optional);
                        if (ticket.write()) {
                            std::error_code ignored;
                            std::filesystem::create_directories(keyFile.parent_path(), ignored);
                            const auto temporary = prism::cache::TemporaryPath(keyFile);
                            bool wrote = false;
                            {
                                std::ofstream out(temporary, std::ios::trunc);
                                out << line;
                                out.flush();
                                wrote = bool(out);
                            }
                            if (wrote) std::filesystem::rename(temporary, keyFile, ignored);
                            if (!wrote || ignored) std::filesystem::remove(temporary, ignored);
                            else ticket.Written(line.size());
                        }
                    }
                }
                std::lock_guard lock(gStructuralKeysMutex);
                gStructuralKeys.emplace(cacheKey, key);
            }
            auto [found, inserted] = canonical.emplace(key, uint32_t(unique.size()));
            if (inserted) {
                unique.push_back(programs[p]);
                uniqueKeys.push_back(std::move(key));
            }
            remap[p] = found->second;
        }
        for (auto& record : result.materials)
            if (record.valid) record.program = remap[record.program];
        programs = std::move(unique);
        result.programCount = uint32_t(programs.size());
    }

    // Programs whose emission light samples evaluate (prism_mdl_*_emitter).
    std::vector<bool> emitters(programs.size(), false);
    for (size_t i = 0; i < materials.size(); ++i)
        if (result.materials[i].valid && materials[i]->variesEmission() &&
            result.materials[i].program < emitters.size()) {
            emitters[result.materials[i].program] = true;
            result.varyingEmitters = true;
        }
    for (size_t i = 0; i < materials.size(); ++i)
        if (result.materials[i].valid && materials[i]->mayEnterInterior()) result.nestedDielectrics = true;
    // Programs of thin walls and smooth glass, which shadow rays and
    // manifold next-event estimation sample (prism_mdl_*_thin).
    std::vector<bool> thinWalls(programs.size(), false);
    for (size_t i = 0; i < materials.size(); ++i)
        if (result.materials[i].valid && (result.materials[i].thinWall || result.materials[i].smoothGlassIor > 0.0f) &&
            result.materials[i].program < thinWalls.size())
            thinWalls[result.materials[i].program] = true;

    std::vector<std::array<bool, kEntryPointCount>> present(programs.size());
    std::vector<ProgramTraits> traits(programs.size());
    compiledClasses.resize(programs.size());
    for (size_t p = 0; p < programs.size(); ++p) {
        compiledClasses[p] = mi::base::Handle<const mi::neuraylib::ICompiled_material>(
            transaction->access<mi::neuraylib::ICompiled_material>(programs[p]->compiled_material_name.c_str()));
        if (!compiledClasses[p]) return fail("compiled class missing for program " + std::to_string(p));
        traits[p] = TraitsOf(compiledClasses[p].get());
    }

    // The translation kept in this process for these classes (material edits
    // that keep the programs translate nothing).
    const std::string keptKey = UnitKey(context, programs, textureSpaces);
    // The stored translation of an interchangeable set (gpu-link-units): the
    // programs' structural keys in order, the entries asked of each, the
    // texture coordinate sets and whether the backend adapts normals (a
    // program that sets none translates alone as in a set without normals).
    // Programs without a structural key are not stored.
    std::string unitKey = std::format("texture-spaces-{}|sets-normals-{}", textureSpaces, setsNormals ? 1 : 0);
    for (size_t p = 0; p < programs.size() && !unitKey.empty(); ++p) {
        if (uniqueKeys[p].starts_with("unique:")) {
            unitKey.clear();
            break;
        }
        unitKey += "|" + uniqueKeys[p] + ":";
        for (size_t e = 0; e < kEntryPointCount; ++e) unitKey += NeedsEntry(traits[p], e) ? '1' : '0';
    }
    // The link unit's own textures, prepared (images) or held (BSDF data).
    auto prepareTextures = [&](StoredLinkUnit const& unit, std::vector<MdlTexture>* out, std::string* error) {
        for (size_t i = 0; i < unit.textures.size(); ++i) {
            auto const& stored = unit.textures[i];
            MdlTexture texture;
            if (!stored.image) {
                texture.kind = MdlTexture::Kind::BsdfData;
                texture.values = stored.values ? stored.values->data() : nullptr;
                texture.owner = stored.values;
                texture.width = stored.width; texture.height = stored.height; texture.depth = stored.depth;
                texture.components = stored.components;
            } else {
                mdl::NativeTextureRuntime::ResourceView view;
                std::string why;
                if (!mdl::NativeTextureRuntime::PrepareDatabaseTexture(stored.name.c_str(), transaction.get(), &view,
                                                                       &why)) {
                    *error = "texture " + std::to_string(i + 1) + ": " + why;
                    return false;
                }
                texture.kind = MdlTexture::Kind::Image;
                texture.tiled = view.tiled;
                texture.tiles = std::move(view.tiles);
            }
            out->push_back(std::move(texture));
        }
        return true;
    };
    // A kept or stored translation may name an image that left the database
    // with an earlier scene: these programs are then translated anew.
    std::vector<MdlTexture> unitTextures;
    const LinkUnitStores<StoredLinkUnit> stores{
        FindUnit,
        [](std::string const& key) -> std::shared_ptr<const StoredLinkUnit> {
            auto stored = LoadLinkUnit(key);
            return stored ? std::make_shared<const StoredLinkUnit>(std::move(*stored)) : nullptr;
        },
        KeepUnit,
        DropUnit,
    };
    std::shared_ptr<const StoredLinkUnit> unit = ReuseLinkUnit<StoredLinkUnit>(
        stores, keptKey, unitKey, programs.size() * kEntryPointCount, [&](StoredLinkUnit const& candidate) {
            unitTextures.clear();
            std::string ignored;
            if (prepareTextures(candidate, &unitTextures, &ignored)) return true;
            unitTextures.clear();
            return false;
        });
    if (unit) {
        for (size_t p = 0; p < programs.size(); ++p)
            for (size_t e = 0; e < kEntryPointCount; ++e)
                present[p][e] = unit->present[p * kEntryPointCount + e] != 0;
    } else {
        mi::base::Handle<mi::neuraylib::ILink_unit> linkUnit(
            backend->create_link_unit(transaction.get(), executionContext.get()));
        if (!linkUnit) return fail("cannot create link unit: " + MessagesOf(executionContext.get()));

        std::vector<std::string> names(programs.size() * kEntryPointCount);
        for (size_t p = 0; p < programs.size(); ++p) {
            auto const& compiled = compiledClasses[p];
            std::vector<mi::neuraylib::Target_function_description> descs;
            std::vector<size_t> entries;
            for (size_t e = 0; e < kEntryPointCount; ++e) {
                present[p][e] = false;
                if (!NeedsEntry(traits[p], e)) continue;
                names[p * kEntryPointCount + e] = ProgramFunction(uint32_t(p), EntryIndex(e));
                descs.emplace_back(EntryPath(traits[p], e), names[p * kEntryPointCount + e].c_str());
                entries.push_back(e);
            }
            if (linkUnit->add_material(compiled.get(), descs.data(),
                                       descs.size(), executionContext.get()) != 0)
                return fail(std::format("add_material failed for program {}: {}", p,
                                        MessagesOf(executionContext.get())));
            for (size_t i = 0; i < entries.size(); ++i)
                present[p][entries[i]] = descs[i].function_index != ~mi::Size(0);
        }

        const auto translateStart = std::chrono::steady_clock::now();
        mi::base::Handle<const mi::neuraylib::ITarget_code> code(
            backend->translate_link_unit(linkUnit.get(), executionContext.get()));
        result.translateSeconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - translateStart).count();
        linkUnit.reset();
        if (!code) return fail("translate_link_unit failed: " + MessagesOf(executionContext.get()));
        if (code->get_light_profile_count() > 1 || code->get_bsdf_measurement_count() > 1)
            return fail("light profiles and measured BSDFs are not supported on GPU devices");

        auto translated = std::make_shared<StoredLinkUnit>();
        for (mi::Size i = 1; i < code->get_texture_count(); ++i) {
            StoredLinkUnit::Texture texture;
            const auto shape = code->get_texture_shape(i);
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
            } else if (shape == mi::neuraylib::ITarget_code::Texture_shape_2d) {
                const char* name = code->get_texture(i);
                texture.name = name ? name : "";
            } else {
                return fail(UnsupportedTextureShape(shape, code->get_texture(i)));
            }
            translated->textures.push_back(std::move(texture));
        }
        for (mi::Size i = 0; i < code->get_ro_data_segment_count(); ++i) {
            if (i > 0) return fail("multiple read-only data segments");
            const char* data = code->get_ro_data_segment_data(i);
            translated->roData.assign(data, data + code->get_ro_data_segment_size(i));
        }
        translated->targetCode = code->get_code();
        translated->stringConstants.assign(code->get_string_constant_count(), std::string());
        for (mi::Size i = 1; i < code->get_string_constant_count(); ++i)
            if (const char* name = code->get_string_constant(i)) translated->stringConstants[i] = name;
        translated->sceneData = GenerateSceneData(code.get());
        translated->present.resize(programs.size() * kEntryPointCount);
        for (size_t p = 0; p < programs.size(); ++p)
            for (size_t e = 0; e < kEntryPointCount; ++e)
                translated->present[p * kEntryPointCount + e] = present[p][e] ? 1 : 0;
        std::string error;
        unitTextures.clear();
        if (!prepareTextures(*translated, &unitTextures, &error)) return fail(error);
        SaveLinkUnit(unitKey, *translated);
        if (!keptKey.empty()) KeepUnit(keptKey, translated);
        unit = std::move(translated);
    }
    for (size_t p = 0; p < programs.size(); ++p) {
        result.media = result.media || present[p][E_VOLUME_ABSORPTION] || present[p][E_VOLUME_SCATTERING];
        result.mediumScattering =
            result.mediumScattering || (present[p][E_VOLUME_SCATTERING] && !traits[p].scatteringZero);
    }
    // Textures of the link unit itself come first, so its indices are used as is.
    for (auto& texture : unitTextures) result.textures.push_back(std::move(texture));

    // Argument textures, deduplicated by their prepared resources.
    std::map<std::vector<const void*>, uint32_t> textureIndex;
    auto addTexture = [&](mdl::NativeTextureRuntime::ResourceView const& view) -> uint32_t {
        std::vector<const void*> key;
        if (view.values) key.push_back(view.owner.get());
        for (auto const& [tile, resource] : view.tiles) key.push_back(resource.get());
        if (key.empty()) return 0;
        auto [found, inserted] = textureIndex.emplace(key, uint32_t(result.textures.size()));
        if (inserted) {
            MdlTexture texture;
            if (view.values) {
                texture.kind = MdlTexture::Kind::BsdfData;
                texture.owner = view.owner; texture.values = view.values;
                texture.width = view.width; texture.height = view.height;
                texture.depth = view.depth; texture.components = view.components;
            } else {
                texture.kind = MdlTexture::Kind::Image;
                texture.tiled = view.tiled;
                texture.tiles = view.tiles;
            }
            result.textures.push_back(std::move(texture));
        }
        return found->second;
    };

    for (size_t i = 0; i < materials.size(); ++i) {
        auto& record = result.materials[i];
        if (!record.valid) continue;
        auto const& target = materials[i]->get_target_code();
        // Argument blocks start 16-byte aligned so every element keeps its
        // native alignment relative to the block start.
        result.argumentBlocks.resize((result.argumentBlocks.size() + 15) & ~size_t(15));
        record.argBlockOffset = uint32_t(result.argumentBlocks.size());
        auto const* block = target.argument_data();
        if (!block || block->get_size() == 0) continue;
        std::vector<char> bytes(block->get_data(), block->get_data() + block->get_size());
        mi::base::Handle<mi::neuraylib::ITarget_value_layout const> layout(
            target.program->target_code->get_argument_block_layout(0));
        auto const* runtime = target.binding ? target.binding->texture_runtime.get() : nullptr;
        bool resourcesOk = true;
        if (layout) {
            RemapResources(layout.get(), mi::neuraylib::Target_value_layout_state(),
                bytes.data(), bytes.size(),
                [&](mi::neuraylib::IValue::Kind kind, uint32_t index) -> uint32_t {
                    if (index == 0) return 0;
                    if (kind != mi::neuraylib::IValue::VK_TEXTURE || !runtime ||
                        index >= runtime->resourceCount()) {
                        resourcesOk = false;
                        return 0;
                    }
                    const auto view = runtime->resource(index);
                    if (view.invalid()) return 0;
                    const uint32_t mapped = addTexture(view);
                    if (!mapped) resourcesOk = false;
                    return mapped;
                });
        }
        if (!resourcesOk) {
            record.valid = false;
            record.error = "argument resource without a prepared texture";
            continue;
        }
        result.argumentBlocks.insert(result.argumentBlocks.end(), bytes.begin(), bytes.end());
    }
    // Shaders read the blocks as 32-bit words.
    result.argumentBlocks.resize(std::max<size_t>(16, (result.argumentBlocks.size() + 15) & ~size_t(15)));

    result.roData = unit->roData;
    result.roData.resize(std::max<size_t>(16, (result.roData.size() + 15) & ~size_t(15)));

    result.targetCode = unit->targetCode;
    // Coefficients the compiled materials keep as calls may still translate to
    // the constant black (as for programs translated alone, ProgramUsesMedium):
    // only programs whose generated coefficients are not black have a medium.
    if (result.media) {
        result.media = result.mediumScattering = false;
        for (size_t p = 0; p < programs.size(); ++p) {
            const bool scatters = present[p][E_VOLUME_SCATTERING] && !traits[p].scatteringZero &&
                prism::material::GeneratedFunctionNonZero(result.targetCode,
                    ProgramFunction(uint32_t(p), E_VOLUME_SCATTERING) + "(");
            const bool absorbs = present[p][E_VOLUME_ABSORPTION] &&
                prism::material::GeneratedFunctionNonZero(result.targetCode,
                    ProgramFunction(uint32_t(p), E_VOLUME_ABSORPTION) + "(");
            result.media = result.media || absorbs || scatters;
            result.mediumScattering = result.mediumScattering || scatters;
        }
    }
    result.stringConstants = unit->stringConstants;
    result.sceneData = unit->sceneData;
    result.code = result.targetCode + "\n// ---- Prism material dispatch ----\n" + GenerateDispatch(present, traits, emitters, false, thinWalls) +
        result.sceneData;
    result.phaseLobes = GeneratesPhaseLobes(result.code);
    if (result.varyingEmitters) result.code = "#define PRISM_VARYING_EMITTERS 1\n" + result.code;
    if (!result.nestedDielectrics) result.code = "#define PRISM_NESTED_DIELECTRICS 0\n" + result.code;
    for (size_t p = 0; p < programs.size(); ++p) {
        std::vector<std::array<bool, kEntryPointCount>> only(programs.size());
        for (auto& row : only) row.fill(false);
        only[p] = present[p];
        // A callable answers light samples whatever the material set (as a
        // program translated alone): every program with an EDF.
        std::vector<bool> emits(programs.size(), false);
        emits[p] = present[p][E_EDF] || present[p][E_BACK_EDF];
        result.programDispatch.push_back(std::format("\n// ---- Prism material dispatch: program {} ----\n", p) +
                                         GenerateDispatch(only, traits, emits));
    }
    compiledClasses.clear();
    transaction->commit();
    result.success = true;
    return result;
}

} // namespace

} // namespace prism::material::mdl_gpu

namespace prism::material {

MdlShaderCode GenerateMdlShaderCode(std::vector<Material const*> const& materials)
{
    std::vector<MDLMaterial const*> mdlMaterials(materials.size());
    for (size_t i = 0; i < materials.size(); ++i) mdlMaterials[i] = dynamic_cast<MDLMaterial const*>(materials[i]);
    return mdl_gpu::LinkUnitCode(mdlMaterials);
}

} // namespace prism::material
