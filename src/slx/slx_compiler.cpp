// ShadingLanguageX (.mxsl) materials (include/prism/slx.h).
//
// mxslc compiles a source to a MaterialX document in memory; the document is
// published as an ordinary MaterialXString material, so everything after it
// (repairs, MDL generation, caches, GPU programs) is the MaterialX path.
//
// mxslc reads the MaterialX data libraries only from
// <root>/libraries/<version>/ and its own standard library from
// <root>/libraries/stdlib.mxsl, so a copy of this build's MaterialX libraries
// is staged in that layout beside the core library (slx/; PRISM_SLX_PATH
// names another root). Its runtime is a process singleton with static caches:
// every compile holds one mutex.

#include <prism/slx.h>

#include "renderer/logger.h"
#include "renderer/renderer_context.h"
#include "scene/scene_internal.h"

#include <MaterialXCore/Document.h>
#include <MaterialXFormat/XmlIo.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <system_error>

#if defined(PRISM_HAS_SLX)
// mxslc's headers put names such as `string` in the global namespace, and its Logger
// has a member called assert.
#undef assert
#include <compile.h>
#include <CompileOptions.h>
#include <errors/CompileError.h>
#include <utils/Logger.h>
#endif

#if defined(_WIN32)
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

namespace prism::slx {

namespace {

std::string Join(std::vector<std::string> const& names)
{
    std::string text;
    for (auto const& name : names) text += (text.empty() ? "" : ", ") + name;
    return text;
}

[[maybe_unused]] std::filesystem::path ModuleDirectory()
{
#if defined(_WIN32)
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&ModuleDirectory), &module))
        return {};
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(module, path.data(), DWORD(path.size()));
    if (length == 0 || length >= path.size()) return {};
    path.resize(length);
    return std::filesystem::path(path).parent_path();
#else
    Dl_info info{};
    if (!dladdr(reinterpret_cast<void*>(&ModuleDirectory), &info) || !info.dli_fname) return {};
    return std::filesystem::path(info.dli_fname).parent_path();
#endif
}

#if defined(PRISM_HAS_SLX)

std::mutex& CompilerMutex()
{
    static std::mutex mutex;
    return mutex;
}

// The root of the staged libraries: PRISM_SLX_PATH when set, else slx/ beside the
// module (the build tree, the Windows package), else ../share/prism/slx.
std::filesystem::path LibraryRoot(std::string& searched)
{
    std::vector<std::filesystem::path> candidates;
    const char* overridden = std::getenv("PRISM_SLX_PATH");
    if (overridden && *overridden) candidates.emplace_back(overridden);  // authoritative: no fallback
    const std::filesystem::path module = ModuleDirectory();
    if (candidates.empty() && !module.empty()) {
        candidates.push_back(module / "slx");
        candidates.push_back(module.parent_path() / "share" / "prism" / "slx");
    }
    for (auto const& candidate : candidates) {
        std::error_code error;
        if (std::filesystem::is_regular_file(candidate / "libraries" / "stdlib.mxsl", error) &&
            std::filesystem::is_directory(candidate / "libraries" / PRISM_SLX_MATERIALX_VERSION, error))
            return candidate;
        searched += (searched.empty() ? "" : ", ") + candidate.string();
    }
    return {};
}

mxslc::CompileOptions MakeCompileOptions(SlxMaterialOptions const& options,
                                         std::filesystem::path const& sourceDirectory)
{
    std::string searched;
    const std::filesystem::path root = LibraryRoot(searched);
    if (root.empty())
        throw Error(ErrorCode::Internal, "the MaterialX libraries staged for ShadingLanguageX are missing (looked for "
                    "slx/libraries/" PRISM_SLX_MATERIALX_VERSION " in: " + (searched.empty() ? std::string("(nowhere)") : searched) +
                    "; PRISM_SLX_PATH names another root)");
    mxslc::CompileOptions compile;
    // The staged libraries come first: the compile must use this build's MaterialX libraries,
    // whatever a copy beside the source or in the working directory holds.
    compile.add_search_directory(root);
    compile.version = PRISM_SLX_MATERIALX_VERSION;
    if (!sourceDirectory.empty()) compile.add_search_directory(sourceDirectory);
    for (auto const& path : options.includePaths) compile.add_search_directory(path);
    return compile;
}

// MaterialX materials of a document, in document order.
std::vector<std::string> DocumentMaterials(std::string const& xml, std::string const& label)
{
    MaterialX::DocumentPtr document = MaterialX::createDocument();
    try {
        MaterialX::readFromXmlString(document, xml);
    } catch (std::exception const& error) {
        throw Error(ErrorCode::InvalidArgument, "the compiled ShadingLanguageX document of " + label +
                    " is not valid MaterialX: " + error.what());
    }
    std::vector<std::string> names;
    for (auto const& node : document->getMaterialNodes()) names.push_back(node->getName());
    return names;
}

std::string Compile(std::filesystem::path const& file, std::string const* source, std::string const& label,
                    SlxMaterialOptions const& options)
{
    std::lock_guard<std::mutex> lock(CompilerMutex());
    static const bool quiet = (mxslc::Logger::disable(), true);
    (void)quiet;
    mxslc::CompileOptions compile = MakeCompileOptions(options, file.empty() ? std::filesystem::path() : file.parent_path());
    try {
        return source ? mxslc::compile_to_string(*source, compile) : mxslc::compile_to_string(file, compile);
    } catch (mxslc::CompileError const& failure) {
        const std::string text = failure.what();
        // The library layout is ours to get right; a source that names no file is the author's.
        if (text.find("libraries could not be found") != std::string::npos ||
            text.find("standard library could not be found") != std::string::npos)
            throw Error(ErrorCode::Internal, "ShadingLanguageX: " + text);
        const ErrorCode code = text.find("could not be found") != std::string::npos ? ErrorCode::NotFound
                                                                                      : ErrorCode::InvalidArgument;
        throw Error(code, label + ": " + text);
    } catch (Error const&) {
        throw;
    } catch (std::exception const& failure) {
        throw Error(ErrorCode::InvalidArgument, label + ": " + failure.what());
    }
}

void WriteExport(std::filesystem::path const& file, std::string const& xml)
{
    std::error_code error;
    std::filesystem::create_directories(std::filesystem::absolute(file).parent_path(), error);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << xml;
    out.close();
    if (!out) throw Error(ErrorCode::InvalidArgument, "cannot write the MaterialX document '" + file.string() + "'");
}

SlxMaterial Finish(std::string xml, std::string const& label, std::filesystem::path const& searchDirectory,
                                    SlxMaterialOptions const& options)
{
    SlxMaterial result;
    result.names = DocumentMaterials(xml, label);
    if (result.names.empty())
        throw Error(ErrorCode::InvalidArgument, "the ShadingLanguageX source " + label + " defines no material");
    result.name = result.names.front();
    if (!options.name.empty()) {
        if (std::find(result.names.begin(), result.names.end(), options.name) == result.names.end())
            throw Error(ErrorCode::NotFound, "the ShadingLanguageX source " + label + " has no material '" +
                        options.name + "' (its materials: " + Join(result.names) + ")");
        result.name = options.name;
    }
    if (!options.exportFile.empty()) WriteExport(options.exportFile, xml);
    result.desc.kind = MaterialDesc::Kind::MaterialXString;
    result.desc.document = xml;
    result.desc.materialName = result.name;
    // Textures named in the source resolve beside it, then in the search path.
    result.desc.searchPath = !options.searchPath.empty() ? options.searchPath.string() : searchDirectory.string();
    result.document = std::move(xml);
    return result;
}

#endif // PRISM_HAS_SLX

} // namespace

bool IsSlxFile(std::filesystem::path const& path)
{
    std::string extension = path.extension().string();
    for (char& c : extension) c = char(std::tolower(static_cast<unsigned char>(c)));
    return extension == ".mxsl";
}

#if defined(PRISM_HAS_SLX)

bool Available() { return true; }
std::string CompilerVersion() { return PRISM_SLX_VERSION; }

SlxMaterial LoadSlxMaterial(Scene& scene, std::filesystem::path const& path, SlxMaterialOptions const& options)
{
    RendererContext& renderer = detail::SceneAccess::context(scene);
    prism::logging::Bind logBinding(&renderer.logger());
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error))
        throw Error(ErrorCode::NotFound, "ShadingLanguageX file '" + path.string() + "' does not exist");
    const std::filesystem::path file = std::filesystem::absolute(path);
    const std::string label = "'" + path.string() + "'";
    return Finish(Compile(file, nullptr, path.string(), options), label, file.parent_path(), options);
}

SlxMaterial LoadSlxSource(Scene& scene, std::string const& source, SlxMaterialOptions const& options)
{
    RendererContext& renderer = detail::SceneAccess::context(scene);
    prism::logging::Bind logBinding(&renderer.logger());
    return Finish(Compile({}, &source, "(string)", options), "(string)", {}, options);
}

#else

namespace {
[[noreturn]] void Unsupported()
{
    throw Error(ErrorCode::Unsupported, "this build of PrismRT has no ShadingLanguageX support (mxslc); rebuild with "
                "PRISM_ENABLE_SLX=ON, or compile the .mxsl file to .mtlx with mxslc");
}
} // namespace

bool Available() { return false; }
std::string CompilerVersion() { return {}; }
SlxMaterial LoadSlxMaterial(Scene&, std::filesystem::path const&, SlxMaterialOptions const&) { Unsupported(); }
SlxMaterial LoadSlxSource(Scene&, std::string const&, SlxMaterialOptions const&) { Unsupported(); }

#endif

} // namespace prism::slx
