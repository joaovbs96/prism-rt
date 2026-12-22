// Process-wide compile sharing without a device
// (src/device/vulkan/shared_compiles.h): one compile per key across callers,
// results shared, a cancelled or throwing compile not reused, a waiter's
// cancel, distinct keys at once.
//   prism_shared_compiles_test
#include "device/vulkan/shared_compiles.h"

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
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

using prism::device::vulkan::SharedCompiles;

struct Result {
    bool ok = false;
    bool cancelled = false;
    int value = 0;
};

// A one-shot signal between the test's threads.
class Signal {
public:
    void set() { std::call_once(m_once, [this] { m_promise.set_value(); }); }
    // False if it is not set within a minute (a compile that never ran).
    bool wait() const { return m_future.wait_for(std::chrono::minutes(1)) == std::future_status::ready; }

private:
    std::once_flag m_once;
    std::promise<void> m_promise;
    std::shared_future<void> m_future = m_promise.get_future().share();
};

// The first caller's compile, held inside compile() until `release`: while it
// is held, its key stays running, so any later caller of the key waits for it.
template <class Make>
auto Held(Signal& entered, Signal& release, Make make)
{
    return [&entered, &release, make] {
        entered.set();
        check(release.wait(), "the held compile was released");
        return make();
    };
}

// Returns once a second caller waits for the held compile.
void WaitForWaiter(SharedCompiles<Result> const& compiles)
{
    const auto limit = std::chrono::steady_clock::now() + std::chrono::minutes(1);
    while (compiles.waiting() == 0 && std::chrono::steady_clock::now() < limit)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(compiles.waiting() == 1, "the second caller waits for the first one's compile");
}

void Sharing()
{
    auto usable = [](Result const& r) { return r.ok || !r.cancelled; };
    // Two callers, one key: one compile, both get its result.
    {
        SharedCompiles<Result> compiles;
        std::atomic<int> compiled{0};
        Signal entered, release;
        auto compileA = Held(entered, release, [&] {
            ++compiled;
            return Result{true, false, 42};
        });
        auto compileB = [&] {
            ++compiled;
            return Result{true, false, 42};
        };
        bool sharedA = false, sharedB = false;
        auto a = std::async(std::launch::async, [&] { return compiles.run("k", compileA, usable, nullptr, &sharedA); });
        check(entered.wait(), "the first caller compiles");
        auto b = std::async(std::launch::async, [&] { return compiles.run("k", compileB, usable, nullptr, &sharedB); });
        WaitForWaiter(compiles);
        release.set();
        const auto ra = a.get(), rb = b.get();
        check(compiled == 1, "one compile for two callers of a key (" + std::to_string(compiled.load()) + ")");
        check(ra && rb && ra->value == 42 && rb->value == 42, "both callers get the result");
        check(!sharedA && sharedB, "the second caller got the first one's result");
        check(compiles.running() == 0 && compiles.waiting() == 0, "no key left running");
        // Later: compiled again (the SPIR-V cache serves later callers, not this).
        (void)compiles.run("k", compileB, usable);
        check(compiled == 2, "a finished key compiles again when asked again");
    }
    // A cancelled compile is not reused: the waiter compiles itself.
    {
        SharedCompiles<Result> compiles;
        std::atomic<int> compiled{0};
        Signal entered, release;
        auto a = std::async(std::launch::async, [&] {
            return compiles.run("k", Held(entered, release, [&] {
                ++compiled;
                return Result{false, true, 0};
            }), usable);
        });
        check(entered.wait(), "the first caller compiles");
        bool shared = true;
        auto b = std::async(std::launch::async, [&] {
            return compiles.run("k", [&] {
                ++compiled;
                return Result{true, false, 7};
            }, usable, nullptr, &shared);
        });
        WaitForWaiter(compiles);
        release.set();
        const auto rb = b.get();
        (void)a.get();
        check(compiled == 2 && rb && rb->value == 7 && !shared, "a cancelled compile is compiled again by its waiter");
    }
    // A compile that throws: the waiter compiles itself.
    {
        SharedCompiles<Result> compiles;
        Signal entered, release;
        auto a = std::async(std::launch::async, [&] {
            try {
                (void)compiles.run("k", Held(entered, release, []() -> Result {
                    throw std::runtime_error("expected");
                }), usable);
            } catch (std::runtime_error const&) {
                return true;
            }
            return false;
        });
        check(entered.wait(), "the first caller compiles");
        auto b = std::async(std::launch::async, [&] {
            return compiles.run("k", [] { return Result{true, false, 9}; }, usable);
        });
        WaitForWaiter(compiles);
        release.set();
        const auto rb = b.get();
        check(a.get(), "a throwing compile throws to its caller");
        check(rb && rb->value == 9, "a throwing compile is compiled again by its waiter");
    }
    // A waiter cancelled while it waits returns nothing. The first compile is
    // held until the waiter has returned, so the waiter finds its key.
    {
        SharedCompiles<Result> compiles;
        std::atomic<bool> cancel{false};
        Signal entered, release;
        auto a = std::async(std::launch::async, [&] {
            return compiles.run("k", Held(entered, release, [] { return Result{true, false, 1}; }), usable);
        });
        check(entered.wait(), "the first caller compiles");
        auto b = std::async(std::launch::async, [&] { return compiles.run("k", [] { return Result{}; }, usable, &cancel); });
        cancel = true;
        check(!b.get(), "a cancelled waiter returns nothing");
        release.set();
        check(a.get().has_value(), "the compile itself finishes");
    }
    // Distinct keys compile at the same time: each compile waits inside
    // compile() for the other one to enter its own.
    {
        SharedCompiles<Result> compiles;
        Signal enteredA, enteredB;
        auto compile = [&](Signal& mine, Signal& other) {
            return [&] {
                mine.set();
                return Result{other.wait(), false, 0};
            };
        };
        auto a = std::async(std::launch::async, [&] { return compiles.run("a", compile(enteredA, enteredB), usable); });
        auto b = std::async(std::launch::async, [&] { return compiles.run("b", compile(enteredB, enteredA), usable); });
        const auto ra = a.get(), rb = b.get();
        check(ra && ra->ok && rb && rb->ok, "distinct keys compile at once");
    }
}

} // namespace

int main()
{
    Sharing();
    if (failures) return 1;
    std::cout << "shared compiles: all checks passed\n";
    return 0;
}
