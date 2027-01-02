// The trim engine (src/cache/trim_engine.h, docs/cache_internals.md "Trims"):
// the order of removal, the pools, locked files, the recent-use grace, the
// absence guard, the usage index, the two phases, session-scoped entries,
// start-trim spacing, the floor eviction and the triggers. The stores' locks
// and manifests come from a test double (testing::SetStoreAccess) and the
// time from an injected clock.
#include "../scoped_cache_dir.h"

#include "cache/cache.h"
#include "cache/policy.h"
#include "cache/store.h"
#include "cache/trim_engine.h"
#include "cache/usage_index.h"
#include "core/resource_limits.h"
#include "prism/options.h"
#include "renderer/runtime.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace prism::cache;

namespace {

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

constexpr uint64_t kMiB = uint64_t(1) << 20;
constexpr int64_t kHour = 3600;
constexpr int64_t kDay = 24 * kHour;
// A process id nothing uses.
constexpr uint64_t kDeadPid = 2147483000ull;

int64_t SystemSeconds()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// The trims' "now"; files are dated relative to it.
const int64_t kNow = SystemSeconds();

// Writes `bytes` bytes last modified `ageSeconds` before kNow (negative: in
// the future).
void write(fs::path const& path, uint64_t bytes, int64_t ageSeconds = 0)
{
    fs::create_directories(path.parent_path());
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << std::string(bytes, 'x');
    }
    const int64_t offset = (kNow - ageSeconds) - SystemSeconds();
    fs::last_write_time(path, fs::file_time_type::clock::now() + std::chrono::seconds(offset));
}

void writeText(fs::path const& path, std::string const& text)
{
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

std::string key(fs::path const& store)
{
    return store.lexically_normal().generic_string();
}

// The stores' locks and manifests.
struct FakeStores {
    std::map<std::string, std::vector<ManifestInfo>> manifests;
    // From the second listing of a store on (the deletion step): these manifests too.
    std::map<std::string, std::vector<ManifestInfo>> appearLater;
    std::map<std::string, int> listings;
    std::vector<std::string> removedManifests;
    std::function<void()> onExclusive;
    bool trimLockBusy = false;
    bool exclusiveBusy = false;
    std::vector<fs::path> legacy;
    bool legacyInUse = false;
    std::vector<std::pair<fs::path, ManifestInfo>> own;
    std::vector<bool> released;  // what each release callback returned
    int exclusiveCalls = 0;

    void install()
    {
        testing::StoreAccess access;
        access.tryTrimLock = [this](fs::path const&) -> std::shared_ptr<void> {
            return trimLockBusy ? nullptr : std::make_shared<int>(1);
        };
        access.exclusiveLock = [this](fs::path const&, std::chrono::milliseconds) -> std::shared_ptr<void> {
            ++exclusiveCalls;
            if (onExclusive) {
                auto hook = std::move(onExclusive);
                onExclusive = {};
                hook();
            }
            return exclusiveBusy ? nullptr : std::make_shared<int>(1);
        };
        access.listManifests = [this](fs::path const& store) {
            const std::string k = key(store);
            auto result = manifests[k];
            if (++listings[k] > 1)
                for (auto const& later : appearLater[k]) result.push_back(later);
            return result;
        };
        access.removeDeadManifest = [this](ManifestInfo const& manifest) {
            if (manifest.live) return false;
            removedManifests.push_back(manifest.id);
            for (auto& [k, list] : manifests)
                std::erase_if(list, [&](ManifestInfo const& m) { return m.id == manifest.id; });
            return true;
        };
        access.legacyEntries = [this](fs::path const&) { return legacy; };
        access.legacyLayoutInUse = [this](fs::path const&) { return legacyInUse; };
        access.releaseSessions = [this](auto const& beforeUnlock) {
            for (auto const& [store, manifest] : own) released.push_back(beforeUnlock(store, manifest));
            own.clear();
        };
        testing::SetStoreAccess(access);
    }
};

ManifestInfo manifest(std::string id, bool live, std::vector<std::string> used, std::vector<std::string> scoped = {},
                      std::vector<std::string> drivers = {})
{
    ManifestInfo info;
    info.id = std::move(id);
    info.live = live;
    info.used = std::move(used);
    info.sessionScoped = std::move(scoped);
    info.driverTags = std::move(drivers);
    return info;
}

PolicySettings settings(uint64_t sceneBudget, uint64_t installationBudget, int graceHours = 0)
{
    PolicySettings result;
    result.budgetBytes = {sceneBudget, installationBudget};
    result.maxAgeDays = {30, 60};
    result.recentUseHours = graceHours;
    result.driverTagUnseenDays = 7;
    return result;
}

PolicyTrimRequest request(fs::path const& store, PolicySettings const& policy, std::vector<std::string>* evicted = nullptr)
{
    PolicyTrimRequest result;
    result.cacheStore = store;
    result.settings = policy;
    result.now = [] { return kNow; };
    if (evicted)
        result.evicting = [evicted](fs::path const& path) { evicted->push_back(path.filename().string()); };
    return result;
}

void writeIndex(fs::path const& store, UsageIndex const& index)
{
    fs::create_directories(store);
    check(WriteUsageIndex(store, index), "the usage index is written");
}

const std::string kTagA = "0123456789abcdef0123456789abcdef-10de-2684-1";
const std::string kTagB = "fedcba9876543210fedcba9876543210-10de-2684-2";

// Expired files, then pipeline caches of drivers no longer seen, then GPU
// copies, then the least recently used.
void TestEvictionOrder(fs::path const& base)
{
    const auto store = base / "order" / "v2";
    write(store / "E.tx.exr", 1 * kMiB, 40 * kDay);                         // expired
    write(store / "vulkan" / ("p-" + kTagA + ".vkpc"), 1 * kMiB, 10 * kDay); // driver unseen for 10 days
    write(store / "vulkan" / ("p-" + kTagB + ".vkpc"), 1 * kMiB, 10 * kDay); // driver seen yesterday
    write(store / "A.gpu", 2 * kMiB, 3 * kDay);
    write(store / "A.tx.exr", 4 * kMiB, 5 * kDay);
    write(store / "B.tx.exr", 4 * kMiB, 4 * kDay);
    write(store / "C.tx.exr", 4 * kMiB, 2 * kDay);
    UsageIndex index;
    index.lastRunSeconds = kNow - kDay;
    index.drivers[kTagA] = kNow - 10 * kDay;
    index.drivers[kTagB] = kNow - kDay;
    writeIndex(store, index);
    FakeStores fake;
    fake.install();
    std::vector<std::string> evicted;
    const auto report = RunTrim(request(store, settings(9 * kMiB, 100 * kMiB), &evicted));
    const std::vector<std::string> expected{"E.tx.exr", "p-" + kTagA + ".vkpc", "A.gpu", "A.tx.exr"};
    check(evicted == expected, "the removal order is expired, stale driver, GPU copy, least recently used");
    check(report.expiredRemoved == 1 && report.staleDriverRemoved == 1 && report.gpuCopiesRemoved == 1 &&
              report.filesRemoved == 4, "the report counts each kind");
    check(fs::exists(store / "B.tx.exr") && fs::exists(store / "C.tx.exr") &&
              fs::exists(store / "vulkan" / ("p-" + kTagB + ".vkpc")), "the rest stays");
    check(report.bytesAfter[size_t(Pool::Scene)] == 8 * kMiB, "the scene pool ends within its budget");
    check(!report.skipped && report.ageExpiry && !report.timedOut, "a normal trim");
}

// A texture flood over the scene budget leaves the installation pool alone.
void TestPoolsIndependent(fs::path const& base)
{
    const auto store = base / "pools" / "v2";
    for (int i = 0; i < 10; ++i) write(store / ("T" + std::to_string(i) + ".tx.exr"), 2 * kMiB, (20 - i) * kDay);
    write(store / "vulkan" / "s.spv", 3 * kMiB, 25 * kDay);
    write(store / "gpu-programs" / "p.prog", 3 * kMiB, 25 * kDay);
    write(store / "generated-mdl" / "ab" / "g.bin", 1 * kMiB, 25 * kDay);
    FakeStores fake;
    fake.install();
    const auto report = RunTrim(request(store, settings(4 * kMiB, 10 * kMiB)));
    check(report.bytesAfter[size_t(Pool::Scene)] <= 4 * kMiB, "the scene pool is trimmed to its budget");
    check(fs::exists(store / "vulkan" / "s.spv") && fs::exists(store / "gpu-programs" / "p.prog") &&
              fs::exists(store / "generated-mdl" / "ab" / "g.bin"),
          "older installation files stay: the pools never evict each other");
    check(report.bytesBefore[size_t(Pool::Installation)] == 7 * kMiB &&
              report.bytesAfter[size_t(Pool::Installation)] == 7 * kMiB, "the installation pool is untouched");

    // The installation pool over its own budget: its oldest file goes.
    const auto second = RunTrim(request(store, settings(100 * kMiB, 5 * kMiB)));
    check(second.bytesAfter[size_t(Pool::Installation)] <= 5 * kMiB, "the installation pool has a budget of its own");
}

// Files a live session lists are neither removed nor counted.
void TestLockedFiles(fs::path const& base)
{
    const auto store = base / "locked" / "v2";
    write(store / "L1.tx.exr", 8 * kMiB, 50 * kDay); // expired, but locked
    write(store / "L2.gpu", 2 * kMiB, 10 * kDay);
    write(store / "U1.tx.exr", 3 * kMiB, 9 * kDay);
    write(store / "U2.tx.exr", 3 * kMiB, 8 * kDay);
    FakeStores fake;
    fake.manifests[key(store)] = {manifest("live1", true, {"L1.tx.exr", "L2.gpu"})};
    fake.install();
    const auto report = RunTrim(request(store, settings(4 * kMiB, 100 * kMiB)));
    check(fs::exists(store / "L1.tx.exr") && fs::exists(store / "L2.gpu"), "locked files stay, expired or not");
    check(!fs::exists(store / "U1.tx.exr") && fs::exists(store / "U2.tx.exr"),
          "only the unlocked bytes count against the budget");
    check(report.lockedBytes[size_t(Pool::Scene)] == 10 * kMiB && report.bytesBefore[size_t(Pool::Scene)] == 16 * kMiB &&
              report.bytesAfter[size_t(Pool::Scene)] == 13 * kMiB, "locked bytes are reported apart");
    check(report.liveManifests == 1 && report.deadManifests == 0, "the manifests are counted");
}

// A published texture's second name (kCutoutMark) is one content with the
// first: counted once, and kept or removed with it.
void TestSecondNames(fs::path const& base)
{
    const auto store = base / "second" / "v2";
    const fs::path materials = store / "materials";
    auto second = [&](std::string const& name) {
        std::error_code error;
        fs::create_hard_link(materials / (name + ".png"), materials / (name + ".cutout.png"), error);
        return !error;
    };
    write(materials / "old.png", 4 * kMiB, 5 * kDay);
    write(materials / "used.png", 4 * kMiB, 6 * kDay);
    write(materials / "new.png", 4 * kMiB, 2 * kDay);
    if (!second("old") || !second("used")) return; // no hard links here
    UsageIndex index;
    index.lastRunSeconds = kNow - kDay;
    index.lastUse["materials/used.cutout.png"] = kNow - kHour;
    writeIndex(store, index);
    FakeStores fake;
    fake.install();
    std::vector<std::string> evicted;
    const auto report = RunTrim(request(store, settings(9 * kMiB, 100 * kMiB), &evicted));
    check(report.bytesBefore[size_t(Pool::Scene)] == 12 * kMiB, "a second name does not count");
    check(evicted == std::vector<std::string>{"old.cutout.png", "old.png"}, "both names go, the second first");
    check(fs::exists(materials / "used.png") && fs::exists(materials / "used.cutout.png"),
          "the first name stays while the second is used");
    check(report.bytesAfter[size_t(Pool::Scene)] == 8 * kMiB, "the content is freed once");
}

// The grace spares recently used files from budget eviction, not from expiry.
void TestGrace(fs::path const& base)
{
    const auto store = base / "grace" / "v2";
    write(store / "R.tx.exr", 4 * kMiB, 2 * kHour);
    write(store / "O.tx.exr", 4 * kMiB, 3 * kDay);
    FakeStores fake;
    fake.install();
    auto report = RunTrim(request(store, settings(1 * kMiB, 100 * kMiB, 24)));
    check(!fs::exists(store / "O.tx.exr") && fs::exists(store / "R.tx.exr"),
          "a file used within the grace stays although the pool is over budget");
    check(report.bytesAfter[size_t(Pool::Scene)] > 1 * kMiB, "the pool may stay over budget for the grace");

    write(store / "X.tx.exr", 1 * kMiB, 40 * kDay);
    report = RunTrim(request(store, settings(100 * kMiB, 100 * kMiB, 24 * 60)));
    check(!fs::exists(store / "X.tx.exr") && report.expiredRemoved == 1, "the grace does not stop expiry");
}

// After a long absence or with the clock moved back, no age expiry.
void TestAbsenceGuard(fs::path const& base)
{
    const auto store = base / "absence" / "v2";
    write(store / "Old.tx.exr", 1 * kMiB, 40 * kDay);
    UsageIndex index;
    index.lastRunSeconds = kNow - 20 * kDay;
    writeIndex(store, index);
    FakeStores fake;
    fake.install();
    auto report = RunTrim(request(store, settings(100 * kMiB, 100 * kMiB)));
    check(!report.ageExpiry && fs::exists(store / "Old.tx.exr"), "no age expiry after an absence");
    UsageIndex after;
    check(ReadUsageIndex(store, &after) && after.lastRunSeconds == kNow, "the trim stamps its run");

    index.lastRunSeconds = kNow + 2 * kDay;
    writeIndex(store, index);
    report = RunTrim(request(store, settings(100 * kMiB, 100 * kMiB)));
    check(!report.ageExpiry && fs::exists(store / "Old.tx.exr"), "no age expiry when the clock moved back");

    // Budgets still apply under the guard.
    index.lastRunSeconds = kNow - 20 * kDay;
    writeIndex(store, index);
    write(store / "New.tx.exr", 1 * kMiB, 1 * kDay);
    report = RunTrim(request(store, settings(1 * kMiB, 100 * kMiB)));
    check(!report.ageExpiry && !fs::exists(store / "Old.tx.exr") && fs::exists(store / "New.tx.exr"),
          "the budget still applies under the guard");

    // A recent run: expiry again. The 20-day absence the previous trim saw
    // does not count, so a file unused for 60 days is 40 days old.
    write(store / "Old2.tx.exr", 1 * kMiB, 60 * kDay);
    write(store / "Old3.tx.exr", 1 * kMiB, 40 * kDay);
    report = RunTrim(request(store, settings(100 * kMiB, 100 * kMiB)));
    check(report.ageExpiry && !fs::exists(store / "Old2.tx.exr"), "expiry resumes after a recent run");
    check(fs::exists(store / "Old3.tx.exr"), "the absence does not count toward an entry's age");
}

// A long absence protects what was in use before it over every later trim,
// not only the first: its time does not count toward ages. Files already
// past their age before the absence still go once the guard is off.
void TestLongAbsence(fs::path const& base)
{
    const auto store = base / "long-absence" / "v2";
    write(store / "Before.tx.exr", 1 * kMiB, 51 * kDay);   // used a day before a 50-day absence
    write(store / "Ancient.tx.exr", 1 * kMiB, 100 * kDay); // unused for 50 days before it
    UsageIndex index;
    index.lastRunSeconds = kNow - 50 * kDay;
    writeIndex(store, index);
    FakeStores fake;
    fake.install();
    auto at = [&](int64_t days) {
        auto r = request(store, settings(100 * kMiB, 100 * kMiB));
        r.now = [days] { return kNow + days * kDay; };
        return RunTrim(r);
    };
    auto report = at(0);
    check(!report.ageExpiry && fs::exists(store / "Before.tx.exr") && fs::exists(store / "Ancient.tx.exr"),
          "long absence: the first trim expires nothing");
    UsageIndex after;
    check(ReadUsageIndex(store, &after) && after.absences.size() == 1 &&
              after.absences[0] == std::pair<int64_t, int64_t>(kNow - 50 * kDay, kNow),
          "long absence: the absence is kept in the index");
    // Trims on the following days, a few per day.
    bool beforeKept = true;
    for (int64_t day = 0; day <= 25; ++day)
        for (int i = 0; i < 3; ++i) {
            report = at(day);
            beforeKept = beforeKept && fs::exists(store / "Before.tx.exr");
        }
    check(beforeKept, "long absence: what was used just before it stays over many later trims");
    check(!fs::exists(store / "Ancient.tx.exr"), "long absence: files past their age before it go");
    // 30 active days after its last use (1 before the absence + 30 after), it goes.
    report = at(30);
    check(report.ageExpiry && !fs::exists(store / "Before.tx.exr"), "long absence: expiry counts active days");
    check(ReadUsageIndex(store, &after) && after.absences.size() == 1, "long absence: recorded once");

    // Index format and arithmetic: overlapping absences count once, old ones
    // are forgotten, at most kMaxAbsences are kept.
    UsageIndex math;
    math.absences = {{100, 200}, {150, 300}};
    check(math.ActiveSeconds(0, 400) == 200, "overlapping absences count once");
    check(math.ActiveSeconds(250, 260) == 0, "inside an absence no time passes");
    UsageIndex many;
    for (int i = 0; i < 12; ++i) many.absences.emplace_back(kNow - (40 - i) * kDay, kNow - (39 - i) * kDay);
    many.absences.emplace_back(kNow - 800 * kDay, kNow - 700 * kDay);
    many.NoteAbsence(kNow);
    check(many.absences.size() == kMaxAbsences && many.absences.back().second == kNow - 28 * kDay,
          "the most recent absences are kept");
}

// A modification time in the future counts as now.
void TestFutureTimes(fs::path const& base)
{
    const auto store = base / "future" / "v2";
    write(store / "F.tx.exr", 2 * kMiB, -10 * kDay);
    write(store / "O.tx.exr", 2 * kMiB, 1 * kDay);
    FakeStores fake;
    fake.install();
    const auto report = RunTrim(request(store, settings(3 * kMiB, 100 * kMiB)));
    check(fs::exists(store / "F.tx.exr") && !fs::exists(store / "O.tx.exr"),
          "a file dated in the future is the most recently used, not the least");
    check(report.filesRemoved == 1, "one file removed");
}

// A dead session's entries are stamped with its manifest's time, which
// keeps them from expiring; the manifest is then removed.
void TestIndexFold(fs::path const& base)
{
    const auto store = base / "fold" / "v2";
    write(store / "M.tx.exr", 1 * kMiB, 40 * kDay);
    write(store / "materials" / "m.mtlx", 1 * kMiB, 40 * kDay);
    write(store / "Q.tx.exr", 1 * kMiB, 40 * kDay);
    write(store / "L.tx.exr", 1 * kMiB, 40 * kDay);
    const auto deadFile = store / ".sessions" / "dead1.manifest";
    write(deadFile, 10, 1 * kDay);
    FakeStores fake;
    auto dead = manifest("dead1", false, {"M.tx.exr", "materials/m.mtlx"}, {}, {kTagA});
    dead.file = deadFile;
    fake.manifests[key(store)] = {dead, manifest("live1", true, {"L.tx.exr"})};
    fake.install();
    const auto report = RunTrim(request(store, settings(100 * kMiB, 100 * kMiB)));
    check(fs::exists(store / "M.tx.exr") && fs::exists(store / "materials" / "m.mtlx"),
          "entries a dead session used yesterday do not expire");
    check(!fs::exists(store / "Q.tx.exr"), "an unlisted old entry expires");
    check(report.deadManifests == 1 && fake.removedManifests == std::vector<std::string>{"dead1"},
          "the dead manifest is folded and removed");
    UsageIndex index;
    check(ReadUsageIndex(store, &index), "the index is readable");
    const auto m = index.lastUse.find("M.tx.exr");
    check(m != index.lastUse.end() && std::abs(m->second - (kNow - kDay)) <= 2,
          "the dead session's entry carries its manifest's time");
    check(index.lastUse.count("L.tx.exr") && index.lastUse["L.tx.exr"] == kNow, "a live session's entry is stamped now");
    check(!index.lastUse.count("Q.tx.exr"), "removed entries leave the index");
    check(index.drivers.count(kTagA) && std::abs(index.drivers[kTagA] - (kNow - kDay)) <= 2,
          "the dead session's driver tag is folded");
    check(index.lastFullTrimSeconds == kNow && index.lastRunSeconds == kNow, "a full trim is stamped");
}

// A damaged index falls back to modification times and is written again.
void TestDamagedIndex(fs::path const& base)
{
    const auto store = base / "damaged" / "v2";
    write(store / "Old.tx.exr", 1 * kMiB, 40 * kDay);
    write(store / "New.tx.exr", 1 * kMiB, 1 * kDay);
    writeText(store / kUsageIndexFile, "not an index\n\x01\x02 garbage\n");
    UsageIndex index;
    check(!ReadUsageIndex(store, &index) && index.lastUse.empty(), "a damaged index reads as missing");
    FakeStores fake;
    fake.install();
    RunTrim(request(store, settings(100 * kMiB, 100 * kMiB)));
    check(!fs::exists(store / "Old.tx.exr") && fs::exists(store / "New.tx.exr"), "modification times decide");
    check(ReadUsageIndex(store, &index), "the index is written again");
    // Bad lines inside a good index are skipped.
    writeText(store / kUsageIndexFile, std::string(kUsageIndexHeader) + "\nrun x\n12 \nzz New.tx.exr\n" +
                                           std::to_string(kNow) + " New.tx.exr\r\ndriver lonely\n");
    check(ReadUsageIndex(store, &index) && index.lastUse.size() == 1 && index.lastUse["New.tx.exr"] == kNow &&
              index.drivers.empty() && index.lastRunSeconds == 0, "bad lines are skipped");
}

// The deletion step tests the manifests again and stats each victim again.
void TestDeletionRecheck(fs::path const& base)
{
    const auto store = base / "recheck" / "v2";
    write(store / "Touched.tx.exr", 2 * kMiB, 10 * kDay);
    write(store / "Listed.tx.exr", 2 * kMiB, 9 * kDay);
    write(store / "Other.tx.exr", 2 * kMiB, 8 * kDay);
    FakeStores fake;
    // Between the scan and the deletion: one file is used (touched), another
    // is listed by a session that just started.
    fake.onExclusive = [&] { fs::last_write_time(store / "Touched.tx.exr", fs::file_time_type::clock::now()); };
    fake.appearLater[key(store)] = {manifest("new1", true, {"Listed.tx.exr"})};
    fake.install();
    const auto report = RunTrim(request(store, settings(1 * kMiB, 100 * kMiB)));
    check(fs::exists(store / "Touched.tx.exr"), "a victim touched since the scan stays");
    check(fs::exists(store / "Listed.tx.exr"), "a victim a session listed since the scan stays");
    check(!fs::exists(store / "Other.tx.exr") && report.filesRemoved == 1, "the others go");
    check(report.lockedBytes[size_t(Pool::Scene)] == 2 * kMiB, "the newly listed file counts as locked");

    // The store lock cannot be taken: the trim gives up.
    write(store / "Other.tx.exr", 2 * kMiB, 8 * kDay);
    FakeStores busy;
    busy.exclusiveBusy = true;
    busy.install();
    const auto skipped = RunTrim(request(store, settings(1 * kMiB, 100 * kMiB)));
    check(skipped.skipped && fs::exists(store / "Other.tx.exr"), "no deletion without the store lock");
}

// Session-scoped entries of dead sessions go, unless a live session uses them.
void TestSessionScoped(fs::path const& base)
{
    const auto store = base / "scoped" / "v2";
    write(store / "X.tx.exr", 1 * kMiB, 1 * kHour);
    write(store / "Y.tx.exr", 1 * kMiB, 1 * kHour);
    write(store / "Z.tx.exr", 1 * kMiB, 1 * kHour);
    FakeStores fake;
    fake.manifests[key(store)] = {manifest("dead1", false, {}, {"X.tx.exr", "Y.tx.exr"}),
                                  manifest("live1", true, {"Y.tx.exr"}, {"Z.tx.exr"})};
    fake.install();
    RunTrim(request(store, settings(100 * kMiB, 100 * kMiB, 24)));
    check(!fs::exists(store / "X.tx.exr"), "a dead session's session-scoped entry goes, even under budget");
    check(fs::exists(store / "Y.tx.exr"), "one a live session uses stays");
    check(fs::exists(store / "Z.tx.exr"), "a live session's own session-scoped entry stays");
    check(fake.removedManifests == std::vector<std::string>{"dead1"}, "the dead manifest goes once its entries did");
}

// Start trims skip after a recent full trim or while another process trims.
void TestStartSpacing(fs::path const& base)
{
    const auto store = base / "spacing" / "v2";
    write(store / "Old.tx.exr", 1 * kMiB, 40 * kDay);
    UsageIndex index;
    index.lastRunSeconds = kNow - 10;
    index.lastFullTrimSeconds = kNow - 10;
    writeIndex(store, index);
    FakeStores fake;
    fake.install();
    auto start = request(store, settings(100 * kMiB, 100 * kMiB));
    start.trigger = TrimTrigger::Start;
    auto report = RunTrim(start);
    check(report.skipped && fs::exists(store / "Old.tx.exr"), "a start trim skips after a recent full trim");
    auto manual = request(store, settings(100 * kMiB, 100 * kMiB));
    report = RunTrim(manual);
    check(!report.skipped && !fs::exists(store / "Old.tx.exr"), "a manual trim does not");

    write(store / "Old.tx.exr", 1 * kMiB, 40 * kDay);
    index.lastFullTrimSeconds = kNow - 120;
    writeIndex(store, index);
    report = RunTrim(start);
    check(!report.skipped && !fs::exists(store / "Old.tx.exr"), "a start trim runs once the last full trim is old");

    write(store / "Old.tx.exr", 1 * kMiB, 40 * kDay);
    fake.trimLockBusy = true;
    report = RunTrim(manual);
    check(report.skipped && fs::exists(store / "Old.tx.exr"), "a trim skips while another holds the trim lock");
    fake.trimLockBusy = false;
}

// Temporaries: of dead sessions at once, of exited processes at once, others
// after a day; housekeeping and unknown files never.
void TestTemporaries(fs::path const& base)
{
    const auto store = base / "temporaries" / "v2";
    const auto self = prism::cache::CurrentProcessId();
    write(store / ("T." + std::to_string(kDeadPid) + ".7.tmp.exr"), 1 * kMiB, 1 * kHour);
    write(store / ("U.gpu." + std::to_string(self) + ".1.tmp"), 1 * kMiB, 1 * kHour);
    write(store / "materials" / "old.tmp", 1 * kMiB, 2 * kDay);
    write(store / "materials" / "young.tmp", 1 * kMiB, 1 * kHour);
    write(store / ".sessions" / "a.manifest", 10, 100 * kDay);
    write(store / "mine" / "notes.bin", 10, 100 * kDay);
    write(store / "readme.txt", 10, 100 * kDay);
    const std::string liveTemp = "K.tx.exr.0123456789abcdef.1.tmp";
    const std::string deadTemp = "K.tx.exr.fedcba9876543210.1.tmp";
    const bool sessionTemps = !TemporarySession(liveTemp).empty();
    if (sessionTemps) {
        write(store / liveTemp, 1 * kMiB, 1 * kHour);
        write(store / deadTemp, 1 * kMiB, 1 * kHour);
    }
    FakeStores fake;
    fake.manifests[key(store)] = {manifest("0123456789abcdef", true, {})};
    fake.install();
    RunTrim(request(store, settings(100 * kMiB, 100 * kMiB)));
    check(!fs::exists(store / ("T." + std::to_string(kDeadPid) + ".7.tmp.exr")),
          "a temporary of an exited process goes");
    check(fs::exists(store / ("U.gpu." + std::to_string(self) + ".1.tmp")), "a live process's young temporary stays");
    check(!fs::exists(store / "materials" / "old.tmp") && fs::exists(store / "materials" / "young.tmp"),
          "other temporaries go after a day");
    check(fs::exists(store / ".sessions" / "a.manifest") && fs::exists(store / "mine" / "notes.bin") &&
              fs::exists(store / "readme.txt"), "housekeeping and unknown files stay");
    if (sessionTemps)
        check(fs::exists(store / liveTemp) && !fs::exists(store / deadTemp),
              "a session temporary goes once its session is gone");
}

// A driver tag the index never saw is dated by its file.
void TestUnknownDriver(fs::path const& base)
{
    const auto store = base / "drivers" / "v2";
    const std::string tag = "00112233445566778899aabbccddeeff-1002-73bf-5";
    write(store / "vulkan" / ("young-" + tag + ".vkpc"), 1 * kMiB, 2 * kDay);
    write(store / "vulkan" / ("old-" + tag + "-stats.vkpc"), 1 * kMiB, 10 * kDay);
    FakeStores fake;
    fake.install();
    const auto report = RunTrim(request(store, settings(100 * kMiB, 100 * kMiB)));
    check(fs::exists(store / "vulkan" / ("young-" + tag + ".vkpc")), "a recently used pipeline cache stays");
    check(!fs::exists(store / "vulkan" / ("old-" + tag + "-stats.vkpc")) && report.staleDriverRemoved == 1,
          "an unused one of an unseen driver goes after the driver period");

    // A live session's device uses the driver: its caches stay.
    write(store / "vulkan" / ("old-" + tag + "-stats.vkpc"), 1 * kMiB, 10 * kDay);
    fake.manifests[key(store)] = {manifest("live1", true, {}, {}, {tag})};
    RunTrim(request(store, settings(100 * kMiB, 100 * kMiB)));
    check(fs::exists(store / "vulkan" / ("old-" + tag + "-stats.vkpc")), "a driver a live session uses keeps its caches");
}

// The older flat layout goes once no older build uses it.
void TestLegacyLayout(fs::path const& base)
{
    const auto root = base / "legacy";
    const auto store = root / "v2";
    write(root / "old.tx.exr", 1 * kMiB, 1 * kDay);
    write(root / "materials" / "sub" / "m.mtlx", 1 * kMiB, 1 * kDay);
    write(store / "new.tx.exr", 1 * kMiB, 1 * kDay);
    FakeStores fake;
    fake.legacy = {root / "old.tx.exr", root / "materials" / "sub" / "m.mtlx"};
    fake.legacyInUse = true;
    fake.install();
    RunTrim(request(store, settings(100 * kMiB, 100 * kMiB)));
    check(fs::exists(root / "old.tx.exr") && fs::exists(root / "materials" / "sub" / "m.mtlx"),
          "the older layout stays while an older build uses it");
    fake.legacyInUse = false;
    RunTrim(request(store, settings(100 * kMiB, 100 * kMiB)));
    // (Emptied folders go too: prism_cache_store_test, through the real
    // store layer.)
    check(!fs::exists(root / "old.tx.exr") && !fs::exists(root / "materials" / "sub" / "m.mtlx"), "then it goes");
    check(fs::exists(store / "new.tx.exr"), "the store stays");
}

// A floor eviction removes at least the bytes asked, oldest first, ignoring
// budgets and the grace.
void TestFloorEviction(fs::path const& base)
{
    const auto store = base / "floor" / "v2";
    write(store / "R.tx.exr", 4 * kMiB, 1 * kHour);
    write(store / "O1.tx.exr", 4 * kMiB, 3 * kDay);
    write(store / "O2.tx.exr", 4 * kMiB, 2 * kDay);
    write(store / "vulkan" / "s.spv", 4 * kMiB, 10 * kDay);
    write(store / "Locked.tx.exr", 4 * kMiB, 50 * kDay);
    FakeStores fake;
    fake.manifests[key(store)] = {manifest("live1", true, {"Locked.tx.exr"})};
    fake.install();
    auto floor = request(store, settings(100 * kMiB, 100 * kMiB, 24));
    floor.trigger = TrimTrigger::Floor;
    floor.evictAtLeastBytes = 5 * kMiB;
    const auto report = RunTrim(floor);
    check(report.bytesRemoved >= 5 * kMiB && report.bytesRemoved == 8 * kMiB, "at least the bytes asked, no more");
    check(!fs::exists(store / "vulkan" / "s.spv") && !fs::exists(store / "O1.tx.exr"), "oldest first, any pool");
    check(fs::exists(store / "O2.tx.exr") && fs::exists(store / "R.tx.exr") && fs::exists(store / "Locked.tx.exr"),
          "newer and locked files stay");
}

// A cache store and its shader store are trimmed together.
void TestTwoStores(fs::path const& base)
{
    const auto cacheStore = base / "two" / "cache" / "v2";
    const auto shaderStore = base / "two" / "v2";
    write(cacheStore / "gpu-programs" / "p.prog", 4 * kMiB, 5 * kDay);
    write(shaderStore / "vulkan" / "s.spv", 4 * kMiB, 6 * kDay);
    write(shaderStore / "vulkan" / "n.spv", 4 * kMiB, 1 * kDay);
    FakeStores fake;
    fake.install();
    auto both = request(cacheStore, settings(100 * kMiB, 9 * kMiB));
    both.shaderStore = shaderStore;
    const auto report = RunTrim(both);
    check(!fs::exists(shaderStore / "vulkan" / "s.spv") && fs::exists(cacheStore / "gpu-programs" / "p.prog") &&
              fs::exists(shaderStore / "vulkan" / "n.spv"),
          "one installation budget over both stores, least recently used first");
    check(report.bytesBefore[size_t(Pool::Installation)] == 12 * kMiB, "both stores are counted");
    check(fs::exists(shaderStore / kUsageIndexFile) && fs::exists(cacheStore / kUsageIndexFile),
          "each store keeps its own index");
}

void TestUsageIndexFormat(fs::path const& base)
{
    const auto store = base / "index" / "v2";
    UsageIndex index;
    index.lastRunSeconds = 100;
    index.lastFullTrimSeconds = 90;
    index.drivers[kTagA] = 80;
    index.lastUse["a b/with space.tx.exr"] = 70;
    index.lastUse["z.gpu"] = 60;
    writeIndex(store, index);
    UsageIndex read;
    check(ReadUsageIndex(store, &read) && read.lastRunSeconds == 100 && read.lastFullTrimSeconds == 90 &&
              read.drivers == index.drivers && read.lastUse == index.lastUse, "the index reads back as written");
    std::ifstream in(store / kUsageIndexFile, std::ios::binary);
    std::string first;
    std::getline(in, first);
    check(first == kUsageIndexHeader, "the header comes first");

    ManifestInfo m = manifest("x", false, {"z.gpu", "new.tx.exr"}, {"s.tx.exr"}, {kTagA, kTagB});
    read.Fold(m, 65);
    check(read.lastUse["z.gpu"] == 65 && read.lastUse["new.tx.exr"] == 65 && read.lastUse["s.tx.exr"] == 65 &&
              read.lastUse["a b/with space.tx.exr"] == 70, "folding stamps the manifest's entries");
    check(read.drivers[kTagA] == 80 && read.drivers[kTagB] == 65, "newer stamps win");
    read.Prune([](std::string const& path) { return path != "z.gpu"; });
    check(!read.lastUse.count("z.gpu") && read.lastUse.size() == 3, "pruning drops gone entries");
}

// The policy behind the triggers: the runtime's limits on the cache root's
// volume.
void TestPolicy(fs::path const& root)
{
    prism::Limits limits;
    const uint64_t volume = 100 * (uint64_t(1) << 30);
    const auto formula = ResolvePolicy(limits, volume);
    check(formula.budgetBytes[size_t(Pool::Scene)] == 5 * (uint64_t(1) << 30),
          "the scene budget is 5% of a 100 GiB volume");
    limits.diskCacheGiB = 1.5;
    check(ResolvePolicy(limits, volume).budgetBytes[size_t(Pool::Scene)] == uint64_t(1.5 * (uint64_t(1) << 30)),
          "an explicit budget replaces the formula");
    const auto runtime = prism::Runtime::Instance().settings();
    const auto expected = ResolvePolicy(runtime.limits, VolumeTotalBytes(runtime.CacheRoot()));
    const auto current = CurrentPolicy();
    check(current.budgetBytes == expected.budgetBytes && current.maxAgeDays == expected.maxAgeDays &&
              current.minFreeBytes == expected.minFreeBytes, "CurrentPolicy resolves the runtime's limits");
    check(prism::PersistentDiskBudgetBytes() == std::max<uint64_t>(1, current.budgetBytes[size_t(Pool::Scene)]),
          "the texture service's budget is the scene pool's");
    check(runtime.CacheRoot() == root, "the test's cache root");
}

// The triggers on the runtime's stores: periodic, start, release, manual.
void TestTriggers(fs::path const& root)
{
    // The automatic triggers run once the process has used a cache (cache.h,
    // "First use"); the fake stores below open no session.
    prism::cache::Start();
    const auto store = StoreOf(PersistentRoot());
    write(store / "Expired.tx.exr", 1 * kMiB, 40 * kDay);
    FakeStores fake;
    fake.install();
    testing::SetClock([] { return kNow; });

    std::mutex mutex;
    std::condition_variable evicted;
    std::vector<std::string> names;
    const uint64_t listener = AddEvictionListener([&](fs::path const& path) {
        std::lock_guard lock(mutex);
        names.push_back(path.filename().string());
        evicted.notify_all();
    });
    auto waitFor = [&](std::string const& name) {
        std::unique_lock lock(mutex);
        return evicted.wait_for(lock, std::chrono::seconds(60), [&] {
            return std::find(names.begin(), names.end(), name) != names.end();
        });
    };

    // Less than an eighth of the budget: nothing; then enough.
    NoteWritten(Pool::Scene, 1);
    check(fs::exists(store / "Expired.tx.exr"), "a small write does not trim");
    NoteWritten(Pool::Scene, CurrentPolicy().budgetBytes[size_t(Pool::Scene)]);
    check(waitFor("Expired.tx.exr"), "a write of an eighth of the budget trims in the background");
    StopBackgroundTrims();

    // The periodic trim was a full one: date it back so that the start trim
    // is not spaced out.
    UsageIndex stamps;
    stamps.lastRunSeconds = kNow;
    writeIndex(store, stamps);
    write(store / "Expired2.tx.exr", 1 * kMiB, 40 * kDay);
    ScheduleStartTrim();
    check(waitFor("Expired2.tx.exr"), "the start trim runs in the background");
    StopBackgroundTrims();
    write(store / "Expired3.tx.exr", 1 * kMiB, 40 * kDay);
    ScheduleStartTrim();
    StopBackgroundTrims();
    check(fs::exists(store / "Expired3.tx.exr"), "the start trim runs once per process");

    // Release: stamps this session's entries, removes its session-scoped
    // ones, then trims.
    write(store / "Mine.tx.exr", 1 * kMiB, 20 * kDay);
    write(store / "Scoped.tx.exr", 1 * kMiB, 1 * kHour);
    write(store / "Shared.tx.exr", 1 * kMiB, 1 * kHour);
    auto own = manifest("own1", true, {"Mine.tx.exr"}, {"Scoped.tx.exr", "Shared.tx.exr"});
    own.own = true;
    fake.manifests[key(store)] = {own, manifest("other1", true, {"Shared.tx.exr"})};
    // The store's lock cannot be had: the stamps are not written, so the
    // manifest must stay for the next trim to fold.
    fake.own = {{store, own}};
    fake.exclusiveBusy = true;
    prism::ReleaseCache();
    fake.exclusiveBusy = false;
    UsageIndex before;
    ReadUsageIndex(store, &before);
    check(fake.released.size() == 1 && !fake.released[0] && before.lastUse["Mine.tx.exr"] != kNow,
          "a release that cannot stamp keeps the manifest");
    fake.released.clear();
    fake.own = {{store, own}};
    prism::ReleaseCache();
    check(fake.released.size() == 1 && fake.released[0], "a release that stamps lets the manifest go");
    check(!fs::exists(store / "Scoped.tx.exr"), "release removes this session's session-scoped entries");
    check(fs::exists(store / "Shared.tx.exr"), "unless another live session uses them");
    check(!fs::exists(store / "Expired3.tx.exr"), "release trims");
    UsageIndex index;
    check(ReadUsageIndex(store, &index) && index.lastUse["Mine.tx.exr"] == kNow,
          "release stamps this session's entries");

    // Manual.
    fake.manifests.clear();
    write(store / "Expired4.tx.exr", 1 * kMiB, 40 * kDay);
    write(store / "Kept.tx.exr", 1 * kMiB, 1 * kDay);
    const auto result = prism::TrimCache();
    check(!result.skipped && result.filesRemoved == 1 && !fs::exists(store / "Expired4.tx.exr") &&
              result.bytesBefore == result.bytesAfter + result.bytesRemoved, "TrimCache trims the runtime's cache");
    write(root / "elsewhere" / "v2" / "Expired5.tx.exr", 1 * kMiB, 40 * kDay);
    const auto other = prism::TrimCache(root / "elsewhere");
    check(other.filesRemoved == 1 && !fs::exists(root / "elsewhere" / "v2" / "Expired5.tx.exr"),
          "TrimCache trims an explicit directory");

    // The floor: from a path inside a store (once stores are known).
    if (!StoreContaining(store / "Kept.tx.exr").empty()) {
        const uint64_t removed = EvictForSpace(store / "new.tx.exr", 1);
        check(removed >= 1 * kMiB && !fs::exists(store / "Kept.tx.exr"), "EvictForSpace removes unlocked files");
    }
    check(EvictForSpace(root / "outside" / "x.bin", 1) == 0, "nothing to evict outside a store");

    // After the release no trigger starts a trim (renderer contexts destroyed
    // while the process ends).
    write(store / "Expired6.tx.exr", 1 * kMiB, 40 * kDay);
    LastRendererClosed();
    NoteWritten(Pool::Scene, CurrentPolicy().budgetBytes[size_t(Pool::Scene)]);
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    StopBackgroundTrims();
    check(fs::exists(store / "Expired6.tx.exr"), "no background trim after the release");

    RemoveEvictionListener(listener);
    testing::SetClock({});
}

} // namespace

int main()
{
    ScopedCacheDir cache("cache_trim_test");
    const auto base = cache.path() / "work";
    fs::create_directories(base);
    TestEvictionOrder(base);
    TestPoolsIndependent(base);
    TestSecondNames(base);
    TestLockedFiles(base);
    TestGrace(base);
    TestAbsenceGuard(base);
    TestLongAbsence(base);
    TestFutureTimes(base);
    TestIndexFold(base);
    TestDamagedIndex(base);
    TestDeletionRecheck(base);
    TestSessionScoped(base);
    TestStartSpacing(base);
    TestTemporaries(base);
    TestUnknownDriver(base);
    TestLegacyLayout(base);
    TestFloorEviction(base);
    TestTwoStores(base);
    TestUsageIndexFormat(base);
    TestPolicy(cache.path());
    TestTriggers(cache.path());
    StopBackgroundTrims();
    testing::SetStoreAccess({});
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "cache trim: ok\n";
    return 0;
}
