// Device selection: parsing, availability and the CPU fallback; the material
// caps of the created devices.
#include "device/device.h"

#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {
int failures = 0;
void check(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}
} // namespace

void MaterialCaps()
{
    using namespace prism::device;
    const auto options = prism::RendererOptions::FromEnvironment();
    prism::DeviceResources resources(options.devices);

    auto cpu = CreateDevice(DevicePreference::Cpu, resources);
    check(cpu && !cpu->MaterialCaps(), "the CPU device has no GPU caps");

    std::string note;
    auto vulkan = CreateDevice(DevicePreference::Vulkan, resources, &note);
    if (!vulkan || vulkan->Info().kind != DeviceKind::Vulkan) {
        std::cout << "no Vulkan device: its caps are not checked (" << note << ")\n";
        return;
    }
    auto const* caps = vulkan->MaterialCaps();
    check(caps && caps->device == "vulkan" && caps->computeKernel, "the Vulkan device fills its caps");
    if (!caps) return;
    check(caps->backends.contains(prism::material::Backend::Mdl), "the Vulkan device compiles MDL programs");
    std::cout << "vulkan caps: callables=" << caps->callables << '\n';
}

void SetVariable(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

// A software Vulkan driver is taken only on purpose.
void SoftwareVulkan()
{
    using namespace prism::device;
    const char* const variables[] = {"VK_DRIVER_FILES", "VK_ICD_FILENAMES", "VK_LOADER_DRIVERS_SELECT"};
    std::vector<std::optional<std::string>> before;
    for (const char* name : variables) {
        const char* value = std::getenv(name);
        before.push_back(value ? std::optional<std::string>(value) : std::nullopt);
        SetVariable(name, nullptr);
    }
    check(!TakesSoftwareVulkan(DevicePreference::Auto), "auto takes no software Vulkan device");
    check(TakesSoftwareVulkan(DevicePreference::Vulkan), "the vulkan device can be a software one");
    check(!TakesSoftwareVulkan(DevicePreference::Cpu) && !TakesSoftwareVulkan(DevicePreference::Metal),
          "the other devices are no Vulkan devices");
    for (const char* name : variables) {
        SetVariable(name, "lvp_icd.json");
        check(TakesSoftwareVulkan(DevicePreference::Auto), std::string("auto takes the driver that ") + name + " names");
        SetVariable(name, "");
        check(!TakesSoftwareVulkan(DevicePreference::Auto), std::string("an empty ") + name + " names no driver");
        SetVariable(name, nullptr);
    }

    const std::string software = VulkanRefusal("llvmpipe", true, false, "");
    check(software.starts_with("llvmpipe is a software device"), "a software device is refused: " + software);
    const std::string both = VulkanRefusal("llvmpipe", true, false, "Old Card");
    check(both.find("ray queries (Old Card)") != std::string::npos && both.find(software) != std::string::npos,
          "the card without ray queries is named beside the software device: " + both);
    check(VulkanRefusal("llvmpipe", true, true, "Old Card").empty(), "a software device that is asked for is taken");
    check(VulkanRefusal("Card", false, false, "Old Card").empty(), "a GPU is taken");
    check(VulkanRefusal("", false, true, "Old Card") == "no Vulkan device supports ray queries (Old Card)",
          "only a card without ray queries: named");
    check(VulkanRefusal("", false, true, "") == "no Vulkan device", "no device");

    // On a machine whose best Vulkan device is a software one: auto leaves it.
    const auto options = prism::RendererOptions::FromEnvironment();
    auto vulkan = CreateDevice(DevicePreference::Vulkan, options.devices);
    if (vulkan && vulkan->Info().kind == DeviceKind::Vulkan && !vulkan->Info().hardwareRayTracing) {
        vulkan.reset();
        std::string note;
        auto automatic = CreateDevice(DevicePreference::Auto, options.devices, &note);
        check(automatic && automatic->Info().kind != DeviceKind::Vulkan, "auto does not take the software device");
        check(!automatic || automatic->Info().kind != DeviceKind::Cpu ||
                  note.find("is a software device") != std::string::npos,
              "the note names the software device: " + note);
    } else {
        std::cout << "no software Vulkan device: auto's refusal of one is not checked on a device\n";
    }

    for (size_t i = 0; i < before.size(); ++i)
        if (before[i]) SetVariable(variables[i], before[i]->c_str());
}

int main()
{
    using namespace prism::device;
    SoftwareVulkan();
    DevicePreference preference = DevicePreference::Cpu;
    check(ParseDevicePreference("auto", &preference) && preference == DevicePreference::Auto,
          "parse auto");
    check(ParseDevicePreference("METAL", &preference) && preference == DevicePreference::Metal,
          "parse is case-insensitive");
    check(ParseDevicePreference("vulkan", &preference) && preference == DevicePreference::Vulkan,
          "parse vulkan");
    check(!ParseDevicePreference("cuda", &preference), "reject unknown devices");
    check(RemovedDeviceMessage("cuda").empty(), "an unknown device was never removed");
    check(!ParseDevicePreference("cpu-reference", &preference) &&
          RemovedDeviceMessage("CPU-Reference") == "the cpu-reference device was removed; use cpu",
          "the removed cpu-reference device is rejected with a plain message");

    const auto devices = AvailableDevices(prism::RendererOptions::FromEnvironment().devices);
    check(!devices.empty() && devices.back().kind == DeviceKind::Cpu,
          "the CPU device is always available and listed last");

    std::string note;
    auto cpu = CreateDevice(DevicePreference::Cpu, prism::RendererOptions::FromEnvironment().devices, &note);
    check(cpu && cpu->Info().kind == DeviceKind::Cpu && note.empty(),
          "an explicit CPU request creates the CPU device without a note");

    // Auto always yields a device: a GPU when available, else the CPU with a note.
    auto automatic = CreateDevice(DevicePreference::Auto, prism::RendererOptions::FromEnvironment().devices, &note);
    check(automatic != nullptr, "auto creates a device");
    if (automatic && automatic->Info().kind == DeviceKind::Cpu)
        check(!note.empty(), "falling back to the CPU explains why");
    else if (automatic)
        check(devices.size() > 1 && devices.front().kind == automatic->Info().kind,
              "auto picks the first available GPU device");

    for (DevicePreference gpu : {DevicePreference::Metal, DevicePreference::Vulkan}) {
        auto device = CreateDevice(gpu, prism::RendererOptions::FromEnvironment().devices, &note);
        check(device != nullptr, std::string("requesting ") + ToString(gpu) + " yields a device");
        if (device && device->Info().kind == DeviceKind::Cpu)
            check(!note.empty(), std::string("unavailable ") + ToString(gpu) + " falls back with a note");
    }

    MaterialCaps();

    if (failures) return 1;
    std::cout << "device selection: all checks passed\n";
    return 0;
}
