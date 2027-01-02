// Names of the generated MDL modules: unique per document and source, and
// the canonical module that resource-free variants of one class share.

#include "material_compiler.h"
#include "material_compiler_internal.h"
#include "core/utf8_path.h"

#include <cstdint>
#include <format>
#include <filesystem>

namespace mdl {

namespace {

// Stable 64-bit FNV-1a, so module names (and MDL dump filenames) do not change
// between runs or standard-library implementations the way std::hash may.
std::string fnv1a_hex(const std::string& text) {
    std::uint64_t hash = 14695981039346656037ull;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    return std::format("{:016x}", hash);
}

} // namespace

namespace detail {

// The generator names modules after the material alone, so two documents that
// both define e.g. "Gold" would collide in the MDL database -- and the SDK
// reports a duplicate module as success, silently reusing the first shader.
// Suffix the name with a hash of the source document path + material name +
// generated source. The selected material is renamed before generation, so
// several materials of one document share a module name; the source keeps
// them apart while identical sources still share one definition.
std::string make_unique_module_name(const std::string& module_name,
                                    const std::string& mtlx_path,
                                    const std::string& mdl_source) {
    if (mtlx_path.empty())
        return module_name;

    std::error_code error;
    std::filesystem::path canonical = std::filesystem::weakly_canonical(prism::Utf8Path(mtlx_path), error);
    const std::string path_key = error ? mtlx_path : prism::Utf8Generic(canonical);

    const std::string simple_name = module_name.substr(module_name.rfind("::") + 2);
    return module_name + "_" + fnv1a_hex(path_key + "\n" + simple_name + "\n" + mdl_source);
}

// Produces a structural identity for a generated material module by replacing
// only top-level material parameter default expressions. The complete body,
// annotations, imports, parameter order and types remain byte-for-byte in the
// key. Parentheses and strings inside defaults are handled explicitly.
std::string canonical_parameter_key(const std::string& source) {
    const size_t material = source.find("export material ");
    if (material == std::string::npos) return {};
    const size_t open = source.find('(', material);
    if (open == std::string::npos) return {};
    std::string key = source;
    size_t i = open + 1;
    int paren = 1, brace = 0, bracket = 0;
    bool quoted = false, escaped = false;
    while (i < key.size() && paren > 0) {
        const char c = key[i];
        if (quoted) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') quoted = false;
            ++i; continue;
        }
        if (c == '"') { quoted = true; ++i; continue; }
        if (c == '(') ++paren;
        else if (c == ')') { --paren; if (paren == 0) break; }
        else if (c == '{') ++brace;
        else if (c == '}') --brace;
        else if (c == '[') ++bracket;
        else if (c == ']') --bracket;
        else if (c == '=' && paren == 1 && brace == 0 && bracket == 0) {
            const size_t valueStart = i + 1;
            size_t j = valueStart;
            int vp = 0, vb = 0, vs = 0;
            bool vq = false, ve = false;
            for (; j < key.size(); ++j) {
                const char d = key[j];
                if (vq) {
                    if (ve) ve = false;
                    else if (d == '\\') ve = true;
                    else if (d == '"') vq = false;
                    continue;
                }
                if (d == '"') { vq = true; continue; }
                if (d == '(') ++vp;
                else if (d == ')') { if (vp == 0 && vb == 0 && vs == 0) break; --vp; }
                else if (d == '{') ++vb;
                else if (d == '}') --vb;
                else if (d == '[') {
                    if (vp == 0 && vb == 0 && vs == 0 && j + 1 < key.size() && key[j + 1] == '[')
                        break;
                    ++vs;
                } else if (d == ']') --vs;
                else if (d == ',' && vp == 0 && vb == 0 && vs == 0) break;
            }
            key.replace(valueStart, j - valueStart, " <parameter-default> ");
            i = valueStart + sizeof(" <parameter-default> ") - 1;
            continue;
        }
        ++i;
    }
    return key;
}

std::string canonical_module_name(const std::string& structuralKey) {
    return "::prism_material_classes::m_" + fnv1a_hex(structuralKey);
}

} // namespace detail

} // namespace mdl
