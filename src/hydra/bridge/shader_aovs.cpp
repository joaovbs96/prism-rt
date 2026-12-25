#include "hydra/bridge/shader_aovs.h"

#include "core/exit_guard.h"
#include "core/progress.h"
#include "core/sized_thread.h"

#include "pxr/usd/ar/resolverContextBinder.h"

#include <algorithm>
#include <chrono>
#include <system_error>
#include <thread>

namespace prism::hydra::bridge {
namespace {
std::atomic<int64_t> gJobsRunning{0};
} // namespace

void _ResolveShaderAov(ShaderAovOutputs const &outputs, Snapshot const &snapshot, RayHit const &hit, float *values)
{
    std::fill_n(values, 3, prism::material_outputs::kMissValue);
    if (hit.geomid == static_cast<int>(RTC_INVALID_GEOMETRY_ID)) return;
    auto const found = outputs.find(snapshot.scene->getMaterial(hit));
    if (found == outputs.end()) return;
    auto const &[programs, index] = found->second;
    prism::MaterialOutputInfo const &info = programs->infos()[index];
    if (!info.valid || !programs->evaluate(index, hit, values))
        std::fill_n(values, 3, prism::material_outputs::kFailedValue);
    else if (info.channels == 1)
        values[1] = values[2] = values[0];
}

ShaderAovCompiler::~ShaderAovCompiler()
{
    if (!_job) return;
    // The job owns what it reads and ends on its own thread, which an exit
    // waits for (core/exit_guard.h).
    _job->cancelled->store(true, std::memory_order_relaxed);
    prism::exit_guard::Arm();
}

int64_t ShaderAovCompiler::JobsRunning() { return gJobsRunning.load(std::memory_order_relaxed); }

std::optional<std::vector<ShaderAovOutputs>> ShaderAovCompiler::Resolve(std::vector<std::string> const &sources,
    Snapshot const &snapshot, Inputs const &inputs, std::function<bool()> const &stopped)
{
    if (std::all_of(sources.begin(), sources.end(), [](auto const &source) { return source.empty(); }))
        return std::vector<ShaderAovOutputs>(sources.size());
    std::erase_if(_compiled, [](auto const &entry) { return entry.first.expired(); });
    for (;;) {
        auto const finished = [this] {
            return _job->results.wait_for(std::chrono::milliseconds(2)) == std::future_status::ready;
        };
        if (_job && finished()) _Finish();
        // One job for all values that materials lack, by the first path of each.
        auto missing = std::make_unique<Job>();
        bool wanted = false;
        for (auto const &[path, material] : snapshot.resolvedMaterials) {
            if (!material.use_count() || !snapshot.materialRequests.contains(path)) continue;
            auto const compiled = _compiled.find(material);
            for (std::string const &source : sources) {
                if (source.empty() || (compiled != _compiled.end() && compiled->second.contains(source))) continue;
                wanted = wanted || (_job && _job->sources.contains(source) && _job->materials.contains(material));
                missing->sources.insert(source);
                SdfPath &first = missing->materials.try_emplace(material, path).first->second;
                first = std::min(first, path);
            }
        }
        if (missing->sources.empty() || prism::exit_guard::Exiting()) break;
        if (!_job) _Start(std::move(missing), snapshot, inputs);
        // A job for values or materials no longer shown gives way.
        else if (!wanted) _job->cancelled->store(true, std::memory_order_relaxed);
        prism::progress::Scope progress(prism::Phase::Materials);
        while (!finished())
            if (stopped()) return std::nullopt;
    }

    std::vector<ShaderAovOutputs> outputs(sources.size());
    for (size_t i = 0; i < sources.size(); ++i) {
        if (sources[i].empty()) continue;
        for (auto const &[path, material] : snapshot.resolvedMaterials)
            if (auto const compiled = _compiled.find(material); compiled != _compiled.end())
                if (auto const value = compiled->second.find(sources[i]);
                    value != compiled->second.end() && value->second.programs)
                    outputs[i].emplace(material.get(), value->second);
        // An exit leaves values uncompiled.
        if (outputs[i].empty() && !snapshot.resolvedMaterials.empty() && !prism::exit_guard::Exiting())
            prism::logging::Current().warnOnce("hydra", "shader aov:" + sources[i],
                "no material of the scene has the source '" + sources[i] + "' of the AOV 'shader:" + sources[i] +
                "' (it is 0)");
    }
    return outputs;
}

void ShaderAovCompiler::_Finish()
{
    std::unique_ptr<Job> const job = std::move(_job);
    Results results;
    try {
        results = job->results.get();
    } catch (std::exception const &error) {
        std::vector<prism::MaterialOutputDesc> failed;
        for (std::string const &source : job->sources) failed.push_back({source, source});
        results.assign(job->materials.size(), std::make_shared<prism::FailedMaterialOutputs>(failed, error.what()));
    }
    size_t i = 0;
    for (auto const &[material, path] : job->materials) {
        auto const programs = results[i++];
        // Without programs the material has none of the values, or a cancel
        // came first.
        if (!programs && job->cancelled->load(std::memory_order_relaxed)) continue;
        auto &values = _compiled[material];
        for (std::string const &source : job->sources) values.insert_or_assign(source, ShaderAovProgram{});
        for (size_t k = 0; programs && k < programs->infos().size(); ++k) {
            prism::MaterialOutputInfo const &info = programs->infos()[k];
            values.insert_or_assign(info.name, ShaderAovProgram{programs, k});
            if (!info.valid)
                prism::logging::Current().warning("hydra", "material " + path.GetString() + ": output '" + info.name +
                    "': " + programs->failure(k) + " (its pixels in the AOV are NaN)");
        }
    }
}

void ShaderAovCompiler::_Start(std::unique_ptr<Job> job, Snapshot const &snapshot, Inputs const &inputs)
{
    std::vector<MaterialService::Request> requests;
    std::vector<prism::MaterialOutputDesc> outputs;
    for (auto const &[material, path] : job->materials) requests.push_back(snapshot.materialRequests.at(path));
    for (std::string const &source : job->sources) outputs.push_back({source, source});
    auto promise = std::make_shared<std::promise<Results>>();
    job->results = promise->get_future();
    std::function<void()> compile = [promise = std::move(promise), requests = std::move(requests),
                                     outputs = std::move(outputs), inputs, settings = snapshot.materialSettings,
                                     cancelled = job->cancelled] {
        prism::logging::Bind logBinding(&inputs.renderer->logger());
        prism::progress::Bind progressBinding(&inputs.renderer->progress());
        ++gJobsRunning;
        try {
            ArResolverContextBinder binder(inputs.resolverContext);
            MaterialService service(&SharedMdlContext(), inputs.renderer->options(), settings);
            service.SetResourceRevision(inputs.resourceRevision);
            promise->set_value(service.ResolveOutputs(requests, outputs, [&] {
                return cancelled->load(std::memory_order_relaxed) || prism::exit_guard::Exiting();
            }));
        } catch (...) {
            promise->set_exception(std::current_exception());
        }
        --gJobsRunning;
    };
    _compiles.fetch_add(static_cast<int64_t>(job->materials.size()), std::memory_order_relaxed);
    _job = std::move(job);
    // On a thread of its own: neither a stop nor a teardown waits for a
    // material's compile. The inner thread, with the stack compiles need, ends
    // with all that `compile` holds, before `running` lets an exit go on.
    try {
        std::thread([compile = std::move(compile), work = prism::exit_guard::Work()]() mutable {
            const prism::exit_guard::Work running = std::move(work);
            try { prism::SizedThread(std::move(compile)).join(); } catch (...) {}
        }).detach();
    } catch (std::system_error const &) {} // no thread: the broken promise reports it
}

} // namespace prism::hydra::bridge
