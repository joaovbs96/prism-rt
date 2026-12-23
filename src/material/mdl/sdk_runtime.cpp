#include <prism/version.h>

#include "material/mdl/loader.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace prism {

namespace {

namespace fs = std::filesystem;

std::string JoinNames(std::vector<std::string> const& names)
{
    std::string out;
    for (auto const& name : names) out += (out.empty() ? "" : ", ") + name;
    return out.empty() ? "none" : out;
}

// The directory of the prism module holding this function.
fs::path ModuleDirectory()
{
#ifdef _WIN32
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&ModuleDirectory), &self))
        return {};
    std::wstring path(MAX_PATH, L'\0');
    DWORD length = 0;
    while ((length = GetModuleFileNameW(self, path.data(), DWORD(path.size()))) == path.size())
        path.resize(path.size() * 2);
    path.resize(length);
    return fs::path(path).parent_path();
#else
    Dl_info info{};
    if (!dladdr(reinterpret_cast<void*>(&ModuleDirectory), &info) || !info.dli_fname || !*info.dli_fname) return {};
    return fs::absolute(info.dli_fname).parent_path();
#endif
}

// The MDL SDK root this build was configured with: mdlSdkRoot of the
// prism-runtime.json beside the module (a build), above it (a Windows build's
// configuration directory) or in bin (an install). Empty when none names one.
fs::path ConfiguredRoot()
{
    const fs::path module = ModuleDirectory();
    if (module.empty()) return {};
    for (fs::path const& dir : {module, module.parent_path(), module.parent_path() / "bin"}) {
        std::ifstream file(dir / "prism-runtime.json", std::ios::binary);
        if (!file) continue;
        std::ostringstream text;
        text << file.rdbuf();
        std::smatch match;
        const std::string json = text.str();
        if (!std::regex_search(json, match, std::regex(R"re("mdlSdkRoot"\s*:\s*"((?:[^"\\]|\\.)*)")re")))
            return {};
        std::string value;  // JSON string escapes: \\ and \" (paths hold no others)
        const std::string raw = match[1].str();
        for (size_t i = 0; i < raw.size(); ++i) value += (raw[i] == '\\' && i + 1 < raw.size()) ? raw[++i] : raw[i];
        // An installed prism-runtime.json names its roots relative to its directory.
        const fs::path root = Utf8Path(value);
        return value.empty() || root.is_absolute() ? root : (dir / root).lexically_normal();
    }
    return {};
}

// The patches listed in <root>/patches: mdl-sdk-<version>-<name>.patch gives <name>.
std::vector<std::string> ListedFixes(fs::path const& root)
{
    std::vector<std::string> names;
    std::error_code error;
    for (fs::directory_iterator it(root / "patches", error), end; !error && it != end; it.increment(error)) {
        const std::string file = Utf8(it->path().filename());
        const std::string prefix = "mdl-sdk-", suffix = ".patch";
        if (file.size() <= prefix.size() + suffix.size() || file.rfind(prefix, 0) != 0 ||
            file.compare(file.size() - suffix.size(), suffix.size(), suffix) != 0)
            continue;
        const std::string rest = file.substr(prefix.size(), file.size() - prefix.size() - suffix.size());
        const size_t dash = rest.find('-');  // after the version, which has none
        if (dash != std::string::npos && dash + 1 < rest.size()) names.push_back(rest.substr(dash + 1));
    }
    std::sort(names.begin(), names.end());
    return names;
}

// The library file's size and an FNV-1a digest of its first and last MiB:
// cheap, and different for any two builds of the library.
std::string FileDigest(fs::path const& path)
{
    std::error_code error;
    const uintmax_t size = fs::file_size(path, error);
    if (error) return "unreadable";
    std::ifstream file(path, std::ios::binary);
    uint64_t hash = 1469598103934665603ull;
    constexpr uintmax_t kSpan = 1u << 20;
    std::vector<char> buffer;
    auto mix = [&](uintmax_t offset, uintmax_t length) {
        buffer.resize(size_t(length));
        file.seekg(std::streamoff(offset));
        file.read(buffer.data(), std::streamsize(length));
        for (std::streamsize i = 0; i < file.gcount(); ++i) hash = (hash ^ uint8_t(buffer[size_t(i)])) * 1099511628211ull;
        file.clear();
    };
    mix(0, std::min(size, kSpan));
    if (size > kSpan) mix(size - std::min(size - kSpan, kSpan), std::min(size - kSpan, kSpan));
    std::ostringstream out;
    out << size << '-' << std::hex << hash;
    return out.str();
}

bool SamePath(fs::path const& a, fs::path const& b)
{
    std::error_code error;
    const bool same = fs::equivalent(a, b, error);
    return !error && same;
}

MdlSdkDescription Describe()
{
    MdlSdkDescription sdk;
    // Process lifetime, like the shared MDL context: the library stays open,
    // so this costs one load, which material compilation would make anyway.
    auto* loader = new mdl::Loader();
    if (!loader->open()) {
        sdk.error = loader->last_error();
        return sdk;
    }
    sdk.found = true;
    sdk.path = loader->library_file();
    if (void* factory = loader->factory()) {
        mi::base::Handle<mi::neuraylib::IVersion> version(mi::neuraylib::mi_factory<mi::neuraylib::IVersion>(factory));
        if (version)
            sdk.version = std::string(version->get_product_version()) + ", build " + version->get_build_number();
    }

    // The install root: the directory above lib or bin, else the library's own.
    fs::path root = Utf8Path(sdk.path).parent_path();
    const std::string dir = Utf8(root.filename());
    if (dir == "lib" || dir == "lib64" || dir == "bin") root = root.parent_path();
    std::error_code error;
    sdk.fixesKnown = !sdk.path.empty() &&
        (fs::is_directory(root / "patches", error) || fs::exists(root / "include" / "mi" / "mdl_sdk.h", error));
    if (sdk.fixesKnown) sdk.fixes = ListedFixes(root);
    sdk.identity = (sdk.version.empty() ? std::string("unknown") : sdk.version) + "|fixes:" +
        (sdk.fixesKnown ? JoinNames(sdk.fixes) : std::string("unknown")) + "|lib:" + FileDigest(Utf8Path(sdk.path));

    // Compared with the SDK this build was configured with, where it exists
    // on this machine (a package's build machine is elsewhere).
    const fs::path buildRoot = ConfiguredRoot();
    if (buildRoot.empty() || !fs::is_directory(buildRoot, error)) return sdk;
    const char* overrideRoot = Utf8Getenv("PRISM_MDL_SDK_ROOT");
    if (overrideRoot && overrideRoot[0] != '\0' && !SamePath(Utf8Path(overrideRoot), buildRoot))
        sdk.warnings.push_back("PRISM_MDL_SDK_ROOT (" + std::string(overrideRoot) +
                               ") overrides the MDL SDK this build was configured with (" + Utf8(buildRoot) + ")");
    const std::vector<std::string> buildFixes = ListedFixes(buildRoot);
    if (sdk.fixesKnown && sdk.fixes != buildFixes)
        sdk.warnings.push_back("the loaded MDL SDK (" + sdk.path + ") lists fixes " + JoinNames(sdk.fixes) +
                               ", this build was configured with " + JoinNames(buildFixes) + " (" +
                               Utf8(buildRoot) + "): materials may render differently");
    return sdk;
}

} // namespace

MdlSdkDescription MdlSdk()
{
    static const MdlSdkDescription sdk = Describe();
    return sdk;
}

std::string MdlSdkLine()
{
    const MdlSdkDescription sdk = MdlSdk();
    if (!sdk.found) return "MDL SDK: not loaded (" + sdk.error + ")";
    return "MDL SDK " + (sdk.version.empty() ? std::string("(unknown version)") : sdk.version) + ": " +
        (sdk.path.empty() ? std::string("(unknown file)") : Utf8(Utf8Path(sdk.path).filename())) +
        " | fixes: " + (sdk.fixesKnown ? JoinNames(sdk.fixes) : std::string("n/a (no SDK install around the library)"));
}

} // namespace prism
