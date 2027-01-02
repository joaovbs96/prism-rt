#pragma once

#include <tbb/global_control.h>
#include <tbb/parallel_for.h>
#include <tbb/partitioner.h>
#include <tbb/task_arena.h>
#include <tbb/task_group.h>

#include <atomic>
#include <chrono>
#include <thread>

// A thread that waits in a parallel loop while other tasks of its arena are queued. TBB gives
// it one of them, unless the loop runs isolated (tbb::this_task_arena::isolate).
class WaitingLoop {
public:
    // The loop: its caller ends first and waits for the thread that joined it.
    void wait()
    {
        const auto caller = std::this_thread::get_id();
        tbb::parallel_for(0, 2, [&](int) {
            const bool other = std::this_thread::get_id() != caller;
            if (other) m_joined = true;
            until(m_queued);
            if (other) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }, tbb::simple_partitioner());
    }

    // Runs work(0), which must call wait(), and queues work(1) to work(count - 1) meanwhile.
    // False: no thread joined the loop, so nothing was tested.
    template <typename Work>
    bool run(int count, Work const &work)
    {
        const tbb::global_control threads(tbb::global_control::max_allowed_parallelism, 3);
        tbb::task_arena(3).execute([&] {
            tbb::task_group tasks;
            tasks.run([&] { work(0); });
            until(m_joined);
            for (int i = 1; i < count; ++i) tasks.run([&, i] { work(i); });
            m_queued = true;
            // The waiting thread comes first.
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            tasks.wait();
        });
        return m_joined;
    }

private:
    static void until(std::atomic<bool> const &flag)
    {
        for (int i = 0; i < 5000 && !flag; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::atomic<bool> m_joined{false}, m_queued{false};
};
