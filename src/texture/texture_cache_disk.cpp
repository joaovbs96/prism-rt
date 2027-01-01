// The texture service's disk cache: invalidating a source's prepared files,
// what it writes counted for the trims, and GPU copies written on first use.
#include "texture_service_impl.h"

#include "cache/trim_engine.h"

#include <map>
#include <set>
#include <memory>
#include <mutex>

namespace prism {
using namespace texture_detail;

namespace {

// The texture systems that forget a prepared file before a trim removes it
// (src/cache/trim_engine.h), each registered once while it lives.
std::mutex gEvictionMutex;
std::map<std::weak_ptr<OIIO::TextureSystem>, uint64_t, std::owner_less<std::weak_ptr<OIIO::TextureSystem>>>
    gEvictionListeners;

void listenForEvictions(std::shared_ptr<OIIO::TextureSystem> const &system)
{
    if (!system) return;
    std::lock_guard lock(gEvictionMutex);
    for (auto it = gEvictionListeners.begin(); it != gEvictionListeners.end();) {
        if (it->first.expired()) {
            prism::cache::RemoveEvictionListener(it->second);
            it = gEvictionListeners.erase(it);
        } else {
            ++it;
        }
    }
    std::weak_ptr<OIIO::TextureSystem> weak = system;
    if (gEvictionListeners.contains(weak)) return;
    gEvictionListeners[weak] = prism::cache::AddEvictionListener([weak](std::filesystem::path const &path) {
        if (!prism::cache::IsPreparedTextureFile(path)) return;
        if (auto live = weak.lock()) live->invalidate(OIIO::ustring(Utf8(path)), true);
    });
}

} // namespace

bool TextureService::invalidate(std::filesystem::path const &source,
                                TexturePrepareOptions const &options)
{
    std::error_code pathError;
    auto absolute = std::filesystem::absolute(source,pathError);
    if (pathError) { pathError.clear(); absolute=source.lexically_normal(); }
    const auto canonical=std::filesystem::weakly_canonical(absolute,pathError);
    if (!pathError) absolute=canonical;
    else { pathError.clear(); absolute=absolute.lexically_normal(); }
    const std::string pathKey = Utf8Generic(absolute);
    const auto root = m_impl->cacheRoot();
    std::shared_ptr<std::mutex> sourceGate;
    {
        std::lock_guard lock(m_impl->mutex);
        auto &slot = m_impl->sourceGates[pathKey];
        if (!slot) slot = std::make_shared<std::mutex>();
        sourceGate = slot;
    }
    const auto sourceWaitStart = std::chrono::steady_clock::now();
    std::lock_guard sourceLock(*sourceGate);
    m_impl->sourceWaitNanoseconds.fetch_add(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - sourceWaitStart).count()), std::memory_order_relaxed);
    uint64_t oldGeneration = 0;
    { std::lock_guard lock(m_impl->mutex); oldGeneration = m_impl->generations[pathKey]; }
    std::string rawFingerprint;
    std::vector<std::string> keys;
    try {
        const std::string oldStamp = sourceStamp(absolute, options, oldGeneration);
        const std::string oldRawStamp = rawSourceStamp(absolute, options, oldGeneration);
        std::lock_guard lock(m_impl->mutex);
        if (auto it = m_impl->sourceFingerprints.find(oldRawStamp); it != m_impl->sourceFingerprints.end())
            rawFingerprint = it->second;
        if (auto it = m_impl->sourcePreparedKeys.find(pathKey); it != m_impl->sourcePreparedKeys.end())
            for (const auto &key : it->second) {
                auto sourceStamps = m_impl->sourceKeyStamps.find(pathKey);
                if (sourceStamps != m_impl->sourceKeyStamps.end()) {
                    auto stampIt = sourceStamps->second.find(key);
                    if (stampIt != sourceStamps->second.end()) {
                        bool matchesOptions = false;
                        for (uint64_t version = 0; version <= oldGeneration; ++version)
                            if (stampIt->second == sourceStamp(absolute, options, version)) {
                                matchesOptions = true;
                                break;
                            }
                        if (matchesOptions) keys.push_back(key);
                    }
                }
            }
        m_impl->generations[pathKey] = oldGeneration + 1;
        for (auto it = m_impl->sourceFingerprints.begin(); it != m_impl->sourceFingerprints.end();) {
            if (it->first.rfind(pathKey + "\n", 0) == 0) it = m_impl->sourceFingerprints.erase(it);
            else ++it;
        }
        for (auto it = m_impl->trustedSourceFingerprints.begin();
             it != m_impl->trustedSourceFingerprints.end();) {
            if (it->first.rfind(pathKey + "\n", 0) == 0) it = m_impl->trustedSourceFingerprints.erase(it);
            else ++it;
        }
    } catch (...) {
        std::lock_guard lock(m_impl->mutex);
        m_impl->generations[pathKey] = oldGeneration + 1;
        // A missing source has no current metadata stamp. Invalidate trusted
        // digests as well: a later replacement may deliberately restore the
        // old size and timestamp, but must still establish its own content.
        for (auto it = m_impl->sourceFingerprints.begin(); it != m_impl->sourceFingerprints.end();) {
            if (it->first.rfind(pathKey + "\n", 0) == 0) it = m_impl->sourceFingerprints.erase(it);
            else ++it;
        }
        for (auto it = m_impl->trustedSourceFingerprints.begin();
             it != m_impl->trustedSourceFingerprints.end();) {
            if (it->first.rfind(pathKey + "\n", 0) == 0) it = m_impl->trustedSourceFingerprints.erase(it);
            else ++it;
        }
    }
    if (keys.empty() && !rawFingerprint.empty())
        keys.push_back(contentKey(absolute, options, rawFingerprint, oldGeneration));
    if (keys.empty()) return false;
    {
        std::lock_guard lock(m_impl->mutex);
        for (const auto &key : keys) {
            if (auto found = m_impl->resources.find(key); found != m_impl->resources.end()) {
                if (!found->second.expired()) return false;
                m_impl->resources.erase(found);
            }
        }
    }
    std::error_code setupError;
    std::filesystem::create_directories(root,setupError);
    if (setupError) {
        std::cerr << "Texture cache invalidation could not access '" << Utf8(root)
                  << "': " << setupError.message() << '\n';
        return false;
    }
    try {
    CrossProcessCacheLock processLock(root);
    std::error_code ec;
    bool allRemoved = true;
    // Prepared files another live process lists stay: it may still read
    // them. This process's own listing does not count, since no resource
    // of this process holds the key any more (checked above).
    std::set<std::string> listedElsewhere;
    for (auto const &manifest : prism::cache::ListManifests(root)) {
        if (!manifest.live || manifest.own) continue;
        listedElsewhere.insert(manifest.used.begin(), manifest.used.end());
        listedElsewhere.insert(manifest.sessionScoped.begin(), manifest.sessionScoped.end());
    }
    for (const std::string &key : keys) {
        const auto tx = root / (key + kPreparedSuffix);
        bool listed = false;
        for (const char *suffix : {kPreparedSuffix, kGpuSuffix, kGpu16Suffix})
            if (listedElsewhere.contains(key + suffix)) listed = true;
        if (listed) { allRemoved = false; continue; }
        m_impl->system->invalidate(OIIO::ustring(Utf8(tx)), true);
        if (std::filesystem::exists(tx) && !std::filesystem::remove(tx, ec)) allRemoved = false;
        ec.clear();
        for (const char *suffix : {kGpuSuffix, kGpu16Suffix}) {
            const auto gpu = root / (key + suffix);
            if (std::filesystem::exists(gpu) && !std::filesystem::remove(gpu, ec)) allRemoved = false;
            ec.clear();
        }
    }
    return allRemoved;
    } catch (const std::exception& error) {
        // The source generation was already advanced above. Cache cleanup is
        // best-effort and must not make a missing source fatal to the renderer.
        std::cerr << "Texture cache invalidation failed for '" << Utf8(absolute)
                  << "': " << error.what() << '\n';
        return false;
    }
}

void TextureService::diskGrowth(std::filesystem::path const &root, uint64_t addedBytes,
                                std::function<void()> const &underLock) const
{
    {
        std::lock_guard lock(m_impl->mutex);
        if (underLock) underLock();
        auto &usage = m_impl->diskUsage[Utf8Generic(root)];
        usage.bytes += addedBytes;
        usage.added += addedBytes;
    }
    // The trims run in the background once enough was written
    // (src/cache/trim_engine.h); files this process lists stay.
    listenForEvictions(m_impl->system);
    prism::cache::NoteWritten(prism::cache::Pool::Scene, addedBytes);
}

std::filesystem::path TextureService::gpuImage(TextureResource const &resource, std::string *error) const
{
    TextureResource::Impl const &impl = *resource.m_impl;
    if (impl.gpu.empty()) {
        if (error) *error = "no GPU copy for this texture";
        return {};
    }
    std::string readError;
    if (gpu_texture::Read(impl.gpu, nullptr, nullptr, &readError)) return impl.gpu;
    // The first GPU use of a texture prepared without a copy (a CPU render,
    // or a cache of an older version), or a copy that was evicted or
    // damaged: write it from the prepared .tx.exr, else from the source if
    // that is still what the resource was prepared from.
    try {
        std::shared_ptr<std::mutex> gate;
        {
            std::lock_guard lock(m_impl->mutex);
            auto &slot = m_impl->pending["gpu:" + Utf8Generic(impl.gpu)];
            if (!slot) slot = std::make_shared<std::mutex>();
            gate = slot;
        }
        std::lock_guard writing(*gate);
        if (gpu_texture::Read(impl.gpu, nullptr, nullptr, nullptr)) return impl.gpu;
        const auto start = std::chrono::steady_clock::now();
        uint64_t written = 0;
        bool done = false;
        // A .tx.exr still being written in the background is not waited for:
        // the source decode is no slower than its writer.
        bool preparedReady = true;
        for (auto const *at = &impl; at; at = at->base ? at->base->m_impl.get() : nullptr)
            if (at->pending && (!at->pending->done() || !at->pending->error.empty())) preparedReady = false;
        static const bool fromSourceOnly = [] {
            const char *value = std::getenv("PRISM_GPU_COPY_FROM_SOURCE");
            return value && *value == '1';
        }();
        std::string preparedWhy;
        if (preparedReady && !fromSourceOnly) {
            gpu_texture::Header header{};
            std::vector<uint8_t> level0;
            PreparationBudget::Reservation reservation(
                PreparationBudget::instance(),
                uint64_t(std::max(impl.width, 1)) * uint64_t(std::max(impl.height, 1)) *
                    uint64_t(std::max(impl.channels, 1)) * sizeof(float) * 3);
            if (gpu_texture::LevelZeroFromPrepared(impl.prepared, &header, &level0, &preparedWhy) ==
                    gpu_texture::PreparedLevel::Done &&
                int(header.width) == impl.width && int(header.height) == impl.height &&
                int(header.channels) == impl.channels) {
                const std::vector<uint8_t> payload =
                    gpu_texture::BuildMipChain(level0.data(), header.width, header.height, header.channels,
                                               header.component, header.flags & gpu_texture::kAlphaWeighted);
                std::vector<uint8_t>().swap(level0);
                if (!gpu_texture::Write(impl.gpu, header, payload.data(), error, &written)) return {};
                m_impl->gpuFilesFromPrepared.fetch_add(1, std::memory_order_relaxed);
                done = true;
            }
        }
        if (!done) {
            std::error_code ec;
            if (impl.source.empty() || !std::filesystem::is_regular_file(impl.source, ec)) {
                if (error) *error = readError + " (and no source file to write it from)";
                return {};
            }
            if (sourceStamp(impl.source, impl.options, impl.version.generation) !=
                impl.version.interpretationIdentity) {
                if (error) *error = "the source changed since it was prepared";
                return {};
            }
            SourceImage source = OpenSource(impl.source);
            if (source.format != "jpeg") source.closeInspected();
            PreparationBudget::Reservation reservation(PreparationBudget::instance(), PreparationBytes(source.spec));
            DecodedImage decoded = DecodeSource(impl.source, impl.options, source);
            if (decoded.width != impl.width || decoded.height != impl.height || decoded.channels != impl.channels) {
                if (error) *error = "the source no longer matches its prepared texture";
                return {};
            }
            if (!WriteGpuFile(impl.gpu, decoded, error, &written)) return {};
            if (prism::load_profile::Enabled())
                prism::load_profile::Mark("texture.gpu_copy", "name=" + Utf8(impl.source.filename()) +
                                                                  " from=source why=" + preparedWhy);
        }
        m_impl->gpuFilesWritten.fetch_add(1, std::memory_order_relaxed);
        m_impl->gpuWriteNanoseconds.fetch_add(elapsedNanoseconds(start), std::memory_order_relaxed);
        diskGrowth(impl.gpu.parent_path(), written, {});
        return impl.gpu;
    } catch (std::exception const &failure) {
        if (error) *error = failure.what();
        return {};
    }
}

std::filesystem::path TextureService::gpuImage(TextureResource const &resource, int precision,
                                               std::string *error) const
{
    // Isolated like a preparation (TextureService::prepare).
    std::filesystem::path path = tbb::this_task_arena::isolate([&] { return gpuImage(resource, error); });
    if (path.empty() || precision != 16) return path;
    gpu_texture::Header header{};
    if (!gpu_texture::Read(path, &header, nullptr, error)) return {};
    const bool srgb = header.component == gpu_texture::Component::Srgb8;
    if ((!srgb && header.component != gpu_texture::Component::Unorm8) || header.levelCount <= 1) return path;
    std::string name = Utf8(path.filename());
    name.replace(name.size() - std::string_view(kGpuSuffix).size(), std::string_view::npos, kGpu16Suffix);
    const std::filesystem::path wide = path.parent_path() / name;
    if (gpu_texture::Read(wide, nullptr, nullptr, nullptr)) return wide;
    try {
        std::shared_ptr<std::mutex> gate;
        {
            std::lock_guard lock(m_impl->mutex);
            auto &slot = m_impl->pending["gpu:" + Utf8Generic(wide)];
            if (!slot) slot = std::make_shared<std::mutex>();
            gate = slot;
        }
        std::lock_guard writing(*gate);
        if (gpu_texture::Read(wide, nullptr, nullptr, nullptr)) return wide;
        std::vector<uint8_t> payload;
        if (!gpu_texture::Read(path, &header, &payload, error)) return {};
        const size_t values = size_t(header.width) * header.height * header.channels;
        const uint64_t first = header.levels[0].offset;
        if (header.levels[0].bytes < values || payload.size() < first + values) {
            if (error) *error = "the GPU copy's level 0 is truncated";
            return {};
        }
        std::vector<uint16_t> level0(values);
        const auto component = srgb ? gpu_texture::Component::Float16 : gpu_texture::Component::Unorm16;
        uint32_t flags = header.flags;
        float peak = header.peak;
        if (srgb) {
            // The decoded colours as half floats: more bits than the codes have
            // in every level. In chunks, so that no float copy of the whole
            // image is held; the statistics are those of all its floats.
            const size_t texels = size_t(header.width) * header.height;
            constexpr size_t chunk = size_t(1) << 14;
            std::atomic<bool> quantized{true};
            std::atomic<float> largest{0.0f};
            const auto convert = [&](size_t k) {
                const size_t begin = k * chunk, count = std::min(chunk, texels - begin);
                std::vector<float> decoded(count * header.channels);
                gpu_texture::DecodeSrgb8(payload.data() + first + begin * header.channels, count, header.channels,
                                         decoded.data());
                gpu_texture::EncodeExact(component, decoded.data(), decoded.size(),
                                         reinterpret_cast<uint8_t *>(level0.data() + begin * header.channels), header.channels);
                uint32_t chunkFlags = 0;
                float chunkPeak = 0.0f;
                gpu_texture::FloatStatistics(decoded.data(), decoded.size(), &chunkFlags, &chunkPeak);
                if (!(chunkFlags & gpu_texture::kQuantized8)) quantized.store(false, std::memory_order_relaxed);
                float seen = largest.load(std::memory_order_relaxed);
                while (seen < chunkPeak && !largest.compare_exchange_weak(seen, chunkPeak, std::memory_order_relaxed)) {}
            };
            tbb::this_task_arena::isolate(
                [&] { tbb::parallel_for(size_t(0), (texels + chunk - 1) / chunk, convert); });
            flags = (quantized ? gpu_texture::kQuantized8 : 0u) | (header.flags & gpu_texture::kAlphaWeighted);
            peak = largest;
        } else {
            for (size_t i = 0; i < values; ++i) level0[i] = uint16_t(payload[first + i] * 257u);
        }
        std::vector<uint8_t>().swap(payload);
        const gpu_texture::Header wideHeader = gpu_texture::MakeHeader(header.width, header.height, header.channels,
                                                                       component, flags, peak, 0);
        const std::vector<uint8_t> chain = tbb::this_task_arena::isolate([&] {
            return gpu_texture::BuildMipChain(level0.data(), header.width, header.height, header.channels,
                                              component,
                                              header.flags & gpu_texture::kAlphaWeighted);
        });
        uint64_t written = 0;
        if (!gpu_texture::Write(wide, wideHeader, chain.data(), error, &written)) return {};
        m_impl->gpuFilesWritten.fetch_add(1, std::memory_order_relaxed);
        diskGrowth(wide.parent_path(), written, {});
        return wide;
    } catch (std::exception const &failure) {
        if (error) *error = failure.what();
        return {};
    }
}

} // namespace prism
