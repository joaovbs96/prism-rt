#pragma once

// The material planner: the layout of a material set on a GPU device. Pure functions over what the producers offer,
// the device's caps and the settings; they run at load and commit only and
// are tested without a device (tests/unit/materials/planner_test.cpp).

#include "core/internal_export.h"
#include "material/program/device_caps.h"
#include "material/program/layout_rules.h"
#include "material/program/material_program.h"

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace prism::material {

struct PlannerPolicy {
    CallableMode callables = CallableMode::Auto; // Never without callables
};

// Kernel: the link unit, whose assembled kernel KernelTakesCallables still
// checks. Callables: one callable per program.
enum class Layout : uint8_t { Kernel, Callables };
PRISM_INTERNAL_API const char* LayoutName(Layout layout); // kernel, callables

// Value-free identity of a planned set: the layout, the program keys in
// dispatch order and the kernel features. Equal keys build the same pipeline.
struct SetKey {
    std::array<uint64_t, 2> digest{};
    auto operator<=>(SetKey const&) const = default;
};
PRISM_INTERNAL_API SetKey SetKeyOf(Layout layout, std::span<ProgramKey const> programs, uint64_t kernelFeatures);

// Set-level facts the device measures before planning.
struct ProgramSetFacts {
    bool layoutRule = true;          // false: diagnostics, the link unit for every set
    size_t kernelEstimateBytes = 0;  // kernel without materials + link unit estimate (0: not estimated)
    bool kernelBuiltBefore = false;  // a compute kernel of this set was built (Prefer)
    uint32_t programs = 0;           // distinct programs (0: not counted)
    uint32_t imagePrograms = 0;      // of them, programs that sample images
};
// The size rule's view of a set (layout_rules.h, CallablesBySize).
inline LayoutShape ShapeOf(DeviceMaterialCaps const& caps, uint32_t programs, uint32_t imagePrograms)
{
    return LayoutShape{caps.reordersCallables, programs, imagePrograms};
}

struct ProgramSetPlan {
    Layout layout = Layout::Kernel;
    std::string layoutReason;        // why callables (empty for the kernel)
    uint32_t materials = 0;          // materials of the set
    // Once the set's code exists (SealProgramSet); the layout changes below keep key current.
    std::vector<ProgramKey> programs;    // dispatch order
    uint64_t kernelFeatures = 0;
    SetKey key;
};

// What a planned set comes to, for statistics (devices publish it; hosts read it).
struct PlanCounts {
    bool planned = false;             // a set was planned on this device
    Layout layout = Layout::Kernel;
    uint32_t materials = 0;           // offered to the planner
    uint32_t programs = 0;            // programs of the sealed set
    uint64_t sets = 0;                // sets planned by this device
    uint64_t speculationMisses = 0;   // sealed plans that differed from what was speculated
};
PRISM_INTERNAL_API PlanCounts CountsOf(ProgramSetPlan const& plan);

// The layout of a set of `materials` materials.
PRISM_INTERNAL_API ProgramSetPlan PlanProgramSet(size_t materials, DeviceMaterialCaps const& caps,
                                                 PlannerPolicy const& policy, ProgramSetFacts const& facts);
// The link unit's kernel took callables (KernelTakesCallables or a failed compile).
PRISM_INTERNAL_API void MoveToCallables(ProgramSetPlan& plan, std::string reason);
// The programs of the set's code and the kernel features it compiles with.
PRISM_INTERNAL_API void SealProgramSet(ProgramSetPlan& plan, std::vector<ProgramKey> programs, uint64_t kernelFeatures);

// Early, while the materials load: whether speculative callables start.
struct EarlySet {
    size_t kernelEstimateBytes = 0;  // kernel without materials + estimate of the programs so far
    uint32_t programs = 0;           // distinct programs so far (0: not counted)
    uint32_t imagePrograms = 0;      // of them, programs that sample images
};
enum class EarlyReason : uint8_t { None, Estimate };
struct EarlyPlan {
    bool callables = false;
    EarlyReason reason = EarlyReason::None;
};
PRISM_INTERNAL_API EarlyPlan PlanEarly(EarlySet const& set, DeviceMaterialCaps const& caps,
                                       PlannerPolicy const& policy);

// What the early plans bet on when the set is planned: callables started for
// programs (Callables) or none (Kernel), and the raygen prediction's kernel
// features when one was made.
struct SpeculatedSet {
    Layout layout = Layout::Kernel;
    std::vector<ProgramKey> programs;
    std::optional<uint64_t> kernelFeatures;
};
// Empty when the sealed plan is what was speculated, else the first part that
// differs: "layout", "programs" (a callable not started early) or "kernel_features".
PRISM_INTERNAL_API std::string SpeculationMiss(SpeculatedSet const& early, ProgramSetPlan const& plan);

} // namespace prism::material
