#include "disk_guard.h"

#include "store.h"
#include "trim_engine.h"

#include "core/utf8_path.h"
#include "renderer/runtime.h"

#include <algorithm>
#include <iostream>
#include <map>
#include <mutex>
#include <system_error>
#include <utility>

namespace prism::cache {

namespace {

constexpr uint64_t kGiB = uint64_t(1) << 30;

// What a volume's writers have in flight and what the last free-space reading
// said. Keyed by the store, so a cache root and a shader root on different
// volumes do not share a tally.
struct Volume {
    uint64_t reserved = 0;      // bytes of tickets not yet written
    uint64_t writtenSince = 0;  // bytes written since the reading
    uint64_t free = 0;
    std::chrono::steady_clock::time_point readAt;
    bool valid = false;
    bool optionalStopped = false;
    // After an eviction that freed less than asked: no new eviction until
    // then, unless the free space rose by kFloorHysteresis since `noEvictFree`
    // or a required write would fail.
    std::chrono::steady_clock::time_point noEvictUntil;
    uint64_t noEvictFree = 0;
    bool noEvictExhausted = false;
};

// How long a volume counts as having nothing left to evict, after an
// eviction found nothing more (exhausted) or was cut short.
constexpr auto kNothingEvictable = std::chrono::seconds(30);
constexpr auto kEvictionCutShort = std::chrono::seconds(2);

struct State {
    // Guards the tables; never held while files are removed.
    std::mutex mutex;
    // One floor eviction at a time; writers that need space wait for it,
    // writers that do not never do.
    std::mutex evictMutex;
    std::map<std::string, Volume> volumes;
    FreeSpaceProvider provider;
    std::function<uint64_t(std::filesystem::path const&, uint64_t)> evictor;
    std::optional<PolicySettings> policyOverride;
    PolicySettings policy;
    std::chrono::steady_clock::time_point policyAt;
    bool policyValid = false;
    uint64_t policyRevision = 0;
    uint64_t sceneWritten = 0;
    bool floorWarned = false;
    bool capWarned = false;
};

// Never destroyed: a writer thread may still hold a ticket at process exit.
State& Guard()
{
    static State* state = new State;
    return *state;
}

// The store holding `path`: only stores the store layer knows (the runtime's
// two and those opened with OpenSession), never a folder found by its name.
std::filesystem::path StoreOfPath(std::filesystem::path const& path)
{
    return StoreContaining(path);
}

uint64_t SystemFreeSpace(std::filesystem::path const& path)
{
    std::error_code ec;
    for (auto probe = path; !probe.empty(); probe = probe.parent_path()) {
        const auto info = std::filesystem::space(probe, ec);
        if (!ec) return info.available;
        if (probe == probe.parent_path()) break;
    }
    return UINT64_MAX;  // unreadable: do not hold writes back
}

// Free bytes on the volume; the file system is asked at most once per
// kFreeSpaceRefresh (an injected provider every time: it is cheap).
uint64_t ReadFree(State& state, Volume& volume, std::filesystem::path const& store, bool force)
{
    const auto now = std::chrono::steady_clock::now();
    if (state.provider) {
        volume.free = state.provider(store);
        volume.writtenSince = 0;
        volume.valid = true;
    } else if (force || !volume.valid || now - volume.readAt >= kFreeSpaceRefresh) {
        volume.free = SystemFreeSpace(store);
        volume.writtenSince = 0;
        volume.readAt = now;
        volume.valid = true;
    }
    return volume.free;
}

// Free space less what is in flight and written since the reading.
uint64_t Available(Volume const& volume)
{
    const uint64_t used = volume.reserved + volume.writtenSince;
    return volume.free > used ? volume.free - used : 0;
}

PolicySettings Policy(State& state)
{
    if (state.policyOverride) return *state.policyOverride;
    const auto now = std::chrono::steady_clock::now();
    // A host that sets the policy after its renderer exists (Runtime::
    // SetCachePolicy) bumps the revision: resolve again at once.
    const uint64_t revision = Runtime::Instance().cachePolicyRevision();
    if (!state.policyValid || revision != state.policyRevision || now - state.policyAt >= kFreeSpaceRefresh) {
        state.policy = CurrentPolicy();
        state.policyAt = now;
        state.policyRevision = revision;
        state.policyValid = true;
    }
    return state.policy;
}

} // namespace

WriteTicket::WriteTicket(WriteTicket&& other) noexcept
    : m_verdict(other.m_verdict), m_reserved(std::exchange(other.m_reserved, 0)),
      m_volume(std::move(other.m_volume)), m_countsToCap(other.m_countsToCap)
{
}

WriteTicket& WriteTicket::operator=(WriteTicket&& other) noexcept
{
    if (this != &other) {
        release();
        m_verdict = other.m_verdict;
        m_reserved = std::exchange(other.m_reserved, 0);
        m_volume = std::move(other.m_volume);
        m_countsToCap = other.m_countsToCap;
    }
    return *this;
}

WriteTicket::~WriteTicket()
{
    release();
}

void WriteTicket::release() noexcept
{
    if (m_reserved == 0 || m_volume.empty()) return;
    State& state = Guard();
    std::lock_guard lock(state.mutex);
    const auto found = state.volumes.find(m_volume);
    if (found != state.volumes.end())
        found->second.reserved -= std::min(found->second.reserved, m_reserved);
    m_reserved = 0;
}

void WriteTicket::Written(uint64_t bytes)
{
    if (!write()) return;
    State& state = Guard();
    std::lock_guard lock(state.mutex);
    if (m_countsToCap) state.sceneWritten += bytes;
    const auto found = state.volumes.find(m_volume);
    if (found == state.volumes.end()) return;
    // The bytes now count in the free space itself, as read from here on.
    const uint64_t moved = std::min(bytes, m_reserved);
    found->second.reserved -= std::min(found->second.reserved, moved);
    m_reserved -= moved;
    found->second.writtenSince += bytes;
}

WriteTicket BeginWrite(std::filesystem::path const& destination, uint64_t bytes, WriteClass cls)
{
    const auto store = StoreOfPath(destination);
    if (store.empty()) return WriteTicket(WriteVerdict::Persistent, 0);

    State& state = Guard();
    std::unique_lock lock(state.mutex);
    const PolicySettings policy = Policy(state);
    std::error_code ec;
    const auto relative = destination.lexically_relative(store);
    const EntryInfo info = Classify(relative);
    const Pool pool = info.cls == EntryClass::Entry ? info.pool : Pool::Scene;

    // The session cap: scene-pool writes beyond it stay for this session only.
    auto verdict = WriteVerdict::Persistent;
    if (policy.sessionCapBytes > 0 && state.sceneWritten >= policy.sessionCapBytes) {
        if (!state.capWarned) {
            state.capWarned = true;
            std::cerr << "PrismRT: this session has written its cache limit ("
                      << policy.sessionCapBytes / double(kGiB) << " GiB, " << kSessionCapSetting.cli
                      << "); further scene cache files are removed when it ends\n";
        }
        if (pool == Pool::Scene) {
            if (info.gpuCopy) return WriteTicket(WriteVerdict::Skip, 0);
            verdict = WriteVerdict::SessionScoped;
        } else if (cls == WriteClass::Optional) {
            return WriteTicket(WriteVerdict::Skip, 0);
        }
    }

    // The floor: the free space must stay above it after this write.
    const std::string key = Utf8Generic(store);
    // std::map nodes stay put: the reference survives unlocking.
    Volume& volume = state.volumes[key];
    if (policy.minFreeBytes > 0) {
        ReadFree(state, volume, store, false);
        if (volume.optionalStopped && cls == WriteClass::Optional) {
            if (Available(volume) < policy.minFreeBytes + kFloorHysteresis) return WriteTicket(WriteVerdict::Skip, 0);
            volume.optionalStopped = false;
        }
        if (Available(volume) < policy.minFreeBytes + bytes) {
            const auto now = std::chrono::steady_clock::now();
            const bool wouldFail =
                cls == WriteClass::Required && Available(volume) < policy.hardMinFreeBytes + bytes;
            const bool remembered = now < volume.noEvictUntil && volume.free < volume.noEvictFree + kFloorHysteresis;
            uint64_t freed = 0;
            bool exhausted = volume.noEvictExhausted;
            if (!remembered || wouldFail) {
                const auto evictor = state.evictor;
                // Removing files can take seconds: other writers go on.
                lock.unlock();
                bool needed = true;
                {
                    std::lock_guard evicting(state.evictMutex);
                    {
                        // Another writer may have freed the space meanwhile.
                        std::lock_guard again(state.mutex);
                        ReadFree(state, volume, store, true);
                        needed = Available(volume) < policy.minFreeBytes + bytes;
                    }
                    if (needed) {
                        if (evictor) {
                            freed = evictor(destination, bytes);
                            exhausted = freed < bytes;
                        } else {
                            freed = EvictForSpace(destination, bytes, &exhausted);
                        }
                    }
                }
                lock.lock();
                ReadFree(state, volume, store, true);
                if (!needed) freed = bytes;
                if (freed < bytes) {
                    volume.noEvictUntil = std::chrono::steady_clock::now() +
                                          (exhausted ? kNothingEvictable : kEvictionCutShort);
                    volume.noEvictFree = volume.free;
                    volume.noEvictExhausted = exhausted;
                } else {
                    volume.noEvictUntil = {};
                }
            }
            if (freed < bytes) {
                // Nothing unlocked is left to remove (or the eviction was cut
                // short: then quietly).
                if (exhausted && !state.floorWarned) {
                    state.floorWarned = true;
                    std::cerr << "PrismRT: free disk space is below the cache floor ("
                              << policy.minFreeBytes / double(kGiB) << " GiB, " << kMinFreeSetting.cli
                              << ") and no cache file can be removed; optional cache files are not written\n";
                }
                if (cls == WriteClass::Optional) {
                    volume.optionalStopped = true;
                    return WriteTicket(WriteVerdict::Skip, 0);
                }
                if (Available(volume) < policy.hardMinFreeBytes + bytes) return WriteTicket(WriteVerdict::Fail, 0);
            }
        }
    }
    volume.reserved += bytes;
    return WriteTicket(verdict, bytes, key, pool == Pool::Scene);
}

WriteTicket BeginListedWrite(std::filesystem::path const& destination, uint64_t bytes, WriteClass cls)
{
    WriteTicket ticket = BeginWrite(destination, bytes, cls);
    if (ticket.write())
        Use(destination, ticket.verdict() == WriteVerdict::SessionScoped ? Scope::Session : Scope::Persistent);
    return ticket;
}

namespace testing {

void SetFreeSpaceProvider(FreeSpaceProvider provider)
{
    State& state = Guard();
    std::lock_guard lock(state.mutex);
    state.provider = std::move(provider);
    for (auto& entry : state.volumes) entry.second.valid = false;
}

void ResetDiskGuard()
{
    State& state = Guard();
    std::lock_guard lock(state.mutex);
    state.volumes.clear();
    state.policyValid = false;
    state.sceneWritten = 0;
    state.floorWarned = false;
    state.capWarned = false;
}

void SetPolicy(std::optional<PolicySettings> policy)
{
    State& state = Guard();
    std::lock_guard lock(state.mutex);
    state.policyOverride = std::move(policy);
}

void SetEvictor(std::function<uint64_t(std::filesystem::path const&, uint64_t)> evictor)
{
    State& state = Guard();
    std::lock_guard lock(state.mutex);
    state.evictor = std::move(evictor);
}

} // namespace testing

} // namespace prism::cache
