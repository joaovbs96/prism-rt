#include "material/materialx/cached_document.h"
#include "material/materialx/resolved_resource.h"

#include "../waiting_loop.h"
#include "cache/store.h"
#include "core/internal_export.h"

#include <pxr/base/plug/registry.h>
#include <pxr/usd/ar/defineResolver.h>
#include <pxr/usd/ar/inMemoryAsset.h>
#include <pxr/usd/ar/writableAsset.h>

#include <chrono>
#include <atomic>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

#ifdef _WIN32
// Declared in usd/material_service/material_service_impl.h.
namespace prism::materials::service_detail {
PRISM_USD_INTERNAL_API bool PublishImmutableText(std::filesystem::path const &cacheDir, std::string const &key,
                                                 std::string const &text, std::filesystem::path *published);
}
#endif

PXR_NAMESPACE_OPEN_SCOPE

// Serves "loops:" assets from memory, after what the test makes an open do.
class PrismLoopResolver final : public ArResolver {
public:
    static inline std::function<void(std::string const &)> opening;

protected:
    std::string _CreateIdentifier(std::string const &path, ArResolvedPath const &) const override { return path; }
    std::string _CreateIdentifierForNewAsset(std::string const &path, ArResolvedPath const &) const override
    {
        return path;
    }
    ArResolvedPath _Resolve(std::string const &path) const override { return ArResolvedPath(path); }
    ArResolvedPath _ResolveForNewAsset(std::string const &path) const override { return ArResolvedPath(path); }
    std::shared_ptr<ArAsset> _OpenAsset(ArResolvedPath const &path) const override
    {
        if (opening) opening(path.GetPathString());
        auto bytes = std::make_shared<std::string>("bytes of " + path.GetPathString());
        return ArInMemoryAsset::FromBuffer(std::shared_ptr<char const>(bytes, bytes->data()), bytes->size());
    }
    std::shared_ptr<ArWritableAsset> _OpenAssetForWrite(ArResolvedPath const &, WriteMode) const override
    {
        return nullptr;
    }
};
AR_DEFINE_RESOLVER(PrismLoopResolver, ArResolver);

PXR_NAMESPACE_CLOSE_SCOPE

namespace {
void require(bool condition, char const *message)
{
    if (!condition) throw std::runtime_error(message);
}

std::string readBytes(std::filesystem::path const &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void writeBytes(std::filesystem::path const &path, std::string const &value)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out || !out.write(value.data(), static_cast<std::streamsize>(value.size())))
        throw std::runtime_error("cannot write resource fixture: " + path.string());
}

void setCacheEnvironment(std::filesystem::path const &path)
{
#ifdef _WIN32
    _putenv_s("PRISM_CACHE_DIR", path.string().c_str());
#else
    setenv("PRISM_CACHE_DIR", path.string().c_str(), 1);
#endif
}

PXR_NS::ArResolvedPath resolve(std::filesystem::path const &path)
{
    const auto result = PXR_NS::ArGetResolver().Resolve(path.string());
    if (result.empty()) throw std::runtime_error("filesystem resolver did not resolve fixture: " + path.string());
    return result;
}

std::filesystem::path uniqueRoot(char const *stem)
{
    return std::filesystem::temp_directory_path() /
        (stem + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
}

#ifdef _WIN32
// Whether a second publisher of a document gets through while the first is
// between its look at the cache and its rename.
bool publishersOverlap(std::function<std::filesystem::path()> const &publish)
{
    std::atomic<int> uses{0};
    std::future<std::filesystem::path> second;
    bool overlap = false;
    prism::cache::testing::SetUseHook([&](std::filesystem::path const &) {
        // A publisher lists the document before that look and before it writes.
        if (++uses != 2) return;
        second = std::async(std::launch::async, publish);
        overlap = second.wait_for(std::chrono::milliseconds(200)) == std::future_status::ready;
    });
    const auto first = publish();
    prism::cache::testing::SetUseHook({});
    require(second.valid() && second.get() == first && std::filesystem::exists(first),
            "two publishers of one document returned different files");
    return overlap;
}
#endif

// Must come before the first use of the resolver, which collects the URI schemes.
void registerLoopResolver(std::filesystem::path const &folder)
{
    std::filesystem::create_directories(folder);
    writeBytes(folder / "plugInfo.json", R"({"Plugins": [{"Name": "prismLoopResolver", "Type": "resource",
        "Root": ".", "ResourcePath": ".",
        "Info": {"Types": {"PrismLoopResolver": {"bases": ["ArResolver"], "uriSchemes": ["loops"]}}}}]})");
    PXR_NS::PlugRegistry::GetInstance().RegisterPlugins(folder.generic_string());
}

// Threads that read the resolver timestamps of their own files at the same
// moment, as the first time stamps are read in the process (texture prefetch
// workers do): every reader keys its file by the timestamp's bits.
int concurrentReaders()
{
    const auto root = uniqueRoot("prism-resolved-readers-");
    std::filesystem::create_directories(root);
    struct RemoveRoot {
        std::filesystem::path path;
        ~RemoveRoot() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } removeRoot{root};
    constexpr int kReaders = 32;
    std::vector<PXR_NS::ArResolvedPath> paths;
    for (int i = 0; i < kReaders; ++i) {
        const auto file = root / ("t" + std::to_string(i) + ".ppm");
        writeBytes(file, "P6\n1 1\n255\n" + std::string(3, char(i)));
        paths.push_back(resolve(file));
    }
    const PXR_NS::ArResolverContext context;
    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::vector<std::string> keys(kReaders);
    std::vector<std::thread> threads;
    for (int i = 0; i < kReaders; ++i)
        threads.emplace_back([&, i] {
            ready.fetch_add(1, std::memory_order_acq_rel);
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            keys[size_t(i)] = prism::materialx::ArResourceReader(paths[size_t(i)], context).modification;
        });
    while (ready.load(std::memory_order_acquire) != kReaders) std::this_thread::yield();
    start.store(true, std::memory_order_release);
    for (auto &thread : threads) thread.join();
    for (int i = 0; i < kReaders; ++i) {
        const auto stamp = PXR_NS::ArGetResolver().GetModificationTimestamp(
            paths[size_t(i)].GetPathString(), paths[size_t(i)]);
        require(stamp.IsValid() && keys[size_t(i)] == prism::materialx::TimestampKey(stamp.GetTime()),
                "a concurrent reader's timestamp key differs from the resolver's timestamp");
    }
    return 0;
}

// Runs concurrentReaders in `rounds` fresh processes (the C library's
// conversion tables are built once per process).
int stressReaders(char const *self, int rounds)
{
    std::string command = std::string("\"") + self + "\" --concurrent-readers";
#ifdef _WIN32
    command = "\"" + command + "\"";
#endif
    for (int i = 0; i < rounds; ++i)
        if (std::system(command.c_str()) != 0) {
            std::cerr << "concurrent timestamp readers failed in round " << i + 1 << '\n';
            return 1;
        }
    std::cout << "concurrent timestamp readers passed " << rounds << " rounds\n";
    return 0;
}
}

int main(int argc, char **argv)
{
    try {
        if (argc > 1 && std::string(argv[1]) == "--concurrent-readers") return concurrentReaders();
        if (argc > 2 && std::string(argv[1]) == "--stress") return stressReaders(argv[0], std::atoi(argv[2]));

        // Timestamps key resources by the bits of their double, without
        // floating-point formatting.
        require(prism::materialx::TimestampKey(1.5) == "3ff8000000000000" &&
                    prism::materialx::TimestampKey(1764567890.25) != prism::materialx::TimestampKey(1764567890.5),
                "timestamp key is not the double's bits in hex");

        const auto root = std::filesystem::temp_directory_path() /
            ("prism-resolved-resource-test-" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
        const auto cache = root / "cache";
        std::filesystem::create_directories(root);
        // The fixtures and the cache go when the test ends, also when it fails.
        struct RemoveRoot {
            std::filesystem::path path;
            ~RemoveRoot() { std::error_code ec; std::filesystem::remove_all(path, ec); }
        } removeRoot{root};
        setCacheEnvironment(root / "texture-cache");
        registerLoopResolver(root / "resolver");
        const PXR_NS::ArResolverContext context;
        const std::string version = "asset-revision-1";

        const auto retainedSource = root / "retained.mtlx";
        writeBytes(retainedSource, "<materialx version=\"1.38\"/>\n");
        const auto retainedPath = resolve(retainedSource);
        const auto retainedStatsBefore = prism::materialx::GetResolvedMaterialResourceStats();
        auto first = prism::materialx::PrepareMaterialResource(
            retainedPath, context, version, cache, ".mtlx");
        const auto retainedSize = std::filesystem::file_size(retainedSource);
        require(first.resource && first.bytesRead == retainedSize,
                "first request did not report its source bytes");
        const auto retainedStatsAfterFirst = prism::materialx::GetResolvedMaterialResourceStats();
        require(retainedStatsAfterFirst.sourceReadCalls - retainedStatsBefore.sourceReadCalls == 1 &&
                retainedStatsAfterFirst.sourceHashCalls - retainedStatsBefore.sourceHashCalls == 1 &&
                retainedStatsAfterFirst.sourceBytesRead - retainedStatsBefore.sourceBytesRead == retainedSize,
                "first retained-resource request counters did not record one read/hash and its bytes");
        auto retained = prism::materialx::PrepareMaterialResource(
            retainedPath, context, version, cache, ".mtlx");
        require(retained.resource == first.resource && retained.bytesRead == 0,
                "retained same-version request reread the asset");
        const auto retainedStatsAfterHit = prism::materialx::GetResolvedMaterialResourceStats();
        require(retainedStatsAfterHit.sourceReadCalls == retainedStatsAfterFirst.sourceReadCalls &&
                retainedStatsAfterHit.sourceHashCalls == retainedStatsAfterFirst.sourceHashCalls &&
                retainedStatsAfterHit.sourceBytesRead == retainedStatsAfterFirst.sourceBytesRead,
                "retained same-version request incremented source read/hash counters");

        // Plain-file readers (glTF, OBJ) key and publish a file as USD's
        // default resolver does.
        require(PXR_NS::ArResolverContext().GetDebugString() == prism::materialx::kFileResolverIdentity,
                "the plain-file resolver identity differs from the default Ar context's");
        const auto plainSource = root / "plain.mtlx";
        writeBytes(plainSource, "<materialx name=\"plain\"/>\n");
        const auto viaFile = prism::materialx::PrepareMaterialResource(
            prism::materialx::FileResourceReader(std::filesystem::absolute(plainSource)), "", cache, ".mtlx");
        const auto viaAr = prism::materialx::PrepareMaterialResource(
            PXR_NS::ArResolvedPath(std::filesystem::absolute(plainSource).string()), PXR_NS::ArResolverContext(), "",
            cache, ".mtlx");
        require(viaFile.resource && viaAr.resource && viaFile.bytesRead == std::filesystem::file_size(plainSource) &&
                    viaFile.resource->path == viaAr.resource->path &&
                    viaFile.resource->fingerprint == viaAr.resource->fingerprint,
                "a plain-file reader published a file differently from the Ar reader");
        bool missingThrew = false;
        try {
            (void)prism::materialx::PrepareMaterialResource(
                prism::materialx::FileResourceReader(root / "missing.png"), "", cache, ".png");
        } catch (std::exception const &) { missingThrew = true; }
        require(missingThrew, "a missing plain file did not fail");

        // A file inside a package: its extension comes without the bracket, so
        // that image readers find it, also in nested packages.
        {
            using prism::materialx::ImageExtensionFor;
            const std::string webp("RIFF\0\0\0\0WEBP", 12);
            require(ImageExtensionFor(".webp]", webp.data(), webp.size()) == ".webp" &&
                        ImageExtensionFor(".TGA]]", webp.data(), webp.size()) == ".TGA" &&
                        ImageExtensionFor(".bmp", webp.data(), webp.size()) == ".bmp" &&
                        ImageExtensionFor("]", webp.data(), webp.size()).empty(),
                    "a packaged image kept the package's bracket in its extension");
            const auto packaged = prism::materialx::PublishMaterialResourceBytes(
                webp.data(), webp.size(), ".webp]", cache);
            require(packaged->path.extension() == ".webp", "a packaged image was published under another extension");
        }

        // The bytes of an asset keep it alive: a resolver's buffer may point
        // into the asset without owning it.
        {
            struct Asset final : PXR_NS::ArAsset {
                std::string data;
                bool readable = true;
                size_t GetSize() const override { return data.size(); }
                std::shared_ptr<const char> GetBuffer() const override
                {
                    return readable ? std::shared_ptr<const char>(data.data(), [](const char*) {}) : nullptr;
                }
                size_t Read(void*, size_t, size_t) const override { return 0; }
                std::pair<FILE*, size_t> GetFileUnsafe() const override { return {nullptr, 0}; }
            };
            auto asset = std::make_shared<Asset>();
            asset->data = "pixels";
            const std::weak_ptr<Asset> watch = asset;
            auto bytes = prism::materialx::AssetBytes(asset);
            asset.reset();
            require(!watch.expired() && bytes.first && std::string(bytes.first.get(), bytes.second) == "pixels",
                    "the asset was freed while its bytes were in use");
            bytes = {};
            require(watch.expired(), "the asset outlived its bytes");
            asset = std::make_shared<Asset>();
            asset->readable = false;
            require(!prism::materialx::AssetBytes(asset).first, "an asset without a buffer gave one");
        }

        // A published resource the cache already holds is listed before it is
        // looked at: a trim between the look and the listing could otherwise
        // remove it. The hook removes it as it is listed (as such a trim
        // would have just before); listed first, the publisher then finds it
        // missing and writes it again.
        {
            const std::string bytes = "P6\n1 1\n255\nabc";
            const auto published = prism::materialx::PublishMaterialResourceBytes(
                bytes.data(), bytes.size(), ".ppm", cache);
            require(std::filesystem::exists(published->path), "an in-memory resource was not published");
            bool removed = false;
            prism::cache::testing::SetUseHook([&](std::filesystem::path const &path) {
                if (removed || path != published->path) return;
                removed = true;
                std::error_code ec;
                std::filesystem::remove(path, ec);
            });
            const auto again = prism::materialx::PublishMaterialResourceBytes(
                bytes.data(), bytes.size(), ".ppm", cache);
            prism::cache::testing::SetUseHook({});
            require(removed && std::filesystem::exists(again->path),
                    "a cached resource removed before its listing was returned missing");
        }

#ifdef _WIN32
        // Publishers of one document take turns, in one process as in several:
        // plain opens of its name fail while a rename creates or replaces it.
        {
            const auto documents = root / "documents";
            const std::string xml = "<materialx version=\"1.39\"/>\n";
            require(!publishersOverlap([&] { return prism::materialx::PublishMaterialXDocument(xml, documents); }),
                    "a converted document was published twice at the same time");
            require(!publishersOverlap([&] {
                        std::filesystem::path path;
                        require(prism::materials::service_detail::PublishImmutableText(documents, "usd", xml, &path),
                                "cannot publish a converted USD document");
                        return path;
                    }),
                    "a converted USD document was published twice at the same time");
        }
#endif

        const auto concurrentSource = root / "concurrent.mtlx";
        writeBytes(concurrentSource, "<materialx name=\"shared\">concurrent</materialx>");
        const auto concurrentPath = resolve(concurrentSource);
        const auto concurrentStatsBefore = prism::materialx::GetResolvedMaterialResourceStats();
        constexpr size_t requestCount = 8;
        std::vector<prism::materialx::MaterialResourceResult> results(requestCount);
        std::vector<std::exception_ptr> errors(requestCount);
        std::vector<std::thread> workers;
        std::atomic<size_t> ready{0};
        std::atomic<bool> start{false};
        for (size_t i = 0; i < requestCount; ++i) {
            workers.emplace_back([&, i] {
                ++ready;
                while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
                try {
                    results[i] = prism::materialx::PrepareMaterialResource(
                        concurrentPath, context, version, cache, ".mtlx");
                } catch (...) { errors[i] = std::current_exception(); }
            });
        }
        while (ready.load(std::memory_order_acquire) != requestCount) std::this_thread::yield();
        start.store(true, std::memory_order_release);
        for (auto &worker : workers) worker.join();
        uint64_t concurrentBytesRead = 0;
        for (size_t i = 0; i < requestCount; ++i) {
            if (errors[i]) std::rethrow_exception(errors[i]);
            require(results[i].resource == results.front().resource,
                    "concurrent same-version requests returned different resources");
            concurrentBytesRead += results[i].bytesRead;
        }
        require(concurrentBytesRead == std::filesystem::file_size(concurrentSource),
                "concurrent waiters duplicated asset reads");
        const auto concurrentStatsAfter = prism::materialx::GetResolvedMaterialResourceStats();
        require(concurrentStatsAfter.sourceReadCalls - concurrentStatsBefore.sourceReadCalls == 1 &&
                concurrentStatsAfter.sourceHashCalls - concurrentStatsBefore.sourceHashCalls == 1 &&
                concurrentStatsAfter.sourceBytesRead - concurrentStatsBefore.sourceBytesRead == concurrentBytesRead &&
                concurrentStatsAfter.waitNanoseconds >= concurrentStatsBefore.waitNanoseconds,
                "concurrent waiter stats did not attribute one owner read/hash and cumulative waiting");

        const auto identicalA = root / "identical-a.mtlx";
        const auto identicalB = root / "identical-b.mtlx";
        const std::string identicalContents = "<materialx>identical-content</materialx>";
        writeBytes(identicalA, identicalContents);
        writeBytes(identicalB, identicalContents);
        const auto aliasesStatsBefore = prism::materialx::GetResolvedMaterialResourceStats();
        const auto aliasA = prism::materialx::PrepareMaterialResource(
            resolve(identicalA), context, version, cache, ".mtlx");
        const auto aliasB = prism::materialx::PrepareMaterialResource(
            resolve(identicalB), context, version, cache, ".mtlx");
        require(aliasA.bytesRead == identicalContents.size() &&
                aliasB.bytesRead == identicalContents.size(),
                "distinct source files did not each report their initial read");
        require(aliasA.resource->fingerprint == aliasB.resource->fingerprint &&
                aliasA.resource->path == aliasB.resource->path,
                "identical source content did not share its materialized artifact");
        const auto aliasesStatsAfter = prism::materialx::GetResolvedMaterialResourceStats();
        require(aliasesStatsAfter.sourceReadCalls - aliasesStatsBefore.sourceReadCalls == 2 &&
                aliasesStatsAfter.sourceHashCalls - aliasesStatsBefore.sourceHashCalls == 2 &&
                aliasesStatsAfter.sourceBytesRead - aliasesStatsBefore.sourceBytesRead ==
                    2 * identicalContents.size(),
                "distinct identical-content sources were not counted as two source reads and hashes");

        const auto reloadSource = root / "reload-same-metadata.mtlx";
        writeBytes(reloadSource, "<materialx>first-bytes</materialx>");
        const auto reloadResolved = resolve(reloadSource);
        const auto reloadOptionsIdentity = [&] {
            prism::TexturePrepareOptions options;
            options.resolverIdentity = context.GetDebugString();
            options.sourceVersion = version;
            return options;
        }();
        auto oldVersion = prism::materialx::PrepareMaterialResource(
            reloadResolved, context, version, cache, ".mtlx");
        const auto oldMaterializedBytes = readBytes(oldVersion.resource->path);
        const auto oldTime = std::filesystem::last_write_time(reloadSource);
        const auto oldSize = std::filesystem::file_size(reloadSource);
        writeBytes(reloadSource, "<materialx>other-bytes</materialx>");
        std::filesystem::last_write_time(reloadSource, oldTime);
        require(std::filesystem::file_size(reloadSource) == oldSize,
                "reload fixture changed size unexpectedly");
        auto textureService = prism::TextureService::Acquire();
        (void)textureService->invalidate(reloadSource, reloadOptionsIdentity);
        auto newVersion = prism::materialx::PrepareMaterialResource(
            reloadResolved, context, version, cache, ".mtlx");
        require(newVersion.bytesRead == oldSize &&
                newVersion.resource->fingerprint != oldVersion.resource->fingerprint &&
                newVersion.resource->path != oldVersion.resource->path,
                "explicit invalidation did not refresh same-metadata source content");
        require(readBytes(oldVersion.resource->path) == oldMaterializedBytes,
                "reload modified the retained prior materialized artifact");

        const auto corruptSource = root / "corrupt-artifact-source.mtlx";
        const std::string expectedCorruptContents = "<materialx>cache-check</materialx>";
        writeBytes(corruptSource, expectedCorruptContents);
        const auto corruptDigest = OIIO::SHA1::digest(
            expectedCorruptContents.data(), expectedCorruptContents.size());
        const auto corruptArtifact = cache / (corruptDigest + ".mtlx");
        writeBytes(corruptArtifact, "not-the-source-bytes");
        bool corruptRejected = false;
        bool clearCorruptionError = false;
        try {
            (void)prism::materialx::PrepareMaterialResource(
                resolve(corruptSource), context, "corruption-check-v1", cache, ".mtlx");
        } catch (std::exception const &error) {
            corruptRejected = true;
            clearCorruptionError = std::string(error.what()).find(
                "corrupt material resource cache artifact") != std::string::npos;
        }
        require(corruptRejected && clearCorruptionError &&
                readBytes(corruptArtifact) == "not-the-source-bytes",
                "corrupt cache artifact was trusted or overwritten in place");
        std::filesystem::remove(corruptArtifact);
        auto corruptRecovery = prism::materialx::PrepareMaterialResource(
            resolve(corruptSource), context, "corruption-check-v1", cache, ".mtlx");
        require(corruptRecovery.bytesRead == expectedCorruptContents.size() &&
                readBytes(corruptRecovery.resource->path) == expectedCorruptContents,
                "retry after removing corrupt cache artifact did not recover");

        const auto missingSource = root / "created-after-failure.mtlx";
        const PXR_NS::ArResolvedPath missingPath(missingSource.string());
        constexpr size_t waiterCount = 6;
        std::vector<std::exception_ptr> missingErrors(waiterCount);
        workers.clear();
        ready = 0;
        start = false;
        for (size_t i = 0; i < waiterCount; ++i) {
            workers.emplace_back([&, i] {
                ++ready;
                while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
                try {
                    (void)prism::materialx::PrepareMaterialResource(
                        missingPath, context, version, cache, ".mtlx");
                } catch (...) { missingErrors[i] = std::current_exception(); }
            });
        }
        while (ready.load(std::memory_order_acquire) != waiterCount) std::this_thread::yield();
        start.store(true, std::memory_order_release);
        for (auto &worker : workers) worker.join();
        for (auto const &error : missingErrors)
            require(static_cast<bool>(error), "missing-resource waiter did not receive failure");
        writeBytes(missingSource, "created-later");
        auto recovered = prism::materialx::PrepareMaterialResource(
            resolve(missingSource), context, version, cache, ".mtlx");
        require(recovered.resource && recovered.bytesRead == std::string("created-later").size(),
                "resource registry stayed poisoned after a failed first read");

        // An asset that is not a local file (an in-memory one): its content
        // changes with the resolver's modification timestamp, and a request
        // with the same timestamp is answered without reading it again.
        {
            auto memoryReader = [](std::string content, std::string modified) {
                prism::materialx::MaterialResourceReader reader;
                reader.path = "memory:/texture-version/red.png";
                reader.modification = std::move(modified);
                auto bytes = std::make_shared<std::string>(std::move(content));
                reader.open = [bytes]() -> std::optional<prism::materialx::MaterialResourceReader::Bytes> {
                    return prism::materialx::MaterialResourceReader::Bytes{
                        std::shared_ptr<const char>(bytes, bytes->data()), bytes->size()};
                };
                return reader;
            };
            const auto memoryCache = root / "memory-cache";
            auto red = prism::materialx::PrepareMaterialResource(
                memoryReader("red-bytes", "100"), version, memoryCache, ".png");
            require(red.resource && readBytes(red.resource->path) == "red-bytes",
                    "memory resource was not published");
            auto again = prism::materialx::PrepareMaterialResource(
                memoryReader("red-bytes", "100"), version, memoryCache, ".png");
            require(again.resource && again.bytesRead == 0 && again.resource->path == red.resource->path,
                    "unchanged memory resource was read again");
            auto blue = prism::materialx::PrepareMaterialResource(
                memoryReader("blue-bytes", "200"), version, memoryCache, ".png");
            require(blue.resource && blue.bytesRead == std::string("blue-bytes").size() &&
                    readBytes(blue.resource->path) == "blue-bytes",
                    "memory resource with a newer timestamp kept its old content");
        }

        // A resolver may read in a parallel loop under its own lock: a thread waiting for
        // that loop must not start another preparation, which could wait for the lock.
        {
            static thread_local bool reading = false;
            std::atomic<int> nested{0};
            WaitingLoop loop;
            PXR_NS::PrismLoopResolver::opening = [&](std::string const &path) {
                if (path != "loops:0.png") return;
                reading = true;
                loop.wait();
                reading = false;
            };
            const bool joined = loop.run(8, [&](int image) {
                if (reading) ++nested;
                prism::materialx::PrepareMaterialResource(
                    PXR_NS::ArResolvedPath("loops:" + std::to_string(image) + ".png"), PXR_NS::ArResolverContext(),
                    version, root / "loop-cache", ".png");
            });
            PXR_NS::PrismLoopResolver::opening = nullptr;
            require(joined, "no thread joined the resolver's loop");
            require(nested == 0, "a thread waiting in a resolver's loop started another preparation");
        }

        std::cout << "resolved material resource registry checks passed\n";
        return 0;
    } catch (std::exception const &e) {
        std::cerr << "resolved material resource test: " << e.what() << '\n';
        return 1;
    }
}
