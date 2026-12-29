// The material pre-warm: the scene-independent initialization of the first
// material, once per context and MaterialX paths for the whole process.
#include "material_service_impl.h"

#include "core/exit_guard.h"
#include "renderer/runtime.h"
#include "material/materialx/document_file.h"

namespace prism::materials {
using namespace service_detail;

namespace {

PrewarmResult RunPrewarm(mdl::Context* context, const std::string& libraries,
                         const std::string& mdlPath, const std::filesystem::path& cacheDir,
                         unsigned workers,
                         std::shared_ptr<const prism::color::ColorManagement> const& color)
{
    const auto start = std::chrono::steady_clock::now();
    prism::load_profile::Scope profile("materials.prewarm");
    PrewarmResult result;
    try {
        // Three independent parts, run at the same time (the pre-warm is on
        // the first render's critical path): hdMtlx's standard library,
        // loaded by the first hdMtlx conversion; the generator's standard
        // library and digest, with a generator for each worker of the first
        // batch; and the MDL modules generated materials import.
        auto hdMtlx = std::async(std::launch::async, [&] {
            prism::load_profile::Scope part("materials.prewarm.hdmtlx");
            (void)StandardLibrary(libraries);
        });
        auto generators = std::async(std::launch::async, [&] {
            prism::load_profile::Scope part("materials.prewarm.generators");
            MDLGenerator::reserveWorkers(libraries, workers, color.get());
        });
        // As Prefetch registers them; loading modules by name needs the path.
        if (!mdlPath.empty()) {
            context->add_mdl_path(mdlPath);
            context->add_resource_path(mdlPath);
        }
        context->add_resource_path(Utf8(cacheDir));
        if (!prism::exit_guard::Exiting()) {
            prism::load_profile::Scope part("materials.prewarm.support_modules");
            result.error = LoadSupportModules(*context, libraries, cacheDir, *color);
        }
        hdMtlx.get();
        generators.get();
    } catch (const std::exception& error) {
        result.error = error.what();
    } catch (...) {
        result.error = "unknown exception";
    }
    result.seconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - start).count();
    // Runs once per key, so this is logged once.
    if (!result.error.empty())
        TF_WARN("[Hydra Material] Material pre-warm failed; materials initialize "
                "on first use: %s", result.error.c_str());
    return result;
}

} // namespace

namespace service_detail {

// One pre-warm per context and MaterialX paths for the whole process: the
// initialized state is process-wide, while services come and go per build.
std::mutex gPrewarmMutex;
std::map<std::string, std::shared_future<PrewarmResult>>& gPrewarms =
    *new std::map<std::string, std::shared_future<PrewarmResult>>();
std::atomic<uint64_t> gPrewarmJobs{0};

std::string PrewarmContextPrefix(const mdl::Context* context)
{
    return std::to_string(reinterpret_cast<std::uintptr_t>(context)) + "\n";
}

const mx::DocumentPtr& StandardLibrary(const std::string& libraries)
{
    const mx::DocumentPtr& library = HdMtlxStdLibraries();
#ifdef _WIN32
    static std::once_flag read;
    if (!libraries.empty())
        std::call_once(read, [&] {
            if (library->getNodeDefs().empty())
                prism::materialx::LoadLibraryDocuments(mx::FileSearchPath(libraries), library);
        });
#endif
    return library;
}

} // namespace service_detail

std::shared_future<PrewarmResult> MaterialService::Impl::FindPrewarm() const
{
    std::lock_guard lock(gPrewarmMutex);
    const auto found = gPrewarms.find(prewarmKey);
    return found != gPrewarms.end() ? found->second : prewarm;
}

void MaterialService::Impl::AwaitPrewarm()
{
    const auto running = FindPrewarm();
    if (!running.valid() ||
        running.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        return;
    const auto start = std::chrono::steady_clock::now();
    running.wait();
    prewarmWaitNanoseconds += std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start).count();
}

void MaterialService::Prewarm()
{
    Impl& impl = *m_impl;
    if (!impl.prewarmEnabled || !impl.context || !impl.context->is_valid() ||
        impl.libraries.empty()) return;
    // The pre-warm outlives the caller's scope, and the process may exit while it runs
    // (the SDK and Python never arm the guard): exit waits for it (core/exit_guard.h).
    prism::exit_guard::Arm();
    std::lock_guard lock(gPrewarmMutex);
    auto& entry = gPrewarms[impl.prewarmKey];
    if (!entry.valid()) {
        try {
            // Owns copies only: the service may be destroyed while it runs.
            entry = std::async(std::launch::async,
                [context = impl.context, libraries = impl.libraries,
                 mdlPath = impl.mdlPath, cacheDir = impl.CacheDir(),
                 workers = impl.materialWorkers, color = impl.materials.color,
                 work = prism::exit_guard::Work()]() mutable {
                    // Ends with the pre-warm (the future keeps this callable).
                    const prism::exit_guard::Work running = std::move(work);
                    return RunPrewarm(context, libraries, mdlPath, cacheDir, workers, color);
                }).share();
            ++gPrewarmJobs;
        } catch (const std::exception& error) {
            gPrewarms.erase(impl.prewarmKey);
            TF_WARN("[Hydra Material] Cannot start the material pre-warm: %s",
                    error.what());
            return;
        }
    }
    impl.prewarm = entry;
}

void MaterialService::WaitForPrewarm()
{
    const auto running = m_impl->FindPrewarm();
    if (running.valid()) running.wait();
}

std::thread StartEarlyPrewarm(prism::RendererOptions options)
{
    if (!options.materials.prewarm || options.materials.materialxLibraries.empty()) return {};
    // Before the thread asks for the cache folder: the first to ask settles it for the process, and
    // the renderer these options are for may come later.
    prism::Runtime::Instance().Configure(options);
    return std::thread([options = std::move(options)] {
        try {
            prism::load_profile::Scope profile("materials.early_start");
            mdl::Context& context = SharedMdlContext();
            if (!context.is_valid()) return;
            prism::MaterialSettings settings;
            // The renderer's own reports a config it cannot use as asked.
            const auto silent = [](std::string const&) {};
            settings.color = prism::color::ColorManagement::CreateOrFallback(options.color, false, silent, silent);
            settings.cacheDirectory = prism::cache::Root();
            // On the process-lifetime context the pre-warm owns what it uses
            // and outlives this service.
            MaterialService(&context, options, std::move(settings)).Prewarm();
        } catch (const std::exception& error) {
            TF_WARN("[Hydra Material] Cannot start the material pre-warm early: %s", error.what());
        } catch (...) {
        }
    });
}

void WaitForPrewarms()
{
    std::vector<std::shared_future<PrewarmResult>> pending;
    {
        std::lock_guard lock(gPrewarmMutex);
        for (const auto& [key, prewarm] : gPrewarms)
            if (prewarm.valid()) pending.push_back(prewarm);
    }
    for (const auto& prewarm : pending) prewarm.wait();
}

} // namespace prism::materials
