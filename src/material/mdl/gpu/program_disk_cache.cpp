#include "material/mdl/gpu/program_disk_cache.h"

#include "cache/cache.h"
#include "cache/disk_guard.h"
#include "cache/cache_formats.h"
#include "core/resource_limits.h"
#include "core/utf8_path.h"
#include "material/mdl/gpu/hlsl_dispatch_codegen.h"
#include "material/program/texcoord_sets.h"

#include <prism/version.h>

#include <mi/mdl_sdk.h>

#include <cstring>
#include <format>
#include <fstream>
#include <string_view>

namespace prism::material::mdl_gpu {

// The MDL SDK library this process loaded (its version, fixes and a digest of
// the file, prism::MdlSdk()): another library generates other code under the
// same product version, so the keys of cached generated code carry it.
std::string const& LoadedSdkKey()
{
    static const std::string key = "|mdl-" + prism::MdlSdk().identity;
    return key;
}

// PRISM_CACHE_FORMAT(shaders.gpu-structure) begin
std::string Digest(std::string const& text)
{
    uint64_t a = 1469598103934665603ull, b = 0x9e3779b97f4a7c15ull;
    for (unsigned char c : text) {
        a = (a ^ c) * 1099511628211ull;
        b = (b + c) * 0x100000001b3ull ^ (b >> 29);
    }
    return std::format("{:016x}{:016x}{:x}", a, b, text.size());
}

// Digests persist across runs, keyed by the program's class identity (the
// context address prefix is per process).
std::filesystem::path StructuralKeyFile(std::string const& identity)
{
    const size_t colon = identity.find(':');
    const std::string stable = colon == std::string::npos ? identity : identity.substr(colon + 1);
    return prism::PersistentCacheRoot() / "gpu-structure" /
        (Digest(stable + "|hlsl" +
                LoadedSdkKey() + "|v" +
                std::to_string(prism::cache::format::kGpuStructure)) + ".key");
}
// PRISM_CACHE_FORMAT(shaders.gpu-structure) end

// PRISM_CACHE_FORMAT(shaders.gpu-programs) begin
// Translations persist across runs, by class key (stable across processes):
// a warm load then translates nothing. Images keep their database names, which
// the scene that loads them resolves again (GenerateProgramShaderCode
// translates anew if one no longer resolves).
std::filesystem::path ProgramFile(std::string const& classKey)
{
    return prism::PersistentCacheRoot() / "gpu-programs" /
        (Digest(classKey + "|hlsl-alone" + LoadedSdkKey() + "|results-" +
                std::to_string(kGpuTextureResults) + "|texture-spaces-by-class|v" +
                std::to_string(prism::cache::format::kGpuPrograms) +
                (HlslBackendOptionOverrides().empty() ? "" : "|options-" + HlslBackendOptionOverrides())) +
            ".prog");
}

constexpr char kProgramMagic[8] = {'P', 'R', 'S', 'M', 'P', 'R', 'G', '1'};

struct ProgramWriter {
    std::string bytes;
    void u64(uint64_t v) { bytes.append(reinterpret_cast<const char*>(&v), 8); }
    void str(std::string_view s) { u64(s.size()); bytes.append(s); }
};
struct ProgramReader {
    std::string_view bytes;
    bool ok = true;
    uint64_t u64()
    {
        if (bytes.size() < 8) { ok = false; return 0; }
        uint64_t v;
        std::memcpy(&v, bytes.data(), 8);
        bytes.remove_prefix(8);
        return v;
    }
    std::string str()
    {
        const uint64_t n = u64();
        if (!ok || n > bytes.size()) { ok = false; return {}; }
        std::string s(bytes.substr(0, n));
        bytes.remove_prefix(n);
        return s;
    }
};

uint64_t BytesDigest(std::string_view text)
{
    uint64_t a = 1469598103934665603ull;
    for (unsigned char c : text) a = (a ^ c) * 1099511628211ull;
    return a ^ (uint64_t(text.size()) * 0x9e3779b97f4a7c15ull);
}

void SaveProgram(std::string const& classKey, MdlProgramCode const& code)
{
    if (!code.success || classKey.empty()) return;
    ProgramWriter w;
    w.str(code.code);
    w.u64(code.targetCodeBytes);
    w.str(code.digest);
    w.str(std::string_view(code.roData.data(), code.roData.size()));
    w.u64(code.stringConstants.size());
    for (auto const& s : code.stringConstants) w.str(s);
    w.u64(code.textures.size());
    for (auto const& t : code.textures) {
        w.u64(t.image ? 1 : 0);
        w.str(t.name);
        w.u64(t.width); w.u64(t.height); w.u64(t.depth); w.u64(t.components);
        const size_t n = t.values ? t.values->size() : 0;
        w.str(std::string_view(n ? reinterpret_cast<const char*>(t.values->data()) : "", n * sizeof(float)));
    }
    w.u64(code.mediumScattering ? 1 : 0);
    std::string file(kProgramMagic, sizeof(kProgramMagic));
    const uint64_t digest = BytesDigest(w.bytes);
    file.append(reinterpret_cast<const char*>(&digest), 8);
    file += w.bytes;
    const auto path = ProgramFile(classKey);
    auto ticket = prism::cache::BeginListedWrite(path, file.size(), prism::cache::WriteClass::Optional);
    if (!ticket.write()) return;
    std::error_code ignored;
    std::filesystem::create_directories(path.parent_path(), ignored);
    static std::atomic<uint64_t> serial{0};
    const auto temporary = Utf8Path(Utf8(path) + std::format(".{}.tmp", ++serial));
    {
        std::ofstream out(temporary, std::ios::binary);
        out.write(file.data(), std::streamsize(file.size()));
        if (!out) {
            out.close();
            std::filesystem::remove(temporary, ignored);
            return;
        }
    }
    std::filesystem::rename(temporary, path, ignored);
    if (ignored) std::filesystem::remove(temporary, ignored);
    else ticket.Written(file.size());
}

std::shared_ptr<MdlProgramCode> LoadProgram(std::string const& classKey)
{
    if (classKey.empty()) return nullptr;
    const auto programPath = ProgramFile(classKey);
    std::ifstream in(programPath, std::ios::binary);
    if (!in) return nullptr;
    const std::string file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (file.size() < 16 || file.compare(0, 8, std::string_view(kProgramMagic, 8)) != 0) return nullptr;
    uint64_t digest;
    std::memcpy(&digest, file.data() + 8, 8);
    ProgramReader r{std::string_view(file).substr(16)};
    if (BytesDigest(r.bytes) != digest) return nullptr;
    auto code = std::make_shared<MdlProgramCode>();
    code->code = r.str();
    code->targetCodeBytes = size_t(r.u64());
    code->digest = r.str();
    const std::string ro = r.str();
    code->roData.assign(ro.begin(), ro.end());
    const uint64_t strings = r.u64();
    for (uint64_t i = 0; r.ok && i < strings; ++i) code->stringConstants.push_back(r.str());
    const uint64_t textures = r.u64();
    for (uint64_t i = 0; r.ok && i < textures; ++i) {
        MdlProgramCode::Texture t;
        t.image = r.u64() != 0;
        t.name = r.str();
        t.width = size_t(r.u64()); t.height = size_t(r.u64());
        t.depth = size_t(r.u64()); t.components = size_t(r.u64());
        const std::string values = r.str();
        if (!t.image) {
            auto v = std::make_shared<std::vector<float>>(values.size() / sizeof(float));
            std::memcpy(v->data(), values.data(), v->size() * sizeof(float));
            t.values = v;
        }
        code->textures.push_back(std::move(t));
    }
    code->mediumScattering = r.u64() != 0;
    if (!r.ok || code->targetCodeBytes > code->code.size()) return nullptr;
    code->textureSpaces = uint32_t(TextureSpacesOfClassKey(classKey));
    code->success = true;
    code->fromDisk = true;
    prism::cache::Touch(programPath);
    return code;
}
// PRISM_CACHE_FORMAT(shaders.gpu-programs) end

// PRISM_CACHE_FORMAT(shaders.gpu-link-units) begin
// Link units persist across runs by their programs' structural keys (which
// carry the SDK identity through the translations they digest) and the
// backend's settings: a warm load of the set translates no link unit.
std::filesystem::path LinkUnitFile(std::string const& key)
{
    return prism::PersistentCacheRoot() / "gpu-link-units" /
        (Digest(key + "|hlsl-link-unit" + LoadedSdkKey() + "|results-" + std::to_string(kGpuTextureResults) + "|v" +
                std::to_string(prism::cache::format::kGpuLinkUnits) +
                (HlslBackendOptionOverrides().empty() ? "" : "|options-" + HlslBackendOptionOverrides())) +
            ".lu");
}

constexpr char kLinkUnitMagic[8] = {'P', 'R', 'S', 'M', 'L', 'N', 'K', '1'};

void SaveLinkUnit(std::string const& key, StoredLinkUnit const& unit)
{
    if (key.empty()) return;
    ProgramWriter w;
    w.str(unit.targetCode);
    w.str(unit.sceneData);
    w.u64(unit.textures.size());
    for (auto const& t : unit.textures) {
        w.u64(t.image ? 1 : 0);
        w.str(t.name);
        w.u64(t.width); w.u64(t.height); w.u64(t.depth); w.u64(t.components);
        const size_t n = t.values ? t.values->size() : 0;
        w.str(std::string_view(n ? reinterpret_cast<const char*>(t.values->data()) : "", n * sizeof(float)));
    }
    w.str(std::string_view(unit.roData.data(), unit.roData.size()));
    w.u64(unit.stringConstants.size());
    for (auto const& s : unit.stringConstants) w.str(s);
    w.str(std::string_view(reinterpret_cast<const char*>(unit.present.data()), unit.present.size()));
    std::string file(kLinkUnitMagic, sizeof(kLinkUnitMagic));
    const uint64_t digest = BytesDigest(w.bytes);
    file.append(reinterpret_cast<const char*>(&digest), 8);
    file += w.bytes;
    const auto path = LinkUnitFile(key);
    auto ticket = prism::cache::BeginListedWrite(path, file.size(), prism::cache::WriteClass::Optional);
    if (!ticket.write()) return;
    std::error_code ignored;
    std::filesystem::create_directories(path.parent_path(), ignored);
    static std::atomic<uint64_t> serial{0};
    const auto temporary = Utf8Path(Utf8(path) + std::format(".{}.tmp", ++serial));
    {
        std::ofstream out(temporary, std::ios::binary);
        out.write(file.data(), std::streamsize(file.size()));
        if (!out) {
            out.close();
            std::filesystem::remove(temporary, ignored);
            return;
        }
    }
    std::filesystem::rename(temporary, path, ignored);
    if (ignored) std::filesystem::remove(temporary, ignored);
    else ticket.Written(file.size());
}

std::optional<StoredLinkUnit> LoadLinkUnit(std::string const& key)
{
    if (key.empty()) return std::nullopt;
    const auto path = LinkUnitFile(key);
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    const std::string file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (file.size() < 16 || file.compare(0, 8, std::string_view(kLinkUnitMagic, 8)) != 0) return std::nullopt;
    uint64_t digest;
    std::memcpy(&digest, file.data() + 8, 8);
    ProgramReader r{std::string_view(file).substr(16)};
    if (BytesDigest(r.bytes) != digest) return std::nullopt;
    StoredLinkUnit unit;
    unit.targetCode = r.str();
    unit.sceneData = r.str();
    const uint64_t textures = r.u64();
    for (uint64_t i = 0; r.ok && i < textures; ++i) {
        StoredLinkUnit::Texture t;
        t.image = r.u64() != 0;
        t.name = r.str();
        t.width = size_t(r.u64()); t.height = size_t(r.u64());
        t.depth = size_t(r.u64()); t.components = size_t(r.u64());
        const std::string values = r.str();
        if (!t.image) {
            auto v = std::make_shared<std::vector<float>>(values.size() / sizeof(float));
            std::memcpy(v->data(), values.data(), v->size() * sizeof(float));
            t.values = v;
        }
        unit.textures.push_back(std::move(t));
    }
    const std::string ro = r.str();
    unit.roData.assign(ro.begin(), ro.end());
    const uint64_t strings = r.u64();
    for (uint64_t i = 0; r.ok && i < strings; ++i) unit.stringConstants.push_back(r.str());
    const std::string present = r.str();
    unit.present.assign(present.begin(), present.end());
    if (!r.ok || !r.bytes.empty()) return std::nullopt;
    prism::cache::Touch(path);
    return unit;
}
// PRISM_CACHE_FORMAT(shaders.gpu-link-units) end

} // namespace prism::material::mdl_gpu
