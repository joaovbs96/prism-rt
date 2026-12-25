// MaterialService::Prefetch: a batch captured on the calling thread, then
// converted and compiled on a bounded worker pool, template seeds first, with
// the batch's textures prepared alongside.
#include "material_service_impl.h"

#include "core/sized_thread.h"

namespace prism::materials {
using namespace service_detail;

namespace {

// Template values on which at least two captured group members disagree. All
// members share one template structure, so their nodes and parameters align.
std::vector<TemplateValueKey> VaryingTemplateValues(
    const std::vector<const NetworkSnapshot*>& members)
{
    std::vector<TemplateValueKey> result;
    if (members.empty()) return result;
    const NetworkSnapshot& first = *members.front();
    for (size_t n = 0; n < first.nodes.size(); ++n) {
        const auto& node = first.nodes[n];
        for (size_t p = 0; p < node.parameters.size(); ++p) {
            const auto& parameter = node.parameters[p];
            if (!prism::materialx::IsCompatibleTemplateValue(node, parameter)) continue;
            const bool varies = std::any_of(members.begin() + 1, members.end(),
                [&](const NetworkSnapshot* member) {
                    return n >= member->nodes.size() ||
                        p >= member->nodes[n].parameters.size() ||
                        member->nodes[n].parameters[p].name != parameter.name ||
                        member->nodes[n].parameters[p].data.value != parameter.data.value;
                });
            if (varies) result.emplace_back(node.name, parameter.name);
        }
    }
    return result;
}

// The node types and connected inputs of a network, whatever its names and
// values: only networks with equal signatures may compile to one MDL class.
std::string ClassSignatureOf(const NetworkSnapshot& network)
{
    std::vector<std::string> lines;
    for (const auto& node : network.nodes) {
        std::vector<std::string> inputs;
        for (const auto& connection : node.connections)
            if (!connection.connections.empty()) inputs.push_back(connection.input.GetString());
        std::sort(inputs.begin(), inputs.end());
        std::string line = node.type.GetString();
        for (const auto& input : inputs) line += "," + input;
        lines.push_back(std::move(line));
    }
    std::sort(lines.begin(), lines.end());
    std::string signature;
    for (const auto& line : lines) signature += line + "\n";
    return signature;
}

double CurrentThreadCpuSeconds()
{
#ifdef _WIN32
    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) {
        ULARGE_INTEGER k{}, u{};
        k.LowPart = kernel.dwLowDateTime; k.HighPart = kernel.dwHighDateTime;
        u.LowPart = user.dwLowDateTime; u.HighPart = user.dwHighDateTime;
        return static_cast<double>(k.QuadPart + u.QuadPart) * 1.0e-7;
    }
#endif
    return 0.0;
}

// Prepares the union of a batch's textures on a bounded TBB arena while the
// batch converts and compiles, requesting exactly what the MDL texture
// runtime will, so its calls find them in memory or wait on the service's
// single-flight gate. It is only an optimization: failures are dropped and
// the runtime prepares, and reports, on its own.
class TexturePrefetch {
public:
    TexturePrefetch(std::vector<TextureWork> work, std::filesystem::path cacheDir,
                    std::function<bool()> cancelled, std::atomic<uint64_t>* bytesRead,
                    unsigned threads, prism::Progress* progress)
        : m_progress(progress), m_work(std::move(work)), m_cacheDir(std::move(cacheDir)),
          m_cancelled(std::move(cancelled)), m_bytesRead(bytesRead),
          m_results(m_work.size()),
          // No slot is reserved for the calling thread: it goes on to
          // convert and compile while the arena's workers prepare.
          m_arena(static_cast<int>(std::min<size_t>(threads, m_work.size())), 0)
    {
        if (prism::load_profile::Enabled()) {
            m_profile = std::make_unique<prism::load_profile::Scope>("texture.prefetch");
            m_profile->detail("items=" + std::to_string(m_work.size()));
        }
        m_running = m_arena.max_concurrency();
        if (m_progress) {
            m_progress->Begin(prism::Phase::Textures);
            m_progress->SetTotal(prism::Phase::Textures, m_work.size());
        }
        m_arena.execute([this] {
            for (int i = 0; i < m_arena.max_concurrency(); ++i)
                m_group.run([this] {
                    Run();
                    if (m_running.fetch_sub(1) == 1) m_profile.reset();
                });
        });
    }
    // Preparation jobs must finish before Prefetch returns; the MDL SDK and
    // the texture service may be torn down right after it.
    ~TexturePrefetch()
    {
        m_arena.execute([this] { m_group.wait(); });
        if (m_progress) m_progress->End(prism::Phase::Textures);
    }
    TexturePrefetch(const TexturePrefetch&) = delete;
    TexturePrefetch& operator=(const TexturePrefetch&) = delete;

private:
    struct Result {
        std::shared_ptr<const prism::materialx::ResolvedMaterialResource> source;
        // The service indexes resources weakly; holding them until the batch
        // ends is what lets the compiles find them in memory.
        std::shared_ptr<const prism::TextureResource> texture;
    };
    void Run()
    {
        for (;;) {
            if (m_cancelled && m_cancelled()) return;
            const size_t index = m_next.fetch_add(1);
            if (index >= m_work.size()) return;
            try { m_results[index] = Prepare(m_work[index]); }
            catch (...) {}
            if (m_progress) m_progress->Add(prism::Phase::Textures);
        }
    }
    Result Prepare(const TextureWork& work)
    {
        Result result;
        ArResolverContextBinder binder(work.resolverContext);
        const ArResolvedPath resolved = !work.preResolved.empty()
            ? ArResolvedPath(work.preResolved) : ArGetResolver().Resolve(work.authored);
        if (resolved.empty()) return result;
        // The same single-flight registry ResolveTextureAssets and template
        // binding use; whichever thread comes first reads, hashes and copies.
        auto materialized = prism::materialx::PrepareMaterialResource(resolved,
            work.resolverContext, work.sourceVersion, m_cacheDir, work.extension);
        *m_bytesRead += materialized.bytesRead;
        result.source = std::move(materialized.resource);
        if (!result.source || work.unread) return result;
        // What NativeTextureRuntime::prepareImage requests for the texture's
        // effective gamma: generated MDL declares sRGB colour images
        // tex::gamma_srgb (2.2) and every other file tex::gamma_linear, and
        // template binding creates textures with the same gammas.
        const prism::TexturePrepareOptions options =
            prism::MdlTexturePrepareOptions(work.srgb ? 2.2f : 1.0f, work.cutout);
        std::filesystem::path file = result.source->path;
        if (work.cutout) {
            const std::string marked =
                prism::materialx::PublishCutoutResource(file.parent_path(), Utf8(file.filename()));
            if (marked.empty()) return result;
            file.replace_filename(Utf8Path(marked));
        }
        result.texture = prism::TextureService::Acquire()->prepareAhead(file, options);
        return result;
    }

    prism::Progress* m_progress;
    std::vector<TextureWork> m_work;
    std::filesystem::path m_cacheDir;
    std::function<bool()> m_cancelled;
    std::atomic<uint64_t>* m_bytesRead;
    std::vector<Result> m_results;
    std::atomic<size_t> m_next{0};
    std::atomic<int> m_running{0};
    std::unique_ptr<prism::load_profile::Scope> m_profile;
    tbb::task_arena m_arena;
    tbb::task_group m_group;
};

} // namespace

void MaterialService::Prefetch(const std::vector<Request>& requests,
                               const std::function<bool()>& cancelled)
{
    if (requests.empty()) return;
    // Captures and conversions need hdMtlx's standard library only (a static
    // any thread initializes), so they run while the pre-warm still loads the
    // MDL modules; the first compile waits for it. Then, before any worker's
    // transaction begins, the shared MDL SDK configuration is finished:
    // generated texture references are materialized as absolute paths during
    // Prepare, so workers do not need to mutate resource search paths.
    std::once_flag compileReady;
    auto awaitCompileReady = [this, &compileReady] {
        std::call_once(compileReady, [this] {
            m_impl->AwaitPrewarm();
            if (!m_impl->context) return;
            if (!m_impl->mdlPath.empty()) {
                m_impl->context->add_mdl_path(m_impl->mdlPath);
                m_impl->context->add_resource_path(m_impl->mdlPath);
            }
            m_impl->context->add_resource_path(Utf8(m_impl->CacheDir()));
        });
    };
    const auto batchStart = std::chrono::steady_clock::now();
    std::vector<Request> unique;
    unique.reserve(requests.size());
    std::unordered_set<SdfPath, SdfPath::Hash> seen;
    for (const Request& request : requests)
        if (!request.path.IsEmpty() && seen.insert(request.path).second)
            unique.push_back(request);
    if (unique.empty()) return;
    prism::load_profile::Scope profile("materials.prefetch");
    profile.detail("requests=" + std::to_string(unique.size()));
    // The renderer's progress model and logger on this thread and the
    // compile pool's (the calling thread's if the settings carry none).
    prism::Progress* const progressModel =
        m_impl->materials.progress ? m_impl->materials.progress : prism::Progress::Current();
    prism::Logger const* const logger =
        m_impl->materials.logger ? m_impl->materials.logger : &prism::logging::Current();
    prism::progress::Bind progressBinding(progressModel);
    prism::logging::Bind logBinding(logger);
    m_impl->jobs += unique.size();
    prism::progress::Scope progressScope(prism::Phase::Materials);
    prism::progress::AddTotal(prism::Phase::Materials, unique.size());
    // Capture immutable identities first. Repeated compatible structures need
    // one seed compiled before their variants are prepared, otherwise the old
    // prepare-all ordering would convert every variant before a template could
    // be published.
    std::vector<Impl::Prepared> captured;
    captured.reserve(unique.size());
    {
        prism::load_profile::Scope captureProfile("materials.capture");
        for (const Request& request : unique) {
            if (cancelled && cancelled()) return;
            captured.push_back(m_impl->Prepare(
                request.dataSource, request.path, true, true));
        }
    }
    // Every texture of the batch is known now, long before the compile of
    // the material that needs it. Declared after captured so that an early
    // return waits for the preparations first.
    std::unique_ptr<TexturePrefetch> texturePrefetch;
    if (m_impl->parallelTexturePreparation) {
        std::vector<TextureWork> work;
        std::unordered_set<std::string> seenTextures;
        for (const auto& item : captured)
            if (!item.cached)
                CollectTextureWork(item.network, item.resolverContext,
                    std::to_string(item.resourceRevision), &seenTextures, &work);
        if (!work.empty())
            texturePrefetch = std::make_unique<TexturePrefetch>(
                std::move(work), m_impl->CacheDir(), cancelled, &m_impl->textureBytes,
                m_impl->textureThreads, prism::Progress::Current());
    }
    // Materials the batch compiles or binds itself: captured only, or with
    // the document of an earlier conversion of the same network (which must
    // not take them out of their group: the group decides their program).
    auto batchCompiles = [&](const Impl::Prepared& value) {
        return !value.editable &&
            (value.capturedOnly || (value.valid && !value.cached && !value.templatePrototype));
    };
    struct Group { NetworkSnapshot structure; std::vector<size_t> indices; };
    std::vector<Group> groups;
    std::vector<bool> grouped(unique.size(), false);
    for (size_t i = 0; i < captured.size(); ++i) {
        // An edited material compiles as a class of its own.
        if (!batchCompiles(captured[i])) continue;
        NetworkSnapshot structure;
        if (!TemplateStructure(captured[i].network, &structure)) continue;
        auto found = std::find_if(groups.begin(), groups.end(),
            [&](const Group& group) { return group.structure == structure; });
        if (found == groups.end()) {
            groups.push_back({std::move(structure), {i}});
        } else found->indices.push_back(i);
    }
    if (TemplateDebug()) {
        std::cerr << "[MaterialTemplate] captured=" << captured.size()
                  << " groups=" << groups.size();
        for (const auto& group : groups)
            std::cerr << " " << group.indices.size();
        std::cerr << "\n";
    }

    const bool fold = m_impl->foldParameters;
    // A material compiled alone folds everything except resources; no other
    // material is expected to share its program.
    auto foldAlone = [&](Impl::Prepared value) {
        value.foldParameters = fold && !value.editable;
        value.shareFoldedProgram = false;
        // An edited material keeps the values edited so far as arguments.
        value.keptValues = fold ? m_impl->EditedValues(value.path) : std::vector<TemplateValueKey>{};
        value.keptClass = {};
        return value;
    };
    // Compiles on a bounded worker pool. An item with a preparer is converted
    // by its worker first, so conversions run in parallel and overlap other
    // items' compilation. Converting reads the retained scene captured for
    // this build, never the live scene, under the resolver context bound on
    // this calling thread.
    using Preparers = std::vector<std::function<Impl::Prepared()>>;
    const ArResolverContext resolverContext = ArGetResolver().GetCurrentContext();
    auto compileInPool = [&](std::vector<Impl::Prepared>& items,
                             std::vector<std::shared_ptr<Material>>* results,
                             std::vector<uint8_t>* needsFallback,
                             std::vector<std::vector<TemplateValueKey>>* grownKeepSets,
                             const Preparers* preparers = nullptr) {
        // The main pass is counted up front; seeds and fallbacks add to it.
        if (!grownKeepSets) prism::progress::AddTotal(prism::Phase::Materials, items.size());
        const unsigned workers = std::min<unsigned>(
            m_impl->materialWorkers, static_cast<unsigned>(items.size()));
        prism::load_profile::Scope poolProfile("materials.compile_pool");
        poolProfile.detail("items=" + std::to_string(items.size()) +
                           " workers=" + std::to_string(workers));
        // Largest graphs first: one large conversion started last would end
        // the pool alone.
        std::vector<size_t> order(items.size());
        std::iota(order.begin(), order.end(), size_t(0));
        if (preparers)
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                return items[a].network.nodes.size() > items[b].network.nodes.size();
            });
        std::atomic<size_t> next{0};
        // Workers with a main thread's stack: MaterialX and MDL processing inside a compile
        // recurses deeply on large graphs, past std::thread's default (512 KB on macOS).
        std::vector<prism::SizedThread> pool;
        pool.reserve(workers);
        for (unsigned i = 0; i < workers; ++i) {
            pool.emplace_back([&] {
                prism::progress::Bind workerProgress(progressModel);
                prism::logging::Bind workerLog(logger);
                const double cpuStart = CurrentThreadCpuSeconds();
                for (;;) {
                    if (cancelled && cancelled()) break;
                    const size_t position = next.fetch_add(1);
                    if (position >= items.size()) break;
                    const size_t index = order[position];
                    bool fallback = false;
                    std::shared_ptr<Material> material;
                    // An exception leaving a std::thread terminates the
                    // process; a failed material (for example out of memory)
                    // renders with the fallback material instead.
                    try {
                        if (preparers && (*preparers)[index]) {
                            ArResolverContextBinder binder(resolverContext);
                            items[index] = (*preparers)[index]();
                        }
                        awaitCompileReady();
                        material = m_impl->Compile(
                            items[index], needsFallback ? &fallback : nullptr,
                            grownKeepSets ? &(*grownKeepSets)[index] : nullptr);
                    } catch (const std::exception& error) {
                        ++m_impl->failures;
                        fallback = false;
                        TF_WARN("[Hydra Material] Material preparation failed for %s: %s",
                                items[index].path.GetText(), error.what());
                    }
                    prism::progress::Add(prism::Phase::Materials);
                    if (results) (*results)[index] = std::move(material);
                    if (needsFallback) (*needsFallback)[index] = fallback ? 1 : 0;
                }
                m_impl->workerCpuNanoseconds += static_cast<int64_t>(
                    (CurrentThreadCpuSeconds() - cpuStart) * 1.0e9);
            });
        }
        for (prism::SizedThread& worker : pool) worker.join();
    };

    // Hydra data sources are consumed on this calling sync thread. Workers see
    // only serialized MaterialX, bound templates and materialized resources.
    std::vector<Impl::Prepared> prepared;
    prepared.reserve(unique.size());
    std::vector<Impl::Prepared> seeds;
    Preparers seedPreparers;
    std::vector<size_t> seedGroupIndices;
    std::vector<std::shared_ptr<Material>> groupSeedMaterials(groups.size());
    // A placeholder for an item its worker prepares; failures keep the path.
    auto pending = [](const Request& request, const NetworkSnapshot& network) {
        Impl::Prepared value;
        value.source = request.dataSource;
        value.path = request.path;
        // Only orders the pool (see compileInPool); preparation replaces it.
        value.network = network;
        return value;
    };
    // Class sharing: what the seed of each group and each material of no
    // group keep (by the index of the material), so that those of one class
    // compile into one program. The candidates (more than one material with
    // the same signature, or one like an earlier batch's) are prepared and
    // probed first, on the pool.
    std::vector<std::optional<Impl::Prepared>> probed(unique.size());
    if (m_impl->shareClasses) {
        struct Candidate {
            size_t index = 0;
            std::vector<TemplateValueKey> varying;
            std::string signature;
        };
        std::vector<Candidate> candidates;
        std::vector<bool> inGroup(unique.size(), false);
        for (const Group& group : groups) {
            if (group.indices.size() < 2) continue;
            std::vector<const NetworkSnapshot*> members;
            for (const size_t index : group.indices) {
                members.push_back(&captured[index].network);
                inGroup[index] = true;
            }
            candidates.push_back({group.indices.front(), VaryingTemplateValues(members), {}});
        }
        for (size_t i = 0; i < unique.size(); ++i)
            if (!inGroup[i] && batchCompiles(captured[i])) candidates.push_back({i, {}, {}});
        std::map<std::string, size_t> signatures;
        for (Candidate& candidate : candidates) {
            candidate.signature = ClassSignatureOf(captured[candidate.index].network);
            ++signatures[candidate.signature];
        }
        {
            std::lock_guard lock(m_impl->classSignatureMutex);
            std::erase_if(candidates, [&](const Candidate& candidate) {
                return signatures[candidate.signature] < 2 &&
                    !m_impl->classSignatures.contains(candidate.signature);
            });
            for (auto const& [signature, count] : signatures) m_impl->classSignatures.insert(signature);
        }
        std::vector<std::unique_ptr<MDLMaterial::ClassProbe>> probes(candidates.size());
        std::atomic<size_t> next{0};
        auto probe = [&] {
            prism::progress::Bind workerProgress(progressModel);
            prism::logging::Bind workerLog(logger);
            ArResolverContextBinder binder(resolverContext);
            for (;;) {
                if (cancelled && cancelled()) return;
                const size_t n = next.fetch_add(1);
                if (n >= candidates.size()) return;
                const Request& request = unique[candidates[n].index];
                try {
                    auto value = m_impl->Prepare(request.dataSource, request.path);
                    // Bound to a template of an earlier batch, or cached: no compile to share.
                    if (value.valid && !value.cached && !value.templatePrototype) {
                        awaitCompileReady();
                        probes[n] = MDLMaterial::ProbeClass(
                            Utf8(value.mtlxPath), *m_impl->context, m_impl->libraries, m_impl->mdlPath,
                            m_impl->materials, value.materialName, value.path.GetString());
                    }
                    probed[candidates[n].index] = std::move(value);
                } catch (const std::exception& error) {
                    if (TemplateDebug())
                        std::cerr << "[MaterialTemplate] class probe of " << request.path << ": " << error.what()
                                  << "\n";
                }
            }
        };
        if (!candidates.empty()) {
            prism::load_profile::Scope probeProfile("materials.class_probe");
            probeProfile.detail("items=" + std::to_string(candidates.size()));
            std::vector<prism::SizedThread> pool;
            const unsigned workers = std::min<unsigned>(m_impl->materialWorkers, unsigned(candidates.size()));
            for (unsigned i = 0; i < workers; ++i) pool.emplace_back(probe);
            for (prism::SizedThread& worker : pool) worker.join();
        }
        if (cancelled && cancelled()) return;
        std::vector<prism::material::SharedClasses::Unit> units(candidates.size());
        for (size_t n = 0; n < candidates.size(); ++n) {
            units[n].probe = probes[n].get();
            if (!units[n].probe) continue;
            std::vector<CompatibleBinding> bindings;
            if (candidates[n].varying.empty()) continue;
            if (!prism::materialx::BuildCompatibleBindings(probed[candidates[n].index]->conversionNetwork,
                                                           probes[n]->uniforms, &bindings)) {
                units[n].probe = nullptr;
                continue;
            }
            for (const auto& binding : bindings)
                if (std::find(candidates[n].varying.begin(), candidates[n].varying.end(),
                              TemplateValueKey(binding.node, binding.parameter)) != candidates[n].varying.end())
                    units[n].varying.insert(binding.uniform);
        }
        auto kept = m_impl->sharedClasses.assign(units);
        for (size_t n = 0; n < candidates.size(); ++n) {
            if (!units[n].probe || !probed[candidates[n].index]) continue;
            auto& value = *probed[candidates[n].index];
            value.shareFoldedProgram = kept[n].joined;
            value.keptClass = std::move(kept[n]);
        }
        if (TemplateDebug())
            std::cerr << "[MaterialTemplate] class sharing: " << candidates.size() << " probed, "
                      << std::count_if(candidates.begin(), candidates.end(), [&](const Candidate& candidate) {
                             return probed[candidate.index] && probed[candidate.index]->keptClass.joined;
                         }) << " share\n";
    }
    // The preparation of a material of the batch: the probe's, or its own.
    auto prepareOf = [this, &unique, &probed](size_t index) {
        if (probed[index]) return std::move(*probed[index]);
        return m_impl->Prepare(unique[index].dataSource, unique[index].path);
    };
    for (size_t groupIndex = 0; groupIndex < groups.size(); ++groupIndex) {
        const Group& group = groups[groupIndex];
        if (group.indices.size() < 2) continue;
        if (cancelled && cancelled()) return;
        const size_t seedIndex = group.indices.front();
        // The seed keeps as arguments exactly the template values on which
        // group members disagree; its variants bind only those.
        std::vector<const NetworkSnapshot*> members;
        for (const size_t index : group.indices) members.push_back(&captured[index].network);
        seeds.push_back(pending(unique[seedIndex], captured[seedIndex].network));
        seedPreparers.push_back([&prepareOf, seedIndex, fold, keptValues = VaryingTemplateValues(members)] {
            auto seed = prepareOf(seedIndex);
            seed.foldParameters = fold;
            seed.shareFoldedProgram = true;
            seed.keptValues = keptValues;
            return seed;
        });
        seedGroupIndices.push_back(groupIndex);
        grouped[seedIndex] = true;
        for (size_t j = 1; j < group.indices.size(); ++j)
            grouped[group.indices[j]] = true;
    }
    // The materials of no group need no seed: they compile while the seeds
    // do (a seed's compile otherwise ran alone before them)
    // and join the batch after the variants, in the order they had.
    std::vector<Impl::Prepared> independent;
    Preparers independentPreparers;
    for (size_t i = 0; i < unique.size(); ++i) {
        if (grouped[i]) continue;
        if (captured[i].cached) {
            independent.push_back(std::move(captured[i]));
            independentPreparers.emplace_back();
        } else {
            independent.push_back(pending(unique[i], captured[i].network));
            independentPreparers.push_back([&prepareOf, &foldAlone, i] {
                auto value = prepareOf(i);
                const bool share = value.keptClass.joined;
                auto keptClass = std::move(value.keptClass);
                value = foldAlone(std::move(value));
                value.shareFoldedProgram = share;
                value.keptClass = std::move(keptClass);
                return value;
            });
        }
    }
    std::vector<uint8_t> independentFallback(independent.size(), 0);
    std::vector<std::vector<TemplateValueKey>> independentKeepSets(independent.size());
    // Waited for before any of the above goes (it reads them), also on an
    // early return.
    std::future<void> independentPool;
    struct AwaitPool {
        std::future<void>& pool;
        ~AwaitPool() { if (pool.valid()) pool.wait(); }
    } awaitIndependentPool{independentPool};
    if (!seeds.empty() && !independent.empty())
        independentPool = std::async(std::launch::async, [&] {
            prism::progress::Bind poolProgress(progressModel);
            prism::logging::Bind poolLog(logger);
            compileInPool(independent, nullptr, &independentFallback, &independentKeepSets,
                          &independentPreparers);
        });
    std::vector<std::shared_ptr<Material>> seedMaterials(seeds.size());
    if (!seeds.empty()) {
        compileInPool(seeds, &seedMaterials, nullptr, nullptr, &seedPreparers);
        for (size_t i = 0; i < seeds.size(); ++i) {
            if (cancelled && cancelled()) return;
            if (seedMaterials[i] || !seeds[i].templatePrototype) continue;
            auto fallback = m_impl->Prepare(
                seeds[i].source, seeds[i].path, false);
            fallback.foldParameters = seeds[i].foldParameters;
            fallback.shareFoldedProgram = seeds[i].shareFoldedProgram;
            fallback.keptValues = seeds[i].keptValues;
            fallback.keptClass = seeds[i].keptClass;
            awaitCompileReady();
            seedMaterials[i] = m_impl->Compile(fallback);
        }
    }
    for (size_t i = 0; i < seeds.size(); ++i) {
        groupSeedMaterials[seedGroupIndices[i]] = seedMaterials[i];
        seeds[i].cached = std::move(seedMaterials[i]);
        prepared.push_back(std::move(seeds[i]));
    }
    for (size_t groupIndex = 0; groupIndex < groups.size(); ++groupIndex) {
        const Group& group = groups[groupIndex];
        if (group.indices.size() < 2) continue;
        for (size_t j = 1; j < group.indices.size(); ++j) {
            const size_t index = group.indices[j];
            // The capture already owns every value needed by argument
            // binding. Attach the seed published above directly so variants
            // never enter conversion/generation merely to rediscover it.
            NetworkSnapshot structure;
            CompatibleTemplate entry;
            auto variant = std::move(captured[index]);
            const auto& seedCapture = captured[group.indices.front()];
            if (groupSeedMaterials[groupIndex] &&
                // An unknown surface shader is reported for each material.
                groupSeedMaterials[groupIndex].get() != static_cast<Material*>(ErrorMaterial::Shared()) &&
                variant.resolverContext == seedCapture.resolverContext &&
                variant.resourceRevision == seedCapture.resourceRevision &&
                variant.network == seedCapture.network &&
                variant.dependencies == seedCapture.dependencies) {
                variant.cached = groupSeedMaterials[groupIndex];
                variant.valid = true;
                ++m_impl->earlyCacheHits;
                prepared.push_back(std::move(variant));
            } else if (TemplateStructure(variant.network, &structure) &&
                prism::materialx::CompatibleTemplateRegistry::Shared().find(
                    m_impl->context, m_impl->libraries, m_impl->mdlPath,
                    structure, m_impl->materialIdentity, &entry, false, m_impl->recordScope) &&
                // Only the template of this group's seed: another batch's
                // keeps other values and gives another program.
                groupSeedMaterials[groupIndex] &&
                static_cast<Material*>(entry.prototype.get()) == groupSeedMaterials[groupIndex].get()) {
                variant.templatePrototype = std::move(entry.prototype);
                variant.templateBindings = std::move(entry.bindings);
                variant.valid = true;
                ++m_impl->earlyCacheHits;
                prepared.push_back(std::move(variant));
            } else {
                prepared.push_back(foldAlone(m_impl->Prepare(
                    unique[index].dataSource, unique[index].path)));
            }
        }
    }
    std::vector<uint8_t> needsFallback(prepared.size(), 0);
    std::vector<std::vector<TemplateValueKey>> grownKeepSets(prepared.size());
    if (independentPool.valid()) {
        const Preparers none(prepared.size());
        compileInPool(prepared, nullptr, &needsFallback, &grownKeepSets, &none);
        independentPool.get();
    } else {
        // No seeds, or nothing outside their groups: one pool, as before.
        Preparers preparers(prepared.size());
        for (auto& item : independent) prepared.push_back(std::move(item));
        for (auto& preparer : independentPreparers) preparers.push_back(std::move(preparer));
        independent.clear();
        needsFallback.resize(prepared.size(), 0);
        grownKeepSets.resize(prepared.size());
        compileInPool(prepared, nullptr, &needsFallback, &grownKeepSets, &preparers);
    }
    for (size_t i = 0; i < independent.size(); ++i) {
        prepared.push_back(std::move(independent[i]));
        needsFallback.push_back(independentFallback[i]);
        grownKeepSets.push_back(std::move(independentKeepSets[i]));
    }
    // Rejected template bindings (mapping/resource incompatibilities, or a
    // value the template folded) return to the Prefetch caller, which owns the
    // captured data-source lifetime and re-prepares them. Workers never
    // recapture or traverse a caller-provided source; they only compile.
    // Materials rejected over folded values by one template share its
    // structure: one seed keeping the template's arguments plus the union of
    // their differing values replaces the template and serves them all.
    struct Regroup {
        const MDLMaterial* prototype = nullptr;
        std::vector<size_t> indices;
        std::vector<TemplateValueKey> keptValues;
    };
    std::vector<Regroup> regroups;
    std::vector<Impl::Prepared> fallbacks;
    for (size_t i = 0; i < prepared.size(); ++i) {
        if (cancelled && cancelled()) break;
        if (!needsFallback[i]) continue;
        // A folded template rejected an edit: the material keeps its edited
        // values as arguments from here on (PromoteEdited), and it compiles alone.
        if (fold && !grownKeepSets[i].empty() && !m_impl->PromoteEdited(prepared[i].path, grownKeepSets[i])) {
            auto regroup = std::find_if(regroups.begin(), regroups.end(),
                [&](const Regroup& entry) {
                    return entry.prototype == prepared[i].templatePrototype.get();
                });
            if (regroup == regroups.end())
                regroup = regroups.insert(regroups.end(),
                    Regroup{prepared[i].templatePrototype.get(), {}, {}});
            regroup->indices.push_back(i);
            for (const auto& key : grownKeepSets[i])
                if (std::find(regroup->keptValues.begin(), regroup->keptValues.end(), key) ==
                    regroup->keptValues.end())
                    regroup->keptValues.push_back(key);
            continue;
        }
        fallbacks.push_back(foldAlone(m_impl->Prepare(
            prepared[i].source, prepared[i].path, false)));
    }
    std::vector<size_t> rebinds;
    for (const Regroup& regroup : regroups) {
        const size_t seedIndex = regroup.indices.front();
        auto seed = m_impl->Prepare(
            prepared[seedIndex].source, prepared[seedIndex].path, false);
        seed.foldParameters = true;
        seed.shareFoldedProgram = regroup.indices.size() > 1;
        seed.keptValues = regroup.keptValues;
        fallbacks.push_back(std::move(seed));
        rebinds.insert(rebinds.end(), regroup.indices.begin() + 1, regroup.indices.end());
    }
    if (!fallbacks.empty()) compileInPool(fallbacks, nullptr, nullptr, nullptr);
    // The other members bind against the templates those seeds published. A
    // bind that is still rejected compiles all-folded on its own, so the
    // fallback chain always terminates.
    std::vector<Impl::Prepared> rebound;
    for (const size_t index : rebinds) {
        if (cancelled && cancelled()) break;
        rebound.push_back(foldAlone(m_impl->Prepare(
            prepared[index].source, prepared[index].path)));
    }
    std::vector<uint8_t> stillRejected(rebound.size(), 0);
    if (!rebound.empty()) compileInPool(rebound, nullptr, &stillRejected, nullptr);
    std::vector<Impl::Prepared> lastResort;
    for (size_t i = 0; i < rebound.size(); ++i) {
        if (cancelled && cancelled()) break;
        if (!stillRejected[i]) continue;
        lastResort.push_back(foldAlone(m_impl->Prepare(
            rebound[i].source, rebound[i].path, false)));
    }
    if (!lastResort.empty()) compileInPool(lastResort, nullptr, nullptr, nullptr);
    texturePrefetch.reset();
    m_impl->batchWallNanoseconds += std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - batchStart).count();
}

} // namespace prism::materials
