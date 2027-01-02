// The texture service: shared services by options, preparation of a source
// or an in-memory image into a prepared .tx.exr (and its GPU copy), lookups,
// texel reads and statistics.
#include "texture_service_impl.h"
#include "cache/disk_guard.h"
#include "core/exit_guard.h"
#include <OpenImageIO/imagecache.h>

namespace prism {
using namespace texture_detail;

namespace {

// The shared services, by options (TextureService::Acquire).
std::mutex registryMutex;
auto &registry = *new std::vector<std::pair<TextureServiceOptions, std::weak_ptr<TextureService>>>();
// Whether cold preparations write GPU-ready copies too
// (TextureService::RequestGpuCopies).
std::atomic<bool> gpuCopiesRequested{false};

// OIIO's tile cache. Too small a cache for the scene's texture working set
// makes render threads wait on tile eviction and rereads: ALab rendered 21x
// slower with 512 MiB than with 4 GiB. The default is a sixteenth of physical
// memory, between 512 MiB and 4 GiB.
size_t memoryBudgetMB(uint64_t configured)
{
    if (configured) return static_cast<size_t>(configured);
    return static_cast<size_t>(std::clamp<uint64_t>(physicalMemoryMB() / 16, 512, 4096));
}

// Files the TextureSystem keeps open. OIIO's default of 100 makes a scene
// with thousands of textures close and reopen files on nearly every lookup,
// and each reopen is serialized inside OIIO. The limit stays well inside the
// process's file limit: OIIO reads through C stdio, which on Windows allows
// 512 streams unless raised.
int openFileLimit(unsigned configured)
{
    int available = 0;
#ifdef _WIN32
    available = std::max(_getmaxstdio(), _setmaxstdio(8192));
#else
    rlimit limit{};
    if (getrlimit(RLIMIT_NOFILE, &limit) == 0)
        available = limit.rlim_cur == RLIM_INFINITY ? 8192
            : static_cast<int>(std::min<rlim_t>(limit.rlim_cur, 8192));
#endif
    if (configured) return static_cast<int>(configured);
    return std::clamp(available - 512, 100, 7680);
}

uint64_t processId()
{
#ifdef _WIN32
    return static_cast<uint64_t>(_getpid());
#else
    return static_cast<uint64_t>(getpid());
#endif
}

// Lists the prepared texture of `key` below `root` and its GPU copies in
// this session's manifest (cache::Use; ignored outside a cache store).
void useCacheEntries(std::filesystem::path const &root, std::string const &key)
{
    const std::array<std::filesystem::path, 3> entries{
        root / (key + kPreparedSuffix), root / (key + kGpuSuffix), root / (key + kGpu16Suffix)};
    prism::cache::Use(entries);
}

std::string &lookupError() noexcept
{
    thread_local std::string error;
    return error;
}

OIIO::TextureOpt::Wrap wrap(TextureWrap value)
{
    switch (value) {
    case TextureWrap::Black: return OIIO::TextureOpt::WrapBlack;
    case TextureWrap::Clamp: return OIIO::TextureOpt::WrapClamp;
    case TextureWrap::Periodic: return OIIO::TextureOpt::WrapPeriodic;
    case TextureWrap::Mirror: return OIIO::TextureOpt::WrapMirror;
    case TextureWrap::PeriodicPow2: return OIIO::TextureOpt::WrapPeriodicPow2;
    case TextureWrap::Shadow: return OIIO::TextureOpt::WrapBlack;
    default: return OIIO::TextureOpt::WrapDefault;
    }
}

// Writers run beside the decodes that feed them and the MDL compiles;
// fewer than the hardware threads made the budget, held by queued jobs, the
// bottleneck of cold loads. PRISM_TEXTURE_WRITER_THREADS overrides.
size_t WriterThreads(unsigned configured)
{
    return configured ? configured : std::max(1u, std::thread::hardware_concurrency());
}

} // namespace

namespace texture_detail {

// Prepared resources released so far; a trim can only evict what was released.
std::atomic<uint64_t> releasedResources{0};

uint64_t elapsedNanoseconds(std::chrono::steady_clock::time_point start)
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start).count());
}

uint64_t physicalMemoryMB()
{
#ifdef _WIN32
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status)) return status.ullTotalPhys >> 20;
#else
    const long pages = sysconf(_SC_PHYS_PAGES), pageSize = sysconf(_SC_PAGESIZE);
    if (pages > 0 && pageSize > 0)
        return (static_cast<uint64_t>(pages) * static_cast<uint64_t>(pageSize)) >> 20;
#endif
    return 0;
}

} // namespace texture_detail

TextureResource::TextureResource(std::shared_ptr<Impl> impl) : m_impl(std::move(impl)) {}
int TextureResource::width() const noexcept { return m_impl->width; }
int TextureResource::height() const noexcept { return m_impl->height; }
int TextureResource::channels() const noexcept { return m_impl->channels; }
std::filesystem::path const &TextureResource::sourcePath() const noexcept { return m_impl->source; }
std::filesystem::path const &TextureResource::gpuCopyPath() const noexcept { return m_impl->gpu; }
bool TextureResource::alphaWeighted() const noexcept { return m_impl->options.alphaWeightedLevels; }

std::filesystem::path const &TextureResource::preparedPath() const noexcept
{
    // Readers of the file need it finished (see PendingTexture).
    for (Impl const *impl = m_impl.get(); impl; impl = impl->base ? impl->base->m_impl.get() : nullptr)
        if (impl->pending) impl->pending->wait();
    return m_impl->prepared;
}
ResourceVersion const &TextureResource::resourceVersion() const noexcept { return m_impl->version; }

TextureServiceOptions TextureServiceOptions::For(RendererOptions const &options)
{
    const auto runtime = prism::Runtime::Instance().settings();
    TextureServiceOptions result;
    result.cacheDirectory = prism::cache::StoreOf(runtime.CacheRoot());
    result.diskBudgetBytes = prism::PersistentDiskBudgetBytes();
    result.memoryMiB = options.limits.textureCacheMiB;
    result.openFiles = options.limits.textureOpenFiles;
    result.writerThreads = options.limits.textureWriterThreads;
    result.backgroundWrites = options.textures.backgroundWrites;
    result.compression = options.textures.compression;
    result.nativeSampler = options.textures.nativeSampler;
    return result;
}

TextureServiceOptions TextureServiceOptions::FromRuntime()
{
    const auto runtime = prism::Runtime::Instance().settings();
    RendererOptions options;
    options.limits = runtime.limits;
    options.textures = runtime.textures;
    return For(options);
}

std::shared_ptr<TextureService> TextureService::Acquire(TextureServiceOptions const &options)
{
    std::lock_guard lock(registryMutex);
    std::erase_if(registry, [](auto const &entry) { return entry.second.expired(); });
    for (auto const &[key, service] : registry)
        if (key == options)
            if (auto current = service.lock()) return current;
    auto created = Create(options);
    registry.emplace_back(options, created);
    // Files this process prepared in its temporary cache folder (the caches
    // off) are open in the services' texture systems until the folder goes.
    static const bool hooked = (prism::cache::AddReleaseHook([] {
        std::vector<std::shared_ptr<TextureService>> live;
        {
            std::lock_guard guard(registryMutex);
            for (auto const &entry : registry)
                if (auto service = entry.second.lock()) live.push_back(std::move(service));
        }
        for (auto const &service : live) service->m_impl->system->invalidate_all(true);
    }), true);
    (void)hooked;
    return created;
}

std::shared_ptr<TextureService> TextureService::Acquire()
{
    return Acquire(TextureServiceOptions::FromRuntime());
}

std::shared_ptr<TextureService> TextureService::Create(TextureServiceOptions const &options)
{
    return std::shared_ptr<TextureService>(new TextureService(options));
}

TextureService::TextureService(TextureServiceOptions options) : m_impl(std::make_unique<Impl>())
{
    m_impl->options = std::move(options);
    m_impl->writers.maxThreads = WriterThreads(m_impl->options.writerThreads);
#ifdef OIIO_TEXTURESYSTEM_CREATE_SHARED
    m_impl->system = OIIO::TextureSystem::create(false);
#else
    // OIIO before 3.0 returns a raw pointer that TextureSystem::destroy frees.
    m_impl->system = std::shared_ptr<OIIO::TextureSystem>(
        OIIO::TextureSystem::create(false), [](OIIO::TextureSystem *system) { OIIO::TextureSystem::destroy(system); });
#endif
    if (!m_impl->system) throw std::runtime_error("cannot create OIIO TextureSystem");
    if (!m_impl->system->attribute("max_memory_MB", static_cast<int>(memoryBudgetMB(m_impl->options.memoryMiB))))
        throw std::runtime_error("cannot configure OIIO texture cache budget");
    m_impl->system->attribute("max_open_files", openFileLimit(m_impl->options.openFiles));
}
TextureService::~TextureService() = default;

TextureServiceOptions const &TextureService::options() const noexcept { return m_impl->options; }

std::shared_ptr<const TextureResource> TextureService::published(std::shared_ptr<const TextureResource> resource)
{
    if (!resource || resource->gpuCopyPath().empty()) return resource;
    std::vector<std::shared_ptr<const PreparedObserver>> observers;
    {
        std::lock_guard lock(m_impl->observersMutex);
        for (auto const &[token, observer] : m_impl->observers) observers.push_back(observer);
    }
    for (auto const &observer : observers) (*observer)(resource);
    return resource;
}

int TextureService::addPreparedObserver(PreparedObserver observer)
{
    std::lock_guard lock(m_impl->observersMutex);
    const int token = m_impl->nextObserver++;
    m_impl->observers.emplace(token, std::make_shared<const PreparedObserver>(std::move(observer)));
    return token;
}

void TextureService::removePreparedObserver(int token)
{
    std::lock_guard lock(m_impl->observersMutex);
    m_impl->observers.erase(token);
}

std::shared_ptr<const TextureResource> TextureService::prepare(
    std::filesystem::path const &source, TexturePrepareOptions const &options)
{
    // Isolated, as every call of prepareImpl: it holds the image's lock and its share of the
    // memory budget while its loops run, and a task taken meanwhile could wait for either.
    return published(tbb::this_task_arena::isolate([&] { return prepareImpl(source, options, {}); }));
}

std::shared_ptr<const TextureResource> TextureService::prepareTrusted(
    std::filesystem::path const &source,
    TrustedTextureFingerprint const &fingerprint,
    TexturePrepareOptions const &options)
{
    if (fingerprint.algorithm.empty() || fingerprint.version.empty() || fingerprint.digest.empty())
        throw std::invalid_argument("trusted texture fingerprint requires algorithm, version, and digest");
    registerTrustedSource(source, fingerprint);
    const std::string token = trustedFingerprintToken(fingerprint);
    return published(tbb::this_task_arena::isolate([&] { return prepareImpl(source, options, token); }));
}

std::shared_ptr<const TextureResource> TextureService::prepareAhead(
    std::filesystem::path const &source, TexturePrepareOptions const &options)
{
    return published(tbb::this_task_arena::isolate([&] { return prepareImpl(source, options, {}, true); }));
}

void TextureService::registerTrustedSource(std::filesystem::path const &source,
                                          TrustedTextureFingerprint const &fingerprint)
{
    if (fingerprint.algorithm.empty() || fingerprint.version.empty() || fingerprint.digest.empty())
        throw std::invalid_argument("trusted texture fingerprint requires algorithm, version, and digest");
    const std::string token = trustedFingerprintToken(fingerprint);
    const std::string metadataKey = fileMetadataKey(std::filesystem::absolute(source));
    std::lock_guard lock(m_impl->mutex);
    m_impl->trustedSourceFingerprints[metadataKey] = token;
}

std::string TextureService::sourceIdentity(std::filesystem::path const &source,
                                           TexturePrepareOptions const &options) const
{
    const auto absolute = std::filesystem::weakly_canonical(std::filesystem::absolute(source));
    uint64_t generation = 0;
    {
        std::lock_guard lock(m_impl->mutex);
        generation = m_impl->generations[Utf8Generic(absolute)];
    }
    return sourceStamp(absolute, options, generation);
}

std::string TextureService::sourceIdentityTrusted(
    std::filesystem::path const &source,
    TrustedTextureFingerprint const &fingerprint,
    TexturePrepareOptions const &options) const
{
    if (fingerprint.algorithm.empty() || fingerprint.version.empty() || fingerprint.digest.empty())
        throw std::invalid_argument("trusted texture fingerprint requires algorithm, version, and digest");
    return sourceIdentity(source, options) + "\n" + trustedFingerprintToken(fingerprint);
}

std::shared_ptr<const TextureResource> TextureService::prepareImpl(
    std::filesystem::path const &source, TexturePrepareOptions const &options,
    std::string const &trustedFingerprint, bool ahead)
{
    m_impl->prepareCalls.fetch_add(1, std::memory_order_relaxed);
    if (ahead) m_impl->aheadRequests.fetch_add(1, std::memory_order_relaxed);
    const auto preparationStart = std::chrono::steady_clock::now();
    struct Timer {
        std::atomic<uint64_t> &counter;
        std::chrono::steady_clock::time_point start;
        ~Timer() {
            counter.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - start).count()), std::memory_order_relaxed);
        }
    } timer{m_impl->preparationNanoseconds, preparationStart};
    prism::load_profile::Scope profile("texture.prepare");
    profile.detail(Utf8(source.filename()) + " memory");
    if (!(options.gamma > 0.0f) || !std::isfinite(options.gamma) ||
        !std::isfinite(options.exposure) ||
        options.firstChannel < 0 || options.channelCount < 0 || options.alphaChannel < -2)
        throw std::invalid_argument("invalid texture preparation options");
    const auto absolute = std::filesystem::weakly_canonical(std::filesystem::absolute(source));
    const std::string pathKey = Utf8Generic(absolute);
    std::shared_ptr<std::mutex> sourceGate;
    {
        std::lock_guard lock(m_impl->mutex);
        auto &slot = m_impl->sourceGates[pathKey];
        if (!slot) slot = std::make_shared<std::mutex>();
        sourceGate = slot;
    }
    const auto sourceGateStart = std::chrono::steady_clock::now();
    std::lock_guard sourceLock(*sourceGate);
    m_impl->lockWaitNanoseconds.fetch_add(elapsedNanoseconds(sourceGateStart),
                                          std::memory_order_relaxed);
    uint64_t generation = 0;
    { std::lock_guard lock(m_impl->mutex); generation = m_impl->generations[pathKey]; }
    const std::string stamp = sourceStamp(absolute, options, generation);
    const std::string rawStamp = rawSourceStamp(absolute, options, generation);
    std::string rawFingerprint;
    if (!trustedFingerprint.empty()) rawFingerprint = trustedFingerprint;
    else {
        std::shared_ptr<std::mutex> fingerprintGate;
        {
            std::lock_guard lock(m_impl->mutex);
            if (auto trusted = m_impl->trustedSourceFingerprints.find(fileMetadataKey(absolute));
                trusted != m_impl->trustedSourceFingerprints.end())
                rawFingerprint = trusted->second;
            if (auto it = m_impl->sourceFingerprints.find(rawStamp); it != m_impl->sourceFingerprints.end())
                if (rawFingerprint.empty()) rawFingerprint = it->second;
            if (rawFingerprint.empty()) {
                auto &slot = m_impl->pending["fingerprint:" + stamp];
                if (!slot) slot = std::make_shared<std::mutex>();
                fingerprintGate = slot;
            }
        }
        if (fingerprintGate) {
            const auto sourceWaitStart = std::chrono::steady_clock::now();
            std::lock_guard fingerprintLock(*fingerprintGate);
            const uint64_t fingerprintWait = elapsedNanoseconds(sourceWaitStart);
            m_impl->sourceWaitNanoseconds.fetch_add(fingerprintWait, std::memory_order_relaxed);
            m_impl->lockWaitNanoseconds.fetch_add(fingerprintWait, std::memory_order_relaxed);
            {
                std::lock_guard lock(m_impl->mutex);
                if (auto it = m_impl->sourceFingerprints.find(rawStamp); it != m_impl->sourceFingerprints.end())
                    rawFingerprint = it->second;
            }
            // A source an earlier process hashed, unchanged since (see
            // fingerprint_records.h).
            const std::string recordIdentity = "texture-source\n" + rawStamp + "\n" +
                fingerprint_records::FileChangeStamp(absolute);
            if (rawFingerprint.empty()) {
                fingerprint_records::Record record;
                if (fingerprint_records::Read(m_impl->preparedRoot(absolute), recordIdentity, &record) &&
                    record.artifactStamp == fingerprint_records::FileStamp(absolute)) {
                    rawFingerprint = record.fingerprint;
                    std::lock_guard lock(m_impl->mutex);
                    m_impl->sourceFingerprints[rawStamp] = rawFingerprint;
                }
            }
            if (rawFingerprint.empty()) {
                // Hash once per stable metadata/version snapshot. A post-hash
                // stat check prevents publishing a digest for a changing file.
                m_impl->resourceHashCalls.fetch_add(1, std::memory_order_relaxed);
                std::ifstream input(absolute, std::ios::binary);
                if (!input) throw std::runtime_error("cannot read texture source: " + Utf8(absolute));
                OIIO::SHA1 hash;
                std::array<char, 64 * 1024> buffer{};
                uint64_t bytes = 0;
                while (input) {
                    input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
                    const auto count = input.gcount();
                    if (count > 0) { hash.append(buffer.data(), static_cast<size_t>(count)); bytes += static_cast<uint64_t>(count); }
                }
                if (!input.eof()) throw std::runtime_error("error reading texture source: " + Utf8(absolute));
                if (rawSourceStamp(absolute, options, generation) != rawStamp)
                    throw std::runtime_error("texture source changed while fingerprinting: " + Utf8(absolute));
                rawFingerprint = "sha1:v1:" + hash.digest();
                m_impl->sourceBytesHashed.fetch_add(bytes, std::memory_order_relaxed);
                fingerprint_records::Write(m_impl->preparedRoot(absolute), recordIdentity,
                    {rawFingerprint, Utf8(absolute.filename()), fingerprint_records::FileStamp(absolute)});
                std::lock_guard lock(m_impl->mutex);
                m_impl->sourceFingerprints[rawStamp] = rawFingerprint;
            } else {
                std::lock_guard lock(m_impl->mutex);
                m_impl->sourceFingerprints[rawStamp] = rawFingerprint;
            }
        }
    }
    const std::string key = contentKey(absolute, options, rawFingerprint, generation);
    auto aliasForSource = [&](std::shared_ptr<const TextureResource> const &cached) {
        const bool embeddedSource = Utf8(absolute.filename()).rfind("embedded-", 0) == 0;
        const std::string aliasIdentity = key + "\n" + pathKey + "\n" + stamp;
        {
            std::lock_guard lock(m_impl->mutex);
            if (auto found = m_impl->resourceAliases.find(aliasIdentity);
                found != m_impl->resourceAliases.end())
                if (auto alias = found->second.lock()) return alias;
        }
        if (embeddedSource ||
            (cached->resourceVersion().resolvedIdentifier == Utf8Generic(absolute) &&
            cached->resourceVersion().interpretationIdentity == stamp)
            )
            return cached;
        auto aliasImpl = std::make_shared<TextureResource::Impl>();
        aliasImpl->source = absolute;
        aliasImpl->prepared = cached->m_impl->prepared;
        aliasImpl->gpu = cached->m_impl->gpu;
        aliasImpl->options = cached->m_impl->options;
        aliasImpl->width = cached->width();
        aliasImpl->height = cached->height();
        aliasImpl->channels = cached->channels();
        aliasImpl->system = cached->m_impl->system;
        aliasImpl->serviceOwner = shared_from_this();
        aliasImpl->base = cached;
        aliasImpl->version = {Utf8Generic(absolute), stamp, rawFingerprint, generation};
        // The base resource listed these files already; listing again is a
        // lookup unless the session was released meanwhile.
        const auto listWaitStart = std::chrono::steady_clock::now();
        useCacheEntries(aliasImpl->prepared.parent_path(), key);
        m_impl->lockWaitNanoseconds.fetch_add(elapsedNanoseconds(listWaitStart),
                                              std::memory_order_relaxed);
        auto alias = std::shared_ptr<const TextureResource>(new TextureResource(std::move(aliasImpl)));
        {
            std::lock_guard lock(m_impl->mutex);
            m_impl->resourceAliases[aliasIdentity] = alias;
            auto &sourceKeys = m_impl->sourcePreparedKeys[pathKey];
            if (std::find(sourceKeys.begin(), sourceKeys.end(), key) == sourceKeys.end())
                sourceKeys.push_back(key);
            m_impl->sourceKeyStamps[pathKey][key] = stamp;
        }
        return alias;
    };
    std::shared_ptr<const TextureResource> cachedResource;
    {
        std::lock_guard lock(m_impl->mutex);
        if (auto found = m_impl->resources.find(key); found != m_impl->resources.end())
            if (auto resource = found->second.lock(); resource &&
                m_impl->inCacheRoot(resource->m_impl->prepared.parent_path())) {
                m_impl->memoryCacheHits.fetch_add(1, std::memory_order_relaxed);
                if (!ahead && m_impl->aheadKeys.contains(key))
                    m_impl->aheadMemoryHits.fetch_add(1, std::memory_order_relaxed);
                cachedResource = std::move(resource);
            }
    }
    if (cachedResource) return aliasForSource(cachedResource);
    std::shared_ptr<std::mutex> gate;
    {
        std::lock_guard lock(m_impl->mutex);
        auto &slot = m_impl->pending[key];
        if (!slot) slot = std::make_shared<std::mutex>();
        gate = slot;
    }
    const std::weak_ptr<std::mutex> pendingGate = gate;
    auto pendingCleanup = std::unique_ptr<int, std::function<void(int *)>>(
        new int(0), [this, key, pendingGate](int *value) {
            delete value;
            std::lock_guard lock(m_impl->mutex);
            auto found = m_impl->pending.find(key);
            auto expected = pendingGate.lock();
            if (found != m_impl->pending.end() && found->second == expected &&
                found->second.use_count() <= 3)
                m_impl->pending.erase(found);
        });
    const auto contentWaitStart = std::chrono::steady_clock::now();
    std::lock_guard preparation(*gate);
    const uint64_t contentWait = elapsedNanoseconds(contentWaitStart);
    m_impl->contentWaitNanoseconds.fetch_add(contentWait, std::memory_order_relaxed);
    m_impl->lockWaitNanoseconds.fetch_add(contentWait, std::memory_order_relaxed);
    {
        std::lock_guard lock(m_impl->mutex);
        if (auto found = m_impl->resources.find(key); found != m_impl->resources.end())
            if (auto resource = found->second.lock(); resource &&
                m_impl->inCacheRoot(resource->m_impl->prepared.parent_path())) {
                m_impl->memoryCacheHits.fetch_add(1, std::memory_order_relaxed);
                if (!ahead && m_impl->aheadKeys.contains(key))
                    m_impl->aheadMemoryHits.fetch_add(1, std::memory_order_relaxed);
                cachedResource = std::move(resource);
            }
    }
    if (cachedResource) return aliasForSource(cachedResource);

    const auto root = m_impl->preparedRoot(absolute);
    {
        // Prepared files fall back to memory when the folder cannot be made.
        std::error_code made;
        std::filesystem::create_directories(root, made);
    }
    auto lockWaitStart = std::chrono::steady_clock::now();
    CrossProcessCacheLock processLock(root, key);
    const auto tx = root / (key + kPreparedSuffix);
    // Listed in this session's manifest before the file is looked at, read
    // or written: no trim or invalidation of another process removes an
    // entry a live session lists, and the texture system may close and
    // reopen the file at any time while it renders.
    useCacheEntries(root, key);
    m_impl->lockWaitNanoseconds.fetch_add(elapsedNanoseconds(lockWaitStart),
                                          std::memory_order_relaxed);
    auto impl = std::make_shared<TextureResource::Impl>();
    uint64_t publishNanoseconds = 0;
    const bool cacheFilePresent = std::filesystem::exists(tx);
    profile.detail(Utf8(source.filename()) + (cacheFilePresent ? " disk" : " created"));
    auto stageStart = std::chrono::steady_clock::now();
    if (cacheFilePresent) m_impl->diskCacheHits.fetch_add(1, std::memory_order_relaxed);
    stageStart = std::chrono::steady_clock::now();
    SourceImage sourceImage = OpenSource(absolute);
    const OIIO::ImageSpec &spec = sourceImage.spec;
    const std::string sourceInputFormat = sourceImage.format;
    // The JPEG reader ignores the unassociated-alpha hint a decode passes, so
    // the inspected input decodes exactly what a reopened one would. Opening
    // a large JPEG parses all of its metadata and costs more than the decode.
    if (cacheFilePresent || sourceInputFormat != "jpeg") sourceImage.closeInspected();
    m_impl->inspectNanoseconds.fetch_add(elapsedNanoseconds(stageStart), std::memory_order_relaxed);
    if (options.firstChannel >= spec.nchannels)
        throw std::invalid_argument("texture channel range is outside source image");
    if (options.alphaChannel >= spec.nchannels)
        throw std::invalid_argument("texture alpha channel is outside source image");
    const auto gpuPath = root / (key + kGpuSuffix);
    int preparedWidth = 0, preparedHeight = 0, preparedChannels = 0;
    // A .tx.exr this process is still writing for the same content (its
    // resource expired meanwhile): wait on that writer instead of decoding
    // again.
    std::shared_ptr<PendingTexture> pendingWrite;
    // The GPU copy this call wrote (the .tx.exr's writer counts its own).
    uint64_t gpuBytesWritten = 0;
    if (!cacheFilePresent) {
        std::lock_guard lock(m_impl->mutex);
        if (auto found = m_impl->inFlight.find(key); found != m_impl->inFlight.end()) {
            if (auto live = found->second.pending.lock(); live && !live->done()) {
                pendingWrite = std::move(live);
                preparedWidth = found->second.width;
                preparedHeight = found->second.height;
                preparedChannels = found->second.channels;
            } else {
                m_impl->inFlight.erase(found);
            }
        }
    }
    if (!pendingWrite && !cacheFilePresent) {
        stageStart = std::chrono::steady_clock::now();
        auto reservation = std::make_shared<PreparationBudget::Reservation>(
            PreparationBudget::instance(), PreparationBytes(spec));
        m_impl->lockWaitNanoseconds.fetch_add(elapsedNanoseconds(stageStart), std::memory_order_relaxed);
        DecodedImage decoded = DecodeSource(absolute, options, sourceImage);
        m_impl->decodeNanoseconds.fetch_add(decoded.decodeNanoseconds, std::memory_order_relaxed);
        m_impl->pixelNanoseconds.fetch_add(decoded.pixelNanoseconds, std::memory_order_relaxed);
        // The GPU-ready copy, from the same decode (gpu_file.h), when
        // a GPU device will use it; otherwise its first GPU use makes it from
        // the .tx.exr (gpuImage).
        stageStart = std::chrono::steady_clock::now();
        std::string gpuError;
        if (GpuCopiesRequested() && !gpu_texture::Read(gpuPath, nullptr, nullptr, nullptr)) {
            uint64_t written = 0;
            if (WriteGpuFile(gpuPath, decoded, &gpuError, &written)) {
                m_impl->gpuFilesWritten.fetch_add(1, std::memory_order_relaxed);
                gpuBytesWritten = written;
            } else {
                std::cerr << "PrismRT: cannot write the GPU copy of " << Utf8(absolute.filename()) << ": "
                          << gpuError << '\n';
            }
        }
        decoded.gpuNative = {};
        const uint64_t gpuNanosecondsThis = elapsedNanoseconds(stageStart);
        m_impl->gpuWriteNanoseconds.fetch_add(gpuNanosecondsThis, std::memory_order_relaxed);
        preparedWidth = decoded.width;
        preparedHeight = decoded.height;
        preparedChannels = decoded.channels;
        // The file make_texture would write for this image, but for the levels
        // below an odd size (a plain float texture: black wrap modes in the file,
        // box-filtered mips, 64x64 tiles), written by texture_writer instead; see
        // texture_writer.h. A lookup with the default wrap mode uses the file's.
        OIIO::ImageSpec textureSpec = decoded.normalizedSpec;
        textureSpec.tile_width = textureSpec.tile_height = texture_detail::kPreparedTileSize;
        textureSpec.tile_depth = 1;
        textureSpec.attribute("compression", texture_writer::PreparedCompression(m_impl->options.compression));
        textureSpec.attribute("planarconfig", "contig");
        textureSpec.attribute("wrapmodes", "black,black");
        textureSpec.attribute("textureformat", "Plain Texture");
        textureSpec.attribute("fovcot", static_cast<float>(decoded.width) / static_cast<float>(decoded.height));
        textureSpec.attribute("openexr:roundingmode", 0);
        AddGpuAttributes(textureSpec, decoded);
        static std::atomic<uint64_t> serial{0};
        struct Job {
            std::shared_ptr<PreparationBudget::Reservation> reservation;
            std::vector<texture_writer::Level> levels;
            OIIO::ImageSpec spec;
            std::filesystem::path temp, tx, root, source;
            bool alphaWeighted = false;
            std::string detail;
            std::shared_ptr<PendingTexture> pending;
            std::shared_ptr<OIIO::TextureSystem> system;
        };
        auto job = std::make_shared<Job>();
        job->reservation = std::move(reservation);
        job->levels.resize(1);
        job->levels[0].width = decoded.width;
        job->levels[0].height = decoded.height;
        job->levels[0].pixels = std::move(decoded.pixels);
        job->spec = std::move(textureSpec);
        job->temp = root / (key + "." + std::to_string(processId()) + "." + std::to_string(++serial) + ".tmp.exr");
        job->tx = tx;
        job->root = root;
        job->source = absolute;
        job->alphaWeighted = options.alphaWeightedLevels;
        job->pending = std::make_shared<PendingTexture>();
        job->system = m_impl->system;
        if (prism::load_profile::Enabled())
            job->detail = std::string("name=") + Utf8(absolute.filename()) +
                " format=" + sourceInputFormat + " type=" + spec.format.c_str() +
                " size=" + std::to_string(spec.width) + "x" + std::to_string(spec.height) +
                " channels=" + std::to_string(spec.nchannels) + " out_channels=" + std::to_string(decoded.channels) +
                " gamma=" + std::to_string(options.gamma) + " unassociate=" + std::to_string(decoded.unassociateAlpha) +
                " decode_ms=" + std::to_string(decoded.decodeNanoseconds / 1000000) +
                " pixel_ms=" + std::to_string(decoded.pixelNanoseconds / 1000000) +
                " gpu_ms=" + std::to_string(gpuNanosecondsThis / 1000000) +
                " gpu_component=" + std::to_string(static_cast<int>(decoded.component));
        // Mips, the .tx.exr and its publication. Runs on a background writer
        // unless PRISM_TEXTURE_BACKGROUND_WRITES=0.
        Impl *service = m_impl.get();
        const std::string usageKey = Utf8Generic(root);
        auto write = [work = std::make_shared<prism::exit_guard::Work>(prism::exit_guard::Hosted()),
                      job, service, usageKey]() {
            // A host's exit waits for the file being written and drops the others.
            if (prism::exit_guard::Hosted() && prism::exit_guard::Exiting()) {
                job->reservation.reset();
                job->pending->finish("the process exits");
                return;
            }
            const auto start = std::chrono::steady_clock::now();
            std::string error;
            try {
                texture_writer::BuildMipChain(job->levels, job->spec.nchannels, job->alphaWeighted);
                const uint64_t mipNanoseconds = elapsedNanoseconds(start);
                const auto writeStart = std::chrono::steady_clock::now();
                // The mip chain at the source's channels, about half as big
                // once compressed; the real size replaces it in Written().
                uint64_t estimate = 0;
                for (auto const &level : job->levels)
                    estimate += uint64_t(level.width) * level.height * job->spec.nchannels * sizeof(float) / 2;
                auto ticket = prism::cache::BeginListedWrite(job->tx, estimate, prism::cache::WriteClass::Required);
                if (!ticket.write())
                    throw std::runtime_error("the disk is below the cache's free-space floor");
                if (!texture_writer::WriteMipmappedExr(job->temp, job->spec, job->levels, &error))
                    throw std::runtime_error(error);
                std::error_code writtenError;
                const auto writtenBytes = std::filesystem::file_size(job->temp, writtenError);
                ticket.Written(writtenError ? 0 : writtenBytes);
                const uint64_t writeNanoseconds = elapsedNanoseconds(writeStart);
                std::vector<texture_writer::Level>().swap(job->levels);
                std::error_code sizeError;
                const auto bytes = std::filesystem::file_size(job->temp, sizeError);
                {
                    CrossProcessCacheLock publication(job->root);
                    std::error_code ec;
#ifdef _WIN32
                    // A file another process published meanwhile stays: opens of its
                    // name, which lookups may repeat, fail while a rename replaces it.
                    if (!MoveFileExW(job->temp.c_str(), job->tx.c_str(), 0))
                        ec.assign(static_cast<int>(GetLastError()), std::system_category());
#else
                    std::filesystem::rename(job->temp, job->tx, ec);
#endif
                    if (ec) {
                        std::filesystem::remove(job->temp, ec);
                        if (!std::filesystem::exists(job->tx))
                            throw std::runtime_error("cannot publish prepared texture: " + ec.message());
                    }
                }
                // A previous file at this content path may have been evicted
                // and recreated while this process kept its TextureSystem
                // alive; nothing samples this one yet.
                job->system->invalidate(OIIO::ustring(Utf8(job->tx)), true);
                service->mipNanoseconds.fetch_add(elapsedNanoseconds(start), std::memory_order_relaxed);
                {
                    std::lock_guard lock(service->mutex);
                    auto &usage = service->diskUsage[usageKey];
                    usage.bytes += sizeError ? 0 : bytes;
                    usage.added += sizeError ? 0 : bytes;
                }
                if (!job->detail.empty())
                    prism::load_profile::Mark("texture.cold", job->detail +
                        " make_ms=" + std::to_string(elapsedNanoseconds(start) / 1000000) +
                        " mip_s=" + std::to_string(mipNanoseconds / 1e9) +
                        " write_s=" + std::to_string(writeNanoseconds / 1e9) +
                        " hash_s=0 stats_s=0 tx_mb=" + std::to_string((sizeError ? 0 : bytes) >> 20));
            } catch (std::exception const &failure) {
                error = failure.what();
                std::error_code ignored;
                std::filesystem::remove(job->temp, ignored);
                // The cache cannot take the file (full, read-only, removed
                // meanwhile): serve this texture from memory instead.
                if (service->keepInMemory(job->tx, job->root, job->spec, job->levels, error)) {
                    error.clear();
                } else {
                    std::cerr << "PrismRT: cannot prepare texture " << Utf8(job->source) << ": " << error << '\n';
                    if (error.empty()) error = "texture preparation failed";
                }
            }
            job->reservation.reset();
            job->pending->finish(error);
        };
        pendingWrite = job->pending;
        {
            std::lock_guard lock(m_impl->mutex);
            m_impl->inFlight[key] = {pendingWrite, preparedWidth, preparedHeight, preparedChannels};
        }
        if (m_impl->options.backgroundWrites) {
            m_impl->backgroundWrites.fetch_add(1, std::memory_order_relaxed);
            m_impl->writers.submit(std::move(write));
        } else {
            write();
            if (!pendingWrite->error.empty())
                throw std::runtime_error("cannot prepare texture " + Utf8(absolute) + ": " + pendingWrite->error);
            pendingWrite.reset();
        }
    }
    stageStart = std::chrono::steady_clock::now();
    if (!pendingWrite) {
        auto preparedInput = OIIO::ImageInput::open(Utf8(tx));
        if (!preparedInput)
            throw std::runtime_error("cannot inspect prepared texture: " + OIIO::geterror());
        const OIIO::ImageSpec preparedSpec = preparedInput->spec();
        preparedInput->close();
        preparedWidth = preparedSpec.width;
        preparedHeight = preparedSpec.height;
        preparedChannels = preparedSpec.nchannels;
    }
    impl->source = Utf8(absolute.filename()).rfind("embedded-", 0) == 0
        ? std::filesystem::path{} : absolute;
    impl->prepared = tx;
    impl->gpu = gpuPath;
    impl->options = options;
    impl->width = preparedWidth;
    impl->height = preparedHeight;
    impl->channels = preparedChannels;
    impl->pending = pendingWrite;
    const bool embeddedSource = impl->source.empty();
    impl->version.resolvedIdentifier = embeddedSource ? "embedded:" + key : Utf8Generic(absolute);
    impl->version.interpretationIdentity = embeddedSource ? key : stamp;
    impl->version.fingerprint = rawFingerprint;
    impl->version.generation = generation;
    impl->system = m_impl->system;
    impl->serviceOwner = shared_from_this();
    if (!pendingWrite) {
        // A file written just now (synchronously) may replace an evicted one
        // this process's TextureSystem still has open; an existing one may be
        // sampled by render threads right now, and invalidating it under them
        // clears its level table mid-lookup.
        if (!cacheFilePresent) m_impl->system->invalidate(OIIO::ustring(Utf8(tx)), true);
        TextureResource probe(impl);
        if (!readyHandle(probe))
            throw std::runtime_error("cannot open prepared texture: " + impl->handleError);
    }
    std::error_code accessError;
    std::filesystem::last_write_time(tx, std::filesystem::file_time_type::clock::now(), accessError);
    std::filesystem::last_write_time(gpuPath, std::filesystem::file_time_type::clock::now(), accessError);
    publishNanoseconds += elapsedNanoseconds(stageStart);
    m_impl->publishNanoseconds.fetch_add(publishNanoseconds, std::memory_order_relaxed);
    if (!cacheFilePresent) m_impl->coldPreparations.fetch_add(1, std::memory_order_relaxed);
    const std::string resourceSourceKey = Utf8Generic(impl->source);
    auto resource = std::shared_ptr<const TextureResource>(new TextureResource(std::move(impl)));
    diskGrowth(root, gpuBytesWritten, [&] {
        m_impl->resources[key] = resource;
        if (ahead) {
            m_impl->aheadKeys.insert(key);
            m_impl->aheadPreparations.fetch_add(1, std::memory_order_relaxed);
        } else {
            m_impl->aheadKeys.erase(key);
        }
        if (!resourceSourceKey.empty()) {
            auto &sourceKeys = m_impl->sourcePreparedKeys[resourceSourceKey];
            if (std::find(sourceKeys.begin(), sourceKeys.end(), key) == sourceKeys.end())
                sourceKeys.push_back(key);
            m_impl->sourceKeyStamps[resourceSourceKey][key] = stamp;
        }
    });
    return resource;
}

bool TextureService::Impl::keepInMemory(std::filesystem::path const &tx, std::filesystem::path const &root,
                                        OIIO::ImageSpec const &spec,
                                        std::vector<texture_writer::Level> const &levels,
                                        std::string const &why)
{
    if (levels.empty()) return false;
    try {
        auto texture = std::make_shared<MemoryTexture>();
        std::string error;
        if (!texture_writer::WriteMipmappedExrToMemory(spec, levels, &texture->bytes, &error)) return false;
        texture->reader = std::make_unique<OIIO::Filesystem::IOMemReader>(
            texture->bytes.data(), texture->bytes.size());
        OIIO::ImageSpec config;
        OIIO::Filesystem::IOProxy *proxy = texture->reader.get();
        config.attribute("oiio:ioproxy", OIIO::TypeDesc::PTR, &proxy);
        if (!system->imagecache()->add_file(OIIO::ustring(Utf8(tx)), nullptr, &config, true)) return false;
        {
            std::lock_guard lock(memoryMutex);
            memoryTextures.push_back(std::move(texture));
            if (!cacheWarnings.insert(Utf8Generic(root)).second) return true;
        }
        std::cerr << "PrismRT: cannot write the texture cache in " << Utf8(root) << " (" << why
                  << "); prepared textures stay in memory and are prepared again by the next run\n";
        return true;
    } catch (std::exception const &) {
        return false;
    }
}

std::shared_ptr<const TextureResource> TextureService::prepare(
    OIIO::ImageBuf const &source, TexturePrepareOptions const &options)
{
    const auto hashStart = std::chrono::steady_clock::now();
    const auto root = m_impl->cacheRoot();
    {
        // Prepared files fall back to memory when the folder cannot be made.
        std::error_code made;
        std::filesystem::create_directories(root, made);
    }
    const OIIO::ImageSpec spec = source.spec();
    if (spec.width <= 0 || spec.height <= 0 || spec.nchannels <= 0 ||
        options.firstChannel < 0 || options.firstChannel >= spec.nchannels ||
        options.channelCount < 0 || options.alphaChannel < -2 ||
        options.alphaChannel >= spec.nchannels || !(options.gamma > 0.0f) ||
        !std::isfinite(options.gamma) || !std::isfinite(options.exposure))
        throw std::invalid_argument("invalid in-memory texture or preparation options");
    OIIO::SHA1 digest;
    m_impl->resourceHashCalls.fetch_add(1, std::memory_order_relaxed);
    const std::string recipe = "PrismTextureImageBufInput-v1;";
    digest.append(recipe.data(), recipe.size());
    const std::array<int, 7> geometry{spec.x, spec.y, spec.width, spec.height,
        spec.full_x, spec.full_y, spec.nchannels};
    digest.append(geometry.data(), sizeof(geometry));
    digest.append(&spec.full_width, sizeof(spec.full_width));
    digest.append(&spec.full_height, sizeof(spec.full_height));
    digest.append(&spec.alpha_channel, sizeof(spec.alpha_channel));
    const auto formatName = spec.format.c_str();
    digest.append(formatName, std::strlen(formatName));
    for (int c = 0; c < spec.nchannels; ++c) {
        const auto name = spec.channel_name(c);
        digest.append(name.data(), name.size());
        const char separator = '\0';
        digest.append(&separator, 1);
    }
    const bool sourceIsUnassociated = spec.get_int_attribute("oiio:UnassociatedAlpha", 0) != 0 ||
        source.file_format_name() == "png";
    const int sourceUnassociatedAlpha = sourceIsUnassociated ? 1 : 0;
    digest.append(&sourceUnassociatedAlpha, sizeof(sourceUnassociatedAlpha));
    const OIIO::ROI roi(spec.x, spec.x + spec.width, spec.y,
        spec.y + spec.height, 0, 1, 0, spec.nchannels);
    std::vector<float> sourcePixels(static_cast<size_t>(spec.width) * spec.height * spec.nchannels);
    if (!source.get_pixels(roi, OIIO::TypeDesc::FLOAT, sourcePixels.data()))
        throw std::runtime_error("cannot read in-memory texture pixels: " + source.geterror());
    m_impl->sourceBytesHashed.fetch_add(sourcePixels.size() * sizeof(float), std::memory_order_relaxed);
    digest.append(sourcePixels.data(), sourcePixels.size() * sizeof(float));
    const std::string key = "oiio-imagebuf:v1:" + digest.digest();
    m_impl->preparationNanoseconds.fetch_add(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - hashStart).count()),
        std::memory_order_relaxed);
    static std::atomic<uint64_t> serial{0};
    const auto materialized = root / ("embedded-" + std::to_string(processId()) + "-" +
        std::to_string(++serial) + ".exr");
    // The pixels read above, written in the source's own format (which the
    // OpenEXR writer stores as it would the ImageBuf's), through the
    // failure-safe writer: OIIO's ImageBuf::write keeps writing after a
    // failed chunk.
    OIIO::ImageSpec materializedSpec = spec;
    materializedSpec.tile_width = materializedSpec.tile_height = materializedSpec.tile_depth = 0;
    if (sourceIsUnassociated)
        materializedSpec.attribute("oiio:UnassociatedAlpha", 1);
    std::string materializeError;
    if (!texture_writer::WriteImageSafely(materialized, materializedSpec, sourcePixels.data(),
                                          OIIO::TypeDesc::FLOAT, &materializeError)) {
        std::error_code ignored;
        std::filesystem::remove(materialized, ignored);
        throw std::runtime_error("cannot materialize in-memory texture: " + materializeError);
    }
    try {
        auto resource = tbb::this_task_arena::isolate([&] { return prepareImpl(materialized, options, key); });
        std::error_code ec;
        std::filesystem::remove(materialized, ec);
        return resource;
    } catch (...) {
        std::error_code ec;
        std::filesystem::remove(materialized, ec);
        throw;
    }
}

bool TextureService::lookup(TextureResource const &resource, TextureLookup const &query,
                            int channelCount, float *result) const
{
    if (!result || channelCount <= 0 || query.firstChannel < 0) return false;
    OIIO::TextureOpt options;
    options.swrap = wrap(query.wrapS);
    options.twrap = wrap(query.wrapT);
    options.firstchannel = query.firstChannel;
    options.mipmode = query.filtering == TextureFiltering::Bilinear
        ? OIIO::TextureOpt::MipModeNoMIP : OIIO::TextureOpt::MipModeAniso;
    // The GPU samplers' limit (maxAnisotropy 16) rather than OpenImageIO's
    // default of 32, so that both devices clamp the same footprints.
    options.anisotropic = kMaxTextureAnisotropy;
    options.interpmode = query.nearest ? OIIO::TextureOpt::InterpClosest
                                       : OIIO::TextureOpt::InterpBilinear;
    auto *handle = readyHandle(resource);
    if (!handle) {
        lookupError() = resource.m_impl->base ? resource.m_impl->base->m_impl->handleError
                                               : resource.m_impl->handleError;
        return false;
    }
    if (m_impl->options.nativeSampler) {
        if (auto const *native = nativeTexture(resource)) {
            if (native->lookup(query, channelCount, result, &lookupError())) return true;
            return false;
        }
    }
    if (query.finestLevel > 0) {
        // OpenImageIO's own option for this, max_mip_res, is for a whole texture system.
        if (auto const *limited = limitedTexture(resource))
            return limited->lookup(query, channelCount, result, &lookupError());
    }
    if (resource.m_impl->system->texture(handle,
            resource.m_impl->system->get_perthread_info(), options, query.s, query.t,
            query.dsdx, query.dtdx, query.dsdy, query.dtdy, channelCount, result))
        return true;
    lookupError() = resource.m_impl->system->geterror();
    return false;
}

std::string const &TextureService::lastError() noexcept { return lookupError(); }

texture_detail::NativeTexture const *TextureService::nativeTexture(TextureResource const &resource) const
{
    // An alias samples its base's file. Called after readyHandle, so the
    // prepared file is complete.
    TextureResource::Impl *impl = resource.m_impl.get();
    while (impl->base) impl = impl->base->m_impl.get();
    std::call_once(impl->nativeOnce, [&] {
        // A texture the native sampler cannot read as OpenImageIO would
        // (one kept in memory, an unusual layout) stays with OpenImageIO.
        std::string why;
        impl->native = texture_detail::NativeTexture::Open(impl->prepared, &m_impl->nativeTileBytesRead, &why);
        (impl->native ? m_impl->nativeTextures : m_impl->nativeFallbacks).fetch_add(1, std::memory_order_relaxed);
        if (!impl->native && prism::load_profile::Enabled())
            prism::load_profile::Mark("texture.native_fallback",
                                      "name=" + Utf8(impl->prepared.filename()) + " why=" + why);
    });
    return impl->native.get();
}

texture_detail::NativeTexture const *TextureService::limitedTexture(TextureResource const &resource) const
{
    TextureResource::Impl *impl = resource.m_impl.get();
    while (impl->base) impl = impl->base->m_impl.get();
    std::call_once(impl->limitedOnce, [&] {
        impl->limited = texture_detail::NativeTexture::FromCache(*impl->system, OIIO::ustring(Utf8(impl->prepared)),
                                                                 impl->width, impl->height, impl->channels);
    });
    return impl->limited.get();
}

OIIO::TextureSystem::TextureHandle *TextureService::readyHandle(TextureResource const &resource) const
{
    // An alias samples its base's handle.
    TextureResource::Impl *impl = resource.m_impl.get();
    while (impl->base) impl = impl->base->m_impl.get();
    if (auto *handle = impl->handle.load(std::memory_order_acquire)) return handle;
    if (impl->pending) {
        const auto waitStart = std::chrono::steady_clock::now();
        std::string const &error = impl->pending->wait();
        m_impl->backgroundWaitNanoseconds.fetch_add(elapsedNanoseconds(waitStart), std::memory_order_relaxed);
        if (!error.empty()) {
            std::call_once(impl->handleOnce, [&] { impl->handleError = error; });
            return nullptr;
        }
    }
    std::call_once(impl->handleOnce, [&] {
        OIIO::TextureSystem &system = *impl->system;
        const OIIO::ustring name(Utf8(impl->prepared));
        auto *handle = system.get_texture_handle(name);
        if (handle && !system.good(handle)) {
            // A file OIIO once failed to open stays broken until invalidated.
            // Nothing samples a broken file, so retrying it is safe.
            (void)system.geterror();
            system.invalidate(name, true);
            handle = system.get_texture_handle(name);
        }
        if (!handle || !system.good(handle)) {
            impl->handleError = "cannot open prepared texture " + Utf8(impl->prepared) + ": " + system.geterror();
            return;
        }
        impl->handle.store(handle, std::memory_order_release);
    });
    return impl->handle.load(std::memory_order_acquire);
}

bool TextureService::readPixels(TextureResource const &resource, int xb, int yb,
                                int xe, int ye, int firstChannel, int channelCount,
                                float *result) const
{
    if (!result || xb < 0 || yb < 0 || xe > resource.width() || ye > resource.height() ||
        xe <= xb || ye <= yb || firstChannel < 0 || channelCount <= 0 ||
        firstChannel + channelCount > resource.channels()) return false;
    OIIO::TextureOpt options;
    auto *handle = readyHandle(resource);
    if (!handle) {
        lookupError() = "prepared texture unavailable";
        return false;
    }
    if (resource.m_impl->system->get_texels(handle,
            resource.m_impl->system->get_perthread_info(), options, 0,
            xb, xe, yb, ye, 0, 1, firstChannel, firstChannel + channelCount,
            OIIO::TypeDesc::FLOAT, result))
        return true;
    lookupError() = resource.m_impl->system->geterror();
    return false;
}

void TextureService::RequestGpuCopies(bool requested) noexcept
{
    // PRISM_GPU_TEXTURE_COPIES=0: the Vulkan device reads no copies.
    const char *copies = std::getenv("PRISM_GPU_TEXTURE_COPIES");
    if (requested && copies && std::string_view(copies) == "0") return;
    gpuCopiesRequested.store(requested, std::memory_order_relaxed);
}

bool TextureService::GpuCopiesRequested() noexcept
{
    return gpuCopiesRequested.load(std::memory_order_relaxed);
}

OIIO::TextureSystem *TextureService::textureSystem() const noexcept { return m_impl->system.get(); }

TextureServiceStats TextureService::stats() const noexcept
{
    TextureServiceStats result;
    result.prepareCalls = m_impl->prepareCalls.load(std::memory_order_relaxed);
    result.memoryCacheHits = m_impl->memoryCacheHits.load(std::memory_order_relaxed);
    result.diskCacheHits = m_impl->diskCacheHits.load(std::memory_order_relaxed);
    result.resourceHashCalls = m_impl->resourceHashCalls.load(std::memory_order_relaxed);
    result.sourceBytesHashed = m_impl->sourceBytesHashed.load(std::memory_order_relaxed);
    result.sourceWaitNanoseconds = m_impl->sourceWaitNanoseconds.load(std::memory_order_relaxed);
    result.contentWaitNanoseconds = m_impl->contentWaitNanoseconds.load(std::memory_order_relaxed);
    result.preparationNanoseconds = m_impl->preparationNanoseconds.load(std::memory_order_relaxed);
    result.coldPreparations = m_impl->coldPreparations.load(std::memory_order_relaxed);
    result.inspectNanoseconds = m_impl->inspectNanoseconds.load(std::memory_order_relaxed);
    result.decodeNanoseconds = m_impl->decodeNanoseconds.load(std::memory_order_relaxed);
    result.pixelNanoseconds = m_impl->pixelNanoseconds.load(std::memory_order_relaxed);
    result.mipNanoseconds = m_impl->mipNanoseconds.load(std::memory_order_relaxed);
    result.publishNanoseconds = m_impl->publishNanoseconds.load(std::memory_order_relaxed);
    result.trimNanoseconds = m_impl->trimNanoseconds.load(std::memory_order_relaxed);
    result.lockWaitNanoseconds = m_impl->lockWaitNanoseconds.load(std::memory_order_relaxed);
    result.gpuWriteNanoseconds = m_impl->gpuWriteNanoseconds.load(std::memory_order_relaxed);
    result.gpuFilesWritten = m_impl->gpuFilesWritten.load(std::memory_order_relaxed);
    result.gpuFilesFromPrepared = m_impl->gpuFilesFromPrepared.load(std::memory_order_relaxed);
    {
        std::lock_guard lock(m_impl->mutex);
        if (auto found = m_impl->diskUsage.find(Utf8Generic(m_impl->cacheRoot())); found != m_impl->diskUsage.end())
            result.diskUsageBytes = found->second.bytes;
    }
    result.backgroundWrites = m_impl->backgroundWrites.load(std::memory_order_relaxed);
    result.backgroundWaitNanoseconds = m_impl->backgroundWaitNanoseconds.load(std::memory_order_relaxed);
    result.aheadRequests = m_impl->aheadRequests.load(std::memory_order_relaxed);
    result.aheadPreparations = m_impl->aheadPreparations.load(std::memory_order_relaxed);
    result.aheadMemoryHits = m_impl->aheadMemoryHits.load(std::memory_order_relaxed);
    long long oiioBytes = 0;
    if (m_impl->system->getattribute("stat:bytes_read", OIIO::TypeInt64, &oiioBytes))
        result.tileBytesRead = uint64_t(oiioBytes);
    result.nativeTileBytesRead = m_impl->nativeTileBytesRead.load(std::memory_order_relaxed);
    result.nativeTextures = m_impl->nativeTextures.load(std::memory_order_relaxed);
    result.nativeFallbacks = m_impl->nativeFallbacks.load(std::memory_order_relaxed);
    result.tileBytesRead += result.nativeTileBytesRead;
    return result;
}

std::string TextureService::textureStatistics() const
{
    return m_impl->system->getstats(2, true);
}

} // namespace prism
