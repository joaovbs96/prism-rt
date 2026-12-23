// The names of Metal binary archives (metal_archive_target.h): one written
// without Metal's validation is not loaded with it, and the reverse.

#include "device/metal/metal_archive_target.h"

#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>

namespace {

int failures = 0;

void Check(bool ok, const char* what)
{
    if (ok) return;
    std::printf("FAILED: %s\n", what);
    ++failures;
}

void Set(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

std::string Settings(const char* layer, const char* shaders)
{
    Set("MTL_DEBUG_LAYER", layer);
    Set("MTL_SHADER_VALIDATION", shaders);
    return prism::device::metal::ValidationSettings();
}

} // namespace

int main()
{
    using prism::device::metal::BinaryArchiveTarget;
    const std::string none = Settings(nullptr, nullptr);
    const std::string layer = Settings("1", nullptr);
    const std::string shaders = Settings(nullptr, "1");
    const std::string both = Settings("1", "1");
    Check(none.empty(), "no validation without its variables");
    Check(Settings("0", "0") == none, "0 turns validation off");
#ifndef _WIN32 // which has no empty variables
    Check(Settings(nullptr, "") != none, "an empty value turns validation on, as in Metal");
#endif
    Check(std::set<std::string>{none, layer, shaders, both}.size() == 4, "each kind of validation differs");

    auto target = [](std::string const& validation, const char* deviceClass = "Device", int mathMode = 0,
                     const char* os = "OS 1", const char* device = "GPU") {
        return BinaryArchiveTarget(device, os, mathMode, deviceClass, validation);
    };
    Check(target(none) == target(none), "the same target twice");
    Check(std::set<std::string>{target(none), target(layer), target(shaders), target(both),
                                target(none, "DebugDevice"), target(none, "Device", 1),
                                target(none, "Device", 0, "OS 2"), target(none, "Device", 0, "OS 1", "GPU 2")}
                  .size() == 8,
          "validation, device class, math mode, OS and GPU each give another target");
    if (!failures) std::printf("pipeline archive targets: all checks passed\n");
    return failures ? 1 : 0;
}
