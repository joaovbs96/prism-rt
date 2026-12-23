#include "support_modules.h"

#include "mdl_generator.h"
#include "cache/disk_guard.h"
#include "color/color_management.h"
#include "core/exit_guard.h"
#include "core/load_profile.h"
#include "core/numeric_locale.h"
#include "core/utf8_path.h"
#include "material/mdl/context.h"

#include <MaterialXCore/Document.h>
#include <MaterialXCore/Util.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace mx = MaterialX;

namespace prism::materials {
namespace {

uint64_t ProcessIdValue()
{
#ifdef _WIN32
    return static_cast<uint64_t>(GetCurrentProcessId());
#else
    return static_cast<uint64_t>(getpid());
#endif
}

// The support module names of the last run, kept per installation (they
// depend on the MaterialX libraries, never on a scene): with them the modules
// load while the generator is still being built. Only a hint: the names are
// discovered again every run, and the file is rewritten when they differ.
std::string SupportModuleListKey(const std::string& libraries)
{
    return "prism-support-modules 1 materialx " + mx::getVersionString() + " " + libraries;
}

std::vector<std::string> ReadSupportModuleList(const std::filesystem::path& file, const std::string& key)
{
    std::vector<std::string> modules;
    std::ifstream input(file, std::ios::binary);
    std::string line;
    if (!input || !std::getline(input, line) || line != key) return {};
    while (std::getline(input, line)) {
        const bool valid = line.starts_with("::") && line.size() < 256 &&
            std::all_of(line.begin(), line.end(), [](unsigned char c) {
                return std::isalnum(c) || c == '_' || c == ':';
            });
        if (!valid) return {};
        modules.push_back(line);
    }
    return modules;
}

void WriteSupportModuleList(const std::filesystem::path& file, const std::string& key,
                            const std::vector<std::string>& modules)
{
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    uint64_t listBytes = key.size() + 1;
    for (const std::string& module : modules) listBytes += module.size() + 1;
    auto ticket = prism::cache::BeginListedWrite(file, listBytes, prism::cache::WriteClass::Optional);
    if (!ticket.write()) return;
    const auto temporary = Utf8Path(Utf8(file) + "." + std::to_string(ProcessIdValue()) + ".tmp");
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    out << key << "\n";
    for (const std::string& module : modules) out << module << "\n";
    out.close();
    if (out) std::filesystem::rename(temporary, file, error);
    if (!out || error) std::filesystem::remove(temporary, error);
    else ticket.Written(listBytes);
}

} // namespace

std::string LoadModules(mdl::Context& context, const std::vector<std::string>& modules)
{
    prism::ScopedCNumericLocale numericLocale;
    mi::base::Handle<mi::neuraylib::IScope> scope(context.get_database()->get_global_scope());
    mi::base::Handle<mi::neuraylib::ITransaction> transaction(scope ? scope->create_transaction() : nullptr);
    mi::base::Handle<mi::neuraylib::IMdl_execution_context> execution(
        context.get_factory()->create_execution_context());
    if (!transaction || !execution) return "cannot create an MDL transaction";
    std::string error;
    for (const std::string& module : modules) {
        // The process exits (core/exit_guard.h): no further SDK work.
        if (prism::exit_guard::Exiting()) break;
        if (context.get_impexp()->load_module(transaction.get(), module.c_str(), execution.get()) >= 0) continue;
        error = "cannot load " + module;
        for (mi::Size i = 0; i < execution->get_messages_count(); ++i) {
            mi::base::Handle<const mi::neuraylib::IMessage> message(execution->get_message(i));
            if (message && message->get_string()) error += std::string(": ") + message->get_string();
        }
        break;
    }
    // Committed even after a failure: modules loaded before it stay valid.
    // No handle into the transaction may outlive the commit.
    execution.reset();
    scope.reset();
    transaction->commit();
    return error;
}

std::string LoadSupportModules(mdl::Context& context, const std::string& libraries,
                               const std::filesystem::path& cacheDir, prism::color::ColorManagement const& color)
{
    prism::ScopedCNumericLocale numericLocale;
    const std::filesystem::path listFile = cacheDir / "support_modules.txt";
    const std::string listKey = SupportModuleListKey(libraries);
    const std::vector<std::string> remembered = ReadSupportModuleList(listFile, listKey);
    std::future<std::string> early;
    if (!remembered.empty())
        early = std::async(std::launch::async, [&context, &remembered] {
            prism::load_profile::Scope part("materials.prewarm.support_modules.early");
            return LoadModules(context, remembered);
        });
    // Its transaction is committed before this function loads or returns.
    struct JoinEarly {
        std::future<std::string>& future;
        ~JoinEarly() { if (future.valid()) future.wait(); }
    } joinEarly{early};

    auto generator = MDLGenerator::shared(libraries);
    mx::DocumentPtr doc = mx::createDocument();
    doc->setDataLibrary(generator->get_stdlib());
    // No authored inputs: generate() bypasses the template caches.
    doc->addMaterialNode("PrismMaterial", doc->addNode("standard_surface", "Surface", "surfaceshader"));
    const GeneratedMDL generated = generator->generate(doc, "PrismMaterial", color);
    if (!generated.success) return "support module discovery: " + generated.error_message;
    std::vector<std::string> modules;
    std::istringstream lines(generated.mdl_source);
    for (std::string line; std::getline(lines, line);) {
        // "import ::df::*;" and "using ::materialx::core import *;"
        size_t end = std::string::npos;
        size_t begin = 0;
        if (line.starts_with("import ::")) { begin = 7; end = line.find("::*"); }
        else if (line.starts_with("using ::")) { begin = 6; end = line.find(" import"); }
        if (end != std::string::npos && end > begin) modules.push_back(line.substr(begin, end - begin));
    }
    if (modules.empty()) return "generated MDL imports no modules";

    // A failure of the remembered names is not one of this run's.
    if (early.valid()) (void)early.get();
    if (modules != remembered) WriteSupportModuleList(listFile, listKey, modules);
    // Already loaded modules return at once.
    return LoadModules(context, modules);
}

std::string EnsureSupportModules(mdl::Context& context, const std::string& libraries, const std::string& mdlPath,
                                 const std::filesystem::path& cacheDir, prism::color::ColorManagement const& color)
{
    prism::ScopedCNumericLocale numericLocale;
    static std::mutex mutex;
    // Leaked: a load may still be referenced while the process exits.
    static auto& loads = *new std::map<std::string, std::shared_future<std::string>>();
    const std::string key = std::to_string(reinterpret_cast<std::uintptr_t>(&context)) + "\n" + libraries + "\n" +
                            mdlPath + "\n" + Utf8(cacheDir);
    std::promise<std::string> promise;
    std::shared_future<std::string> load;
    {
        std::lock_guard lock(mutex);
        auto [entry, inserted] = loads.try_emplace(key);
        if (inserted) entry->second = promise.get_future().share();
        else load = entry->second;
    }
    if (load.valid()) return load.get();
    std::string error;
    try {
        prism::load_profile::Scope profile("materials.support_modules");
        // As the material compiler registers it; loading modules by name needs it.
        if (!mdlPath.empty()) {
            context.add_mdl_path(mdlPath);
            context.add_resource_path(mdlPath);
        }
        error = LoadSupportModules(context, libraries, cacheDir, color);
    } catch (const std::exception& failure) {
        error = failure.what();
    } catch (...) {
        error = "unknown exception";
    }
    promise.set_value(error);
    return error;
}

} // namespace prism::materials
