// The material service's process-wide records (compiled materials, early
// associations, conversion artifacts), the converted documents it publishes,
// and Impl::Compile, which binds a template or compiles and records the result.
#include "material_service_impl.h"
#include "material/materialx/cached_document.h"
#include "material/materialx/loader.h"
#include "cache/disk_guard.h"
#include "core/exit_guard.h"

#include <algorithm>
#include <set>

namespace prism::materials {
using namespace service_detail;

namespace {

std::atomic<uint64_t> gResourcePublicationId{0};

bool IsTemplateValue(const prism::materialx::CapturedParameter& parameter)
{
    return prism::materialx::IsCompatibleTemplateValue(parameter);
}

uint64_t CurrentProcessIdValue()
{
#ifdef _WIN32
    return static_cast<uint64_t>(GetCurrentProcessId());
#else
    return static_cast<uint64_t>(getpid());
#endif
}

bool PublishImmutableTextUnmarked(const std::filesystem::path& cacheDir,
                                  const std::string& key, const std::string& text,
                                  std::filesystem::path* published)
{
    if (!published) return false;
    std::error_code error;
    std::filesystem::create_directories(cacheDir, error);
    if (error) return false;
    auto candidate = cacheDir / (key + ".mtlx");
#ifdef _WIN32
    // One publisher at a time: Windows refuses plain opens of a name while a
    // rename creates or replaces it, and MaterialX opens the document by name.
    const auto publication = prism::materialx::resource_detail::LockPublication(candidate);
#endif
    if (std::filesystem::exists(candidate, error) && !error) {
        std::ifstream input(candidate, std::ios::binary);
        const std::string existing((std::istreambuf_iterator<char>(input)), {});
        if (input && existing == text) { *published = candidate; return true; }
        // A corrupted or legacy colliding artifact is never consumed. Keep it
        // for diagnosis and publish this immutable payload under a unique name.
        candidate = cacheDir / (key + "-repair-" +
            std::to_string(CurrentProcessIdValue()) + "-" +
            std::to_string(gResourcePublicationId.fetch_add(1)) + ".mtlx");
    }
    auto ticket = prism::cache::BeginListedWrite(candidate, text.size(), prism::cache::WriteClass::Required);
    if (!ticket.write()) return false;
    const auto temporary = Utf8Path(Utf8(candidate) + "." +
        std::to_string(CurrentProcessIdValue()) + "." +
        std::to_string(gResourcePublicationId.fetch_add(1)) + ".tmp");
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    if (!out) { std::filesystem::remove(temporary, error); return false; }
    std::filesystem::rename(temporary, candidate, error);
    if (error) {
        std::ifstream input(candidate, std::ios::binary);
        const std::string existing((std::istreambuf_iterator<char>(input)), {});
        std::filesystem::remove(temporary, error);
        if (!input || existing != text) return false;
    }
    else ticket.Written(text.size());
    *published = candidate;
    return true;
}

} // namespace

namespace service_detail {

bool TemplateDebug() {
    const char* value = std::getenv("PRISM_MATERIAL_TEMPLATE_DEBUG");
    return value && *value && std::string_view(value) != "0";
}

// Protect cache publication and deduplicate material requests. Each compiler
// worker owns its transaction, backend and mutable generator state.
std::mutex gMaterialCacheMutex;
std::condition_variable gMaterialCacheCondition;
std::unordered_set<std::string> gMaterialCompiling;

// Target-code/material handles are owned by the process-lifetime MDL runtime.
// Retain this warm cache deliberately: destroying it from DLL/process teardown
// can release SDK interfaces after the runtime has detached under loader lock.
std::unordered_map<std::string, SharedCacheEntry>& gMaterialCache = *new std::unordered_map<std::string, SharedCacheEntry>();
std::unordered_map<std::string, std::string>& gMaterialCacheLatest = *new std::unordered_map<std::string, std::string>();
uint64_t gCacheClock = 0;
uint64_t gCacheEvictions = 0;

void TrimUnusedMaterialsLocked() {
    // The runtime's budget: the largest any renderer asked for.
    const uint64_t limit = prism::Runtime::Instance().settings().materialCacheMiB * 1024 * 1024;
    uint64_t unused = 0;
    std::vector<std::string> candidates;
    for (const auto& [key, entry] : gMaterialCache) {
        if (entry.material.use_count() == 1) {
            unused += entry.bytes;
            candidates.push_back(key);
        }
    }
    if (unused <= limit) return;
    std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
        return gMaterialCache.at(a).lastUse < gMaterialCache.at(b).lastUse;
    });
    for (const auto& key : candidates) {
        if (unused <= limit) break;
        const auto entry = gMaterialCache.find(key);
        unused -= entry->second.bytes;
        std::erase_if(gMaterialCacheLatest, [&](const auto& latest) { return latest.second == key; });
        gMaterialCache.erase(entry);
        ++gCacheEvictions;
    }
}

std::vector<EarlyCacheEntry>& gEarlyMaterialCache = *new std::vector<EarlyCacheEntry>();
constexpr size_t kEarlyMaterialCacheLimit = 2048;
std::atomic<uint64_t> gEarlyCacheReloadGeneration{0};
std::unordered_map<uint64_t, uint64_t> gAssociationReloadGenerations;
std::unordered_map<uint64_t,
    std::unordered_map<SdfPath, uint64_t, SdfPath::Hash>> gAssociationGenerations;
std::unordered_map<uint64_t, uint64_t> gAssociationScopeUsers;

std::unordered_map<uint64_t, EditedMaterials>& gEditedMaterials =
    *new std::unordered_map<uint64_t, EditedMaterials>();

std::vector<ConversionArtifact>& gConversionArtifacts = *new std::vector<ConversionArtifact>();

bool TemplateStructure(NetworkSnapshot graph, NetworkSnapshot* structure)
{
    return prism::materialx::CompatibleTemplateStructure(
        std::move(graph), structure);
}

std::string HashText(const std::string& text)
{
    return OIIO::SHA1::digest(text.data(), text.size());
}

// The document the cache holds for `key`; it stays while this process lives
// (src/cache/cache.h: MarkUsed).
bool PublishImmutableText(const std::filesystem::path& cacheDir,
                          const std::string& key, const std::string& text,
                          std::filesystem::path* published)
{
    // Listed before it is looked at, so that no trim removes a document found
    // here before it is returned (src/cache/store.h).
    prism::cache::MarkUsed(cacheDir / (key + ".mtlx"));
    if (!PublishImmutableTextUnmarked(cacheDir, key, text, published)) return false;
    prism::cache::MarkUsed(*published);
    return true;
}

} // namespace service_detail

bool MaterialService::Impl::PromoteEdited(const SdfPath& path,
                                          std::vector<service_detail::TemplateValueKey> const& values)
{
    if (!foldParameters || !promoteEdits || refold.contains(path)) return false;
    std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
    const auto found = gEditedMaterials.find(associationScope);
    if (found == gEditedMaterials.end() || !found->second.resolved.contains(path)) return false;
    found->second.promoted.insert(path);
    auto& kept = found->second.values[path];
    for (auto const& value : values)
        if (std::find(kept.begin(), kept.end(), value) == kept.end()) kept.push_back(value);
    return true;
}

std::vector<service_detail::TemplateValueKey> MaterialService::Impl::EditedValues(const SdfPath& path) const
{
    if (!foldParameters || refold.contains(path)) return {};
    std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
    const auto found = gEditedMaterials.find(associationScope);
    if (found == gEditedMaterials.end() || !found->second.promoted.contains(path)) return {};
    const auto values = found->second.values.find(path);
    return values == found->second.values.end() ? std::vector<service_detail::TemplateValueKey>{} : values->second;
}

void MaterialService::Impl::NoteResolved(const SdfPath& path)
{
    std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
    gEditedMaterials[associationScope].resolved.insert(path);
}

std::string MaterialService::Impl::CompiledKey(const std::string& artifactKey, bool editable) const
{
    return std::to_string(reinterpret_cast<std::uintptr_t>(context)) + "-" + artifactKey + "-" + identityKey +
        (editable ? "-editable" : "");
}

std::string MaterialService::Impl::RecipeKey(const Prepared& prepared)
{
    std::vector<std::string> kept;
    for (const auto& [node, parameter] : prepared.keptValues)
        kept.push_back(node.GetString() + "." + parameter.GetString());
    std::sort(kept.begin(), kept.end());
    kept.erase(std::unique(kept.begin(), kept.end()), kept.end());
    std::string recipe = prepared.foldParameters ? "fold" : "class";
    if (prepared.shareFoldedProgram) recipe += "-shared";
    recipe += "|kept";
    for (const auto& value : kept) recipe += " " + value;
    recipe += "|uniforms";
    for (const auto& uniform : prepared.keptClass.uniforms) recipe += " " + uniform;
    recipe += "|inputs";
    for (const auto& input : prepared.keptClass.inputs) recipe += " " + input;
    return HashText(recipe);
}

void MaterialService::Impl::PublishTemplate(const Prepared& prepared, const std::shared_ptr<MDLMaterial>& material)
{
    if (!material || !material->is_valid() || !prepared.earlyCacheEligible) return;
    const auto& target = material->get_target_code();
    NetworkSnapshot structure;
    std::vector<CompatibleBinding> bindings;
    bool compatible = TemplateStructure(prepared.network, &structure);
    if (compatible) compatible = prism::materialx::BuildCompatibleBindings(
        prepared.conversionNetwork, material->get_generated_uniforms(), &bindings);
    // Also when the compile itself folded nothing: the values pruning read
    // are in the program's structure, and no longer among its parameters.
    // An editable class may lack a parameter that nothing reads.
    if (compatible && (material->has_folded_parameters() || prepared.foldParameters || prepared.editable))
        compatible = target.program && prism::materialx::RecordFoldedBindings(
            prepared.network, target.program->parameters, material->folded_parameters(), &bindings);
    if (compatible && !bindings.empty()) {
        prism::materialx::CompatibleTemplateRegistry::Shared().publish(
            {context, libraries, mdlPath, std::move(structure),
             material, std::move(bindings), prepared.editable}, materialIdentity, recordScope);
        if (TemplateDebug()) std::cerr << "[MaterialTemplate] published "
            << prepared.path << " inputs="
            << material->get_generated_uniforms().size() << "\n";
    } else if (TemplateDebug()) {
        std::cerr << "[MaterialTemplate] rejected " << prepared.path
                  << " uniforms=" << material->get_generated_uniforms().size()
                  << " bindings=" << bindings.size() << "\n";
    }
}

void MaterialService::Impl::PublishEarlyLocked(const Prepared& prepared, const std::shared_ptr<Material>& material)
{
    if (!prepared.earlyCacheEligible || !material ||
        prepared.reloadGeneration !=
            gEarlyCacheReloadGeneration.load(std::memory_order_acquire)) return;
    {
        const auto& generations = gAssociationGenerations[associationScope];
        const auto found = generations.find(prepared.path);
        const uint64_t current = found == generations.end()
            ? 0 : found->second;
        if (gAssociationReloadGenerations[associationScope] !=
                prepared.associationReloadGeneration ||
            current != prepared.associationGeneration) return;
    }
    gEarlyMaterialCache.erase(std::remove_if(
        gEarlyMaterialCache.begin(), gEarlyMaterialCache.end(),
        [&](const EarlyCacheEntry& entry) {
            return entry.libraries == libraries && entry.mdlPath == mdlPath &&
                entry.materialIdentity == materialIdentity &&
                entry.resourceRevision == prepared.resourceRevision &&
                entry.resolverContext == prepared.resolverContext &&
                entry.editable == prepared.editable && entry.scope == recordScope &&
                entry.network == prepared.network;
        }), gEarlyMaterialCache.end());
    if (gEarlyMaterialCache.size() >= kEarlyMaterialCacheLimit)
        gEarlyMaterialCache.erase(gEarlyMaterialCache.begin());
    gEarlyMaterialCache.push_back({prepared.path, libraries, mdlPath, materialIdentity,
        prepared.resourceRevision,
        prepared.resolverContext, prepared.network, prepared.dependencies, material, prepared.editable,
        recordScope});
}

std::shared_ptr<Material> MaterialService::Impl::Compile(Prepared const& prepared,
                                                         bool* needsFallback,
                                                         std::vector<TemplateValueKey>* grownKeepSet)
{
    std::shared_ptr<Material> material = CompileImpl(prepared, needsFallback, grownKeepSet);
    if (material && !prepared.network.nodes.empty())
        if (auto* mdl = dynamic_cast<MDLMaterial*>(material.get()))
            mdl->markTangentFrame(prism::materialx::TangentFrameFree(prepared.network));
    if (material) NoteResolved(prepared.path);
    return material;
}

std::shared_ptr<Material> MaterialService::Impl::CompileImpl(Prepared const& prepared,
                                                             bool* needsFallback,
                                                             std::vector<TemplateValueKey>* grownKeepSet)
{
    if (!prepared.valid) return nullptr;
    prism::logging::ProblemScope problemScope(prepared.path.GetString());
    if (prepared.cached) {
        // A material another renderer of the process made: this one's notes miss it.
        if (materials.varyingEmitters)
            if (auto const* mdl = dynamic_cast<MDLMaterial const*>(prepared.cached.get()))
                mdl->noteTraits(*materials.varyingEmitters);
        std::lock_guard<std::mutex> lock(mutex);
        pathCache[prepared.path] = {prepared.source, prepared.cached,
            prepared.reloadGeneration, prepared.associationReloadGeneration,
            prepared.associationGeneration};
        return prepared.cached;
    }
    if (prepared.templatePrototype) {
        CompatibleTemplate templateValue{context, libraries, mdlPath, {},
            prepared.templatePrototype, prepared.templateBindings};
        prism::materialx::CompatibleBindResult bound;
        try {
            bound = prism::materialx::BindCompatibleTemplate(
                templateValue, prepared.network, *context,
                prepared.resolverContext,
                std::to_string(prepared.resourceRevision), CacheDir(),
                materials.varyingEmitters.get(), materials.untaggedColors);
        } catch (const std::exception& error) {
            bound.error = error.what();
        }
        textureBytes += bound.bytesRead;
        if (bound.material) {
                ++templateCacheHits;
                ++bindingCreations;
                auto material = std::move(bound.material);
                {
                    std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
                    PublishEarlyLocked(prepared, material);
                }
                const auto& published = material->get_target_code();
                if (published.fallbackTranslations ||
                    !published.textureFallbackReason.empty())
                    ++sdkTextureFallbacks;
                else if (published.binding && published.binding->texture_runtime)
                    ++customTextureTargets;
                std::lock_guard<std::mutex> lock(mutex);
                pathCache[prepared.path] = {prepared.source, material,
                    prepared.reloadGeneration,
                    prepared.associationReloadGeneration,
                    prepared.associationGeneration};
                return material;
        }
        if (TemplateDebug() && !bound.error.empty())
            std::cerr << "[MaterialTemplate] binding rejected "
                      << prepared.path << ": " << bound.error << "\n";
        if (needsFallback) *needsFallback = true;
        if (grownKeepSet && !bound.differingValues.empty()) {
            // Keeping what this material changed as arguments lets the
            // next edit of the same value bind instead of compiling.
            *grownKeepSet = bound.differingValues;
            for (const auto& binding : prepared.templateBindings)
                if (!binding.folded)
                    grownKeepSet->emplace_back(binding.node, binding.parameter);
        }
        return nullptr;
    }
    const std::string key = prepared.key + "#" + RecipeKey(prepared);
    {
        std::shared_ptr<Material> reused;
        {
            std::unique_lock<std::mutex> cacheLock(gMaterialCacheMutex);
            gMaterialCacheCondition.wait(cacheLock, [&] {
                return !gMaterialCompiling.count(key);
            });
            auto found = gMaterialCache.find(key);
            if (found != gMaterialCache.end() && found->second.xml == prepared.xml) {
                ++contentCacheHits;
                found->second.lastUse = ++gCacheClock;
                gMaterialCacheLatest[LatestKey(prepared.key)] = key;
                PublishEarlyLocked(prepared, found->second.material);
                reused = found->second.material;
            } else {
                gMaterialCompiling.insert(key);
            }
        }
        if (reused) {
            // The variants of this batch bind to this program, not to a
            // template another batch published since.
            PublishTemplate(prepared, std::dynamic_pointer_cast<MDLMaterial>(reused));
            std::lock_guard<std::mutex> lock(mutex);
            pathCache[prepared.path] = {prepared.source, reused,
                prepared.reloadGeneration, prepared.associationReloadGeneration,
                prepared.associationGeneration};
            return reused;
        }
    }
    const auto compilationStart = std::chrono::steady_clock::now();
    MDLMaterial::CompilationTimings timings;
    MDLMaterial::CompileSelector select;
    // Kept values are captured (node, parameter) pairs; the generated
    // uniforms that carry them are only known once generation ran.
    if (prepared.foldParameters) select = [&prepared](const GeneratedMDL& generated) {
        mdl::CompileSpecification specification;
        specification.foldParameters = true;
        specification.shareProgram = prepared.shareFoldedProgram;
        std::vector<CompatibleBinding> bindings;
        if (!prepared.keptValues.empty() && prism::materialx::BuildCompatibleBindings(
                prepared.conversionNetwork, generated.uniforms, &bindings))
            for (const auto& binding : bindings)
                if (std::find(prepared.keptValues.begin(), prepared.keptValues.end(),
                        TemplateValueKey(binding.node, binding.parameter)) !=
                    prepared.keptValues.end())
                    specification.keptUniforms.insert(binding.uniform);
        specification.keptUniforms.insert(prepared.keptClass.uniforms.begin(), prepared.keptClass.uniforms.end());
        return specification;
    };
    std::shared_ptr<MDLMaterial> candidate;
    prism::load_profile::Scope compileProfile("material.compile");
    // Pruning bakes constant inputs into the program's structure. Only folded
    // values may decide it: a later material binding a different value to a
    // folded input is rejected as a template variant, whereas one binding a
    // runtime argument (class compilation, a template's kept values) would
    // reach a pruned branch. Kept values count by input name, on any node.
    std::set<std::string> keptInputs;
    for (const auto& [node, parameter] : prepared.keptValues) keptInputs.insert(parameter.GetString());
    keptInputs.insert(prepared.keptClass.inputs.begin(), prepared.keptClass.inputs.end());
    if (DocumentLoader::PruneRules::FromEnvironment().log && (!prepared.foldParameters || !keptInputs.empty())) {
        std::string kept;
        for (const auto& name : keptInputs) kept += " " + name;
        std::cout << "[MaterialX] " << prepared.path.GetString()
                  << (prepared.foldParameters ? " keeps template values:" + kept : " not pruned (class compilation)")
                  << "\n";
    }
    DocumentLoader::PruneKeep pruneKeep(std::move(keptInputs), !prepared.foldParameters);
    try {
        candidate = prism::material::CompileMaterial(
            Utf8(prepared.mtlxPath), *context, libraries, mdlPath,
            materials, prepared.materialName, &timings, select, prepared.path.GetString());
    } catch (const std::exception& error) {
        {
            std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
            gMaterialCompiling.erase(key);
        }
        gMaterialCacheCondition.notify_all();
        ++failures;
        TF_WARN("[Hydra Material] MDL compile threw for %s: %s",
                prepared.path.GetText(), error.what());
        return nullptr;
    } catch (...) {
        {
            std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
            gMaterialCompiling.erase(key);
        }
        gMaterialCacheCondition.notify_all();
        ++failures;
        TF_WARN("[Hydra Material] MDL compile threw for %s",
                prepared.path.GetText());
        return nullptr;
    }
    compilationNanoseconds += std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - compilationStart).count();
    ++compilations;
    if (timings.foldedParameters) ++foldedCompilations;
    if (timings.persistentGenerationCacheHit) ++persistentGenerationCacheHits;
    generationCalls += timings.generationCalls;
    if (timings.templateCacheHit) ++templateCacheHits;
    generationNanoseconds += static_cast<int64_t>(timings.generationSeconds * 1.0e9);
    classCompilationNanoseconds += static_cast<int64_t>(
        timings.classCompilationSeconds * 1.0e9);
    nativeJitNanoseconds += static_cast<int64_t>(timings.nativeJitSeconds * 1.0e9);
    const auto& target = candidate->get_target_code();
    if (!target.cacheHit) ++nativeJits;
    else ++programCacheHits;
    if (prism::load_profile::Enabled()) {
        auto ms = [](double seconds) { return std::to_string(int(seconds * 1000.0)); };
        compileProfile.detail(prepared.path.GetString() +
            " load_ms=" + ms(timings.loadSeconds) +
            " generate_ms=" + ms(timings.generationSeconds - timings.loadSeconds) +
            " class_ms=" + ms(timings.classCompilationSeconds) +
            " jit_ms=" + ms(timings.nativeJitSeconds) +
            " program_wait_ms=" + ms(target.programWaitSeconds) +
            (target.cacheHit ? " program=reused" : " program=jit") +
            (timings.templateCacheHit ? " generation=cached" : ""));
    }
    sdkTranslationCalls += target.translationCalls;
    fallbackTranslations += target.fallbackTranslations;
    programWaitNanoseconds += static_cast<int64_t>(target.programWaitSeconds * 1.0e9);
    if (target.binding) ++bindingCreations;
    if(candidate->is_valid()) {
        if(target.binding && target.binding->texture_runtime) ++customTextureTargets;
        else if (target.fallbackTranslations ||
                 !target.textureFallbackReason.empty()) ++sdkTextureFallbacks;
    }
    PublishTemplate(prepared, candidate);
    if (!candidate->is_valid()) {
        ++failures;
        // An exit abandons compiles (core/exit_guard.h).
        if (!prism::exit_guard::Exiting())
            TF_WARN("[Hydra Material] MDL compile failed for %s; using its magenta error material",
                    prepared.path.GetText());
    }
    std::shared_ptr<Material> compiled = candidate;
    {
        std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
        auto [it, inserted] = gMaterialCache.emplace(
            key, SharedCacheEntry{prepared.xml, candidate,
                uint64_t(prepared.xml.size() + sizeof(MDLMaterial)) +
                    (target.program && target.program->target_code
                        ? target.program->target_code->get_code_size() : 0) +
                    (target.program ? target.program->ro_data_segment_size : 0) +
                    (target.binding && target.binding->argument_block
                        ? target.binding->argument_block->get_size() : 0),
                ++gCacheClock});
        if (!inserted && it->second.xml == prepared.xml) compiled = it->second.material;
        gMaterialCacheLatest[LatestKey(prepared.key)] = key;
        gMaterialCompiling.erase(key);
    }
    gMaterialCacheCondition.notify_all();
    {
        std::lock_guard<std::mutex> lock(mutex);
        pathCache[prepared.path] = {prepared.source, compiled,
            prepared.reloadGeneration, prepared.associationReloadGeneration,
            prepared.associationGeneration};
    }
    if (prepared.earlyCacheEligible) {
        std::lock_guard<std::mutex> cacheLock(gMaterialCacheMutex);
        PublishEarlyLocked(prepared, compiled);
    }
    return compiled;
}

} // namespace prism::materials
