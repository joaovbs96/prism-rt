// The build's GPU shader check: compiles every static HLSL entry point the
// GPU devices compile at run time, in the variants their settings and scenes
// can ask for, with DXC, and fails on any error. The devices compile their
// shaders only when they prepare a scene, so without this a shader that does
// not compile would pass the build and be found only by a GPU render.
//
// The sources come from the devices' own assembly functions (the Vulkan
// compute kernel, raygen shader and material callables, the denoiser, the
// Metal kernels, callables and preview filter), around the material code of
// a scene without MDL materials: the generated dispatch, which every kernel
// includes. The MDL code of real materials is covered by the GPU shader
// compile tests.
//
//   prism_shader_check --work <dir> [--stamp <file>] [--jobs <n>] [--only <text>] [--list | --dump]
//                      [--full] [--inject-error] [--no-cache]
//
// --work: a directory for DXC's files, the sources of failed variants
//         (<name>.hlsl) and the record of variants that compiled (ok/), so
//         a later run compiles only variants whose source changed;
// --stamp: written when every variant compiles (the build's output);
// --only: only the variants whose name contains the text;
// --list, --dump: list the variants, or write their sources to the work
//         directory (<name>.hlsl), without compiling;
// --full: DXC with the devices' own options (optimizer, SPIR-V legalization),
//         about a minute per kernel, instead of its front end and code
//         generation only (-fcgl), which find what does not compile;
// --inject-error: a test of the check itself: the kernels name an undefined
//         identifier (PRISM_TEST_BROKEN_SHADER), so the check must fail.
// Exit code 0 when every variant compiles, 1 when one does not, 2 on usage.

#include "device/gpu/hlsl_compiler.h"
#include "device/gpu/kernel_features.h"
#include "device/gpu/metal_material_callable.h"
#include "device/gpu/shader_sources.h"
#include "device/gpu/spirv_rules.h"
#include "material/program/gpu_program_code.h"
#include "material/program/program_producers.h"
#include "scene/volume_grid.h"
#ifdef PRISM_HAS_VULKAN
#include "device/vulkan/vulkan_device.h"
#include "device/vulkan/vulkan_material_calls.h"
#endif

#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace prism::device::gpu;
namespace fs = std::filesystem;

struct Variant {
    std::string name;
    std::string source;
    HlslTarget target = HlslTarget::Spirv;
    HlslStage stage;
};

const char* TargetName(HlslTarget target)
{
    switch (target) {
    case HlslTarget::Dxil: return "dxil";
    case HlslTarget::Spirv: return "spirv";
    case HlslTarget::SpirvOptimized: return "spirv-optimized";
    }
    return "?";
}

// The feature sets of the variants: every feature, none, and every feature
// but one (each texture coordinate set count too). Features that only remove
// code compile out under `#if`; these sets reach every such block once with
// and once without its feature.
std::vector<std::pair<std::string, uint64_t>> FeatureSets(bool eachOff)
{
    std::vector<std::pair<std::string, uint64_t>> sets = {{"all", kAllKernelFeatures}, {"none", 0u}};
    if (!eachOff) return sets;
    std::set<std::string> seen;
    for (uint32_t bit = 0; bit < 64; ++bit) {
        const uint64_t mask = 1ull << bit;
        if ((kFeatureTextureSpaces & mask) != 0u) continue;
        const uint64_t features = kAllKernelFeatures & ~mask;
        const std::string defines = KernelFeatureDefines(features);
        // Bits that are no feature add no define.
        if (defines.empty() || !seen.insert(defines).second) continue;
        sets.push_back({"no-" + AbsentKernelFeatures(features), features});
    }
    for (uint32_t spaces = 1; spaces < 4; ++spaces)
        sets.push_back({std::format("texture-spaces-{}", spaces), WithKernelTextureSpaces(kAllKernelFeatures, spaces)});
    return sets;
}

// The feature sets beyond the full kernel: cubic curves, aimed light paths, those
// from distant lights, and volumes (none in a build without NanoVDB's headers).
std::vector<std::pair<std::string, uint64_t>> OptionalFeatureSets()
{
    std::vector<std::pair<std::string, uint64_t>> sets = {
        {"cubic-curves", kAllKernelFeatures | kFeatureCubicCurves},
        {"cubic-curves-only", kFeatureCurves | kFeatureCubicCurves},
        {"caustic-aim", kAllKernelFeatures | kFeatureCausticAim},
        {"caustic-aim-only", kFeatureCausticPass | kFeatureCausticAim},
        {"caustic-sun", kAllKernelFeatures | kFeatureCausticAim | kFeatureCausticSun},
        {"caustic-sun-only", kFeatureCausticPass | kFeatureCausticAim | kFeatureCausticSun}};
    if (!prism::volume::Supported()) return sets;
    constexpr uint64_t materials = kFeatureVolumes | kFeatureVolumeMaterials;
    sets.insert(sets.end(), {{"volumes", kAllKernelFeatures | kFeatureVolumes},
                             {"volumes-only", kFeatureVolumes},
                             {"volume-materials", kAllKernelFeatures | materials},
                             {"volume-materials-only", materials}});
    return sets;
}

// Removes every line `line` from `source` (a define the assembly added).
std::string Without(std::string source, std::string const& line)
{
    for (size_t at; (at = source.find(line)) != std::string::npos;) source.erase(at, line.size());
    return source;
}

class Variants {
public:
    std::vector<Variant> list;
    std::vector<std::string> errors;

    void add(std::string name, bool assembled, std::string source, std::string const& error, HlslTarget target,
             HlslStage stage = {})
    {
        if (!assembled) {
            errors.push_back(name + ": the source could not be assembled: " + error);
            return;
        }
        // Equal sources compile once (feature bits without code of their own).
        const std::string key = std::string(TargetName(target)) + "|" + stage.profile + "|" + stage.entry + "|" + source;
        if (!m_seen.insert(SourceDigest(key)).second) return;
        list.push_back({std::move(name), std::move(source), target, std::move(stage)});
    }

private:
    std::set<std::string> m_seen;
};

void AddVariants(Variants& v, prism::material::MdlShaderCode const& empty)
{
    using prism::material::ProgramForm;
    std::string source, error;
    // A program translated alone, as the material callables wrap one: the
    // dispatch of the empty set defines the functions they call.
    prism::material::MdlProgramCode program;
    program.success = true;
    program.code = empty.code;
    program.textureSpaces = 4;

#ifdef PRISM_HAS_VULKAN
    namespace vk = prism::device::vulkan;
    using prism::device::AssembleVulkanKernel;
    // The Vulkan compute kernel: every feature set, with and without the
    // light AOVs; the cost profile; the per-program layout's tables; the
    // defines the material code and the settings add.
    for (auto const& [name, features] : FeatureSets(true))
        for (bool aovs : {false, true}) {
            const bool ok = AssembleVulkanKernel(empty.code, &source, &error, aovs, features);
            v.add(std::format("vulkan-kernel-{}{}", name, aovs ? "-aovs" : ""), ok, source, error, HlslTarget::Spirv);
        }
    for (bool aovs : {false, true}) {
        bool ok = AssembleVulkanKernel(empty.code, &source, &error, aovs, kAllKernelFeatures, true);
        v.add(std::format("vulkan-kernel-cost-profile{}", aovs ? "-aovs" : ""), ok, source, error, HlslTarget::Spirv);
        for (auto const& [name, features] : FeatureSets(false)) {
            ok = AssembleVulkanKernel(empty.code, &source, &error, aovs, features, false, ProgramForm::HlslPrograms);
            v.add(std::format("vulkan-kernel-tables-{}{}", name, aovs ? "-aovs" : ""), ok, source, error,
                  HlslTarget::Spirv);
        }
    }
    const std::pair<const char*, const char*> codeDefines[] = {
        {"single-medium", "#define PRISM_NESTED_DIELECTRICS 0\n"},
        {"varying-emitters", "#define PRISM_VARYING_EMITTERS 1\n"},
    };
    for (auto const& [name, define] : codeDefines) {
        const bool ok = AssembleVulkanKernel(define + empty.code, &source, &error);
        v.add(std::format("vulkan-kernel-{}", name), ok, source, error, HlslTarget::Spirv);
    }
    const std::pair<const char*, const char*> settingDefines[] = {
        {"persistent-threads", "#define PRISM_PERSISTENT_THREADS 1\n"},
        {"bsdf-flags", "#define PRISM_MDL_BSDF_FLAGS 1\n"},
        {"salt", "#define PRISM_SHADER_SALT 2147483649u\n"},
    };
    for (auto const& [name, define] : settingDefines) {
        const bool ok = AssembleVulkanKernel(empty.code, &source, &error);
        v.add(std::format("vulkan-kernel-{}", name), ok, define + source, error, HlslTarget::Spirv);
    }
    {
        // Culling in the shader (PRISM_VULKAN_HARDWARE_CULLING=0, or a CPU
        // implementation as the device).
        const bool ok = AssembleVulkanKernel(empty.code, &source, &error);
        v.add("vulkan-kernel-shader-culling", ok, Without(source, "#define PRISM_HARDWARE_CULLING 1\n"), error,
              HlslTarget::Spirv);
    }
    // The raygen shader of the callable pipeline, in each reorder mode.
    const HlslStage library{vk::kMaterialCallProfile, ""};
    for (auto const& [name, features] : FeatureSets(true))
        for (bool aovs : {false, true}) {
            const bool ok = vk::RaygenSource(vk::ReorderMode::Off, 1, false, &source, &error, aovs, true, features);
            v.add(std::format("vulkan-raygen-{}{}", name, aovs ? "-aovs" : ""), ok, source, error, HlslTarget::Spirv,
                  library);
        }
    for (auto reorder : {vk::ReorderMode::Program, vk::ReorderMode::Compact})
        for (auto const& [name, features] : FeatureSets(false))
            for (bool aovs : {false, true}) {
                const bool ok = vk::RaygenSource(reorder, 8, false, &source, &error, aovs, true,
                                                 features);
                v.add(std::format("vulkan-raygen-reorder-{}-{}{}", vk::ReorderModeName(reorder), name,
                                  aovs ? "-aovs" : ""),
                      ok, source, error, HlslTarget::Spirv, library);
            }
    // Scenes with cubic curves or volumes, in both layouts.
    for (auto const& [name, features] : OptionalFeatureSets())
        for (bool aovs : {false, true}) {
            bool ok = AssembleVulkanKernel(empty.code, &source, &error, aovs, features);
            v.add(std::format("vulkan-kernel-{}{}", name, aovs ? "-aovs" : ""), ok, source, error, HlslTarget::Spirv);
            ok = vk::RaygenSource(vk::ReorderMode::Program, 8, false, &source, &error, aovs, true, features);
            v.add(std::format("vulkan-raygen-{}{}", name, aovs ? "-aovs" : ""), ok, source, error, HlslTarget::Spirv,
                  library);
        }
    for (bool nested : {false, true})
        for (bool emitters : {false, true}) {
            const bool ok = vk::RaygenSource(vk::ReorderMode::Off, 1, emitters, &source, &error, false, nested);
            v.add(std::format("vulkan-raygen-{}{}", nested ? "nested" : "single-medium",
                              emitters ? "-varying-emitters" : ""),
                  ok, source, error, HlslTarget::Spirv, library);
        }
    // A material callable: whole, or split into its sample and evaluate parts.
    for (auto part : {vk::MaterialCallPart::Whole, vk::MaterialCallPart::Sample, vk::MaterialCallPart::Evaluate})
        for (bool fused : {false, true})
            for (bool reference : {false, true}) {
                const bool ok = vk::ProgramCallableSource(program, part, fused, &source, &error, reference);
                v.add(std::format("vulkan-callable-{}{}{}",
                                  part == vk::MaterialCallPart::Whole    ? "whole"
                                  : part == vk::MaterialCallPart::Sample ? "sample"
                                                                         : "evaluate",
                                  fused ? "-fused-lights" : "", reference ? "-reference-textures" : ""),
                      ok, source, error, HlslTarget::Spirv, library);
            }
    {
        // The GPU denoiser's passes (vk_oidn's own shaders are its own).
        const bool ok = AssembleShader("gpu/vulkan/denoise.hlsl", {"gpu/vulkan"}, std::string(), &source, &error);
        v.add("vulkan-denoise", ok, source, error, HlslTarget::Spirv);
    }
#endif

    // The Metal device's sources, compiled as its two shader paths do: DXIL
    // for the shader converter, optimized SPIR-V for SPIRV-Cross. What
    // happens after DXC (the converter, SPIRV-Cross, Metal's compiler) needs
    // a Mac and is not covered here.
    for (bool spirvCross : {false, true}) {
        const HlslTarget target = spirvCross ? HlslTarget::SpirvOptimized : HlslTarget::Dxil;
        const char* path = spirvCross ? "metal-spirv" : "metal";
        for (auto const& [name, features] : FeatureSets(true))
            for (bool aovs : {false, true}) {
                const bool ok = MetalKernelSource(empty.code, ProgramForm::HlslSource, features, aovs, spirvCross,
                                                  std::string(), &source, &error);
                v.add(std::format("{}-kernel-{}{}", path, name, aovs ? "-aovs" : ""), ok, source, error, target);
            }
        for (auto const& [name, features] : FeatureSets(false))
            for (bool aovs : {false, true}) {
                bool ok = MetalKernelSource(empty.code, ProgramForm::HlslPrograms, features, aovs, spirvCross,
                                            std::string(), &source, &error);
                v.add(std::format("{}-kernel-tables-{}{}", path, name, aovs ? "-aovs" : ""), ok, source, error,
                      target);
                ok = MetalCallingKernelSource(spirvCross, true, false, aovs, features, std::string(), &source, &error);
                v.add(std::format("{}-{}-{}{}", path, spirvCross ? "function-kernel" : "raygen", name,
                                  aovs ? "-aovs" : ""),
                      ok, source, error, target, spirvCross ? HlslStage{} : HlslStage{"lib_6_6", ""});
            }
        // Scenes with cubic curves or volumes, in both layouts.
        for (auto const& [name, features] : OptionalFeatureSets())
            for (bool aovs : {false, true}) {
                bool ok = MetalKernelSource(empty.code, ProgramForm::HlslSource, features, aovs, spirvCross,
                                            std::string(), &source, &error);
                v.add(std::format("{}-kernel-{}{}", path, name, aovs ? "-aovs" : ""), ok, source, error, target);
                ok = MetalCallingKernelSource(spirvCross, true, false, aovs, features, std::string(), &source, &error);
                v.add(std::format("{}-{}-{}{}", path, spirvCross ? "function-kernel" : "raygen", name,
                                  aovs ? "-aovs" : ""),
                      ok, source, error, target, spirvCross ? HlslStage{} : HlslStage{"lib_6_6", ""});
            }
        for (bool nested : {false, true})
            for (bool emitters : {false, true}) {
                const bool ok = MetalCallingKernelSource(spirvCross, nested, emitters, false, kAllKernelFeatures,
                                                         std::string(), &source, &error);
                v.add(std::format("{}-{}-{}{}", path, spirvCross ? "function-kernel" : "raygen",
                                  nested ? "nested" : "single-medium", emitters ? "-varying-emitters" : ""),
                      ok, source, error, target, spirvCross ? HlslStage{} : HlslStage{"lib_6_6", ""});
            }
        for (auto const& [name, features] : FeatureSets(false)) {
            const bool ok = spirvCross
                ? MetalMaterialFunctionSource(program, features, std::string(), &source, &error)
                : MetalMaterialCallableSource(program, features, &source, &error);
            v.add(std::format("{}-{}-{}", path, spirvCross ? "function" : "callable", name), ok, source, error, target,
                  spirvCross ? HlslStage{} : HlslStage{"lib_6_6", ""});
        }
        // The preview filter, as metal::PreviewFilterSource assembles it.
        std::string entry;
        bool ok = LoadShaderSource("gpu/preview_filter_common.hlsl", &source) &&
                  LoadShaderSource("gpu/metal/preview_filter.hlsl", &entry);
        v.add(std::format("{}-preview-filter", path), ok, source + "\n" + entry, "a shader source is missing", target);
        // The previews kept on the card, as metal::CardPreviewSource assembles them.
        ok = LoadShaderSource("gpu/metal/preview_present.hlsl", &source) &&
             LoadShaderSource("gpu/preview_present.hlsl", &entry);
        v.add(std::format("{}-preview-present", path), ok, source + "\n" + entry, "a shader source is missing", target);
    }
}

int Usage()
{
    std::cerr << "usage: prism_shader_check --work <dir> [--stamp <file>] [--jobs <n>] [--only <text>] [--list | --dump] "
                 "[--full] [--inject-error] [--no-cache]\n";
    return 2;
}

} // namespace

int main(int argc, char** argv)
{
    fs::path work, stamp;
    std::string only;
    bool list = false, dump = false, injectError = false, cache = true, full = false;
    int jobs = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        if (arg == "--work") {
            if (const char* v = value()) work = v;
            else return Usage();
        } else if (arg == "--stamp") {
            if (const char* v = value()) stamp = v;
            else return Usage();
        } else if (arg == "--jobs") {
            if (const char* v = value()) jobs = std::atoi(v);
            else return Usage();
        } else if (arg == "--only") {
            if (const char* v = value()) only = v;
            else return Usage();
        } else if (arg == "--list") {
            list = true;
        } else if (arg == "--dump") {
            dump = true;
        } else if (arg == "--inject-error") {
            injectError = true;
        } else if (arg == "--no-cache") {
            cache = false;
        } else if (arg == "--full") {
            full = true;
        } else {
            return Usage();
        }
    }
    if (work.empty() && !list) return Usage();
    if (stamp.empty() == false) {
        std::error_code ignored;
        fs::remove(stamp, ignored);
    }
    // The check is of the sources as they are: the run time's test switch
    // breaks them only when asked for.
#ifdef _WIN32
    _putenv_s("PRISM_TEST_BROKEN_SHADER", injectError ? "1" : "");
#else
    if (injectError) setenv("PRISM_TEST_BROKEN_SHADER", "1", 1);
    else unsetenv("PRISM_TEST_BROKEN_SHADER");
#endif

    const auto start = std::chrono::steady_clock::now();
    const prism::material::MdlShaderCode empty = prism::material::GenerateMdlShaderCode({});
    if (!empty.success) {
        std::cerr << "prism_shader_check: no material code for an empty set: " << empty.error << '\n';
        return 1;
    }
    Variants variants;
    AddVariants(variants, empty);
    std::vector<Variant const*> selected;
    for (auto const& variant : variants.list)
        if (only.empty() || variant.name.find(only) != std::string::npos) selected.push_back(&variant);
    if (dump) {
        // The sources, to compile them by hand.
        std::error_code made;
        fs::create_directories(work, made);
        for (auto const* variant : selected) std::ofstream(work / (variant->name + ".hlsl"), std::ios::binary) << variant->source;
    }
    if (list || dump) {
        for (auto const* variant : selected)
            std::cout << variant->name << " (" << TargetName(variant->target) << ", " << variant->source.size() / 1024
                      << " KB)\n";
        for (auto const& error : variants.errors) std::cout << "FAILED " << error << '\n';
        return variants.errors.empty() ? 0 : 1;
    }

    const fs::path okDirectory = work / "ok";
    std::error_code ignored;
    fs::create_directories(okDirectory, ignored);
    // DXC's front end and code generation (-fcgl) find what does not compile
    // in seconds; the optimizer and SPIR-V legalization the devices run take
    // about a minute per kernel (--full runs them too).
    auto stageOf = [&](Variant const& variant) {
        HlslStage stage = variant.stage;
        if (!full) stage.options = "-fcgl";
        return stage;
    };
    auto okFile = [&](Variant const& variant) {
        return okDirectory / SourceDigest(variant.source + "|" + TargetName(variant.target) + "|" +
                                          HlslCompilerSignature(variant.target, stageOf(variant)) + "|spirv rules 3");
    };
    if (jobs <= 0) jobs = int(std::clamp<unsigned>(std::thread::hardware_concurrency() / 2, 1u, 8u));
    std::mutex outputMutex;
    std::vector<std::string> failures = variants.errors;
    std::atomic<size_t> compiled{0}, reused{0};
    tbb::task_arena arena(jobs);
    arena.execute([&] {
        tbb::parallel_for(size_t(0), selected.size(), [&](size_t i) {
            Variant const& variant = *selected[i];
            const fs::path ok = okFile(variant);
            if (cache && !injectError && fs::exists(ok)) {
                ++reused;
                return;
            }
            std::vector<char> binary;
            std::string error;
            bool done = CompileHlsl(variant.source, variant.target, work, &binary, &error, stageOf(variant)) &&
                        !binary.empty();
            // The rules of the Vulkan kernels DXC does not check (device/gpu/spirv_rules.h). The
            // Metal device's SPIR-V (SpirvOptimized) only passes through SPIRV-Cross.
            if (done && variant.target == HlslTarget::Spirv) {
                error = SpirvRuleViolation(binary.data(), binary.size());
                done = error.empty();
            }
            if (done) {
                ++compiled;
                if (!injectError) std::ofstream(ok) << variant.name << '\n';
                return;
            }
            // The failed source, for the line numbers of DXC's messages.
            const fs::path failedSource = work / (variant.name + ".hlsl");
            std::ofstream(failedSource, std::ios::binary) << variant.source;
            std::string shown = error.empty() ? std::string("no output") : error;
            if (shown.size() > 6000) shown = shown.substr(0, 6000) + "\n...";
            std::lock_guard lock(outputMutex);
            failures.push_back(std::format("{} ({}): {}\n  source: {}", variant.name, TargetName(variant.target),
                                           shown, failedSource.string()));
        }, tbb::simple_partitioner());
    });
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (!failures.empty()) {
        std::sort(failures.begin(), failures.end());
        for (auto const& failure : failures) std::cerr << "prism_shader_check: FAILED " << failure << "\n";
        std::cerr << std::format("prism_shader_check: {} of {} GPU shader variants failed\n",
                                 failures.size(), selected.size());
        return 1;
    }
    std::cout << std::format("prism_shader_check: {} GPU shader variants compile ({} compiled, {} unchanged) in "
                             "{:.1f} s\n",
                             selected.size(), compiled.load(), reused.load(), seconds);
    if (!stamp.empty()) std::ofstream(stamp) << selected.size() << " variants\n";
    return 0;
}
