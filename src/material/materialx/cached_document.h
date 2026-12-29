#pragma once

// An in-memory MaterialX document as an immutable .mtlx file in the material
// cache, for MDLMaterial (which compiles from a path and resolves textures
// beside it). Content-named: material edits and concurrent processes must not
// overwrite a document an MDL transaction still references.

#include <OpenImageIO/hash.h>

#include "cache/cache.h"
#include "cache/disk_guard.h"
#include "core/module_state.h"
#include "core/utf8_path.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace prism::materialx {

namespace resource_detail {
// Holds the PublicationLock of `path` (material_resource.h, whose system headers
// stay out of this one) until the result is destroyed; null when it is refused.
PRISM_INTERNAL_API std::shared_ptr<void> LockPublication(const std::filesystem::path& path);
} // namespace resource_detail

// cacheDir / "<prefix><sha1 of xml>.mtlx", written once (temporary file and
// rename). Throws when it cannot be written.
inline std::filesystem::path PublishMaterialXDocument(const std::string& xml, const std::filesystem::path& cacheDir,
                                                      const std::string& prefix = "standalone_")
{
    const std::filesystem::path path = cacheDir / (prefix + OIIO::SHA1::digest(xml.data(), xml.size()) + ".mtlx");
    std::filesystem::create_directories(cacheDir);
    prism::cache::MarkUsed(path);
#ifdef _WIN32
    // One publisher at a time: Windows refuses plain opens of a name while a
    // rename creates or replaces it, and MaterialX opens the document by name.
    const auto publication = resource_detail::LockPublication(path);
#endif
    if (std::filesystem::exists(path)) return path;
#ifdef _WIN32
    const auto process = _getpid();
#else
    const auto process = getpid();
#endif
    auto ticket = prism::cache::BeginListedWrite(path, xml.size(), prism::cache::WriteClass::Required);
    if (!ticket.write())
        throw std::runtime_error("Cannot write recovered MaterialX document: the disk is below the cache's free-space floor");
    const auto staging = Utf8Path(Utf8(path) + ".tmp-" + std::to_string(process) + "-" +
                                  std::to_string(prism::NextTemporaryFileSerial()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove(path, ec); }
    } cleanup{staging};
    // Its name is not a temporary one to a trim (cache/policy.h), which could remove it before the rename.
    prism::cache::MarkUsed(staging);
    {
        std::ofstream output(staging, std::ios::binary | std::ios::trunc);
        output << xml;
        output.close();
        if (!output) throw std::runtime_error("Cannot write recovered MaterialX document");
    }
    std::error_code error;
    std::filesystem::rename(staging, path, error);
    // A concurrent process may have published identical content first.
    if (error && !std::filesystem::exists(path))
        throw std::filesystem::filesystem_error("Publish recovered MaterialX", staging, path, error);
    if (!error) ticket.Written(xml.size());
    return path;
}

} // namespace prism::materialx
