#include "loader.h"

#include <cstdlib>
#include <filesystem>
#include <format>
#include <vector>

namespace mdl {

namespace {

// Why the library at `path` did not load, from the system's last error. A
// library that is not there is "not found"; other reasons (a missing
// dependency, the wrong architecture, a code signature) keep the system's text.
std::string LoadFailureReason(const std::string& path) {
#ifdef _WIN32
    const DWORD code = GetLastError();
    if (code == ERROR_MOD_NOT_FOUND || code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND)
        return "not found";
    LPSTR buffer = nullptr;
    FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), (LPSTR)&buffer, 0, nullptr);
    std::string message = buffer ? buffer : "";
    if (buffer) LocalFree(buffer);
    while (!message.empty() && (message.back() == '\n' || message.back() == '\r' || message.back() == ' '))
        message.pop_back();
    return std::format("error {}{}{}", code, message.empty() ? "" : ": ", message);
#else
    const char* text = dlerror();
    const std::string message = text ? text : "unknown error";
    // glibc names the file it could not open: the library itself, or one of
    // its dependencies (then the message is kept).
    if (message.rfind(path + ": cannot open shared object file: No such file", 0) == 0) return "not found";
    // dyld lists every path it tried (each rpath for a relative name), each
    // with its reason; when none of them exists, that is "not found".
    bool missing = false;
    for (size_t at = message.find("' ("); at != std::string::npos; at = message.find("' (", at)) {
        at += 3;
        if (message.compare(at, 12, "no such file") != 0) return message;
        missing = true;
    }
    return missing ? "not found" : message;
#endif
}

// Directories below MDL_SDK_ROOT that may contain the SDK library and plugins.
std::vector<std::string> SdkRootCandidates(const std::string& name) {
    std::vector<std::string> paths;
    const char* root = prism::Utf8Getenv("MDL_SDK_ROOT");
    if (root && root[0] != '\0') {
        paths.push_back(std::string(root) + "/lib/" + name);
        paths.push_back(std::string(root) + "/bin/" + name);
    }
    return paths;
}

} // namespace

Loader::Loader(bool auto_load) {
    if (auto_load) {
        load();
    }
}

Loader::~Loader() {
    unload();
}

// Move constructor
Loader::Loader(Loader&& other) noexcept
    : m_library_handle(other.m_library_handle)
    , m_neuray(other.m_neuray)
    , m_last_error(std::move(other.m_last_error))
    , m_tried(std::move(other.m_tried))
    , m_library_name(std::move(other.m_library_name))
{
    other.m_library_handle = nullptr;
    other.m_neuray = nullptr;
}

// Move assignment
Loader& Loader::operator=(Loader&& other) noexcept {
    if (this != &other) {
        unload();
        m_library_handle = other.m_library_handle;
        m_neuray = other.m_neuray;
        m_last_error = std::move(other.m_last_error);
        m_tried = std::move(other.m_tried);
        m_library_name = std::move(other.m_library_name);
        other.m_library_handle = nullptr;
        other.m_neuray = nullptr;
    }
    return *this;
}

// Find and open the library: the given path, else PRISM_MDL_SDK_LIBRARY, else
// the default name. A name without a directory is taken, in order, from a
// library already loaded under it (the Windows wheel loads the SDK by full
// path before PrismRT), from MDL_SDK_ROOT, then through the system search
// path. The search path can include the working directory (macOS dlopen,
// Windows LoadLibrary), which is why it comes last; it is still reached when
// MDL_SDK_ROOT is unset.
bool Loader::open(const char* library_path) {
    if (m_library_handle) return true;

    // Determine library name
    // PRISM_MDL_SDK_LIBRARY names the library to load instead of the default
    // (a file name or a path).
    const char* configured = prism::Utf8Getenv("PRISM_MDL_SDK_LIBRARY");
    std::string lib_name = (library_path && library_path[0] != '\0')
        ? library_path
        : (configured && configured[0] != '\0') ? configured : DEFAULT_LIB_NAME;
    m_library_name = lib_name;
    
    // Try loading from different locations; an absolute path only from there.
    std::vector<std::string> search_paths;
    if (prism::Utf8Path(lib_name).has_parent_path()) {
        search_paths.push_back(lib_name);
    } else {
#ifdef _WIN32
        const bool loaded = GetModuleHandleW(prism::Utf8Path(lib_name).c_str()) != nullptr;
#else
        void* existing = dlopen(lib_name.c_str(), RTLD_LAZY | RTLD_NOLOAD);
        const bool loaded = existing != nullptr;
        if (existing) dlclose(existing);
#endif
        if (loaded) search_paths.push_back(lib_name);
        for (const auto& path : SdkRootCandidates(lib_name)) {
            search_paths.push_back(path);  // MDL_SDK_ROOT install layout
        }
        if (!loaded) search_paths.push_back(lib_name);  // system search path
    }

    m_last_error.clear();
    m_tried.clear();
    std::string other_reason;
    for (const auto& path : search_paths) {
        if (try_load_library(path)) {
            return true;
        }
        const std::string reason = LoadFailureReason(path);
        m_tried.push_back(path + ": " + reason);
        if (reason != "not found" && other_reason.empty()) other_reason = path + ": " + reason;
    }

    // The caller names the problem (MDL_SDK_ROOT, the environment
    // script) and may print the paths tried (tried()).
    m_last_error = other_reason.empty() ? lib_name + ": not found" : other_reason;
    return false;
}

void* Loader::factory() const {
    return m_library_handle ? reinterpret_cast<void*>(GET_FUNCTION(m_library_handle, "mi_factory")) : nullptr;
}

std::string Loader::library_file() const {
    if (!m_library_handle) return {};
#ifdef _WIN32
    wchar_t path[MAX_PATH * 4];
    const DWORD length = GetModuleFileNameW(m_library_handle, path, DWORD(std::size(path)));
    return length > 0 && length < std::size(path) ? prism::Utf8(path) : std::string();
#else
    Dl_info info{};
    void* symbol = factory();
    if (!symbol || dladdr(symbol, &info) == 0 || !info.dli_fname) return {};
    std::error_code error;
    const auto canonical = std::filesystem::weakly_canonical(info.dli_fname, error);
    return error ? std::string(info.dli_fname) : prism::Utf8(canonical);
#endif
}

// Load with C-string path
mi::neuraylib::INeuray* Loader::load(const char* library_path) {
    // Already loaded?
    if (is_loaded()) {
        std::cerr << "Warning: MDL SDK already loaded. Call unload() first to reload.\n";
        return m_neuray;
    }
    if (!open(library_path)) {
        return nullptr;
    }
    const std::string& lib_name = m_library_name;

    // Get the factory function
    void* factory_symbol = get_factory_function();
    if (!factory_symbol) {
        print_error("Failed to get mi_factory function");
        m_last_error = lib_name + ": not an MDL SDK library (no mi_factory function)";
        unload();
        return nullptr;
    }
    
    // Create INeuray interface
    m_neuray = create_neuray(factory_symbol);
    if (!m_neuray) {
        std::cerr << "Error: Failed to create INeuray interface\n";
        m_last_error = lib_name + ": the library does not match the MDL SDK headers PrismRT was built with";
        unload();
        return nullptr;
    }
    
    return m_neuray;
}

// Load with std::string path
mi::neuraylib::INeuray* Loader::load(const std::string& library_path) {
    return load(library_path.c_str());
}

// Unload the library
void Loader::unload() {
    // Release INeuray interface first
    if (m_neuray) {
        m_neuray->release();
        m_neuray = nullptr;
    }
    
    // Then unload the library
    if (m_library_handle) {
#ifdef _WIN32
        if (!FreeLibrary(m_library_handle)) {
            print_error("Failed to unload MDL SDK library");
        }
#else
        if (dlclose(m_library_handle) != 0) {
            std::cerr << "Error unloading library: " << dlerror() << "\n";
        }
#endif
        m_library_handle = nullptr;
    }
}

// Load plugin with C-string
mi::Sint32 Loader::load_plugin(const char* plugin_name) {
    if (!is_loaded()) {
        std::cerr << "Error: MDL SDK not loaded. Call load() first.\n";
        return -1;
    }
    
    // Get plugin configuration interface
    mi::base::Handle<mi::neuraylib::IPlugin_configuration> plugin_config(
        m_neuray->get_api_component<mi::neuraylib::IPlugin_configuration>());
    
    if (!plugin_config) {
        std::cerr << "Error: Failed to get plugin configuration interface\n";
        return -1;
    }
    
    // Temporarily reduce log level to avoid confusing warnings
    mi::base::Handle<mi::neuraylib::ILogging_configuration> log_config(
        m_neuray->get_api_component<mi::neuraylib::ILogging_configuration>());
    
    mi::base::Message_severity old_level = mi::base::MESSAGE_SEVERITY_INFO;
    if (log_config) {
        old_level = log_config->get_log_level();
        log_config->set_log_level(mi::base::MESSAGE_SEVERITY_ERROR);
    }
    
    // The plugin sits beside the SDK library in every layout; then
    // MDL_SDK_ROOT, then the system search path (which can include the
    // working directory, so it comes last).
    std::vector<std::string> search_paths;
    const std::filesystem::path sdk_file = prism::Utf8Path(library_file());
    if (sdk_file.has_parent_path()) {
        search_paths.push_back(prism::Utf8(sdk_file.parent_path() / plugin_name));
    }
    for (const auto& path : SdkRootCandidates(plugin_name)) {
        search_paths.push_back(path);  // MDL_SDK_ROOT install layout
    }
    search_paths.push_back(plugin_name);

    mi::Sint32 result = -1;
    for (const auto& path : search_paths) {
        result = plugin_config->load_plugin_library(path.c_str());
        if (result == 0) {
            break;
        }
    }
    
    // Restore log level
    if (log_config) {
        log_config->set_log_level(old_level);
    }
    
    if (result != 0) {
        std::cerr << std::format("Failed to load plugin: {}\n", plugin_name);
    }
    
    return result;
}

// Load plugin with std::string
mi::Sint32 Loader::load_plugin(const std::string& plugin_name) {
    return load_plugin(plugin_name.c_str());
}

// Private: Try to load library from specific path
bool Loader::try_load_library(const std::string& path) {
    m_library_handle = LOAD_LIBRARY(path.c_str());
    return m_library_handle != nullptr;
}

// Private: Get factory function
void* Loader::get_factory_function() {
    if (!m_library_handle) {
        return nullptr;
    }
    
    return GET_FUNCTION(m_library_handle, "mi_factory");
}

// Private: Create INeuray from factory
mi::neuraylib::INeuray* Loader::create_neuray(void* factory_symbol) {
    if (!factory_symbol) {
        return nullptr;
    }
    
    // Call the factory function to create INeuray
    mi::neuraylib::INeuray* neuray = 
        mi::neuraylib::mi_factory<mi::neuraylib::INeuray>(factory_symbol);
    
    if (!neuray) {
        // Try to get version info for better error message
        mi::base::Handle<mi::neuraylib::IVersion> version(
            mi::neuraylib::mi_factory<mi::neuraylib::IVersion>(factory_symbol));
        
        if (version) {
            std::cerr << std::format(
                "Error: Library version {} does not match header version {}\n",
                version->get_product_version(),
                MI_NEURAYLIB_PRODUCT_VERSION_STRING);
        } else {
            std::cerr << "Error: Incompatible MDL SDK library\n";
        }
        return nullptr;
    }
    
    return neuray;
}

// Private: Print platform-specific error
void Loader::print_error(const char* operation) {
#ifdef _WIN32
    DWORD error_code = GetLastError();
    LPSTR buffer = nullptr;
    
    FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        error_code,
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        (LPSTR)&buffer,
        0,
        nullptr);
    
    std::cerr << std::format("{} (Error {}): {}\n", 
        operation, 
        error_code, 
        buffer ? buffer : "Unknown error");
    
    if (buffer) {
        LocalFree(buffer);
    }
#else
    const char* error_msg = dlerror();
    std::cerr << std::format("{}: {}\n", 
        operation, 
        error_msg ? error_msg : "Unknown error");
#endif
}

// Helper function for simple usage
mi::neuraylib::INeuray* load_mdl_sdk(const char* library_path) {
    static Loader loader;  // Static to keep library loaded
    return loader.load(library_path);
}

} // namespace Loader