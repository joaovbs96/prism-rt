#pragma once

// What a Metal binary archive was compiled for, as part of its file name in
// the shader cache. No Metal types: tested without a device.

#include <cstdlib>
#include <format>
#include <string>
#include <string_view>

namespace prism::device::metal {

// The validation this process asks Metal for (its environment, which Xcode's
// diagnostics set too; any value but 0 turns it on); empty without any.
inline std::string ValidationSettings()
{
    std::string settings;
    for (const char* name : {"MTL_DEBUG_LAYER", "MTL_SHADER_VALIDATION"}) {
        const char* value = std::getenv(name);
        if (value && std::string_view(value) != "0") settings += std::format(" {}={}", name, value);
    }
    return settings;
}

// The GPU, the OS, the math mode and the validation. Validation changes the
// compiled code, and Metal crashes while its validation layer loads an archive
// written without it. The device's class tells the validation layer's wrapper
// from the driver's device; that wrapper is the same with and without shader
// validation, so the settings count too.
inline std::string BinaryArchiveTarget(std::string_view device, std::string_view os, int mathMode,
                                       std::string_view deviceClass, std::string_view validation)
{
    return std::format("{} {} math {} {}{}", device, os, mathMode, deviceClass, validation);
}

} // namespace prism::device::metal
