// Cache stores, their locks and session manifests (src/cache/store.h): the
// versioned store below the cache root, the store's lock in shared and
// exclusive mode with bounded waits, manifests that are live exactly while
// their process holds them (a killed process's at once), write-ahead listing
// with each entry once, ending a session, temporary names, and the older
// flat layout.
//
//   prism_cache_store_test <prism_cache_helper>
#include "../scoped_cache_dir.h"

#include "cache/cache.h"
#include "cache/clear.h"
#include "cache/store.h"
#include "cache/trim_engine.h"
#include "cache/usage_index.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using prism::cache::ManifestInfo;
using prism::cache::StoreLock;

namespace {

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

// A process id nothing uses.
constexpr uint64_t kDeadPid = 2147483000ull;

void write(fs::path const& path, std::string const& text = "x")
{
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

std::string read(fs::path const& path)
{
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

size_t count(std::vector<std::string> const& items, std::string const& item)
{
    return static_cast<size_t>(std::count(items.begin(), items.end(), item));
}

fs::path OwnManifest(fs::path const& store)
{
    return store / prism::cache::kSessionsFolder / (prism::cache::SessionId() + prism::cache::kManifestExtension);
}

std::optional<ManifestInfo> Find(std::vector<ManifestInfo> const& manifests, std::string const& id)
{
    for (auto const& manifest : manifests)
        if (manifest.id == id) return manifest;
    return std::nullopt;
}

// ---- A helper process -------------------------------------------------------

struct Helper {
    fs::path ready, stop;
    std::string id;
    uint64_t pid = 0;
#ifdef _WIN32
    HANDLE process = nullptr;
#else
    pid_t process = 0;
#endif

    Helper(fs::path const& exe, fs::path const& store, fs::path const& work, std::string const& name,
           std::vector<std::string> const& arguments)
        : ready(work / (name + ".ready")), stop(work / (name + ".stop"))
    {
        std::vector<std::string> all{store.string(), ready.string(), stop.string()};
        all.insert(all.end(), arguments.begin(), arguments.end());
#ifdef _WIN32
        std::wstring command = L"\"" + exe.wstring() + L"\"";
        for (auto const& argument : all) command += L" \"" + fs::path(argument).wstring() + L"\"";
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION info{};
        if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                           &startup, &info)) {
            process = info.hProcess;
            CloseHandle(info.hThread);
        }
#else
        std::vector<std::string> argv{exe.string()};
        argv.insert(argv.end(), all.begin(), all.end());
        process = fork();
        if (process == 0) {
            std::vector<char*> pointers;
            for (auto& argument : argv) pointers.push_back(argument.data());
            pointers.push_back(nullptr);
            execv(pointers[0], pointers.data());
            _exit(127);
        }
#endif
    }

    bool started() const { return process != decltype(process){}; }

    // Waits for the ready file; false on a timeout.
    bool waitReady()
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (std::chrono::steady_clock::now() < deadline) {
            if (fs::exists(ready)) {
                std::istringstream line(read(ready));
                line >> id >> pid;
                return !id.empty();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }

    void kill()
    {
#ifdef _WIN32
        if (!process) return;
        TerminateProcess(process, 9);
        WaitForSingleObject(process, 10000);
        CloseHandle(process);
        process = nullptr;
#else
        if (!process) return;
        ::kill(process, SIGKILL);
        waitpid(process, nullptr, 0);
        process = 0;
#endif
    }

    // Asks it to end and waits; its exit code (-1 on a timeout).
    int finish()
    {
        write(stop);
#ifdef _WIN32
        if (!process) return -1;
        DWORD code = DWORD(-1);
        if (WaitForSingleObject(process, 30000) == WAIT_OBJECT_0) GetExitCodeProcess(process, &code);
        else TerminateProcess(process, 9);
        CloseHandle(process);
        process = nullptr;
        return static_cast<int>(code);
#else
        if (!process) return -1;
        int status = 0;
        waitpid(process, &status, 0);
        process = 0;
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
    }

    ~Helper() { kill(); }
};

// ---- Tests --------------------------------------------------------------------

void TestVersionedRoot(fs::path const& cacheDirectory)
{
    check(prism::cache::PersistentRoot() == cacheDirectory, "the user-visible root is the cache directory");
    check(prism::cache::Root() == cacheDirectory / "v2", "Root() is <root>/v2");
    check(prism::cache::ShaderRoot() == cacheDirectory / "v2",
          "with an explicit cache directory the shader store is the same store");
    check(prism::cache::StoreOf(cacheDirectory) == cacheDirectory / prism::cache::kStoreFolder, "StoreOf");
    check(prism::cache::StoreContaining(cacheDirectory / "v2" / "materials" / "m.png") == cacheDirectory / "v2",
          "a file of the runtime's store lies in it");
    check(prism::cache::StoreContaining(cacheDirectory / "other" / "m.png").empty(),
          "a file outside every store lies in none");
}

void TestLocks(fs::path const& store)
{
    using Mode = StoreLock::Mode;
    using namespace std::chrono_literals;
    {
        StoreLock shared = StoreLock::Root(store, Mode::Shared, 0ms);
        check(shared.owns() && fs::exists(store / prism::cache::kLockFile), "a shared lock on a new store");
        StoreLock second = StoreLock::Root(store, Mode::Shared, 0ms);
        check(second.owns(), "shared locks share");
        const auto start = std::chrono::steady_clock::now();
        StoreLock exclusive = StoreLock::Root(store, Mode::Exclusive, 100ms);
        const auto waited = std::chrono::steady_clock::now() - start;
        check(!exclusive.owns(), "an exclusive lock waits for shared holders");
        check(waited >= 90ms && waited < 3s, "a bounded wait gives up after its timeout");
        shared.release();
        check(!StoreLock::Root(store, Mode::Exclusive, 0ms).owns(), "one shared holder is enough to exclude");
        second.release();
        check(StoreLock::Root(store, Mode::Exclusive, 0ms).owns(), "free again once every holder released");
    }
    {
        StoreLock exclusive = StoreLock::Root(store, Mode::Exclusive, 0ms);
        check(exclusive.owns(), "an exclusive lock");
        check(!StoreLock::Root(store, Mode::Shared, 50ms).owns(), "a shared lock waits for the exclusive holder");
        check(!StoreLock::Root(store, Mode::Exclusive, 0ms).owns(), "exclusive excludes exclusive");
        StoreLock moved = std::move(exclusive);
        check(moved.owns() && !exclusive.owns(), "a lock moves");
    }
    check(StoreLock::Root(store, Mode::Shared, 0ms).owns(), "released when the holder is destroyed");
    {
        StoreLock trim = StoreLock::TryTrim(store);
        check(trim.owns() && fs::exists(store / prism::cache::kTrimLockFile), "the trim lock");
        check(!StoreLock::TryTrim(store).owns(), "one trimmer at a time");
        check(StoreLock::Root(store, Mode::Exclusive, 0ms).owns(), "the trim lock is not the store's lock");
    }
    check(StoreLock::TryTrim(store).owns(), "the trim lock is free again");
}

void TestUse(fs::path const& store, fs::path const& outside)
{
    check(prism::cache::OpenSession(store), "a session opens");
    const auto manifest = OwnManifest(store);
    check(fs::exists(manifest), "the manifest is .sessions/<session id>.manifest");
    const std::string id = prism::cache::SessionId();
    check(id.size() == 16 && id[0] >= 'a' && id[0] <= 'f' &&
              id.find_first_not_of("0123456789abcdef") == std::string::npos,
          "the session id is 16 hex digits starting with a letter: " + id);

    // Write-ahead: listed although the file does not exist yet.
    prism::cache::Use(store / "A.tx.exr");
    prism::cache::Use(store / "A.tx.exr");
    const std::vector<fs::path> batch{store / "B.gpu", store / "materials" / "sub" / "m.png", store / "B.gpu",
                                      store / "A.tx.exr", outside / "elsewhere.png"};
    prism::cache::Use(batch);
    prism::cache::Use(store / "session.gpu", prism::cache::Scope::Session);
    prism::cache::NoteDriverTag(store, "0123abcd-10de-2684-1");
    prism::cache::NoteDriverTag(store / "vulkan", "0123abcd-10de-2684-1");
    check(!fs::exists(store / "A.tx.exr"), "listing does not make the file");

    const std::string text = read(manifest);
    check(text.rfind(std::string(prism::cache::kManifestHeader) + "\npid " +
                         std::to_string(prism::cache::CurrentProcessId()) + "\nstarted ",
                     0) == 0,
          "the manifest starts with its header, pid and start time");
    const auto manifests = prism::cache::ListManifests(store);
    auto own = Find(manifests, id);
    check(own && own->live && own->own, "this process's manifest is live and its own");
    if (own) {
        check(count(own->used, "A.tx.exr") == 1 && count(own->used, "B.gpu") == 1,
              "each entry is listed once per manifest");
        check(count(own->used, "materials/sub/m.png") == 1, "paths are relative to the store with '/'");
        check(own->used.size() == 3, "a path outside the store is not listed");
        check(own->sessionScoped == std::vector<std::string>{"session.gpu"}, "a session-scoped entry is an S line");
        check(own->driverTags == std::vector<std::string>{"0123abcd-10de-2684-1"}, "a driver tag once");
        check(own->processId == prism::cache::CurrentProcessId() && own->startedSeconds > 0, "pid and start time");
    }
    const auto headers = prism::cache::ListManifests(store, false);
    check(headers.size() == manifests.size() && Find(headers, id) && Find(headers, id)->used.empty() &&
              Find(headers, id)->processId == prism::cache::CurrentProcessId(),
          "a header-only listing reads pid and start time, not the entries");
    check(!prism::cache::RemoveDeadManifest(*own), "this process's own manifest is never removed as dead");
    check(fs::exists(manifest), "and stays");
}

void TestTemporaryNames(fs::path const& store)
{
    const auto temporary = prism::cache::TemporaryPath(store / "K.tx.exr");
    const std::string name = temporary.filename().string();
    check(temporary.parent_path() == store, "a temporary file lies beside its destination");
    check(name.rfind("K.tx.exr." + prism::cache::SessionId() + ".", 0) == 0 && name.ends_with(".tmp"),
          "<name>.<id>.<n>.tmp: " + name);
    check(prism::cache::TemporarySession(name) == prism::cache::SessionId(), "the session id is read back");
    check(!prism::cache::AbandonedTemporary(name), "a session temporary never reads as a dead process's");
    check(prism::cache::TemporaryPath(store / "K.tx.exr") != temporary, "each temporary name is new");
    check(prism::cache::TemporarySession("K.123.4.tmp.exr").empty() &&
              prism::cache::TemporarySession("K.gpu.123.4.tmp").empty() &&
              prism::cache::TemporarySession("K.tx.exr.ABCDEF0123456789.1.tmp").empty() &&
              prism::cache::TemporarySession("abcdef0123456789.1.tmp").empty() &&
              prism::cache::TemporarySession("K.abcdef0123456789.x.tmp").empty(),
          "other names carry no session id");
}

void TestRelease(fs::path const& store)
{
    prism::cache::Use(store / "A.tx.exr");
    const auto manifest = OwnManifest(store);
    const std::string id = prism::cache::SessionId();
    bool called = false, sawEntries = false, stillLocked = false;
    prism::cache::ReleaseSessions([&](fs::path const& released, ManifestInfo const& own) {
        std::error_code ec;
        if (!fs::equivalent(released, store, ec)) return true;
        called = true;
        sawEntries = own.live && own.own && own.id == id && count(own.used, "A.tx.exr") == 1;
        auto listed = Find(prism::cache::ListManifests(store), id);
        stillLocked = fs::exists(manifest) && listed && listed->live;
        return true;
    });
    check(called && sawEntries, "ReleaseSessions shows each own manifest with its entries");
    check(stillLocked, "the manifest is still there and locked while the callback runs");
    check(!fs::exists(manifest), "the manifest is deleted at release");
    check(!Find(prism::cache::ListManifests(store), id), "and no longer listed");
    check(prism::cache::SessionId() != id, "a released session's id is not reused");

    prism::cache::Use(store / "A.tx.exr");
    const auto next = OwnManifest(store);
    check(next != manifest && fs::exists(next), "use after release opens a new manifest");
    auto own = Find(prism::cache::ListManifests(store), prism::cache::SessionId());
    check(own && own->live && count(own->used, "A.tx.exr") == 1, "and lists entries again");
}

void TestDeadManifests(fs::path const& store)
{
    // A manifest named after a live process (this one) but held by nobody.
    const std::string pid = std::to_string(prism::cache::CurrentProcessId());
    const auto file = store / prism::cache::kSessionsFolder / ("b" + std::string(15, '0') + ".manifest");
    write(file, std::string(prism::cache::kManifestHeader) + "\npid " + pid + "\nstarted 1\nU X.tx.exr\n");
    const auto byPid = store / prism::cache::kSessionsFolder / (pid + ".manifest");
    write(byPid, std::string(prism::cache::kManifestHeader) + "\npid " + pid + "\n");
    auto manifests = prism::cache::ListManifests(store);
    auto dead = Find(manifests, "b" + std::string(15, '0'));
    check(dead && !dead->live && !dead->own, "a manifest nobody holds is dead, whatever its pid says");
    check(dead && dead->processId == prism::cache::CurrentProcessId() && count(dead->used, "X.tx.exr") == 1,
          "a dead manifest is still read");
    auto named = Find(manifests, pid);
    check(named && !named->live, "a manifest named like a live process id is dead");
    {
        StoreLock exclusive = StoreLock::Root(store, StoreLock::Mode::Exclusive, std::chrono::seconds(1));
        check(dead && prism::cache::RemoveDeadManifest(*dead) && !fs::exists(file), "a dead manifest is removed");
        check(named && prism::cache::RemoveDeadManifest(*named) && !fs::exists(byPid), "so is the other");
    }
}

void TestOtherProcess(fs::path const& helper, fs::path const& store, fs::path const& work)
{
    Helper other(helper, store, work, "other", {"T1.tx.exr", "materials/m.png"});
    check(other.started(), "the helper process started");
    if (!other.started() || !other.waitReady()) {
        check(false, "the helper process listed its entries");
        return;
    }
    auto manifests = prism::cache::ListManifests(store);
    auto listed = Find(manifests, other.id);
    check(listed && listed->live && !listed->own, "another process's manifest is live while it runs");
    check(listed && listed->processId == other.pid, "its header names its process");
    check(listed && count(listed->used, "T1.tx.exr") == 1 && count(listed->used, "materials/m.png") == 1,
          "a live manifest is readable by another process (the lock is past its end)");
    {
        StoreLock exclusive = StoreLock::Root(store, StoreLock::Mode::Exclusive, std::chrono::seconds(1));
        check(listed && !prism::cache::RemoveDeadManifest(*listed), "a live manifest is not removed");
    }
    check(listed && fs::exists(listed->file), "it stays");

    other.kill();
    manifests = prism::cache::ListManifests(store);
    listed = Find(manifests, other.id);
    check(listed && !listed->live, "a killed process's manifest is dead at once");
    check(listed && count(listed->used, "T1.tx.exr") == 1, "and still readable");
    {
        StoreLock exclusive = StoreLock::Root(store, StoreLock::Mode::Exclusive, std::chrono::seconds(1));
        check(listed && prism::cache::RemoveDeadManifest(*listed) && !fs::exists(listed->file),
              "a killed process's manifest is removed");
    }

    // A clean end: --release deletes the manifest.
    Helper releasing(helper, store, work, "releasing", {"--release", "T2.tx.exr"});
    check(releasing.started() && releasing.waitReady(), "a second helper listed its entries");
    const auto file = store / prism::cache::kSessionsFolder / (releasing.id + prism::cache::kManifestExtension);
    check(fs::exists(file), "its manifest exists while it runs");
    check(releasing.finish() == 0, "the helper ended cleanly");
    check(!fs::exists(file), "a released session leaves no manifest");
}

// Sessions open and end while a trimmer loops over the manifests: a new
// manifest is created and locked under the store's lock, so the trimmer
// never takes it for a dead one.
void TestCreationRace(fs::path const& store)
{
    std::atomic<bool> done{false};
    std::atomic<int> missing{0}, rounds{0};
    std::mutex removedMutex;
    std::vector<std::string> removed, released;
    std::thread trimmer([&] {
        while (!done) {
            StoreLock exclusive = StoreLock::Root(store, StoreLock::Mode::Exclusive, std::chrono::seconds(1));
            if (!exclusive.owns()) continue;
            for (auto const& manifest : prism::cache::ListManifests(store, false))
                if (!manifest.live && prism::cache::RemoveDeadManifest(manifest)) {
                    std::lock_guard lock(removedMutex);
                    removed.push_back(manifest.id);
                }
            ++rounds;
        }
    });
    for (int i = 0; i < 200; ++i) {
        released.push_back(prism::cache::SessionId());
        prism::cache::ReleaseSessions();
        prism::cache::OpenSession(store);
        const auto manifest = OwnManifest(store);
        auto own = Find(prism::cache::ListManifests(store, false), prism::cache::SessionId());
        if (!fs::exists(manifest) || !own || !own->live) ++missing;
    }
    done = true;
    trimmer.join();
    check(missing == 0, "every new manifest survived the trimmer (" + std::to_string(missing) + " lost)");
    // A released session's manifest is unlocked a moment before it is
    // deleted; a trimmer may remove it in between. Nothing else is dead.
    const bool onlyReleased = std::all_of(removed.begin(), removed.end(), [&](std::string const& id) {
        return std::find(released.begin(), released.end(), id) != released.end();
    });
    check(onlyReleased, "the trimmer removed only manifests of ended sessions");
    check(rounds > 0, "the trimmer ran");
}

// A link to `target` at `link` (a junction on Windows when symbolic links
// need a privilege); false when neither can be made.
bool MakeFolderLink(fs::path const& target, fs::path const& link)
{
    std::error_code ec;
    fs::create_directory_symlink(target, link, ec);
    if (!ec) return true;
#ifdef _WIN32
    const std::string command = "cmd /c mklink /J \"" + link.string() + "\" \"" + target.string() + "\" >nul 2>nul";
    return std::system(command.c_str()) == 0 && fs::exists(link);
#else
    return false;
#endif
}

void TestLegacy(fs::path const& base)
{
    const auto root = base / "legacy";
    const std::string self = std::to_string(prism::cache::CurrentProcessId());
    const std::string dead = std::to_string(kDeadPid);
    const std::string key = "A1B2C3D4E5F60718293A4B5C6D7E8F9012345678"; // a SHA-1 texture key
    // PrismRT's own default folder: its older layout goes.
    prism::cache::testing::SetLegacyDefaultRoots({root});
    const std::vector<fs::path> legacy{
        root / (key + ".tx.exr"),
        root / (key + ".gpu"),
        root / (key + ".pin." + dead + ".1"),
        root / (key + "." + dead + ".3.tmp.exr"),
        root / ".prism-rt-cache.lock",
        root / ".sessions" / dead,
        root / ".sessions" / (dead + ".used"),
        root / "materials" / "sub" / "m.mtlx",
        root / "fingerprints" / "r",
        root / "generated-mdl" / "ab" / "k.bin",
        root / "gpu-programs" / "p.prog",
        root / "vulkan" / "x.spv",
        root / "report" / "r.json",
    };
    const std::vector<fs::path> kept{
        root / "notes.txt",
        root / "A1B2.tx.exr",  // not a texture key
        root / "photo.tx",     // a texture someone else prepared
        root / "holiday.tx.exr",
        root / "mine" / "keep.tx.exr",
        root / "v2" / "K.tx.exr",
        root / "v2" / ".sessions" / "abcdef0123456789.manifest",
        root / "cache" / "inner.tx.exr", // the cache root below the default shader root
    };
    for (auto const& path : legacy) write(path);
    for (auto const& path : kept) write(path);
    // A link named like an older folder, to a folder of someone else's.
    const auto outside = base / "outside-legacy";
    write(outside / "precious.spv");
    const bool linked = MakeFolderLink(outside, root / "metal");
    if (!linked) std::cout << "note: no folder link could be made; the link checks are skipped\n";
    auto entries = prism::cache::LegacyEntries(root);
    auto contains = [&](fs::path const& path) { return std::find(entries.begin(), entries.end(), path) != entries.end(); };
    for (auto const& path : legacy) check(contains(path), "an older entry: " + path.string());
    for (auto const& path : kept) check(!contains(path), "not an older entry: " + path.string());
    check(!contains(root / "metal" / "precious.spv"), "a linked folder is not followed");
    check(prism::cache::LegacyEntries(base / "missing").empty(), "a missing root has none");

    check(!prism::cache::LegacyLayoutInUse(root), "dead pins and sessions leave the older layout unused");
    write(root / ".sessions" / self);
    check(prism::cache::LegacyLayoutInUse(root), "a live older session keeps it");
    fs::remove(root / ".sessions" / self);
    write(root / (key + ".pin." + self + ".2"));
    check(prism::cache::LegacyLayoutInUse(root), "a live older pin keeps it");
    fs::remove(root / (key + ".pin." + self + ".2"));
    check(!prism::cache::LegacyLayoutInUse(root), "free again");

    // A trim removes the older files and their emptied folders, never the
    // link's target nor anything else.
    prism::cache::PolicyTrimRequest trim;
    trim.cacheStore = root / "v2";
    trim.settings.budgetBytes = {uint64_t(1) << 40, uint64_t(1) << 40};
    trim.settings.maxAgeDays = {30, 60};
    const auto report = prism::cache::RunTrim(trim);
    for (auto const& path : legacy) check(!fs::exists(path), "trimmed: " + path.string());
    for (auto const& path : kept)  // (the store's dead manifest is the trim's to remove)
        if (path.extension() != ".manifest") check(fs::exists(path), "kept by a trim: " + path.string());
    check(fs::exists(outside / "precious.spv"), "a linked folder's files stay");
    check(!fs::exists(root / "materials") && !fs::exists(root / "generated-mdl"), "emptied older folders go");
    check(report.filesRemoved >= legacy.size(), "the trim counts them");

    // A folder the user chose (a cache directory setting): whatever names it
    // holds, nothing is an older entry and nothing is removed.
    prism::cache::testing::SetLegacyDefaultRoots({base / "elsewhere"});
    const auto user = base / "user";
    const std::vector<fs::path> mine{
        user / "materials" / "wood.mtlx",
        user / "report" / "review.json",
        user / "vulkan" / "notes.txt",
        user / "materials" / "notes.txt",
        user / "report" / "q3.pdf",
        user / "holiday.tx.exr",
        user / "fingerprints" / "a",
        user / "generated-mdl" / "b.mdl",
        user / (key + ".tx.exr"),
        user / "plank.tx",
        user / ".sessions" / dead,
        user / ".prism-rt-cache.lock",
    };
    for (auto const& path : mine) write(path);
    write(outside / "precious2.spv");
    const bool userLinked = MakeFolderLink(outside, user / "metal");
    check(prism::cache::LegacyEntries(user).empty(), "a chosen folder has no older entries");
    check(prism::cache::LegacyEmptyFolders(user).empty(), "nor older folders");
    check(!prism::cache::LegacyRootOwned(user), "it is not PrismRT's");
    check(prism::cache::LegacyLayoutLeftOver(user), "but it looks like an older cache (a hint names it)");
    trim.cacheStore = user / "v2";
    prism::cache::RunTrim(trim);
    for (auto const& path : mine) check(fs::exists(path), "a trim keeps the user's file: " + path.string());
    prism::cache::ClearUnlocked(prism::cache::Kind::All, user);
    for (auto const& path : mine) check(fs::exists(path), "a clear keeps the user's file: " + path.string());
    check(fs::exists(outside / "precious.spv") && fs::exists(outside / "precious2.spv"),
          "and what a link there points to");
    if (userLinked) {
        std::error_code ec;
        fs::remove(user / "metal", ec);
    }
    if (linked) {
        std::error_code ec;
        fs::remove(root / "metal", ec);
    }
    prism::cache::testing::SetLegacyDefaultRoots({});
}

// A manifest this test holds live itself, as another process would (locks
// are per handle on Windows and per open file description with flock).
class LiveManifest {
public:
    LiveManifest(fs::path const& path, std::string const& text)
    {
        fs::create_directories(path.parent_path());
#ifdef _WIN32
        m_file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
        OVERLAPPED range{};
        range.Offset = static_cast<DWORD>(prism::cache::kLockByte & 0xffffffffull);
        range.OffsetHigh = static_cast<DWORD>(prism::cache::kLockByte >> 32);
        LockFileEx(m_file, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &range);
#else
        m_file = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        flock(m_file, LOCK_EX | LOCK_NB);
#endif
        append(text);
    }
    void append(std::string const& text)
    {
#ifdef _WIN32
        DWORD written = 0;
        WriteFile(m_file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
#else
        (void)!::write(m_file, text.data(), text.size());
#endif
    }
    void close()
    {
#ifdef _WIN32
        if (m_file != INVALID_HANDLE_VALUE) CloseHandle(m_file);
        m_file = INVALID_HANDLE_VALUE;
#else
        if (m_file >= 0) ::close(m_file);
        m_file = -1;
#endif
    }
    ~LiveManifest() { close(); }

private:
#ifdef _WIN32
    HANDLE m_file = INVALID_HANDLE_VALUE;
#else
    int m_file = -1;
#endif
};

std::string Header()
{
    return std::string(prism::cache::kManifestHeader) + "\npid 1\nstarted 1\n";
}

void Age(fs::path const& path, int days)
{
    fs::last_write_time(path, fs::file_time_type::clock::now() - std::chrono::hours(24 * days));
}

prism::cache::PolicyTrimRequest ExpiryTrim(fs::path const& store)
{
    prism::cache::PolicyTrimRequest request;
    request.cacheStore = store;
    request.settings.budgetBytes = {uint64_t(1) << 40, uint64_t(1) << 40};
    request.settings.maxAgeDays = {30, 60};
    request.settings.recentUseHours = 0;
    return request;
}

// A live manifest that cannot be read, or in a format this build does not
// know, may list anything: no trim nor clear removes entries of its store.
void TestUnreadableManifest(fs::path const& base)
{
    const auto root = base / "unreadable";
    const auto store = root / "v2";
    write(store / "Old.tx.exr");
    Age(store / "Old.tx.exr", 100);
    const std::string id = "b000000000000001";
    LiveManifest other(store / ".sessions" / (id + ".manifest"), "prism-cache-manifest 2\nU Other.tx.exr\n");
    auto info = Find(prism::cache::ListManifests(store), id);
    check(info && info->live && !info->readable, "a live manifest of an unknown format is live and unreadable");
    prism::cache::ManifestFollower follower(store);
    std::unordered_set<std::string> entries;
    check(!follower.Refresh(&entries), "the follower reports it unreadable");
    prism::cache::RunTrim(ExpiryTrim(store));
    check(fs::exists(store / "Old.tx.exr"), "a trim keeps the store's entries while it is live");
    const auto cleared = prism::cache::ClearUnlocked(prism::cache::Kind::All, root);
    check(fs::exists(store / "Old.tx.exr") && cleared.skippedLocked >= 1, "a clear keeps them too");
    other.close();
    prism::cache::RunTrim(ExpiryTrim(store));
    check(!fs::exists(store / "Old.tx.exr"), "once it is dead the entry expires");
}

// Incremental reads: only what live manifests appended since, complete lines
// only, sessions made after the first read, this process's own listing from
// memory; a dead manifest protects nothing.
void TestFollower(fs::path const& base)
{
    const auto store = base / "follow" / "v2";
    fs::create_directories(store / ".sessions");
    LiveManifest a(store / ".sessions" / "c000000000000001.manifest", Header() + "U a1\n");
    prism::cache::ManifestFollower follower(store);
    std::unordered_set<std::string> entries;
    check(follower.Refresh(&entries) && entries.contains("a1"), "the first refresh reads a live manifest");
    a.append("U a2\nS a3\nU par");
    entries.clear();
    check(follower.Refresh(&entries) && entries.contains("a2") && entries.contains("a3") && !entries.contains("a1") &&
              !entries.contains("par"),
          "a refresh reads only the complete lines appended since");
    a.append("tial\n");
    entries.clear();
    follower.Refresh(&entries);
    check(entries.size() == 1 && entries.contains("partial"), "a line completed later is read whole");
    LiveManifest b(store / ".sessions" / "c000000000000002.manifest", Header() + "U b1\n");
    write(store / ".sessions" / "c000000000000003.manifest", Header() + "U dead1\n");
    prism::cache::OpenSession(store);
    prism::cache::Use(store / "own1");
    entries.clear();
    follower.Refresh(&entries);
    check(entries.contains("b1"), "a session made after the first refresh is read");
    check(entries.contains("own1"), "this process's own listing is read from memory");
    check(!entries.contains("dead1"), "a dead manifest protects nothing");
}

// A release that cannot write its stamps keeps the manifest, unlocked, for
// the next trim to fold.
void TestReleaseKeepsManifest(fs::path const& base)
{
    const auto store = base / "keep" / "v2";
    prism::cache::OpenSession(store);
    prism::cache::Use(store / "K.tx.exr");
    const std::string id = prism::cache::SessionId();
    const auto manifest = OwnManifest(store);
    prism::cache::ReleaseSessions([&](fs::path const& released, ManifestInfo const&) {
        std::error_code ec;
        return !fs::equivalent(released, store, ec);
    });
    auto info = Find(prism::cache::ListManifests(store), id);
    check(fs::exists(manifest) && info && !info->live && count(info->used, "K.tx.exr") == 1,
          "a manifest whose stamps were not written stays, dead, with its entries");
    if (info) prism::cache::RemoveDeadManifest(*info);
}

void TestNetworkFileSystem(fs::path const& base)
{
    check(!prism::cache::OnNetworkFileSystem(base), "a local folder is not on a network file system");
#ifdef _WIN32
    check(prism::cache::OnNetworkFileSystem(fs::path(L"\\\\server\\share\\cache")), "a share is");
#endif
    const auto store = base / "network" / "v2";
    prism::cache::OpenSession(store);
    write(store / "Old.tx.exr", std::string(1024, 'x'));
    Age(store / "Old.tx.exr", 100);
    prism::cache::testing::SetNetworkFileSystem([](fs::path const&) { return true; });
    bool exhausted = true;
    const uint64_t freed = prism::cache::EvictForSpace(store / "New.tx.exr", 1, &exhausted);
    check(freed == 0 && !exhausted && fs::exists(store / "Old.tx.exr"),
          "no floor eviction on a network file system");
    prism::cache::testing::SetNetworkFileSystem({});
}

#ifdef _WIN32
// A reader that does not share deletion (a scanner) holds the usage index for
// a moment: the replacing write waits for it instead of failing.
void TestUsageIndexReplace(fs::path const& base)
{
    const auto store = base / "index" / "v2";
    fs::create_directories(store);
    prism::cache::UsageIndex index;
    index.lastRunSeconds = 5;
    check(prism::cache::WriteUsageIndex(store, index), "the usage index is written");
    HANDLE reader = CreateFileW((store / prism::cache::kUsageIndexFile).c_str(), GENERIC_READ, FILE_SHARE_READ,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(reader != INVALID_HANDLE_VALUE, "a reader holds it");
    std::thread closer([reader] {
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        CloseHandle(reader);
    });
    index.lastRunSeconds = 7;
    const bool written = prism::cache::WriteUsageIndex(store, index);
    closer.join();
    prism::cache::UsageIndex read;
    check(written && prism::cache::ReadUsageIndex(store, &read) && read.lastRunSeconds == 7,
          "the replacement waits for the reader");
}
#endif

#ifndef _WIN32
// A child after fork opens a manifest of its own and leaves its parent's.
void TestFork(fs::path const& store)
{
    prism::cache::OpenSession(store);
    const std::string parent = prism::cache::SessionId();
    const auto parentManifest = OwnManifest(store);
    const pid_t child = fork();
    if (child == 0) {
        int result = 0;
        if (prism::cache::SessionId() == parent) result |= 1;
        prism::cache::Use(store / "child.tx.exr");
        auto own = Find(prism::cache::ListManifests(store), prism::cache::SessionId());
        if (!own || !own->live || count(own->used, "child.tx.exr") != 1) result |= 2;
        auto theirs = Find(prism::cache::ListManifests(store), parent);
        if (!theirs || !theirs->live || theirs->own) result |= 4;
        prism::cache::ReleaseSessions();
        if (!fs::exists(parentManifest)) result |= 8;
        _exit(result);
    }
    int status = 0;
    waitpid(child, &status, 0);
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "a forked child opens its own manifest (status " + std::to_string(WEXITSTATUS(status)) + ")");
    auto own = Find(prism::cache::ListManifests(store), parent);
    check(own && own->live && fs::exists(parentManifest), "the parent's manifest stays live after the child ends");
}
#endif

} // namespace

int main(int argc, char** argv)
{
    ScopedCacheDir cache("cache_store_test");
    if (argc < 2) {
        std::cerr << "usage: prism_cache_store_test <prism_cache_helper>\n";
        return 1;
    }
    const fs::path helper = argv[1];
    const auto work = cache.path() / "work";
    const auto store = work / "root" / "v2";
    fs::create_directories(store);

    TestVersionedRoot(cache.path());
    TestLocks(work / "locks" / "v2");
    TestUse(store, work / "outside");
    TestTemporaryNames(store);
    TestRelease(store);
    TestDeadManifests(store);
    TestOtherProcess(helper, store, work);
    TestCreationRace(work / "race" / "v2");
    TestLegacy(work);
    TestUnreadableManifest(work);
    TestFollower(work);
    TestNetworkFileSystem(work);
#ifdef _WIN32
    TestUsageIndexReplace(work);
#endif
    TestReleaseKeepsManifest(work);
#ifndef _WIN32
    TestFork(store);
#endif
    prism::cache::ReleaseSessions();
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "cache store: ok\n";
    return 0;
}
