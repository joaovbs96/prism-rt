#pragma once

// Material resources (texture files) published into the material cache:
// content-addressed copies the texture service trusts. The resolver a
// resource is read through is abstract here (MaterialResourceReader): plain
// files for the glTF and OBJ loaders, USD's Ar for the USD loaders
// (resolved_resource.h).

#include <cctype>
#include <cerrno>

#include "cache/cache.h"
#include "cache/disk_guard.h"
#include "cache/cache_formats.h"
#include "texture/texture_service.h"
#include "texture/ktx2_image.h"
#include "core/fingerprint_records.h"
#include "core/utf8_path.h"
#include <OpenImageIO/filesystem.h>
#include <OpenImageIO/hash.h>
#include <OpenImageIO/imageio.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <process.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#else
#include <unistd.h>
#include <fcntl.h>
#include <sys/file.h>
#endif

namespace prism::materialx {

// A resolver context, type-erased: requests for one resource share their
// work only within equal contexts (operator== of the wrapped value). The
// default context is that of plain files.
class MaterialResourceContext {
public:
    MaterialResourceContext() = default;
    template <class T>
    explicit MaterialResourceContext(T value) : holder(std::make_shared<Holder<T>>(std::move(value))) {}
    bool operator==(MaterialResourceContext const& other) const
    {
        if (!holder || !other.holder) return !holder && !other.holder;
        return holder->equals(*other.holder);
    }
private:
    struct Base {
        virtual ~Base() = default;
        virtual bool equals(Base const& other) const = 0;
    };
    template <class T>
    struct Holder : Base {
        explicit Holder(T v) : value(std::move(v)) {}
        bool equals(Base const& other) const override
        {
            auto const* same = dynamic_cast<Holder const*>(&other);
            return same && same->value == value;
        }
        T value;
    };
    std::shared_ptr<const Base> holder;
};

// How a resource is read: its resolved path, the resolver's identity (part
// of the texture service's source identity), its context, and how to open
// it (nullopt: it cannot be opened; null bytes: it cannot be read).
struct MaterialResourceReader {
    using Bytes = std::pair<std::shared_ptr<const char>, size_t>;
    std::string path;
    std::string resolverIdentity;
    MaterialResourceContext context;
    // The resolver's modification timestamp of the asset, when it has one. It
    // tells apart versions of an asset that is not a local file (an in-memory
    // or package asset) in a long-lived process; files carry their own.
    std::string modification;
    std::function<std::optional<Bytes>()> open;
    // For a resource that is not a local file and whose bytes no image reader
    // of the texture service takes (raw pixels a resolver serves from memory):
    // its image encoded in a format they read, with that format's extension.
    // Optional; nothing when it cannot decode the resource either, or must not:
    // a damaged file of a format those readers know stays unreadable.
    struct Decoded {
        std::vector<char> bytes;
        std::string extension;
    };
    std::function<std::optional<Decoded>()> decode;
    // Neither a local file nor a member of a package (a texture a resolver
    // serves from memory): its copy goes to the process's session folder of
    // the cache directory (cache::SessionDirectory), not the persistent cache.
    bool ephemeral = false;
};

// The resolver identity of plain files: that of USD's default resolver
// context, so the glTF/OBJ loaders and the USD loaders key a file alike
// (prism_material_resource_test checks it against
// ArResolverContext().GetDebugString()).
inline constexpr char const* kFileResolverIdentity = "";

// A reader of a local file, as its whole contents.
inline MaterialResourceReader FileResourceReader(std::filesystem::path const& file)
{
    MaterialResourceReader reader;
    reader.path = Utf8(file);
    reader.resolverIdentity = kFileResolverIdentity;
    reader.open = [file]() -> std::optional<MaterialResourceReader::Bytes> {
        std::ifstream in(file, std::ios::binary | std::ios::ate);
        if (!in) return std::nullopt;
        const std::streamoff size = in.tellg();
        if (size < 0) return MaterialResourceReader::Bytes{nullptr, 0};
        std::shared_ptr<char> bytes(new char[size_t(size) ? size_t(size) : 1], std::default_delete<char[]>());
        in.seekg(0);
        if (size && !in.read(bytes.get(), size)) return MaterialResourceReader::Bytes{nullptr, 0};
        return MaterialResourceReader::Bytes{std::move(bytes), size_t(size)};
    };
    return reader;
}

struct ResolvedMaterialResource;
struct ResolvedMaterialResourceStats {
    uint64_t sourceReadCalls = 0;
    uint64_t sourceHashCalls = 0;
    uint64_t sourceBytesRead = 0;
    uint64_t waitNanoseconds = 0;
};
namespace resource_detail {
struct Entry {
    MaterialResourceContext context;
    std::promise<std::shared_ptr<const ResolvedMaterialResource>> promise;
    std::shared_future<std::shared_ptr<const ResolvedMaterialResource>> future =
        promise.get_future().share();
};
struct Registry {
    std::mutex mutex;
    std::map<std::string, std::vector<std::shared_ptr<Entry>>> records;
    std::map<std::string, std::string> verifiedPublications;
    std::atomic<uint64_t> sourceReadCalls{0}, sourceHashCalls{0}, sourceBytesRead{0}, waitNanoseconds{0};
    // Requests answered by a persistent fingerprint record.
    std::atomic<uint64_t> recordHits{0};
};
// One per process, in the core library (src/core/module_state.cpp).
PRISM_INTERNAL_API Registry& GetRegistry();
inline prism::materialx::ResolvedMaterialResourceStats GetStats() {
    auto& registry = GetRegistry();
    return {registry.sourceReadCalls.load(std::memory_order_relaxed),
            registry.sourceHashCalls.load(std::memory_order_relaxed),
            registry.sourceBytesRead.load(std::memory_order_relaxed),
            registry.waitNanoseconds.load(std::memory_order_relaxed)};
}
class PublicationLock {
public:
    explicit PublicationLock(std::filesystem::path const& path) {
#ifdef _WIN32
        const auto identity = Utf8Generic(std::filesystem::absolute(path));
        const auto name = "Local\\PrismMaterialResource-" + OIIO::SHA1::digest(identity.data(), identity.size());
        handle = CreateMutexA(nullptr, FALSE, name.c_str());
        if (!handle) throw std::runtime_error("cannot create material publication mutex");
        const DWORD result = WaitForSingleObject(handle, INFINITE);
        if (result != WAIT_OBJECT_0 && result != WAIT_ABANDONED) {
            CloseHandle(handle); handle = nullptr;
            throw std::runtime_error("cannot lock material publication");
        }
#else
        handle = open((Utf8(path) + ".lock").c_str(), O_CREAT | O_RDWR, 0600);
        if (handle < 0 && (errno == EACCES || errno == EPERM || errno == EROFS)) {
            // A read-only cache folder cannot hold the lock file: lock a file named
            // after the path in the temporary folder instead, as the Windows build
            // names its mutex after the path.
            const auto identity = Utf8Generic(std::filesystem::absolute(path));
            const auto fallback = std::filesystem::temp_directory_path() /
                ("PrismMaterialResource-" + OIIO::SHA1::digest(identity.data(), identity.size()) + ".lock");
            handle = open(fallback.c_str(), O_CREAT | O_RDWR, 0600);
        }
        if (handle < 0 || flock(handle, LOCK_EX) != 0) {
            if (handle >= 0) close(handle);
            throw std::runtime_error("cannot lock material publication");
        }
#endif
    }
    ~PublicationLock() {
#ifdef _WIN32
        ReleaseMutex(handle); CloseHandle(handle);
#else
        flock(handle, LOCK_UN); close(handle);
#endif
    }
private:
#ifdef _WIN32
    HANDLE handle = nullptr;
#else
    int handle = -1;
#endif
};
inline bool Matches(std::filesystem::path const& path, const char* bytes, size_t size) {
    if (std::filesystem::file_size(path) != size) return false;
    std::ifstream input(path, std::ios::binary);
    std::array<char, 64 * 1024> buffer;
    size_t offset = 0;
    while (offset < size) {
        const size_t count = std::min(buffer.size(), size - offset);
        if (!input.read(buffer.data(), static_cast<std::streamsize>(count)) ||
            std::memcmp(buffer.data(), bytes + offset, count) != 0) return false;
        offset += count;
    }
    return true;
}

// Why OpenImageIO does not open `bytes` as an image (it reads the header only,
// trying the reader of `extension` first); empty when it does.
inline std::string ImageProblem(const char* bytes, size_t size, const std::string& extension)
{
    OIIO::Filesystem::IOMemReader proxy(bytes, size);
    auto input = OIIO::ImageInput::open("resource" + extension, nullptr, &proxy);
    if (!input) {
        std::string problem = OIIO::geterror();
        return problem.empty() ? "it cannot be read as an image" : problem;
    }
    input->close();
    return {};
}

// A KTX2 resource (KHR_texture_basisu) is published as the PNG of its level 0
// (texture/ktx2_image.h): the MDL SDK's image reader and texture preparation
// take it like any 8-bit image. Its fingerprint stays the KTX2 file's. Without
// KTX2 support the bytes are published as they are and the texture fails to
// load, which is reported once.
inline bool TranscodeKtx2(const char* bytes, size_t size, std::vector<char>* png)
{
    if (!prism::ktx2::IsKtx2(bytes, size)) return false;
    if (!prism::ktx2::Supported()) {
        static std::once_flag once;
        std::call_once(once, [] {
            std::cerr << "PrismRT: KTX2 textures are not read: this build has no KTX2 support (PRISM_ENABLE_KTX)\n";
        });
        return false;
    }
    *png = prism::ktx2::TranscodeToPng(bytes, size);
    return true;
}
} // namespace resource_detail

inline ResolvedMaterialResourceStats GetResolvedMaterialResourceStats() {
    return resource_detail::GetStats();
}

struct ResolvedMaterialResource {
    std::filesystem::path path;
    std::string fingerprint;
    uint64_t sourceBytes = 0;
    // For a resource read through a resolver: why OpenImageIO does not open it
    // as an image, when nothing else decodes it either (else empty). It is
    // published all the same; whoever reads the copy fails on it.
    std::string unreadable;
    // Keep trusted-source generations alive from early preparation until a
    // native texture runtime acquires the same shared service.
    std::shared_ptr<prism::TextureService> textureService;
};
struct MaterialResourceResult {
    std::shared_ptr<const ResolvedMaterialResource> resource;
    uint64_t bytesRead = 0; // This request's work, zero on a retained-version hit.
};

// The extension image readers know a file by: the authored one, unless the
// file is a common image format behind another name (RenderMan .tex files
// are OpenEXR or TIFF images).
inline std::string ImageExtensionFor(std::string authored, const char* bytes, size_t size)
{
    // The extension of a file inside a package ("model.glb[wood.webp]") ends with the bracket.
    authored.erase(authored.find_last_not_of(']') + 1);
    std::string lower;
    for (char c : authored) lower += char(std::tolower(static_cast<unsigned char>(c)));
    static const char* const known[] = {".exr", ".tif", ".tiff", ".tx", ".png", ".jpg", ".jpeg",
                                        ".hdr", ".tga", ".bmp", ".psd", ".dds", ".webp", ".ppm", ".ktx2"};
    for (const char* extension : known)
        if (lower == extension) return authored;
    auto starts = [&](std::initializer_list<unsigned char> magic) {
        if (size < magic.size()) return false;
        size_t i = 0;
        for (unsigned char c : magic)
            if (static_cast<unsigned char>(bytes[i++]) != c) return false;
        return true;
    };
    if (starts({0x76, 0x2f, 0x31, 0x01})) return ".exr";
    if (starts({'I', 'I', 0x2a, 0x00}) || starts({'M', 'M', 0x00, 0x2a}) ||
        starts({'I', 'I', 0x2b, 0x00}) || starts({'M', 'M', 0x00, 0x2b})) return ".tif";
    if (starts({0x89, 'P', 'N', 'G'})) return ".png";
    if (starts({0xff, 0xd8, 0xff})) return ".jpg";
    if (starts({0xab, 'K', 'T', 'X', ' ', '2', '0', 0xbb})) return ".ktx2";
    return authored;
}

// In-memory resource bytes (a glTF image embedded in a buffer or a data URI)
// published like PrepareMaterialResource's artifacts: content-addressed
// (<sha1><extension>) in cacheDir, written once through a temporary file and
// a rename, and registered with the texture service as a trusted source.
inline std::shared_ptr<const ResolvedMaterialResource> PublishMaterialResourceBytes(
    const char* bytes, size_t size, const std::string& extension, const std::filesystem::path& cacheDir)
{
    if (!bytes || !size) throw std::runtime_error("empty material resource");
    const auto textures = prism::TextureService::Acquire();
    auto resource = std::make_shared<ResolvedMaterialResource>();
    resource->fingerprint = OIIO::SHA1::digest(bytes, size);
    resource->textureService = textures;
    resource->sourceBytes = size;
    std::filesystem::create_directories(cacheDir);
    std::string published = ImageExtensionFor(extension, bytes, size);
    std::vector<char> transcoded;
    if (resource_detail::TranscodeKtx2(bytes, size, &transcoded)) {
        bytes = transcoded.data();
        size = transcoded.size();
        published = ".ktx2.png";
    }
    resource->path = cacheDir / Utf8Path(resource->fingerprint + published);
    resource_detail::PublicationLock publication(resource->path);
    // Listed before it is looked at, so that no trim removes a file found
    // here before it is returned (src/cache/store.h).
    prism::cache::MarkUsed(resource->path);
    std::error_code error;
    if (std::filesystem::exists(resource->path)) {
        if (!resource_detail::Matches(resource->path, bytes, size))
            throw std::runtime_error("corrupt material resource cache artifact: " + Utf8(resource->path));
    } else {
#ifdef _WIN32
        const auto process = _getpid();
#else
        const auto process = getpid();
#endif
        auto ticket = prism::cache::BeginListedWrite(resource->path, size, prism::cache::WriteClass::Required);
        if (!ticket.write())
            throw std::runtime_error("cannot materialize resource: the disk is below the cache's free-space floor");
        const auto temporary = Utf8Path(Utf8(resource->path) + "." + std::to_string(process) + "." +
            std::to_string(prism::NextTemporaryFileSerial()) + ".tmp");
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            if (!out || !out.write(bytes, static_cast<std::streamsize>(size)))
                throw std::runtime_error("cannot materialize resource: " + Utf8(temporary));
            out.close();
            if (!out) throw std::runtime_error("cannot close material resource: " + Utf8(temporary));
        }
        std::filesystem::rename(temporary, resource->path, error);
        if (error) {
            std::filesystem::remove(temporary, error);
            if (!std::filesystem::is_regular_file(resource->path))
                throw std::runtime_error("cannot publish material resource: " + Utf8(resource->path));
        } else {
            ticket.Written(size);
        }
    }
    textures->registerTrustedSource(resource->path, {"sha1", "1", resource->fingerprint});
    return resource;
}

// Owned resolver inputs only. The registry never calls Hydra or traverses a
// stage. Waiters release the map mutex before waiting or opening an asset.
inline MaterialResourceResult PrepareMaterialResource(
    const MaterialResourceReader& reader,
    const std::string& sourceVersion,
    const std::filesystem::path& cacheDir,
    const std::string& extension)
{
    auto* registry = &resource_detail::GetRegistry();
    const auto textures = prism::TextureService::Acquire();
    prism::TexturePrepareOptions options;
    options.resolverIdentity = reader.resolverIdentity;
    options.sourceVersion = sourceVersion;
    std::error_code error;
    const std::filesystem::path file = Utf8Path(reader.path);
    const bool fileBacked = std::filesystem::is_regular_file(file, error);
    const std::string version = fileBacked
        ? textures->sourceIdentity(file, options)
        : reader.path + "\nresolver-version:" + sourceVersion +
              (reader.modification.empty() ? std::string() : "\nmodified:" + reader.modification);
    const std::string key = Utf8Generic(std::filesystem::absolute(cacheDir)) +
        "\n" + extension + "\n" + version;
    std::shared_ptr<resource_detail::Entry> entry;
    bool owner = false;
    {
        std::lock_guard lock(registry->mutex);
        auto& entries = registry->records[key];
        for (auto const& candidate : entries)
            if (candidate->context == reader.context) { entry = candidate; break; }
        if (!entry) {
            entry = std::make_shared<resource_detail::Entry>();
            entry->context = reader.context;
            entries.push_back(entry);
            owner = true;
        }
    }
    if (!owner) {
        const auto waitStart = std::chrono::steady_clock::now();
        std::shared_ptr<const ResolvedMaterialResource> resource;
        try {
            resource = entry->future.get();
        } catch (...) {
            registry->waitNanoseconds.fetch_add(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - waitStart).count()), std::memory_order_relaxed);
            throw;
        }
        registry->waitNanoseconds.fetch_add(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - waitStart).count()), std::memory_order_relaxed);
        if (std::filesystem::is_regular_file(resource->path)) return {resource, 0};
        // A manually removed artifact needs materialization again. Only erase
        // the exact entry, so a concurrent replacement cannot be discarded.
        {
            std::lock_guard lock(registry->mutex);
            auto found = registry->records.find(key);
            if (found != registry->records.end()) {
                std::erase(found->second, entry);
                if (found->second.empty()) registry->records.erase(found);
            }
        }
        return PrepareMaterialResource(reader, sourceVersion, cacheDir, extension);
    }
    std::filesystem::path temporary;
    try {
        // A file this cache already holds, unchanged since (see
        // fingerprint_records.h): its digest and artifact come from the
        // record instead of reading and hashing it again.
        // PRISM_CACHE_FORMAT(materials.resource-record) begin
        const std::string recordIdentity = fileBacked
            ? "material-resource" + prism::cache::format::Tag(prism::cache::format::kMaterials) + "\n" + version +
                  "\n" + fingerprint_records::FileChangeStamp(file) + "\n" + extension
            : std::string();
        // PRISM_CACHE_FORMAT(materials.resource-record) end
        fingerprint_records::Record record;
        if (fileBacked && fingerprint_records::Read(cacheDir, recordIdentity, &record) &&
            record.artifact.find_first_of("/\\") == std::string::npos) {
            const auto artifact = cacheDir / Utf8Path(record.artifact);
            // Listed before its stamp is checked (see PublishMaterialResourceBytes).
            prism::cache::MarkUsed(artifact);
            std::error_code statError;
            const auto sourceBytes = std::filesystem::file_size(file, statError);
            if (!statError && fingerprint_records::FileStamp(artifact) == record.artifactStamp &&
                textures->sourceIdentity(file, options) == version) {
                auto resource = std::make_shared<ResolvedMaterialResource>();
                resource->path = artifact;
                resource->fingerprint = record.fingerprint;
                resource->sourceBytes = sourceBytes;
                resource->textureService = textures;
                {
                    const auto stamp = textures->sourceIdentity(resource->path);
                    std::lock_guard lock(registry->mutex);
                    registry->verifiedPublications[stamp] = resource->fingerprint;
                }
                textures->registerTrustedSource(resource->path, {"sha1", "1", resource->fingerprint});
                registry->recordHits.fetch_add(1, std::memory_order_relaxed);
                entry->promise.set_value(resource);
                return {resource, 0};
            }
        }
        registry->sourceReadCalls.fetch_add(1, std::memory_order_relaxed);
        auto opened = reader.open ? reader.open() : std::nullopt;
        if (!opened) throw std::runtime_error("cannot open material resource: " + reader.path);
        const auto bytes = std::move(opened->first);
        const size_t size = opened->second;
        if (!bytes) throw std::runtime_error("cannot read material resource: " + reader.path);
        registry->sourceBytesRead.fetch_add(static_cast<uint64_t>(size), std::memory_order_relaxed);
        auto resource = std::make_shared<ResolvedMaterialResource>();
        registry->sourceHashCalls.fetch_add(1, std::memory_order_relaxed);
        resource->fingerprint = OIIO::SHA1::digest(bytes.get(), size);
        resource->textureService = textures;
        resource->sourceBytes = size;
        if (fileBacked && textures->sourceIdentity(file, options) != version)
            throw std::runtime_error("material resource changed while reading: " + reader.path);
        const std::filesystem::path artifactDir =
            !fileBacked && reader.ephemeral ? prism::cache::SessionDirectory(cacheDir) : cacheDir;
        std::filesystem::create_directories(artifactDir);
        const char* data = reinterpret_cast<const char*>(bytes.get());
        size_t dataSize = size;
        std::string published = ImageExtensionFor(extension, data, size);
        std::vector<char> transcoded;
        if (resource_detail::TranscodeKtx2(data, size, &transcoded)) {
            data = transcoded.data();
            dataSize = transcoded.size();
            published = ".ktx2.png";
        }
        std::optional<MaterialResourceReader::Decoded> decoded;
        if (!fileBacked && transcoded.empty() && reader.decode)
            resource->unreadable = resource_detail::ImageProblem(data, dataSize, published);
        if (!resource->unreadable.empty()) {
            decoded = reader.decode();
            if (decoded && !decoded->bytes.empty()) {
                data = decoded->bytes.data();
                dataSize = decoded->bytes.size();
                published = decoded->extension;
                // Raw pixels carry neither size nor format: the artifact is
                // named after the decoded image.
                resource->fingerprint = OIIO::SHA1::digest(data, dataSize);
                resource->unreadable.clear();
            }
        }
        resource->path = artifactDir / Utf8Path(resource->fingerprint + published);
        resource_detail::PublicationLock publication(resource->path);
        // Listed before it is looked at (see PublishMaterialResourceBytes).
        if (artifactDir == cacheDir) prism::cache::MarkUsed(resource->path);
        if (std::filesystem::exists(resource->path)) {
            const auto stamp = textures->sourceIdentity(resource->path);
            bool verified = false;
            {
                std::lock_guard lock(registry->mutex);
                auto found = registry->verifiedPublications.find(stamp);
                verified = found != registry->verifiedPublications.end() &&
                    found->second == resource->fingerprint;
            }
            if (!verified && !resource_detail::Matches(resource->path, data, dataSize))
                throw std::runtime_error("corrupt material resource cache artifact: " + Utf8(resource->path));
        }

        if (!std::filesystem::exists(resource->path)) {
    #ifdef _WIN32
            const auto process = _getpid();
#else
            const auto process = getpid();
#endif
            auto ticket = prism::cache::BeginListedWrite(resource->path, dataSize, prism::cache::WriteClass::Required);
            if (!ticket.write())
                throw std::runtime_error("cannot materialize resource: the disk is below the cache's free-space floor");
            temporary = Utf8Path(Utf8(resource->path) + "." + std::to_string(process) + "." +
                std::to_string(prism::NextTemporaryFileSerial()) + ".tmp");
            {
                std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
                if (!out || !out.write(data, static_cast<std::streamsize>(dataSize)))
                    throw std::runtime_error("cannot materialize resource: " + Utf8(temporary));
                out.close();
                if (!out) throw std::runtime_error("cannot close material resource: " + Utf8(temporary));
            }
            std::filesystem::rename(temporary, resource->path, error);
            if (error) {
                if (!std::filesystem::is_regular_file(resource->path))
                    throw std::runtime_error("cannot publish material resource: " + error.message());
                std::filesystem::remove(temporary, error);
            } else {
                ticket.Written(dataSize);
            }
        }
        {
            const auto stamp = textures->sourceIdentity(resource->path);
            std::lock_guard lock(registry->mutex);
            registry->verifiedPublications[stamp] = resource->fingerprint;
            while (registry->verifiedPublications.size() > 4096)
                registry->verifiedPublications.erase(registry->verifiedPublications.begin());
        }
        textures->registerTrustedSource(resource->path, {"sha1", "1", resource->fingerprint});
        if (fileBacked)
            fingerprint_records::Write(cacheDir, recordIdentity, {resource->fingerprint,
                Utf8(resource->path.filename()), fingerprint_records::FileStamp(resource->path)});
        entry->promise.set_value(resource);
        // Bound only unreferenced completed bookkeeping; prepared file policy
        // remains with the existing material cache and TextureService.
        {
            std::lock_guard lock(registry->mutex);
            if (registry->records.size() > 4096) {
                for (auto it = registry->records.begin(); it != registry->records.end();) {
                    if (it->first != key) {
                        std::erase_if(it->second, [](auto const& record) {
                            return record.use_count() == 1 && record->future.wait_for(
                                std::chrono::seconds(0)) == std::future_status::ready;
                        });
                    }
                    if (it->second.empty()) it = registry->records.erase(it); else ++it;
                    if (registry->records.size() <= 4096) break;
                }
            }
        }
        return {resource, size};
    } catch (...) {
        if (!temporary.empty()) std::filesystem::remove(temporary, error);
        entry->promise.set_exception(std::current_exception());
        std::lock_guard lock(registry->mutex);
        auto found = registry->records.find(key);
        if (found != registry->records.end()) {
            std::erase(found->second, entry);
            if (found->second.empty()) registry->records.erase(found);
        }
        throw;
    }
}
} // namespace prism::materialx
