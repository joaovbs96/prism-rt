// The material planner without a device (src/material/program/planner.h,
// layout_rules.h): PRISM_VULKAN_CALLABLES values, the layout each mode picks,
// the exact kernel rule, the program-count rule of a device that links its
// callables (Metal), the per-set plan, the early rule behind the speculative
// callables, set keys and speculation misses.
//   prism_material_planner_test
#include "material/program/planner.h"
#include <array>
#include <cstdint>

#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}
using namespace prism::material;

constexpr size_t kib = 1024, threshold = 367 * kib;
constexpr double margin = 1.15;

void Modes()
{
    check(ParseCallableMode(nullptr) == CallableMode::Auto, "unset is auto");
    check(ParseCallableMode("auto") == CallableMode::Auto, "auto");
    check(ParseCallableMode("0") == CallableMode::Never, "0 is never");
    check(ParseCallableMode("1") == CallableMode::Always, "1 is always");
    check(ParseCallableMode("prefer") == CallableMode::Prefer, "prefer");
    check(ParseCallableMode("yes") == CallableMode::Always, "any other value is always, as before");
    check(CallableFallback(CallableMode::Auto) && CallableFallback(CallableMode::Prefer), "auto and prefer fall back");
    check(!CallableFallback(CallableMode::Never) && !CallableFallback(CallableMode::Always), "never and always do not");
}

void Layouts()
{
    struct Row {
        CallableMode mode;
        bool programs;
        size_t estimate;
        bool builtBefore;
        bool perProgram;
        const char* what;
    };
    const Row rows[] = {
        // Never: the compute kernel, whatever the size.
        {CallableMode::Never, true, 100 * kib, false, false, "never, small"},
        {CallableMode::Never, true, 4000 * kib, false, false, "never, large"},
        // Always: callables.
        {CallableMode::Always, true, 100 * kib, false, true, "always, small"},
        {CallableMode::Always, false, 0, false, true, "always, no programs"},
        // Auto: callables only well above the threshold (the link unit decides near it).
        {CallableMode::Auto, true, 100 * kib, false, false, "auto, small"},
        {CallableMode::Auto, true, 100 * kib, true, false, "auto ignores built kernels"},
        {CallableMode::Auto, true, 400 * kib, false, false, "auto, above the threshold within the margin"},
        {CallableMode::Auto, true, 500 * kib, false, true, "auto, above the margin"},
        {CallableMode::Auto, false, 0, false, false, "auto, no programs"},
        // Prefer: as auto above the margin; below, callables unless the set's kernel was built.
        {CallableMode::Prefer, true, 100 * kib, false, true, "prefer, small, new set"},
        {CallableMode::Prefer, true, 100 * kib, true, false, "prefer, small, kernel built before"},
        {CallableMode::Prefer, true, 400 * kib, true, false, "prefer, near the threshold, kernel built before"},
        {CallableMode::Prefer, true, 500 * kib, true, true, "prefer, above the margin"},
        {CallableMode::Prefer, false, 0, false, false, "prefer, no programs"},
    };
    for (Row const& row : rows) {
        const auto choice = ChooseLayout(row.mode, row.programs, row.estimate, threshold, margin, row.builtBefore);
        check(choice.perProgram == row.perProgram, std::string("layout: ") + row.what);
        check(choice.perProgram == !choice.reason.empty(), std::string("a reason exactly for callables: ") + row.what);
    }
    // The reasons the log printed before (auto and 1).
    check(ChooseLayout(CallableMode::Always, true, 0, threshold, margin, false).reason == "PRISM_VULKAN_CALLABLES=1",
          "the reason of 1");
    check(ChooseLayout(CallableMode::Auto, true, 600 * kib, threshold, margin, false).reason ==
              "600 KB kernel estimate above the 367 KB threshold",
          "the reason of auto above the threshold");
    check(kEstimateMargin == margin, "the estimate margin");
}

void KernelRule()
{
    struct Row {
        CallableMode mode;
        size_t kernel;
        bool tooLarge;
        const char* reason;
        bool asksTooLarge;
        const char* what;
    };
    const Row rows[] = {
        {CallableMode::Never, 900 * kib, true, "", false, "never keeps the kernel"},
        {CallableMode::Always, 0, false, "PRISM_VULKAN_CALLABLES=1", false, "always, unassembled"},
        {CallableMode::Auto, 400 * kib, true, "400 KB kernel above the 367 KB threshold", false,
         "auto above the threshold: the size decides"},
        {CallableMode::Auto, 300 * kib, true, "the kernel was too large for DXC in an earlier run", true,
         "auto below, too large before"},
        {CallableMode::Auto, 300 * kib, false, "", true, "auto below"},
        {CallableMode::Auto, 0, true, "", false, "auto, the kernel not assembled"},
        {CallableMode::Prefer, 400 * kib, false, "400 KB kernel above the 367 KB threshold", false,
         "prefer above the threshold"},
    };
    for (Row const& row : rows) {
        bool asked = false;
        const std::string reason = KernelTakesCallables(row.mode, row.kernel, threshold, [&] {
            asked = true;
            return row.tooLarge;
        });
        check(reason == row.reason, std::string("kernel rule: ") + row.what + " (got '" + reason + "')");
        check(asked == row.asksTooLarge, std::string("kernel rule asks for the marker: ") + row.what);
    }
}

void Speculation()
{
    check(!SpeculateCallables(CallableMode::Never, 4000 * kib, threshold, margin), "never speculates");
    check(SpeculateCallables(CallableMode::Always, 0, threshold, margin), "always speculates");
    check(SpeculateCallables(CallableMode::Prefer, 0, threshold, margin), "prefer speculates");
    check(!SpeculateCallables(CallableMode::Auto, 400 * kib, threshold, margin), "auto within the margin waits");
    check(SpeculateCallables(CallableMode::Auto, 500 * kib, threshold, margin), "auto above the margin speculates");
}

// The size rule with the device and the set's programs (CallablesBySize):
// shapes of measured sets, as the exact rule sees them.
void SizeRule()
{
    struct Row {
        bool reorders;
        uint32_t programs, imagePrograms;
        size_t kernel;
        bool callables;
        const char* kept; // KernelKeptBySize
        const char* what;
    };
    const Row rows[] = {
        {true, 10, 3, 1359 * kib, true, "", "reorders, many shading programs (prune)"},
        {true, 13, 0, 947 * kib, true, "", "reorders, many procedural programs (heavy)"},
        {true, 3, 1, 620 * kib, true, "", "reorders, three programs, one textured (objpbr)"},
        {true, 3, 0, 431 * kib, true, "", "reorders, three untextured programs just above (spheres)"},
        {true, 4, 4, 591 * kib, false, "4 of 4 programs sample images", "reorders, textured programs (objtex)"},
        {true, 1, 1, 446 * kib, false, "1 programs", "reorders, one program (udim)"},
        {true, 2, 0, 600 * kib, false, "2 programs", "reorders, two programs"},
        {true, 4, 2, 600 * kib, true, "", "reorders, half the programs textured"},
        {true, 3, 1, 300 * kib, false, "", "reorders, below the threshold"},
        {true, 0, 0, 400 * kib, true, "", "reorders, programs not counted: the size alone"},
        {false, 10, 3, 1359 * kib, false, "the device does not reorder callables", "no reordering, below the limit"},
        {false, 13, 0, 1500 * kib, true, "", "no reordering, above the limit"},
        {false, 1, 0, 300 * kib, false, "", "no reordering, small"},
    };
    for (Row const& row : rows) {
        const LayoutShape shape{row.reorders, row.programs, row.imagePrograms};
        const std::string reason = CallablesBySize(shape, row.kernel, double(threshold), threshold, "kernel");
        check(reason.empty() != row.callables, std::string("size rule: ") + row.what + " (got '" + reason + "')");
        const std::string kept = KernelKeptBySize(shape, row.kernel, threshold);
        check(kept == row.kept, std::string("kept reason: ") + row.what + " (got '" + kept + "')");
        bool asked = false;
        const std::string exact = KernelTakesCallables(CallableMode::Auto, row.kernel, threshold, [&] {
            asked = true;
            return false;
        }, shape);
        check(exact == reason, std::string("exact rule follows the size rule: ") + row.what);
        const auto early = ChooseLayout(CallableMode::Auto, true, row.kernel, threshold, 1.0, false, shape);
        check(early.perProgram == row.callables, std::string("early rule follows the size rule: ") + row.what);
        check(SpeculateCallables(CallableMode::Auto, row.kernel, threshold, 1.0, shape) == row.callables,
              std::string("speculation follows the size rule: ") + row.what);
    }
    check(CallablesBySize({false, 13, 0}, 1500 * kib, double(threshold), threshold, "kernel") ==
              "1500 KB kernel above 4x the 367 KB threshold (the device does not reorder callables)",
          "the reason without reordering");
    // The overrides keep their meaning on every device.
    const LayoutShape noReorder{false, 10, 0};
    check(ChooseLayout(CallableMode::Always, true, 0, threshold, margin, false, noReorder).perProgram,
          "1 gives callables without reordering");
    check(KernelTakesCallables(CallableMode::Always, 100 * kib, threshold, [] { return false; }, noReorder) ==
              "PRISM_VULKAN_CALLABLES=1",
          "1 in the exact rule without reordering");
    check(KernelTakesCallables(CallableMode::Never, 4000 * kib, threshold, [] { return true; },
                               LayoutShape{true, 10, 0})
              .empty(),
          "0 keeps the kernel on a device that reorders");
    // Without reordering the too-large marker still moves a set to callables.
    check(KernelTakesCallables(CallableMode::Auto, 300 * kib, threshold, [] { return true; }, noReorder) ==
              "the kernel was too large for DXC in an earlier run",
          "the too-large marker without reordering");
}

DeviceMaterialCaps Vulkan(bool callables)
{
    DeviceMaterialCaps caps;
    caps.device = "vulkan";
    caps.callables = callables;
    caps.kernelThresholdBytes = threshold;
    return caps;
}

void ProgramSets()
{
    struct Row {
        CallableMode mode;
        bool callables;
        size_t materials;
        size_t estimate;
        bool builtBefore;
        bool layoutRule;
        Layout layout;
        const char* reason;
        const char* what;
    };
    const char* aboveReason = "500 KB kernel estimate above the 367 KB threshold";
    const Row rows[] = {
        {CallableMode::Auto, true, 2, 100 * kib, false, true, Layout::Kernel, "", "small"},
        {CallableMode::Auto, true, 2, 500 * kib, false, true, Layout::Callables, aboveReason, "large"},
        {CallableMode::Always, false, 1, 500 * kib, false, true, Layout::Kernel, "",
         "no ray tracing pipelines: never callables"},
        {CallableMode::Auto, true, 0, 0, false, true, Layout::Kernel, "", "no materials"},
        {CallableMode::Always, true, 1, 0, false, false, Layout::Kernel, "", "the layout rule off (diagnostics)"},
        {CallableMode::Always, true, 1, 0, false, true, Layout::Callables, "PRISM_VULKAN_CALLABLES=1", "always"},
        {CallableMode::Prefer, true, 1, 100 * kib, true, true, Layout::Kernel, "", "prefer with a built kernel"},
    };
    for (Row const& row : rows) {
        ProgramSetFacts facts;
        facts.layoutRule = row.layoutRule;
        facts.kernelEstimateBytes = row.estimate;
        facts.kernelBuiltBefore = row.builtBefore;
        PlannerPolicy policy;
        policy.callables = row.mode;
        const ProgramSetPlan plan = PlanProgramSet(row.materials, Vulkan(row.callables), policy, facts);
        const std::string what = std::string("set: ") + row.what;
        check(plan.layout == row.layout, what + ": layout");
        check(plan.layoutReason == row.reason, what + ": reason '" + plan.layoutReason + "'");
        check(plan.materials == row.materials, what + ": materials");
    }

    const ProgramSetPlan small = PlanProgramSet(2, Vulkan(true), PlannerPolicy{}, {});
    ProgramSetPlan moved = small;
    MoveToCallables(moved, "the kernel is too large for DXC");
    check(moved.layout == Layout::Callables && moved.layoutReason == "the kernel is too large for DXC",
          "moved to callables by the kernel rule");

    // The counts of a plan (statistics): the materials, the programs of the sealed set, the layout.
    {
        const PlanCounts none{};
        check(!none.planned && none.materials == 0 && none.sets == 0, "no counts before a plan");
        PlanCounts counts = CountsOf(small);
        check(counts.planned && counts.materials == 2 && counts.layout == Layout::Kernel && counts.programs == 0,
              "a planned set counts its materials");
        ProgramSetPlan sealed = PlanProgramSet(3, Vulkan(true), PlannerPolicy{}, {});
        SealProgramSet(sealed, std::vector<ProgramKey>(3), 0);
        counts = CountsOf(sealed);
        check(counts.materials == 3 && counts.programs == 3, "the counts name the sealed programs");
        MoveToCallables(sealed, "reason");
        check(CountsOf(sealed).layout == Layout::Callables, "moved to callables");
    }

    BackendSet set;
    check(!set.contains(Backend::Mdl), "an empty backend set");
    set |= BackendSet{Backend::Mdl};
    check(set.contains(Backend::Mdl) && set == BackendSet{Backend::Mdl}, "a backend inserted");
    check(Vulkan(true).backends.contains(Backend::Mdl), "devices compile MDL programs");
}

void Early()
{
    struct Row {
        CallableMode mode;
        bool callables;
        size_t estimate;
        EarlyReason reason;
        const char* what;
    };
    const Row rows[] = {
        {CallableMode::Auto, true, 100 * kib, EarlyReason::None, "auto, small"},
        {CallableMode::Auto, true, 500 * kib, EarlyReason::Estimate, "auto, large"},
        {CallableMode::Always, false, 500 * kib, EarlyReason::None, "no ray tracing pipelines"},
        {CallableMode::Never, true, 4000 * kib, EarlyReason::None, "never"},
        {CallableMode::Prefer, true, 0, EarlyReason::Estimate, "prefer"},
    };
    for (Row const& row : rows) {
        DeviceMaterialCaps caps = Vulkan(row.callables);
        PlannerPolicy policy;
        policy.callables = row.mode;
        EarlySet set;
        set.kernelEstimateBytes = row.estimate;
        const EarlyPlan early = PlanEarly(set, caps, policy);
        check(early.reason == row.reason, std::string("early: ") + row.what);
        check(early.callables == (row.reason != EarlyReason::None), std::string("early, callables: ") + row.what);
    }
}

// The planner with the device and the counted programs (ProgramSetFacts, EarlySet).
void ShapedPlans()
{
    DeviceMaterialCaps caps = Vulkan(true);
    PlannerPolicy policy;
    const size_t offered = 10;
    ProgramSetFacts facts;
    facts.kernelEstimateBytes = 1359 * kib;
    facts.programs = 10;
    facts.imagePrograms = 3;
    check(PlanProgramSet(offered, caps, policy, facts).layout == Layout::Callables, "plan: reorders, many programs");
    facts.imagePrograms = 8;
    check(PlanProgramSet(offered, caps, policy, facts).layout == Layout::Kernel, "plan: reorders, mostly textured");
    facts.imagePrograms = 3;
    caps.reordersCallables = false;
    check(PlanProgramSet(offered, caps, policy, facts).layout == Layout::Kernel, "plan: no reordering");
    policy.callables = CallableMode::Always;
    check(PlanProgramSet(offered, caps, policy, facts).layout == Layout::Callables, "plan: no reordering, 1");
    policy.callables = CallableMode::Auto;
    EarlySet set;
    set.kernelEstimateBytes = 1359 * kib;
    set.programs = 10;
    check(!PlanEarly(set, caps, policy).callables, "early: no reordering waits for the link unit");
    caps.reordersCallables = true;
    check(PlanEarly(set, caps, policy).callables, "early: reorders, many programs");
    set.programs = 2;
    check(!PlanEarly(set, caps, policy).callables, "early: reorders, two programs so far");
}

void SetKeys()
{
    const ProgramKey a = ProgramKeyOf("a"), b = ProgramKeyOf("b");
    const std::vector<ProgramKey> ab{a, b}, ba{b, a};
    const SetKey key = SetKeyOf(Layout::Callables, ab, 0x3u);
    check(key == SetKeyOf(Layout::Callables, ab, 0x3u), "set key: deterministic");
    check(key != SetKeyOf(Layout::Kernel, ab, 0x3u), "set key: layout");
    check(key != SetKeyOf(Layout::Callables, ba, 0x3u), "set key: dispatch order");
    check(key != SetKeyOf(Layout::Callables, std::vector<ProgramKey>{a}, 0x3u), "set key: programs");
    check(key != SetKeyOf(Layout::Callables, ab, 0x1u), "set key: kernel features");
    // Features above bit 31 count, and the keys of sets without one keep their value.
    const uint64_t above = 1ull << 40;
    check(key != SetKeyOf(Layout::Callables, ab, above | 0x3u), "set key: a kernel feature above bit 31");
    check(SetKeyOf(Layout::Callables, ab, above) != SetKeyOf(Layout::Callables, ab, above << 1),
          "set key: two kernel features above bit 31");
    check(key.digest == std::array<uint64_t, 2>{0x6ff44fdda5ffd2cfull, 0xdf9e0ea85cc5fceeull}, "set key: its value");
    ProgramSetPlan wide;
    wide.layout = Layout::Callables;
    SealProgramSet(wide, ab, above | 0x3u);
    check(wide.kernelFeatures == (above | 0x3u) && wide.key == SetKeyOf(Layout::Callables, ab, above | 0x3u),
          "sealed key with a kernel feature above bit 31");
    check(std::string(LayoutName(Layout::Kernel)) == "kernel" && std::string(LayoutName(Layout::Callables)) == "callables",
          "layout names");

    // The key follows the layout changes after sealing.
    ProgramSetPlan plan;
    SealProgramSet(plan, ab, 0x3u);
    check(plan.key == SetKeyOf(Layout::Kernel, ab, 0x3u), "sealed key");
    MoveToCallables(plan, "too large");
    check(plan.key == key, "key after MoveToCallables");
}

void SpeculationMisses()
{
    const ProgramKey a = ProgramKeyOf("a"), b = ProgramKeyOf("b");
    auto sealed = [&](Layout layout, std::vector<ProgramKey> programs, uint64_t features) {
        ProgramSetPlan plan;
        plan.layout = layout;
        SealProgramSet(plan, std::move(programs), features);
        return plan;
    };
    SpeculatedSet none;
    check(SpeculationMiss(none, sealed(Layout::Kernel, {a}, 1u)).empty(), "kernel, nothing speculated");
    check(SpeculationMiss(none, sealed(Layout::Callables, {a}, 1u)) == "layout", "callables not speculated");
    SpeculatedSet bet;
    bet.layout = Layout::Callables;
    bet.programs = {b, a};
    check(SpeculationMiss(bet, sealed(Layout::Kernel, {a}, 1u)) == "layout", "callables speculated, kernel built");
    check(SpeculationMiss(bet, sealed(Layout::Callables, {a, b}, 1u)).empty(), "same programs in another order");
    check(SpeculationMiss(bet, sealed(Layout::Callables, {a, ProgramKeyOf("c")}, 1u)) == "programs",
          "a program not started early");
    bet.kernelFeatures = 1u;
    check(SpeculationMiss(bet, sealed(Layout::Callables, {a}, 1u)).empty(), "predicted features");
    check(SpeculationMiss(bet, sealed(Layout::Callables, {a}, 3u)) == "kernel_features", "mispredicted features");
    check(SpeculationMiss(bet, sealed(Layout::Callables, {a}, (1ull << 32) | 1u)) == "kernel_features",
          "a mispredicted feature above bit 31");
}

} // namespace

// The program-count rule of a device that links its callables (Metal).
void ProgramCountRule()
{
    const char* setting = "PRISM_METAL_CALLABLES";
    struct Row {
        const char* what;
        CallableMode mode;
        uint32_t programs;
        bool edited;
        bool callables;
    };
    const Row rows[] = {
        {"never, many programs", CallableMode::Never, 8, true, false},
        {"always, one program", CallableMode::Always, 1, false, true},
        {"auto, no programs", CallableMode::Auto, 0, true, false},
        {"auto, one program", CallableMode::Auto, 1, false, false},
        {"auto, two programs", CallableMode::Auto, 2, false, false},
        {"auto, three programs", CallableMode::Auto, 3, false, true},
        {"auto, two programs after a structural edit", CallableMode::Auto, 2, true, true},
        {"auto, one program after a structural edit", CallableMode::Auto, 1, true, true},
        {"prefer as auto, two programs", CallableMode::Prefer, 2, false, false},
        {"prefer as auto, three programs", CallableMode::Prefer, 3, false, true},
    };
    for (Row const& row : rows) {
        const std::string reason = CallablesByPrograms(row.mode, row.programs, row.edited, setting);
        check(reason.empty() == !row.callables, std::string("program-count rule: ") + row.what + " (got '" + reason + "')");
    }
    check(CallablesByPrograms(CallableMode::Always, 1, false, setting) == "PRISM_METAL_CALLABLES=1",
          "program-count rule: the setting in the reason");
    check(CallablesByPrograms(CallableMode::Auto, 4, false, setting) == "4 programs",
          "program-count rule: the program count in the reason");
}

int main()
{
    Modes();
    ProgramCountRule();
    Layouts();
    KernelRule();
    Speculation();
    SizeRule();
    ProgramSets();
    ShapedPlans();
    Early();
    SetKeys();
    SpeculationMisses();
    if (failures) return 1;
    std::cout << "material planner: all checks passed\n";
    return 0;
}
