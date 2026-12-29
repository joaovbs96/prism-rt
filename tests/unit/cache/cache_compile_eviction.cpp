// Files that a trim for the free-space floor (src/cache/disk_guard.h) must
// leave while they are in use, though they are no cache entries yet: the
// source and the output of a shader compile, a converted document and the
// tiles of a UDIM texture before their rename. PRISM_CACHE_MIN_FREE_GB puts the floor above any disk's free
// space. This program stands in for DXC, so the trims run at a known point of
// the compile: one of this process, then one of another process that shares
// the cache. Both still remove what an ended process left.
//
//   prism_cache_compile_eviction_test         the test
//   prism_cache_compile_eviction_test evict   the other process: one write
#include "../scoped_cache_dir.h"

#include "cache/cache.h"
#include "cache/disk_guard.h"
#include "cache/store.h"
#include "cache/trim_engine.h"
#include "device/gpu/hlsl_compiler.h"
#include "material/materialx/cached_document.h"
#include "material/materialx/material_udim.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace prism::device::gpu;

constexpr const char* kSignals = "PRISM_TEST_COMPILER_SIGNALS";

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

void SetEnvironment(const char* name, std::string const& value)
{
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

bool WaitFor(fs::path const& file)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (!fs::exists(file)) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

// DXC's part: says that it runs, waits, then reads the source and writes it
// as its output.
int Compile(fs::path const& signals, fs::path const& input, fs::path const& output)
{
    std::ofstream(signals / "running") << '1';
    if (!WaitFor(signals / "continue")) return 3;
    std::ifstream in(input, std::ios::binary);
    if (!in) {
        std::cerr << "No such file\n";
        return 2;
    }
    std::ofstream(output, std::ios::binary) << in.rdbuf();
    return 0;
}

// A write that asks for more room than all the test's files give back.
void Evict()
{
    (void)prism::cache::BeginWrite(ShaderCacheDirectory("vulkan") / "new.spv", uint64_t(1) << 30,
                                   prism::cache::WriteClass::Optional);
}

std::vector<fs::path> Sources(fs::path const& folder)
{
    std::vector<fs::path> found;
    for (auto const& entry : fs::directory_iterator(folder))
        if (entry.path().extension() == ".hlsl") found.push_back(entry.path());
    return found;
}

// Tiles published while trims for the floor follow each other without a
// pause. They are large, so that a trim falls into each copy, and none has
// the number of a running process, which a trim could take for its owner.
void CheckUdimTiles(fs::path const& sources)
{
    fs::create_directories(sources);
    std::vector<std::pair<int, std::shared_ptr<const prism::materialx::ResolvedMaterialResource>>> tiles;
    for (int tile = 1001; tile < 2000 && tiles.size() < 4; ++tile) {
        bool running = false;
        (void)prism::cache::ProcessStartTicks(uint64_t(tile), &running);
        if (running) continue;
        auto resource = std::make_shared<prism::materialx::ResolvedMaterialResource>();
        resource->path = sources / (std::to_string(tile) + ".png");
        resource->fingerprint = "tile" + std::to_string(tile);
        std::ofstream out(resource->path, std::ios::binary);
        const std::vector<char> block(size_t(1) << 20, char(tile));
        for (int i = 0; i < 48; ++i) out.write(block.data(), std::streamsize(block.size()));
        tiles.emplace_back(tile, std::move(resource));
    }
    check(tiles.size() == 4, "four tile numbers that are no process");

    const fs::path materials = prism::cache::Root() / "materials";
    fs::create_directories(materials);
    std::atomic<bool> stop{false};
    std::atomic<int> trims{0};
    std::thread trimmer([&] {
        while (!stop) {
            prism::cache::EvictForSpace(materials / "x.png", uint64_t(1) << 30);
            ++trims;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    while (!trims) std::this_thread::yield();
    const auto published = prism::materialx::PublishMaterialUdim(tiles, materials);
    stop = true;
    trimmer.join();
    check(!published.mdlPath.empty() && published.tiles.size() == tiles.size(),
          "every tile is published while the cache is trimmed");
}

} // namespace

int main(int argc, char** argv)
{
    const char* signalFolder = std::getenv(kSignals);
    if (argc > 1 && std::string(argv[1]) == "evict") {
        Evict();
        return 0;
    }
    if (argc > 2 && signalFolder) {
        for (int i = 1; i + 2 < argc; ++i)
            if (std::string(argv[i]) == "-Fo") return Compile(signalFolder, argv[i + 2], argv[i + 1]);
        return 4;
    }

    ScopedCacheDir cache("compile-eviction");
    const fs::path self = fs::absolute(argv[0]);
    const fs::path signals = cache.path() / "signals";
    fs::create_directories(signals);
    SetEnvironment(kSignals, signals.string());
    SetEnvironment("PRISM_DXC", self.string());
    SetEnvironment("PRISM_CACHE_MIN_FREE_GB", "1000000");

    const fs::path folder = ShaderCacheDirectory("vulkan");
    const fs::path abandoned = folder / "abandoned.hlsl";
    auto abandon = [&] { std::ofstream(abandoned) << "left by a process that ended"; };

    const std::string source = "a shader";
    std::vector<char> binary;
    std::string error;
    bool compiled = false;
    std::thread compile([&] { compiled = CompileHlsl(source, HlslTarget::Dxil, folder, &binary, &error); });
    check(WaitFor(signals / "running"), "the compiler starts");
    const auto inUse = Sources(folder);
    // Thread ids and serials repeat between processes.
    check(inUse.size() == 1 && inUse[0].filename().string().find(
              "." + std::to_string(prism::cache::CurrentProcessId()) + ".") != std::string::npos,
          "one source is being compiled, under a name of this process");

    abandon();
    Evict();
    check(!fs::exists(abandoned), "a trim of this process removes an abandoned source");
    check(Sources(folder) == inUse, "a trim of this process leaves the source in use");

    abandon();
    std::string command = "\"" + self.string() + "\" evict";
#ifdef _WIN32
    command = "\"" + command + "\""; // cmd.exe drops the outer pair
#endif
    check(std::system(command.c_str()) == 0, "the other process runs");
    check(!fs::exists(abandoned), "a trim of another process removes an abandoned source");
    check(Sources(folder) == inUse, "a trim of another process leaves the source in use");

    std::ofstream(signals / "continue") << '1';
    compile.join();
    check(compiled, "the compile succeeds: " + error);
    check(std::string(binary.begin(), binary.end()).ends_with(source), "the compiler read the whole source");
    check(Sources(folder).empty(), "the compile leaves no source");

    // A converted document is listed under the name it is written to first.
    std::mutex mutex;
    bool stagingListed = false;
    prism::cache::testing::SetUseHook([&](fs::path const& path) {
        std::lock_guard lock(mutex);
        if (path.filename().string().find(".mtlx.tmp-") != std::string::npos) stagingListed = true;
    });
    prism::materialx::PublishMaterialXDocument("<materialx version=\"1.39\"/>\n", prism::cache::Root() / "materials");
    prism::cache::testing::SetUseHook({});
    check(stagingListed, "a converted document is listed before its rename");

    CheckUdimTiles(cache.path() / "tiles");

    prism::cache::ReleaseSessions();
    if (failures) return 1;
    std::cout << "cache compile eviction: ok\n";
    return 0;
}
