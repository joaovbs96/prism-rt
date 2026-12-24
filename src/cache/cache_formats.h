#pragma once

// The format version of each cache (docs/cache_internals.md, "Format versions").
//
// A cache entry's key (or its file layout) must change whenever the code that
// produces the entry changes what it holds. These numbers are part of the
// keys or the file headers; bump the one of the cache whose code you changed.
// Version 1 is the key as it was before versions existed: it adds nothing to
// the key (Tag), so entries written before keep their names.
//
// The code that decides a cache's keys and layout sits between
//   // PRISM_CACHE_FORMAT(<id>) begin
//   // PRISM_CACHE_FORMAT(<id>) end
// markers. tests/unit/cache/cache_format.cpp hashes every marked region and compares it
// with tests/unit/cache/cache_formats.manifest, so a change inside a region fails the
// test until the manifest is updated, and tools/update_cache_manifest.py only
// updates a changed region when the version it belongs to was raised (or the
// change is declared to leave the entries as they were: --unchanged-format).

#include <string>

// X(name, version, what it numbers)
#define PRISM_CACHE_FORMATS(X)                                                               \
    X(kTextures, 7, "prepared textures (.tx.exr, .gpu): the content key's recipe")          \
    X(kMaterials, 1, "published material sources and converted documents")                  \
    X(kGeneratedMdlFile, 2, "generated MDL templates: the file layout")                      \
    X(kGeneratedMdlKey, 3, "generated MDL templates: the key")                               \
    X(kShaders, 3, "SPIR-V and pipeline caches: the key and the compiler options")          \
    X(kGpuPrograms, 17, "translated GPU programs (gpu-programs/): key and file layout")      \
    X(kGpuStructure, 16, "structural keys of GPU programs (gpu-structure/)")                 \
    X(kGpuLinkUnits, 2, "translated link units of GPU programs (gpu-link-units/)")          \
    X(kCacheLayout, 2, "the versioned store folder (v<N>) and its housekeeping files")      \
    X(kSessionManifest, 1, "session manifests (.sessions/<id>.manifest)")                   \
    X(kUsageIndex, 1, "the usage index (usage.idx)")

namespace prism::cache::format {

#define PRISM_CACHE_FORMAT_CONSTANT(name, version, what) inline constexpr int name = version;
PRISM_CACHE_FORMATS(PRISM_CACHE_FORMAT_CONSTANT)
#undef PRISM_CACHE_FORMAT_CONSTANT

// What a version adds to a key: nothing at 1, "|fmt<N>" after.
inline std::string Tag(int version)
{
    return version <= 1 ? std::string() : "|fmt" + std::to_string(version);
}

} // namespace prism::cache::format
