// The persistent caches as a whole (src/cache/cache.h, docs/caches.md): the
// older layout's pin liveness, dead sessions, the one LRU budget over every
// kind, clearing by kind, the per-process temporary root, and the caches
// switched off.
#include "../scoped_cache_dir.h"

#include "cache/cache.h"
#include "cache/store.h"
#include "cache/trim_engine.h"
#include "renderer/renderer_context.h"
#include "core/resource_limits.h"
#include "texture/texture_service.h"

#include <OpenImageIO/imagebuf.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unordered_set>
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

namespace {

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

constexpr uint64_t kMiB = 1024 * 1024;
// A process id nothing uses.
constexpr uint64_t kDeadPid = 2147483000ull;

void write(fs::path const& path, uint64_t bytes, int ageHours = 0, std::string const& text = {})
{
    fs::create_directories(path.parent_path());
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        std::string content = text;
        content.resize(std::max<uint64_t>(bytes, content.size()), 'x');
        out << content;
    }
    if (ageHours) fs::last_write_time(path, fs::file_time_type::clock::now() - std::chrono::hours(ageHours));
}

uint64_t bytesIn(fs::path const& directory)
{
    uint64_t total = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec)) total += it->file_size(ec);
    return total;
}

// A process that lives for a while: for "another live process".
struct Sleeper {
    uint64_t pid = 0;
#ifdef _WIN32
    HANDLE handle = nullptr;
    Sleeper()
    {
        std::wstring command = L"cmd.exe /c ping -n 60 127.0.0.1 >nul";
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION info{};
        if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                           &startup, &info)) {
            handle = info.hProcess;
            pid = info.dwProcessId;
            CloseHandle(info.hThread);
        }
    }
    ~Sleeper()
    {
        if (handle) { TerminateProcess(handle, 0); WaitForSingleObject(handle, 5000); CloseHandle(handle); }
    }
#else
    Sleeper()
    {
        const pid_t child = fork();
        if (child == 0) { execlp("sleep", "sleep", "60", static_cast<char*>(nullptr)); _exit(1); }
        pid = static_cast<uint64_t>(child);
    }
    ~Sleeper() { if (pid) { kill(static_cast<pid_t>(pid), SIGKILL); waitpid(static_cast<pid_t>(pid), nullptr, 0); } }
#endif
};

std::string pinName(std::string const& key, uint64_t pid) { return key + ".pin." + std::to_string(pid) + ".1"; }

// Pins are what older builds wrote; their liveness decides when the older
// layout may go (store.h LegacyLayoutInUse).
void TestPinLiveness(fs::path const& root)
{
    const auto self = prism::cache::CurrentProcessId();
    write(root / pinName("AAAA", self), 8);
    check(prism::cache::PinIsLive(root / pinName("AAAA", self)), "a pin of this process is live");

    write(root / pinName("BBBB", kDeadPid), 8);
    check(!prism::cache::PinIsLive(root / pinName("BBBB", kDeadPid)), "a pin of a process that does not exist is dead");

    // A reused process id: the pin is older than the process that now has the id.
    write(root / pinName("CCCC", self), 8, 24 * 400);
    check(!prism::cache::PinIsLive(root / pinName("CCCC", self)),
          "a pin older than its process (a reused id) is dead");

    uint64_t pid = 0;
    std::string key;
    check(prism::cache::PinOwner("0027797251B99AEB.pin.146768.26", &pid, &key) && pid == 146768 &&
              key == "0027797251B99AEB", "pin file names parse");
    check(!prism::cache::PinOwner("0027797251B99AEB.tx.exr", &pid, &key), "other names are not pins");
    check(!prism::cache::PinOwner(".pin.12.1", &pid, &key), "a pin has a key");
}

// The stores' locks and manifests for RunTrim: every lock is granted and
// `live` lists the entries a live session uses.
void UseStores(std::vector<std::string> live)
{
    prism::cache::testing::StoreAccess access;
    access.tryTrimLock = [](fs::path const&) -> std::shared_ptr<void> { return std::make_shared<int>(1); };
    access.exclusiveLock = [](fs::path const&, std::chrono::milliseconds) -> std::shared_ptr<void> {
        return std::make_shared<int>(1);
    };
    access.listManifests = [live](fs::path const&) {
        prism::cache::ManifestInfo manifest;
        manifest.id = "live";
        manifest.live = true;
        manifest.used = live;
        return std::vector<prism::cache::ManifestInfo>{manifest};
    };
    access.removeDeadManifest = [](prism::cache::ManifestInfo const&) { return true; };
    access.legacyEntries = [](fs::path const&) { return std::vector<fs::path>{}; };
    access.legacyLayoutInUse = [](fs::path const&) { return false; };
    prism::cache::testing::SetStoreAccess(access);
}

prism::cache::PolicyTrimRequest PoolTrim(fs::path const& store, uint64_t sceneBudget, uint64_t installationBudget)
{
    prism::cache::PolicyTrimRequest request;
    request.cacheStore = store;
    request.settings.budgetBytes = {sceneBudget, installationBudget};
    request.settings.maxAgeDays = {30, 60};
    request.settings.recentUseHours = 0;
    return request;
}

// Each pool has its own budget: textures and material sources against the
// scene budget, shaders and GPU programs against the installation budget;
// abandoned temporaries go; what a live session lists stays.
void TestTrim(fs::path const& base)
{
    const auto store = base / "trim" / "v2";
    write(store / "T0.tx.exr", 4 * kMiB, 100);
    write(store / "T0.gpu", 2 * kMiB, 100);
    write(store / "T1.tx.exr", 4 * kMiB, 99);               // listed by a live session
    write(store / "materials" / "M0.mtlx", 3 * kMiB, 98);
    write(store / "materials" / "M1.png", 3 * kMiB, 97);    // listed by a live session
    write(store / "vulkan" / "S0.spv", 3 * kMiB, 96);
    write(store / "vulkan" / "S1.vkpc", 3 * kMiB, 10);
    write(store / "gpu-programs" / "P0.prog", 3 * kMiB, 95);
    write(store / "materials" / "M2.mtlx", 3 * kMiB, 5);
    write(store / "T2.tx.exr", 4 * kMiB, 1);
    write(store / ("T8." + std::to_string(kDeadPid) + ".7.tmp.exr"), 1 * kMiB, 50);
    UseStores({"T1.tx.exr", "materials/M1.png"});

    std::vector<fs::path> evicted;
    auto request = PoolTrim(store, 8 * kMiB, 4 * kMiB);
    request.evicting = [&](fs::path const& path) { evicted.push_back(path.filename()); };
    const auto result = prism::cache::RunTrim(request);
    const size_t scene = size_t(prism::cache::Pool::Scene), installation = size_t(prism::cache::Pool::Installation);

    check(!fs::exists(store / ("T8." + std::to_string(kDeadPid) + ".7.tmp.exr")),
          "the abandoned temporary of a dead process was removed");
    check(fs::exists(store / "T1.tx.exr") && fs::exists(store / "materials" / "M1.png"),
          "files a live session lists stay");
    check(!fs::exists(store / "T0.gpu") && !fs::exists(store / "T0.tx.exr") &&
              !fs::exists(store / "materials" / "M0.mtlx"), "the least recently used scene files go");
    check(fs::exists(store / "materials" / "M2.mtlx") && fs::exists(store / "T2.tx.exr"), "newer scene files stay");
    check(!fs::exists(store / "vulkan" / "S0.spv") && !fs::exists(store / "gpu-programs" / "P0.prog") &&
              fs::exists(store / "vulkan" / "S1.vkpc"), "the installation pool trims to its own budget");
    check(result.lockedBytes[scene] == 7 * kMiB, "locked bytes are counted apart");
    check(result.bytesAfter[scene] - result.lockedBytes[scene] <= 8 * kMiB &&
              result.bytesAfter[installation] <= 4 * kMiB, "both pools are within their budgets");
    check(evicted.size() == result.filesRemoved && result.filesRemoved == 6,
          "the eviction callback saw every removed file");
}

// Over budget, GPU texture copies go before anything else (they are made
// again from their .tx.exr), even recent ones; locked copies stay.
void TestGpuCopiesFirst(fs::path const& base)
{
    const auto store = base / "gpu-first" / "v2";
    write(store / "OLD.tx.exr", 4 * kMiB, 100);
    write(store / "NEW.tx.exr", 4 * kMiB, 0);
    write(store / "NEW.gpu", 3 * kMiB, 0);
    write(store / "USED.gpu", 3 * kMiB, 150);
    UseStores({"USED.gpu"});
    auto request = PoolTrim(store, 8 * kMiB, 100 * kMiB);
    const auto result = prism::cache::RunTrim(request);
    check(!fs::exists(store / "NEW.gpu") && result.gpuCopiesRemoved == 1,
          "an unlocked GPU copy is evicted before older prepared textures");
    check(fs::exists(store / "OLD.tx.exr") && fs::exists(store / "NEW.tx.exr"),
          "prepared textures stay while GPU copies can go");
    check(fs::exists(store / "USED.gpu"), "a locked GPU copy stays");
    // Further over budget, the prepared textures go oldest first after the copies.
    request.settings.budgetBytes[size_t(prism::cache::Pool::Scene)] = 5 * kMiB;
    const auto second = prism::cache::RunTrim(request);
    check(!fs::exists(store / "OLD.tx.exr") && fs::exists(store / "NEW.tx.exr") && second.gpuCopiesRemoved == 0,
          "after the GPU copies, the oldest prepared texture goes");
    prism::cache::testing::SetStoreAccess({});
}

// Sessions of exited processes never protect anything: a store full of
// their manifests (and an older layout full of their pins) is all dead, and
// the manifests go. (The stale-pin bug: on Windows a pin whose process could
// not be opened counted as live, so such a cache could never be trimmed.)
void TestStalePinsDoNotBlock(fs::path const& base)
{
    const auto store = base / "stale" / prism::cache::kStoreFolder;
    for (int i = 0; i < 40; ++i) {
        const std::string key = "K" + std::to_string(i);
        write(store / (key + ".tx.exr"), 1 * kMiB, 48 + i);
        char id[17];
        std::snprintf(id, sizeof(id), "c%015d", i);
        write(store / prism::cache::kSessionsFolder / (std::string(id) + prism::cache::kManifestExtension), 0, 48 + i,
              std::string(prism::cache::kManifestHeader) + "\npid " + std::to_string(kDeadPid + i % 3) +
                  "\nstarted 1\nU " + key + ".tx.exr\n");
        write(base / "stale" / pinName(key, kDeadPid + i % 3), 8, 48 + i);
    }
    auto manifests = prism::cache::ListManifests(store);
    check(manifests.size() == 40, "the manifests are listed");
    check(std::none_of(manifests.begin(), manifests.end(), [](auto const& m) { return m.live; }),
          "manifests of exited processes are dead");
    check(!prism::cache::LegacyLayoutInUse(base / "stale"), "pins of exited processes keep no older layout");
    {
        auto lock = prism::cache::StoreLock::Root(store, prism::cache::StoreLock::Mode::Exclusive,
                                                  std::chrono::seconds(1));
        check(lock.owns(), "the store's lock");
        unsigned removed = 0;
        for (auto const& manifest : manifests) removed += prism::cache::RemoveDeadManifest(manifest) ? 1 : 0;
        check(removed == 40, "every dead manifest is removed");
    }
    check(prism::cache::ListManifests(store).empty(), "none is left");
}

// Clearing against the stores and the sessions' manifests is tested in
// cache_settings.cpp; the kind names here.
void TestClear(fs::path const&)
{
    prism::cache::Kind kind;
    check(prism::cache::ParseKind("shaders", &kind) && kind == prism::cache::Kind::Shaders &&
              !prism::cache::ParseKind("texture", &kind), "kinds parse");
}

void TestTemporaryRoot()
{
    // Unversioned and outside every store: nothing there is listed in a manifest.
    const auto temporaryRoot = prism::cache::TemporaryRoot();
    check(temporaryRoot.filename() != prism::cache::kStoreFolder &&
              prism::cache::StoreContaining(temporaryRoot / "T.tx.exr").empty(),
          "the temporary root is no store");
    prism::cache::Use(temporaryRoot / "T.tx.exr");
    check(!fs::exists(temporaryRoot / prism::cache::kSessionsFolder), "and gets no sessions");

    // A crash left a folder of a process that no longer exists.
    const auto stale = prism::cache::TemporaryRoot().parent_path() / (std::to_string(kDeadPid) + "-1234");
    fs::create_directories(stale);
    write(stale / "leftover.bin", 100);
    const auto root = prism::cache::TemporaryRoot();
    check(fs::is_directory(root), "the temporary root exists");
    prism::cache::SweepTemporaryRoots();
    check(!fs::exists(stale), "the temporary folder of a dead process was swept");
    check(fs::is_directory(root), "the live one stays");
    prism::cache::RemoveTemporaryRoot();
    check(!fs::exists(root), "the temporary root is removed on request");
}

// The caches off: nothing in the persistent folders.
void TestCacheOff(fs::path const& persistent)
{
    const auto store = prism::cache::StoreOf(persistent);
    check(prism::cache::Enabled() && prism::cache::Root() == store, "the caches are on by default, in <root>/v2");
    prism::RendererOptions on;
    on.cacheEnabled = true;
    auto first = std::make_unique<prism::RendererContext>(on);
    check(prism::cache::Enabled(), "a renderer that asks for the caches leaves them on");
    const auto manifest = store / prism::cache::kSessionsFolder /
                          (prism::cache::SessionId() + prism::cache::kManifestExtension);
    // The manifest waits for the first use of the store (cache.h, "First use").
    if (!prism::cache::Started())
        check(!fs::exists(manifest), "a renderer alone opens no manifest");
    prism::cache::Use(store / "FirstUse.tx.exr");
    check(fs::exists(manifest), "the first use opens this process's manifest in the store");
    check(!fs::exists(persistent / ".sessions"), "and registers nothing in the older layout");

    prism::RendererOptions off;
    off.cacheEnabled = false;
    auto second = std::make_unique<prism::RendererContext>(off);
    check(!prism::cache::Enabled(), "one renderer asking for off turns them off for the process");
    check(prism::cache::Root() != store && prism::cache::Root() == prism::cache::TemporaryRoot(),
          "the root is the temporary folder while off");
    check(prism::cache::ShaderRoot() == prism::cache::TemporaryRoot(), "so is the shader root");
    check(second->materialSettings().cacheDirectory == prism::cache::TemporaryRoot(),
          "materials publish into the temporary folder");

    // A texture prepared while off lands in the temporary folder only.
    const auto before = bytesIn(persistent);
    const auto temporary = prism::cache::TemporaryRoot();
    {
        prism::TextureServiceOptions options = prism::TextureServiceOptions::For(second->options());
        auto service = prism::TextureService::Create(options);
        OIIO::ImageSpec spec(4, 4, 3, OIIO::TypeDesc::FLOAT);
        OIIO::ImageBuf image(spec);
        std::array<float, 48> pixels{};
        for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = float(i) / 48.0f;
        image.set_pixels(OIIO::ROI(0, 4, 0, 4, 0, 1, 0, 3), OIIO::TypeDesc::FLOAT, pixels.data());
        prism::TexturePrepareOptions prepare;
        auto resource = service->prepare(image, prepare);
        check(resource && resource->preparedPath().parent_path() == temporary,
              "a texture prepared while off goes to the temporary folder");
        check(bytesIn(temporary) > 0, "the temporary folder holds it");
    }
    check(bytesIn(persistent) == before, "the persistent folder is untouched while off");

    // The second renderer going away turns the caches back on; nothing was warned twice.
    second.reset();
    check(prism::cache::Enabled(), "the caches are on again once the renderer that asked for off is gone");
    prism::cache::RemoveTemporaryRoot();

    // A renderer can change its request.
    first->setCacheEnabled(false);
    check(!prism::cache::Enabled() && first->cacheEnabled() == false, "setCacheEnabled(false) turns them off");
    first->setCacheEnabled(true);
    check(prism::cache::Enabled(), "setCacheEnabled(true) turns them on");
    first.reset();
    prism::cache::RemoveTemporaryRoot();
}

} // namespace

int main()
{
    ScopedCacheDir cache("cache_test");
    const auto base = cache.path() / "work";
    fs::create_directories(base);
    TestPinLiveness(base / "pins");
    TestTrim(base);
    TestStalePinsDoNotBlock(base);
    TestGpuCopiesFirst(base);
    TestClear(base);
    TestTemporaryRoot();
    TestCacheOff(cache.path());
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "cache test passed\n";
    return 0;
}
