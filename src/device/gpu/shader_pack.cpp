#include "shader_pack.h"
#include "core/utf8_path.h"
#include "gpu_device.h"
#include "renderer/logger.h"

#include <zstd.h>

#include <algorithm>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string_view>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace prism::device::gpu {

namespace {

// The file: the magic with the format's version, the head's digest and size, the head, the frames. The head:
// the note, the number of frames, per frame its offset after the head, packed and unpacked size; the number of
// entries, per entry its key, frame, position in it and size. A frame is a group's shaders, one after the
// other, as one zstd frame with a checksum. Sizes are little-endian, as on every supported system.
constexpr std::string_view kMagicName = "PRISMSHADERPACK";
constexpr char kVersion = '2';
constexpr uint32_t kMaxEntries = 65536, kMaxText = 65536, kMaxFrameBytes = 256u << 20, kMaxHeadBytes = 64u << 20;

// FNV-1a. Not SourceDigest: that one changes with the shader caches' format.
uint64_t HeadDigest(std::string const& head)
{
    uint64_t digest = 1469598103934665603ull;
    for (unsigned char c : head) digest = (digest ^ c) * 1099511628211ull;
    return digest;
}

template<class T> void Put(std::string& out, T value)
{
    out.append(reinterpret_cast<char const*>(&value), sizeof(value));
}

void PutText(std::string& out, std::string const& text)
{
    Put(out, uint32_t(text.size()));
    out += text;
}

template<class T> bool Get(std::istream& in, T* value)
{
    return bool(in.read(reinterpret_cast<char*>(value), sizeof(*value)));
}

bool GetText(std::istream& in, std::string* text, uint32_t most)
{
    uint32_t size = 0;
    if (!Get(in, &size) || size > most) return false;
    text->resize(size);
    return bool(in.read(text->data(), std::streamsize(size)));
}

std::filesystem::path LibraryDirectory()
{
#ifdef _WIN32
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&LibraryDirectory), &self))
        return {};
    std::wstring path(MAX_PATH, L'\0');
    DWORD length = 0;
    while ((length = GetModuleFileNameW(self, path.data(), DWORD(path.size()))) == path.size())
        path.resize(path.size() * 2);
    path.resize(length);
    return std::filesystem::path(path).parent_path();
#else
    Dl_info info{};
    if (!dladdr(reinterpret_cast<void*>(&LibraryDirectory), &info) || !info.dli_fname || !*info.dli_fname) return {};
    return std::filesystem::absolute(info.dli_fname).parent_path();
#endif
}

} // namespace

std::string PackCompiler()
{
#ifdef PRISM_DXC_VERSION
    return PRISM_DXC_VERSION;
#else
    return {};
#endif
}

std::filesystem::path KeptShaderFile(std::filesystem::path const& work, std::string const& key, HlslStage const& stage,
                                     std::string const& compiler)
{
    return work / (SourceDigest(key + HlslCompilerSignature(HlslTarget::Spirv, stage) + compiler) + ".pack.spv");
}

bool WriteShaderPack(std::filesystem::path const& file, std::string const& note,
                     std::vector<ShaderPackEntry> const& entries, std::string* error)
{
    // The groups in the order of their first entry.
    std::map<size_t, uint32_t> frameOf;
    std::vector<std::vector<char>> frames;
    std::vector<uint32_t> positions;
    for (ShaderPackEntry const& entry : entries) {
        auto const [group, added] = frameOf.try_emplace(entry.group, uint32_t(frames.size()));
        if (added) frames.emplace_back();
        std::vector<char>& frame = frames[group->second];
        if (entry.bytes.size() > kMaxFrameBytes - frame.size()) {
            *error = "a group of shaders is too large";
            return false;
        }
        positions.push_back(uint32_t(frame.size()));
        frame.insert(frame.end(), entry.bytes.begin(), entry.bytes.end());
    }
    std::string head;
    PutText(head, note);
    Put(head, uint32_t(frames.size()));
    uint64_t offset = 0;
    for (std::vector<char>& frame : frames) {
        std::vector<char> packed(ZSTD_compressBound(frame.size()));
        ZSTD_CCtx* context = ZSTD_createCCtx();
        ZSTD_CCtx_setParameter(context, ZSTD_c_compressionLevel, 19);
        ZSTD_CCtx_setParameter(context, ZSTD_c_checksumFlag, 1);
        const size_t size = ZSTD_compress2(context, packed.data(), packed.size(), frame.data(), frame.size());
        ZSTD_freeCCtx(context);
        if (ZSTD_isError(size)) {
            *error = std::string("cannot compress the shaders: ") + ZSTD_getErrorName(size);
            return false;
        }
        Put(head, offset);
        Put(head, uint32_t(size));
        Put(head, uint32_t(frame.size()));
        offset += size;
        packed.resize(size);
        frame = std::move(packed);
    }
    Put(head, uint32_t(entries.size()));
    for (size_t i = 0; i < entries.size(); ++i) {
        PutText(head, entries[i].key);
        Put(head, frameOf.at(entries[i].group));
        Put(head, positions[i]);
        Put(head, uint32_t(entries[i].bytes.size()));
    }
    std::string start(kMagicName);
    start += kVersion;
    Put(start, HeadDigest(head));
    PutText(start, head);
    std::filesystem::path partial = file;
    partial += ".tmp";
    {
        std::ofstream out(partial, std::ios::binary);
        out.write(start.data(), std::streamsize(start.size()));
        for (auto const& bytes : frames) out.write(bytes.data(), std::streamsize(bytes.size()));
        if (!out.flush()) {
            *error = "cannot write " + Utf8(partial);
            return false;
        }
    }
    std::error_code failed;
    std::filesystem::rename(partial, file, failed);
    if (failed) *error = "cannot write " + Utf8(file) + ": " + failed.message();
    return !failed;
}

ShaderPack::ShaderPack(std::filesystem::path file) : m_file(std::move(file))
{
    std::ifstream in(m_file, std::ios::binary);
    if (!in) {
        m_error = "cannot read it";
        return;
    }
    // The size of the open file: another one may take its name meanwhile.
    const std::streamoff end = in.seekg(0, std::ios::end).tellg();
    if (end < 0 || !in.seekg(0)) {
        m_error = "cannot read it";
        return;
    }
    const uint64_t size = uint64_t(end);
    uint64_t digest = 0;
    std::string magic(kMagicName.size() + 1, '\0'), text;
    const bool named = in.read(magic.data(), std::streamsize(magic.size())) && magic.starts_with(kMagicName);
    if (named && magic.back() != kVersion && magic.back() >= '1' && magic.back() <= '9') {
        m_error = std::string("its format is version ") + magic.back() + ", this PrismRT reads version " + kVersion;
        return;
    }
    if (named && magic.back() == kVersion && Get(in, &digest) &&
        GetText(in, &text, uint32_t(std::min<uint64_t>(size, kMaxHeadBytes))) && HeadDigest(text) == digest &&
        readHead(text, uint64_t(in.tellg()), size))
        return;
    m_note.clear();
    m_frames.clear();
    m_entries.clear();
    m_error = named ? "it is damaged" : "it is damaged or no shader pack";
}

bool ShaderPack::readHead(std::string const& text, uint64_t start, uint64_t fileBytes)
{
    std::istringstream head(text);
    uint32_t count = 0;
    if (!GetText(head, &m_note, kMaxText) || !Get(head, &count) || count > kMaxEntries) return false;
    for (uint32_t i = 0; i < count; ++i) {
        Frame frame;
        if (!Get(head, &frame.offset) || !Get(head, &frame.packedBytes) || !Get(head, &frame.bytes) ||
            frame.bytes > kMaxFrameBytes || frame.offset > fileBytes - start ||
            frame.packedBytes > fileBytes - start - frame.offset)
            return false;
        frame.offset += start;
        m_frames.push_back(frame);
    }
    if (!Get(head, &count) || count > kMaxEntries) return false;
    for (uint32_t i = 0; i < count; ++i) {
        std::string key;
        Entry entry;
        if (!GetText(head, &key, kMaxText) || !Get(head, &entry.frame) || !Get(head, &entry.position) ||
            !Get(head, &entry.bytes) || entry.frame >= m_frames.size() ||
            entry.position > m_frames[entry.frame].bytes ||
            entry.bytes > m_frames[entry.frame].bytes - entry.position)
            return false;
        m_entries.emplace(std::move(key), entry);
    }
    return true;
}

std::string ShaderPack::problem() const
{
    if (!m_error.empty()) return m_error;
    return m_note == PackCompiler() ? std::string() : "another version of DXC wrote it";
}

bool ShaderPack::unpack(Frame const& frame, std::vector<char>* bytes) const
{
    std::vector<char> packed(frame.packedBytes);
    std::ifstream in(m_file, std::ios::binary);
    if (!in.seekg(std::streamoff(frame.offset)) || !in.read(packed.data(), std::streamsize(packed.size()))) return false;
    if (ZSTD_getFrameContentSize(packed.data(), packed.size()) != frame.bytes) return false;
    bytes->resize(frame.bytes);
    return ZSTD_decompress(bytes->data(), bytes->size(), packed.data(), packed.size()) == bytes->size();
}

bool ShaderPack::intact() const
{
    std::vector<char> bytes;
    return std::all_of(m_frames.begin(), m_frames.end(), [&](Frame const& frame) { return unpack(frame, &bytes); });
}

bool ShaderPack::find(std::string const& key, std::vector<char>* bytes, bool* damaged) const
{
    if (damaged) *damaged = false;
    auto const found = m_entries.find(key);
    if (found == m_entries.end()) return false;
    Entry const& entry = found->second;
    std::vector<char> frame;
    if (!unpack(m_frames[entry.frame], &frame)) {
        bytes->clear();
        if (damaged) *damaged = true;
        return false;
    }
    const auto start = frame.begin() + std::ptrdiff_t(entry.position);
    bytes->assign(start, start + std::ptrdiff_t(entry.bytes));
    return true;
}

std::filesystem::path ShaderPackFile(char const* setting, char const* dxcOverride, char const* dxcPackaged,
                                     char const* dxcConfigured, std::filesystem::path const& libraryDirectory)
{
    if (setting && *setting) {
        if (std::string_view(setting) == "0") return {};
        return Utf8Path(setting);
    }
    if (dxcOverride && *dxcOverride) {
        auto same = [&](char const* known) {
            std::error_code ignored;
            return known && *known && std::filesystem::equivalent(Utf8Path(dxcOverride), Utf8Path(known), ignored);
        };
        if (!same(dxcPackaged) && !same(dxcConfigured)) return {};
    }
    std::error_code ignored;
    const std::filesystem::path file = libraryDirectory / "prism_shaders.pack";
    return !libraryDirectory.empty() && std::filesystem::is_regular_file(file, ignored) ? file
                                                                                        : std::filesystem::path{};
}

std::filesystem::path ShaderPackFile()
{
#ifdef PRISM_DXC_EXECUTABLE
    const char* configured = PRISM_DXC_EXECUTABLE;
#else
    const char* configured = nullptr;
#endif
    return ShaderPackFile(Utf8Getenv("PRISM_SHADER_PACK"), Utf8Getenv("PRISM_DXC"), Utf8Getenv("PRISM_DXC_DEFAULT"),
                          configured, LibraryDirectory());
}

std::string ShaderPackStatus(std::filesystem::path const& file, std::string const& source, HlslStage const& stage)
{
    if (file.empty()) return "none";
    const ShaderPack pack(file);
    if (const std::string problem = pack.problem(); !problem.empty()) return "not used: " + problem;
    if (!pack.intact()) return "not used: it is damaged";
    std::vector<char> bytes;
    if (!pack.find(HlslPackKey(source, HlslTarget::Spirv, stage), &bytes)) return "not used: it holds other shaders";
    return std::format("{} shaders ({})", pack.size(), pack.note());
}

bool PackedShader(std::string const& source, HlslTarget target, HlslStage const& stage, std::vector<char>* bytes)
{
    static ShaderPack const* const pack = []() -> ShaderPack const* {
        const auto file = ShaderPackFile();
        if (file.empty()) return nullptr;
        return new ShaderPack(file); // for the process's lifetime
    }();
    if (!pack) return false;
    if (const std::string problem = pack->problem(); !problem.empty()) {
        logging::Current().warnOnce("gpu", "shaderPack|unused", "the shader pack is not used: " + problem);
        return false;
    }
    bool damaged = false;
    const bool found = pack->find(HlslPackKey(source, target, stage), bytes, &damaged);
    if (damaged)
        logging::Current().warnOnce("gpu", "shaderPack|damaged",
                                    "the shader pack is damaged: some shaders are compiled instead");
    if (GpuVerbose())
        std::cerr << "PrismRT: shader pack: " << (found ? "found " : "no entry for ")
                  << (stage.entry.empty() ? "a shader library" : "a shader") << '\n';
    return found;
}

} // namespace prism::device::gpu
