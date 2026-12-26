// Material values as AOVs (docs/hydra.md, "Material AOVs"): the bound AOV "shader:<name>" shows the
// value `name` of each material, compiled apart from the material as the CLI's --material-aov is.
#pragma once

#include "hydra/bridge/snapshot.h"
#include "material/material_output_values.h"
#include "renderer/renderer_context.h"

#include "pxr/usd/ar/resolverContext.h"

#include <atomic>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace prism::hydra::bridge {

// A material's value: output `index` of `programs`, or null where the material does not have it.
struct ShaderAovProgram {
    std::shared_ptr<prism::MaterialOutputs> programs;
    size_t index = 0;
};
// One value's programs, by the material that has it.
using ShaderAovOutputs = std::unordered_map<Material const *, ShaderAovProgram>;

// The value at a pixel-centre hit in three floats: a single value in all of them, two with a zero
// after them; 0 where nothing has the value, NaN where it failed.
void _ResolveShaderAov(ShaderAovOutputs const &outputs, Snapshot const &snapshot, RayHit const &hit, float *values);

// Compiles the values when they are first shown and keeps them while their materials live.
// Used by the render thread only, but for the counts.
class ShaderAovCompiler {
public:
    // What the compiles read besides the snapshot.
    struct Inputs {
        std::shared_ptr<prism::RendererContext> renderer;
        ArResolverContext resolverContext;
        uint64_t resourceRevision = 0;
    };

    ~ShaderAovCompiler();
    // The values `sources` (empty: none) of the snapshot's materials. No result when `stopped`
    // ended the wait: the compile goes on, and the next call finds it.
    std::optional<std::vector<ShaderAovOutputs>> Resolve(std::vector<std::string> const &sources,
        Snapshot const &snapshot, Inputs const &inputs, std::function<bool()> const &stopped);

    // The materials compiled for values so far, and the process's jobs that compile now.
    int64_t Compiles() const { return _compiles.load(std::memory_order_relaxed); }
    static int64_t JobsRunning();

private:
    // The weak pointer tells a new material apart from a freed one at the same address.
    template<class T> using ByMaterial = std::map<std::weak_ptr<Material>, T, std::owner_less<>>;
    using Results = std::vector<std::shared_ptr<prism::MaterialOutputs>>;
    struct Job {
        std::set<std::string> sources;
        ByMaterial<SdfPath> materials; // with a path of each, in the order of the results
        std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
        std::future<Results> results;
    };

    void _Start(std::unique_ptr<Job> job, Snapshot const &snapshot, Inputs const &inputs);
    // Waits for the job and keeps what it compiled.
    void _Finish();

    ByMaterial<std::map<std::string, ShaderAovProgram>> _compiled;
    std::unique_ptr<Job> _job;
    std::atomic<int64_t> _compiles{0};
};

} // namespace prism::hydra::bridge
