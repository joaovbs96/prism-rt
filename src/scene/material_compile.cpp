// The scene's materials at commit: MaterialX documents compiled through MDL
// on a pool of workers, and the problems and declared outputs they report.

#include "scene_impl.h"

#include "document_textures.h"

#include "core/utf8_path.h"
#include "hydra/fallback_material.h"
#include "material/material_pipeline.h"
#include "material/materialx/loader.h"
#include "material/material_environment.h"

namespace prism {

using namespace scene_detail;

std::shared_ptr<Material> Scene::Impl::compile(MaterialEntry& entry)
{
    CompileJob job;
    if (auto material = prepareCompile(entry, job)) return material;
    runCompile(job);
    return finishCompile(job);
}

std::shared_ptr<Material> Scene::Impl::prepareCompile(MaterialEntry& entry, CompileJob& job)
{
    MaterialDesc const& desc = entry.desc;
    // A material with its texture (Diffuse and Emissive keep a pointer).
    struct Owned {
        std::unique_ptr<Texture<Color3>> texture;
        std::unique_ptr<Material> material;
    };
    auto own = [](std::unique_ptr<Texture<Color3>> texture, auto make) {
        auto owned = std::make_shared<Owned>();
        owned->texture = std::move(texture);
        owned->material = make(owned->texture.get());
        return std::shared_ptr<Material>(owned, owned->material.get());
    };
    const std::string label = desc.name.empty() ? std::string("(unnamed)") : desc.name;
    job.label = label;
    switch (desc.kind) {
    case MaterialDesc::Kind::Diffuse:
        return own(std::make_unique<ColorTexture>(desc.color), [&](Texture<Color3>* texture) -> std::unique_ptr<Material> {
            if (desc.displayColorPrimvar || desc.displayOpacityPrimvar ||
                prism::hydra::NormalizeFallbackOpacity(desc.opacity) < 1.0f)
                return std::make_unique<prism::hydra::FallbackMaterial>(texture, desc.opacity, desc.displayColorPrimvar,
                                                                        desc.displayOpacityPrimvar);
            return std::make_unique<Diffuse>(texture);
        });
    case MaterialDesc::Kind::Emissive:
        return own(std::make_unique<ColorTexture>(desc.color), [&](Texture<Color3>* texture) {
            return std::unique_ptr<Material>(std::make_unique<Emissive>(texture, desc.intensity));
        });
    case MaterialDesc::Kind::MaterialXFile:
    case MaterialDesc::Kind::MaterialXString:
        break;
    }
    try {
        RendererOptions const& options = context->options();
        job.libraries = options.materials.materialxLibraries;
        job.mdlPath = options.materials.materialxMdlPath.empty() ? job.libraries + "/mdl"
                                                                 : options.materials.materialxMdlPath;
        // Named once on stderr; every material then renders with the error material.
        const std::string environment = materials::CheckMaterialEnvironment(job.libraries, job.mdlPath);
        if (!environment.empty()) {
            job.failure = "the MaterialX libraries or the MDL SDK are unavailable (see the error above)";
        } else {
            mdl::Context& mdlContext = materials::SharedMdlContext();
            if (!mdlContext.is_valid()) throw std::runtime_error(mdlContext.get_error());
            job.mdlContext = &mdlContext;
            job.settings = context->materialSettings();
            if (images) images->bind(job.settings, mdlContext);
            job.path = desc.path;
            job.materialName = desc.materialName;
            job.converted = entry.converted;
            job.outputs = desc.outputs;
            job.sceneOutputs = this->options.materialOutputs;
            if (desc.kind == MaterialDesc::Kind::MaterialXString)
                job.path = Utf8(materialx::PublishMaterialXDocument(desc.document,
                                                                    job.settings.cacheDirectory / "materials", "api_"));
            else if (!std::filesystem::exists(Utf8Path(job.path)))
                Throw(ErrorCode::NotFound, "MaterialX document '" + job.path + "' does not exist");
            job.isVolume = desc.kind == MaterialDesc::Kind::MaterialXString
                               ? material::VolumeShader::IsVolumeMaterial(desc.document, desc.materialName)
                               : material::VolumeShader::IsVolumeMaterialFile(job.path, desc.materialName);
            if (job.isVolume)
                job.grey = own(std::make_unique<ColorTexture>(Color3(0.5f)), [](Texture<Color3>* texture) {
                    return std::unique_ptr<Material>(std::make_unique<Diffuse>(texture));
                });
            // The MDL SDK's configuration changes here, before any worker
            // compiles (as MaterialService::Prefetch).
            if (!desc.searchPath.empty()) mdlContext.add_resource_path(desc.searchPath);
            if (!job.converted) {
                const std::filesystem::path cache = job.settings.cacheDirectory / "materials";
                std::vector<std::filesystem::path> searchPaths;
                if (!desc.searchPath.empty()) searchPaths.push_back(Utf8Path(desc.searchPath));
                job.settings.textureResolver = DocumentTextureResolver(cache, std::move(searchPaths));
                // Where the published textures are found ("/<sha1>.png").
                mdlContext.add_mdl_path(Utf8(cache));
                mdlContext.add_resource_path(Utf8(cache));
            }
        }
    } catch (Error const& error) {
        if (error.code() == ErrorCode::NotFound) throw;
        job.failure = error.what();
    } catch (std::exception const& error) {
        job.failure = error.what();
    }
    if (job.failure.empty() && !job.mdlContext) job.failure = "unknown error";
    return nullptr;
}

void Scene::Impl::runCompile(CompileJob& job) noexcept
{
    if (!job.failure.empty() || !job.mdlContext) return;
    try {
        // The textures the compiler cannot use name this material.
        prism::logging::ProblemScope problemScope(job.label);
        // As the material service's span (PRISM_LOAD_PROFILE=1).
        prism::load_profile::Scope profile("material.compile");
        if (job.isVolume) {
            job.volume = material::VolumeShader::Compile(job.path, job.materialName, *job.mdlContext, job.libraries,
                                                         job.mdlPath, job.settings, job.label);
            job.material = std::move(job.grey);
            return;
        }
        MDLMaterial::CompilationTimings timings;
        MDLMaterial::CompileSelector select;
        std::optional<DocumentLoader::PruneKeep> keep;
        if (job.shared) {
            keep.emplace(job.shared->inputs);
            select = [&job](const GeneratedMDL&) {
                mdl::CompileSpecification specification;
                specification.foldParameters = true;
                specification.shareProgram = true;
                specification.keptUniforms = job.shared->uniforms;
                return specification;
            };
        }
        auto material = prism::material::CompileMaterial(job.path, *job.mdlContext, job.libraries, job.mdlPath,
                                                         job.settings, job.materialName, &timings, select, "",
                                                         job.outputs, job.sceneOutputs);
        if (prism::load_profile::Enabled()) {
            auto ms = [](double seconds) { return std::to_string(int(seconds * 1000.0)); };
            mdl::TargetCode const& target = material->get_target_code();
            profile.detail(job.label + " load_ms=" + ms(timings.loadSeconds) +
                           " generate_ms=" + ms(timings.generationSeconds - timings.loadSeconds) +
                           " class_ms=" + ms(timings.classCompilationSeconds) +
                           " jit_ms=" + ms(timings.nativeJitSeconds) +
                           " program_wait_ms=" + ms(target.programWaitSeconds) +
                           (target.cacheHit ? " program=reused" : " program=jit"));
        }
        if (material->is_valid()) {
            material->markTangentFrame(material->documentTangentFree());
            job.material = std::move(material);
        }
        else job.failure = "MDL compilation failed (" + job.path + ")";
    } catch (Error const& error) {
        if (error.code() == ErrorCode::NotFound) job.notFound = std::current_exception();
        job.failure = error.what();
    } catch (std::exception const& error) {
        job.failure = error.what();
    } catch (...) {
        job.failure = "unknown error";
    }
}

std::shared_ptr<Material> Scene::Impl::finishCompile(CompileJob& job)
{
    if (job.notFound) std::rethrow_exception(job.notFound);
    if (job.material) return std::move(job.material);
    diagnose(DiagnosticLevel::Error, "material", "material " + job.label + " failed to load (" +
             (job.failure.empty() ? std::string("unknown error") : job.failure) +
             (job.isVolume ? "); its volumes render as the default volume"
                           : "); rendering it with the magenta error material"), true, true);
    return std::shared_ptr<Material>(std::shared_ptr<Material>(), ErrorMaterial::Shared());
}

namespace {
std::string DescribeProblem(MaterialProblem const& problem)
{
    return "material " + (problem.material.empty() ? std::string("(unnamed)") : problem.material) + ": " +
           (problem.file.empty() ? std::string() : "texture '" + problem.file + "': ") + problem.reason;
}
} // namespace

// What loading the materials found wrong (MaterialProblem): the problems the
// loaders and compilers recorded on the renderer's logger, attributed to
// their materials, and the prebuilt materials (the front ends' own) that
// are the error material or failed to compile. Each becomes an Error
// diagnostic; the problems stay with their materials for strict mode.
void Scene::Impl::inspectMaterials(std::vector<MaterialEntry*> const& entries)
{
    auto add = [&](MaterialProblem problem) {
        // A problem that names no file is a material that failed to load (a
        // texture problem always names its file).
        diagnose(DiagnosticLevel::Error, "material", DescribeProblem(problem), false, problem.file.empty());
        const std::string name = problem.material.empty() ? std::string("(unnamed)") : problem.material;
        for (MaterialEntry* entry : entries)
            if (entry->label() == name) {
                entry->problems.push_back(std::move(problem));
                return;
            }
        looseProblems.push_back(std::move(problem));
    };
    for (MaterialProblem& problem : context->logger().takeProblems()) {
        if (problem.strictOnly && !options.strict) continue;
        add(std::move(problem));
    }
    // Prebuilt materials (the front ends' own) that failed to load, and that
    // no problem explains.
    for (MaterialEntry* entry : entries) {
        if (!entry->compiled || !entry->prebuilt || entry->inspected) continue;
        entry->inspected = true;
        auto* mdl = dynamic_cast<MDLMaterial*>(entry->compiled.get());
        const bool failed = entry->compiled.get() == static_cast<Material*>(ErrorMaterial::Shared()) ||
                            (mdl && !mdl->is_valid());
        if (failed && entry->problems.empty())
            add({entry->label(), "", "failed to load; rendering it with the magenta error material"});
    }
}

// Strict mode: any problem of the scene's materials fails the commit.
void Scene::Impl::checkStrict()
{
    if (!options.strict) return;
    std::string list;
    size_t count = 0;
    auto note = [&](MaterialProblem const& problem) {
        list += "\n  " + DescribeProblem(problem);
        ++count;
    };
    materials.forEach([&](uint64_t, MaterialEntry& entry) {
        for (MaterialProblem const& problem : entry.problems) note(problem);
    });
    for (MaterialProblem const& problem : looseProblems) note(problem);
    if (count)
        Throw(ErrorCode::InvalidArgument, "strict mode: " + std::to_string(count) + " material problem" +
                                              (count == 1 ? "" : "s") + list);
}

std::vector<MaterialOutputInfo> Scene::Impl::outputInfos(MaterialEntry const& entry)
{
    if (MaterialOutputs const* outputs = entry.declared()) return outputs->infos();
    std::vector<MaterialOutputInfo> infos;
    for (MaterialOutputDesc const& desc : entry.desc.outputs) {
        MaterialOutputInfo info;
        info.name = desc.name;
        info.source = desc.source.empty() ? desc.name : desc.source;
        infos.push_back(std::move(info));
    }
    return infos;
}

void Scene::Impl::reportOutputs(MaterialEntry& entry)
{
    entry.outputsReported = true;
    MaterialOutputs const* outputs = entry.declared();
    if (entry.desc.outputs.empty() && !outputs) return;
    const bool materialX = entry.desc.kind == MaterialDesc::Kind::MaterialXFile ||
                           entry.desc.kind == MaterialDesc::Kind::MaterialXString;
    const DiagnosticLevel level =
        options.strict ? material_outputs::kStrictFailureLevel : material_outputs::kFailureLevel;
    auto fail = [&](std::string const& name, std::string const& reason, char const* pixels) {
        const std::string text = "output '" + name + "': " + reason;
        diagnose(level, "material", "material " + entry.label() + ": " + text + " (its pixels in the AOV are " +
                                        pixels + ")");
        if (options.strict) entry.problems.push_back({entry.label(), "", text});
    };
    if (!outputs) {
        // A failed MaterialX material already has its Error diagnostic.
        if (!materialX)
            for (MaterialOutputDesc const& desc : entry.desc.outputs)
                fail(desc.name, "only MaterialX materials have outputs", "0");
        return;
    }
    auto const& infos = outputs->infos();
    for (size_t k = 0; k < infos.size(); ++k)
        if (!infos[k].valid) fail(infos[k].name, outputs->failure(k), "NaN");
}

namespace {
// PRISM_MATERIAL_COMPILE_ORDER=first: the first material compiles alone (it
// loads the support modules) before the others start; otherwise every
// material starts at once after the support modules load.
bool CompileTogether()
{
    static const bool together = [] {
        const char* value = std::getenv("PRISM_MATERIAL_COMPILE_ORDER");
        return !(value && std::string_view(value) == "first");
    }();
    return together;
}

// The compile pool's running threads: at most `free` more may run. A thread
// that waits for another's program (mdl::ProgramWaitHook) gives its place to
// a thread that starts another material, and takes one again, ahead of new
// materials, once the program is there.
class CompileSlots final : public mdl::ProgramWaitHook {
public:
    explicit CompileSlots(unsigned count) : m_free(int(count)) {}
    // False once stopped.
    bool acquire(bool resuming)
    {
        std::unique_lock lock(m_mutex);
        if (resuming) ++m_resuming;
        m_changed.wait(lock, [&] { return m_stop || (m_free > 0 && (resuming || m_resuming == 0)); });
        if (resuming) --m_resuming;
        if (m_stop) return false;
        --m_free;
        return true;
    }
    void release()
    {
        {
            std::lock_guard lock(m_mutex);
            ++m_free;
        }
        m_changed.notify_all();
    }
    void stop()
    {
        {
            std::lock_guard lock(m_mutex);
            m_stop = true;
        }
        m_changed.notify_all();
    }
    void waiting() override { release(); }
    // A stopped pool lets the thread finish its material (its job ends it).
    void resumed() override
    {
        if (!acquire(true)) {
            std::lock_guard lock(m_mutex);
            --m_free;
        }
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_changed;
    int m_free;
    unsigned m_resuming = 0;
    bool m_stop = false;
};
} // namespace

// Class sharing: decides what each job keeps as arguments (SharedClasses), for
// every job with CompileMode::Shared and for the loaders' converted documents
// (glTF, OBJ) with Auto, which otherwise compile with nothing folded. Jobs
// whose document's signature no other job has fold alone.
void Scene::Impl::shareClasses(std::vector<CompileJob>& jobs)
{
    using Mode = MaterialOptions::CompileMode;
    const Mode mode = context->options().materials.compileMode;
    auto shares = [&](CompileJob const& job) {
        return job.failure.empty() && job.mdlContext && !job.isVolume &&
               (mode == Mode::Shared || (mode == Mode::Auto && job.converted));
    };
    if (std::none_of(jobs.begin(), jobs.end(), shares)) return;
    prism::load_profile::Scope profile("materials.class_probe");
    std::vector<std::string> signatures(jobs.size());
    std::map<std::string, size_t> count;
    for (size_t i = 0; i < jobs.size(); ++i) {
        if (!shares(jobs[i])) continue;
        jobs[i].shared.emplace();
        signatures[i] = prism::material::ClassSignature(jobs[i].path);
        if (!signatures[i].empty()) ++count[signatures[i]];
    }
    std::vector<size_t> candidates;
    for (size_t i = 0; i < jobs.size(); ++i)
        if (!signatures[i].empty() && (count[signatures[i]] > 1 || classSignatures.contains(signatures[i])))
            candidates.push_back(i);
    for (auto const& [signature, n] : count) classSignatures.insert(signature);
    if (candidates.empty()) return;
    CompileJob const& first = jobs[candidates.front()];
    if (first.settings.color)
        materials::EnsureSupportModules(*first.mdlContext, first.libraries, first.mdlPath,
                                        first.settings.cacheDirectory / "materials", *first.settings.color);
    std::vector<std::unique_ptr<MDLMaterial::ClassProbe>> probes(candidates.size());
    std::atomic<size_t> next{0};
    Logger const* const logger = &context->logger();
    auto work = [&] {
        prism::logging::Bind logBinding(logger);
        for (size_t n; (n = next.fetch_add(1)) < candidates.size();) {
            CompileJob const& job = jobs[candidates[n]];
            try {
                prism::logging::ProblemScope problemScope(job.label);
                probes[n] = MDLMaterial::ProbeClass(job.path, *job.mdlContext, job.libraries, job.mdlPath,
                                                    job.settings, job.materialName, "");
            } catch (...) {
                // The compile itself reports what is wrong with the material.
            }
        }
    };
    const unsigned workers =
        unsigned(std::min<size_t>(context->options().limits.MaterialWorkers(), candidates.size()));
    std::vector<std::thread> pool;
    for (unsigned w = 1; w < workers; ++w) pool.emplace_back(work);
    work();
    for (std::thread& worker : pool) worker.join();
    std::vector<prism::material::SharedClasses::Unit> units(candidates.size());
    for (size_t n = 0; n < candidates.size(); ++n) units[n].probe = probes[n].get();
    auto kept = sharedClasses.assign(units);
    for (size_t n = 0; n < candidates.size(); ++n) jobs[candidates[n]].shared = std::move(kept[n]);
}

// Runs the jobs' MDL compilations on up to Limits::MaterialWorkers threads at
// a time, as MaterialService's compile pool: each thread has its own
// generator (MDLGenerator::workerLocal) and MDL transactions, and a
// material's result does not depend on which thread compiled it or when.
// This thread loads the MDL modules every generated material imports
// (EnsureSupportModules, once per process, as the material service's
// pre-warm) beside the threads' generators, then every material starts at
// once. Materials of one class wait for the one that generates the class's
// native code; while they wait, other threads (up to twice the workers in
// all) start the next materials (CompileSlots). With CompileTogether off, the
// first material compiles alone on this thread instead, which loads the
// modules. `finished(n)` reports n jobs done, on this thread.
void Scene::Impl::compileAll(std::vector<CompileJob>& jobs, std::function<void(size_t)> const& finished)
{
    if (jobs.empty()) return;
    shareClasses(jobs);
    const bool together = CompileTogether();
    const size_t first = together ? 0 : 1; // the jobs the pool starts from
    if (!together) {
        runCompile(jobs[0]);
        finished(1);
    }
    const unsigned workers =
        unsigned(std::min<size_t>(context->options().limits.MaterialWorkers(), jobs.size() - first));
    if (workers <= 1) {
        for (size_t i = first; i < jobs.size(); ++i) {
            runCompile(jobs[i]);
            finished(i + 1);
        }
        return;
    }
    // Threads beyond the workers only run while others wait for a program.
    const unsigned threads = together ? unsigned(std::min<size_t>(2 * size_t(workers), jobs.size())) : workers;
    for (CompileJob const& job : jobs)
        if (job.failure.empty() && job.mdlContext) {
            if (!together) {
                MDLGenerator::reserveWorkers(job.libraries, workers, job.settings.color.get());
                break;
            }
            prism::load_profile::Scope profile("materials.prewarm");
            auto generators = std::async(std::launch::async, [&job, threads] {
                MDLGenerator::reserveWorkers(job.libraries, threads, job.settings.color.get());
            });
            std::string error;
            if (job.settings.color)
                error = materials::EnsureSupportModules(*job.mdlContext, job.libraries, job.mdlPath,
                                                        job.settings.cacheDirectory / "materials",
                                                        *job.settings.color);
            generators.get();
            // The materials load what they need themselves, as before.
            if (!error.empty())
                diagnose(DiagnosticLevel::Warning, "material",
                         "the MDL support modules did not load ahead of the materials: " + error);
            break;
        }
    prism::Progress* const progressModel = prism::Progress::Current();
    Logger const* const logger = &context->logger();
    std::atomic<size_t> next{first};
    std::atomic<bool> stop{false};
    std::mutex mutex;
    std::condition_variable done;
    size_t completed = first;
    CompileSlots slots(workers);
    std::vector<std::thread> pool;
    // Joins the workers however this returns (a cancelled report throws).
    struct Join {
        std::vector<std::thread>& pool;
        std::atomic<bool>& stop;
        CompileSlots& slots;
        ~Join()
        {
            stop = true;
            slots.stop();
            for (std::thread& worker : pool) worker.join();
        }
    } join{pool, stop, slots};
    pool.reserve(threads);
    for (unsigned w = 0; w < threads; ++w)
        pool.emplace_back([&] {
            prism::progress::Bind progressBinding(progressModel);
            prism::logging::Bind logBinding(logger);
            mdl::ProgramWaitHook* const previous = mdl::SetProgramWaitHook(&slots);
            for (;;) {
                if (stop || !slots.acquire(false)) break;
                const size_t index = next.fetch_add(1);
                if (index >= jobs.size()) {
                    slots.release();
                    break;
                }
                runCompile(jobs[index]);
                slots.release();
                {
                    std::lock_guard lock(mutex);
                    ++completed;
                }
                done.notify_one();
            }
            mdl::SetProgramWaitHook(previous);
        });
    size_t reported = first;
    while (reported < jobs.size()) {
        std::unique_lock lock(mutex);
        done.wait(lock, [&] { return completed > reported; });
        const size_t now = completed;
        lock.unlock();
        while (reported < now) finished(++reported);
    }
}

} // namespace prism
