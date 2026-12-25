#include "frame_timeline.h"

#include "utf8_path.h"

#include <array>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach/mach_time.h>
#else
#include <time.h>
#endif

namespace prism::frame_timeline {
namespace {

constexpr const char* kNames[] = {
    "camera", "stop", "preview", "pass", "trace", "readback", "filter", "denoise", "film", "publish",
    "tiles", "execute", "wait", "upload", "served", "input", "draw", "shown"};
static_assert(std::size(kNames) == size_t(Event::Count));

struct Entry {
    int64_t start, duration;
    uint64_t value;
    Labels labels;
    uint32_t error;
    Event event;
    bool card;
};

constexpr size_t kBlockEntries = 4096;
// Records kept in memory between two flushes, over all threads.
constexpr size_t kMaxBlocks = 512;

struct Block {
    std::array<Entry, kBlockEntries> entries;
    std::atomic<uint32_t> count{0};
    std::atomic<Block*> next{nullptr};
};

// One thread's records: that thread appends, Flush reads and frees full blocks.
struct Lane {
    uint32_t index = 0;
    Block* write = nullptr;             // the recording thread's
    Block* read = nullptr;              // Flush's, under the state's mutex
    uint32_t readCount = 0;
};

struct State {
    std::filesystem::path path;
    std::mutex mutex;                   // lanes, free lanes and the file
    std::vector<std::unique_ptr<Lane>> lanes;
    std::vector<Lane*> freeLanes;
    std::ofstream file;
    bool failed = false;
    uint64_t reportedLost = 0;
    std::atomic<size_t> blocks{0};
    std::atomic<uint64_t> lost{0};
    std::atomic<uint32_t> pictures{0};
};

void FlushAtExit();

// Leaked: other threads may still record while the process exits.
State* TimelineState()
{
    static State* const state = []() -> State* {
        const char* value = std::getenv("PRISM_FRAME_TIMELINE");
        if (!value || !*value) return nullptr;
        auto* created = new State;
        created->path = Utf8Path(value);
        std::atexit(FlushAtExit);
        return created;
    }();
    return state;
}

Block* NewBlock(State& state)
{
    if (state.blocks.fetch_add(1) >= kMaxBlocks) {
        state.blocks.fetch_sub(1);
        return nullptr;
    }
    return new Block;
}

thread_local Labels t_labels;
thread_local Lane* t_lane = nullptr;

// Hands the lane to a later thread, so short-lived threads do not add lanes.
struct LaneReturn {
    ~LaneReturn()
    {
        if (!t_lane) return;
        State& state = *TimelineState();
        std::lock_guard lock(state.mutex);
        state.freeLanes.push_back(t_lane);
        t_lane = nullptr;
    }
};

Lane* ThreadLane(State& state)
{
    if (t_lane) return t_lane;
    static thread_local LaneReturn returned;
    (void)returned;
    std::lock_guard lock(state.mutex);
    if (!state.freeLanes.empty()) {
        t_lane = state.freeLanes.back();
        state.freeLanes.pop_back();
        return t_lane;
    }
    auto lane = std::make_unique<Lane>();
    lane->index = uint32_t(state.lanes.size());
    lane->write = lane->read = NewBlock(state);
    if (!lane->write) return nullptr;
    t_lane = lane.get();
    state.lanes.push_back(std::move(lane));
    return t_lane;
}

void Append(Entry const& entry)
{
    State* state = TimelineState();
    if (!state) return;
    Lane* lane = ThreadLane(*state);
    if (!lane) {
        state->lost.fetch_add(1);
        return;
    }
    Block* block = lane->write;
    uint32_t count = block->count.load(std::memory_order_relaxed);
    if (count == kBlockEntries) {
        Block* next = NewBlock(*state);
        if (!next) {
            state->lost.fetch_add(1);
            return;
        }
        // Published after `write` moves on: Flush frees the full block.
        lane->write = next;
        block->next.store(next, std::memory_order_release);
        block = next;
        count = 0;
    }
    block->entries[count] = entry;
    block->count.store(count + 1, std::memory_order_release);
}

void WriteLane(State& state, Lane& lane)
{
    for (;;) {
        Block* block = lane.read;
        // Before the count: a block with a successor is full and complete.
        Block* next = block->next.load(std::memory_order_acquire);
        const uint32_t count = block->count.load(std::memory_order_acquire);
        for (; lane.readCount < count; ++lane.readCount) {
            Entry const& e = block->entries[lane.readCount];
            char line[160];
            const int length = std::snprintf(line, sizeof(line),
                "%s,%" PRId64 ",%" PRId64 ",%" PRIu64 ",%u,%u,%u,%u,%d\n", kNames[size_t(e.event)], e.start,
                e.duration, e.value, e.labels.picture, e.labels.view, e.error, lane.index, int(e.card));
            state.file.write(line, length);
        }
        if (!next) return;
        lane.read = next;
        lane.readCount = 0;
        delete block;
        state.blocks.fetch_sub(1);
    }
}

void FlushLocked(State& state)
{
    if (state.failed) return;
    if (!state.file.is_open()) {
        state.file.open(state.path, std::ios::binary | std::ios::trunc);
        if (!state.file) {
            state.failed = true;
            std::fprintf(stderr, "PRISM_FRAME_TIMELINE: cannot write %s\n", Utf8(state.path).c_str());
            return;
        }
        state.file << "# prism frame timeline 1, nanoseconds\n"
                      "event,start,duration,value,picture,view,error,thread,card\n";
    }
    for (auto const& lane : state.lanes) WriteLane(state, *lane);
    if (const uint64_t lost = state.lost.load(); lost != state.reportedLost) {
        state.file << "lost,0,0," + std::to_string(lost - state.reportedLost) + ",0,0,0,0,0\n";
        state.reportedLost = lost;
    }
    state.file.flush();
}

// Windows has ended the other threads by now, perhaps one that held the mutex.
void FlushAtExit()
{
    State& state = *TimelineState();
    std::unique_lock lock(state.mutex, std::try_to_lock);
    if (!lock) std::fputs("PRISM_FRAME_TIMELINE: the last records are not in the file\n", stderr);
    else if (!state.lanes.empty() || state.lost.load()) FlushLocked(state);
}

} // namespace

bool Enabled() { return TimelineState() != nullptr; }

int64_t Now()
{
#if defined(_WIN32)
    LARGE_INTEGER ticks;
    QueryPerformanceCounter(&ticks);
    return FromTicks(uint64_t(ticks.QuadPart));
#elif defined(__APPLE__)
    return FromTicks(mach_absolute_time());
#else
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return int64_t(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
#endif
}

int64_t FromTicks(uint64_t ticks)
{
    // Whole parts first: the product of all ticks would not fit.
#if defined(_WIN32)
    static const uint64_t frequency = [] {
        LARGE_INTEGER value;
        QueryPerformanceFrequency(&value);
        return uint64_t(value.QuadPart);
    }();
    constexpr uint64_t kSecond = 1'000'000'000;
    return int64_t(ticks / frequency * kSecond + ticks % frequency * kSecond / frequency);
#elif defined(__APPLE__)
    static const mach_timebase_info_data_t base = [] {
        mach_timebase_info_data_t value;
        mach_timebase_info(&value);
        return value;
    }();
    return int64_t(ticks / base.denom * base.numer + ticks % base.denom * base.numer / base.denom);
#else
    return int64_t(ticks);
#endif
}

uint32_t NewPicture()
{
    State* state = TimelineState();
    return state ? state->pictures.fetch_add(1) + 1 : 0;
}

Labels Current() { return t_labels; }
void SetCurrent(Labels labels) { t_labels = labels; }

void Record(Event event, int64_t start, int64_t end, uint64_t value)
{
    Record(event, start, end, value, t_labels);
}

void Record(Event event, int64_t start, int64_t end, uint64_t value, Labels labels)
{
    Append({start, end - start, value, labels, 0, event, false});
}

void RecordCard(Event event, int64_t start, int64_t duration, int64_t error)
{
    const auto bounded = uint32_t(error < 0 ? 0 : error > UINT32_MAX ? UINT32_MAX : error);
    Append({start, duration, 0, t_labels, bounded, event, true});
}

void Flush()
{
    State* state = TimelineState();
    if (!state) return;
    std::lock_guard lock(state->mutex);
    FlushLocked(*state);
}

} // namespace prism::frame_timeline
