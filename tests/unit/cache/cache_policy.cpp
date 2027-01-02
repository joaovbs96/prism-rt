// The cache policy's model (src/cache/policy.h, docs/cache_internals.md):
// which pool a file belongs to, the driver tag of a pipeline cache, the
// defaults scaled by the volume size, and that every setting has a name in
// every front end.
#include "cache/policy.h"

#include "prism/defaults.h"
#include "prism/options.h"

#include <cstring>
#include <iostream>
#include <set>
#include <string>

namespace {

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

constexpr uint64_t kGiB = uint64_t(1) << 30;

} // namespace

int main()
{
    using namespace prism::cache;

    auto classify = [](const char* path) { return Classify(path); };
    check(classify("abc.tx.exr").cls == EntryClass::Entry && classify("abc.tx.exr").pool == Pool::Scene,
          "prepared texture: scene pool");
    check(classify("abc.gpu").gpuCopy && classify("abc.gpu").pool == Pool::Scene, "GPU copy: scene pool");
    check(classify("materials/x/y.mtlx").pool == Pool::Scene, "material source: scene pool");
    check(classify("materials/x.cutout.png").cutout && classify("materials/x.cutout.1001.png").cutout &&
              !classify("materials/x.png").cutout && !classify("x.cutout.png").cutout, "a texture's second name");
    check(classify("fingerprints/a.txt").fingerprint, "fingerprint record");
    for (const char* path : {"vulkan/a.spv", "metal/b.bin", "report/c.txt", "gpu-programs/p.prog",
                             "gpu-structure/s", "gpu-link-units/l", "generated-mdl/m.mdl"}) {
        const auto info = classify(path);
        check(info.cls == EntryClass::Entry && info.pool == Pool::Installation,
              std::string(path) + ": installation pool");
    }
    check(classify("vulkan/x.vkpc").pipelineCache, "pipeline cache");
    for (const char* path : {".lock", ".trim.lock", ".sessions/0123.manifest", "usage.idx"})
        check(classify(path).cls == EntryClass::Housekeeping, std::string(path) + ": housekeeping");
    check(classify("vulkan/a.spv.1.2.tmp").cls == EntryClass::Temporary, "temporary");
    check(classify("cache/a.tx.exr").cls == EntryClass::Unknown, "unknown folder: never removed");
    check(classify("notes.txt").cls == EntryClass::Unknown, "unknown file: never removed");

    const std::string tag = "9b172ca561d586a2cb6575cc2a9ec871-10de-2782-9b404000";
    check(PipelineCacheTag("003186d96ea7-249324-lib-" + tag + ".vkpc") == tag, "driver tag of a library cache");
    check(PipelineCacheTag("key-" + tag + "-stats.vkpc") == tag, "driver tag with statistics");
    check(PipelineCacheTag("key-" + tag + ".spv").empty(), "no tag outside pipeline caches");
    check(PipelineCacheTag("key-10de-2782-9b404000.vkpc").empty(), "no tag without the cache UUID");

    const prism::Limits defaults;
    auto policy = ResolvePolicy(defaults, 1000 * kGiB);
    check(policy.budgetBytes[size_t(Pool::Scene)] == 16 * kGiB, "scene budget capped at 16 GiB");
    check(policy.budgetBytes[size_t(Pool::Installation)] == 8 * kGiB, "installation budget capped at 8 GiB");
    check(policy.minFreeBytes == 10 * kGiB, "floor capped at 10 GiB");
    check(policy.maxAgeDays[size_t(Pool::Scene)] == 30 && policy.maxAgeDays[size_t(Pool::Installation)] == 60,
          "ages 30 and 60 days");
    check(policy.recentUseHours == 24 && policy.sessionCapBytes == 0, "grace 24 h, no session cap");
    policy = ResolvePolicy(defaults, 128 * kGiB);
    check(policy.budgetBytes[size_t(Pool::Scene)] == uint64_t(0.05 * 128 * kGiB), "scene budget 5% of 128 GiB");
    check(policy.budgetBytes[size_t(Pool::Installation)] == uint64_t(0.025 * 128 * kGiB),
          "installation budget 2.5% of 128 GiB");
    check(policy.minFreeBytes == 10 * kGiB, "floor capped at 10 GiB on 128 GiB");
    policy = ResolvePolicy(defaults, 64 * kGiB);
    check(policy.minFreeBytes == uint64_t(0.10 * 64 * kGiB), "floor 10% of 64 GiB");
    check(policy.budgetBytes[size_t(Pool::Scene)] == 4 * kGiB, "scene budget at least 4 GiB");
    policy = ResolvePolicy(defaults, 16 * kGiB);
    check(policy.budgetBytes[size_t(Pool::Scene)] == 4 * kGiB &&
              policy.budgetBytes[size_t(Pool::Installation)] == 2 * kGiB && policy.minFreeBytes == 2 * kGiB,
          "minimums on a small volume");
    policy = ResolvePolicy(defaults, 0);
    check(policy.budgetBytes[size_t(Pool::Scene)] == 16 * kGiB, "unknown volume: the caps");

    prism::Limits explicitLimits;
    explicitLimits.diskCacheGiB = 1.5;
    explicitLimits.shaderCacheGiB = 0.5;
    explicitLimits.cacheMaxAgeDays = 0;
    explicitLimits.shaderCacheMaxAgeDays = 7;
    explicitLimits.cacheRecentUseHours = 0;
    explicitLimits.sessionCacheGiB = 3.0;
    explicitLimits.cacheMinFreeGiB = 20.0;
    policy = ResolvePolicy(explicitLimits, 16 * kGiB);
    check(policy.budgetBytes[size_t(Pool::Scene)] == uint64_t(1.5 * kGiB) &&
              policy.budgetBytes[size_t(Pool::Installation)] == kGiB / 2,
          "explicit budgets replace the formula");
    check(policy.maxAgeDays[size_t(Pool::Scene)] == 0 && policy.maxAgeDays[size_t(Pool::Installation)] == 7,
          "explicit ages; 0 is no age limit");
    check(policy.recentUseHours == 0 && policy.sessionCapBytes == 3 * kGiB && policy.minFreeBytes == 20 * kGiB,
          "explicit grace, cap and floor");

    std::set<std::string> names;
    for (auto const* setting : kPolicySettings) {
        for (const char* name : {setting->env, setting->cli, setting->hydra, setting->sdk, setting->python}) {
            check(name && *name, "every setting has a name in every front end");
            check(names.insert(name).second, std::string("unique setting name ") + (name ? name : ""));
        }
        check(std::strncmp(setting->env, "PRISM_", 6) == 0, "environment variables start with PRISM_");
        check(std::strncmp(setting->cli, "--", 2) == 0, "flags start with --");
        check(std::strncmp(setting->hydra, "prism:device:", 13) == 0, "render settings are in the device group");
    }

    if (failures) return 1;
    std::cout << "cache policy: ok\n";
    return 0;
}
