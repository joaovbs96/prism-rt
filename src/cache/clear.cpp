// Clearing the persistent caches by kind (PrismRT --clear-cache,
// prismrt.clear_cache(), prism::ClearCache).
#include "clear.h"

#include "policy.h"
#include "store.h"
#include "core/utf8_path.h"
#include "prism/types.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace prism::cache {

namespace {

// How long a clear waits for the store's lock before each batch.
constexpr auto kClearLockTimeout = std::chrono::seconds(5);

std::mutex g_sourceMutex;
std::function<std::vector<ManifestInfo>(std::filesystem::path const&)> g_source;
std::function<void(std::filesystem::path const&)> g_beforeDeleting;

bool HasManifestSource()
{
    std::lock_guard lock(g_sourceMutex);
    return static_cast<bool>(g_source);
}

void BeforeDeleting(std::filesystem::path const& store)
{
    std::function<void(std::filesystem::path const&)> hook;
    {
        std::lock_guard lock(g_sourceMutex);
        hook = g_beforeDeleting;
    }
    if (hook) hook(store);
}

std::vector<ManifestInfo> Manifests(std::filesystem::path const& store)
{
    std::function<std::vector<ManifestInfo>(std::filesystem::path const&)> source;
    {
        std::lock_guard lock(g_sourceMutex);
        source = g_source;
    }
    return source ? source(store) : ListManifests(store, true);
}

std::string TopComponent(std::string const& generic)
{
    return generic.substr(0, generic.find('/'));
}

// Whether `kind` covers the entry at `generic` (a path relative to a store).
bool KindCovers(Kind kind, std::string const& generic, EntryInfo const& info)
{
    if (kind == Kind::All) return true;
    const std::string top = TopComponent(generic);
    if (info.pool == Pool::Scene) {
        if (top == "materials") return kind == Kind::Materials;
        if (top == "fingerprints") return kind == Kind::Textures || kind == Kind::Materials;
        return kind == Kind::Textures; // prepared textures and their GPU copies
    }
    if (top == "generated-mdl") return kind == Kind::Materials;
    return kind == Kind::Shaders;
}

// The entries running sessions list in one store, and who lists them.
struct Locks {
    struct Holder {
        bool own = false;
        std::set<uint64_t> processes;
    };
    std::unordered_map<std::string, Holder> byEntry;
    std::set<std::string> liveSessions;  // manifest ids
    std::set<std::string> deadSessions;

    explicit Locks(std::vector<ManifestInfo> const& manifests)
    {
        for (auto const& manifest : manifests) {
            if (!manifest.live) {
                deadSessions.insert(manifest.id);
                continue;
            }
            liveSessions.insert(manifest.id);
            auto add = [&](std::vector<std::string> const& entries) {
                for (auto const& entry : entries) {
                    Holder& holder = byEntry[entry];
                    if (manifest.own) holder.own = true;
                    else holder.processes.insert(manifest.processId);
                }
            };
            add(manifest.used);
            add(manifest.sessionScoped);
        }
    }
};

struct Tally {
    ClearOutcome* outcome;
    std::set<uint64_t> processes;

    void Locked(Locks::Holder const& holder)
    {
        if (holder.own) {
            ++outcome->skippedInUse;
            return;
        }
        ++outcome->skippedLocked;
        processes.insert(holder.processes.begin(), holder.processes.end());
    }
};

bool Remove(std::filesystem::path const& path, uint64_t bytes, ClearOutcome* outcome)
{
    std::error_code ec;
    if (std::filesystem::remove(path, ec) && !ec) {
        ++outcome->filesRemoved;
        outcome->bytesRemoved += bytes;
        return true;
    }
    return false;
}

// A temporary file is abandoned when its session or process has ended: a
// session that started after the manifests were read has a manifest but was
// not seen live.
bool Abandoned(std::filesystem::path const& path, std::filesystem::path const& store, Locks const& locks)
{
    const std::string name = Utf8(path.filename());
    const std::string session = TemporarySession(name);
    if (session.empty()) return AbandonedTemporary(name);
    if (locks.liveSessions.contains(session)) return false;
    std::error_code ec;
    const bool manifest = std::filesystem::exists(store / kSessionsFolder / (session + kManifestExtension), ec);
    return !(manifest || ec) || locks.deadSessions.contains(session);
}

void ClearStore(Kind kind, std::filesystem::path const& store, Tally* tally)
{
    std::error_code ec;
    if (!std::filesystem::is_directory(store, ec)) return;
    const Locks locks(Manifests(store));
    struct Pending {
        std::filesystem::path path;
        std::string generic;
        uint64_t bytes = 0;
        bool temporary = false;
    };
    std::vector<Pending> pending;
    std::vector<std::filesystem::path> directories;
    for (std::filesystem::recursive_directory_iterator it(store, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entryError;
        if (it->is_directory(entryError)) {
            directories.push_back(it->path());
            continue;
        }
        if (!it->is_regular_file(entryError)) continue;
        const std::filesystem::path relative = std::filesystem::relative(it->path(), store, entryError);
        if (entryError) continue;
        const std::string generic = Utf8Generic(relative);
        const EntryInfo info = Classify(relative);
        const uint64_t bytes = CountedBytes(info, it->path(), it->file_size(entryError));
        if (info.cls == EntryClass::Temporary) {
            // A live session's temporary file is being written; one of a dead
            // session, or of a process that has exited, is abandoned.
            if (kind == Kind::All || kind == Kind::Textures) pending.push_back({it->path(), generic, bytes, true});
            continue;
        }
        if (info.cls != EntryClass::Entry || !KindCovers(kind, generic, info)) continue;
        if (const auto held = locks.byEntry.find(generic); held != locks.byEntry.end()) {
            tally->Locked(held->second);
            continue;
        }
        pending.push_back({it->path(), generic, bytes, false});
    }
    BeforeDeleting(store);

    // Deleted like a trim's deletion step: in short batches under the store's lock
    // held exclusively, each reading what live manifests appended since, so
    // that a file a session lists while the clear runs stays.
    std::unique_ptr<ManifestFollower> follower;
    std::unordered_set<std::string> live;
    bool readable = true;
    StoreLock batch;
    auto batchStart = std::chrono::steady_clock::now();
    std::vector<std::string> heldLater;
    bool locked = true;
    for (auto const& file : pending) {
        if (file.temporary) {
            if (Abandoned(file.path, store, locks)) Remove(file.path, file.bytes, tally->outcome);
            continue;
        }
        if (!locked) {
            heldLater.push_back(file.generic);
            continue;
        }
        if (!batch.owns() || std::chrono::steady_clock::now() - batchStart >= kExclusiveBatch) {
            const bool yield = batch.owns();
            batch.release();
            if (yield) std::this_thread::sleep_for(kBatchYield);
            batch = StoreLock::Root(store, StoreLock::Mode::Exclusive, kClearLockTimeout);
            if (!batch.owns()) {
                // Another process holds the cache: what is left stays.
                locked = false;
                heldLater.push_back(file.generic);
                continue;
            }
            batchStart = std::chrono::steady_clock::now();
            if (HasManifestSource()) {
                const auto manifests = Manifests(store);
                for (auto const& manifest : manifests) {
                    if (!manifest.live) continue;
                    if (!manifest.readable) readable = false;
                    live.insert(manifest.used.begin(), manifest.used.end());
                    live.insert(manifest.sessionScoped.begin(), manifest.sessionScoped.end());
                }
            } else {
                if (!follower) follower = std::make_unique<ManifestFollower>(store);
                if (!follower->Refresh(&live)) readable = false;
            }
        }
        // A live manifest that cannot be read may list anything.
        if (!readable || live.contains(file.generic)) {
            heldLater.push_back(file.generic);
            continue;
        }
        if (!Remove(file.path, file.bytes, tally->outcome)) ++tally->outcome->skippedInUse;
    }
    batch.release();
    if (!heldLater.empty()) {
        const Locks after(Manifests(store));
        for (auto const& generic : heldLater) {
            if (const auto held = after.byEntry.find(generic); held != after.byEntry.end()) tally->Locked(held->second);
            else ++tally->outcome->skippedLocked;
        }
    }
    // Empty folders below the entry folders (not the entry folders themselves).
    std::sort(directories.begin(), directories.end(),
              [](auto const& a, auto const& b) { return a.native().size() > b.native().size(); });
    for (auto const& directory : directories) {
        std::error_code relativeError;
        const auto relative = std::filesystem::relative(directory, store, relativeError);
        if (relativeError || std::distance(relative.begin(), relative.end()) < 2) continue;
        if (Classify(relative / "x").cls != EntryClass::Entry) continue;
        std::filesystem::remove(directory, relativeError);
    }
}

// The files an older build wrote directly below `root` (only PrismRT's
// default folders: store.h LegacyEntries).
void ClearLegacy(Kind kind, std::filesystem::path const& root, ClearOutcome* outcome)
{
    const auto entries = LegacyEntries(root);
    if (entries.empty()) return;
    const bool inUse = LegacyLayoutInUse(root);
    for (auto const& path : entries) {
        std::error_code ec;
        const auto relative = std::filesystem::relative(path, root, ec);
        if (ec) continue;
        const EntryInfo info = Classify(relative);
        if (info.cls == EntryClass::Housekeeping || info.cls == EntryClass::Unknown) continue;
        if (info.cls == EntryClass::Entry && !KindCovers(kind, Utf8Generic(relative), info)) continue;
        if (info.cls == EntryClass::Temporary && kind != Kind::All && kind != Kind::Textures) continue;
        const uint64_t bytes = std::filesystem::file_size(path, ec);
        if (inUse) {
            ++outcome->skippedLegacy;
            continue;
        }
        Remove(path, ec ? 0 : bytes, outcome);
    }
    if (!inUse && kind == Kind::All)
        for (auto const& folder : LegacyEmptyFolders(root)) {
            std::error_code ec;
            std::filesystem::remove(folder, ec);
        }
}

} // namespace

ClearOutcome ClearUnlocked(Kind kind, std::filesystem::path root)
{
    ClearOutcome outcome;
    const bool explicitRoot = !root.empty();
    if (root.empty()) root = PersistentRoot();
    const std::filesystem::path shaderRoot = explicitRoot ? root : PersistentShaderRoot();
    Tally tally{&outcome, {}};
    std::set<std::filesystem::path> seen;
    for (auto const& base : {root, shaderRoot}) {
        std::error_code ec;
        auto canonical = std::filesystem::weakly_canonical(base, ec);
        if (ec) canonical = base;
        if (!seen.insert(canonical).second) continue;
        ClearStore(kind, StoreOf(base), &tally);
        ClearLegacy(kind, base, &outcome);
    }
    outcome.lockingProcesses.assign(tally.processes.begin(), tally.processes.end());
    return outcome;
}

namespace testing {
void SetClearManifests(std::function<std::vector<ManifestInfo>(std::filesystem::path const&)> source)
{
    std::lock_guard lock(g_sourceMutex);
    g_source = std::move(source);
}

void SetClearBeforeDeleting(std::function<void(std::filesystem::path const&)> hook)
{
    std::lock_guard lock(g_sourceMutex);
    g_beforeDeleting = std::move(hook);
}
} // namespace testing

// ---- Older interface ------------------------------------------------------

ClearResult Clear(Kind kind, std::filesystem::path root)
{
    const ClearOutcome outcome = ClearUnlocked(kind, std::move(root));
    ClearResult result;
    result.filesRemoved = outcome.filesRemoved;
    result.bytesRemoved = outcome.bytesRemoved;
    result.skippedInUse = outcome.skippedInUse;
    return result;
}

} // namespace prism::cache

// ---- Public API -----------------------------------------------------------

#include "prism/options.h"

namespace prism {

CacheClearResult ClearCache(std::string_view kind, std::filesystem::path const& cacheDirectory)
{
    cache::Kind parsed = cache::Kind::All;
    if (!kind.empty() && !cache::ParseKind(kind, &parsed))
        throw Error(ErrorCode::InvalidArgument, "cache kind must be textures, materials, shaders or all");
    // An explicit command on the runtime's cache is its first use; one on
    // another folder leaves the runtime's alone.
    if (cacheDirectory.empty()) cache::Start();
    const auto cleared = cache::ClearUnlocked(parsed, cacheDirectory);
    CacheClearResult result;
    result.filesRemoved = cleared.filesRemoved;
    result.bytesRemoved = cleared.bytesRemoved;
    result.skippedInUse = cleared.skippedInUse;
    result.skippedLocked = cleared.skippedLocked + cleared.skippedLegacy;
    result.lockingProcesses = cleared.lockingProcesses;
    return result;
}

} // namespace prism
