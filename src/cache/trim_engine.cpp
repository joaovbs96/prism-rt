#include "trim_engine.h"

#include "cache.h"
#include "usage_index.h"

#include "core/exit_guard.h"
#include "core/utf8_path.h"
#include "prism/options.h"
#include "renderer/logger.h"
#include "renderer/runtime.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <sys/resource.h>
#elif defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace prism::cache {

namespace {

namespace fs = std::filesystem;
using SteadyClock = std::chrono::steady_clock;

constexpr int64_t kDaySeconds = 24 * 3600;
// Temporary files without a session or process in their name: removed once
// untouched this long.
constexpr int64_t kTemporaryAgeSeconds = kDaySeconds;
// A last-trim stamp this far ahead of the clock still counts as now (clocks
// of machines sharing a network cache disagree a little).
constexpr int64_t kClockSlackSeconds = 300;
// Driver tags unseen for this long leave the usage index.
constexpr int64_t kDriverForgetSeconds = 365 * kDaySeconds;
constexpr auto kStoreLockTimeout = std::chrono::seconds(2);
// A floor eviction runs on a writer's thread: bounded like a release.
constexpr auto kFloorTimeLimit = std::chrono::seconds(10);
// How long a floor eviction waits for another trimmer of the store.
constexpr auto kFloorTrimLockWait = std::chrono::seconds(2);
// Victims the texture system is told about at a time, before the store's
// lock is taken for them.
constexpr size_t kEvictionChunk = 64;

int64_t SystemSeconds()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// A file time as Unix seconds, through the two clocks' current readings.
int64_t FileSeconds(fs::file_time_type time)
{
    const auto fileNow = fs::file_time_type::clock::now();
    return SystemSeconds() + std::chrono::duration_cast<std::chrono::seconds>(time - fileNow).count();
}

bool EndsWith(std::string_view text, std::string_view suffix)
{
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

std::string Gigabytes(uint64_t bytes)
{
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f GB", double(bytes) / 1.0e9);
    return text;
}

struct Globals {
    std::mutex mutex;  // clock, access, listeners, policy
    Clock clock;
    testing::StoreAccess access;
    std::map<uint64_t, std::function<void(fs::path const&)>> listeners;
    uint64_t nextListener = 1;
    fs::path policyRoot;
    uint64_t policyVolume = 0;
    bool policyKnown = false;
    // One trim at a time in this process: the trim lock is per handle, so a
    // second trim of the same store here would only skip.
    std::mutex trimMutex;
    std::array<std::atomic<uint64_t>, kPoolCount> written{};
    std::atomic<bool> releaseMessage{false};
    // Floor evictions waiting for or running a trim: background trims stop.
    std::atomic<int> floorWaiting{0};
    // Release() ran: the process is ending, triggers no longer start trims.
    std::atomic<bool> released{false};
    std::atomic<bool> networkNoted{false};
    std::set<fs::path> legacyHinted;  // under mutex
};

// Leaked: a background trim may still run while static objects are
// destroyed.
Globals& G()
{
    static Globals* globals = new Globals;
    return *globals;
}

// Set by an exit handler: trims stop at their next checkpoint.
std::atomic<bool> gProcessExiting{false};
// Set by StopBackgroundTrims: the background trim stops at its next checkpoint.
std::atomic<bool> gCancelBackground{false};
thread_local bool tBackground = false;

bool Interrupted()
{
    return gProcessExiting.load(std::memory_order_relaxed) || exit_guard::Exiting() ||
           (tBackground && (gCancelBackground.load(std::memory_order_relaxed) ||
                            G().floorWaiting.load(std::memory_order_relaxed) > 0));
}

testing::StoreAccess Access()
{
    std::lock_guard lock(G().mutex);
    return G().access;
}

std::shared_ptr<void> TryTrimLock(testing::StoreAccess const& access, fs::path const& store)
{
    if (access.tryTrimLock) return access.tryTrimLock(store);
    StoreLock lock = StoreLock::TryTrim(store);
    if (!lock.owns()) return {};
    return std::make_shared<StoreLock>(std::move(lock));
}

std::shared_ptr<void> ExclusiveLock(testing::StoreAccess const& access, fs::path const& store)
{
    const auto timeout = std::chrono::duration_cast<std::chrono::milliseconds>(kStoreLockTimeout);
    if (access.exclusiveLock) return access.exclusiveLock(store, timeout);
    StoreLock lock = StoreLock::Root(store, StoreLock::Mode::Exclusive, timeout);
    if (!lock.owns()) return {};
    return std::make_shared<StoreLock>(std::move(lock));
}

std::vector<ManifestInfo> Manifests(testing::StoreAccess const& access, fs::path const& store)
{
    return access.listManifests ? access.listManifests(store) : ListManifests(store, true);
}

bool RemoveManifest(testing::StoreAccess const& access, ManifestInfo const& manifest)
{
    return access.removeDeadManifest ? access.removeDeadManifest(manifest) : RemoveDeadManifest(manifest);
}

bool LegacyInUse(testing::StoreAccess const& access, fs::path const& root)
{
    return access.legacyLayoutInUse ? access.legacyLayoutInUse(root) : LegacyLayoutInUse(root);
}

std::vector<fs::path> Legacy(testing::StoreAccess const& access, fs::path const& root)
{
    if (LegacyInUse(access, root)) return {};
    if (access.legacyEntries) return access.legacyEntries(root);
    auto entries = LegacyEntries(root);
    if (entries.empty() && LegacyLayoutLeftOver(root)) {
        bool first = false;
        {
            std::lock_guard lock(G().mutex);
            first = G().legacyHinted.insert(root).second;
        }
        if (first)
            logging::Default().warning(
                "cache", "the cache folder " + Utf8(root) +
                             " holds files of an older PrismRT cache layout; PrismRT removes them only from its "
                             "default folders, so delete them yourself if this folder holds nothing else of yours");
    }
    return entries;
}

int64_t Now(PolicyTrimRequest const& request)
{
    if (request.now) return request.now();
    {
        std::lock_guard lock(G().mutex);
        if (G().clock) return G().clock();
    }
    return SystemSeconds();
}

void DispatchEviction(fs::path const& path)
{
    std::vector<std::function<void(fs::path const&)>> listeners;
    {
        std::lock_guard lock(G().mutex);
        for (auto const& [id, listener] : G().listeners) listeners.push_back(listener);
    }
    for (auto const& listener : listeners) listener(path);
}

// The entries live manifests list (U and S lines).
void AddLocked(std::vector<ManifestInfo> const& manifests, std::unordered_set<std::string>* locked,
               std::unordered_set<std::string>* liveIds = nullptr)
{
    for (auto const& manifest : manifests) {
        if (!manifest.live) continue;
        if (liveIds) liveIds->insert(manifest.id);
        locked->insert(manifest.used.begin(), manifest.used.end());
        locked->insert(manifest.sessionScoped.begin(), manifest.sessionScoped.end());
    }
}

int64_t ManifestSeconds(ManifestInfo const& manifest, int64_t now)
{
    std::error_code ec;
    const auto time = fs::last_write_time(manifest.file, ec);
    return ec ? now : std::min(FileSeconds(time), now);
}

enum class FileKind { Entry, Temporary, Legacy };
enum class Reason { Temporary, SessionScoped, Legacy, Expired, StaleDriver, Budget, Floor };

struct ScannedFile {
    size_t store = 0;
    FileKind kind = FileKind::Entry;
    std::string relative;  // to its store, '/' separators (entries)
    fs::path path;
    uint64_t bytes = 0;
    fs::file_time_type time{};
    int64_t lastUse = 0;
    EntryInfo info;
    bool locked = false;
    bool queued = false;
    bool removed = false;
};

struct StoreScan {
    fs::path store;
    std::shared_ptr<void> trimLock;
    std::unique_ptr<ManifestFollower> follower;  // the deletion step's manifest reads
    std::unordered_set<std::string> liveNow;     // what live manifests list, as of the last batch
    std::unordered_set<std::string> deadIds;     // sessions seen dead by the scan
    UsageIndex index;      // as read
    UsageIndex effective;  // with the manifests folded in
    bool indexRead = false;
    bool ageExpiry = true;
    std::vector<ManifestInfo> manifests;
    std::unordered_set<std::string> locked;
    std::unordered_set<std::string> liveIds;
    std::unordered_map<std::string, size_t> files;  // relative path -> ScannedFile
    std::unordered_set<std::string> present;        // every scanned relative path
};

struct Candidate {
    size_t file;
    Reason reason;
};

class TrimRun {
public:
    explicit TrimRun(PolicyTrimRequest const& request)
        : m_request(request), m_access(Access()), m_now(Now(request)), m_start(SteadyClock::now())
    {
    }

    TrimReport run()
    {
        if (!openStores()) {
            m_report.skipped = true;
            return m_report;
        }
        if (m_request.trigger == TrimTrigger::Start && recentFullTrim()) {
            m_report.skipped = true;
            return m_report;
        }
        for (size_t s = 0; s < m_stores.size(); ++s) scanStore(s);
        for (auto const& scan : m_stores) m_report.ageExpiry = m_report.ageExpiry && scan.ageExpiry;
        for (size_t f = 0; f < m_files.size(); ++f) {
            auto const& file = m_files[f];
            if (file.kind != FileKind::Entry) continue;
            m_report.bytesBefore[size_t(file.info.pool)] += file.bytes;
            if (file.locked) m_report.lockedBytes[size_t(file.info.pool)] += file.bytes;
        }
        m_report.bytesAfter = m_report.bytesBefore;
        plan();
        remove();
        finish();
        return m_report;
    }

private:
    bool timeUp() const
    {
        return m_request.timeLimit.count() > 0 && SteadyClock::now() - m_start >= m_request.timeLimit;
    }
    bool scanTimeUp() const
    {
        return m_request.scanBudget.count() > 0 && SteadyClock::now() - m_start >= m_request.scanBudget;
    }

    bool openStores()
    {
        std::vector<fs::path> stores{m_request.cacheStore};
        if (!m_request.shaderStore.empty() &&
            m_request.shaderStore.lexically_normal() != m_request.cacheStore.lexically_normal())
            stores.push_back(m_request.shaderStore);
        for (auto const& store : stores) {
            if (store.empty()) continue;
            StoreScan scan;
            scan.store = store;
            std::error_code ec;
            if (!fs::is_directory(store, ec)) {
                // A store not made yet: only an older layout beside it can
                // need a trim.
                if (Legacy(m_access, store.parent_path()).empty()) continue;
                fs::create_directories(store, ec);
            }
            scan.trimLock = TryTrimLock(m_access, store);
            // A floor eviction waits a little for another trimmer of the
            // store (which frees space too) instead of giving up at once.
            for (const auto until = SteadyClock::now() + kFloorTrimLockWait;
                 !scan.trimLock && m_request.trigger == TrimTrigger::Floor && SteadyClock::now() < until &&
                 !Interrupted();) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                scan.trimLock = TryTrimLock(m_access, store);
            }
            if (!scan.trimLock) return false;
            m_stores.push_back(std::move(scan));
        }
        return true;
    }

    bool recentFullTrim()
    {
        if (m_stores.empty()) return false;
        for (auto const& scan : m_stores) {
            UsageIndex index;
            if (!ReadUsageIndex(scan.store, &index)) return false;
            const int64_t age = m_now - index.lastFullTrimSeconds;
            if (index.lastFullTrimSeconds <= 0 || age < 0 ||
                age >= std::chrono::duration_cast<std::chrono::seconds>(kStartTrimSpacing).count())
                return false;
        }
        return true;
    }

    void scanStore(size_t s)
    {
        StoreScan& scan = m_stores[s];
        scan.indexRead = ReadUsageIndex(scan.store, &scan.index);
        if (scan.indexRead && scan.index.lastRunSeconds > 0) {
            const int64_t since = m_now - scan.index.lastRunSeconds;
            if (since > int64_t(kAbsenceDays) * kDaySeconds || since < -kClockSlackSeconds) scan.ageExpiry = false;
        }
        scan.manifests = Manifests(m_access, scan.store);
        AddLocked(scan.manifests, &scan.locked, &scan.liveIds);
        for (auto const& manifest : scan.manifests)
            if (!manifest.live) scan.deadIds.insert(manifest.id);
        scan.effective = scan.index;
        for (auto const& manifest : scan.manifests) {
            if (manifest.live) {
                ++m_report.liveManifests;
                scan.effective.Fold(manifest, m_now);
            } else {
                ++m_report.deadManifests;
                scan.effective.Fold(manifest, ManifestSeconds(manifest, m_now));
            }
        }
        for (auto const& [tag, seconds] : scan.effective.drivers)
            m_drivers[tag] = std::max(m_drivers[tag], seconds);

        std::error_code ec;
        size_t visited = 0;
        for (fs::recursive_directory_iterator it(scan.store, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            if ((++visited & 255) == 0 && (Interrupted() || scanTimeUp() || timeUp())) {
                m_scanComplete = false;
                break;
            }
            std::error_code fileError;
            const fs::path& path = it->path();
            if (it->is_directory(fileError)) {
                if (it.depth() == 0 && path.filename() == kSessionsFolder) it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(fileError)) continue;
            ScannedFile file;
            file.store = s;
            file.path = path;
            file.relative = Utf8Generic(path.lexically_relative(scan.store));
            file.info = Classify(Utf8Path(file.relative));
            if (file.info.cls == EntryClass::Housekeeping) continue;
            file.bytes = it->file_size(fileError);
            if (fileError) continue;
            file.bytes = CountedBytes(file.info, path, file.bytes);
            file.time = it->last_write_time(fileError);
            if (fileError) continue;
            scan.present.insert(file.relative);
            const int64_t modified = std::min(FileSeconds(file.time), m_now);

            const std::string name = Utf8(path.filename());
            const std::string session = TemporarySession(name);
            const bool temporary = !session.empty() || file.info.cls == EntryClass::Temporary ||
                                   (name.find("tmp") != std::string::npos && AbandonedTemporary(name));
            if (temporary) {
                const bool abandoned = !session.empty() ? !scan.liveIds.contains(session)
                                                        : AbandonedTemporary(name) ||
                                                              m_now - modified > kTemporaryAgeSeconds;
                if (!abandoned) continue;
                file.kind = FileKind::Temporary;
                m_files.push_back(std::move(file));
                m_candidates.push_back({m_files.size() - 1, Reason::Temporary});
                m_files.back().queued = true;
                continue;
            }
            if (file.info.cls != EntryClass::Entry) continue;  // unknown: never removed

            // Fingerprint records are aged by their own modification time.
            file.lastUse = modified;
            if (!file.info.fingerprint)
                if (auto found = scan.effective.lastUse.find(file.relative); found != scan.effective.lastUse.end())
                    file.lastUse = std::max(file.lastUse, std::min(found->second, m_now));
            file.locked = scan.locked.contains(file.relative);
            scan.files[file.relative] = m_files.size();
            m_files.push_back(std::move(file));
        }
        if (ec) m_scanComplete = false;
        pairNames(scan);

        // An older flat layout beside the store, once no older build uses it
        // (only below PrismRT's default folders: store.h LegacyEntries).
        if (s == 0 || m_stores[s].store.parent_path() != m_stores[0].store.parent_path()) {
            for (auto const& entry : Legacy(m_access, scan.store.parent_path())) {
                if (entry.lexically_normal() == scan.store.lexically_normal()) continue;
                std::error_code entryError;
                if (fs::is_regular_file(fs::symlink_status(entry, entryError))) addLegacy(s, entry);
            }
        }
    }

    // Two names of one content (CountedBytes) free it when both are gone: the
    // first stays as long as the second and is removed right after it.
    void pairNames(StoreScan const& scan)
    {
        for (auto const& [relative, index] : scan.files) {
            ScannedFile& second = m_files[index];
            if (!second.info.cutout || second.bytes > 0) continue;
            std::string name = relative;
            name.erase(name.rfind(kCutoutMark), kCutoutMark.size());
            const auto found = scan.files.find(name);
            if (found == scan.files.end()) continue;
            ScannedFile& first = m_files[found->second];
            first.locked = first.locked || second.locked;
            first.lastUse = std::max(first.lastUse, second.lastUse);
            second.lastUse = first.lastUse - 1;
        }
    }

    void addLegacy(size_t s, fs::path const& path)
    {
        ScannedFile file;
        file.store = s;
        file.kind = FileKind::Legacy;
        file.path = path;
        std::error_code ec;
        file.bytes = fs::file_size(path, ec);
        if (ec) return;
        file.time = fs::last_write_time(path, ec);
        if (ec) return;
        file.queued = true;
        m_files.push_back(std::move(file));
        m_candidates.push_back({m_files.size() - 1, Reason::Legacy});
    }

    void queue(size_t f, Reason reason)
    {
        m_files[f].queued = true;
        m_candidates.push_back({f, reason});
    }

    void plan()
    {
        // Session-scoped entries of dead sessions, unless a live one lists them.
        for (auto& scan : m_stores)
            for (auto const& manifest : scan.manifests) {
                if (manifest.live) continue;
                for (auto const& relative : manifest.sessionScoped) {
                    auto found = scan.files.find(relative);
                    if (found == scan.files.end()) continue;
                    ScannedFile const& file = m_files[found->second];
                    if (file.locked || file.queued) continue;
                    queue(found->second, Reason::SessionScoped);
                }
            }

        // Expired files. Both age rules are off under the absence guard.
        for (size_t f = 0; f < m_files.size(); ++f) {
            ScannedFile const& file = m_files[f];
            if (file.kind != FileKind::Entry || file.locked || file.queued) continue;
            if (!m_stores[file.store].ageExpiry) continue;
            const int maxAge = m_request.settings.maxAgeDays[size_t(file.info.pool)];
            if (maxAge > 0 && m_stores[file.store].effective.ActiveSeconds(file.lastUse, m_now) >
                                  int64_t(maxAge) * kDaySeconds)
                queue(f, Reason::Expired);
        }
        // Pipeline caches of drivers no device used for a while. A tag the
        // index never saw is dated by its file.
        const int64_t driverPeriod = int64_t(m_request.settings.driverTagUnseenDays) * kDaySeconds;
        for (size_t f = 0; f < m_files.size() && driverPeriod > 0; ++f) {
            ScannedFile const& file = m_files[f];
            if (file.kind != FileKind::Entry || file.locked || file.queued || !file.info.pipelineCache) continue;
            if (!m_stores[file.store].ageExpiry) continue;
            const std::string tag = PipelineCacheTag(Utf8(file.path.filename()));
            if (tag.empty()) continue;
            const auto seen = m_drivers.find(tag);
            const int64_t lastSeen = seen != m_drivers.end() ? std::max(seen->second, file.lastUse) : file.lastUse;
            if (m_stores[file.store].effective.ActiveSeconds(lastSeen, m_now) > driverPeriod)
                queue(f, Reason::StaleDriver);
        }

        for (size_t f = 0; f < m_files.size(); ++f) {
            ScannedFile const& file = m_files[f];
            if (file.kind == FileKind::Entry && !file.locked)
                m_unlocked[size_t(file.info.pool)] += file.bytes;
        }

        std::vector<size_t> rest;
        for (size_t f = 0; f < m_files.size(); ++f) {
            ScannedFile const& file = m_files[f];
            if (file.kind == FileKind::Entry && !file.locked && !file.queued) rest.push_back(f);
        }
        if (m_request.evictAtLeastBytes > 0) {
            // The floor: oldest first, whatever the pool, budget or grace.
            std::sort(rest.begin(), rest.end(), [&](size_t a, size_t b) {
                return m_files[a].lastUse < m_files[b].lastUse;
            });
            for (size_t f : rest) m_candidates.push_back({f, Reason::Floor});
            return;
        }
        // A partial scan cannot tell how far a pool is over its budget.
        if (!m_scanComplete) return;
        const int64_t grace = int64_t(std::max(m_request.settings.recentUseHours, 0)) * 3600;
        std::erase_if(rest, [&](size_t f) { return grace > 0 && m_now - m_files[f].lastUse < grace; });
        // GPU copies first (each is made again from its .tx.exr), then the
        // least recently used.
        std::sort(rest.begin(), rest.end(), [&](size_t a, size_t b) {
            ScannedFile const& x = m_files[a];
            ScannedFile const& y = m_files[b];
            if (x.info.gpuCopy != y.info.gpuCopy) return x.info.gpuCopy;
            return x.lastUse < y.lastUse;
        });
        for (size_t f : rest) m_candidates.push_back({f, Reason::Budget});
    }

    void releaseBatch()
    {
        m_batch.reset();
        m_batchStore = size_t(-1);
    }

    // Takes the store's lock for a batch and reads what its live manifests
    // appended since. Between batches the lock stays free for kBatchYield,
    // so that sessions waiting to list entries get it.
    bool beginBatch(size_t s)
    {
        if (m_batch && m_batchStore == s && SteadyClock::now() - m_batchStart < kExclusiveBatch) return true;
        const bool yield = m_batch != nullptr;
        releaseBatch();
        if (yield) std::this_thread::sleep_for(kBatchYield);
        StoreScan& scan = m_stores[s];
        m_batch = ExclusiveLock(m_access, scan.store);
        if (!m_batch) return false;
        m_batchStore = s;
        m_batchStart = SteadyClock::now();
        if (m_access.listManifests) {
            const auto manifests = m_access.listManifests(scan.store);
            scan.liveNow.clear();
            AddLocked(manifests, &scan.liveNow);
            m_batchReadable = std::all_of(manifests.begin(), manifests.end(),
                                          [](ManifestInfo const& m) { return !m.live || m.readable; });
        } else {
            if (!scan.follower) scan.follower = std::make_unique<ManifestFollower>(scan.store);
            m_batchReadable = scan.follower->Refresh(&scan.liveNow);
        }
        return true;
    }

    // Whether a candidate is still wanted: budget victims while their pool is
    // over budget, floor victims until enough is free.
    bool wanted(Candidate const& candidate) const
    {
        ScannedFile const& file = m_files[candidate.file];
        const size_t pool = size_t(file.info.pool);
        if (candidate.reason == Reason::Budget) return m_unlocked[pool] > m_request.settings.budgetBytes[pool];
        if (candidate.reason == Reason::Floor) return m_report.bytesRemoved < m_request.evictAtLeastBytes;
        return true;
    }

    void accountRemoved(ScannedFile& file, bool byThisTrim)
    {
        file.removed = true;
        if (file.kind == FileKind::Entry) {
            const size_t pool = size_t(file.info.pool);
            m_unlocked[pool] -= std::min(m_unlocked[pool], file.bytes);
            m_report.bytesAfter[pool] -= std::min(m_report.bytesAfter[pool], file.bytes);
            m_stores[file.store].present.erase(file.relative);
        }
        if (byThisTrim) {
            ++m_report.filesRemoved;
            m_report.bytesRemoved += file.bytes;
        }
    }

    // Whether an abandoned temporary still is one now: a session that
    // started after the scan read the manifests has a manifest but was not
    // seen; a process id may have been taken again.
    bool stillAbandoned(ScannedFile const& file) const
    {
        StoreScan const& scan = m_stores[file.store];
        const std::string name = Utf8(file.path.filename());
        const std::string session = TemporarySession(name);
        if (!session.empty()) {
            if (scan.liveIds.contains(session)) return false;
            std::error_code ec;
            const bool manifest = fs::exists(scan.store / kSessionsFolder / (session + kManifestExtension), ec);
            return !(manifest || ec) || scan.deadIds.contains(session);
        }
        return AbandonedTemporary(name) || m_now - std::min(FileSeconds(file.time), m_now) > kTemporaryAgeSeconds;
    }

    // Temporaries and the older layout: no manifest lists them, so they go
    // without the store's lock.
    void removeUnlisted()
    {
        auto lastLegacyCheck = SteadyClock::time_point{};
        for (Candidate const& candidate : m_candidates) {
            ScannedFile& file = m_files[candidate.file];
            if (file.kind == FileKind::Entry) continue;
            if (Interrupted() || timeUp()) {
                m_report.timedOut = true;
                return;
            }
            if (file.kind == FileKind::Temporary && !stillAbandoned(file)) continue;
            if (file.kind == FileKind::Legacy && SteadyClock::now() - lastLegacyCheck > std::chrono::seconds(1)) {
                // An older build started since the scan keeps its files.
                if (LegacyInUse(m_access, m_stores[file.store].store.parent_path())) return;
                lastLegacyCheck = SteadyClock::now();
            }
            if (m_request.evicting) m_request.evicting(file.path);
            std::error_code ec;
            if (fs::remove(file.path, ec) && !ec) accountRemoved(file, true);
        }
    }

    void remove()
    {
        removeUnlisted();
        bool stop = m_report.timedOut;
        std::vector<size_t> chunk;
        for (size_t next = 0; next < m_candidates.size() && !stop;) {
            chunk.clear();
            for (; next < m_candidates.size() && chunk.size() < kEvictionChunk; ++next)
                if (m_files[m_candidates[next].file].kind == FileKind::Entry) chunk.push_back(next);
            // The texture system closes the files before the lock is taken: it
            // may wait for a loader that is itself waiting for the lock. A
            // file that then stays (listed meanwhile) is only opened again.
            if (m_request.evicting) {
                // Only the victims this chunk is expected to remove, as if
                // each of them goes.
                auto unlocked = m_unlocked;
                uint64_t removed = m_report.bytesRemoved;
                for (size_t c : chunk) {
                    Candidate const& candidate = m_candidates[c];
                    ScannedFile const& file = m_files[candidate.file];
                    const size_t pool = size_t(file.info.pool);
                    if (file.locked) continue;
                    if (candidate.reason == Reason::Budget && unlocked[pool] <= m_request.settings.budgetBytes[pool])
                        continue;
                    if (candidate.reason == Reason::Floor && removed >= m_request.evictAtLeastBytes) break;
                    unlocked[pool] -= std::min(unlocked[pool], file.bytes);
                    removed += file.bytes;
                    m_request.evicting(file.path);
                }
            }
            for (size_t c : chunk) {
                Candidate const& candidate = m_candidates[c];
                ScannedFile& file = m_files[candidate.file];
                const size_t pool = size_t(file.info.pool);
                if (!wanted(candidate)) {
                    if (candidate.reason == Reason::Floor) { stop = true; break; }
                    continue;
                }
                if (Interrupted() || timeUp()) {
                    m_report.timedOut = true;
                    stop = true;
                    break;
                }
                if (!beginBatch(file.store)) {
                    m_report.skipped = true;
                    stop = true;
                    break;
                }
                // A live manifest that cannot be read may list anything.
                if (!m_batchReadable) continue;
                if (m_stores[file.store].liveNow.contains(file.relative)) {
                    // Listed by a session since the scan: locked now.
                    if (!file.locked) {
                        file.locked = true;
                        m_unlocked[pool] -= std::min(m_unlocked[pool], file.bytes);
                        m_report.lockedBytes[pool] += file.bytes;
                    }
                    continue;
                }
                std::error_code ec;
                const auto time = fs::last_write_time(file.path, ec);
                if (ec) {
                    if (!fs::exists(file.path, ec)) accountRemoved(file, false);
                    continue;
                }
                // Used (touched or written again) since the scan.
                if (time != file.time) continue;
                if (!fs::remove(file.path, ec) || ec) continue;
                accountRemoved(file, true);
                switch (candidate.reason) {
                case Reason::Expired: ++m_report.expiredRemoved; break;
                case Reason::StaleDriver: ++m_report.staleDriverRemoved; break;
                case Reason::Budget:
                    if (file.info.gpuCopy) ++m_report.gpuCopiesRemoved;
                    break;
                default: break;
                }
            }
        }
        releaseBatch();
        // Empty folders of an older layout go with their last file.
        if (!m_access.legacyEntries)
            for (size_t s = 0; s < m_stores.size(); ++s) {
                const fs::path root = m_stores[s].store.parent_path();
                if (s > 0 && root == m_stores[0].store.parent_path()) continue;
                if (Interrupted() || LegacyInUse(m_access, root)) continue;
                for (auto const& folder : LegacyEmptyFolders(root)) {
                    std::error_code ec;
                    fs::remove(folder, ec);
                }
            }
    }

    // Folds the manifests into the usage index, writes it and removes the
    // dead manifests whose session-scoped entries are gone.
    void finish()
    {
        const bool full = m_scanComplete && !m_report.timedOut && !m_report.skipped &&
                          m_request.evictAtLeastBytes == 0;
        for (auto& scan : m_stores) {
            if (Interrupted()) return;
            auto lock = ExclusiveLock(m_access, scan.store);
            if (!lock) continue;
            UsageIndex index;
            ReadUsageIndex(scan.store, &index);
            const auto manifests = Manifests(m_access, scan.store);
            std::unordered_set<std::string> live;
            AddLocked(manifests, &live);
            for (auto const& manifest : manifests)
                index.Fold(manifest, manifest.live ? m_now : ManifestSeconds(manifest, m_now));
            // Decided from the scan's records, so the lock is not held for a
            // file system query per removed entry. A file this trim removed
            // and that was written again since has its write time as its
            // last use until a session lists it again.
            index.Prune([&](std::string const& relative) {
                if (scan.present.contains(relative)) return true;
                auto found = scan.files.find(relative);
                if (found != scan.files.end()) return !m_files[found->second].removed;
                if (!m_scanComplete) return true;
                // Gone at the scan, or made after it.
                std::error_code ec;
                return fs::exists(scan.store / Utf8Path(relative), ec);
            });
            for (auto it = index.drivers.begin(); it != index.drivers.end();)
                it = m_now - it->second > kDriverForgetSeconds ? index.drivers.erase(it) : std::next(it);
            // Before the run is stamped: an absence since the last run is kept,
            // so later trims do not count it toward ages either.
            index.NoteAbsence(m_now);
            index.lastRunSeconds = m_now;
            if (full) index.lastFullTrimSeconds = m_now;
            if (!WriteUsageIndex(scan.store, index)) continue;
            for (auto const& manifest : manifests) {
                if (manifest.live) continue;
                bool done = true;
                for (auto const& relative : manifest.sessionScoped) {
                    std::error_code ec;
                    if (!live.contains(relative) && fs::exists(scan.store / Utf8Path(relative), ec)) done = false;
                }
                if (done) RemoveManifest(m_access, manifest);
            }
        }
    }

    PolicyTrimRequest const& m_request;
    testing::StoreAccess m_access;
    int64_t m_now;
    SteadyClock::time_point m_start;
    TrimReport m_report;
    std::vector<StoreScan> m_stores;
    std::vector<ScannedFile> m_files;
    std::vector<Candidate> m_candidates;
    std::map<std::string, int64_t> m_drivers;
    std::array<uint64_t, kPoolCount> m_unlocked{};
    bool m_scanComplete = true;
    std::shared_ptr<void> m_batch;
    size_t m_batchStore = size_t(-1);
    SteadyClock::time_point m_batchStart;
    bool m_batchReadable = true;
};

// ---- Background task ------------------------------------------------------

struct Background {
    std::mutex mutex;
    std::thread thread;
    bool running = false;
    bool pendingStart = false, pendingPeriodic = false, pendingLastRenderer = false;
    bool startScheduled = false;
    bool startRequested = false; // asked for before the first use (cache.h Start)
};

Background& B()
{
    static Background* background = new Background;
    return *background;
}

// Background I/O priority for the calling thread.
void LowerIoPriority()
{
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
#elif defined(__APPLE__)
    setiopolicy_np(IOPOL_TYPE_DISK, IOPOL_SCOPE_THREAD, IOPOL_THROTTLE);
#elif defined(__linux__) && defined(SYS_ioprio_set)
    // IOPRIO_WHO_PROCESS with id 0: the calling thread; class idle.
    syscall(SYS_ioprio_set, 1, 0, 3 << 13);
#endif
}

void ResetWrittenTallies()
{
    for (auto& tally : G().written) tally.store(0, std::memory_order_relaxed);
}

void LogReport(TrimTrigger trigger, TrimReport const& report, SteadyClock::duration elapsed)
{
    if (report.skipped || (!report.filesRemoved && !report.deadManifests)) return;
    static const char* const names[] = {"start", "periodic", "last renderer", "release", "manual", "floor"};
    std::ostringstream text;
    text << "cache trim (" << names[size_t(trigger)] << "): removed " << Gigabytes(report.bytesRemoved) << " ("
         << report.filesRemoved << " files) in "
         << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms";
    logging::Default().debug("cache", text.str());
}

PolicyTrimRequest TriggerRequest(TrimTrigger trigger)
{
    PolicyTrimRequest request;
    request.cacheStore = StoreOf(PersistentRoot());
    request.shaderStore = StoreOf(PersistentShaderRoot());
    request.settings = CurrentPolicy();
    request.trigger = trigger;
    request.evicting = DispatchEviction;
    return request;
}

// Whether automatic deletion is off for `request`'s stores: on a network file
// system the store's locks cannot be relied on (store.h).
bool OnNetwork(PolicyTrimRequest const& request)
{
    const bool network = OnNetworkFileSystem(request.cacheStore) ||
                         (!request.shaderStore.empty() && OnNetworkFileSystem(request.shaderStore));
    if (network && !G().networkNoted.exchange(true))
        logging::Default().warning("cache", "the cache folder " + Utf8(request.cacheStore.parent_path()) +
                                                " is on a network file system, whose locks cannot protect files "
                                                "other processes use; automatic cache clean-ups are off (PrismRT "
                                                "--cache-trim and --clear-cache still work)");
    return network;
}

TrimReport TriggerTrim(TrimTrigger trigger, std::chrono::milliseconds timeLimit = {},
                       std::chrono::milliseconds scanBudget = {})
{
    if (!Enabled() || Interrupted()) {
        TrimReport report;
        report.skipped = true;
        return report;
    }
    ResetWrittenTallies();
    PolicyTrimRequest request = TriggerRequest(trigger);
    if (OnNetwork(request)) {
        TrimReport report;
        report.skipped = true;
        return report;
    }
    request.timeLimit = timeLimit;
    request.scanBudget = scanBudget;
    const auto start = SteadyClock::now();
    const TrimReport report = RunTrim(request);
    LogReport(trigger, report, SteadyClock::now() - start);
    return report;
}

void BackgroundLoop()
{
    tBackground = true;
    LowerIoPriority();
    for (;;) {
        TrimTrigger trigger;
        {
            std::lock_guard lock(B().mutex);
            if (gCancelBackground.load() ||
                !(B().pendingStart || B().pendingPeriodic || B().pendingLastRenderer)) {
                B().running = false;
                return;
            }
            trigger = B().pendingStart ? TrimTrigger::Start
                      : B().pendingPeriodic ? TrimTrigger::Periodic
                                            : TrimTrigger::LastRenderer;
            B().pendingStart = B().pendingPeriodic = B().pendingLastRenderer = false;
        }
        try {
            TriggerTrim(trigger, std::chrono::duration_cast<std::chrono::milliseconds>(kBackgroundTimeLimit),
                        std::chrono::duration_cast<std::chrono::milliseconds>(kBackgroundScanBudget));
        } catch (std::exception const& error) {
            logging::Default().debug("cache", std::string("cache trim failed: ") + error.what());
        } catch (...) {
        }
    }
}

void Schedule(TrimTrigger trigger)
{
    // After Release() the process is ending (renderer contexts destroyed at
    // finalization): no new background work. Before the first use of a cache
    // (cache.h Start) the process has no business in the cache folders.
    if (Interrupted() || !Enabled() || G().released.load() || !Started()) return;
    static const bool exitHandler = (std::atexit([] { gProcessExiting.store(true); }), true);
    (void)exitHandler;
    std::lock_guard lock(B().mutex);
    switch (trigger) {
    case TrimTrigger::Start: B().pendingStart = true; break;
    case TrimTrigger::Periodic: B().pendingPeriodic = true; break;
    default: B().pendingLastRenderer = true; break;
    }
    if (B().running) return;
    // The previous task has finished its loop: joining it is immediate.
    if (B().thread.joinable()) B().thread.join();
    B().running = true;
    try {
        B().thread = std::thread(BackgroundLoop);
    } catch (...) {
        B().running = false;
    }
}

} // namespace

TrimReport RunTrim(PolicyTrimRequest const& request)
{
    TrimReport report;
    if (Interrupted()) {
        report.skipped = true;
        return report;
    }
    std::lock_guard lock(G().trimMutex);
    try {
        report = TrimRun(request).run();
    } catch (std::exception const& error) {
        logging::Default().debug("cache", std::string("cache trim failed: ") + error.what());
        report.skipped = true;
    }
    return report;
}

void ScheduleStartTrim()
{
    {
        std::lock_guard lock(B().mutex);
        // A load that used no cache yet: the first use starts the trim
        // (StartRequestedTrim). Checked under the mutex that
        // StartRequestedTrim takes after Started() turns true, so a request
        // is never lost.
        if (!Started()) {
            B().startRequested = true;
            return;
        }
        if (B().startScheduled) return;
        B().startScheduled = true;
    }
    Schedule(TrimTrigger::Start);
}

void StartRequestedTrim()
{
    {
        std::lock_guard lock(B().mutex);
        if (!B().startRequested) return;
        B().startRequested = false;
    }
    ScheduleStartTrim();
}

void NoteWritten(Pool pool, uint64_t bytes)
{
    if (!bytes || Interrupted() || !Enabled()) return;
    const uint64_t total = G().written[size_t(pool)].fetch_add(bytes, std::memory_order_relaxed) + bytes;
    const uint64_t threshold = std::max(CurrentPolicy().budgetBytes[size_t(pool)] / 8, kPeriodicMinBytes);
    if (total < threshold) return;
    G().written[size_t(pool)].store(0, std::memory_order_relaxed);
    Schedule(TrimTrigger::Periodic);
}

void LastRendererClosed()
{
    Schedule(TrimTrigger::LastRenderer);
}

void StopBackgroundTrims()
{
    std::thread thread;
    {
        std::lock_guard lock(B().mutex);
        B().pendingStart = B().pendingPeriodic = B().pendingLastRenderer = false;
        gCancelBackground.store(true);
        thread = std::move(B().thread);
    }
    if (thread.joinable()) thread.join();
    std::lock_guard lock(B().mutex);
    B().running = false;
    gCancelBackground.store(false);
}

void Release()
{
    if (Interrupted()) return;
    G().released.store(true);
    StopBackgroundTrims();
    const auto access = Access();
    const PolicySettings settings = CurrentPolicy();
    const int64_t now = [] {
        std::lock_guard lock(G().mutex);
        return G().clock ? G().clock() : SystemSeconds();
    }();
    uint64_t ownSceneBytes = 0;
    // True once the session's stamps are in the usage index; false keeps its
    // manifest on disk for the next trim to fold (store.h ReleaseSessions).
    auto beforeUnlock = [&](fs::path const& store, ManifestInfo const& own) -> bool {
        // Sizes first, without the store's lock.
        std::set<std::string> entries(own.used.begin(), own.used.end());
        entries.insert(own.sessionScoped.begin(), own.sessionScoped.end());
        for (auto const& relative : entries) {
            const EntryInfo info = Classify(Utf8Path(relative));
            if (info.cls != EntryClass::Entry || info.pool != Pool::Scene) continue;
            std::error_code ec;
            const fs::path file = store / Utf8Path(relative);
            const auto bytes = fs::file_size(file, ec);
            if (!ec) ownSceneBytes += CountedBytes(info, file, bytes);
        }
        auto lock = ExclusiveLock(access, store);
        if (!lock) return false;
        UsageIndex index;
        ReadUsageIndex(store, &index);
        index.Fold(own, now);
        // Entries written for this session only go with it, unless another
        // live session uses them.
        if (!own.sessionScoped.empty()) {
            std::unordered_set<std::string> others;
            auto manifests = Manifests(access, store);
            std::erase_if(manifests, [&](ManifestInfo const& m) { return m.own || m.id == own.id; });
            AddLocked(manifests, &others);
            for (auto const& relative : own.sessionScoped) {
                if (others.contains(relative)) continue;
                const fs::path path = store / Utf8Path(relative);
                DispatchEviction(path);
                std::error_code ec;
                if (fs::remove(path, ec)) index.lastUse.erase(relative);
            }
        }
        return WriteUsageIndex(store, index);
    };
    if (access.releaseSessions) access.releaseSessions(beforeUnlock);
    else ReleaseSessions(beforeUnlock);
    // A process that never used a cache (an import, --version, a renderer
    // made and dropped) trims nothing on its way out.
    if (!Started()) return;

    const TrimReport report =
        TriggerTrim(TrimTrigger::Release, std::chrono::duration_cast<std::chrono::milliseconds>(kReleaseTimeLimit));
    const uint64_t budget = settings.budgetBytes[size_t(Pool::Scene)];
    if (ownSceneBytes > budget && !G().releaseMessage.exchange(true)) {
        const size_t scene = size_t(Pool::Scene);
        const uint64_t removed = report.bytesBefore[scene] - std::min(report.bytesBefore[scene], report.bytesAfter[scene]);
        logging::Default().warning(
            "cache", "this session used " + Gigabytes(ownSceneBytes) + " of cache, more than the " +
                         Gigabytes(budget) + " scene cache budget; " + Gigabytes(removed) +
                         " of files no running process uses were removed (" + kSceneBudgetSetting.env +
                         " raises the budget)");
    }
}

uint64_t EvictForSpace(fs::path const& path, uint64_t bytes, bool* exhausted)
{
    if (exhausted) *exhausted = false;
    if (!bytes || Interrupted()) return 0;
    const fs::path store = StoreContaining(path);
    if (store.empty()) return 0;
    PolicyTrimRequest request = TriggerRequest(TrimTrigger::Floor);
    const auto normal = store.lexically_normal();
    if (normal != request.cacheStore.lexically_normal() && normal != request.shaderStore.lexically_normal())
        request.cacheStore = request.shaderStore = store;
    if (OnNetwork(request)) return 0;
    request.evictAtLeastBytes = bytes;
    request.timeLimit = std::chrono::duration_cast<std::chrono::milliseconds>(kFloorTimeLimit);
    const auto start = SteadyClock::now();
    // A background trim of this process stops at its next checkpoint.
    G().floorWaiting.fetch_add(1);
    TrimReport report;
    try {
        report = RunTrim(request);
    } catch (...) {
        G().floorWaiting.fetch_sub(1);
        throw;
    }
    G().floorWaiting.fetch_sub(1);
    LogReport(TrimTrigger::Floor, report, SteadyClock::now() - start);
    if (exhausted) *exhausted = !report.skipped && !report.timedOut && report.bytesRemoved < bytes;
    return report.bytesRemoved;
}

PolicySettings CurrentPolicy()
{
    const auto settings = Runtime::Instance().settings();
    const fs::path root = settings.CacheRoot();
    uint64_t volume = 0;
    {
        std::lock_guard lock(G().mutex);
        if (G().policyKnown && G().policyRoot == root) volume = G().policyVolume;
        else {
            volume = VolumeTotalBytes(root);
            G().policyRoot = root;
            G().policyVolume = volume;
            G().policyKnown = true;
        }
    }
    return ResolvePolicy(settings.limits, volume);
}

uint64_t AddEvictionListener(std::function<void(fs::path const&)> listener)
{
    std::lock_guard lock(G().mutex);
    const uint64_t id = G().nextListener++;
    G().listeners[id] = std::move(listener);
    return id;
}

void RemoveEvictionListener(uint64_t id)
{
    std::lock_guard lock(G().mutex);
    G().listeners.erase(id);
}

namespace testing {

void SetClock(Clock clock)
{
    std::lock_guard lock(G().mutex);
    G().clock = std::move(clock);
}

void SetStoreAccess(StoreAccess access)
{
    std::lock_guard lock(G().mutex);
    G().access = std::move(access);
}

} // namespace testing

} // namespace prism::cache

namespace prism {

CacheTrimResult TrimCache(std::filesystem::path const& cacheDirectory)
{
    // A trim of the runtime's cache is its first use (cache.h Start).
    if (cacheDirectory.empty()) cache::Start();
    cache::PolicyTrimRequest request;
    if (cacheDirectory.empty()) {
        request.cacheStore = cache::StoreOf(cache::PersistentRoot());
        request.shaderStore = cache::StoreOf(cache::PersistentShaderRoot());
        request.settings = cache::CurrentPolicy();
    } else {
        request.cacheStore = request.shaderStore = cache::StoreOf(cacheDirectory);
        request.settings = cache::ResolvePolicy(Runtime::Instance().settings().limits,
                                                cache::VolumeTotalBytes(cacheDirectory));
    }
    request.trigger = cache::TrimTrigger::Manual;
    request.evicting = cache::DispatchEviction;
    const auto start = std::chrono::steady_clock::now();
    const cache::TrimReport report = cache::RunTrim(request);
    cache::LogReport(request.trigger, report, std::chrono::steady_clock::now() - start);
    CacheTrimResult result;
    result.filesRemoved = report.filesRemoved;
    result.bytesRemoved = report.bytesRemoved;
    for (size_t pool = 0; pool < cache::kPoolCount; ++pool) {
        result.bytesBefore += report.bytesBefore[pool];
        result.bytesAfter += report.bytesAfter[pool];
        result.lockedBytes += report.lockedBytes[pool];
    }
    result.skipped = report.skipped;
    return result;
}

void ReleaseCache()
{
    cache::Release();
}

} // namespace prism
