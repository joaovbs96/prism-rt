// The state of the persistent caches (PrismRT --cache-info,
// prismrt.cache_info(), prism::GetCacheInfo).
#include "cache.h"

#include "policy.h"
#include "store.h"
#include "usage_index.h"

#include "core/utf8_path.h"
#include "prism/options.h"
#include "renderer/runtime.h"

#include <algorithm>
#include <chrono>
#include <set>
#include <system_error>
#include <unordered_set>

namespace prism {

namespace {

int64_t UnixSeconds(std::filesystem::file_time_type time)
{
    using namespace std::chrono;
    const auto system = system_clock::now() + (time - std::filesystem::file_time_type::clock::now());
    return duration_cast<seconds>(system.time_since_epoch()).count();
}

// The files of one store, per pool, and what running sessions hold of them.
void ScanStore(std::filesystem::path const& store, CacheInfo* info)
{
    std::error_code ec;
    if (!std::filesystem::is_directory(store, ec)) return;
    std::unordered_set<std::string> locked;
    for (auto const& manifest : cache::ListManifests(store, true)) {
        if (!manifest.live) continue;
        for (auto const& entry : manifest.used) locked.insert(entry);
        for (auto const& entry : manifest.sessionScoped) locked.insert(entry);
        CacheSessionInfo session;
        session.processId = manifest.processId;
        session.startedSeconds = manifest.startedSeconds;
        session.store = store;
        info->sessions.push_back(std::move(session));
    }
    cache::UsageIndex index;
    cache::ReadUsageIndex(store, &index);
    for (std::filesystem::recursive_directory_iterator it(store, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entryError;
        if (!it->is_regular_file(entryError)) continue;
        const auto relative = std::filesystem::relative(it->path(), store, entryError);
        if (entryError) continue;
        const cache::EntryInfo entry = cache::Classify(relative);
        if (entry.cls != cache::EntryClass::Entry) continue;
        CachePoolInfo& pool = info->pools[size_t(entry.pool)];
        const uint64_t bytes = cache::CountedBytes(entry, it->path(), it->file_size(entryError));
        ++pool.files;
        pool.bytes += bytes;
        const std::string generic = Utf8Generic(relative);
        if (locked.contains(generic)) pool.lockedBytes += bytes;
        int64_t use = UnixSeconds(it->last_write_time(entryError));
        if (const auto stamp = index.lastUse.find(generic); stamp != index.lastUse.end() && !entry.fingerprint)
            use = std::max(use, stamp->second);
        if (pool.oldestUseSeconds == 0 || use < pool.oldestUseSeconds) pool.oldestUseSeconds = use;
    }
}

} // namespace

CacheInfo GetCacheInfo(std::filesystem::path const& cacheDirectory)
{
    CacheInfo info;
    info.cacheRoot = cacheDirectory.empty() ? cache::PersistentRoot() : cacheDirectory;
    info.shaderRoot = cacheDirectory.empty() ? cache::PersistentShaderRoot() : cacheDirectory;
    info.pools.resize(cache::kPoolCount);

    const cache::PolicySettings policy = cache::ResolvePolicy(Runtime::Instance().settings().limits,
                                                              cache::VolumeTotalBytes(info.cacheRoot));
    for (size_t pool = 0; pool < cache::kPoolCount; ++pool) {
        info.pools[pool].name = cache::PoolName(cache::Pool(pool));
        info.pools[pool].budgetBytes = policy.budgetBytes[pool];
        info.pools[pool].maxAgeDays = policy.maxAgeDays[pool];
    }
    info.minFreeBytes = policy.minFreeBytes;

    std::error_code ec;
    std::filesystem::path probe = info.cacheRoot;
    while (!probe.empty() && !std::filesystem::exists(probe, ec)) {
        const auto parent = probe.parent_path();
        if (parent == probe) break;
        probe = parent;
    }
    const auto space = std::filesystem::space(probe, ec);
    if (!ec && space.available != static_cast<std::uintmax_t>(-1)) info.freeBytes = space.available;

    std::set<std::filesystem::path> seen;
    for (auto const& base : {info.cacheRoot, info.shaderRoot}) {
        std::error_code canonicalError;
        auto canonical = std::filesystem::weakly_canonical(base, canonicalError);
        if (canonicalError) canonical = base;
        if (!seen.insert(canonical).second) continue;
        ScanStore(cache::StoreOf(base), &info);
        for (auto const& path : cache::LegacyEntries(base)) {
            std::error_code sizeError;
            const auto bytes = std::filesystem::file_size(path, sizeError);
            if (!sizeError) info.legacyBytes += bytes;
        }
    }
    std::sort(info.sessions.begin(), info.sessions.end(), [](CacheSessionInfo const& a, CacheSessionInfo const& b) {
        return a.processId != b.processId ? a.processId < b.processId : a.store < b.store;
    });
    return info;
}

} // namespace prism
