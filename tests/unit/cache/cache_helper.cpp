// A second PrismRT process for the cache tests (prism_cache_store_test, the
// cache concurrency test): opens a session manifest in a store, lists
// entries in it, then waits until it is told to end or is killed.
//
//   prism_cache_helper <store> <ready file> <stop file> [options] [entry...]
//
// Each entry is a path relative to the store, listed with cache::Use. Once
// they are listed the helper writes "<session id> <process id>\n" to the
// ready file (through a temporary name, so a reader never sees half of it),
// then waits for the stop file to exist (at most two minutes). Exit code 0,
// or 2 when the manifest could not be made. Options:
//   --release              end the session (cache::ReleaseSessions) before
//                          exiting
//   --write <go file> <count> <bytes>
//                          after the ready file, wait for <go file>, write
//                          <count> new entries of <bytes> each through the
//                          disk guard with the free space held at the floor
//                          (so every write first evicts unlocked files of the
//                          store), then create <ready file>.written
//   --start-trim <go file> <budget MiB>
//                          after the ready file, wait for <go file>, run one
//                          start trim of the store with that scene budget and
//                          write "ran" or "skipped" and the trim's time in ms
//                          to <ready file>.trim
#include "cache/cache.h"
#include "cache/disk_guard.h"
#include "cache/policy.h"
#include "cache/store.h"
#include "cache/trim_engine.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

int main(int argc, char** argv)
{
    if (argc < 4) {
        std::cerr << "usage: prism_cache_helper <store> <ready file> <stop file> [options] [entry...]\n";
        return 1;
    }
    const fs::path store = fs::absolute(argv[1]);
    const fs::path ready = argv[2];
    const fs::path stop = argv[3];
    bool release = false;
    uint64_t writeCount = 0, writeBytes = 0;
    fs::path writeGo;
    fs::path startTrimGo;
    uint64_t startTrimBudgetMiB = 0;
    std::vector<fs::path> entries;
    for (int i = 4; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--release") release = true;
        else if (argument == "--write" && i + 3 < argc) {
            writeGo = argv[++i];
            writeCount = std::stoull(argv[++i]);
            writeBytes = std::stoull(argv[++i]);
        } else if (argument == "--start-trim" && i + 2 < argc) {
            startTrimGo = argv[++i];
            startTrimBudgetMiB = std::stoull(argv[++i]);
        } else {
            entries.push_back(store / fs::path(argument));
        }
    }
    if (!prism::cache::OpenSession(store)) {
        std::cerr << "prism_cache_helper: cannot open a session in " << store.string() << '\n';
        return 2;
    }
    prism::cache::Use(entries);
    {
        const fs::path partial = ready.string() + ".partial";
        std::ofstream(partial, std::ios::trunc) << prism::cache::SessionId() << ' ' << prism::cache::CurrentProcessId()
                                                 << '\n';
        std::error_code ec;
        fs::rename(partial, ready, ec);
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
    if (!writeGo.empty()) {
        while (!fs::exists(writeGo) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (writeCount > 0) {
            // The free space sits exactly at the floor: each write must first
            // remove its size of unlocked files (trim_engine.h EvictForSpace).
            constexpr uint64_t kFloor = uint64_t(1) << 30;
            prism::cache::PolicySettings policy;
            policy.minFreeBytes = kFloor;
            policy.hardMinFreeBytes = 0;
            prism::cache::testing::SetPolicy(policy);
            prism::cache::testing::SetFreeSpaceProvider([](fs::path const&) -> uint64_t { return kFloor; });
            const std::string block(writeBytes, 'w');
            for (uint64_t i = 0; i < writeCount; ++i) {
                const fs::path path = store / ("N_" + prism::cache::SessionId() + "_" + std::to_string(i) + ".tx.exr");
                auto ticket = prism::cache::BeginListedWrite(path, writeBytes, prism::cache::WriteClass::Required);
                if (!ticket.write()) continue;
                std::ofstream(path, std::ios::binary | std::ios::trunc) << block;
                ticket.Written(writeBytes);
            }
        }
        std::ofstream(ready.string() + ".written", std::ios::trunc) << "done\n";
    }
    if (!startTrimGo.empty()) {
        while (!fs::exists(startTrimGo) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        prism::cache::PolicyTrimRequest request;
        request.cacheStore = store;
        request.trigger = prism::cache::TrimTrigger::Start;
        request.settings.budgetBytes = {startTrimBudgetMiB << 20, uint64_t(100) << 20};
        request.settings.maxAgeDays = {30, 60};
        request.settings.recentUseHours = 0;
        const auto start = std::chrono::steady_clock::now();
        const auto report = prism::cache::RunTrim(request);
        const auto time =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
        const fs::path result = ready.string() + ".trim";
        const fs::path partial = result.string() + ".partial";
        std::ofstream(partial, std::ios::trunc) << (report.skipped ? "skipped" : "ran") << ' ' << time.count() << '\n';
        std::error_code ec;
        fs::rename(partial, result, ec);
    }
    while (!fs::exists(stop) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (release) prism::cache::ReleaseSessions();
    return 0;
}
