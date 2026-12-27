// A process that records the frame timeline (frame_timeline.py starts it and reads the file).
//   prism_frame_timeline_test off|threads|exit|overflow|unwritable
#include "core/frame_timeline.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iostream>
#include <latch>
#include <string_view>
#include <thread>
#include <vector>

namespace timeline = prism::frame_timeline;
using timeline::Event;

namespace {
constexpr int kThreads = 6;
constexpr uint64_t kRecords = 20000;

// Every record of a thread: a pass of its own picture and view, numbered by its value.
void RecordInOrder(uint32_t view, std::latch& together)
{
    const timeline::LabelScope labels({0, view});
    const timeline::PictureScope picture;
    { const timeline::Scope span(Event::Pass, 0); }
    together.arrive_and_wait();
    for (uint64_t i = 1; i < kRecords; ++i) const timeline::Scope span(Event::Pass, i);
}

void Threads()
{
    std::atomic<bool> stop{false};
    std::thread flushes([&] {
        while (!stop) timeline::Flush();
    });
    std::vector<std::thread> threads;
    std::latch together(kThreads);
    for (int t = 0; t < kThreads; ++t) threads.emplace_back(RecordInOrder, uint32_t(t + 1), std::ref(together));
    for (std::thread& thread : threads) thread.join();
    stop = true;
    flushes.join();
    // Threads that end hand their storage on.
    for (uint64_t i = 0; i < 100; ++i)
        std::thread([i] { timeline::Mark(Event::Input, i, {}); }).join();
    // Labels nest and a cancelled stage leaves no record.
    {
        const timeline::LabelScope outer({7, 70});
        {
            const timeline::LabelScope inner({8, 80});
            timeline::Mark(Event::Camera, timeline::Pixels(4096, 2160), timeline::Current());
        }
        timeline::Mark(Event::Camera, 0, timeline::Current());
        timeline::Scope cancelled(Event::Tiles, 1);
        cancelled.Cancel();
    }
    timeline::RecordCard(Event::Trace, 5'000, 300, int64_t(1) << 40);
    timeline::Flush();
}
} // namespace

int main(int argc, char** argv)
{
    const std::string_view mode = argc > 1 ? argv[1] : "";
    if (mode == "off") {
        const int64_t before = timeline::Now();
        std::latch alone(1);
        RecordInOrder(1, alone);
        timeline::Flush();
        const timeline::Labels labels = timeline::Current();
        const bool ok = !timeline::Enabled() && timeline::NewPicture() == 0 && !labels.picture && !labels.view &&
            timeline::Now() > before;
        std::cout << (ok ? "off\n" : "the recorder is on or changed something\n");
        return ok ? 0 : 1;
    }
    std::cout << timeline::Now() << '\n';
    if (mode == "threads") Threads();
    if (mode == "exit") {
        // The records of a thread that still runs at the exit, without a flush.
        std::atomic<uint64_t> recorded{0};
        std::thread([&recorded] {
            for (uint64_t i = 0;; ++i) {
                timeline::Mark(Event::Input, i, {});
                recorded = i + 1;
                if (i >= kRecords) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }).detach();
        while (recorded <= kRecords) std::this_thread::yield();
        timeline::Mark(Event::Shown, 1, {});
        std::exit(7);
    }
    if (mode == "overflow")
        for (uint64_t i = 0; i < 2'200'000; ++i) timeline::Mark(Event::Input, i, {});
    if (mode == "unwritable") {
        timeline::Mark(Event::Input, 0, {});
        timeline::Flush();
        timeline::Mark(Event::Input, 1, {});
    }
    std::cout << timeline::Now() << '\n';
    return 0;
}
