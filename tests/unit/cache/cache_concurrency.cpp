// Trims against other live processes (src/cache/trim_engine.h, store.h):
// helper processes hold session manifests that list their working sets; a
// trim here never removes what they list and does not count it against the
// budget; once a helper exits or is killed, its files count again and the
// next trim brings the pool within its budget. Several helpers that write
// at the free-space floor evict only unlocked files, never what another
// lists; a batch of helpers starting together runs one start trim.
//
// The helper (prism_cache_helper, beside this test; options in its source):
//   prism_cache_helper <store> <ready file> <signal file> [options] <relative entry>...
// opens its manifest in <store>, lists the entries, creates <ready file>,
// and exits once <signal file> exists (or when killed).
#include "../scoped_cache_dir.h"

#include "cache/clear.h"
#include "cache/policy.h"
#include "cache/store.h"
#include "cache/trim_engine.h"
#include "cache/usage_index.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace prism::cache;

namespace {

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

constexpr uint64_t kMiB = uint64_t(1) << 20;
constexpr int kDayHours = 24;

void write(fs::path const& path, uint64_t bytes, int ageHours)
{
    fs::create_directories(path.parent_path());
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << std::string(bytes, 'x');
    }
    fs::last_write_time(path, fs::file_time_type::clock::now() - std::chrono::hours(ageHours));
}

// Waits for a condition another process brings about, at most `limit`.
template <class Condition> bool waitUntil(Condition const& condition, std::chrono::seconds limit)
{
    const auto end = std::chrono::steady_clock::now() + limit;
    while (!condition()) {
        if (std::chrono::steady_clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return true;
}

class Helper {
public:
    Helper(fs::path const& exe, fs::path const& store, fs::path const& ready, fs::path const& signal,
           std::vector<std::string> const& entries)
    {
        std::vector<std::string> args{exe.string(), store.string(), ready.string(), signal.string()};
        args.insert(args.end(), entries.begin(), entries.end());
#ifdef _WIN32
        std::string command;
        for (auto const& arg : args) command += "\"" + arg + "\" ";
        STARTUPINFOA startup{sizeof(startup)};
        PROCESS_INFORMATION info{};
        if (CreateProcessA(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                           &startup, &info)) {
            m_process = info.hProcess;
            CloseHandle(info.hThread);
        }
#else
        m_pid = fork();
        if (m_pid == 0) {
            std::vector<char*> argv;
            for (auto& arg : args) argv.push_back(arg.data());
            argv.push_back(nullptr);
            execv(argv[0], argv.data());
            _exit(127);
        }
#endif
    }
    ~Helper() { kill(); }

    bool started() const
    {
#ifdef _WIN32
        return m_process != nullptr;
#else
        return m_pid > 0;
#endif
    }
    bool wait()
    {
#ifdef _WIN32
        if (!m_process) return true;
        const bool done = WaitForSingleObject(m_process, 30000) == WAIT_OBJECT_0;
        if (done) { CloseHandle(m_process); m_process = nullptr; }
        return done;
#else
        if (m_pid <= 0) return true;
        const bool done = waitUntil([&] { return waitpid(m_pid, nullptr, WNOHANG) == m_pid; }, std::chrono::seconds(30));
        if (done) m_pid = -1;
        return done;
#endif
    }
    void kill()
    {
#ifdef _WIN32
        if (!m_process) return;
        TerminateProcess(m_process, 1);
        WaitForSingleObject(m_process, 5000);
        CloseHandle(m_process);
        m_process = nullptr;
#else
        if (m_pid <= 0) return;
        ::kill(m_pid, SIGKILL);
        waitpid(m_pid, nullptr, 0);
        m_pid = -1;
#endif
    }

private:
#ifdef _WIN32
    HANDLE m_process = nullptr;
#else
    pid_t m_pid = -1;
#endif
};

PolicyTrimRequest request(fs::path const& store, uint64_t sceneBudget)
{
    PolicyTrimRequest result;
    result.cacheStore = store;
    result.settings.budgetBytes = {sceneBudget, 100 * kMiB};
    result.settings.maxAgeDays = {30, 60};
    result.settings.recentUseHours = 0;
    return result;
}

uint64_t unlockedBytes(TrimReport const& report)
{
    const size_t scene = size_t(Pool::Scene);
    return report.bytesAfter[scene] - report.lockedBytes[scene];
}

// A long trim (thousands of deletions) while this process lists files it is
// about to open, one at a time: each listing waits at most about one of the
// trim's exclusive batches, never the whole trim, and a file that still
// exists once its listing returned is never deleted afterwards. The trim runs
// in a helper process or on a thread of this one.
void TestLongTrimWithListing(fs::path const& helperExe, fs::path const& root, fs::path const& signals,
                             bool trimInHelper)
{
    const std::string tag = trimInHelper ? "process" : "thread";
    const fs::path store = StoreOf(root);
    constexpr int kFiles = 3000;
    std::vector<fs::path> files;
    const auto begun = std::chrono::steady_clock::now();
    for (int i = 0; i < kFiles; ++i) {
        files.push_back(store / ("T" + std::to_string(i) + ".tx.exr"));
        write(files.back(), 1, kDayHours);
    }
    check(OpenSession(store), tag + ": this process opens a session");
    std::unique_ptr<Helper> trimmer;
    std::thread trimThread;
    std::atomic<bool> trimDone{false};
    std::chrono::steady_clock::duration trimTime{};
    const fs::path go = signals / ("long-go-" + tag);
    const fs::path ready = signals / ("long-ready-" + tag);
    if (trimInHelper) {
        trimmer = std::make_unique<Helper>(helperExe, store, ready, signals / ("long-exit-" + tag),
                                           std::vector<std::string>{"--start-trim", go.string(), "0"});
        check(waitUntil([&] { return fs::exists(ready); }, std::chrono::seconds(60)), tag + ": the trimmer started");
        std::ofstream(go).put('x');
    } else {
        trimThread = std::thread([&] {
            const auto start = std::chrono::steady_clock::now();
            RunTrim(request(store, 0));
            trimTime = std::chrono::steady_clock::now() - start;
            trimDone = true;
        });
    }
    auto finished = [&] { return trimInHelper ? fs::exists(ready.string() + ".trim") : trimDone.load(); };
    std::vector<size_t> protectedFiles;
    std::chrono::steady_clock::duration longest{}, listing{};
    const auto loopStart = std::chrono::steady_clock::now();
    for (int i = kFiles - 1; i >= 0; --i) {
        const bool trimming = !finished();
        const auto start = std::chrono::steady_clock::now();
        Use(files[size_t(i)]);
        const auto waited = std::chrono::steady_clock::now() - start;
        if (trimming) longest = std::max(longest, waited);
        listing += waited;
        if (fs::exists(files[size_t(i)])) protectedFiles.push_back(size_t(i));
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    const auto loopEnd = std::chrono::steady_clock::now();
    check(waitUntil(finished, std::chrono::seconds(120)), tag + ": the trim finished");
    if (trimThread.joinable()) trimThread.join();
    if (trimInHelper) {
        std::string word;
        int64_t time = 0;
        std::ifstream(ready.string() + ".trim") >> word >> time;
        trimTime = std::chrono::milliseconds(time);
    }
    size_t lost = 0, removed = 0;
    for (size_t i : protectedFiles) lost += fs::exists(files[i]) ? 0 : 1;
    for (auto const& file : files) removed += fs::exists(file) ? 0 : 1;
    const auto longestMs = std::chrono::duration_cast<std::chrono::milliseconds>(longest).count();
    std::cout << tag << ": " << removed << " of " << kFiles << " files trimmed, " << protectedFiles.size()
              << " listed while present, longest listing during the trim " << longestMs << " ms\n";
    const auto ms = [](auto d) { return std::chrono::duration_cast<std::chrono::milliseconds>(d).count(); };
    std::cout << tag << ": setup " << ms(loopStart - begun) << " ms, " << kFiles << " listings " << ms(listing)
              << " ms of a " << ms(loopEnd - loopStart) << " ms loop, a trim of " << ms(trimTime) << " ms, then "
              << ms(std::chrono::steady_clock::now() - loopEnd) << " ms for the trim and the checks\n";
    check(removed > 0, tag + ": the trim removed files meanwhile");
    check(lost == 0, tag + ": no file is deleted after its listing returned (" + std::to_string(lost) + " lost)");
    // The usage index forgets the removed entries, also those listed after
    // their removal.
    UsageIndex index;
    check(ReadUsageIndex(store, &index), tag + ": the trim wrote the usage index");
    size_t stale = 0;
    for (auto const& [relative, seconds] : index.lastUse) stale += fs::exists(store / relative) ? 0 : 1;
    check(stale == 0, tag + ": no removed entry stays in the usage index (" + std::to_string(stale) + ")");
    // Held over the whole trim, the lock would keep a listing waiting for nearly
    // all of it, or until the listing gives up (kListLockTimeout).
    const auto limit = std::clamp<std::chrono::steady_clock::duration>(trimTime / 2, std::chrono::seconds(1),
                                                                       kListLockTimeout - std::chrono::seconds(1));
    check(longest < limit,
          tag + ": a listing never waits for the whole trim (" + std::to_string(longestMs) + " of " +
              std::to_string(ms(trimTime)) + " ms)");
    if (trimmer) {
        std::ofstream(signals / ("long-exit-" + tag)).put('x');
        check(trimmer->wait(), tag + ": the trimmer exited");
    }
    ReleaseSessions();
}

// A clear that another process starts using files of while it runs (after
// its walk, before it deletes): the file listed meanwhile stays and the
// clear names that process.
void TestClearRacingUse(fs::path const& helperExe, fs::path const& root, fs::path const& signals)
{
    const fs::path store = StoreOf(root);
    write(store / "A.tx.exr", 1024, kDayHours);
    write(store / "B.tx.exr", 1024, kDayHours);
    std::unique_ptr<Helper> user;
    std::string pid;
    testing::SetClearBeforeDeleting([&](fs::path const& walked) {
        if (fs::path(walked).lexically_normal() != store.lexically_normal()) return;
        user = std::make_unique<Helper>(helperExe, store, signals / "clear-ready", signals / "clear-exit",
                                        std::vector<std::string>{"A.tx.exr"});
        waitUntil([&] { return fs::exists(signals / "clear-ready"); }, std::chrono::seconds(60));
        std::string id;
        std::ifstream(signals / "clear-ready") >> id >> pid;
    });
    const auto outcome = ClearUnlocked(Kind::All, root);
    testing::SetClearBeforeDeleting({});
    check(user && !pid.empty(), "clear race: the helper listed its file during the clear");
    check(fs::exists(store / "A.tx.exr"), "clear race: the file listed after the walk stays");
    check(!fs::exists(store / "B.tx.exr"), "clear race: the unlisted file goes");
    const bool named = std::find(outcome.lockingProcesses.begin(), outcome.lockingProcesses.end(),
                                 pid.empty() ? 0 : std::stoull(pid)) != outcome.lockingProcesses.end();
    check(outcome.skippedLocked == 1 && named, "clear race: reported as kept for that process");
    std::ofstream(signals / "clear-exit").put('x');
    if (user) check(user->wait(), "clear race: the helper exited");
}

} // namespace

int main(int, char** argv)
{
    ScopedCacheDir cache("cache_concurrency_test");
    const fs::path helperExe = fs::path(argv[0]).parent_path() /
#ifdef _WIN32
                               "prism_cache_helper.exe";
#else
                               "prism_cache_helper";
#endif
    if (!fs::exists(helperExe)) {
        std::cerr << "FAILED: no helper at " << helperExe.string() << '\n';
        return 1;
    }
    const fs::path store = StoreOf(cache.path());
    const fs::path signals = cache.path() / "signals";
    fs::create_directories(signals);

    // Three working sets of 12 MiB, together over the 8 MiB budget, and
    // 16 MiB of files no session uses.
    std::vector<std::vector<std::string>> sets(3);
    for (int set = 0; set < 3; ++set)
        for (int i = 0; i < 3; ++i) {
            const std::string name = "W" + std::to_string(set) + "_" + std::to_string(i) + ".tx.exr";
            write(store / name, 4 * kMiB, (10 + set) * kDayHours);
            sets[set].push_back(name);
        }
    for (int i = 0; i < 4; ++i) write(store / ("D" + std::to_string(i) + ".tx.exr"), 4 * kMiB, 20 * kDayHours);

    std::vector<std::unique_ptr<Helper>> helpers;
    for (int set = 0; set < 3; ++set) {
        const auto ready = signals / ("ready" + std::to_string(set));
        helpers.push_back(std::make_unique<Helper>(helperExe, store, ready,
                                                   signals / ("exit" + std::to_string(set)), sets[set]));
        check(helpers.back()->started(), "helper " + std::to_string(set) + " started");
        check(waitUntil([&] { return fs::exists(ready); }, std::chrono::seconds(30)),
              "helper " + std::to_string(set) + " listed its entries");
    }

    auto report = RunTrim(request(store, 8 * kMiB));
    check(!report.skipped && report.liveManifests >= 3, "the helpers' manifests are live");
    for (auto const& set : sets)
        for (auto const& name : set) check(fs::exists(store / name), name + " (locked) stays");
    check(report.lockedBytes[size_t(Pool::Scene)] == 36 * kMiB, "the working sets are locked");
    check(unlockedBytes(report) <= 8 * kMiB, "the unlocked files are within the budget");

    // Helper 0 exits normally: its files are unlocked and over the budget
    // with what is left.
    std::ofstream(signals / "exit0").put('x');
    check(helpers[0]->wait(), "helper 0 exited");
    report = RunTrim(request(store, 8 * kMiB));
    check(unlockedBytes(report) <= 8 * kMiB, "after the first exit the unlocked files are within the budget");
    for (int set = 1; set < 3; ++set)
        for (auto const& name : sets[set]) check(fs::exists(store / name), name + " of a live helper stays");

    // The others are killed: their manifests are dead at once.
    helpers[1]->kill();
    helpers[2]->kill();
    report = RunTrim(request(store, 8 * kMiB));
    check(report.deadManifests >= 2 && report.lockedBytes[size_t(Pool::Scene)] == 0,
          "killed sessions hold nothing");
    check(report.bytesAfter[size_t(Pool::Scene)] <= 8 * kMiB, "the pool is within its budget after the kills");
    report = RunTrim(request(store, 8 * kMiB));
    check(report.deadManifests == 0, "dead manifests were removed");

    // Writers at the floor: four helpers each list a working set older than
    // every other file, then write five new entries with the free space held
    // at the floor, so each write first evicts unlocked files (oldest first).
    // What any of them lists, including what the others just wrote, stays.
    {
        const fs::path floorStore = StoreOf(cache.path() / "floor");
        for (int i = 0; i < 30; ++i) write(floorStore / ("O" + std::to_string(i) + ".tx.exr"), 1 * kMiB, 5 * kDayHours + i);
        std::vector<std::vector<std::string>> listed(4);
        for (int h = 0; h < 4; ++h)
            for (int i = 0; i < 3; ++i) {
                const std::string name = "L" + std::to_string(h) + "_" + std::to_string(i) + ".tx.exr";
                write(floorStore / name, 1 * kMiB, 20 * kDayHours);
                listed[h].push_back(name);
            }
        std::vector<std::unique_ptr<Helper>> writers;
        for (int h = 0; h < 4; ++h) {
            std::vector<std::string> args{"--write", (signals / "wgo").string(), "5", std::to_string(1 * kMiB)};
            args.insert(args.end(), listed[h].begin(), listed[h].end());
            writers.push_back(std::make_unique<Helper>(helperExe, floorStore, signals / ("wready" + std::to_string(h)),
                                                       signals / "wexit", args));
        }
        // Every writer lists its working set before any starts writing.
        for (int h = 0; h < 4; ++h)
            check(waitUntil([&] { return fs::exists(signals / ("wready" + std::to_string(h))); }, std::chrono::seconds(60)),
                  "floor writer " + std::to_string(h) + " listed its entries");
        std::ofstream(signals / "wgo").put('x');
        for (int h = 0; h < 4; ++h)
            check(waitUntil([&] { return fs::exists(signals / ("wready" + std::to_string(h) + ".written")); },
                            std::chrono::seconds(60)),
                  "floor writer " + std::to_string(h) + " finished its writes");
        for (auto const& set : listed)
            for (auto const& name : set) check(fs::exists(floorStore / name), name + " (listed) survives the floor");
        int written = 0, old = 0;
        std::error_code ec;
        for (auto const& item : fs::directory_iterator(floorStore, ec)) {
            const std::string name = item.path().filename().string();
            if (name.rfind("N_", 0) == 0) ++written;
            if (name.rfind("O", 0) == 0) ++old;
        }
        check(written == 20, "every floor writer's new entries exist (" + std::to_string(written) + ")");
        check(old < 30, "the floor removed unlocked files (" + std::to_string(30 - old) + " of 30)");
        std::ofstream(signals / "wexit").put('x');
        for (auto& writer : writers) check(writer->wait(), "floor writer exited");
    }

    // A batch of eight helpers on one working set starting together: the
    // trim lock and the last full trim's time let one start trim run.
    {
        const fs::path batchStore = StoreOf(cache.path() / "batch");
        std::vector<std::string> shared;
        for (int i = 0; i < 3; ++i) {
            shared.push_back("B" + std::to_string(i) + ".tx.exr");
            write(batchStore / shared.back(), 4 * kMiB, 2 * kDayHours);
        }
        for (int i = 0; i < 4; ++i) write(batchStore / ("X" + std::to_string(i) + ".tx.exr"), 4 * kMiB, 3 * kDayHours);
        std::vector<std::unique_ptr<Helper>> batch;
        for (int h = 0; h < 8; ++h) {
            std::vector<std::string> args{"--start-trim", (signals / "bgo").string(), "8"};
            args.insert(args.end(), shared.begin(), shared.end());
            batch.push_back(std::make_unique<Helper>(helperExe, batchStore, signals / ("bready" + std::to_string(h)),
                                                     signals / "bexit", args));
        }
        for (int h = 0; h < 8; ++h)
            check(waitUntil([&] { return fs::exists(signals / ("bready" + std::to_string(h))); }, std::chrono::seconds(60)),
                  "batch helper " + std::to_string(h) + " listed its entries");
        std::ofstream(signals / "bgo").put('x');
        int ran = 0, done = 0;
        for (int h = 0; h < 8; ++h) {
            const fs::path result = signals / ("bready" + std::to_string(h) + ".trim");
            if (!waitUntil([&] { return fs::exists(result); }, std::chrono::seconds(60))) continue;
            ++done;
            std::string word;
            std::ifstream(result) >> word;
            if (word == "ran") ++ran;
        }
        check(done == 8, "every batch helper tried its start trim");
        check(ran == 1, "one start trim ran for the batch (" + std::to_string(ran) + ")");
        for (auto const& name : shared) check(fs::exists(batchStore / name), name + " (shared, listed) stays");
        int extra = 0;
        for (int i = 0; i < 4; ++i) extra += fs::exists(batchStore / ("X" + std::to_string(i) + ".tx.exr")) ? 1 : 0;
        check(extra <= 2, "the batch's start trim brought the unlocked files within the budget");
        std::ofstream(signals / "bexit").put('x');
        for (auto& helper : batch) check(helper->wait(), "batch helper exited");
    }

    TestClearRacingUse(helperExe, cache.path() / "clear-race", signals);
    TestLongTrimWithListing(helperExe, cache.path() / "long-thread", signals, false);
    TestLongTrimWithListing(helperExe, cache.path() / "long-process", signals, true);

    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "cache concurrency: ok\n";
    return 0;
}
