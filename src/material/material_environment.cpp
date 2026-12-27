#include "material_environment.h"

#include "core/utf8_path.h"
#include "material/materialx/shared_mdl_context.h"
#include "material/mdl/context.h"

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <set>

namespace prism::materials {
namespace {
std::atomic<bool> gFailed{false};

bool IsDirectory(std::string const& path)
{
    std::error_code error;
    return std::filesystem::is_directory(Utf8Path(path), error);
}
} // namespace

std::string MaterialEnvironmentProblem(std::string const& libraries, std::string const& mdlPath)
{
    constexpr char kFix[] = " In a package, start PrismRT with prism_render.bat or prism_render.sh; in a build, load "
                            "the environment script (prism_env.ps1 or prism_env.sh). Or set "
                            "PRISM_MATERIALX_LIBRARY_PATH to the MaterialX 'libraries' directory.";
    if (libraries.empty()) {
        const char* variable = std::getenv("PRISM_MATERIALX_LIBRARY_PATH");
        return std::string("the MaterialX libraries were not found: PRISM_MATERIALX_LIBRARY_PATH ") +
               (variable && !*variable ? "is empty." : "is not set.") + kFix;
    }
    std::error_code error;
    if (!IsDirectory(libraries) ||
        !std::filesystem::exists(Utf8Path(libraries) / "stdlib" / "stdlib_defs.mtlx", error))
        return "the MaterialX libraries were not found: '" + libraries +
               "' is not a MaterialX 'libraries' directory (stdlib/stdlib_defs.mtlx is missing)." + kFix;
    const std::string modules = mdlPath.empty() ? libraries + "/mdl" : mdlPath;
    if (!IsDirectory(modules))
        return "the MaterialX MDL modules were not found: '" + modules +
               "' is not a directory. Set PRISM_MATERIALX_MDL to the 'mdl' directory of the MaterialX libraries.";
    mdl::Context& context = SharedMdlContext();
    if (!context.is_valid())
        return "the MDL SDK could not be loaded (" + context.get_error() +
               "). Set MDL_SDK_ROOT to the MDL SDK install directory (its lib or bin directory holds the "
               "libmdl_sdk library and the nv_openimageio plugin), or load the environment script "
               "(prism_env.ps1 or prism_env.sh), which does.";
    return {};
}

void ReportMaterialEnvironmentProblem(std::string const& problem)
{
    if (problem.empty()) return;
    gFailed = true;
    static std::mutex mutex;
    static std::set<std::string> reported;
    std::lock_guard lock(mutex);
    if (!reported.insert(problem).second) return;
    std::cerr << "PrismRT: error: materials cannot be compiled: " << problem
              << " Materials render with the magenta error material.\n";
}

bool MaterialEnvironmentFailed() { return gFailed.load(); }

std::string CheckMaterialEnvironment(std::string const& libraries, std::string const& mdlPath)
{
    std::string problem = MaterialEnvironmentProblem(libraries, mdlPath);
    ReportMaterialEnvironmentProblem(problem);
    return problem;
}

} // namespace prism::materials
