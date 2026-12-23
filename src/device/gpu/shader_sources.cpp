#include "shader_sources.h"

#include "core/utf8_path.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string_view>

namespace prism::device::gpu {

namespace {

bool Exists(std::string const& path)
{
    std::string ignored;
    return LoadShaderSource(path, &ignored);
}

struct Assembler {
    std::vector<std::string> searchDirectories;
    std::string const* mdlCode = nullptr;
    bool costProfile = false;
    bool volumes = false;
    std::set<std::string> included; // #pragma once semantics for every file
    std::string out;
    std::string error;

    // An include resolves next to the including file, then in the search
    // directories, then relative to shaders/, as with a compiler's include path.
    std::string resolve(std::string const& includer, std::string const& name) const
    {
        const auto local = Utf8Generic((Utf8Path(includer).parent_path() / Utf8Path(name)).lexically_normal());
        if (Exists(local)) return local;
        for (auto const& directory : searchDirectories) {
            const auto candidate = Utf8Generic((Utf8Path(directory) / Utf8Path(name)).lexically_normal());
            if (Exists(candidate)) return candidate;
        }
        const auto rooted = Utf8Generic(Utf8Path(name).lexically_normal());
        if (Exists(rooted)) return rooted;
        return {};
    }

    bool file(std::string const& path)
    {
        if (!included.insert(path).second) return true;
        std::string text;
        if (!LoadShaderSource(path, &text)) {
            error = "missing shader source: " + path;
            return false;
        }
        return lines(text, path);
    }

    bool lines(std::string const& text, std::string const& path)
    {
        std::istringstream stream(text);
        std::string line;
        while (std::getline(stream, line)) {
            // The cost profile's lines (kCostProfileMarker), includes too.
            if (!costProfile && line.find(kCostProfileMarker) != std::string::npos) continue;
            if (!volumes && line.find(kVolumeGridMarker) != std::string::npos) continue;
            const size_t first = line.find_first_not_of(" \t");
            const std::string_view trimmed =
                first == std::string::npos ? std::string_view{} : std::string_view(line).substr(first);
            if (trimmed.starts_with("#pragma once")) continue;
            if (trimmed.starts_with("#include \"")) {
                const size_t end = trimmed.find('"', 10);
                const std::string name(trimmed.substr(10, end == std::string_view::npos ? 0 : end - 10));
                const std::string resolved = resolve(path, name);
                if (resolved.empty()) {
                    error = "cannot resolve include \"" + name + "\" in " + path;
                    return false;
                }
                if (!file(resolved)) return false;
                continue;
            }
            if (trimmed.starts_with("//@PRISM_MDL_CODE@")) {
                if (mdlCode && !lines(*mdlCode, path)) return false;
                continue;
            }
            out.append(line);
            out.push_back('\n');
        }
        return true;
    }
};

} // namespace

bool AssembleShader(std::string_view top, std::vector<std::string> const& searchDirectories,
                    std::string const& mdlCode, std::string* source, std::string* error, bool costProfile,
                    bool volumes)
{
    // The leading defines first (blank lines and comments among them too).
    size_t body = 0;
    for (size_t at = 0; at < mdlCode.size();) {
        size_t end = mdlCode.find('\n', at);
        end = end == std::string::npos ? mdlCode.size() : end + 1;
        const std::string_view line = std::string_view(mdlCode).substr(at, end - at);
        const size_t first = line.find_first_not_of(" \t\r\n");
        if (first != std::string_view::npos && !line.substr(first).starts_with("#define ") &&
            !line.substr(first).starts_with("//"))
            break;
        at = body = end;
    }
    const std::string rest = mdlCode.substr(body);
    Assembler assembler;
    assembler.searchDirectories = searchDirectories;
    assembler.mdlCode = &rest;
    assembler.costProfile = costProfile;
    assembler.volumes = volumes;
    assembler.out = mdlCode.substr(0, body);
    if (!assembler.file(std::string(top))) {
        if (error) *error = assembler.error;
        return false;
    }
    *source = std::move(assembler.out);
    // Tests of shader failures: PRISM_TEST_BROKEN_SHADER=<n> breaks the
    // kernels (shaders/gpu/kernel.hlsl: 1 every one, 2 the light AOV variants,
    // 3 those that hold their materials).
    if (const char* broken = std::getenv("PRISM_TEST_BROKEN_SHADER");
        broken && *broken && std::string_view(broken).find_first_not_of("0123456789") == std::string_view::npos)
        *source = "#define PRISM_TEST_BROKEN_SHADER " + std::string(broken) + "\n" + *source;
    return true;
}

} // namespace prism::device::gpu
