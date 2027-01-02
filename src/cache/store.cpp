#include "store.h"

#include "cache.h"
#include "core/utf8_path.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <iostream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string_view>
#include <thread>
#include <unordered_set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/mount.h>
#include <sys/param.h>
#else
#include <sys/statfs.h>
#endif
#endif

namespace prism::cache {

namespace {

namespace fs = std::filesystem;

// ---- Files and their locks ------------------------------------------------
//
// Every handle is opened non-inheritable: a child process must not keep a
// lock (or a manifest) of its parent alive.

#ifdef _WIN32
using NativeFile = HANDLE;
const NativeFile kNoFile = INVALID_HANDLE_VALUE;
#else
using NativeFile = int;
constexpr NativeFile kNoFile = -1;
#endif

enum class LockResult {
    Taken,
    Busy,   // another handle holds a conflicting lock
    Failed, // the file system does not lock (some network shares): assume busy
};

#ifdef _WIN32

OVERLAPPED LockRange()
{
    OVERLAPPED range{};
    range.Offset = static_cast<DWORD>(kLockByte & 0xffffffffull);
    range.OffsetHigh = static_cast<DWORD>(kLockByte >> 32);
    return range;
}

// A lock file, created when missing. Shared with every other opener,
// deletion included, so that clearing a folder never fails on it.
NativeFile OpenLockFile(fs::path const& path)
{
    constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, share, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    // A read-only folder whose lock file exists: a read handle locks too.
    if (file == INVALID_HANDLE_VALUE)
        file = CreateFileW(path.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    return file;
}

// Another session's manifest, to test its lock and read it. The owner's
// handle (write and delete access, shares reading only) admits readers that
// share writing and deletion with it. With `forDeletion` the open fails
// outright while the owner holds the file.
NativeFile OpenManifest(fs::path const& path, bool forDeletion)
{
    const DWORD access = GENERIC_READ | (forDeletion ? DELETE : 0);
    return CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}

// This process's manifest: a new file nobody else may write or delete while
// it is open; any reader that shares writing may read it.
NativeFile CreateManifest(fs::path const& path)
{
    return CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                       FILE_ATTRIBUTE_NORMAL, nullptr);
}

void CloseFile(NativeFile file)
{
    if (file != kNoFile) CloseHandle(file);
}

LockResult TryLock(NativeFile file, bool exclusive)
{
    OVERLAPPED range = LockRange();
    const DWORD flags = LOCKFILE_FAIL_IMMEDIATELY | (exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0);
    if (LockFileEx(file, flags, 0, 1, 0, &range)) return LockResult::Taken;
    const DWORD error = GetLastError();
    return error == ERROR_LOCK_VIOLATION || error == ERROR_IO_PENDING ? LockResult::Busy : LockResult::Failed;
}

void Unlock(NativeFile file)
{
    OVERLAPPED range = LockRange();
    UnlockFileEx(file, 0, 1, 0, &range);
}

bool WriteAll(NativeFile file, std::string_view text)
{
    while (!text.empty()) {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(text.size(), 1u << 30));
        if (!WriteFile(file, text.data(), chunk, &written, nullptr) || written == 0) return false;
        text.remove_prefix(written);
    }
    return true;
}

bool ReadAll(NativeFile file, std::string* text)
{
    char buffer[16 * 1024];
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(file, buffer, sizeof(buffer), &read, nullptr)) return false;
        if (read == 0) return true;
        text->append(buffer, read);
    }
}

// Deletes the file when its last handle closes: the name disappears at once
// for everyone, while the lock is still held until then. Needs a handle
// opened with DELETE access (a dead manifest's); this process's own manifest
// has none, so that ordinary readers can open it, and is removed after it is
// closed (false here).
bool DeleteOnClose(NativeFile file, fs::path const&)
{
    FILE_DISPOSITION_INFO disposition{};
    disposition.DeleteFile = TRUE;
    return SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition)) != 0;
}

#else

int OpenCloexec(fs::path const& path, int flags, mode_t mode = 0)
{
    int file;
    do { file = open(path.c_str(), flags | O_CLOEXEC, mode); } while (file < 0 && errno == EINTR);
    return file;
}

NativeFile OpenLockFile(fs::path const& path)
{
    int file = OpenCloexec(path, O_RDWR | O_CREAT, 0666);
    if (file < 0) file = OpenCloexec(path, O_RDONLY);
    return file;
}

// flock works on read-only descriptors; read-write is tried first because
// file systems that emulate flock with fcntl locks need write access for an
// exclusive lock.
NativeFile OpenManifest(fs::path const& path, bool)
{
    int file = OpenCloexec(path, O_RDWR);
    if (file < 0 && errno != ENOENT) file = OpenCloexec(path, O_RDONLY);
    return file;
}

NativeFile CreateManifest(fs::path const& path)
{
    return OpenCloexec(path, O_RDWR | O_CREAT | O_EXCL, 0644);
}

void CloseFile(NativeFile file)
{
    if (file != kNoFile) close(file);
}

LockResult TryLock(NativeFile file, bool exclusive)
{
    for (;;) {
        if (flock(file, (exclusive ? LOCK_EX : LOCK_SH) | LOCK_NB) == 0) return LockResult::Taken;
        if (errno == EINTR) continue;
        return errno == EWOULDBLOCK || errno == EAGAIN ? LockResult::Busy : LockResult::Failed;
    }
}

void Unlock(NativeFile file)
{
    flock(file, LOCK_UN);
}

bool WriteAll(NativeFile file, std::string_view text)
{
    while (!text.empty()) {
        const ssize_t written = write(file, text.data(), text.size());
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return false;
        text.remove_prefix(static_cast<size_t>(written));
    }
    return true;
}

bool ReadAll(NativeFile file, std::string* text)
{
    char buffer[16 * 1024];
    for (;;) {
        const ssize_t count = read(file, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return false;
        if (count == 0) return true;
        text->append(buffer, static_cast<size_t>(count));
    }
}

// Unlinked while the lock is held: no reader sees an unlocked manifest of a
// session that is ending.
bool DeleteOnClose(NativeFile, fs::path const& path)
{
    return unlink(path.c_str()) == 0;
}

#endif

// Tries until `timeout` has passed (zero: once), sleeping a little longer
// each time.
LockResult Acquire(NativeFile file, bool exclusive, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    auto pause = std::chrono::milliseconds(1);
    for (;;) {
        const LockResult result = TryLock(file, exclusive);
        if (result != LockResult::Busy) return result;
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return LockResult::Busy;
        std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(pause, deadline - now));
        pause = std::min(pause * 2, std::chrono::milliseconds(kLockPollPause));
    }
}

// ---- Paths ------------------------------------------------------------------

fs::path Normalized(fs::path const& path)
{
    std::error_code ec;
    fs::path result = path.is_absolute() ? path : fs::absolute(path, ec);
    if (ec) result = path;
    result = result.lexically_normal();
    // "a/b/" -> "a/b"
    if (!result.has_filename() && result.has_relative_path()) result = result.parent_path();
    return result;
}

bool SameElement(fs::path const& a, fs::path const& b)
{
#ifdef _WIN32
    // NTFS folders compare without case.
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
    return a == b;
#endif
}

// `path` relative to `base` with '/' separators, UTF-8 ("" when `path` is
// not below `base`; "." when it is `base`).
std::string RelativeTo(fs::path const& path, fs::path const& base)
{
    auto item = path.begin();
    for (auto const& element : base) {
        if (item == path.end() || !SameElement(*item, element)) return {};
        ++item;
    }
    fs::path relative;
    for (; item != path.end(); ++item) relative /= *item;
    if (relative.empty()) return ".";
    return Utf8Generic(relative);
}

bool IsHex(std::string_view text)
{
    return !text.empty() &&
           std::all_of(text.begin(), text.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); });
}

bool IsDigits(std::string_view text)
{
    return !text.empty() &&
           std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// 16 lower-case hex digits. The first is a letter (a-f), so that no id reads
// as a process id: older builds and AbandonedTemporary parse a numeric
// field as one.
std::string NewSessionId()
{
    std::random_device device;
    uint64_t value = (uint64_t(device()) << 32) ^ device();
    value ^= uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()) * 0x9e3779b97f4a7c15ull;
    value ^= CurrentProcessId() << 21;
    // splitmix64 finaliser
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
    value ^= value >> 31;
    static constexpr char digits[] = "0123456789abcdef";
    std::string id(16, '0');
    id[0] = digits[10 + (value >> 60) % 6];
    for (int i = 15; i >= 1; --i, value >>= 4) id[i] = digits[value & 15];
    return id;
}

int64_t UnixSeconds()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// ---- Sessions ---------------------------------------------------------------

struct Session {
    fs::path store;
    fs::path file;
    NativeFile handle = kNoFile;          // kNoFile: the manifest could not be made
    uint64_t generation = 0;              // tells a session from a later one of the same store
    int64_t started = 0;
    // Under State::mutex: the lines written so far, as a set (dedupe) and in
    // order (this process's own listing, which is never read from disk).
    std::unordered_set<std::string> lines;
    std::vector<std::string> written;
    // Under State::writing: the last write failed part way, so the file may
    // end inside a line; the next write starts a new line first.
    bool tornTail = false;
};

struct State {
    // Guards the tables below; a leaf: nothing else is locked or waited for
    // while it is held.
    std::mutex mutex;
    std::string id;
    uint64_t owner = 0; // the process the sessions belong to (fork detection)
    std::map<fs::path, std::unique_ptr<Session>> sessions;
    std::set<fs::path> known; // stores opened explicitly (OpenSession)
    std::set<fs::path> stuck; // stores whose lock stayed held past kListLockTimeout
    uint64_t nextGeneration = 0;
    bool warnedUnlocked = false;
    std::function<void(fs::path const&)> useHook;
    std::vector<fs::path> legacyRoots;
    std::function<bool(fs::path const&)> networkTest;
    std::map<fs::path, bool> network;
    // Driver tags noted per store (NoteDriverTag), as manifest lines: written
    // with the first lines a session of that store lists, so that noting one
    // (a device being created) opens no session by itself.
    std::map<fs::path, std::set<std::string>> driverTags;
    // Serialises the creation of manifests, writes to them and releasing
    // them. Taken after a store's file lock, never before: no thread waits
    // for a file lock while it holds this.
    std::mutex writing;
    std::atomic<uint64_t> temporarySerial{0};
};

// Leaked on purpose: no static destructor touches files at exit; the
// operating system closes the handles and releases the locks.
State& Sessions()
{
    static State* state = new State;
    return *state;
}

// After fork the child shares its parent's open manifests and locks (one
// open file description each). It forgets them without unlocking (an
// explicit unlock would release the parent's lock too); closing its
// descriptors leaves the parent's in place. The caller holds state.mutex.
void ForgetParentSessions(State& state)
{
    const uint64_t self = CurrentProcessId();
    if (state.owner == self) return;
    if (state.owner != 0) {
        for (auto& [store, session] : state.sessions) CloseFile(session->handle);
        state.sessions.clear();
        state.id.clear();
    }
    state.owner = self;
}

std::string const& EnsureId(State& state)
{
    ForgetParentSessions(state);
    if (state.id.empty()) state.id = NewSessionId();
    return state.id;
}

// The store holding `normalized`: the runtime's stores and those opened
// explicitly; the innermost when they nest.
fs::path FindStore(fs::path const& normalized)
{
    std::vector<fs::path> candidates;
    {
        State& state = Sessions();
        std::lock_guard lock(state.mutex);
        candidates.assign(state.known.begin(), state.known.end());
    }
    candidates.push_back(Normalized(StoreOf(PersistentRoot())));
    candidates.push_back(Normalized(StoreOf(PersistentShaderRoot())));
    fs::path best;
    size_t bestDepth = 0;
    for (auto const& candidate : candidates) {
        if (RelativeTo(normalized, candidate).empty()) continue;
        const size_t depth = static_cast<size_t>(std::distance(candidate.begin(), candidate.end()));
        if (depth > bestDepth) { best = candidate; bestDepth = depth; }
    }
    return best;
}

std::string ManifestHeader(int64_t started)
{
    return std::string(kManifestHeader) + "\npid " + std::to_string(CurrentProcessId()) + "\nstarted " +
           std::to_string(started) + "\n";
}

#ifndef _WIN32
// Whether `file` is still the file at `path`: a trimmer that found it
// unlocked (only possible when it was made without the store's lock) may
// have unlinked it before it was locked.
bool StillLinked(NativeFile file, fs::path const& path)
{
    struct stat opened{}, named{};
    if (fstat(file, &opened) != 0 || stat(path.c_str(), &named) != 0) return false;
    return opened.st_dev == named.st_dev && opened.st_ino == named.st_ino;
}
#endif

// Creates and locks a new manifest; kNoFile when it cannot be made.
NativeFile CreateLockedManifest(fs::path const& file, int64_t started, bool storeLocked)
{
    for (int attempt = 0; attempt < 3; ++attempt) {
        NativeFile handle = CreateManifest(file);
        if (handle == kNoFile) return kNoFile;
        // Failed (a file system without locks): the manifest stays; other
        // processes' tests fail the same way and count it live.
        (void)TryLock(handle, true);
#ifndef _WIN32
        if (!storeLocked && !StillLinked(handle, file)) {
            CloseFile(handle);
            continue;
        }
#else
        (void)storeLocked; // nobody can delete a file this process holds open
#endif
        if (!WriteAll(handle, ManifestHeader(started)))
            std::cerr << "PrismRT: cannot write the cache session file " << Utf8(file) << '\n';
        return handle;
    }
    return kNoFile;
}

// Makes this process's session in `store` (normalized) exist. False when it
// cannot be made, or when the sessions were released or the process forked
// meanwhile (the caller tries again). Waits for the store's lock without
// holding a mutex.
bool EnsureSessionOpen(fs::path const& store)
{
    // The process's first use of a cache (cache.h Start).
    Start();
    State& state = Sessions();
    std::string id;
    {
        std::lock_guard lock(state.mutex);
        id = EnsureId(state);
        if (auto found = state.sessions.find(store); found != state.sessions.end())
            return found->second->handle != kNoFile;
    }
    std::error_code ec;
    fs::create_directories(store / kSessionsFolder, ec);
    // Created and locked under the store's lock: a trim (exclusive) never
    // sees the new manifest before its lock is held, so it cannot take it for
    // a dead session's. Past the timeout it is made anyway (a suspended lock
    // holder); CreateLockedManifest then checks that it was not removed.
    StoreLock storeLock;
    if (!ec) storeLock = StoreLock::Root(store, StoreLock::Mode::Exclusive, kListLockTimeout);
    std::lock_guard writing(state.writing);
    {
        std::lock_guard lock(state.mutex);
        if (auto found = state.sessions.find(store); found != state.sessions.end())
            return found->second->handle != kNoFile; // another thread made it meanwhile
        if (state.id != id) return false;
    }
    auto session = std::make_unique<Session>();
    session->store = store;
    session->file = store / kSessionsFolder / (id + kManifestExtension);
    session->started = UnixSeconds();
    if (!ec) session->handle = CreateLockedManifest(session->file, session->started, storeLock.owns());
    std::lock_guard lock(state.mutex);
    // A fork meanwhile: the id is no longer ours.
    if (state.id != id) {
        if (session->handle != kNoFile) {
            const bool deleting = DeleteOnClose(session->handle, session->file);
            CloseFile(session->handle);
            if (!deleting) fs::remove(session->file, ec);
        }
        return false;
    }
    session->generation = ++state.nextGeneration;
    const bool made = session->handle != kNoFile;
    state.sessions[store] = std::move(session);
    return made;
}

// Takes `store`'s lock in shared mode for listing. After a timeout (a
// holder that stays suspended) the store counts as stuck: later listings
// wait only briefly until the lock is got again.
LockResult AcquireListLock(fs::path const& store, NativeFile file)
{
    State& state = Sessions();
    bool stuck = false;
    {
        std::lock_guard lock(state.mutex);
        stuck = state.stuck.contains(store);
    }
    const auto timeout = stuck ? std::chrono::milliseconds(2 * kExclusiveBatch)
                               : std::chrono::duration_cast<std::chrono::milliseconds>(kListLockTimeout);
    const LockResult result = Acquire(file, false, timeout);
    std::lock_guard lock(state.mutex);
    if (result == LockResult::Taken) {
        state.stuck.erase(store);
    } else if (result == LockResult::Busy) {
        state.stuck.insert(store);
        if (!state.warnedUnlocked) {
            state.warnedUnlocked = true;
            std::cerr << "PrismRT: the cache folder " << Utf8(store) << " stayed locked for "
                      << kListLockTimeout.count() << " s; going on without its lock\n";
        }
    }
    return result;
}

// Appends `lines` (each "<tag> <text>\n") to this process's manifest of
// `store`, skipping lines already written, under the store's lock in shared
// mode. Takes no mutex while it waits for the lock.
void AppendLines(fs::path const& store, std::vector<std::string> const& lines)
{
    State& state = Sessions();
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (!EnsureSessionOpen(store)) {
            std::lock_guard lock(state.mutex);
            auto found = state.sessions.find(store);
            // Made but unusable (a read-only folder): nothing to list into.
            if (found != state.sessions.end() && found->second->handle == kNoFile) return;
            continue;
        }
        uint64_t generation = 0;
        std::string text;
        std::vector<std::string const*> added;
        {
            std::lock_guard lock(state.mutex);
            auto found = state.sessions.find(store);
            if (found == state.sessions.end()) continue;
            Session& session = *found->second;
            if (session.handle == kNoFile) return;
            generation = session.generation;
            std::unordered_set<std::string_view> batch;
            auto add = [&](std::string const& line) {
                // A line another thread is writing right now is written again:
                // skipping it would let this caller open the entry before it
                // is listed.
                if (session.lines.contains(line) || !batch.insert(line).second) return;
                text += line;
                added.push_back(&line);
            };
            for (auto const& line : lines) add(line);
            // With the first new line, the driver tags noted before this
            // session existed (set elements are never erased, so the
            // pointers stay valid).
            if (auto tags = state.driverTags.find(store); !text.empty() && tags != state.driverTags.end())
                for (auto const& line : tags->second) add(line);
        }
        if (text.empty()) return;
        NativeFile lockFile = OpenLockFile(store / kLockFile);
        LockResult locked = LockResult::Failed;
        if (lockFile != kNoFile) locked = AcquireListLock(store, lockFile);
        bool released = false;
        {
            std::lock_guard writing(state.writing);
            Session* session = nullptr;
            {
                std::lock_guard lock(state.mutex);
                auto found = state.sessions.find(store);
                if (found != state.sessions.end() && found->second->generation == generation)
                    session = found->second.get();
            }
            // Released (or forked) since: list into the next session.
            if (!session) {
                released = true;
            } else {
                const bool written = WriteAll(session->handle, session->tornTail ? "\n" + text : text);
                session->tornTail = !written;
                if (written) {
                    std::lock_guard lock(state.mutex);
                    for (auto const* line : added)
                        if (session->lines.insert(*line).second) session->written.push_back(*line);
                }
            }
        }
        if (lockFile != kNoFile) {
            if (locked == LockResult::Taken) Unlock(lockFile);
            CloseFile(lockFile);
        }
        if (!released) return;
    }
}

// Parses manifest text into `info`; false when the header is not this
// build's (nothing after it is read).
bool ParseManifest(std::string_view text, bool contents, ManifestInfo* info, bool headerExpected = true)
{
    size_t begin = 0;
    for (int number = headerExpected ? 0 : 1;; ++number) {
        const size_t end = text.find('\n', begin);
        // A line without its end is still being written (only possible when
        // read without the store's lock): it is read again next time.
        if (end == std::string::npos) break;
        std::string_view line(text.data() + begin, end - begin);
        begin = end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (number == 0) {
            if (line != kManifestHeader) return false;
            continue;
        }
        if (line.starts_with("pid ")) {
            try { info->processId = std::stoull(std::string(line.substr(4))); } catch (...) {}
            continue;
        }
        if (line.starts_with("started ")) {
            try { info->startedSeconds = std::stoll(std::string(line.substr(8))); } catch (...) {}
            continue;
        }
        if (!contents) {
            if (info->processId && info->startedSeconds) break;
            continue;
        }
        if (line.size() < 3 || line[1] != ' ') continue;
        const std::string value(line.substr(2));
        switch (line[0]) {
        case kManifestUse: info->used.push_back(value); break;
        case kManifestSessionScoped: info->sessionScoped.push_back(value); break;
        case kManifestDriverTag: info->driverTags.push_back(value); break;
        default: break;
        }
    }
    return true;
}

// This process's manifest of `store` as ManifestInfo, from memory; false
// when it has none. The caller holds state.mutex.
bool OwnManifestLocked(State& state, fs::path const& normalized, bool contents, ManifestInfo* info)
{
    auto found = state.sessions.find(normalized);
    if (found == state.sessions.end() || found->second->handle == kNoFile) return false;
    Session const& session = *found->second;
    info->file = session.file;
    info->id = state.id;
    info->processId = CurrentProcessId();
    info->startedSeconds = session.started;
    info->live = info->own = true;
    if (contents)
        for (auto const& line : session.written) ParseManifest(line, true, info, false);
    return true;
}

bool SeekTo(NativeFile file, uint64_t offset)
{
#ifdef _WIN32
    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(offset);
    return SetFilePointerEx(file, position, nullptr, FILE_BEGIN) != 0;
#else
    return lseek(file, static_cast<off_t>(offset), SEEK_SET) == static_cast<off_t>(offset);
#endif
}

// Dates a file now (a manifest kept at release).
void TouchFile(NativeFile file)
{
#ifdef _WIN32
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    SetFileTime(file, nullptr, nullptr, &now);
#else
    futimens(file, nullptr);
#endif
}

bool IsLink(fs::path const& path)
{
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec) return true; // unknown: never followed
    if (fs::is_symlink(status)) return true;
#ifdef _WIN32
    // Junctions and other reparse points (mount points, cloud placeholders).
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
#endif
    return false;
}

bool DetectNetworkFileSystem(fs::path const& path)
{
#ifdef _WIN32
    const std::wstring& text = path.native();
    // \\server\share\... (but not the \\?\ and \\.\ device prefixes, unless
    // \\?\UNC\).
    if (text.starts_with(L"\\\\?\\UNC\\") || text.starts_with(L"//")) return true;
    if (text.starts_with(L"\\\\") && !text.starts_with(L"\\\\?\\") && !text.starts_with(L"\\\\.\\")) return true;
    const fs::path root = path.root_path();
    if (root.empty()) return false;
    return GetDriveTypeW(root.c_str()) == DRIVE_REMOTE;
#else
    std::error_code ec;
    fs::path probe = path;
    while (!probe.empty() && !fs::exists(probe, ec)) {
        if (probe == probe.parent_path()) break;
        probe = probe.parent_path();
    }
    struct statfs info{};
    if (statfs(probe.c_str(), &info) != 0) return false;
#if defined(__APPLE__)
    const std::string_view type = info.f_fstypename;
    return type == "nfs" || type == "smbfs" || type == "afpfs" || type == "webdav" || type == "cifs";
#else
    switch (static_cast<unsigned long>(info.f_type)) {
    case 0x6969ul:     // NFS
    case 0x517Bul:     // SMB
    case 0xFF534D42ul: // CIFS
    case 0xFE534D42ul: // SMB2
    case 0x5346414Ful: // AFS
    case 0x00C36400ul: // Ceph
    case 0x0BD00BD0ul: // Lustre
    case 0x47504653ul: // GPFS
    case 0x01021997ul: // 9p (WSL drvfs, virtual machine shares)
        return true;
    default: return false;
    }
#endif
#endif
}

} // namespace

// ---- Stores ---------------------------------------------------------------

std::filesystem::path StoreOf(std::filesystem::path const& root)
{
    return root / kStoreFolder;
}

std::filesystem::path StoreContaining(std::filesystem::path const& path)
{
    if (path.empty() || InSessionDirectory(path)) return {};
    return FindStore(Normalized(path));
}

bool OpenSession(std::filesystem::path const& store)
{
    if (store.empty()) return false;
    const auto normalized = Normalized(store);
    State& state = Sessions();
    {
        std::lock_guard lock(state.mutex);
        state.known.insert(normalized);
    }
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (EnsureSessionOpen(normalized)) return true;
        std::lock_guard lock(state.mutex);
        if (state.sessions.contains(normalized)) return false; // made, but without a manifest
    }
    return false;
}

bool OnNetworkFileSystem(std::filesystem::path const& path)
{
    State& state = Sessions();
    const auto normalized = Normalized(path);
    std::function<bool(fs::path const&)> test;
    {
        std::lock_guard lock(state.mutex);
        if (state.networkTest) test = state.networkTest;
        else if (auto found = state.network.find(normalized); found != state.network.end()) return found->second;
    }
    if (test) return test(normalized);
    const bool network = DetectNetworkFileSystem(normalized);
    std::lock_guard lock(state.mutex);
    state.network[normalized] = network;
    return network;
}

// ---- Locks ----------------------------------------------------------------

struct StoreLock::Handle {
    NativeFile file = kNoFile;
    ~Handle()
    {
        if (file == kNoFile) return;
        Unlock(file);
        CloseFile(file);
    }
};

namespace {

// The held lock file, or kNoFile.
NativeFile LockFile(std::filesystem::path const& file, bool exclusive, std::chrono::milliseconds timeout)
{
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    NativeFile handle = OpenLockFile(file);
    if (handle == kNoFile) return kNoFile;
    if (Acquire(handle, exclusive, timeout) != LockResult::Taken) {
        CloseFile(handle);
        return kNoFile;
    }
    return handle;
}

} // namespace

StoreLock StoreLock::Root(std::filesystem::path const& store, Mode mode, std::chrono::milliseconds timeout)
{
    StoreLock lock;
    if (NativeFile file = LockFile(store / kLockFile, mode == Mode::Exclusive, timeout); file != kNoFile) {
        lock.m_handle = std::make_unique<Handle>();
        lock.m_handle->file = file;
    }
    return lock;
}

StoreLock StoreLock::TryTrim(std::filesystem::path const& store)
{
    StoreLock lock;
    if (NativeFile file = LockFile(store / kTrimLockFile, true, std::chrono::milliseconds(0)); file != kNoFile) {
        lock.m_handle = std::make_unique<Handle>();
        lock.m_handle->file = file;
    }
    return lock;
}

StoreLock::StoreLock() = default;
StoreLock::StoreLock(StoreLock&&) noexcept = default;
StoreLock& StoreLock::operator=(StoreLock&&) noexcept = default;
StoreLock::~StoreLock() = default;

bool StoreLock::owns() const noexcept
{
    return m_handle != nullptr;
}

void StoreLock::release()
{
    m_handle.reset();
}

// ---- Use ------------------------------------------------------------------

void Use(std::filesystem::path const& path, Scope scope)
{
    Use(std::span<std::filesystem::path const>(&path, 1), scope);
}

void Use(std::span<std::filesystem::path const> paths, Scope scope)
{
    State& state = Sessions();
    std::function<void(fs::path const&)> hook;
    {
        std::lock_guard lock(state.mutex);
        hook = state.useHook;
    }
    if (hook)
        for (auto const& path : paths) hook(path);
    const char tag = scope == Scope::Session ? kManifestSessionScoped : kManifestUse;
    std::map<std::filesystem::path, std::vector<std::string>> byStore;
    for (auto const& path : paths) {
        if (path.empty() || InSessionDirectory(path)) continue;
        const auto normalized = Normalized(path);
        const auto store = FindStore(normalized);
        if (store.empty()) continue;
        const std::string relative = RelativeTo(normalized, store);
        if (relative.empty() || relative == ".") continue;
        byStore[store].push_back(std::string(1, tag) + ' ' + relative + '\n');
    }
    for (auto const& [store, lines] : byStore) AppendLines(store, lines);
}

void NoteDriverTag(std::filesystem::path const& store, std::string const& driverTag)
{
    if (driverTag.empty() || driverTag.find('\n') != std::string::npos) return;
    const auto found = StoreContaining(store);
    if (found.empty()) return;
    std::string line = std::string(1, kManifestDriverTag) + ' ' + driverTag + '\n';
    State& state = Sessions();
    {
        std::lock_guard lock(state.mutex);
        state.driverTags[found].insert(line);
        // No session in this store yet: the tag waits for its first entry
        // (noting a tag is no use of the cache).
        ForgetParentSessions(state);
        auto session = state.sessions.find(found);
        if (session == state.sessions.end() || session->second->handle == kNoFile) return;
    }
    AppendLines(found, {std::move(line)});
}

// ---- Session ids and temporary names ----------------------------------------

std::string const& SessionId()
{
    // A copy per thread: the process's id changes at ReleaseSessions() and
    // after fork while another thread may still read the previous one.
    thread_local std::string copy;
    State& state = Sessions();
    std::lock_guard lock(state.mutex);
    copy = EnsureId(state);
    return copy;
}

std::filesystem::path TemporaryPath(std::filesystem::path const& destination)
{
    // The temporary file carries the id of a manifest that exists: a trim
    // takes a temporary whose session has no manifest for abandoned.
    if (const auto store = StoreContaining(destination); !store.empty()) EnsureSessionOpen(store);
    const std::string id = SessionId();
    const uint64_t serial = ++Sessions().temporarySerial;
    return std::filesystem::path(destination.native() +
                                 std::filesystem::path("." + id + "." + std::to_string(serial) + ".tmp").native());
}

std::string TemporarySession(std::string const& filename)
{
    // <name>.<id>.<n>.tmp
    if (!filename.ends_with(".tmp")) return {};
    const std::string_view stem(filename.data(), filename.size() - 4);
    const size_t serialDot = stem.rfind('.');
    if (serialDot == std::string_view::npos || !IsDigits(stem.substr(serialDot + 1))) return {};
    const size_t idDot = serialDot == 0 ? std::string_view::npos : stem.rfind('.', serialDot - 1);
    if (idDot == std::string_view::npos || idDot == 0) return {};
    const std::string_view id = stem.substr(idDot + 1, serialDot - idDot - 1);
    if (id.size() != 16 || !IsHex(id) ||
        std::any_of(id.begin(), id.end(), [](char c) { return c >= 'A' && c <= 'F'; }))
        return {};
    return std::string(id);
}

// ---- Manifests ----------------------------------------------------------------

std::vector<ManifestInfo> ListManifests(std::filesystem::path const& store, bool contents)
{
    std::vector<ManifestInfo> result;
    const auto normalized = Normalized(store);
    ManifestInfo own;
    bool haveOwn = false;
    {
        State& state = Sessions();
        std::lock_guard lock(state.mutex);
        ForgetParentSessions(state);
        haveOwn = OwnManifestLocked(state, normalized, contents, &own);
    }
    std::error_code ec;
    for (auto const& item : std::filesystem::directory_iterator(normalized / kSessionsFolder, ec)) {
        if (ec) break;
        if (item.path().extension() != kManifestExtension) continue;
        std::error_code typeError;
        if (!item.is_regular_file(typeError)) continue;
        // This process's own manifest is never opened: with locks emulated
        // per process, closing any handle of it would drop its lock.
        if (haveOwn && Utf8(item.path().stem()) == own.id) {
            own.file = item.path();
            result.push_back(std::move(own));
            haveOwn = false;
            continue;
        }
        ManifestInfo info;
        info.file = item.path();
        info.id = Utf8(item.path().stem());
        NativeFile file = OpenManifest(info.file, false);
        if (file == kNoFile) {
            std::error_code existsError;
            if (!std::filesystem::exists(info.file, existsError)) continue; // gone meanwhile
            info.live = true; // cannot be opened: never taken for dead
            info.readable = false;
        } else {
            // The lock test: busy, or a file system that cannot tell, is live.
            const LockResult test = TryLock(file, true);
            info.live = test != LockResult::Taken;
            if (test == LockResult::Taken) Unlock(file);
            std::string text;
            const bool read = ReadAll(file, &text);
            const bool known = read && ParseManifest(text, contents, &info);
            if (info.live && !known) info.readable = false;
            CloseFile(file);
        }
        result.push_back(std::move(info));
    }
    std::sort(result.begin(), result.end(),
              [](ManifestInfo const& a, ManifestInfo const& b) { return a.file < b.file; });
    return result;
}

struct ManifestFollower::State {
    fs::path store;
    struct Followed {
        uint64_t offset = 0; // after the last complete line read
        bool live = false;
        size_t ownLines = 0; // lines of this process's own manifest taken
    };
    std::map<std::string, Followed> manifests; // by id
};

ManifestFollower::ManifestFollower(std::filesystem::path store) : m_state(std::make_unique<State>())
{
    m_state->store = Normalized(store);
}

ManifestFollower::~ManifestFollower() = default;

bool ManifestFollower::Refresh(std::unordered_set<std::string>* entries)
{
    auto take = [&](std::string_view line) {
        if (line.size() >= 3 && line[1] == ' ' && (line[0] == kManifestUse || line[0] == kManifestSessionScoped))
            entries->insert(std::string(line.substr(2)));
    };
    std::string ownId;
    std::vector<std::string> ownLines;
    {
        auto& state = Sessions();
        std::lock_guard lock(state.mutex);
        ForgetParentSessions(state);
        auto found = state.sessions.find(m_state->store);
        if (found != state.sessions.end() && found->second->handle != kNoFile) {
            ownId = state.id;
            const size_t from = m_state->manifests[ownId].ownLines;
            auto const& written = found->second->written;
            if (from < written.size()) ownLines.assign(written.begin() + from, written.end());
        }
    }
    if (!ownId.empty()) {
        auto& followed = m_state->manifests[ownId];
        followed.live = true;
        followed.ownLines += ownLines.size();
        for (auto const& line : ownLines) take(std::string_view(line).substr(0, line.size() - 1));
    }
    bool readable = true;
    std::error_code ec;
    for (auto const& item : std::filesystem::directory_iterator(m_state->store / kSessionsFolder, ec)) {
        if (ec) break;
        if (item.path().extension() != kManifestExtension) continue;
        std::error_code typeError;
        if (!item.is_regular_file(typeError)) continue;
        const std::string id = Utf8(item.path().stem());
        if (id == ownId) continue;
        State::Followed& followed = m_state->manifests[id];
        NativeFile file = OpenManifest(item.path(), false);
        if (file == kNoFile) {
            std::error_code existsError;
            if (std::filesystem::exists(item.path(), existsError)) readable = false;
            continue;
        }
        if (!followed.live) {
            const LockResult test = TryLock(file, true);
            if (test == LockResult::Taken) {
                Unlock(file);
                CloseFile(file);
                continue; // dead: protects nothing
            }
            followed.live = true;
        }
        std::string text;
        const bool read = SeekTo(file, followed.offset) && ReadAll(file, &text);
        CloseFile(file);
        if (!read) {
            readable = false;
            continue;
        }
        const size_t complete = text.rfind('\n');
        if (complete == std::string::npos) continue; // nothing new (or a header still being written)
        std::string_view lines(text.data(), complete + 1);
        size_t begin = 0;
        bool known = true;
        for (bool first = followed.offset == 0; begin < lines.size(); first = false) {
            const size_t end = lines.find('\n', begin);
            std::string_view line = lines.substr(begin, end - begin);
            begin = end + 1;
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (first) {
                if (line != kManifestHeader) { known = false; break; }
                continue;
            }
            take(line);
        }
        if (!known) {
            readable = false; // read again from the start next time
            continue;
        }
        followed.offset += complete + 1;
    }
    return readable;
}

bool RemoveDeadManifest(ManifestInfo const& manifest)
{
    if (manifest.own || manifest.file.empty()) return false;
    NativeFile file = OpenManifest(manifest.file, true);
    if (file == kNoFile) {
        std::error_code ec;
        return !std::filesystem::exists(manifest.file, ec) && !ec;
    }
    if (TryLock(file, true) != LockResult::Taken) {
        CloseFile(file);
        return false;
    }
    const bool deleting = DeleteOnClose(file, manifest.file);
    Unlock(file);
    CloseFile(file);
    std::error_code ec;
    if (!deleting) std::filesystem::remove(manifest.file, ec);
    return !std::filesystem::exists(manifest.file, ec);
}

void ReleaseSessions(ReleaseCallback const& beforeUnlock)
{
    State& state = Sessions();
    std::map<std::filesystem::path, std::unique_ptr<Session>> sessions;
    std::string id;
    {
        // No write is in flight once both are held; later ones find no
        // session and open new ones.
        std::lock_guard writing(state.writing);
        std::lock_guard lock(state.mutex);
        ForgetParentSessions(state);
        sessions.swap(state.sessions);
        id = state.id;
        state.id.clear();
        state.stuck.clear();
    }
    for (auto& [store, session] : sessions) {
        if (session->handle == kNoFile) continue;
        bool remove = true;
        if (beforeUnlock) {
            ManifestInfo own;
            own.file = session->file;
            own.id = id;
            own.processId = CurrentProcessId();
            own.startedSeconds = session->started;
            own.live = own.own = true;
            for (auto const& line : session->written) ParseManifest(line, true, &own, false);
            try {
                remove = beforeUnlock(store, own);
            } catch (std::exception const& error) {
                std::cerr << "PrismRT: cache release: " << error.what() << '\n';
                remove = false;
            }
        }
        if (!remove) {
            // Left for the next trim to fold into the usage index, dated now.
            TouchFile(session->handle);
            Unlock(session->handle);
            CloseFile(session->handle);
            continue;
        }
        const bool deleting = DeleteOnClose(session->handle, session->file);
        Unlock(session->handle);
        CloseFile(session->handle);
        if (!deleting) {
            std::error_code ec;
            std::filesystem::remove(session->file, ec);
        }
    }
}

// ---- Older layout -----------------------------------------------------------

namespace {

// The top-level folders older builds wrote below a cache root or a shader
// root. Anything else (a user's folder, the cache root below the default
// shader root, the store) is never an older entry.
constexpr std::string_view kLegacyFolders[] = {
    "materials", "fingerprints", "generated-mdl", "gpu-programs", "gpu-structure", "gpu-link-units",
    "vulkan",    "metal",        "report",        ".locks",
};

constexpr char kLegacyLockFile[] = ".prism-rt-cache.lock";

bool IsLegacyFolder(std::string const& name)
{
    return name == kSessionsFolder ||
           std::find(std::begin(kLegacyFolders), std::end(kLegacyFolders), name) != std::end(kLegacyFolders);
}

// A texture key: the 40 hex digits of a SHA-1.
bool IsKey(std::string_view text)
{
    return text.size() == 40 && IsHex(text);
}

// A file older builds wrote directly below the root: prepared textures and
// their GPU copies (<key>.tx.exr, .gpu, .u16.gpu, .tx), pins
// (<key>.pin.<pid>.<n>), the temporaries of preparations
// (<key>.<pid>.<n>.tmp.exr, <key>.gpu.<pid>.<n>.tmp) and the lock file.
bool LegacyRootFile(std::string const& name)
{
    if (name == kLegacyLockFile) return true;
    const size_t dot = name.find('.');
    if (dot == std::string::npos || !IsKey(std::string_view(name).substr(0, dot))) return false;
    const std::string_view rest = std::string_view(name).substr(dot);
    if (rest == ".tx.exr" || rest == ".gpu" || rest == ".u16.gpu" || rest == ".tx") return true;
    if (PinOwner(name, nullptr)) return true;
    return rest.find(".tmp") != std::string_view::npos;
}

// An older session file: .sessions/<pid> or .sessions/<pid>.used.
bool LegacySessionFile(std::string const& name)
{
    const std::string_view text = name;
    return IsDigits(text) || (text.ends_with(".used") && IsDigits(text.substr(0, text.size() - 5)));
}

// The regular files below `folder`, never following links; `folders`
// receives the folders below it, parents before children.
void CollectFiles(fs::path const& folder, std::vector<fs::path>* files, std::vector<fs::path>* folders, int depth = 0)
{
    if (depth > 64) return;
    std::error_code ec;
    for (auto const& item : fs::directory_iterator(folder, ec)) {
        if (ec) break;
        if (IsLink(item.path())) continue;
        std::error_code typeError;
        const auto status = item.symlink_status(typeError);
        if (typeError) continue;
        if (fs::is_directory(status)) {
            if (folders) folders->push_back(item.path());
            CollectFiles(item.path(), files, folders, depth + 1);
        } else if (fs::is_regular_file(status)) {
            if (files) files->push_back(item.path());
        }
    }
}

// True when nothing but empty folders lies below `folder`; those folders,
// deepest first, and `folder` itself go to `empty`. A link or any file keeps
// the folders above it.
bool CollectEmptyFolders(fs::path const& folder, std::vector<fs::path>* empty, int depth = 0)
{
    if (depth > 64) return false;
    bool nothing = true;
    std::error_code ec;
    for (auto const& item : fs::directory_iterator(folder, ec)) {
        if (ec) break;
        std::error_code typeError;
        if (IsLink(item.path()) || !fs::is_directory(item.symlink_status(typeError)) ||
            !CollectEmptyFolders(item.path(), empty, depth + 1))
            nothing = false;
    }
    if (ec) nothing = false;
    if (nothing) empty->push_back(folder);
    return nothing;
}

bool SameFolder(fs::path const& a, fs::path const& b)
{
    std::error_code ec;
    if (fs::equivalent(a, b, ec) && !ec) return true;
    const auto x = Normalized(a), y = Normalized(b);
    if (std::distance(x.begin(), x.end()) != std::distance(y.begin(), y.end())) return false;
    return std::equal(x.begin(), x.end(), y.begin(), [](fs::path const& p, fs::path const& q) { return SameElement(p, q); });
}

std::vector<fs::path> LegacyDefaultRoots()
{
    {
        State& state = Sessions();
        std::lock_guard lock(state.mutex);
        if (!state.legacyRoots.empty()) return state.legacyRoots;
    }
    const auto temporary = [] {
        std::error_code ec;
        return fs::temp_directory_path(ec);
    };
    return {PlatformCacheDirectory(Utf8Getenv, temporary), PlatformShaderDirectory(Utf8Getenv, temporary)};
}

} // namespace

bool LegacyRootOwned(std::filesystem::path const& root)
{
    if (root.empty()) return false;
    for (auto const& candidate : LegacyDefaultRoots())
        if (!candidate.empty() && SameFolder(root, candidate)) return true;
    return false;
}

std::vector<std::filesystem::path> LegacyEntries(std::filesystem::path const& root)
{
    std::vector<std::filesystem::path> result;
    if (!LegacyRootOwned(root)) return result;
    std::error_code ec;
    for (auto const& item : std::filesystem::directory_iterator(root, ec)) {
        if (ec) break;
        if (IsLink(item.path())) continue;
        const std::string name = Utf8(item.path().filename());
        std::error_code typeError;
        const auto status = item.symlink_status(typeError);
        if (typeError) continue;
        if (fs::is_directory(status)) {
            if (!IsLegacyFolder(name)) continue;
            std::vector<fs::path> files;
            CollectFiles(item.path(), &files, nullptr);
            for (auto const& file : files) {
                // Older sessions are named by process id.
                if (name == kSessionsFolder &&
                    (file.parent_path() != item.path() || !LegacySessionFile(Utf8(file.filename()))))
                    continue;
                result.push_back(file);
            }
        } else if (fs::is_regular_file(status) && LegacyRootFile(name)) {
            result.push_back(item.path());
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

bool LegacyLayoutLeftOver(std::filesystem::path const& root)
{
    if (LegacyRootOwned(root)) return false;
    std::error_code ec;
    for (auto const& item : std::filesystem::directory_iterator(root, ec)) {
        if (ec) break;
        const std::string name = Utf8(item.path().filename());
        std::error_code typeError;
        if (item.is_regular_file(typeError) && LegacyRootFile(name)) return true;
    }
    return false;
}

std::vector<std::filesystem::path> LegacyEmptyFolders(std::filesystem::path const& root)
{
    std::vector<std::filesystem::path> result;
    if (!LegacyRootOwned(root)) return result;
    std::error_code ec;
    for (auto const& item : std::filesystem::directory_iterator(root, ec)) {
        if (ec) break;
        if (IsLink(item.path()) || !IsLegacyFolder(Utf8(item.path().filename()))) continue;
        std::error_code typeError;
        if (fs::is_directory(item.symlink_status(typeError))) CollectEmptyFolders(item.path(), &result);
    }
    return result;
}

bool LegacyLayoutInUse(std::filesystem::path const& root)
{
    std::error_code ec;
    for (auto const& item : std::filesystem::directory_iterator(root, ec)) {
        if (ec) break;
        if (PinOwner(Utf8(item.path().filename()), nullptr) && PinIsLive(item.path())) return true;
    }
    ec.clear();
    for (auto const& item : std::filesystem::directory_iterator(root / kSessionsFolder, ec)) {
        if (ec) break;
        const std::string name = Utf8(item.path().filename());
        if (!IsDigits(name)) continue; // <pid>; <pid>.used goes with it
        std::error_code timeError;
        const auto time = item.last_write_time(timeError);
        if (timeError) continue;
        uint64_t pid = 0;
        try { pid = std::stoull(name); } catch (...) { continue; }
        if (OwnerAlive(pid, time)) return true;
    }
    return false;
}

namespace testing {

void SetUseHook(std::function<void(std::filesystem::path const&)> hook)
{
    State& state = Sessions();
    std::lock_guard lock(state.mutex);
    state.useHook = std::move(hook);
}

void SetLegacyDefaultRoots(std::vector<std::filesystem::path> roots)
{
    State& state = Sessions();
    std::lock_guard lock(state.mutex);
    state.legacyRoots = std::move(roots);
}

void SetNetworkFileSystem(std::function<bool(std::filesystem::path const&)> test)
{
    State& state = Sessions();
    std::lock_guard lock(state.mutex);
    state.networkTest = std::move(test);
}

} // namespace testing

} // namespace prism::cache
