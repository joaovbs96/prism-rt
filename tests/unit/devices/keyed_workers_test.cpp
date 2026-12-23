// KeyedWorkers (device/keyed_workers.h), the light AOV variant's SPIR-V
// compiles of the Vulkan device: a start for a key whose worker is listed
// while a finished worker of another key waits to be joined joins that one
// and starts nothing (it once returned holding the finished thread, and its
// destruction terminated the process); starts, joins by key and in full.
#include "device/keyed_workers.h"

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <string>
#include <thread>

namespace {
int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}
} // namespace

int main()
{
    using prism::device::KeyedWorkers;
    {
        KeyedWorkers<int> workers;
        // Key 1 finishes after key 2 started, so it is still listed (ahead of key 2) when
        // key 2 starts again.
        std::promise<void> releaseFirst, releaseSecond;
        std::shared_future<void> first = releaseFirst.get_future().share();
        std::shared_future<void> second = releaseSecond.get_future().share();
        check(workers.Start(1, [first] { first.wait(); }), "a first worker starts");
        check(workers.Start(2, [second] { second.wait(); }), "a worker of another key starts");
        releaseFirst.set_value();
        // Until key 1's worker has returned, however late its thread runs.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (workers.Finished() < 1 && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        check(workers.Finished() == 1, "the released worker finishes");
        // Key 2 is listed (running) and key 1 finished: nothing starts, key 1 is joined.
        check(!workers.Start(2, [] {}), "a second worker of a listed key starts");
        check(workers.Listed() == 1, "the finished worker was not joined: " + std::to_string(workers.Listed()));
        releaseSecond.set_value();
        const int two = 2;
        workers.Join(&two);
        check(workers.Listed() == 0, "a join by key leaves its worker listed");
        check(workers.Start(2, [] {}), "a key starts again after its join");
        workers.Join(nullptr);
        check(workers.Listed() == 0, "a full join leaves workers listed");
    }
    {
        // The destructor joins running workers.
        std::atomic<int> ran{0};
        {
            KeyedWorkers<int> workers;
            for (int key = 0; key < 4; ++key)
                workers.Start(key, [&] {
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    ++ran;
                });
        }
        check(ran.load() == 4, "the destructor did not wait for its workers");
    }
    if (failures) return 1;
    std::cout << "keyed workers: ok\n";
    return 0;
}
