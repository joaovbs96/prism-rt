#pragma once

// One compile per key at a time in the whole process. Each Vulkan device keeps
// its own shaders (MaterialCallShaders: pipeline libraries belong to their
// VkDevice), so two devices of one process (two sessions, a device that
// compiles callables ahead of a scene it never renders) each ran DXC on the
// same source when it was not yet in the SPIR-V cache. A second caller of a
// key now waits for the first one's result instead. Header-only, so it is
// tested without a device (tests/unit/devices/shared_compiles_test.cpp).

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace prism::device::vulkan {

template <class Result>
class SharedCompiles {
public:
    // Runs `compile()` for `key`, unless another caller is compiling it: then
    // waits for that result and returns it if `reusable(result)` (else
    // compiles itself, for instance when the other compile was cancelled).
    // `cancel` set while waiting: returns nothing. `*shared` (optional): the
    // result came from another caller.
    template <class Compile, class Reusable>
    std::optional<Result> run(std::string const& key, Compile&& compile, Reusable&& reusable,
                              std::atomic<bool> const* cancel = nullptr, bool* shared = nullptr)
    {
        if (shared) *shared = false;
        for (;;) {
            std::promise<Result> promise;
            std::shared_future<Result> earlier;
            {
                std::lock_guard lock(m_mutex);
                if (auto found = m_running.find(key); found != m_running.end()) earlier = found->second;
                else m_running.emplace(key, promise.get_future().share());
            }
            if (earlier.valid()) {
                ++m_waiting;
                bool cancelled = false;
                while (!cancelled && earlier.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready)
                    cancelled = cancel && cancel->load();
                --m_waiting;
                if (cancelled) return std::nullopt;
                std::optional<Result> result;
                try {
                    result = earlier.get();
                } catch (...) {
                    // Its compile threw: this caller compiles.
                }
                if (result && reusable(*result)) {
                    if (shared) *shared = true;
                    return result;
                }
                continue; // its entry is gone: this caller compiles (or waits for the next one)
            }
            // The entry goes once the result is set, also when compile() throws.
            struct Finish {
                SharedCompiles& owner;
                std::string const& key;
                std::promise<Result>& promise;
                bool set = false;
                ~Finish()
                {
                    {
                        std::lock_guard lock(owner.m_mutex);
                        owner.m_running.erase(key);
                    }
                    if (!set) promise.set_exception(std::make_exception_ptr(std::runtime_error("compile failed")));
                }
            } finish{*this, key, promise};
            Result result = compile();
            // Erased first: a waiter that finds the result unusable must not find it again.
            {
                std::lock_guard lock(m_mutex);
                m_running.erase(key);
            }
            promise.set_value(result);
            finish.set = true;
            return result;
        }
    }

    // Keys being compiled (for tests).
    size_t running() const
    {
        std::lock_guard lock(m_mutex);
        return m_running.size();
    }

    // Callers waiting for another one's compile (for tests).
    size_t waiting() const { return m_waiting; }

private:
    std::atomic<size_t> m_waiting{0};
    mutable std::mutex m_mutex;
    std::unordered_map<std::string, std::shared_future<Result>> m_running;
};

} // namespace prism::device::vulkan
