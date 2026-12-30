#include "material/program/planner.h"

#include <algorithm>
#include <utility>

namespace prism::material {

ProgramSetPlan PlanProgramSet(size_t materials, DeviceMaterialCaps const& caps, PlannerPolicy const& policy,
                              ProgramSetFacts const& facts)
{
    ProgramSetPlan plan;
    plan.materials = uint32_t(materials);
    const CallableMode mode = caps.callables ? policy.callables : CallableMode::Never;
    if (facts.layoutRule)
        plan.layoutReason = ChooseLayout(mode, materials > 0, facts.kernelEstimateBytes, caps.kernelThresholdBytes,
                                         kEstimateMargin, facts.kernelBuiltBefore,
                                         ShapeOf(caps, facts.programs, facts.imagePrograms))
                                .reason;
    plan.layout = plan.layoutReason.empty() ? Layout::Kernel : Layout::Callables;
    return plan;
}

void MoveToCallables(ProgramSetPlan& plan, std::string reason)
{
    plan.layout = Layout::Callables;
    plan.layoutReason = std::move(reason);
    plan.key = SetKeyOf(plan.layout, plan.programs, plan.kernelFeatures);
}

PlanCounts CountsOf(ProgramSetPlan const& plan)
{
    PlanCounts counts;
    counts.planned = true;
    counts.layout = plan.layout;
    counts.materials = plan.materials;
    counts.programs = uint32_t(plan.programs.size());
    return counts;
}

const char* LayoutName(Layout layout)
{
    switch (layout) {
    case Layout::Kernel: return "kernel";
    case Layout::Callables: return "callables";
    }
    return "kernel";
}

SetKey SetKeyOf(Layout layout, std::span<ProgramKey const> programs, uint64_t kernelFeatures)
{
    // The program keys and the other fields as one text: ProgramKeyOf's two lanes.
    std::string text;
    text.reserve(16 + programs.size() * 16);
    auto put = [&](uint64_t value) { text.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
    put(uint64_t(layout));
    put(kernelFeatures);
    put(programs.size());
    for (ProgramKey const& program : programs) {
        put(program.digest[0]);
        put(program.digest[1]);
    }
    return SetKey{ProgramKeyOf(text).digest};
}

void SealProgramSet(ProgramSetPlan& plan, std::vector<ProgramKey> programs, uint64_t kernelFeatures)
{
    plan.programs = std::move(programs);
    plan.kernelFeatures = kernelFeatures;
    plan.key = SetKeyOf(plan.layout, plan.programs, plan.kernelFeatures);
}

EarlyPlan PlanEarly(EarlySet const& set, DeviceMaterialCaps const& caps, PlannerPolicy const& policy)
{
    const CallableMode mode = caps.callables ? policy.callables : CallableMode::Never;
    if (mode == CallableMode::Never) return {};
    if (SpeculateCallables(mode, set.kernelEstimateBytes, caps.kernelThresholdBytes, kEstimateMargin,
                           ShapeOf(caps, set.programs, set.imagePrograms)))
        return EarlyPlan{true, EarlyReason::Estimate};
    return {};
}

std::string SpeculationMiss(SpeculatedSet const& early, ProgramSetPlan const& plan)
{
    if (early.layout != plan.layout) return "layout";
    // A compute kernel compiles with the scene's pipeline: nothing else was bet on.
    if (plan.layout == Layout::Kernel) return {};
    for (ProgramKey const& program : plan.programs)
        if (std::find(early.programs.begin(), early.programs.end(), program) == early.programs.end())
            return "programs";
    if (early.kernelFeatures && *early.kernelFeatures != plan.kernelFeatures) return "kernel_features";
    return {};
}

} // namespace prism::material
