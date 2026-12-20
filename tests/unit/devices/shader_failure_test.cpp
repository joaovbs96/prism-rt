// GPU shader failures are never silent (device/gpu/shader_failure.h): each is
// an error on the logger, once per message, counted with its message on the
// progress model (the Hydra render stats), and fatal in strict mode
// (PRISM_GPU_STRICT), where a fallback to the CPU device is fatal too. No
// device is opened.
//   prism_gpu_shader_failure_test                 the reporting
//   prism_gpu_shader_failure_test strict-report   a failure in strict mode (must end the process)
#include "device/device.h"
#include "device/gpu/shader_failure.h"
#include "core/progress.h"
#include "material/program/gpu_program_code.h"
#include "renderer/logger.h"

#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

namespace {
int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

void SetEnvironment(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

struct Captured {
    prism::LogLevel level;
    std::string category, message;
};
} // namespace

int main(int argc, char** argv)
{
    using namespace prism::device::gpu;
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "strict-report") {
        SetEnvironment("PRISM_GPU_STRICT", "1");
        ReportShaderFailure("PrismRT Vulkan: a test shader failed", ShaderFailureEffect::Degraded);
        std::cout << "the strict failure returned normally\n";
        return 1;
    }
    {
        // GPU devices turned off on purpose are no failure, even in strict mode:
        // auto picks the CPU device and notes why.
        SetEnvironment("PRISM_GPU_STRICT", "1");
        SetEnvironment("PRISM_DISABLE_VULKAN", "1");
        SetEnvironment("PRISM_DISABLE_METAL", "1");
        auto options = prism::RendererOptions::FromEnvironment();
        std::string note;
        auto device = prism::device::CreateDevice(prism::device::DevicePreference::Auto,
                                                  prism::DeviceResources(options.devices), &note);
        check(device != nullptr, "auto with disabled GPU devices creates the CPU device");
        check(note.find("disabled by PRISM_DISABLE_") != std::string::npos, "the note names the disabled devices");
        SetEnvironment("PRISM_DISABLE_VULKAN", nullptr);
        SetEnvironment("PRISM_DISABLE_METAL", nullptr);
    }
    SetEnvironment("PRISM_GPU_STRICT", nullptr);
    check(!GpuStrict(), "strict mode is off without PRISM_GPU_STRICT");
    SetEnvironment("PRISM_GPU_STRICT", "0");
    check(!GpuStrict(), "PRISM_GPU_STRICT=0 is off");
    SetEnvironment("PRISM_GPU_STRICT", nullptr);

    std::mutex mutex;
    std::vector<Captured> logged;
    prism::Logger logger([&](prism::LogLevel level, std::string_view category, std::string_view message) {
        std::lock_guard lock(mutex);
        logged.push_back({level, std::string(category), std::string(message)});
    });
    prism::Progress progress;

    // An error, once per message; the count and the first line for hosts.
    const std::string message = "PrismRT Vulkan: the kernel failed\nDXC failed: error: use of undeclared identifier";
    ReportShaderFailure(message, ShaderFailureEffect::CpuFallback, &logger, &progress);
    ReportShaderFailure(message, ShaderFailureEffect::CpuFallback, &logger, &progress);
    check(logged.size() == 1 && logged[0].level == prism::LogLevel::Error && logged[0].category == "gpu" &&
              logged[0].message == message.substr(8),
          "a failure is one error in the gpu category, without the console's \"PrismRT \" prefix");
    auto snapshot = progress.Read();
    check(snapshot.gpuShaderFailures == 1 && snapshot.gpuShaderFailure == "Vulkan: the kernel failed",
          "the progress model counts it with its first line: " + snapshot.gpuShaderFailure);
    // A replaced shader is a warning, still counted.
    ReportShaderFailure("PrismRT Vulkan: a callable failed", ShaderFailureEffect::Recovered, &logger, &progress);
    check(logged.size() == 2 && logged[1].level == prism::LogLevel::Warning, "a recovered failure is a warning");
    check(progress.Read().gpuShaderFailures == 2, "a recovered failure is counted");
    // Through the thread's bindings when none is given.
    {
        prism::logging::Bind bind(&logger);
        prism::progress::Bind bindProgress(&progress);
        ReportShaderFailure("PrismRT Metal: bound", ShaderFailureEffect::Degraded);
    }
    check(logged.size() == 3 && logged[2].message == "Metal: bound" && progress.Read().gpuShaderFailures == 3,
          "the bound logger and progress model");

    // Materials whose GPU code failed, but not those invalid everywhere.
    prism::material::MdlShaderCode code;
    code.success = true;
    code.materials.resize(3);
    code.materials[0].valid = true;
    code.materials[1].error = "argument resource without a prepared texture";
    code.materials[2].error = prism::material::kInvalidMdlMaterialError;
    ReportMaterialCodeFailures("PrismRT Vulkan: ", code, &logger, &progress);
    check(logged.size() == 4 && logged[3].message.find("1 of 3 MDL materials") != std::string::npos &&
              logged[3].message.find("material 1: argument resource") != std::string::npos &&
              logged[3].message.find("material 2") == std::string::npos,
          "materials whose GPU code failed: " + (logged.size() > 3 ? logged[3].message : std::string()));
    code.materials[1] = code.materials[0];
    ReportMaterialCodeFailures("PrismRT Vulkan: ", code, &logger, &progress);
    check(logged.size() == 4, "no report when only materials invalid everywhere remain");
    code.success = false;
    code.error = "HLSL backend unavailable";
    ReportMaterialCodeFailures("PrismRT Vulkan: ", code, &logger, &progress);
    check(logged.size() == 5 && logged[4].message.find("HLSL backend unavailable") != std::string::npos,
          "the whole set's GPU code failed");
    check(FirstLine("\nfirst\nsecond") == "first" && FirstLine(std::string(300, 'x'), 20).size() == 20,
          "status lines");

    // Off strict mode, a fallback returns.
    StrictFallback("no GPU device available");

    if (failures) return 1;
    std::cout << "GPU shader failures: all checks passed\n";
    return 0;
}
