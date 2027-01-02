#pragma once

// The shader pack: the SPIR-V of shaders that hold no material code (the
// ray tracing pipelines' raygen shaders for common scenes, the denoiser's and
// preview filter's passes), compiled when PrismRT is built, so that DXC does
// not run for them on the user's machine. One file, prism_shaders.pack,
// beside the prism library; written by tools/shader_pack.
//
// An entry is found by what makes its SPIR-V: the shader's assembled source
// (every define included) and DXC's options (HlslPackKey). Any other source,
// option or setting misses, and the device compiles as without a pack.

#include "core/internal_export.h"
#include "device/gpu/hlsl_compiler.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace prism::device::gpu {

// The version of the DXC this library was built with, which a pack's note must name.
PRISM_INTERNAL_API std::string PackCompiler();

// Where the pack tool keeps the SPIR-V of `key` in `work` between its runs: another DXC, also a new version
// in the same place, names another file.
PRISM_INTERNAL_API std::filesystem::path KeptShaderFile(std::filesystem::path const& work, std::string const& key,
                                                        HlslStage const& stage,
                                                        std::string const& compiler = PackCompiler());

struct ShaderPackEntry {
    std::string key;
    std::vector<char> bytes; // SPIR-V
    // Entries of one group are compressed together: much smaller for shaders that are nearly the same.
    size_t group = 0;
};

// `note` names the compiler (PackCompiler). The same entries give the same file.
PRISM_INTERNAL_API bool WriteShaderPack(std::filesystem::path const& file, std::string const& note,
                                        std::vector<ShaderPackEntry> const& entries, std::string* error);

class PRISM_INTERNAL_API ShaderPack {
public:
    // An unreadable or damaged file, or one of another format, gives an empty pack and an error().
    explicit ShaderPack(std::filesystem::path file);

    // False: no such entry, or a damaged one (`damaged`). Safe from several threads. Unpacks the entry's
    // whole group and keeps nothing: a device takes one shader of a group.
    bool find(std::string const& key, std::vector<char>* bytes, bool* damaged = nullptr) const;

    size_t size() const { return m_entries.size(); }
    std::string const& note() const { return m_note; }
    std::string const& error() const { return m_error; }
    // Why a device leaves the file alone: its error(), or another compiler. Empty: it is used.
    std::string problem() const;
    // Reads every group: none is damaged.
    bool intact() const;

private:
    struct Frame { // a group, compressed
        uint64_t offset = 0;
        uint32_t packedBytes = 0, bytes = 0;
    };
    struct Entry { // a part of a frame
        uint32_t frame = 0, position = 0, bytes = 0;
    };
    bool readHead(std::string const& text, uint64_t start, uint64_t fileBytes);
    bool unpack(Frame const& frame, std::vector<char>* bytes) const;
    std::filesystem::path m_file;
    std::string m_note, m_error;
    std::vector<Frame> m_frames;
    std::unordered_map<std::string, Entry> m_entries;
};

// The pack a device uses: PRISM_SHADER_PACK (a file; 0: none), else
// prism_shaders.pack beside the prism library. None with a PRISM_DXC other
// than the package's (PRISM_DXC_DEFAULT) or the build's: that compiler's output
// is wanted. Empty: no pack.
PRISM_INTERNAL_API std::filesystem::path ShaderPackFile(char const* setting, char const* dxcOverride,
                                                        char const* dxcPackaged, char const* dxcConfigured,
                                                        std::filesystem::path const& libraryDirectory);

// The one of this process: its environment, library and build.
PRISM_INTERNAL_API std::filesystem::path ShaderPackFile();

// Whether devices can use the pack `file`, in a line: "<n> shaders (<compiler>)", "none", or "not used: <why>".
// `source`: a shader it must hold.
PRISM_INTERNAL_API std::string ShaderPackStatus(std::filesystem::path const& file, std::string const& source,
                                                HlslStage const& stage);

// The SPIR-V of `source` from the process's pack.
PRISM_INTERNAL_API bool PackedShader(std::string const& source, HlslTarget target, HlslStage const& stage,
                                     std::vector<char>* bytes);

} // namespace prism::device::gpu
