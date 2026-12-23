#include "shader_pack.h"
#include "core/utf8_path.h"
#include "gpu_device.h"
#include "renderer/logger.h"

#include <zstd.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <fstream>
#include <iostream>
#include <string_view>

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

// The file: the magic, the note, the number of entries, then per entry its
// key, offset, packed and unpacked size; after them the entries, each a zstd
// frame with a checksum. Sizes are little-endian, as on every supported system.
constexpr std::string_view kMagic = "PRISMSHADERPACK1";
constexpr uint32_t kMaxEntries = 65536, kMaxText = 65536, kMaxShaderBytes = 256u << 20;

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

bool GetText(std::istream& in, std::string* text)
{
    uint32_t size = 0;
    if (!Get(in, &size) || size > kMaxText) return false;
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
                     std::vector<std::pair<std::string, std::vector<char>>> const& entries, std::string* error)
{
    std::vector<std::vector<char>> packed;
    uint64_t offset = kMagic.size() + 4 + note.size() + 4;
    for (auto const& [key, bytes] : entries) {
        std::vector<char>& out = packed.emplace_back(ZSTD_compressBound(bytes.size()));
        ZSTD_CCtx* context = ZSTD_createCCtx();
        ZSTD_CCtx_setParameter(context, ZSTD_c_compressionLevel, 19);
        ZSTD_CCtx_setParameter(context, ZSTD_c_checksumFlag, 1);
        const size_t size = ZSTD_compress2(context, out.data(), out.size(), bytes.data(), bytes.size());
        ZSTD_freeCCtx(context);
        if (ZSTD_isError(size)) {
            *error = std::string("cannot compress a shader: ") + ZSTD_getErrorName(size);
            return false;
        }
        out.resize(size);
        offset += 4 + key.size() + 8 + 4 + 4;
    }
    std::string head(kMagic);
    PutText(head, note);
    Put(head, uint32_t(entries.size()));
    for (size_t i = 0; i < entries.size(); ++i) {
        PutText(head, entries[i].first);
        Put(head, offset);
        Put(head, uint32_t(packed[i].size()));
        Put(head, uint32_t(entries[i].second.size()));
        offset += packed[i].size();
    }
    std::filesystem::path partial = file;
    partial += ".tmp";
    {
        std::ofstream out(partial, std::ios::binary);
        out.write(head.data(), std::streamsize(head.size()));
        for (auto const& bytes : packed) out.write(bytes.data(), std::streamsize(bytes.size()));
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
    std::error_code ignored;
    const uint64_t size = std::filesystem::file_size(m_file, ignored);
    std::string magic(kMagic.size(), '\0');
    uint32_t count = 0;
    bool good = in.read(magic.data(), std::streamsize(magic.size())) && magic == kMagic && GetText(in, &m_note) &&
        Get(in, &count) && count <= kMaxEntries;
    for (uint32_t i = 0; good && i < count; ++i) {
        std::string key;
        Entry entry;
        good = GetText(in, &key) && Get(in, &entry.offset) && Get(in, &entry.packedBytes) && Get(in, &entry.bytes) &&
            entry.bytes <= kMaxShaderBytes && entry.offset <= size && entry.packedBytes <= size - entry.offset;
        if (good) m_entries.emplace(std::move(key), entry);
    }
    if (good) return;
    m_entries.clear();
    m_error = "it is damaged or of another version";
}

std::string ShaderPack::problem() const
{
    if (!m_error.empty()) return m_error;
    return m_note == PackCompiler() ? std::string() : "another version of DXC wrote it";
}

bool ShaderPack::intact() const
{
    std::vector<char> bytes;
    return std::all_of(m_entries.begin(), m_entries.end(), [&](auto const& entry) { return find(entry.first, &bytes); });
}

bool ShaderPack::find(std::string const& key, std::vector<char>* bytes, bool* damaged) const
{
    if (damaged) *damaged = false;
    auto const found = m_entries.find(key);
    if (found == m_entries.end()) return false;
    Entry const& entry = found->second;
    if (damaged) *damaged = true;
    std::vector<char> packed(entry.packedBytes);
    std::ifstream in(m_file, std::ios::binary);
    if (!in.seekg(std::streamoff(entry.offset)) || !in.read(packed.data(), std::streamsize(packed.size()))) return false;
    bytes->resize(entry.bytes);
    const size_t size = ZSTD_decompress(bytes->data(), bytes->size(), packed.data(), packed.size());
    if (!ZSTD_isError(size) && size == bytes->size()) {
        if (damaged) *damaged = false;
        return true;
    }
    bytes->clear();
    return false;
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
