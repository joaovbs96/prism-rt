#include "hydra/bridge/shader_aovs.h"

#include "core/exit_guard.h"
#include "core/progress.h"
#include "core/sized_thread.h"

#include "pxr/usd/ar/resolverContextBinder.h"

#include <algorithm>
#include <chrono>
#include <set>
#include <thread>

namespace prism::hydra::bridge {

void _ResolveShaderAov(ShaderAovOutputs const &outputs, Snapshot const &snapshot, RayHit const &hit, float *values)
{
    std::fill_n(values, 3, prism::material_outputs::kMissValue);
    if (hit.geomid == static_cast<int>(RTC_INVALID_GEOMETRY_ID)) return;
    auto const found = outputs.find(snapshot.scene->getMaterial(hit));
    if (found == outputs.end()) return;
    prism::MaterialOutputs const &programs = *found->second;
    prism::MaterialOutputInfo const &info = programs.infos().front();
    if (!info.valid || !programs.evaluate(0, hit, values))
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

std::shared_ptr<const ShaderAovOutputs> ShaderAovCompiler::Resolve(
    std::string const &source, Snapshot const &snapshot, Inputs const &inputs, std::function<bool()> const &stopped)
{
    std::erase_if(_compiled[source], [](auto const &entry) { return entry.first.expired(); });
    while (_job || _Start(source, snapshot, inputs)) {
        // A value no longer shown gives way to this one.
        if (_job->source != source) _job->cancelled->store(true, std::memory_order_relaxed);
        {
            prism::progress::Scope progress(prism::Phase::Materials);
            while (_job->results.wait_for(std::chrono::milliseconds(2)) != std::future_status::ready)
                if (stopped()) return nullptr;
        }
        auto const job = std::move(_job);
        Results results = job->results.get();
        if (job->cancelled->load(std::memory_order_relaxed)) continue;
        for (size_t i = 0; i < results.size(); ++i)
            _compiled[job->source].insert_or_assign(job->materials[i], std::move(results[i]));
    }

    auto outputs = std::make_shared<ShaderAovOutputs>();
    for (auto const &[material, programs] : _compiled[source])
        if (auto const alive = material.lock(); alive && programs) outputs->emplace(alive.get(), programs);
    bool const present = std::any_of(snapshot.resolvedMaterials.begin(), snapshot.resolvedMaterials.end(),
        [&](auto const &entry) { return outputs->contains(entry.second.get()); });
    if (!present && !snapshot.resolvedMaterials.empty())
        prism::logging::Current().warnOnce("hydra", "shader aov:" + source,
            "no material of the scene has the source '" + source + "' of the AOV 'shader:" + source + "' (it is 0)");
    return outputs;
}

bool ShaderAovCompiler::_Start(std::string const &source, Snapshot const &snapshot, Inputs const &inputs)
{
    // One request per material, the first path of those that share it.
    Compiled const &compiled = _compiled[source];
    std::map<SdfPath, std::shared_ptr<Material>> paths;
    for (auto const &[path, material] : snapshot.resolvedMaterials)
        if (material.use_count() && !compiled.contains(material) && snapshot.materialRequests.contains(path))
            paths.emplace(path, material);
    std::vector<MaterialService::Request> requests;
    auto job = std::make_unique<Job>();
    job->source = source;
    std::set<Material const *> requested;
    for (auto const &[path, material] : paths) {
        if (!requested.insert(material.get()).second) continue;
        requests.push_back(snapshot.materialRequests.at(path));
        job->materials.push_back(material);
    }
    if (requests.empty()) return false;

    // On a thread of its own: a stopped render leaves it running, and a teardown does not wait for
    // a material's compile.
    auto promise = std::make_shared<std::promise<Results>>();
    job->results = promise->get_future();
    std::thread([promise, source, requests = std::move(requests), inputs, settings = snapshot.materialSettings,
                 cancelled = job->cancelled, work = prism::exit_guard::Work()]() mutable {
        const prism::exit_guard::Work running = std::move(work);
        auto compile = [&] {
            prism::logging::Bind logBinding(&inputs.renderer->logger());
            prism::progress::Bind progressBinding(&inputs.renderer->progress());
            try {
                ArResolverContextBinder binder(inputs.resolverContext);
                MaterialService service(&SharedMdlContext(), inputs.renderer->options(), settings);
                service.SetResourceRevision(inputs.resourceRevision);
                Results results = service.ResolveOutputs(requests, {{source, source}},
                    [&] { return cancelled->load(std::memory_order_relaxed); });
                for (size_t i = 0; i < results.size(); ++i)
                    if (results[i] && !results[i]->infos().front().valid)
                        inputs.renderer->logger().warning("hydra", "material " + requests[i].path.GetString() +
                            ": output '" + source + "': " + results[i]->failure(0) +
                            " (its pixels in the AOV are NaN)");
                promise->set_value(std::move(results));
            } catch (...) {
                promise->set_exception(std::current_exception());
            }
        };
        // Material compiles recurse with the graph (core/sized_thread.h).
        prism::SizedThread(compile).join();
    }).detach();
    _job = std::move(job);
    return true;
}

} // namespace prism::hydra::bridge
