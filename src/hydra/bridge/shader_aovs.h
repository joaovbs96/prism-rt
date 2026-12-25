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
#include <string>
#include <unordered_map>
#include <vector>

namespace prism::hydra::bridge {

// One value's programs, by the material that has it.
using ShaderAovOutputs = std::unordered_map<Material const *, std::shared_ptr<prism::MaterialOutputs>>;

// The value at a pixel-centre hit in three floats: a single value in all of them, two with a zero
// after them; 0 where nothing has the value, NaN where it failed.
void _ResolveShaderAov(ShaderAovOutputs const &outputs, Snapshot const &snapshot, RayHit const &hit, float *values);

// Compiles the values when they are first shown and keeps them while their materials live.
// Used by the render thread only.
class ShaderAovCompiler {
public:
    // What the compiles read besides the snapshot.
    struct Inputs {
        std::shared_ptr<prism::RendererContext> renderer;
        ArResolverContext resolverContext;
        uint64_t resourceRevision = 0;
    };

    ~ShaderAovCompiler();
    // The value `source` of the snapshot's materials. Null when `stopped` ended the wait: the
    // compile goes on, and the next call finds it.
    std::shared_ptr<const ShaderAovOutputs> Resolve(std::string const &source, Snapshot const &snapshot,
                                                    Inputs const &inputs, std::function<bool()> const &stopped);

private:
    // By material (null: it does not have the value). The weak pointer tells a new material apart
    // from a freed one at the same address.
    using Compiled = std::map<std::weak_ptr<Material>, std::shared_ptr<prism::MaterialOutputs>, std::owner_less<>>;
    using Results = std::vector<std::shared_ptr<prism::MaterialOutputs>>;
    struct Job {
        std::string source;
        std::vector<std::weak_ptr<Material>> materials;
        std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
        std::future<Results> results;
    };

    // Starts the job for the materials without a result yet; false when all have one.
    bool _Start(std::string const &source, Snapshot const &snapshot, Inputs const &inputs);

    std::map<std::string, Compiled> _compiled;
    std::unique_ptr<Job> _job;
};

} // namespace prism::hydra::bridge
