#pragma once

// Background work keyed by what it is for: at most one listed worker per key.
// A finished worker is joined when the next one starts; Join joins those of a
// key (or all), and the destructor joins the rest. The exit of a host waits
// for running workers (core/exit_guard.h).

#include "core/exit_guard.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace prism::device {

template <class Key>
class KeyedWorkers {
public:
    KeyedWorkers() = default;
    KeyedWorkers(KeyedWorkers const&) = delete;
    KeyedWorkers& operator=(KeyedWorkers const&) = delete;
    ~KeyedWorkers() { Join(nullptr); }

    // Runs `work` on a thread of its own unless a worker for `key` is listed
    // (running, or finished and not yet joined): false then.
    bool Start(Key const& key, std::function<void()> work)
    {
        std::vector<std::thread> finished;
        bool started = false;
        {
            std::lock_guard lock(m_mutex);
            bool listed = false;
            for (auto it = m_workers.begin(); it != m_workers.end();) {
                if (it->key == key) {
                    listed = true;
                    ++it;
                } else if (it->done->load()) {
                    finished.push_back(std::move(it->thread));
                    it = m_workers.erase(it);
                } else {
                    ++it;
                }
            }
            if (!listed) {
                auto done = std::make_shared<std::atomic<bool>>(false);
                m_workers.push_back({key, done, std::thread([work = std::move(work), done,
                                                             exitWork = exit_guard::Work(exit_guard::Hosted())]() mutable {
                                         const exit_guard::Work running = std::move(exitWork);
                                         struct Done {
                                             std::atomic<bool>& flag;
                                             ~Done() { flag.store(true); }
                                         } mark{*done};
                                         work();
                                     })});
                started = true;
            }
        }
        // Joined outside the lock, whether or not a worker started.
        for (auto& thread : finished) thread.join();
        return started;
    }

    // Joins the workers of `key`, or every worker with null.
    void Join(Key const* key)
    {
        std::vector<std::thread> threads;
        {
            std::lock_guard lock(m_mutex);
            for (auto it = m_workers.begin(); it != m_workers.end();) {
                if (!key || it->key == *key) {
                    threads.push_back(std::move(it->thread));
                    it = m_workers.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto& thread : threads) thread.join();
    }

    size_t Listed() const
    {
        std::lock_guard lock(m_mutex);
        return m_workers.size();
    }

    // The listed workers whose work has returned (joined by the next Start).
    size_t Finished() const
    {
        std::lock_guard lock(m_mutex);
        size_t finished = 0;
        for (Worker const& worker : m_workers) finished += worker.done->load() ? 1 : 0;
        return finished;
    }

private:
    struct Worker {
        Key key;
        std::shared_ptr<std::atomic<bool>> done;
        std::thread thread;
    };
    mutable std::mutex m_mutex;
    std::vector<Worker> m_workers;
};

} // namespace prism::device
