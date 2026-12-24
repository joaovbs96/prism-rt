// The published-file backing of the scene's registered images: each image is
// written once per process as <cache>/scene_images/<pid>/<sha1>.exr (the
// name is the content: the pixels, their layout and alpha convention), and
// that folder is an MDL search path. Equal images of any scenes share a file
// (reference counted, removed with its last user), so a name resolves to the
// same file wherever it is used and everything persistent (the generated
// templates, the texture service's prepared copy) is keyed by content.

#include "image_source.h"

#include "cache/cache.h"
#include "core/utf8_path.h"
#include "material/materialx/cutout_textures.h"
#include "material/mdl/context.h"
#include "texture/texture_service.h"

#include <OpenImageIO/hash.h>
#include <OpenImageIO/imagebuf.h>
#include <OpenImageIO/imagebufalgo.h>

#include <cstring>
#include <mutex>

#include <chrono>
#include <cstdlib>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>
#else
#include <cerrno>
#include <csignal>
#include <unistd.h>
#endif

namespace prism::detail {

namespace {

[[noreturn]] void Invalid(std::string const& message) { throw Error(ErrorCode::InvalidArgument, message); }

int ProcessId()
{
#ifdef _WIN32
    return _getpid();
#else
    return getpid();
#endif
}

size_t BytesPerChannel(ImageFormat format) { return format == ImageFormat::Float32 ? 4 : format == ImageFormat::Float16 ? 2 : 1; }

OIIO::TypeDesc TypeOf(ImageFormat format)
{
    return format == ImageFormat::Float32 ? OIIO::TypeDesc::FLOAT
         : format == ImageFormat::Float16 ? OIIO::TypeDesc::HALF : OIIO::TypeDesc::UINT8;
}

void Validate(std::string const& name, ImageDesc const& image)
{
    if (name.empty()) Invalid("an image needs a name");
    if (!image.width || !image.height) Invalid("image '" + name + "' has no pixels (width and height must be positive)");
    if (image.channels < 1 || image.channels > 4) Invalid("image '" + name + "' needs 1 to 4 channels");
    if (!image.data) Invalid("image '" + name + "' has no data");
    if (uint64_t(image.width) * image.height > (uint64_t(1) << 28)) Invalid("image '" + name + "' is too large");
}

// The image's content key: its pixels and everything that decides the file.
std::string ContentKey(ImageDesc const& image)
{
    OIIO::SHA1 hash;
    const std::string header = "prism-scene-image:v1|" + std::to_string(image.width) + "x" +
        std::to_string(image.height) + "x" + std::to_string(image.channels) + "|" +
        std::to_string(int(image.format)) + "|" + (image.associatedAlpha ? "assoc" : "straight") + "|";
    hash.append(header.data(), header.size());
    hash.append(image.data, size_t(image.width) * image.height * image.channels * BytesPerChannel(image.format));
    return hash.digest();
}

// The pixels as an EXR the texture pipeline reads: float or half, and with
// premultiplied alpha (an EXR's convention, which the pipeline undoes).
void WriteFile(ImageDesc const& image, std::filesystem::path const& file)
{
    OIIO::ImageSpec input(int(image.width), int(image.height), int(image.channels), TypeOf(image.format));
    static const char* const names[5][4] = {{}, {"Y"}, {"Y", "A"}, {"R", "G", "B"}, {"R", "G", "B", "A"}};
    input.channelnames.clear();
    for (uint32_t c = 0; c < image.channels; ++c) input.channelnames.push_back(names[image.channels][c]);
    const bool alpha = image.channels == 2 || image.channels == 4;
    input.alpha_channel = alpha ? int(image.channels) - 1 : -1;
    OIIO::ImageBuf wrapped(input, const_cast<void*>(image.data));
    OIIO::ImageBuf converted;
    const OIIO::TypeDesc type = image.format == ImageFormat::Float16 ? OIIO::TypeDesc::HALF : OIIO::TypeDesc::FLOAT;
    if (!OIIO::ImageBufAlgo::copy(converted, wrapped, type)) Invalid("cannot convert the image: " + converted.geterror());
    if (alpha && !image.associatedAlpha && !OIIO::ImageBufAlgo::premult(converted, converted))
        Invalid("cannot premultiply the image: " + converted.geterror());
    converted.set_write_format(type);
    if (!converted.write(Utf8(file))) throw std::runtime_error("cannot publish an image: " + converted.geterror());
}

// The published files of the process, by path, with their users.
struct Registry {
    std::mutex mutex;
    std::map<std::string, int> users;
};
Registry& Published()
{
    static Registry* registry = new Registry;  // leaked: scenes may outlive static destruction
    return *registry;
}

std::filesystem::path FolderOf(std::filesystem::path const& cacheDirectory)
{
    return cacheDirectory / "scene_images" / std::to_string(ProcessId());
}

// Whether the folder named for process `pid` belongs to a process that no
// longer exists. A folder's last change (a file added or removed) is never
// before its owner started, so a running process of that pid that started
// after the folder's last change is a later process that reused the pid.
bool OwnerIsGone(int pid, std::filesystem::file_time_type folderTime)
{
#ifdef _WIN32
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!process) return GetLastError() == ERROR_INVALID_PARAMETER;  // no such pid; other errors: assume alive
    bool gone = false;
    DWORD code = 0;
    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetExitCodeProcess(process, &code) && code != STILL_ACTIVE) {
        gone = true;  // exited, but something still holds a handle
    } else if (GetProcessTimes(process, &created, &exited, &kernel, &user)) {
        // FILETIME: 100 ns ticks since 1601; the system clock's epoch is 1970.
        const uint64_t ticks = (uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime;
        const auto started = std::chrono::system_clock::time_point(
            std::chrono::duration_cast<std::chrono::system_clock::duration>(
                std::chrono::nanoseconds((int64_t(ticks) - 116444736000000000LL) * 100)));
        gone = started > std::chrono::clock_cast<std::chrono::system_clock>(folderTime);
    }
    CloseHandle(process);
    return gone;
#else
    (void)folderTime;
    return kill(pid_t(pid), 0) != 0 && errno == ESRCH;
#endif
}

// Removes the folders of processes that no longer exist (a crashed process
// leaves its folder). Only numeric subfolders of <cache>/scene_images are
// considered, never the current process's, and nothing outside that folder
// is touched. Best effort: every error is ignored.
void RemoveStaleFolders(std::filesystem::path const& cacheDirectory)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = cacheDirectory / "scene_images";
    if (!fs::is_directory(root, ec)) return;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = Utf8(it->path().filename());
        if (name.empty() || name.size() > 10 || name.find_first_not_of("0123456789") != std::string::npos) continue;
        std::error_code entryError;
        if (it->is_symlink(entryError) || !it->is_directory(entryError)) continue;
        const int pid = std::atoi(name.c_str());
        if (pid <= 0 || pid == ProcessId()) continue;
        const fs::file_time_type changed = fs::last_write_time(it->path(), entryError);
        if (entryError || !OwnerIsGone(pid, changed)) continue;
        fs::remove_all(it->path(), entryError);
    }
}

void Acquire(std::filesystem::path const& cacheDirectory, std::string const& content, ImageDesc const& image)
{
    const std::filesystem::path folder = FolderOf(cacheDirectory);
    const std::filesystem::path file = folder / (content + ".exr");
    Registry& registry = Published();
    std::lock_guard lock(registry.mutex);
    int& users = registry.users[Utf8(file)];
    if (users == 0) {
        std::filesystem::create_directories(folder);
        try {
            WriteFile(image, file);
        } catch (...) {
            registry.users.erase(Utf8(file));
            std::error_code ignored;
            std::filesystem::remove(file, ignored);
            throw;
        }
        TextureService::Acquire()->registerTrustedSource(file, {"scene-image", "1", content});
    }
    ++users;
}

void Release(std::filesystem::path const& cacheDirectory, std::string const& content)
{
    const std::filesystem::path folder = FolderOf(cacheDirectory);
    const std::filesystem::path file = folder / (content + ".exr");
    Registry& registry = Published();
    std::lock_guard lock(registry.mutex);
    auto found = registry.users.find(Utf8(file));
    if (found == registry.users.end() || --found->second > 0) return;
    registry.users.erase(found);
    std::error_code ignored;
    std::filesystem::remove(file, ignored);
    std::filesystem::remove(folder / materialx::CutoutResourceName(content + ".exr"), ignored);
    std::filesystem::remove(folder, ignored);                         // only when empty
    std::filesystem::remove(folder.parent_path(), ignored);           // likewise
}

} // namespace

ImageSource::ImageSource(std::filesystem::path cacheDirectory) : m_cacheDirectory(std::move(cacheDirectory))
{
    // Once per process, with the first ImageSource's cache directory.
    static std::once_flag cleaned;
    std::call_once(cleaned, [&] { RemoveStaleFolders(m_cacheDirectory); });
}

ImageSource::~ImageSource()
{
    collect();
    for (auto const& [name, entry] : m_images) Release(m_cacheDirectory, entry.content);
}

bool ImageSource::set(std::string const& name, ImageDesc const& image)
{
    Validate(name, image);
    const std::string content = ContentKey(image);
    auto found = m_images.find(name);
    if (found != m_images.end() && found->second.content == content) {
        const bool tagChanged = found->second.colorSpace != image.colorSpace;
        found->second.colorSpace = image.colorSpace;
        return tagChanged;
    }
    Acquire(m_cacheDirectory, content, image);
    if (found != m_images.end()) {
        m_retired.push_back(found->second.content);
        found->second = {content, image.colorSpace};
    } else {
        m_images.emplace(name, Entry{content, image.colorSpace});
    }
    return true;
}

bool ImageSource::release(std::string const& name)
{
    auto found = m_images.find(name);
    if (found == m_images.end()) return false;
    m_retired.push_back(found->second.content);
    m_images.erase(found);
    return true;
}

void ImageSource::collect()
{
    for (std::string const& content : m_retired) Release(m_cacheDirectory, content);
    m_retired.clear();
}

void ImageSource::bind(MaterialSettings& settings, mdl::Context& context) const
{
    if (m_images.empty()) return;
    for (auto const& [name, entry] : m_images) settings.images[name] = {entry.content + ".exr", entry.colorSpace};
    // The generated module names "/<sha1>.exr", an MDL path the SDK finds
    // through its search paths.
    const std::string folder = Utf8(FolderOf(m_cacheDirectory));
    context.add_mdl_path(folder);
    context.add_resource_path(folder);
}

} // namespace prism::detail
