// Metal render device. The kernel is shaders/gpu/kernel.hlsl with the
// scene's MDL code, compiled DXC (HLSL -> DXIL) -> Metal shader converter
// (DXIL -> metallib) and cached by source hash. Resources are bound through
// Metal shader converter's descriptor heaps; the host mirrors the scene with
// one primitive acceleration structure per prototype and one instance
// acceleration structure. Motion blur places the scene at one instant per
// pass and refits the structures (setInstant).
//
// Material sets of several programs, and scenes whose program set changed
// after their first preparation, take the callable layout instead
// (PRISM_METAL_CALLABLES, layout_rules.h CallablesByPrograms): the
// integrator compiles alone as the shader converter's raygen kernel, each
// program as a callable of its ray tracing pipeline (a visible function,
// compiled to a binary function), linked into the raygen kernel's pipeline
// and called through its visible function table. Each callable's library is
// cached by its own source, which holds the program's code and not its index
// in the set, so an edit compiles only the programs it adds.
//
// With SPIRV-Cross (PRISM_HAS_METAL_SPIRV_CROSS builds),
// PRISM_METAL_SHADER_PATH=spirv-cross selects a second path for the compute
// kernel: DXC (HLSL -> SPIR-V, shaders/gpu/metal_spirv) -> SPIRV-Cross
// (SPIR-V -> MSL) -> Metal's source compiler, with one argument buffer in place
// of the descriptor heaps (metal_spirv_cross.h). Its callable layout keeps the
// compute kernel, which calls each program as a visible function through a
// table in the argument buffer (compileSpirvCrossCallables).
//
// A build without the shader converter (PRISM_HAS_METAL_IRCONVERTER 0, the
// default) has the SPIRV-Cross path only: none of the converter's code, no
// descriptor heaps, no raygen pipeline.

#ifndef PRISM_HAS_METAL_SPIRV_CROSS
#define PRISM_HAS_METAL_SPIRV_CROSS 0
#endif
#ifndef PRISM_HAS_METAL_IRCONVERTER
#define PRISM_HAS_METAL_IRCONVERTER 0
#endif
#if !PRISM_HAS_METAL_IRCONVERTER && !PRISM_HAS_METAL_SPIRV_CROSS
#error "the Metal device needs the shader converter's headers or SPIRV-Cross"
#endif
#import <Metal/Metal.h>
#if PRISM_HAS_METAL_IRCONVERTER
#define IR_PRIVATE_IMPLEMENTATION
#include <metal_irconverter/metal_irconverter.h>
#include <metal_irconverter_runtime/metal_irconverter_runtime.h>
#endif

#include "metal_device.h"
#include "metal_archive_target.h"
#include "metal_errors.h"
#include "metal_card_preview.h"
#include "metal_preview_filter.h"
#if PRISM_HAS_METAL_SPIRV_CROSS
#include "metal_spirv_cross.h"
#else
namespace prism::device::metal {
inline uint32_t SpirvVolumeSlot() { return 0; }
inline uint32_t SpirvImageBase() { return 0; }
inline uint32_t SpirvImageArrayBound() { return 0; }
inline std::string SpirvToMslSignature() { return {}; }
inline uint32_t MaterialFunctionTableSlot() { return 0; }
inline bool SpirvBuffersToMsl(std::vector<uint32_t> const&, uint32_t, std::string*, std::string* error)
{
    if (error) *error = "built without SPIRV-Cross";
    return false;
}
PRISM_INTERNAL_API bool UsesSpirvCrossPath();
inline bool SpirvToMsl(std::vector<uint32_t> const&, std::string*, std::string* error)
{
    if (error) *error = "built without SPIRV-Cross";
    return false;
}
} // namespace prism::device::metal
#endif
#include "cache/store.h"
#include "renderer/logger.h"
#include "device/gpu/shader_failure.h"
#if PRISM_HAS_METAL_OIDN
#include "metal_denoiser.h"
#endif

#include "device/gpu/acceleration_budget.h"
#include "device/gpu/curve_boxes.h"
#include "device/gpu/gpu_device.h"
#include "device/gpu/gpu_motion.h"
#include "device/gpu/gpu_volumes.h"
#include "device/gpu/program_set_cache.h"
#include "device/gpu/program_set_code.h"
#include "device/gpu/gpu_scene.h"
#include "device/gpu/texture_budget.h"
#include "device/gpu/texture_plan_scene.h"
#include "device/gpu/hlsl_compiler.h"
#include "device/gpu/hlsl_fp32_rewrite.h"
#include "device/gpu/kernel_features.h"
#include "device/gpu/metal_material_callable.h"
#include "device/gpu/shader_sources.h"
#include "core/exit_guard.h"
#include "core/frame_timeline.h"
#include "core/load_profile.h"
#include "material/program/layout_rules.h"
#include "material/program/texcoord_sets.h"
#include "scene/scene_manager.h"
#include "scene/volume_grid.h"
#include "shared/gpu_volumes.h"
#include "core/progress.h"
#include "core/system_utils.h"
#include "texture/gpu_file.h"
#include "texture/gpu_prepared.h"
#include "texture/texture_service.h"

#include <prism/types.h>

#include <tbb/parallel_for.h>
#include <tbb/task_group.h>
#include <OpenImageIO/imageio.h>

#if PRISM_HAS_METAL_IRCONVERTER
#include <dlfcn.h>
#endif
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace prism::device {

using prism::device::gpu::GpuSceneData;

namespace {

using Clock = std::chrono::steady_clock;

double SecondsSince(Clock::time_point start)
{
    return std::chrono::duration<double>(Clock::now() - start).count();
}

// The MDL code of the compute kernel: from the programs translated alone (on
// the worker pool, each kept on disk) instead of translating the set as one
// link unit, as on Vulkan; the link unit when a program's code is not
// recognised. PRISM_METAL_KERNEL_FROM_PROGRAMS=0 (diagnostics): the link unit.
std::shared_ptr<const gpu::MdlShaderCode> KernelShaderCode(std::vector<Material const*> const& materials)
{
    static const bool fromPrograms = [] {
        const char* value = std::getenv("PRISM_METAL_KERNEL_FROM_PROGRAMS");
        return !(value && std::string_view(value) == "0");
    }();
    if (fromPrograms) {
        std::string why;
        if (auto code = gpu::CachedProgramKernelCode(materials, &why)) return code;
        if (gpu::GpuVerbose()) std::cerr << "PrismRT Metal: the kernel's MDL code as one link unit (" << why << ")\n";
    }
    return gpu::CachedMdlShaderCode(materials);
}

// Whether two MDL codes compile to the same pipelines: the compute kernel's
// code text, or the per-program layout's programs (each callable's code) and
// the set's flags its raygen kernel compiles in. Edits of material arguments
// make new code with the same text.
bool SameShaderText(gpu::MdlShaderCode const& a, gpu::MdlShaderCode const& b)
{
    if (&a == &b) return true;
    if (a.perProgram != b.perProgram) return false;
    if (!a.perProgram) return a.code == b.code;
    if (a.varyingEmitters != b.varyingEmitters || a.nestedDielectrics != b.nestedDielectrics ||
        a.programs.size() != b.programs.size())
        return false;
    for (size_t p = 0; p < a.programs.size(); ++p)
        if (a.programs[p] != b.programs[p] && a.programs[p]->code != b.programs[p]->code) return false;
    return true;
}

// PRISM_METAL_CALLABLES (layout_rules.h, CallablesByPrograms): unset or
// `auto`, the program-count and edit rule; `0` the compute kernel; `1` (any
// other value) callables.
prism::material::CallableMode MetalCallableMode()
{
    static const auto mode = prism::material::ParseCallableMode(std::getenv("PRISM_METAL_CALLABLES"));
    return mode;
}

// PRISM_METAL_SHADER_SALT=<n> changes the code of every kernel and callable,
// so DXC, the shader converter and Metal's own shader cache compile anew:
// cold measurements. Unset: nothing.
std::string ShaderSaltDefine()
{
    static const std::string define = [] {
        const char* value = std::getenv("PRISM_METAL_SHADER_SALT");
        return value && *value
            ? std::format("#define PRISM_SHADER_SALT {}u\n", std::strtoul(value, nullptr, 10) | 0x80000000u)
            : std::string();
    }();
    return define;
}

bool Verbose()
{
    // The calling thread's logger shows "gpu" debug output (PRISM_GPU_VERBOSE).
    return prism::logging::Debug("gpu");
}

#if PRISM_HAS_METAL_IRCONVERTER
struct IrConverter;
IrConverter const* LoadIrConverter(std::string* error);
#endif

// PRISM_METAL_SHADER_PATH: "converter" (Metal shader converter) or
// "spirv-cross" (the SPIRV-Cross path, if built). Unset, the converter when its
// library loads, else the SPIRV-Cross path: PrismRT does not ship the
// converter, and a machine without it still gets a Metal device. A build
// without the converter's headers always takes the SPIRV-Cross path.
bool SpirvCrossPath()
{
    static const bool spirvCross = [] {
        const char* value = std::getenv("PRISM_METAL_SHADER_PATH");
        const std::string_view path = value ? value : "";
#if !PRISM_HAS_METAL_IRCONVERTER
        if (path == "converter")
            std::cerr << "PrismRT Metal: this build has no Metal shader converter support; using the SPIRV-Cross "
                         "path\n";
        else if (!path.empty() && path != "spirv-cross")
            std::cerr << std::format("PrismRT Metal: unknown PRISM_METAL_SHADER_PATH \"{}\" (converter or "
                                     "spirv-cross); using the SPIRV-Cross path\n", path);
        return true;
#else
        if (path == "converter") return false;
        if (path == "spirv-cross") {
            if (PRISM_HAS_METAL_SPIRV_CROSS) return true;
            std::cerr << "PrismRT Metal: PRISM_METAL_SHADER_PATH=spirv-cross, but this build has no SPIRV-Cross; "
                         "using the Metal shader converter\n";
            return false;
        }
        if (!path.empty())
            std::cerr << std::format("PrismRT Metal: unknown PRISM_METAL_SHADER_PATH \"{}\" (converter or "
                                     "spirv-cross); choosing as if unset\n", path);
        if (!PRISM_HAS_METAL_SPIRV_CROSS || LoadIrConverter(nullptr)) return false;
        std::cerr << "PrismRT Metal: Metal shader converter not found; using the SPIRV-Cross path\n";
        return true;
#endif
    }();
    return spirvCross;
}

// A Metal resource's ID as an argument buffer entry holds it (8 bytes).
uint64_t ResourceId(MTLResourceID id)
{
    static_assert(sizeof(MTLResourceID) == sizeof(uint64_t));
    uint64_t value;
    std::memcpy(&value, &id, sizeof(value));
    return value;
}

// The SPIRV-Cross path's math mode (PRISM_METAL_MATH_MODE: safe, relaxed or
// fast; default safe, as IEEE as the shader converter's DXIL).
MTLMathMode SpirvCrossMathMode()
{
    const char* value = std::getenv("PRISM_METAL_MATH_MODE");
    const std::string_view mode = value ? value : "";
    return mode == "fast" ? MTLMathModeFast : mode == "relaxed" ? MTLMathModeRelaxed : MTLMathModeSafe;
}

// The SPIRV-Cross path's math mode on the compile options. mathMode exists
// from macOS 15; before it, fastMathEnabled (on by default) is the only
// switch: safe and relaxed compile without fast math, fast with it.
// PRISM_METAL_LEGACY_MATH_OPTIONS=1 takes the earlier systems' branch on any
// system, so tests reach it where mathMode exists.
void SetSpirvCrossMathMode(MTLCompileOptions* options, MTLMathMode mode)
{
    static const bool legacy = [] {
        const char* value = std::getenv("PRISM_METAL_LEGACY_MATH_OPTIONS");
        const bool forced = value && std::string_view(value) == "1";
        if (forced)
            std::cerr << "PrismRT Metal: PRISM_METAL_LEGACY_MATH_OPTIONS: setting the math mode through "
                         "fastMathEnabled, as before macOS 15\n";
        return forced;
    }();
    if (@available(macOS 15.0, *)) {
        if (!legacy) {
            options.mathMode = mode;
            return;
        }
    }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    options.fastMathEnabled = mode == MTLMathModeFast;
#pragma clang diagnostic pop
}

#if PRISM_HAS_METAL_IRCONVERTER
// Metal shader converter's library, loaded on first use instead of linked:
// PrismRT does not ship it, and a machine without it must still load
// libprism. The Metal device then uses the SPIRV-Cross path if the build has
// it (SpirvCrossPath()), and is unavailable otherwise.
// PRISM_METAL_IR_CONVERTER names the library to load (and only that one);
// otherwise @rpath (the build's copy, if it found one) and the installer's
// /usr/local/lib are tried.
struct IrConverter {
    decltype(&IRCompilerCreate) compilerCreate = nullptr;
    decltype(&IRCompilerDestroy) compilerDestroy = nullptr;
    decltype(&IRCompilerSetEntryPointName) compilerSetEntryPointName = nullptr;
    decltype(&IRCompilerAllocCompileAndLink) compilerAllocCompileAndLink = nullptr;
    decltype(&IRObjectCreateFromDXIL) objectCreateFromDXIL = nullptr;
    decltype(&IRObjectDestroy) objectDestroy = nullptr;
    decltype(&IRObjectGetMetalLibBinary) objectGetMetalLibBinary = nullptr;
    decltype(&IRErrorGetCode) errorGetCode = nullptr;
    decltype(&IRErrorGetPayload) errorGetPayload = nullptr;
    decltype(&IRErrorDestroy) errorDestroy = nullptr;
    decltype(&IRMetalLibBinaryCreate) metalLibBinaryCreate = nullptr;
    decltype(&IRMetalLibBinaryDestroy) metalLibBinaryDestroy = nullptr;
    decltype(&IRMetalLibGetBytecodeSize) metalLibGetBytecodeSize = nullptr;
    decltype(&IRMetalLibGetBytecode) metalLibGetBytecode = nullptr;
    // The ray tracing pipeline's stages (the callable layout).
    decltype(&IRCompilerSetRayTracingPipelineConfiguration) compilerSetRayTracingConfiguration = nullptr;
    decltype(&IRCompilerSetGlobalRootSignature) compilerSetGlobalRootSignature = nullptr;
    decltype(&IRRayTracingPipelineConfigurationCreate) rayTracingConfigurationCreate = nullptr;
    decltype(&IRRayTracingPipelineConfigurationDestroy) rayTracingConfigurationDestroy = nullptr;
    decltype(&IRRayTracingPipelineConfigurationSetMaxRecursiveDepth) rayTracingConfigurationSetMaxRecursiveDepth = nullptr;
    decltype(&IRRayTracingPipelineConfigurationSetRayGenerationCompilationMode)
        rayTracingConfigurationSetRayGenerationCompilationMode = nullptr;
    decltype(&IRRayTracingPipelineConfigurationSetIntrinsicMasks) rayTracingConfigurationSetIntrinsicMasks = nullptr;
    decltype(&IRRootSignatureCreateFromDescriptor) rootSignatureCreateFromDescriptor = nullptr;
};

// dlerror's text for a library that could not be loaded. dyld lists every
// path it tried (each rpath for @rpath); when none of them exists, that is
// "not found". Other reasons (architecture, code signature) are kept whole.
std::string LoadFailure(const char* text)
{
    const std::string message = text ? text : "not loaded";
    bool missing = false;
    for (size_t at = message.find("' ("); at != std::string::npos; at = message.find("' (", at)) {
        at += 3;
        const size_t end = message.find(')', at);
        if (end == std::string::npos || message.compare(at, end - at, "no such file") != 0) return message;
        missing = true;
    }
    return missing ? "not found" : message;
}

// The loaded library, or null with the reason in *error. The library stays
// loaded for the life of the process.
IrConverter const* LoadIrConverter(std::string* error)
{
    static IrConverter converter;
    static std::string failure;
    static std::once_flag once;
    std::call_once(once, [] {
        std::vector<std::string> candidates;
        const char* overridePath = std::getenv("PRISM_METAL_IR_CONVERTER");
        if (overridePath && *overridePath) {
            candidates.emplace_back(overridePath);
        } else {
            candidates = {"@rpath/libmetalirconverter.dylib", "/usr/local/lib/libmetalirconverter.dylib"};
        }
        void* library = nullptr;
        std::string tried;
        for (std::string const& path : candidates) {
            library = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (library) break;
            tried += std::format("\n  {}: {}", path, LoadFailure(dlerror()));
        }
        if (!library) {
            failure = "Metal shader converter (libmetalirconverter.dylib) could not be loaded. Install Apple's "
                      "Metal Shader Converter (developer.apple.com/metal/shader-converter; its installer puts "
                      "the library in /usr/local/lib), or set PRISM_METAL_IR_CONVERTER to the path of an "
                      "installed libmetalirconverter.dylib." +
                      std::string(PRISM_HAS_METAL_SPIRV_CROSS
                                      ? " Or leave PRISM_METAL_SHADER_PATH unset to use the SPIRV-Cross path."
                                      : "") +
                      " Tried:" + tried;
            return;
        }
        std::string missing;
        auto bind = [&](auto& function, const char* name) {
            function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(dlsym(library, name));
            if (!function) missing += std::string(missing.empty() ? "" : ", ") + name;
        };
        bind(converter.compilerCreate, "IRCompilerCreate");
        bind(converter.compilerDestroy, "IRCompilerDestroy");
        bind(converter.compilerSetEntryPointName, "IRCompilerSetEntryPointName");
        bind(converter.compilerAllocCompileAndLink, "IRCompilerAllocCompileAndLink");
        bind(converter.objectCreateFromDXIL, "IRObjectCreateFromDXIL");
        bind(converter.objectDestroy, "IRObjectDestroy");
        bind(converter.objectGetMetalLibBinary, "IRObjectGetMetalLibBinary");
        bind(converter.errorGetCode, "IRErrorGetCode");
        bind(converter.errorGetPayload, "IRErrorGetPayload");
        bind(converter.errorDestroy, "IRErrorDestroy");
        bind(converter.metalLibBinaryCreate, "IRMetalLibBinaryCreate");
        bind(converter.metalLibBinaryDestroy, "IRMetalLibBinaryDestroy");
        bind(converter.metalLibGetBytecodeSize, "IRMetalLibGetBytecodeSize");
        bind(converter.metalLibGetBytecode, "IRMetalLibGetBytecode");
        bind(converter.compilerSetRayTracingConfiguration, "IRCompilerSetRayTracingPipelineConfiguration");
        bind(converter.compilerSetGlobalRootSignature, "IRCompilerSetGlobalRootSignature");
        bind(converter.rayTracingConfigurationCreate, "IRRayTracingPipelineConfigurationCreate");
        bind(converter.rayTracingConfigurationDestroy, "IRRayTracingPipelineConfigurationDestroy");
        bind(converter.rayTracingConfigurationSetMaxRecursiveDepth, "IRRayTracingPipelineConfigurationSetMaxRecursiveDepth");
        bind(converter.rayTracingConfigurationSetRayGenerationCompilationMode,
             "IRRayTracingPipelineConfigurationSetRayGenerationCompilationMode");
        bind(converter.rayTracingConfigurationSetIntrinsicMasks, "IRRayTracingPipelineConfigurationSetIntrinsicMasks");
        bind(converter.rootSignatureCreateFromDescriptor, "IRRootSignatureCreateFromDescriptor");
        if (!missing.empty()) {
            failure = "Metal shader converter's library lacks " + missing + " (an incompatible version?)";
            converter = IrConverter{};
            dlclose(library);
        }
    });
    if (!converter.compilerCreate && error) *error = failure;
    return converter.compilerCreate ? &converter : nullptr;
}

// The compute kernel (`main`), or a stage of the shader converter's ray
// tracing pipeline from a DXIL library (`entry`): the raygen kernel, compiled
// as a compute kernel, or a material callable. Both reach every resource
// through the descriptor heaps, as the compute kernel does: the global root
// signature has no parameters.
bool ConvertToMetallib(std::vector<char> const& dxil, std::vector<char>* metallib, std::string* error,
                       const char* entry = "main", IRShaderStage stage = IRShaderStageCompute)
{
    IrConverter const* ir = LoadIrConverter(error);
    if (!ir) return false;
    IRCompiler* compiler = ir->compilerCreate();
    ir->compilerSetEntryPointName(compiler, entry);
    IRRayTracingPipelineConfiguration* rayTracing = nullptr;
    if (stage != IRShaderStageCompute) {
        static IRRootSignature* const root = [&] {
            IRVersionedRootSignatureDescriptor descriptor{};
            descriptor.version = IRRootSignatureVersion_1_1;
            descriptor.desc_1_1.Flags = IRRootSignatureFlags(IRRootSignatureFlagCBVSRVUAVHeapDirectlyIndexed |
                                                             IRRootSignatureFlagSamplerHeapDirectlyIndexed);
            IRError* ignored = nullptr;
            IRRootSignature* created = ir->rootSignatureCreateFromDescriptor(&descriptor, &ignored);
            if (ignored) ir->errorDestroy(ignored);
            return created; // kept for the life of the process
        }();
        if (!root) {
            if (error) *error = "Metal shader converter: no root signature for the ray tracing stages";
            ir->compilerDestroy(compiler);
            return false;
        }
        rayTracing = ir->rayTracingConfigurationCreate();
        ir->rayTracingConfigurationSetMaxRecursiveDepth(rayTracing, 1);
        ir->rayTracingConfigurationSetRayGenerationCompilationMode(rayTracing, IRRayGenerationCompilationKernel);
        ir->rayTracingConfigurationSetIntrinsicMasks(rayTracing, 0, 0, 0, IRIntrinsicMaskCallableShaderAll);
        ir->compilerSetRayTracingConfiguration(compiler, rayTracing);
        ir->compilerSetGlobalRootSignature(compiler, root);
    }
    IRObject* input = ir->objectCreateFromDXIL(reinterpret_cast<const uint8_t*>(dxil.data()), dxil.size(),
                                               IRBytecodeOwnershipNone);
    IRError* irError = nullptr;
    IRObject* output = ir->compilerAllocCompileAndLink(compiler, stage == IRShaderStageCompute ? nullptr : entry,
                                                        input, &irError);
    bool ok = output != nullptr;
    if (!ok && error) {
        const char* payload = irError ? static_cast<const char*>(ir->errorGetPayload(irError)) : nullptr;
        *error = std::format("Metal shader converter failed ({}): {}",
                             irError ? ir->errorGetCode(irError) : 0u, payload ? payload : "no details");
    }
    if (irError) ir->errorDestroy(irError);
    if (ok) {
        IRMetalLibBinary* binary = ir->metalLibBinaryCreate();
        ok = ir->objectGetMetalLibBinary(output, stage, binary);
        if (ok) {
            metallib->resize(ir->metalLibGetBytecodeSize(binary));
            ir->metalLibGetBytecode(binary, reinterpret_cast<uint8_t*>(metallib->data()));
        } else if (error) {
            *error = std::format("Metal shader converter produced no {} library", entry);
        }
        ir->metalLibBinaryDestroy(binary);
        ir->objectDestroy(output);
    }
    ir->objectDestroy(input);
    ir->compilerDestroy(compiler);
    if (rayTracing) ir->rayTracingConfigurationDestroy(rayTracing);
    return ok;
}
#endif // PRISM_HAS_METAL_IRCONVERTER

// A file of the shader cache. Listed, as in the two functions below, so that
// no trim removes what this process uses (cache/store.h).
bool ReadFile(std::filesystem::path const& path, std::vector<char>* bytes)
{
    prism::cache::Use(path);
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    bytes->assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return true;
}

void WriteFileAtomically(std::filesystem::path const& path, const void* data, size_t size)
{
    prism::cache::Use(path);
    const auto staging = prism::cache::TemporaryPath(path);
    {
        std::ofstream file(staging, std::ios::binary);
        file.write(static_cast<const char*>(data), std::streamsize(size));
    }
    std::error_code ignored;
    std::filesystem::rename(staging, path, ignored);
}

// The SPIRV-Cross path compiles its kernel from MSL, and the GPU back end's
// compile of a large kernel takes seconds whenever the system's shader cache
// no longer holds it. A binary archive in the shader cache keeps that compiled
// pipeline. Archives hold code for one GPU and OS: the file name carries both,
// the math mode and Metal's validation, and a pipeline the archive does not
// hold is compiled and archived again. PRISM_METAL_BINARY_ARCHIVE=0 turns the archive off.
bool BinaryArchiveEnabled()
{
    static const bool enabled = [] {
        const char* value = std::getenv("PRISM_METAL_BINARY_ARCHIVE");
        return !(value && std::string_view(value) == "0");
    }();
    return enabled;
}

std::filesystem::path BinaryArchivePath(id<MTLDevice> device, std::filesystem::path const& directory,
                                        std::string const& key, MTLMathMode mathMode)
{
    const std::string target = metal::BinaryArchiveTarget(
        device.name.UTF8String, NSProcessInfo.processInfo.operatingSystemVersionString.UTF8String, int(mathMode),
        NSStringFromClass([device class]).UTF8String, metal::ValidationSettings());
    return directory / std::format("{}-{}.binarchive", key, gpu::SourceDigest(target).substr(0, 16));
}

// The compute pipeline from the archive at `path` when it holds it, else
// compiled (and then archived at `path`). *fromArchive tells which.
id<MTLComputePipelineState> ArchivedComputePipeline(id<MTLDevice> device, MTLComputePipelineDescriptor* descriptor,
                                                    std::filesystem::path const& path, bool* fromArchive,
                                                    NSError** nsError)
{
    *fromArchive = false;
    if (!BinaryArchiveEnabled())
        return [device newComputePipelineStateWithDescriptor:descriptor options:MTLPipelineOptionNone
                                                  reflection:nil error:nsError];
    prism::cache::Use(path);
    NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        MTLBinaryArchiveDescriptor* archiveDescriptor = [MTLBinaryArchiveDescriptor new];
        archiveDescriptor.url = url;
        NSError* archiveError = nil;
        id<MTLBinaryArchive> archive = [device newBinaryArchiveWithDescriptor:archiveDescriptor error:&archiveError];
        if (archive) {
            descriptor.binaryArchives = @[ archive ];
            id<MTLComputePipelineState> state =
                [device newComputePipelineStateWithDescriptor:descriptor
                                                      options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                                   reflection:nil error:&archiveError];
            descriptor.binaryArchives = nil;
            if (state) {
                *fromArchive = true;
                return state;
            }
        }
    }
    id<MTLComputePipelineState> state = [device newComputePipelineStateWithDescriptor:descriptor
                                                                              options:MTLPipelineOptionNone
                                                                           reflection:nil error:nsError];
    if (!state) return nil;
    // Archive the pipeline; a failure here only costs the next run a compile.
    MTLBinaryArchiveDescriptor* archiveDescriptor = [MTLBinaryArchiveDescriptor new];
    NSError* archiveError = nil;
    id<MTLBinaryArchive> archive = [device newBinaryArchiveWithDescriptor:archiveDescriptor error:&archiveError];
    if (archive && [archive addComputePipelineFunctionsWithDescriptor:descriptor error:&archiveError]) {
        const auto staging =
            path.string() + std::format(".{}.{}.tmp", ::getpid(), std::hash<std::thread::id>{}(std::this_thread::get_id()));
        NSURL* stagingUrl = [NSURL fileURLWithPath:[NSString stringWithUTF8String:staging.c_str()]];
        if ([archive serializeToURL:stagingUrl error:&archiveError]) {
            std::filesystem::rename(staging, path, ec);
            if (ec) std::filesystem::remove(staging, ec);
        }
    }
    if (archiveError && Verbose())
        std::cerr << "PrismRT Metal: binary archive not written: " << archiveError.localizedDescription.UTF8String
                  << '\n';
    return state;
}

} // namespace

bool metal::UsesSpirvCrossPath() { return SpirvCrossPath(); }

struct MetalDevice::Impl {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
        std::atomic<bool> dirty{true};
    SceneManager const* boundScene = nullptr;
    // The SceneManager::state the device holds (0: none to update), as on Vulkan.
    uint64_t boundState = 0;
    // The scene that could not be prepared, and why: not tried again until it changes.
    SceneManager const* failedScene = nullptr;
    std::string failedError;
    // The failure was the scene's shaders or pipeline (buildPipeline), not
    // its buffers, textures or acceleration structures.
    bool failedShaders = false;

    // Scene resources.
    std::unique_ptr<GpuSceneData> data;
    uint32_t mdlTextureCount = 1;
    id<MTLComputePipelineState> pipeline = nil;
    // By source digest; pipelinesMutex (PrepareAhead adds to them while the device renders).
    std::mutex pipelinesMutex;
    std::unordered_map<std::string, id<MTLComputePipelineState>> pipelines;
    std::unordered_map<std::string, std::string> failedPipelines; // source digest -> error
    // The generated MDL code `pipeline` was built from, and the kernel features
    // it compiles in (kernel_features.h; the scene's, as on Vulkan).
    std::shared_ptr<const gpu::MdlShaderCode> pipelineCode;
    uint32_t pipelineFeatures = gpu::kAllKernelFeatures;
    // The light AOV variant of `pipeline` (PRISM_LIGHT_AOVS), built for
    // `aovBase` (the pipelineCode it varies); frames with kFrameLightAovs run it.
    id<MTLComputePipelineState> aovPipeline = nil;
    std::atomic<bool> usesAovs{false}; // frames asked for the variant
    std::shared_ptr<const gpu::MdlShaderCode> aovBase;
    uint32_t aovFeatures = 0;
    // Frames will ask for the light AOVs (ExpectLightAovs, or a frame did):
    // buildPipeline then compiles the variant on a thread of its own while it
    // compiles the kernel (DXC and the shader converter use one core per
    // compile), and prepareLightAovs joins the one of its kernel (the variant
    // is then in `pipelines`). Finished ones are joined when the next starts,
    // the rest when the device goes.
    struct AovCompile {
        std::shared_ptr<const gpu::MdlShaderCode> base;
        uint32_t features = 0;
        std::shared_ptr<std::atomic<bool>> done;
        std::thread worker;
    };
    std::atomic<bool> expectAovs{false};
    std::mutex aovCompileMutex;
    std::vector<AovCompile> aovCompiles;
    // The kernel buildPipeline is compiling (aovCompileMutex): a hint that
    // comes during its compile starts the variant at once.
    std::shared_ptr<const gpu::MdlShaderCode> kernelCompiling;
    uint32_t kernelCompilingFeatures = 0;
    void startAovCompile(std::shared_ptr<const gpu::MdlShaderCode> const& base, uint32_t features);
    void joinAovCompiles(std::shared_ptr<const gpu::MdlShaderCode> const* base);

    // The callable layout (header comment): the raygen kernel's pipeline with
    // its material callables linked, their visible function table (one
    // function per program, in the set's program order) and the callable
    // shader table (two identifiers per program, both its function: the
    // raygen kernel calls 2 x program, as on Vulkan). Null for the compute kernel.
    struct CallablePipeline {
        id<MTLComputePipelineState> state = nil;
        id<MTLVisibleFunctionTable> functions = nil;
        id<MTLBuffer> shaderTable = nil;
    };
    std::shared_ptr<const CallablePipeline> callables;    // `pipeline`'s
    std::shared_ptr<const CallablePipeline> aovCallables; // `aovPipeline`'s
    // By the raygen kernel's and the callables' source digests, and the
    // callables' binary functions by their source digest (pipelinesMutex).
    std::unordered_map<std::string, std::shared_ptr<const CallablePipeline>> callablePipelines;
    std::unordered_map<std::string, id<MTLFunction>> binaryFunctions;
    // The raygen kernel's dispatch arguments (IRDispatchRaysArgument) and its
    // empty global root signature (every resource is in the descriptor heaps).
    id<MTLBuffer> dispatchArguments = nil;
    id<MTLBuffer> globalRoot = nil;
    // The edit rule (CallablesByPrograms): the program digests of the first
    // material set with programs this device prepared, and whether a later
    // set differed (structural edits then take callables).
    std::vector<std::string> firstPrograms;
    std::atomic<bool> programSetEdited{false};
    // The scene's MDL code in the layout it takes: the per-program code of
    // its program set (the callable layout) or the compute kernel's. `track`
    // notes the program set for the edit rule (the scene being prepared).
    std::shared_ptr<const gpu::MdlShaderCode> layoutCode(std::vector<Material const*> const& materials, bool track,
                                                         std::string* reason);
    // The pipeline of `code`'s layout (per-program code: callables), with the
    // light AOVs its PRISM_LIGHT_AOVS variant; `calls` null for the compute kernel.
    bool compileLayout(gpu::MdlShaderCode const& code, uint32_t features, bool lightAovs,
                       id<MTLComputePipelineState>* state, std::shared_ptr<const CallablePipeline>* calls,
                       std::string* error);
#if PRISM_HAS_METAL_IRCONVERTER
    bool compileCallables(gpu::MdlShaderCode const& code, uint32_t features, bool lightAovs,
                          std::shared_ptr<const CallablePipeline>* result, std::string* error);
#endif
    // The callable layout on the SPIRV-Cross path: the compute kernel calling
    // the programs as visible functions (metal_spirv/material_function.hlsl).
    bool compileSpirvCrossCallables(gpu::MdlShaderCode const& code, uint32_t features, bool lightAovs,
                                    std::shared_ptr<const CallablePipeline>* result, std::string* error);
    id<MTLBuffer> buffers[kSlotCount] = {};
    std::vector<id<MTLTexture>> images;
    // Uploaded images by prepared resource, reused across scene rebuilds.
    struct CachedImage {
        std::weak_ptr<const prism::TextureResource> resource;
        id<MTLTexture> texture = nil;
        bool floatPrecision = false;
        uint32_t level = 0;   // the image's finest level the texture holds
        bool sixteen = false; // prism:materials:gpuTexturePrecision 16
        gpu_texture::Component component = gpu_texture::Component::Unorm8;
    };
    std::unordered_map<const prism::TextureResource*, CachedImage> imageCache;
    // Writes the GPU copies of textures uploaded without one, one texture at
    // a time on a background task, after their upload: the render does not
    // wait for them, and the next load reads them.
    void writeCopies(std::vector<std::shared_ptr<const prism::TextureResource>> resources,
                     std::shared_ptr<prism::TextureService> service, bool sixteen);
    tbb::task_group copyWriter;
    std::atomic<bool> stopCopyWriter{false};
    size_t reportedReducedImages = 0;
    size_t reportedCappedImages = 0;
    // The device's view (GpuRenderDevice::m_textureView), which uploadImages serves.
    TextureView* view = nullptr;
    mutable std::mutex streamingMutex;
    TextureStreamingStats streaming; // under streamingMutex
    std::vector<id<MTLAccelerationStructure>> primitiveStructures;
    std::vector<uint32_t> structureOfPrototype; // prototype -> primitiveStructures index
    // Per primitive structure: the prototype key it was built for, and whether
    // a blurring render refits it (its geometry then moves, so it is not kept
    // for another scene).
    std::vector<gpu::PrototypeKey> primitiveKeys;
    std::vector<bool> primitiveRefits;
    // The last build's primitive structures kept and built.
    uint32_t keptStructures = 0, builtStructures = 0;
    // Their sums over the scene builds (AccelerationStats), read from other threads.
    std::atomic<uint64_t> totalKeptStructures{0}, totalBuiltStructures{0};
    std::shared_ptr<const GpuSceneData::EnvironmentTables> uploadedEnvironmentTables;
    // What a lighting-only edit compares to keep buffers and the instance
    // structure, as on Vulkan; invalid once a blurring render writes them.
    // The instance records are compared with their buffer itself.
    // topLevelMirrored: the instance structure holds `data`'s instances.
    std::array<std::vector<uint8_t>, kSlotCount> uploadedBytes;
    std::shared_ptr<const gpu::MdlShaderCode> uploadedMaterialCode;
    bool buffersMirrored = false, topLevelMirrored = false;
    // The last build kept its instance structure; the scene buffers it
    // uploaded, uploaded for lighting (the lights, the domes and their
    // tables), the tables among those, and kept.
    bool keptTopLevel = false;
    uint64_t uploadedBuffers = 0, lightingUploads = 0, tableUploads = 0, keptBuffers = 0;
    std::atomic<uint64_t> totalTopLevelBuilt{0}, totalTopLevelKept{0}, totalGeometryUploads{0},
        totalBufferUploads{0}, totalLightingUploads{0}, totalBuffersKept{0}, totalEnvironmentTableUploads{0},
        totalScenePreparations{0}, totalInstanceMoves{0};
    id<MTLAccelerationStructure> instanceStructure = nil;
    id<MTLBuffer> accelerationHeader = nil;
    id<MTLBuffer> resourceHeap = nil;
    id<MTLBuffer> samplerHeap = nil;
    std::vector<id<MTLSamplerState>> samplers;
    // The SPIRV-Cross path's argument buffer (SpirvCrossPath()), in place of the heaps.
    id<MTLBuffer> argumentBuffer = nil;
    size_t argumentEntries = 0; // the entries the last preparation wrote
    NSMutableArray<id<MTLResource>>* readResources = nil;
    double lastBuildSeconds = 0.0;

    bool ensureScene(SceneManager& scene, std::string* error);
    // ensureScene's whole preparation; like moveInstances it may throw.
    bool prepareScene(SceneManager& scene, std::string* error);
    // Marks the scene as failed until an edit, which prepares it again in full
    // (the failed step may have replaced its buffers and structures). False.
    bool failScene(SceneManager& scene, std::string const& reason, std::string* error);
    // ensureScene's update of the scene it holds when only some instances
    // moved (SceneManager::moves): their records and the instance structure.
    // False when it does not apply or failed: the scene is then prepared whole.
    bool moveInstances(SceneManager& scene);
    // `keep`: the material buffers uploaded last are still bound (the same
    // material code keeps them).
    bool buildPipeline(std::string* error, bool keep = false);
    // The kernel for `code` (with the light AOVs: its PRISM_LIGHT_AOVS variant).
    // compileKernel's SPIRV-Cross path: `source` is the assembled kernel, `key` its cache key.
    bool compileSpirvCrossKernel(std::string const& source, std::string const& key, uint32_t programCount,
                                 bool lightAovs, id<MTLLibrary>* library, bool* fromCache, std::string* error);
    bool compileKernel(gpu::MdlShaderCode const& code, uint32_t features, bool lightAovs,
                       id<MTLComputePipelineState>* result, std::string* error);
    // The library of the SPIRV-Cross path's `msl`. `exact`: in the safe math
    // mode whatever the setting, with the precise functions (a correctly
    // rounded square root) in place of the default fast ones.
    id<MTLLibrary> compileMsl(std::vector<char> const& msl, bool exact, std::string* error);
    bool prepareLightAovs(std::string* error);
    // `mirrored`: the buffers uploaded last are still bound (the slots of
    // the same bytes keep them).
    void uploadBuffers(bool keepGeometry, bool mirrored);
    // Uploads the levels of each image that the scene and the device's view need
    // (gpu::ChooseTextureLevels), in place of others it holds. `prepared`: for the
    // scene on the device as it is, whose images stay when nothing changes.
    bool uploadImages(SceneManager& scene, bool prepared, std::string* error);
    // One load of them within `budget` bytes; `planned`: the bytes it chose.
    gpu::TextureLoad loadImages(SceneManager& scene, bool prepared, uint64_t budget, uint64_t* planned,
                                std::string* error);
    gpu::TextureBudgetLimit textureLimit;
    // With `motionMode` (a blurring render, motion.overlay set) the deforming
    // prototypes' structures and the instance structure allow refits, and
    // keep what their refits need (motion). `sameInstances`: the instance
    // structure was built from the same instances (SameTopLevel, or none moved).
    bool buildAccelerationStructures(bool keepPrimitives, std::string* error, bool motionMode = false,
                                     bool sameInstances = false);

    // Motion blur (docs/motion_blur.md), as on Vulkan: a blurring render binds
    // the motion overlay's light data in place of the static scene's, and
    // before each pass writes the instant's entries into the shared buffers
    // (instances, deformed vertices, moving lights; GpuMotion::at) and refits
    // the deforming primitive structures and the instance structure (rebuilt
    // every kTopLevelRebuild refits). Motion blur off binds the static scene
    // again.
    struct Motion {
        std::unique_ptr<gpu::GpuMotion> overlay;
        bool bound = false;   // the slots and structures hold the overlay
        double time = 0.0;    // the instant they hold
        bool placed = false;  // `time` is valid
        uint32_t refits = 0;  // instance structure refits since its last build
        id<MTLBuffer> instances = nil; // the instance descriptors
        MTLInstanceAccelerationStructureDescriptor* top = nil;
        NSUInteger topScratchOffset = 0;
        struct Refit {
            uint32_t structure = 0;
            MTLPrimitiveAccelerationStructureDescriptor* descriptor = nil;
            id<MTLBuffer> boxes = nil; // a sphere prototype's bounding boxes
            NSUInteger scratchOffset = 0;
        };
        std::unordered_map<uint32_t, Refit> refitOfPrototype;
        id<MTLBuffer> scratch = nil;
    } motion;
    static constexpr uint32_t kTopLevelRebuild = 16;
    bool setInstant(SceneManager& scene, std::shared_ptr<const prism::motion::Layer> const& layer, double time,
                    std::string* error);
    void releaseMotion();
    void writeHeap();
    id<MTLBuffer> buffer(const void* bytes, size_t size, const char* step = "cannot allocate the scene's buffers");
    void setBuffer(int slot, id<MTLBuffer> buffer);
    // Resizes a per-render buffer slot to at least `size` bytes.
    id<MTLBuffer> renderBuffer(int slot, size_t size);
    // `stop`: ends a dispatch cut into several command buffers between them (false, no error).
    bool dispatch(GpuFrame const& frame, uint32_t threads, double* gpuSeconds, std::string* error,
                  std::function<bool()> const& stop);

    // Volumes (gpu_volumes.h), as on Vulkan: the buffer of the scene's grids,
    // tables and records, its layout, its entry in the shader converter's descriptor
    // heap (after the images), and the thread ranges of the dispatches.
    id<MTLBuffer> volumeBuffer = nil;
    gpu::VolumeLayout volumeLayout;
    uint32_t volumeHeapEntry = 0;
    gpu::VolumeRanges volumeRanges;
    GpuFrame volumeView{}; // the view volumeRanges was measured with
    // The threads [first, end) of a dispatch that one command buffer runs.
    struct ThreadRange {
        uint32_t first = 0, end = 0;
    };
    // The scene has volumes and its kernels the code for them.
    bool rendersVolumes() const { return volumeBuffer && data && data->volumes; }
    // Uploads the scene's volumes (nothing when their grids are held already,
    // but the records).
    bool uploadVolumes(std::string* error);
    void releaseVolumes();
    bool dispatchVolumes(GpuFrame const& frame, uint32_t threads, double* gpuSeconds, std::string* error,
                         std::function<bool()> const& stop);
    // Runs the kernel in one command buffer and waits for it. `range`: only
    // those threads (scenes with volumes).
    bool run(GpuFrame const& work, uint32_t threads, double* gpuSeconds, std::string* error,
             ThreadRange const* range = nullptr);

    // A command buffer failed in a way that loses the device (a watchdog
    // timeout, revoked access, a removed GPU: metal::LosesDevice), or a
    // denoise on it did: nothing is submitted again, so a later scene is not
    // converted and built only to fail; scenes render on the CPU (RendersOnCpu).
    std::atomic<bool> lost{false};
    // Marks the device lost, saying once what that likely means.
    void markLost(std::string const& cause);
    // The error of `commands`, which did not complete
    // (metal::CommandBufferError); marks the device lost when it is.
    std::string commandError(id<MTLCommandBuffer> commands);
    // The memory free for new allocations: the device's recommended working
    // set less what this process holds on it (gpu::FreeDeviceMemory).
    uint64_t freeDeviceMemory() const;

#if PRISM_HAS_METAL_OIDN
    // The denoiser (OIDN's Metal device), created at its first use, which
    // logs once which denoiser the device uses.
    std::mutex denoiserMutex;
    bool denoiserTried = false;
    std::string denoiseUnavailable;
    std::shared_ptr<MetalDenoiser> denoiser;
    std::shared_ptr<MetalDenoiser> gpuDenoiser();
#endif
    // The filtered preview's filter (metal_preview_filter.h), set up in the
    // background from its first use: null when it cannot run, which is logged
    // once, and without `wait` until it is ready.
    std::mutex previewFilterMutex;
    std::future<void> previewFilterSetup;
    std::unique_ptr<metal::MetalPreviewFilter> previewFilter; // read once previewFilterSetup is ready
    std::atomic<bool> previewFilterFailed{false}; // a filter failed, which is logged once
    metal::MetalPreviewFilter* gpuPreviewFilter(bool wait);
    void setUpPreviewFilter();
    // The pipeline of a preview shader: the filter's, or the card previews'.
    id<MTLComputePipelineState> compilePreviewShader(std::string source, std::string* error);
    metal::PreviewFilterDevice previewShaderDevice(id<MTLComputePipelineState> shaderPipeline);
    // Previews that stay on the card (metal_card_preview.h), set up in the
    // background from the first one asked for; false with the reason.
    std::future<void> cardPreviewSetup;
    std::unique_ptr<metal::MetalCardPreview> cardPreview; // read once cardPreviewSetup is ready
    std::string cardPreviewError;                         // of the setup, as cardPreview
    std::string cardPreviewUnavailable;                   // render thread
    void freeCardPreviews(); // the memory of those that no viewport holds
    bool beginCardPreview(PreviewRequest const& request, std::string* error);
    bool finishCardPreview(PreviewRequest const& request, std::string* error);
    ~Impl();
};

namespace {

std::string DeviceLostError() { return "the Metal device was lost earlier (device lost) and is not used again"; }

std::string DeviceLostAdvice(std::string const& cause)
{
    return "the GPU device was lost (" + cause + "). The likely causes: the GPU ran out of memory, or a command "
           "buffer ran past the GPU's watchdog timeout. The device is not used again: scenes render on the CPU, "
           "or fail if the Metal device was requested. To keep the GPU, lower the texture budget "
           "(--gpu-texture-budget-mib), close other programs that use the GPU, or render with --device cpu";
}

// A short reason for a scene the GPU cannot render, for the host's status line.
std::string FallbackSummary(std::string const& error)
{
    if (error.find("device lost") != std::string::npos) return "GPU device lost";
    if (error.find("out of device memory") != std::string::npos) return "out of GPU memory";
    if (error.starts_with("DXC failed") || error.starts_with("cannot run")) return "kernel compile failed";
    if (error.starts_with("too many lights")) return "too many lights for the GPU";
    std::string summary = error.substr(0, error.find_first_of("\r\n"));
    if (summary.size() > 60) summary = summary.substr(0, 57) + "...";
    return summary;
}

} // namespace

void MetalDevice::Impl::markLost(std::string const& cause)
{
    if (!lost.exchange(true)) std::cerr << "PrismRT Metal: " << DeviceLostAdvice(cause) << '\n';
}

std::string MetalDevice::Impl::commandError(id<MTLCommandBuffer> commands)
{
    if (metal::LosesDevice(commands.error)) markLost(metal::CommandBufferErrorName(commands.error.code));
    return metal::CommandBufferError(commands);
}

uint64_t MetalDevice::Impl::freeDeviceMemory() const
{
    return gpu::FreeDeviceMemory(device.recommendedMaxWorkingSetSize, device.currentAllocatedSize);
}

#if PRISM_HAS_METAL_OIDN
std::shared_ptr<MetalDenoiser> MetalDevice::Impl::gpuDenoiser()
{
    std::lock_guard lock(denoiserMutex);
    if (!denoiserTried) {
        denoiserTried = true;
        if (!MetalGpuDenoiserWanted()) {
            denoiseUnavailable = "PRISM_GPU_DENOISER=cpu";
        } else {
            const auto start = Clock::now();
            denoiser = MetalDenoiser::Create(device, queue, &denoiseUnavailable);
            if (denoiser && Verbose())
                std::cerr << std::format("PrismRT Metal: OIDN's Metal device set up in {:.1f} ms\n",
                                         SecondsSince(start) * 1e3);
        }
        if (denoiser)
            std::cerr << "PrismRT Metal: denoising on the GPU with " << denoiser->Name() << '\n';
        else
            std::cerr << "PrismRT Metal: denoising with OIDN's CPU device on host copies (" << denoiseUnavailable
                      << ")\n";
    }
    return denoiser;
}
#endif

MetalDevice::Impl::~Impl()
{
    // A copy being written finishes (its file is published whole or not at
    // all); the rest are left for a later run.
    stopCopyWriter = true;
    copyWriter.wait();
    joinAovCompiles(nullptr);
    if (previewFilterSetup.valid()) previewFilterSetup.wait();
    if (cardPreviewSetup.valid()) cardPreviewSetup.wait();
#if PRISM_HAS_METAL_OIDN
    // A frontend may still hold the denoiser (the delegate's denoise jobs):
    // its Metal and OIDN objects go now, later calls use the CPU device.
    if (denoiser) denoiser->Shutdown();
#endif
}

// Metal returns nil for an allocation it cannot make: these throw OutOfMemory
// instead. A buffer over the device's largest length is not asked for (the
// API validation ends the process).
static id<MTLBuffer> NewBuffer(id<MTLDevice> device, NSUInteger length, MTLResourceOptions options, const char* step)
{
    id<MTLBuffer> result = nil;
    if (length <= device.maxBufferLength && !gpu::SimulateAllocationFailure())
        result = [device newBufferWithLength:length options:options];
    if (!result) throw prism::Error(prism::ErrorCode::OutOfMemory, gpu::AllocationError(step, length));
    return result;
}

static id<MTLAccelerationStructure> NewStructure(id<MTLDevice> device, NSUInteger size)
{
    id<MTLAccelerationStructure> result = nil;
    if (!gpu::SimulateAllocationFailure()) result = [device newAccelerationStructureWithSize:size];
    if (!result)
        throw prism::Error(prism::ErrorCode::OutOfMemory,
                           gpu::AllocationError("cannot allocate acceleration structure memory", size));
    return result;
}

static id<MTLVisibleFunctionTable> NewFunctionTable(id<MTLComputePipelineState> state, size_t functions)
{
    MTLVisibleFunctionTableDescriptor* descriptor = [MTLVisibleFunctionTableDescriptor visibleFunctionTableDescriptor];
    descriptor.functionCount = std::max<NSUInteger>(1, functions);
    id<MTLVisibleFunctionTable> result = nil;
    if (!gpu::SimulateAllocationFailure()) result = [state newVisibleFunctionTableWithDescriptor:descriptor];
    if (!result)
        throw prism::Error(prism::ErrorCode::OutOfMemory,
                           gpu::AllocationError("cannot allocate the visible function table", 0));
    return result;
}

id<MTLBuffer> MetalDevice::Impl::buffer(const void* bytes, size_t size, const char* step)
{
    const size_t length = std::max<size_t>(16, (size + 15) & ~size_t(15));
    const bool copies = bytes && size;
    // Past the recommended working set Metal pages instead of failing: data
    // over the free memory is refused before it is copied.
    if (copies && length > freeDeviceMemory())
        throw prism::Error(prism::ErrorCode::OutOfMemory, gpu::AllocationError(step, length));
    id<MTLBuffer> result = NewBuffer(device, length, MTLResourceStorageModeShared, step);
    if (copies) std::memcpy(result.contents, bytes, size);
    return result;
}

void MetalDevice::Impl::setBuffer(int slot, id<MTLBuffer> value) { buffers[slot] = value; }

id<MTLBuffer> MetalDevice::Impl::renderBuffer(int slot, size_t size)
{
    if (!buffers[slot] || buffers[slot].length < size) {
        // When the allocation throws, the slot keeps its buffer.
        setBuffer(slot, buffer(nullptr, size, "cannot allocate a render buffer"));
        writeHeap();
    }
    return buffers[slot];
}

template <class T>
static size_t Bytes(std::vector<T> const& v) { return v.size() * sizeof(T); }

// Whether `d` has the instance structure of these instances (over the same
// primitive structures): equal transforms, prototypes, opacity, culling and
// shadow catchers.
static bool SameTopLevel(std::vector<GpuInstance> const& instances,
                         std::vector<std::array<float, 12>> const& transforms, GpuSceneData const& d)
{
    constexpr uint32_t flags = kInstanceOpaque | kInstanceCullBackFaces | kInstanceShadowCatcher;
    return instances.size() == d.instances.size() && transforms.size() == d.instanceTransforms.size() &&
        (transforms.empty() || std::memcmp(transforms.data(), d.instanceTransforms.data(), Bytes(transforms)) == 0) &&
        std::equal(instances.begin(), instances.end(), d.instances.begin(),
                   [](GpuInstance const& x, GpuInstance const& y) {
                       return x.info.x == y.info.x && ((x.info.y ^ y.info.y) & flags) == 0u;
                   });
}

void MetalDevice::Impl::uploadBuffers(bool keepGeometry, bool mirrored)
{
    GpuSceneData const& d = *data;
    uploadedBuffers = lightingUploads = tableUploads = keptBuffers = 0;
    // The geometry slots are kept by SameGeometry and the tables by identity;
    // the others by their bytes, which are what the kernel reads.
    auto upload = [&](int slot, const void* bytes, size_t size, bool lighting) {
        std::vector<uint8_t>& kept = uploadedBytes[slot];
        if (mirrored && buffers[slot] && kept.size() == size &&
            (size == 0 || std::memcmp(kept.data(), bytes, size) == 0)) {
            ++keptBuffers;
            return;
        }
        setBuffer(slot, buffer(bytes, size));
        kept.assign(static_cast<const uint8_t*>(bytes), static_cast<const uint8_t*>(bytes) + size);
        ++(lighting ? lightingUploads : uploadedBuffers);
    };
    if (!keepGeometry) {
        setBuffer(kSlotPositions, buffer(d.positions.data(), Bytes(d.positions)));
        setBuffer(kSlotNormals, buffer(d.normals.data(), Bytes(d.normals)));
        setBuffer(kSlotTexcoords, buffer(d.texcoords.data(), Bytes(d.texcoords)));
        setBuffer(kSlotTangents, buffer(d.tangents.data(), Bytes(d.tangents)));
        setBuffer(kSlotIndices, buffer(d.indices.data(), Bytes(d.indices)));
        setBuffer(kSlotPrototypes, buffer(d.prototypes.data(), Bytes(d.prototypes)));
        setBuffer(kSlotSpheres, buffer(d.spheres.data(), Bytes(d.spheres)));
        uploadedBuffers += 7;
    }
    // The instance records, against the buffer in shared storage. Preparations
    // and dispatches run one at a time (m_renderMutex) and a dispatch returns
    // once its command buffer completed, so the GPU does not use it here.
    {
        const size_t size = Bytes(d.instances);
        id<MTLBuffer> bound = buffers[kSlotInstances];
        if (mirrored && bound && bound.length == std::max<size_t>(16, size) &&
            (size == 0 || std::memcmp(bound.contents, d.instances.data(), size) == 0)) {
            ++keptBuffers;
        } else {
            setBuffer(kSlotInstances, buffer(d.instances.data(), size));
            ++uploadedBuffers;
        }
    }
    upload(kSlotPrimitiveMaterials, d.primitiveMaterials.data(), Bytes(d.primitiveMaterials), false);
    upload(kSlotMaterials, d.materials.data(), Bytes(d.materials), false);
    upload(kSlotLegacyTextures, d.legacyTextures.data(), Bytes(d.legacyTextures), false);
    upload(kSlotEnvironment, d.environments.data(), Bytes(d.environments), true);
    upload(kSlotLights, d.lights.data(), Bytes(d.lights), true);
    upload(kSlotLightAlias, d.lightAlias.data(), Bytes(d.lightAlias), true);
    upload(kSlotPrimvarValues, d.primvarValues.data(), Bytes(d.primvarValues), false);
    upload(kSlotPrimvarDirectory, d.primvars.data(), Bytes(d.primvars), false);
    if (!d.environmentTables || d.environmentTables != uploadedEnvironmentTables) {
        static const GpuSceneData::EnvironmentTables none;
        auto const& tables = d.environmentTables ? *d.environmentTables : none;
        setBuffer(kSlotEnvTexelPdf, buffer(tables.texelPdf.data(), Bytes(tables.texelPdf)));
        setBuffer(kSlotEnvRowStart, buffer(tables.rowStart.data(), Bytes(tables.rowStart)));
        setBuffer(kSlotEnvColumnStart, buffer(tables.columnStart.data(), Bytes(tables.columnStart)));
        uploadedEnvironmentTables = d.environmentTables;
        lightingUploads += 3;
        tableUploads += 3;
    } else {
        keptBuffers += 3;
    }
    upload(kSlotMdlTextures, d.mdlTextures.data(), Bytes(d.mdlTextures), false);
    upload(kSlotMdlTiles, d.mdlTiles.data(), Bytes(d.mdlTiles), false);
    upload(kSlotBsdfData, d.bsdfData.data(), Bytes(d.bsdfData), false);
    if (!buffers[kSlotFrame]) setBuffer(kSlotFrame, buffer(nullptr, sizeof(GpuFrame)));
    for (int slot : {kSlotPixels, kSlotRng, kSlotOutput, kSlotAccumulation})
        if (!buffers[slot]) setBuffer(slot, buffer(nullptr, 16));
}

// Uploads (or reuses) one image: values that are exactly k/255 (8-bit
// data) are stored losslessly in 8 bits, colours that are sRGB codes
// (gpu_texture::Component::Srgb8) as those codes in the sRGB format, other
// material images as half floats and the environment as floats. Three channels
// are padded with a zero alpha, matching lookups of absent channels. With sixteen
// (prism:materials:gpuTexturePrecision 16) the k/255 images that have mip
// levels are stored in 16-bit UNORM instead: their level 0 stays exact, and
// the filtered levels keep the filtered values (8 bits would round them to
// k/255). Every Metal GPU with ray tracing filters 16-bit UNORM.
// The levels below 0 are gpu_texture::BuildMipChain's, the CPU's prepared
// levels as Vulkan uploads them: generateMipmapsForTexture filters each level
// from the previous one rounded to the storage format, with the driver's own
// filter, so filters that read the coarser levels (the reference texture
// filter) would differ from the CPU there. PRISM_GPU_TEXTURE_BLIT_MIPS=1
// generates them with the blit as before (diagnostics).
static bool BlitMips()
{
    static const bool blits = [] {
        const char* value = std::getenv("PRISM_GPU_TEXTURE_BLIT_MIPS");
        return value && *value == '1';
    }();
    return blits;
}

// PRISM_GPU_TEXTURE_COPIES=0 uploads from the float .tx.exr files instead
// of the GPU copies (as on Vulkan).
static bool CopiesEnabled()
{
    static const bool enabled = [] {
        const char* value = std::getenv("PRISM_GPU_TEXTURE_COPIES");
        return !value || std::string_view(value) != "0";
    }();
    return enabled;
}

static MTLPixelFormat PixelFormat(gpu_texture::Component component, int stored)
{
    switch (component) {
    case gpu_texture::Component::Unorm8:
        return stored == 1 ? MTLPixelFormatR8Unorm : stored == 2 ? MTLPixelFormatRG8Unorm : MTLPixelFormatRGBA8Unorm;
    case gpu_texture::Component::Srgb8: // three or four channels
        return MTLPixelFormatRGBA8Unorm_sRGB;
    case gpu_texture::Component::Unorm16:
        return stored == 1 ? MTLPixelFormatR16Unorm : stored == 2 ? MTLPixelFormatRG16Unorm : MTLPixelFormatRGBA16Unorm;
    case gpu_texture::Component::Float16:
        return stored == 1 ? MTLPixelFormatR16Float : stored == 2 ? MTLPixelFormatRG16Float : MTLPixelFormatRGBA16Float;
    default:
        return stored == 1 ? MTLPixelFormatR32Float : stored == 2 ? MTLPixelFormatRG32Float : MTLPixelFormatRGBA32Float;
    }
}

// The component of a texture PixelFormat made.
static gpu_texture::Component ComponentOf(MTLPixelFormat format)
{
    for (auto component : {gpu_texture::Component::Unorm8, gpu_texture::Component::Srgb8,
                           gpu_texture::Component::Unorm16, gpu_texture::Component::Float16})
        for (int stored : {1, 2, 4})
            if (PixelFormat(component, stored) == format) return component;
    return gpu_texture::Component::Float32;
}

static id<MTLTexture> NewTexture(id<MTLDevice> device, gpu_texture::Component component, int width, int height,
                                 int stored, int levels)
{
    MTLTextureDescriptor* descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:PixelFormat(component, stored)
        width:NSUInteger(width) height:NSUInteger(height) mipmapped:YES];
    descriptor.mipmapLevelCount = NSUInteger(levels);
    descriptor.usage = MTLTextureUsageShaderRead;
    descriptor.storageMode = MTLStorageModeShared;
    if (gpu::SimulateAllocationFailure()) return nil;
    return [device newTextureWithDescriptor:descriptor];
}

static gpu_texture::Component StorageOf(bool quantized, float peak, bool floatPrecision, bool sixteen, bool mips)
{
    if (floatPrecision) return gpu_texture::Component::Float32;
    if (quantized) return sixteen && mips ? gpu_texture::Component::Unorm16 : gpu_texture::Component::Unorm8;
    return peak < 60000.0f ? gpu_texture::Component::Float16 : gpu_texture::Component::Float32;
}

// The storage of a GPU copy's texels, as on Vulkan: integer copies keep
// their precision (16-bit sources stay 16-bit UNORM, exact, where their
// float texels would be rounded to half, and sRGB codes stay codes); half and
// float copies follow the rule above from the k/255 test of their texels
// (gpu_texture::kQuantized8) and their peak.
static gpu_texture::Component CopyStorage(gpu_texture::Header const& h, bool floatPrecision, bool sixteen)
{
    const bool mips = h.width > 1 || h.height > 1;
    switch (h.component) {
    case gpu_texture::Component::Unorm8:
    case gpu_texture::Component::Unorm16:
    case gpu_texture::Component::Srgb8:
        return floatPrecision ? gpu_texture::Component::Float32 : h.component;
    default:
        return StorageOf((h.flags & gpu_texture::kQuantized8) != 0, h.peak, floatPrecision, sixteen, mips);
    }
}

// Uploads `count` levels from `first` on; `chain`: their texels, level `first` at its start.
static void UploadLevels(id<MTLTexture> texture, gpu_texture::Header const& h, uint32_t first, uint32_t count,
                         uint8_t const* chain)
{
    const size_t componentBytes = gpu_texture::ComponentBytes(h.component);
    const size_t channels = h.channels, stored = channels == 3 ? 4 : channels;
    std::vector<uint8_t> padded;
    for (uint32_t l = first; l < first + count; ++l) {
        gpu_texture::Level const& level = h.levels[l];
        uint8_t const* texels = chain + (level.offset - h.levels[first].offset);
        if (stored != channels) {
            // Three channels padded with a zero fourth.
            const size_t texelCount = size_t(level.width) * level.height, in = channels * componentBytes,
                         out = stored * componentBytes;
            padded.assign(texelCount * out, 0);
            for (size_t p = 0; p < texelCount; ++p) std::memcpy(padded.data() + p * out, texels + p * in, in);
            texels = padded.data();
        }
        [texture replaceRegion:MTLRegionMake2D(0, 0, level.width, level.height) mipmapLevel:l - first
                     withBytes:texels bytesPerRow:NSUInteger(level.width) * stored * componentBytes];
    }
}

// Uploads float texels (level 0 of the image) in the storage the rule above
// picks, with gpu_texture::BuildMipChain's levels from `first` on: the levels of
// a texture that is not loaded whole are those of the whole one. `srgbCodes`:
// the texels are decoded sRGB codes and are stored as codes again.
static id<MTLTexture> UploadPixels(id<MTLDevice> device, std::vector<float> const& pixels, int width, int height,
                                   int channels, bool floatPrecision, uint32_t first, bool sixteen,
                                   bool alphaWeighted, bool srgbCodes)
{
    bool quantized = !floatPrecision;
    float peak = 0.0f;
    for (float v : pixels) {
        if (quantized) {
            const float k = v * 255.0f;
            if (!(v >= 0.0f && v <= 1.0f) || std::abs(k - std::round(k)) > 1e-3f) quantized = false;
        }
        if (std::isfinite(v)) peak = std::max(peak, std::abs(v));
    }
    const int stored = channels == 3 ? 4 : channels;
    const uint32_t levels = gpu_texture::FullChainLevels(uint32_t(width), uint32_t(height));
    const gpu_texture::Component component = srgbCodes ? gpu_texture::Component::Srgb8
        : StorageOf(quantized, peak, floatPrecision, sixteen, levels > 1);
    const int componentBytes = int(gpu_texture::ComponentBytes(component));
    const gpu_texture::Header header =
        gpu_texture::MakeHeader(uint32_t(width), uint32_t(height), uint32_t(stored), component, 0, 0.0f, 0);
    first = std::min(first, levels - 1);
    id<MTLTexture> texture = NewTexture(device, component, int(header.levels[first].width),
                                        int(header.levels[first].height), stored, int(levels - first));
    if (!texture) return nil;
    std::vector<uint8_t> staging(size_t(width) * height * stored * componentBytes);
    for (size_t p = 0; p < size_t(width) * height; ++p) {
        for (int c = 0; c < stored; ++c) {
            const float v = c < channels ? pixels[p * channels + c] : 0.0f;
            uint8_t* out = staging.data() + (p * stored + c) * componentBytes;
            if (component == gpu_texture::Component::Srgb8 && c < 3) *out = gpu_texture::LinearToSrgb8(v);
            else if (component == gpu_texture::Component::Unorm8 || component == gpu_texture::Component::Srgb8)
                *out = uint8_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
            else if (component == gpu_texture::Component::Unorm16) {
                const uint16_t u = uint16_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 65535.0f));
                std::memcpy(out, &u, 2);
            }
            else if (component == gpu_texture::Component::Float16) { _Float16 h = _Float16(v); std::memcpy(out, &h, 2); }
            else std::memcpy(out, &v, 4);
        }
    }
    // The blit filters the levels below the texture's first itself.
    const uint32_t count = BlitMips() ? 1 : levels - first;
    if (first == 0 && count == 1) {
        UploadLevels(texture, header, 0, 1, staging.data());
        return texture;
    }
    const std::vector<uint8_t> chain =
        gpu_texture::BuildMipChain(staging.data(), uint32_t(width), uint32_t(height), uint32_t(stored), component,
                                   alphaWeighted);
    UploadLevels(texture, header, first, count, chain.data() + header.levels[first].offset);
    return texture;
}

// Uploads an image's levels from `first` on from its GPU copy (gpu_file.h),
// without decoding the float .tx.exr: the copy's stored levels when the image
// keeps the copy's storage (the chain is BuildMipChain's, as UploadPixels
// builds it), else through UploadPixels. Nil when the copy cannot be read.
static id<MTLTexture> UploadCopy(id<MTLDevice> device, std::filesystem::path const& path,
                                 gpu_texture::Header const& h, bool floatPrecision, uint32_t first, bool sixteen)
{
    const int channels = int(h.channels), stored = channels == 3 ? 4 : channels;
    const gpu_texture::Component component = CopyStorage(h, floatPrecision, sixteen);
    const uint32_t levels = gpu_texture::FullChainLevels(h.width, h.height);
    first = std::min(first, levels - 1);
    const bool copied = component == h.component && h.levelCount == levels && (levels == 1 || !BlitMips());
    const uint32_t begin = copied ? first : 0, count = copied ? levels - first : 1;
    std::string reason;
    std::unique_ptr<uint8_t[]> texels(new (std::nothrow) uint8_t[size_t(gpu_texture::LevelRangeBytes(h, begin, count))]);
    if (!texels || !gpu_texture::ReadLevels(path, h, begin, count, texels.get(), &reason)) return nil;
    if (copied) {
        id<MTLTexture> texture = NewTexture(device, component, int(h.levels[first].width), int(h.levels[first].height),
                                            stored, int(count));
        if (texture) UploadLevels(texture, h, first, count, texels.get());
        return texture;
    }
    // Through float, as the .tx.exr holds the texels.
    std::vector<float> pixels(size_t(h.width) * h.height * channels);
    if (h.component == gpu_texture::Component::Srgb8) {
        gpu_texture::DecodeSrgb8(texels.get(), size_t(h.width) * h.height, h.channels, pixels.data());
    } else {
        OIIO::TypeDesc type = OIIO::TypeDesc::FLOAT;
        switch (h.component) {
        case gpu_texture::Component::Unorm8: type = OIIO::TypeDesc::UINT8; break;
        case gpu_texture::Component::Unorm16: type = OIIO::TypeDesc::UINT16; break;
        case gpu_texture::Component::Float16: type = OIIO::TypeDesc::HALF; break;
        default: break;
        }
        if (!OIIO::convert_pixel_values(type, texels.get(), OIIO::TypeDesc::FLOAT, pixels.data(), int(pixels.size())))
            return nil;
    }
    texels.reset();
    return UploadPixels(device, pixels, int(h.width), int(h.height), channels, floatPrecision, first, sixteen,
                        h.flags & gpu_texture::kAlphaWeighted, component == gpu_texture::Component::Srgb8);
}

// Where an image's texels come from and how its texture stores them.
struct ImageSource {
    std::filesystem::path copy;     // the GPU copy; empty: the float .tx.exr
    gpu_texture::Header header{};   // of `copy`
    bool srgbCodes = false;         // without a copy: the texels are sRGB codes
    // The texture's; without a copy an estimate, as what the texels need is known
    // once they are read.
    gpu_texture::Component component = gpu_texture::Component::Float16;
    // The cache has no copy (prepared before a GPU device asked for copies, or
    // evicted): the caller writes it afterwards, off the upload's path.
    bool missingCopy = false;
};

static ImageSource FindSource(prism::TextureService& service, prism::TextureResource const& resource,
                              bool floatPrecision, bool sixteen)
{
    ImageSource source;
    const int channels = std::clamp(resource.channels(), 1, 4);
    std::filesystem::path const& copy = resource.gpuCopyPath();
    if (CopiesEnabled() && !copy.empty()) {
        if (gpu_texture::Read(copy, &source.header, nullptr, nullptr)) {
            // At 16 bits, the 8-bit copies with mip levels come from their 16-bit
            // sibling (TextureService::gpuImage writes it once).
            std::string reason;
            source.copy = copy;
            if (sixteen) {
                source.copy = service.gpuImage(resource, 16, &reason);
                if (source.copy != copy &&
                    (source.copy.empty() || !gpu_texture::Read(source.copy, &source.header, nullptr, &reason)))
                    source.copy.clear();
            }
            if (!source.copy.empty() && int(source.header.width) == resource.width() &&
                int(source.header.height) == resource.height() && int(source.header.channels) == channels) {
                source.component = CopyStorage(source.header, floatPrecision, sixteen);
                return source;
            }
            source.copy.clear();
        } else {
            source.missingCopy = true;
        }
    }
    // The component the copy has, from the attribute of the .tx.exr: the upload
    // without the copy then stores the same texels.
    auto const file = OIIO::ImageInput::open(Utf8(resource.preparedPath()));
    const auto prepared = gpu_texture::Component(
        file ? file->spec().get_int_attribute(gpu_texture::kComponentAttribute) : 0);
    if (!file) OIIO::geterror(); // clear it
    // At 16 bits, only an image of a single level keeps its codes, as its copy does.
    const bool codes = !floatPrecision && (!sixteen || (resource.width() == 1 && resource.height() == 1));
    source.srgbCodes = channels >= 3 && codes && prepared == gpu_texture::Component::Srgb8;
    if (floatPrecision) source.component = gpu_texture::Component::Float32;
    else if (source.srgbCodes) source.component = gpu_texture::Component::Srgb8;
    else if (prepared == gpu_texture::Component::Unorm8)
        source.component = sixteen ? gpu_texture::Component::Unorm16 : gpu_texture::Component::Unorm8;
    return source;
}

// Uploads one image's levels from `first` on.
static id<MTLTexture> UploadImage(id<MTLDevice> device, prism::TextureService& service,
                                  prism::TextureResource const& resource, ImageSource const& source,
                                  bool floatPrecision, uint32_t first, bool sixteen, bool* fromCopy)
{
    if (!source.copy.empty())
        if (id<MTLTexture> texture = UploadCopy(device, source.copy, source.header, floatPrecision, first, sixteen)) {
            *fromCopy = true;
            return texture;
        }
    const int width = resource.width(), height = resource.height();
    const int channels = std::clamp(resource.channels(), 1, 4);
    std::vector<float> pixels(size_t(width) * height * channels);
    if (!service.readPixels(resource, 0, 0, width, height, 0, channels, pixels.data()))
        std::fill(pixels.begin(), pixels.end(), 0.0f);
    // A copy that cannot be read still tells what the texels are.
    const bool srgbCodes = source.srgbCodes || source.component == gpu_texture::Component::Srgb8;
    return UploadPixels(device, pixels, width, height, channels, floatPrecision, first, sixteen,
                        resource.alphaWeighted(), srgbCodes);
}

void MetalDevice::Impl::writeCopies(std::vector<std::shared_ptr<const prism::TextureResource>> resources,
                                    std::shared_ptr<prism::TextureService> service, bool sixteen)
{
    if (resources.empty() || !service) return;
    copyWriter.run([this, resources = std::move(resources), service = std::move(service), sixteen] {
        for (auto const& resource : resources) {
            // The exit of a host waits for a copy, and none begins after it (core/exit_guard.h).
            const exit_guard::Work work(exit_guard::Hosted());
            if (stopCopyWriter || exit_guard::HostExiting()) return;
            std::string reason;
            if (service->gpuImage(*resource, sixteen ? 16 : 8, &reason).empty() && Verbose())
                std::cerr << std::format("PrismRT Metal: no GPU copy of {}: {}\n",
                                         resource->gpuCopyPath().filename().string(), reason);
        }
    });
}

bool MetalDevice::Impl::uploadImages(SceneManager& scene, bool prepared, std::string* error)
{
    const uint64_t budget = gpu::TextureBudget(device.recommendedMaxWorkingSetSize, scene.gpuTextureBudgetMiB);
    auto load = [&](uint64_t within, uint64_t* planned) { return loadImages(scene, prepared, within, planned, error); };
    auto retrying = [&](uint64_t within) {
        std::cerr << "PrismRT Metal: out of GPU memory for the textures; loading them again within "
                  << gpu::MemorySize(within) << '\n';
        if (error) error->clear();
    };
    return textureLimit.run(&scene, scene.state, budget, load, retrying) == gpu::TextureLoad::Done;
}

gpu::TextureLoad MetalDevice::Impl::loadImages(SceneManager& scene, bool prepared, uint64_t budget,
                                               uint64_t* planned, std::string* error)
{
    GpuSceneData& d = *data;
    const size_t count = d.images.size();
    std::vector<bool> floatPrecision(count, false);
    for (auto const& environment : d.environments)
        if (environment.info.y != kImageNone && environment.info.y < count) floatPrecision[environment.info.y] = true;
    // The reference texture filter reads the CPU's levels at 16 bits, as on
    // Vulkan: 8-bit storage would round the k/255 images' minified levels it
    // filters (0.5 stored as 127/255 or 128/255).
    const bool sixteen =
        scene.gpuTextureFilter == prism::GpuTextureFilter::Reference || scene.gpuTexturePrecision == 16;
    auto service = prism::TextureService::Acquire();

    // What is uploaded, and how the other images will be stored.
    std::vector<CachedImage*> uploaded(count, nullptr);
    for (size_t i = 0; i < count; ++i) {
        auto const found = imageCache.find(d.images[i].get());
        if (found != imageCache.end() && !found->second.resource.expired() && found->second.texture &&
            found->second.floatPrecision == floatPrecision[i] && found->second.sixteen == sixteen)
            uploaded[i] = &found->second;
    }
    std::vector<std::optional<ImageSource>> sources(count);
    tbb::parallel_for(size_t(0), count, [&](size_t i) {
        if (!uploaded[i]) sources[i] = FindSource(*service, *d.images[i], floatPrecision[i], sixteen);
    });

    gpu::DeviceImages stored;
    stored.pinned = floatPrecision;
    // From the texture size limit. Metal creates no 2D texture with a side over
    // 16384 px (every Apple GPU with ray tracing): larger images are halved to fit it.
    const std::vector<int> finest = gpu::FinestImageLevels(d, scene.textureSizeLimit);
    stored.limit.assign(finest.begin(), finest.end());
    size_t capped = 0;
    for (size_t i = 0; i < count; ++i) {
        stored.stored.push_back(
            gpu::StoredImage(*d.images[i], uploaded[i] ? uploaded[i]->component : sources[i]->component));
        stored.loaded.push_back(uploaded[i] ? uploaded[i]->level : gpu::kNoRequest);
        const uint32_t largest = uint32_t(prism::FinestLevelWithin(d.images[i]->width(), d.images[i]->height(), 16384));
        capped += largest > stored.limit[i] ? 1 : 0;
        stored.limit[i] = std::max(stored.limit[i], largest);
    }
    if (capped && capped != reportedCappedImages) {
        std::cerr << "PrismRT Metal: " << capped << " of " << count
                  << " images uploaded at reduced resolution to fit the largest texture size (16384 px)\n";
        reportedCappedImages = capped;
    }
    const gpu::SceneTextureLevels levels =
        gpu::ChooseTextureLevels(scene, d.images, stored, view->camera ? &*view->camera : nullptr, budget, &view->plan);
    *planned = levels.bytes;
    const size_t reduced = levels.halved + levels.belowNeed;
    if (reduced && reduced != reportedReducedImages) {
        std::cerr << "PrismRT Metal: " << reduced << " of " << count
                  << " images uploaded at reduced resolution to fit GPU memory "
                     "(prism:materials:gpuTextureBudgetMiB)\n";
        reportedReducedImages = reduced;
    }

    std::vector<size_t> missing;
    for (size_t i = 0; i < count; ++i)
        if (!uploaded[i] || uploaded[i]->level != levels.finest[i]) missing.push_back(i);
    uint64_t uploadedNow = 0;
    std::atomic<bool> stopped{false}; // an image kept the texture of another view
    if (!prepared || !missing.empty()) {
        // Drop images no longer referenced by any live resource.
        for (auto it = imageCache.begin(); it != imageCache.end();)
            it = it->second.resource.expired() ? imageCache.erase(it) : std::next(it);
        // An image keeps its texture until its own replacement is loaded, so that the
        // device can render whenever a stop ends the load: no command buffer uses the
        // textures (each was waited for). Those that get smaller come first: no more
        // memory is held meanwhile than before or after.
        images.assign(count, nil);
        std::vector<uint32_t> held = levels.finest;
        for (size_t i = 0; i < count; ++i)
            if (uploaded[i]) {
                images[i] = uploaded[i]->texture;
                held[i] = uploaded[i]->level;
            }
        readResources = nil;
        const auto growing = std::stable_partition(missing.begin(), missing.end(), [&](size_t i) {
            return uploaded[i] && uploaded[i]->level < levels.finest[i];
        });
        std::vector<char> fromCopy(missing.size(), 0), loaded(missing.size(), 0);
        std::atomic<bool> full{false};
        auto load = [&](size_t m) {
            @autoreleasepool {
                const size_t i = missing[m];
                if (full) return;
                if (uploaded[i]) {
                    if (stopped || view->StopRequested()) {
                        stopped = true;
                        return;
                    }
                    uploaded[i]->texture = images[i] = nil;
                }
                bool copied = false;
                if (!sources[i]) sources[i] = FindSource(*service, *d.images[i], floatPrecision[i], sixteen);
                images[i] = UploadImage(device, *service, *d.images[i], *sources[i], floatPrecision[i],
                                        levels.finest[i], sixteen, &copied);
                fromCopy[m] = copied;
                held[i] = levels.finest[i];
                loaded[m] = images[i] != nil;
                if (!images[i]) full = true;
            }
        };
        const size_t shrinking = size_t(growing - missing.begin());
        tbb::parallel_for(size_t(0), shrinking, load);
        tbb::parallel_for(shrinking, missing.size(), load);
        std::optional<size_t> refused;
        for (size_t m = 0; m < missing.size(); ++m)
            if (!images[missing[m]]) refused = missing[m];
        std::vector<size_t> replaced;
        for (size_t m = 0; m < missing.size(); ++m)
            if (loaded[m]) replaced.push_back(missing[m]);
        missing.swap(replaced);
        std::vector<std::shared_ptr<const prism::TextureResource>> uncopied;
        for (size_t i : missing)
            if (sources[i]->missingCopy) uncopied.push_back(d.images[i]);
        writeCopies(std::move(uncopied), std::move(service), sixteen);
        if (!missing.empty() && BlitMips()) {
            id<MTLCommandBuffer> commands = [queue commandBuffer];
            id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
            for (size_t i : missing)
                if (images[i].mipmapLevelCount > 1) [blit generateMipmapsForTexture:images[i]];
            [blit endEncoding];
            [commands commit];
            [commands waitUntilCompleted];
        }
        for (size_t i : missing) {
            imageCache[d.images[i].get()] = {d.images[i], images[i], floatPrecision[i], levels.finest[i], sixteen,
                                             ComponentOf(images[i].pixelFormat)};
            uploadedNow += images[i].allocatedSize;
        }
        if (refused) {
            if (error)
                *error = gpu::AllocationError(std::format("texture {} ({}x{}) could not be created", *refused,
                                                          d.images[*refused]->width(), d.images[*refused]->height()), 0);
            return gpu::TextureLoad::NoMemory;
        }
        std::vector<GpuImage> info(count);
        for (size_t i = 0; i < count; ++i) {
            const uint32_t width = stored.stored[i].width, height = stored.stored[i].height;
            info[i].info = {width, height, uint32_t(d.images[i]->channels()),
                            gpu::LoadedSize(width, height, held[i])};
        }
        setBuffer(kSlotImages, buffer(info.data(), Bytes(info)));
        if (prepared) writeHeap();
        if (Verbose()) {
            size_t bytes = 0;
            for (id<MTLTexture> t : images) bytes += t.allocatedSize;
            const size_t copied = size_t(std::count(fromCopy.begin(), fromCopy.end(), 1));
            std::cerr << std::format("PrismRT Metal: {} images ({} uploaded, {} from GPU copies), {:.0f} MiB{}\n",
                                     count, missing.size(), copied, bytes / 1048576.0,
                                     levels.planned ? ", levels for the view" : "");
        }
    }
    if (stopped) view->Stopped(scene);
    else view->Loaded(scene, levels.planned);
    std::lock_guard lock(streamingMutex);
    streaming.active = levels.planned;
    streaming.budgetBytes = budget;
    streaming.residentBytes = levels.bytes;
    streaming.imageBytes = 0;
    for (id<MTLTexture> t : images) streaming.imageBytes += t.allocatedSize;
    streaming.images = streaming.requested = levels.planned ? uint32_t(count) : 0u;
    streaming.belowRequested = levels.planned ? levels.belowNeed : 0u;
    if (levels.planned) {
        streaming.uploads += missing.size();
        streaming.uploadedBytes += uploadedNow;
    }
    return gpu::TextureLoad::Done;
}

static id<MTLAccelerationStructure> BuildStructure(MetalDevice::Impl& impl,
                                                   MTLAccelerationStructureDescriptor* descriptor, std::string* error)
{
    id<MTLDevice> device = impl.device;
    id<MTLCommandQueue> queue = impl.queue;
    MTLAccelerationStructureSizes sizes = [device accelerationStructureSizesWithDescriptor:descriptor];
    id<MTLAccelerationStructure> structure = NewStructure(device, sizes.accelerationStructureSize);
    id<MTLBuffer> scratch = NewBuffer(device, std::max<NSUInteger>(sizes.buildScratchBufferSize, 16),
                                      MTLResourceStorageModePrivate,
                                      "cannot allocate acceleration structure scratch memory");
    id<MTLCommandBuffer> commands = [queue commandBuffer];
    id<MTLAccelerationStructureCommandEncoder> encoder = [commands accelerationStructureCommandEncoder];
    [encoder buildAccelerationStructure:structure descriptor:descriptor scratchBuffer:scratch scratchBufferOffset:0];
    [encoder endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
    if (commands.status == MTLCommandBufferStatusCompleted) return structure;
    if (error) *error = "instance acceleration structure build failed: " + impl.commandError(commands);
    return nil;
}

bool MetalDevice::Impl::buildAccelerationStructures(bool keepPrimitives, std::string* error, bool motionMode,
                                                    bool sameInstances)
{
    GpuSceneData const& d = *data;
    // A blurring render's deforming prototypes (refit per pass).
    std::unordered_set<uint32_t> deforming;
    if (motionMode && motion.overlay)
        deforming.insert(motion.overlay->deformingPrototypes.begin(), motion.overlay->deformingPrototypes.end());
    motion.refitOfPrototype.clear();
    motion.instances = nil;
    motion.top = nil;
    motion.scratch = nil;
    motion.topScratchOffset = 0;
    std::vector<id<MTLBuffer>> boxes;
    std::vector<MTLPrimitiveAccelerationStructureDescriptor*> descriptors;
    std::vector<uint32_t> builtStructure; // per descriptor: its primitiveStructures index
    // Without the whole primitive level kept, the structures of prototypes
    // whose geometry did not change (the same key: an edit of other meshes)
    // are still kept; the others are built. Structures a blurring render
    // refits are never kept: their geometry moved.
    std::vector<id<MTLAccelerationStructure>> previousLevel;
    std::unordered_map<gpu::PrototypeKey, uint32_t, gpu::PrototypeKeyHash> previousOf;
    if (!keepPrimitives) {
        previousLevel = std::move(primitiveStructures);
        primitiveStructures.clear();
        for (uint32_t i = 0; i < previousLevel.size(); ++i)
            if (d.keyed && i < primitiveKeys.size() && !primitiveRefits[i] && previousLevel[i])
                previousOf.emplace(primitiveKeys[i], i);
        primitiveKeys.clear();
        primitiveRefits.clear();
        structureOfPrototype.assign(d.prototypes.size(), ~0u);
    } else if (d.keyed) {
        // The same content under new keys (geometry converted again).
        for (size_t p = 0; p < d.prototypes.size() && p < structureOfPrototype.size(); ++p)
            if (structureOfPrototype[p] < primitiveKeys.size()) primitiveKeys[structureOfPrototype[p]] = d.prototypeKeys[p];
    }
    keptStructures = keepPrimitives ? uint32_t(primitiveStructures.size()) : 0u;
    builtStructures = 0;
    keptTopLevel = false;
    for (size_t p = 0; p < d.prototypes.size() && !keepPrimitives; ++p) {
        GpuPrototype const& proto = d.prototypes[p];
        if (proto.info.w == 0) continue;
        const bool refits = deforming.contains(uint32_t(p));
        const gpu::PrototypeKey key = d.keyed ? d.prototypeKeys[p] : gpu::PrototypeKey{};
        if (!refits) {
            if (auto kept = previousOf.find(key); kept != previousOf.end()) {
                structureOfPrototype[p] = uint32_t(primitiveStructures.size());
                primitiveStructures.push_back(previousLevel[kept->second]);
                primitiveKeys.push_back(key);
                primitiveRefits.push_back(false);
                previousLevel[kept->second] = nil;
                previousOf.erase(kept);
                ++keptStructures;
                continue;
            }
        }
        MTLAccelerationStructureGeometryDescriptor* geometry = nil;
        if (proto.info.x == kProtoSpheres || proto.info.x == kProtoCurves) {
            std::vector<MTLAxisAlignedBoundingBox> bounds(proto.info.w);
            for (uint32_t s = 0; s < proto.info.w && proto.info.x == kProtoSpheres; ++s) {
                float4 const& sphere = d.spheres[proto.info.z + s];
                const float r = std::abs(sphere.w);
                bounds[s].min = {sphere.x - r, sphere.y - r, sphere.z - r};
                bounds[s].max = {sphere.x + r, sphere.y + r, sphere.z + r};
            }
            // A curve piece within its end spheres, padded for the rounding of
            // the intersector's roots, as on Vulkan (vulkan_acceleration.cpp).
            const size_t vertices = size_t(proto.info.z) + proto.info.w;
            for (uint32_t s = 0; s < proto.info.w && proto.info.x == kProtoCurves; ++s) {
                if (gpu::HasCubicBoxes(proto)) {
                    const std::array<float, 6> b = gpu::CubicBox(d, proto, s);
                    bounds[s].min = {b[0], b[1], b[2]};
                    bounds[s].max = {b[3], b[4], b[5]};
                    continue;
                }
                const uint32_t a = std::bit_cast<uint32_t>(d.spheres[proto.info.z + s].x);
                float4 const& v0 = d.spheres[vertices + a];
                float4 const& v1 = d.spheres[vertices + a + 1];
                const float r = std::max(std::abs(v0.w), std::abs(v1.w));
                const float lo[3] = {std::min(v0.x, v1.x), std::min(v0.y, v1.y), std::min(v0.z, v1.z)};
                const float hi[3] = {std::max(v0.x, v1.x), std::max(v0.y, v1.y), std::max(v0.z, v1.z)};
                float scale = 0.0f;
                for (int k = 0; k < 3; ++k) scale = std::max({scale, std::abs(lo[k]), std::abs(hi[k])});
                const float pad = 1.0001f * r + 1e-6f * scale;
                bounds[s].min = {lo[0] - pad, lo[1] - pad, lo[2] - pad};
                bounds[s].max = {hi[0] + pad, hi[1] + pad, hi[2] + pad};
            }
            id<MTLBuffer> boxBuffer = buffer(bounds.data(), Bytes(bounds));
            boxes.push_back(boxBuffer);
            auto* box = [MTLAccelerationStructureBoundingBoxGeometryDescriptor descriptor];
            box.boundingBoxBuffer = boxBuffer;
            box.boundingBoxCount = proto.info.w;
            box.boundingBoxStride = sizeof(MTLAxisAlignedBoundingBox);
            box.opaque = NO;
            geometry = box;
        } else {
            auto* triangles = [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
            triangles.vertexBuffer = buffers[kSlotPositions];
            triangles.vertexBufferOffset = NSUInteger(proto.info.y) * 12;
            triangles.vertexStride = 12;
            triangles.vertexFormat = MTLAttributeFormatFloat3;
            triangles.indexBuffer = buffers[kSlotIndices];
            triangles.indexBufferOffset = NSUInteger(proto.info.z) * 12;
            triangles.indexType = MTLIndexTypeUInt32;
            triangles.triangleCount = proto.info.w;
            triangles.opaque = YES;
            geometry = triangles;
        }
        auto* descriptor = [MTLPrimitiveAccelerationStructureDescriptor descriptor];
        descriptor.geometryDescriptors = @[geometry];
        const uint32_t structure = uint32_t(primitiveStructures.size());
        if (refits) {
            descriptor.usage = MTLAccelerationStructureUsageRefit;
            Motion::Refit refit;
            refit.structure = structure;
            refit.descriptor = descriptor;
            if (proto.info.x == kProtoSpheres) refit.boxes = boxes.back();
            motion.refitOfPrototype.emplace(uint32_t(p), refit);
        }
        structureOfPrototype[p] = structure;
        primitiveStructures.push_back(nil); // made below, with the sizes
        primitiveKeys.push_back(key);
        primitiveRefits.push_back(refits);
        builtStructure.push_back(structure);
        descriptors.push_back(descriptor);
        ++builtStructures;
    }
    // The kept structures of prototypes the scene no longer has are released
    // with previousLevel.
    // All primitive structures build in one command buffer, sharing one
    // scratch allocation (scenes can hold thousands of small prototypes).
    std::vector<NSUInteger> scratchOffsets(descriptors.size());
    std::vector<NSUInteger> refitScratch(primitiveStructures.size(), 0); // per structure
    NSUInteger scratchSize = 0;
    // Before anything is allocated, the primitive structures, their shared
    // scratch and the instance records must fit in the free memory: past the
    // recommended working set Metal pages, and a command buffer that cannot
    // keep its resources resident fails or stops the GPU.
    std::vector<MTLAccelerationStructureSizes> structureSizes(descriptors.size());
    {
        gpu::AccelerationMemory need;
        for (size_t i = 0; i < descriptors.size(); ++i) {
            structureSizes[i] = [device accelerationStructureSizesWithDescriptor:descriptors[i]];
            need.storage += structureSizes[i].accelerationStructureSize;
            need.scratch += (structureSizes[i].buildScratchBufferSize + 255) & ~NSUInteger(255);
        }
        need.instances = std::max<size_t>(1, d.instances.size()) * sizeof(MTLAccelerationStructureInstanceDescriptor);
        const std::string tooLarge = gpu::AccelerationMemoryError(need, freeDeviceMemory());
        if (!tooLarge.empty()) {
            if (error) *error = tooLarge;
            return false;
        }
    }
    for (size_t i = 0; i < descriptors.size(); ++i) {
        MTLAccelerationStructureSizes const& sizes = structureSizes[i];
        primitiveStructures[builtStructure[i]] = NewStructure(device, sizes.accelerationStructureSize);
        scratchOffsets[i] = scratchSize;
        scratchSize += (sizes.buildScratchBufferSize + 255) & ~NSUInteger(255);
        refitScratch[builtStructure[i]] = sizes.refitScratchBufferSize;
    }
    // The refits' scratch: one allocation, kept with the structures.
    NSUInteger refitScratchSize = 0;
    for (auto& [prototype, refit] : motion.refitOfPrototype) {
        refit.scratchOffset = refitScratchSize;
        refitScratchSize += (refitScratch[refit.structure] + 255) & ~NSUInteger(255);
    }
    if (!descriptors.empty()) {
        id<MTLBuffer> scratch = NewBuffer(device, std::max<NSUInteger>(scratchSize, 256), MTLResourceStorageModePrivate,
                                          "cannot allocate acceleration structure scratch memory");
        id<MTLCommandBuffer> commands = [queue commandBuffer];
        id<MTLAccelerationStructureCommandEncoder> encoder = [commands accelerationStructureCommandEncoder];
        for (size_t i = 0; i < descriptors.size(); ++i)
            [encoder buildAccelerationStructure:primitiveStructures[builtStructure[i]] descriptor:descriptors[i]
                                  scratchBuffer:scratch scratchBufferOffset:scratchOffsets[i]];
        [encoder endEncoding];
        [commands commit];
        [commands waitUntilCompleted];
        if (commands.status != MTLCommandBufferStatusCompleted) {
            if (error) *error = "primitive acceleration structure build failed: " + commandError(commands);
            return false;
        }
    }

    // The same instances over the same structures (an edit of lights only, a
    // commit that moved none) keep the instance structure and its header: they
    // would be built the same.
    if (sameInstances && keepPrimitives && !motionMode && descriptors.empty() && instanceStructure) {
        topLevelMirrored = true;
        keptTopLevel = true;
        ++totalTopLevelKept;
        return true;
    }
    topLevelMirrored = false;
    const size_t count = d.instances.size();
    id<MTLBuffer> instanceBuffer = buffer(nullptr, std::max<size_t>(1, count) * sizeof(MTLAccelerationStructureInstanceDescriptor));
    if (!instanceBuffer) {
        if (error) *error = "out of device memory: the acceleration structure's instances could not be allocated";
        return false;
    }
    auto* instances = static_cast<MTLAccelerationStructureInstanceDescriptor*>(instanceBuffer.contents);
    for (size_t i = 0; i < count; ++i) {
        MTLAccelerationStructureInstanceDescriptor instance;
        std::memset(&instance, 0, sizeof(instance));
        auto const& m = d.instanceTransforms[i]; // row-major 3x4
        for (int c = 0; c < 4; ++c)
            instance.transformationMatrix.columns[c] = MTLPackedFloat3Make(m[c], m[4 + c], m[8 + c]);
        // What this reads of a record, SameTopLevel compares.
        instance.options = MTLAccelerationStructureInstanceOptionDisableTriangleCulling;
        // prism:geometry:honorDoubleSided: the trace skips culled back faces itself.
        if ((d.instances[i].info.y & kInstanceCullBackFaces) != 0u)
            instance.options |= MTLAccelerationStructureInstanceOptionNonOpaque;
        instance.mask = (d.instances[i].info.y & kInstanceOpaque) != 0u ? kMaskOpaque : kMaskNonOpaque;
        if ((d.instances[i].info.y & kInstanceShadowCatcher) != 0u) instance.mask *= kMaskCatchers;
        instance.accelerationStructureIndex = structureOfPrototype[d.instances[i].info.x];
        instances[i] = instance;
    }
    NSMutableArray<id<MTLAccelerationStructure>>* structures = [NSMutableArray array];
    for (id<MTLAccelerationStructure> s : primitiveStructures) [structures addObject:s];
    auto* descriptor = [MTLInstanceAccelerationStructureDescriptor descriptor];
    descriptor.instancedAccelerationStructures = structures;
    descriptor.instanceCount = count;
    descriptor.instanceDescriptorBuffer = instanceBuffer;
    if (motionMode) {
        // A blurring render refits the instance structure per pass: it keeps
        // its descriptors.
        descriptor.usage = MTLAccelerationStructureUsageRefit;
        MTLAccelerationStructureSizes sizes = [device accelerationStructureSizesWithDescriptor:descriptor];
        motion.instances = instanceBuffer;
        motion.top = descriptor;
        motion.topScratchOffset = refitScratchSize;
        const NSUInteger topScratch = std::max(sizes.refitScratchBufferSize, sizes.buildScratchBufferSize);
        motion.scratch = NewBuffer(device, std::max<NSUInteger>(refitScratchSize + topScratch, 256),
                                   MTLResourceStorageModePrivate,
                                   "cannot allocate the acceleration structure update scratch memory");
    }
    // The instance structure, against what is free once the primitive
    // structures are allocated.
    {
        const MTLAccelerationStructureSizes sizes = [device accelerationStructureSizesWithDescriptor:descriptor];
        gpu::AccelerationMemory need;
        need.storage = sizes.accelerationStructureSize;
        need.scratch = sizes.buildScratchBufferSize;
        const std::string tooLarge = gpu::AccelerationMemoryError(need, freeDeviceMemory());
        if (!tooLarge.empty()) {
            if (error) *error = tooLarge;
            return false;
        }
    }
    instanceStructure = BuildStructure(*this, descriptor, error);
    if (!instanceStructure) return false;
#if PRISM_HAS_METAL_IRCONVERTER
    // The shader converter's kernels reach the structure through this header
    // (the SPIRV-Cross path binds the structure itself).
    const size_t headerSize = sizeof(IRRaytracingAccelerationStructureGPUHeader);
    accelerationHeader = buffer(nullptr, headerSize + sizeof(uint32_t) * std::max<size_t>(1, count));
    std::vector<uint32_t> contributions(std::max<size_t>(1, count), 0);
    auto* header = static_cast<uint8_t*>(accelerationHeader.contents);
    IRRaytracingSetAccelerationStructure(header, instanceStructure.gpuResourceID, header + headerSize,
                                         accelerationHeader.gpuAddress + headerSize, contributions.data(),
                                         contributions.size());
#endif
    ++totalTopLevelBuilt;
    // A blurring render refits its instance structure per pass: only a
    // static one can be kept by the next build.
    if (!motionMode) topLevelMirrored = true;
    return true;
}

void MetalDevice::Impl::releaseMotion()
{
    motion.overlay.reset();
    motion.bound = false;
    motion.placed = false;
    motion.refits = 0;
    motion.refitOfPrototype.clear();
    motion.instances = nil;
    motion.top = nil;
    motion.scratch = nil;
}

// Writes `size` bytes at `offset` of a scene slot (shared storage: the host
// writes it in place, with no dispatch in flight).
static void WriteEntries(id<MTLBuffer> buffer, size_t offset, const void* bytes, size_t size)
{
    if (!size || !buffer || offset + size > buffer.length) return;
    std::memcpy(static_cast<uint8_t*>(buffer.contents) + offset, bytes, size);
}

bool MetalDevice::Impl::setInstant(SceneManager& scene, std::shared_ptr<const prism::motion::Layer> const& layer,
                                   double time, std::string* error)
{
    GpuSceneData const& d = *data;
    auto bindSlots = [&](std::vector<LightRecord> const& lights, std::vector<float4> const& alias,
                         std::vector<GpuMaterial> const& materials, std::vector<GpuInstance> const& instances,
                         std::vector<uint32_t> const& primitiveMaterials) {
        setBuffer(kSlotLights, buffer(lights.data(), Bytes(lights)));
        setBuffer(kSlotLightAlias, buffer(alias.data(), Bytes(alias)));
        setBuffer(kSlotMaterials, buffer(materials.data(), Bytes(materials)));
        setBuffer(kSlotInstances, buffer(instances.data(), Bytes(instances)));
        setBuffer(kSlotPrimitiveMaterials, buffer(primitiveMaterials.data(), Bytes(primitiveMaterials)));
    };
    if (!layer) {
        // Motion blur off: the static scene again (its light data, the
        // deformed prototypes' geometry, structures without refits).
        if (!motion.bound) return true;
        // The instants wrote the buffers: the next scene build uploads them.
        buffersMirrored = false;
        if (!motion.overlay->deformingPrototypes.empty()) {
            WriteEntries(buffers[kSlotPositions], 0, d.positions.data(), Bytes(d.positions));
            WriteEntries(buffers[kSlotNormals], 0, d.normals.data(), Bytes(d.normals));
            WriteEntries(buffers[kSlotTangents], 0, d.tangents.data(), Bytes(d.tangents));
            WriteEntries(buffers[kSlotSpheres], 0, d.spheres.data(), Bytes(d.spheres));
        }
        releaseMotion();
        bindSlots(d.lights, d.lightAlias, d.materials, d.instances, d.primitiveMaterials);
        if (!buildAccelerationStructures(false, error)) return false;
        writeHeap();
        return true;
    }
    if (!motion.overlay || motion.overlay->layer() != layer) {
        // Another shutter: back to the static scene first.
        if (motion.bound && !setInstant(scene, nullptr, 0.0, error)) return false;
        auto const start = Clock::now();
        motion.overlay = std::make_unique<gpu::GpuMotion>(scene, d, layer);
        if (gpu::GpuVerbose())
            std::cerr << std::format("PrismRT Metal: motion blur overlay in {:.3f} s ({} deforming prototypes)\n",
                                     SecondsSince(start), motion.overlay->deformingPrototypes.size());
    }
    // The overlay's slots and instants write the buffers and the instance structure.
    buffersMirrored = false;
    topLevelMirrored = false;
    if (!motion.bound) {
        gpu::GpuMotion const& o = *motion.overlay;
        bindSlots(o.lights, o.lightAlias, o.materials, o.instances, o.primitiveMaterials);
        if (!buildAccelerationStructures(false, error, true)) return false;
        writeHeap();
        motion.bound = true;
        motion.placed = false;
        motion.refits = 0;
    }
    if (motion.placed && motion.time == time) return true;
    gpu::GpuInstant instant;
    motion.overlay->at(time, instant);
    auto* descriptors = static_cast<MTLAccelerationStructureInstanceDescriptor*>(motion.instances.contents);
    const size_t instanceCount = d.instances.size();
    for (auto const& entry : instant.instances) {
        if (entry.index >= instanceCount) continue;
        WriteEntries(buffers[kSlotInstances], size_t(entry.index) * sizeof(GpuInstance), &entry.record,
                     sizeof(GpuInstance));
        auto const& m = entry.transform; // row-major 3x4
        for (int c = 0; c < 4; ++c)
            descriptors[entry.index].transformationMatrix.columns[c] = MTLPackedFloat3Make(m[c], m[4 + c], m[8 + c]);
    }
    for (auto const& [index, record] : instant.lights)
        WriteEntries(buffers[kSlotLights], size_t(index) * sizeof(LightRecord), &record, sizeof(LightRecord));
    for (auto const& [index, entry] : instant.lightAlias)
        WriteEntries(buffers[kSlotLightAlias], size_t(index) * sizeof(float4), &entry, sizeof(float4));
    for (auto const& run : instant.densities)
        WriteEntries(buffers[kSlotPrimitiveMaterials], size_t(run.first) * 4, run.values.data(), run.values.size() * 4);
    for (auto const& v : instant.vertices) {
        WriteEntries(buffers[kSlotPositions], size_t(v.first) * 12, v.positions.data(), v.positions.size() * 4);
        // Normals and tangents where the prototype stores them, at most its vertices'.
        GpuPrototype const& proto = d.prototypes[v.prototype];
        if (proto.attributes.x != kAttributeAbsent)
            WriteEntries(buffers[kSlotNormals], size_t(proto.attributes.x) * 12, v.normals.data(),
                         std::min<size_t>(v.normals.size(), 3 * size_t(proto.attributes.w)) * 4);
        if (proto.attributes.z != kAttributeAbsent)
            WriteEntries(buffers[kSlotTangents], size_t(proto.attributes.z) * 16, v.tangents.data(),
                         std::min<size_t>(v.tangents.size(), 4 * size_t(proto.attributes.w)) * 4);
    }
    for (auto const& sp : instant.spheres) {
        WriteEntries(buffers[kSlotSpheres], size_t(sp.first) * sizeof(float4), sp.spheres.data(),
                     sp.spheres.size() * sizeof(float4));
        auto refit = motion.refitOfPrototype.find(sp.prototype);
        if (refit == motion.refitOfPrototype.end() || !refit->second.boxes) continue;
        auto* bounds = static_cast<MTLAxisAlignedBoundingBox*>(refit->second.boxes.contents);
        const size_t n = std::min<size_t>(sp.spheres.size(), refit->second.boxes.length / sizeof(MTLAxisAlignedBoundingBox));
        for (size_t i = 0; i < n; ++i) {
            float4 const& c = sp.spheres[i];
            const float r = std::abs(c.w);
            bounds[i].min = {c.x - r, c.y - r, c.z - r};
            bounds[i].max = {c.x + r, c.y + r, c.z + r};
        }
    }
    const bool deforms = !instant.vertices.empty() || !instant.spheres.empty();
    if (!deforms && instant.instances.empty()) {
        motion.time = time;
        motion.placed = true;
        return true;
    }
    @autoreleasepool {
        id<MTLCommandBuffer> commands = [queue commandBuffer];
        if (deforms && !motion.refitOfPrototype.empty()) {
            id<MTLAccelerationStructureCommandEncoder> refits = [commands accelerationStructureCommandEncoder];
            for (auto const& [prototype, refit] : motion.refitOfPrototype)
                [refits refitAccelerationStructure:primitiveStructures[refit.structure] descriptor:refit.descriptor
                                       destination:nil scratchBuffer:motion.scratch
                               scratchBufferOffset:refit.scratchOffset];
            [refits endEncoding];
        }
        // The instance structure, in an encoder after the primitive refits:
        // refitted, or rebuilt every kTopLevelRebuild passes (refits keep the
        // first build's hierarchy, which degrades as instances travel).
        id<MTLAccelerationStructureCommandEncoder> encoder = [commands accelerationStructureCommandEncoder];
        const bool rebuild = ++motion.refits >= kTopLevelRebuild;
        if (rebuild) motion.refits = 0;
        if (rebuild)
            [encoder buildAccelerationStructure:instanceStructure descriptor:motion.top scratchBuffer:motion.scratch
                            scratchBufferOffset:motion.topScratchOffset];
        else
            [encoder refitAccelerationStructure:instanceStructure descriptor:motion.top destination:nil
                                  scratchBuffer:motion.scratch scratchBufferOffset:motion.topScratchOffset];
        [encoder endEncoding];
        [commands commit];
        [commands waitUntilCompleted];
        if (commands.status != MTLCommandBufferStatusCompleted) {
            if (error) *error = "Metal acceleration structure refit failed: " + commandError(commands);
            return false;
        }
    }
    motion.time = time;
    motion.placed = true;
    return true;
}

void MetalDevice::Impl::writeHeap()
{
#if PRISM_HAS_METAL_IRCONVERTER
    volumeHeapEntry = uint32_t(kSlotImageBase + std::max<size_t>(1, images.size()));
    const size_t entries = volumeHeapEntry + (volumeBuffer ? 1u : 0u);
    if (!resourceHeap || resourceHeap.length < entries * sizeof(IRDescriptorTableEntry))
        resourceHeap = buffer(nullptr, entries * sizeof(IRDescriptorTableEntry));
    // Allocated with the scene's buffers, not with the device: a failure falls back or throws like theirs.
    if (!samplerHeap) {
        samplerHeap = buffer(nullptr, samplers.size() * sizeof(IRDescriptorTableEntry), "cannot allocate the sampler heap");
        auto* table = static_cast<IRDescriptorTableEntry*>(samplerHeap.contents);
        for (size_t i = 0; i < samplers.size(); ++i) IRDescriptorTableSetSampler(&table[i], samplers[i], 0.0f);
    }
    auto* heap = static_cast<IRDescriptorTableEntry*>(resourceHeap.contents);
    std::memset(heap, 0, entries * sizeof(IRDescriptorTableEntry));
    for (int slot = 0; slot < kSlotCount; ++slot) {
        if (slot == kSlotAccel || !buffers[slot]) continue;
        IRDescriptorTableSetBuffer(&heap[slot], buffers[slot].gpuAddress, buffers[slot].length);
    }
    if (accelerationHeader) IRDescriptorTableSetAccelerationStructure(&heap[kSlotAccel], accelerationHeader.gpuAddress);
    for (size_t i = 0; i < images.size(); ++i)
        IRDescriptorTableSetTexture(&heap[kSlotImageBase + i], images[i], 0.0f, 0);
    if (volumeBuffer) IRDescriptorTableSetBuffer(&heap[volumeHeapEntry], volumeBuffer.gpuAddress, volumeBuffer.length);
#endif
    if (SpirvCrossPath()) {
        // One 8-byte entry per binding (metal_spirv_cross.h), allocated for the
        // whole declared image array once; only the entries written are read.
        // Images past the declared array are past the kernel's reach as well.
        const size_t written = std::min<size_t>(images.size(), metal::SpirvImageArrayBound());
        const size_t count = metal::SpirvImageBase() + std::max<size_t>(1, written);
        if (!argumentBuffer)
            argumentBuffer = buffer(nullptr, (size_t(metal::SpirvImageBase()) + metal::SpirvImageArrayBound()) *
                                                 sizeof(uint64_t));
        auto* table = static_cast<uint64_t*>(argumentBuffer.contents);
        std::memset(table, 0, std::max(count, argumentEntries) * sizeof(uint64_t));
        argumentEntries = count;
        for (int slot = 0; slot < kSlotCount; ++slot)
            if (slot != kSlotAccel && buffers[slot]) table[slot] = buffers[slot].gpuAddress;
        if (instanceStructure) table[kSlotAccel] = ResourceId(instanceStructure.gpuResourceID);
        for (size_t i = 0; i < samplers.size(); ++i) table[kSlotImageBase + i] = ResourceId(samplers[i].gpuResourceID);
        if (volumeBuffer) table[metal::SpirvVolumeSlot()] = volumeBuffer.gpuAddress;
        for (size_t i = 0; i < written; ++i)
            table[metal::SpirvImageBase() + i] = ResourceId(images[i].gpuResourceID);
    }

    readResources = [NSMutableArray array];
    for (int slot = 0; slot < kSlotCount; ++slot)
        if (buffers[slot]) [readResources addObject:buffers[slot]];
    if (volumeBuffer) [readResources addObject:volumeBuffer];
    for (id<MTLTexture> t : images) [readResources addObject:t];
    for (id<MTLAccelerationStructure> s : primitiveStructures) [readResources addObject:s];
    if (instanceStructure) [readResources addObject:instanceStructure];
    if (accelerationHeader) [readResources addObject:accelerationHeader];
}

bool MetalDevice::Impl::buildPipeline(std::string* error, bool keep)
{
    auto const start = Clock::now();
    std::string layoutReason;
    const auto shared = layoutCode(data->mdlMaterials, /*track=*/true, &layoutReason);
    gpu::MdlShaderCode const& code = *shared;
    // Materials whose GPU code failed render as invalid here, not on the CPU.
    gpu::ReportMaterialCodeFailures("PrismRT Metal: ", code);
    gpu::ApplyMdlShaderCode(*data, code);
    mdlTextureCount = uint32_t(data->mdlTextures.size());
    // The material code is immutable: the same code keeps its buffers (an
    // edit of lights only).
    if (keep && shared == uploadedMaterialCode && buffers[kSlotArgumentBlocks] && buffers[kSlotRoData]) {
        totalBuffersKept += 2;
    } else {
        setBuffer(kSlotArgumentBlocks, buffer(code.argumentBlocks.data(), code.argumentBlocks.size()));
        setBuffer(kSlotRoData, buffer(code.roData.data(), code.roData.size()));
        uploadedMaterialCode = shared;
        totalBufferUploads += 2;
    }
    // The kernel features the scene may use (kernel_features.h): the others are
    // compiled out, so a kernel carries no code of features it cannot reach. An
    // edit that turns one on (a light added, a cutout material) builds it again.
    const uint32_t features = gpu::SceneKernelFeatures(*data, code, /*minLevel=*/true) |
        gpu::ForcedKernelFeatures();
    // The same generated code and features keep their pipelines (the light AOV
    // variant's too). An edit of material arguments makes new code with the
    // same text: the argument blocks, bound above, are all that differs.
    if (pipeline && pipelineCode && features == pipelineFeatures && SameShaderText(*shared, *pipelineCode))
        return true;
    pipelineCode = nullptr;
    pipeline = nil;
    callables = nullptr;
    if (gpu::GpuVerbose())
        std::cerr << "PrismRT Metal: kernel features: without " << gpu::AbsentKernelFeatures(features) << '\n';
    if (shared->perProgram && (Verbose() || gpu::GpuVerbose()))
        std::cerr << "PrismRT Metal: material callables (" << layoutReason << ")\n";
    // Frames will ask for the light AOVs: their variant compiles alongside this kernel.
    {
        std::lock_guard lock(aovCompileMutex);
        kernelCompiling = shared;
        kernelCompilingFeatures = features;
    }
    if (expectAovs.load()) startAovCompile(shared, features);
    // A local for the out parameter: ARC does not write back through the address of a member.
    id<MTLComputePipelineState> compiled = nil;
    std::shared_ptr<const CallablePipeline> calls;
    const bool kernelCompiled = compileLayout(code, features, false, &compiled, &calls, error);
    {
        std::lock_guard lock(aovCompileMutex);
        kernelCompiling.reset();
    }
    if (!kernelCompiled) return false;
    pipeline = compiled;
    callables = std::move(calls);
    pipelineCode = shared;
    pipelineFeatures = features;
    if (Verbose()) std::cerr << std::format("PrismRT Metal: total shader setup {:.1f} s\n", SecondsSince(start));
    return true;
}

bool MetalDevice::Impl::prepareLightAovs(std::string* error)
{
    if (!pipelineCode || !pipeline) {
        if (error) *error = "no pipeline";
        return false;
    }
    usesAovs = true;
    if (aovBase == pipelineCode && aovFeatures == pipelineFeatures && aovPipeline) return true;
    expectAovs.store(true);
    // The variant compiling alongside the kernel: then a lookup in `pipelines`.
    auto const waitStart = Clock::now();
    joinAovCompiles(&pipelineCode);
    const double waitSeconds = SecondsSince(waitStart);
    auto const kernelStart = Clock::now();
    id<MTLComputePipelineState> variant = nil;
    std::shared_ptr<const CallablePipeline> calls;
    if (!compileLayout(*pipelineCode, pipelineFeatures, true, &variant, &calls, error)) return false;
    if (prism::load_profile::Enabled())
        prism::load_profile::Mark("metal.light_aovs", std::format("wait_s={:.3f} kernel_s={:.3f}", waitSeconds,
                                                                  SecondsSince(kernelStart)));
    aovPipeline = variant;
    aovCallables = std::move(calls);
    aovBase = pipelineCode;
    aovFeatures = pipelineFeatures;
    return true;
}

void MetalDevice::Impl::startAovCompile(std::shared_ptr<const gpu::MdlShaderCode> const& base, uint32_t features)
{
    std::vector<std::thread> finished;
    {
        std::lock_guard lock(aovCompileMutex);
        // Before any finished worker is taken out: a return must not leave a
        // joinable thread to be destroyed (std::terminate).
        for (auto const& compile : aovCompiles)
            if (compile.base == base && compile.features == features) return;
        for (auto it = aovCompiles.begin(); it != aovCompiles.end();) {
            if (it->done->load()) {
                finished.push_back(std::move(it->worker));
                it = aovCompiles.erase(it);
            } else {
                ++it;
            }
        }
        auto done = std::make_shared<std::atomic<bool>>(false);
        aovCompiles.push_back({base, features, done, std::thread([this, base, features, done,
                                                                  work = exit_guard::Work(exit_guard::Hosted())]() mutable {
            // The exit of a host waits for the compile (core/exit_guard.h).
            const exit_guard::Work running = std::move(work);
            @autoreleasepool {
                id<MTLComputePipelineState> variant = nil;
                std::string ignored; // a failure shows when prepareLightAovs asks for the variant
                compileLayout(*base, features, true, &variant, nullptr, &ignored);
            }
            done->store(true);
        })});
    }
    for (auto& worker : finished) worker.join();
}

void MetalDevice::Impl::joinAovCompiles(std::shared_ptr<const gpu::MdlShaderCode> const* base)
{
    std::vector<std::thread> workers;
    {
        std::lock_guard lock(aovCompileMutex);
        for (auto it = aovCompiles.begin(); it != aovCompiles.end();) {
            if (!base || it->base == *base) {
                workers.push_back(std::move(it->worker));
                it = aovCompiles.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& worker : workers) worker.join();
}

bool MetalDevice::Impl::compileKernel(gpu::MdlShaderCode const& code, uint32_t features, bool lightAovs,
                                      id<MTLComputePipelineState>* result, std::string* error)
{
    std::string source;
    const bool spirvCross = SpirvCrossPath();
    if (!gpu::MetalKernelSource(code.code, code.form, features, lightAovs, spirvCross, ShaderSaltDefine(), &source,
                                error))
        return false;
    // The SPIRV-Cross path's keys differ by the translation's signature as well.
    const std::string key = spirvCross ? gpu::SourceDigest(source + metal::SpirvToMslSignature())
                                       : gpu::SourceDigest(source);
    {
        std::lock_guard lock(pipelinesMutex);
        if (auto found = pipelines.find(key); found != pipelines.end()) {
            *result = found->second;
            return true;
        }
        // A kernel that failed to compile fails again: do not retry it every frame.
        if (auto failed = failedPipelines.find(key); failed != failedPipelines.end()) {
            if (error) *error = failed->second;
            return false;
        }
    }
    auto remember = [&](bool ok) {
        if (!ok) {
            std::lock_guard lock(pipelinesMutex);
            failedPipelines[key] = error ? *error : std::string("GPU kernel compilation failed");
        }
        return ok;
    };
    const auto cacheDirectory = gpu::ShaderCacheDirectory("metal");
    const auto cached = cacheDirectory / (key + ".metallib");
    std::vector<char> metallib;
    auto const kernelStart = Clock::now();
    double dxcSeconds = 0.0, convertSeconds = 0.0;
    // The metallib (converter) or the MSL (SPIRV-Cross path) came from the cache.
    bool fromDisk = !spirvCross && ReadFile(cached, &metallib);
    id<MTLLibrary> library = nil;
    NSError* nsError = nil;
    auto const libraryStart = Clock::now();
    if (spirvCross) {
        if (!remember(compileSpirvCrossKernel(source, key, code.programCount, lightAovs, &library, &fromDisk, error)))
            return false;
    }
#if PRISM_HAS_METAL_IRCONVERTER
    else if (!fromDisk) {
        std::cerr << "PrismRT Metal: compiling the GPU kernel" << (lightAovs ? " with light AOVs" : "") << " ("
                  << code.programCount << " MDL programs); this happens once per material set\n";
        auto const dxcStart = Clock::now();
        std::vector<char> dxil;
        if (!remember(gpu::CompileHlsl(source, gpu::HlslTarget::Dxil, cacheDirectory, &dxil, error)))
            return false;
        dxcSeconds = SecondsSince(dxcStart);
        auto const convertStart = Clock::now();
        if (!remember(ConvertToMetallib(dxil, &metallib, error))) return false;
        convertSeconds = SecondsSince(convertStart);
        WriteFileAtomically(cached, metallib.data(), metallib.size());
        std::cerr << std::format("PrismRT Metal: DXC {:.1f} s, shader converter {:.1f} s\n", dxcSeconds,
                                 convertSeconds);
    }
#endif
    if (!spirvCross) {
        dispatch_data_t bytes = dispatch_data_create(metallib.data(), metallib.size(), nullptr,
                                                     DISPATCH_DATA_DESTRUCTOR_DEFAULT);
        library = [device newLibraryWithData:bytes error:&nsError];
    }
    if (!library) {
        if (error) *error = std::string("Metal library: ") + nsError.localizedDescription.UTF8String;
        return remember(false);
    }
    const double librarySeconds = SecondsSince(libraryStart);
    auto const pipelineStart = Clock::now();
    id<MTLFunction> function = [library newFunctionWithName:library.functionNames.firstObject];
    if (!function) {
        if (error) *error = "Metal library: no kernel function";
        return remember(false);
    }
    id<MTLComputePipelineState> state = nil;
    bool fromArchive = false;
    if (spirvCross) {
        // The kernel's threadgroups are 64 threads (numthreads, dispatch), a
        // bound MSL does not carry; the shader converter's pipelines have it
        // from numthreads.
        MTLComputePipelineDescriptor* descriptor = [MTLComputePipelineDescriptor new];
        descriptor.computeFunction = function;
        descriptor.maxTotalThreadsPerThreadgroup = 64;
        state = ArchivedComputePipeline(device, descriptor,
                                        BinaryArchivePath(device, cacheDirectory, key, SpirvCrossMathMode()),
                                        &fromArchive, &nsError);
    } else {
        state = [device newComputePipelineStateWithFunction:function error:&nsError];
    }
    if (!state) {
        if (error) *error = std::string("Metal pipeline: ") + nsError.localizedDescription.UTF8String;
        return remember(false);
    }
    {
        std::lock_guard lock(pipelinesMutex);
        pipelines[key] = state;
    }
    *result = state;
    if (prism::load_profile::Enabled())
        prism::load_profile::Mark("metal.kernel",
            std::format("variant={} metallib={} archive={} dxc_ms={:.0f} convert_ms={:.0f} library_ms={:.0f} "
                        "pipeline_ms={:.0f} total_ms={:.0f} kb={}", lightAovs ? "light_aovs" : "main",
                        fromDisk ? "cached" : "compiled", fromArchive ? "hit" : "miss",
                        dxcSeconds * 1e3, convertSeconds * 1e3, librarySeconds * 1e3,
                        SecondsSince(pipelineStart) * 1e3, SecondsSince(kernelStart) * 1e3, metallib.size() / 1024));
    if (Verbose() || SecondsSince(pipelineStart) > 1.0)
        std::cerr << std::format("PrismRT Metal: pipeline {:.1f} s{}\n", SecondsSince(pipelineStart),
                                 fromArchive ? " (binary archive)" : "");
    return true;
}

bool MetalDevice::Impl::compileSpirvCrossKernel(std::string const& source, std::string const& key,
                                                uint32_t programCount, bool lightAovs, id<MTLLibrary>* library,
                                                bool* fromCache, std::string* error)
{
    const auto cacheDirectory = gpu::ShaderCacheDirectory("metal");
    const auto cached = cacheDirectory / (key + ".metal");
    std::vector<char> msl;
    *fromCache = ReadFile(cached, &msl);
    if (!*fromCache) {
        std::cerr << "PrismRT Metal: compiling the GPU kernel (SPIRV-Cross path)" << (lightAovs ? " with light AOVs" : "")
                  << " (" << programCount << " MDL programs); this happens once per material set\n";
        auto const dxcStart = Clock::now();
        std::vector<char> bytes;
        if (!gpu::CompileHlsl(source, gpu::HlslTarget::SpirvOptimized, cacheDirectory, &bytes, error)) return false;
        const double dxcSeconds = SecondsSince(dxcStart);
        auto const crossStart = Clock::now();
        std::vector<uint32_t> spirv(bytes.size() / sizeof(uint32_t));
        std::memcpy(spirv.data(), bytes.data(), spirv.size() * sizeof(uint32_t));
        std::string text;
        if (!metal::SpirvToMsl(spirv, &text, error)) return false;
        msl.assign(text.begin(), text.end());
        WriteFileAtomically(cached, msl.data(), msl.size());
        std::cerr << std::format("PrismRT Metal: DXC (SPIR-V) {:.2f} s, SPIRV-Cross {:.2f} s, {} KB of MSL\n",
                                 dxcSeconds, SecondsSince(crossStart), msl.size() >> 10);
    }
    *library = compileMsl(msl, /*exact=*/false, error);
    return *library != nil;
}

id<MTLLibrary> MetalDevice::Impl::compileMsl(std::vector<char> const& msl, bool exact, std::string* error)
{
    MTLCompileOptions* options = [MTLCompileOptions new];
    options.languageVersion = MTLLanguageVersion3_1;
    SetSpirvCrossMathMode(options, exact ? MTLMathModeSafe : SpirvCrossMathMode());
    // Before macOS 15 fastMathEnabled off chooses the precise functions too.
    if (@available(macOS 15.0, *))
        if (exact) options.mathFloatingPointFunctions = MTLMathFloatingPointFunctionsPrecise;
    NSString* text = [[NSString alloc] initWithBytes:msl.data() length:msl.size() encoding:NSUTF8StringEncoding];
    NSError* nsError = nil;
    id<MTLLibrary> library = [device newLibraryWithSource:text options:options error:&nsError];
    if (!library && error) *error = std::string("Metal library (MSL): ") + nsError.localizedDescription.UTF8String;
    return library;
}

id<MTLComputePipelineState> MetalDevice::Impl::compilePreviewShader(std::string source, std::string* error)
{
    source.insert(0, ShaderSaltDefine());
    const bool spirvCross = SpirvCrossPath();
    const std::string key = spirvCross ? gpu::SourceDigest(source + metal::SpirvToMslSignature() + " buffers 1")
                                       : gpu::SourceDigest(source);
    const auto cacheDirectory = gpu::ShaderCacheDirectory("metal");
    const auto cached = cacheDirectory / (key + (spirvCross ? ".metal" : ".metallib"));
    // The pipeline of `code`: MSL, or the converter's metallib.
    auto pipelineOf = [&](std::vector<char> const& code) -> id<MTLComputePipelineState> {
        NSError* nsError = nil;
        id<MTLLibrary> library = nil;
        if (spirvCross) {
            library = compileMsl(code, /*exact=*/true, error);
            if (!library) return nil;
        } else {
            dispatch_data_t bytes = dispatch_data_create(code.data(), code.size(), nullptr,
                                                         DISPATCH_DATA_DESTRUCTOR_DEFAULT);
            library = [device newLibraryWithData:bytes error:&nsError];
        }
        NSString* name = library.functionNames.firstObject;
        id<MTLFunction> function = name ? [library newFunctionWithName:name] : nil;
        id<MTLComputePipelineState> state = nil;
        if (function) {
            // The threadgroups are 64 threads, as the render kernel's (compileKernel).
            MTLComputePipelineDescriptor* descriptor = [MTLComputePipelineDescriptor new];
            descriptor.computeFunction = function;
            descriptor.maxTotalThreadsPerThreadgroup = 64;
            bool fromArchive = false;
            state = ArchivedComputePipeline(device, descriptor,
                                            BinaryArchivePath(device, cacheDirectory, key, MTLMathModeSafe),
                                            &fromArchive, &nsError);
        }
        if (!state)
            *error = std::string("Metal pipeline: ") +
                     (nsError ? nsError.localizedDescription.UTF8String : "no kernel function");
        return state;
    };
    // A damaged file is compiled and written again.
    std::vector<char> code;
    if (ReadFile(cached, &code))
        if (id<MTLComputePipelineState> state = pipelineOf(code)) return state;
    std::vector<char> compiled;
    if (!gpu::CompileHlsl(source, spirvCross ? gpu::HlslTarget::SpirvOptimized : gpu::HlslTarget::Dxil,
                          cacheDirectory, &compiled, error))
        return nil;
    if (spirvCross) {
        std::vector<uint32_t> spirv(compiled.size() / sizeof(uint32_t));
        std::memcpy(spirv.data(), compiled.data(), spirv.size() * sizeof(uint32_t));
        std::string text;
        if (!metal::SpirvBuffersToMsl(spirv, metal::kPreviewShaderBuffers, &text, error)) return nil;
        code.assign(text.begin(), text.end());
    }
#if PRISM_HAS_METAL_IRCONVERTER
    else if (!ConvertToMetallib(compiled, &code, error)) {
        return nil;
    }
#endif
    WriteFileAtomically(cached, code.data(), code.size());
    return pipelineOf(code);
}

metal::MetalPreviewFilter* MetalDevice::Impl::gpuPreviewFilter(bool wait)
{
    std::lock_guard lock(previewFilterMutex);
    if (!previewFilterSetup.valid())
        previewFilterSetup = std::async(std::launch::async, [this] {
            @autoreleasepool {
                try {
                    setUpPreviewFilter();
                } catch (std::exception const& failure) {
                    std::cerr << "PrismRT Metal: the preview is filtered on the host (" << failure.what()
                              << ")\n";
                }
            }
        });
    if (!wait && previewFilterSetup.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return nullptr;
    previewFilterSetup.wait();
    return previewFilter.get();
}

void MetalDevice::Impl::setUpPreviewFilter()
{
    auto const start = Clock::now();
    std::string error;
    id<MTLComputePipelineState> filterPipeline = nil;
    // Test hook: PRISM_GPU_SIMULATE_PREVIEW_FILTER_FAILURE=1 fails the filter's creation.
    const char* simulate = std::getenv("PRISM_GPU_SIMULATE_PREVIEW_FILTER_FAILURE");
    if (simulate && std::string_view(simulate) == "1")
        error = "simulated failure (PRISM_GPU_SIMULATE_PREVIEW_FILTER_FAILURE)";
    else if (std::string source; metal::PreviewFilterSource(&source, &error))
        filterPipeline = compilePreviewShader(std::move(source), &error);
    if (!filterPipeline) {
        std::cerr << "PrismRT Metal: the preview is filtered on the host (" << error << ")\n";
        return;
    }
    previewFilter = std::make_unique<metal::MetalPreviewFilter>(previewShaderDevice(filterPipeline));
    if (Verbose())
        std::cerr << std::format("PrismRT Metal: preview filter set up in {:.1f} ms\n", SecondsSince(start) * 1e3);
}

metal::PreviewFilterDevice MetalDevice::Impl::previewShaderDevice(id<MTLComputePipelineState> shaderPipeline)
{
    metal::PreviewFilterDevice host;
    host.device = device;
    host.queue = queue;
    host.pipeline = shaderPipeline;
    host.spirvCross = SpirvCrossPath();
    host.freeMemory = [this] { return freeDeviceMemory(); };
    host.commandError = [this](id<MTLCommandBuffer> commands) { return commandError(commands); };
    return host;
}

void MetalDevice::Impl::freeCardPreviews()
{
    if (cardPreviewSetup.valid() &&
        cardPreviewSetup.wait_for(std::chrono::seconds(0)) == std::future_status::ready && cardPreview)
        cardPreview->Free();
}

bool MetalDevice::Impl::beginCardPreview(PreviewRequest const& request, std::string* error)
{
    if (!cardPreviewSetup.valid())
        cardPreviewSetup = std::async(std::launch::async, [this] {
            @autoreleasepool {
                try {
                    std::string source;
                    if (!metal::CardPreviewSource(&source, &cardPreviewError)) return;
                    if (id<MTLComputePipelineState> state = compilePreviewShader(std::move(source), &cardPreviewError))
                        cardPreview = std::make_unique<metal::MetalCardPreview>(previewShaderDevice(state));
                } catch (std::exception const& failure) {
                    cardPreviewError = failure.what();
                }
            }
        });
    // Until both shaders are there, the previews go through host memory.
    metal::MetalPreviewFilter* filter = gpuPreviewFilter(false);
    if (cardPreviewSetup.wait_for(std::chrono::seconds(0)) != std::future_status::ready ||
        previewFilterSetup.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        *error = "the device's preview shaders are still being compiled";
        return false;
    }
    if (!cardPreview)
        cardPreviewUnavailable = cardPreviewError.empty() ? "the device has no shader for it" : cardPreviewError;
    else if (!(filter = gpuPreviewFilter(false)))
        cardPreviewUnavailable = "the device has no preview filter";
    if (!cardPreviewUnavailable.empty()) {
        std::cerr << "PrismRT Metal: the previews go through host memory (" << cardPreviewUnavailable << ")\n";
        *error = cardPreviewUnavailable;
        return false;
    }
    return cardPreview->Reserve(request.previewWidth, request.previewHeight, request.width, request.height,
                                request.card->filterPasses, *filter, error);
}

bool MetalDevice::Impl::finishCardPreview(PreviewRequest const& request, std::string* error)
{
    metal::CardPreviewInput input;
    input.colour = buffers[kSlotOutput];
    input.hits = buffers[kSlotAccumulation];
    input.previewWidth = request.previewWidth;
    input.previewHeight = request.previewHeight;
    input.width = request.width;
    input.height = request.height;
    request.card->picture = cardPreview->Finish(input, *request.card, *gpuPreviewFilter(true), error);
    if (request.card->picture) {
        if (Verbose())
            std::cerr << std::format("PrismRT Metal: preview {}x{} kept on the card, GPU {:.2f} ms\n",
                                     request.previewWidth, request.previewHeight, cardPreview->LastGpuMilliseconds());
        return true;
    }
    // It failed once: the previews go through host memory from now on.
    cardPreviewUnavailable = *error;
    freeCardPreviews();
    return false;
}

std::shared_ptr<const gpu::MdlShaderCode> MetalDevice::Impl::layoutCode(std::vector<Material const*> const& materials,
                                                                         bool track, std::string* reason)
{
    const prism::material::CallableMode mode = MetalCallableMode();
    if (mode != prism::material::CallableMode::Never) {
        auto set = gpu::CachedProgramShaderCode(materials);
        bool usable = set && set->success && set->perProgram && !set->programs.empty();
        for (size_t p = 0; usable && p < set->programs.size(); ++p)
            usable = set->programs[p]->form == prism::material::ProgramForm::HlslSource;
        if (usable) {
            if (track) {
                std::vector<std::string> digests;
                for (auto const& program : set->programs) digests.push_back(program->digest);
                std::sort(digests.begin(), digests.end());
                if (firstPrograms.empty()) firstPrograms = std::move(digests);
                else if (digests != firstPrograms) programSetEdited = true;
            }
            std::string why = prism::material::CallablesByPrograms(mode, uint32_t(set->programs.size()),
                                                                  programSetEdited.load(), "PRISM_METAL_CALLABLES");
            if (!why.empty()) {
                if (reason) *reason = std::move(why);
                return set;
            }
        }
    }
    return KernelShaderCode(materials);
}

bool MetalDevice::Impl::compileLayout(gpu::MdlShaderCode const& code, uint32_t features, bool lightAovs,
                                      id<MTLComputePipelineState>* state,
                                      std::shared_ptr<const CallablePipeline>* calls, std::string* error)
{
    if (calls) calls->reset();
    if (!code.perProgram) return compileKernel(code, features, lightAovs, state, error);
    std::shared_ptr<const CallablePipeline> built;
    try {
#if PRISM_HAS_METAL_IRCONVERTER
        if (!(SpirvCrossPath() ? compileSpirvCrossCallables(code, features, lightAovs, &built, error)
                               : compileCallables(code, features, lightAovs, &built, error)))
            return false;
#else
        if (!compileSpirvCrossCallables(code, features, lightAovs, &built, error)) return false;
#endif
    } catch (prism::Error const& failure) {
        // A table's allocation. startAovCompile's thread has no handler.
        if (error) *error = failure.what();
        return false;
    }
    *state = built->state;
    if (calls) *calls = std::move(built);
    return true;
}

#if PRISM_HAS_METAL_IRCONVERTER
bool MetalDevice::Impl::compileCallables(gpu::MdlShaderCode const& code, uint32_t features, bool lightAovs,
                                         std::shared_ptr<const CallablePipeline>* result, std::string* error)
{
    auto const start = Clock::now();
    // The raygen kernel (pieces[0]) and one callable per program, each
    // compiled alone: DXC (a DXIL library) and the shader converter.
    struct Piece {
        std::string entry;
        IRShaderStage stage = IRShaderStageCallable;
        std::string source;
        std::string key;               // the source digest: the metallib's cache name
        bool needed = true;            // no binary function of it in memory
        bool compiled = false;         // not from the shader cache
        std::vector<char> metallib;
        std::string error;
        double translateSeconds = 0.0, binarySeconds = 0.0;  // the verbose log's per-program times
    };
    const size_t programs = code.programs.size();
    std::vector<Piece> pieces(1 + programs);
    {
        Piece& raygen = pieces[0];
        raygen.entry = "raygen";
        raygen.stage = IRShaderStageRayGeneration;
        if (!gpu::MetalCallingKernelSource(false, code.nestedDielectrics, code.varyingEmitters, lightAovs, features,
                                           ShaderSaltDefine(), &raygen.source, error))
            return false;
    }
    for (size_t p = 0; p < programs; ++p) {
        Piece& piece = pieces[1 + p];
        std::string body;
        if (!gpu::MetalMaterialCallableSource(*code.programs[p], features, &body, error)) return false;
        body = ShaderSaltDefine() + body;
        // The entry is named by the source, so that callables of one pipeline
        // have distinct names and a program's callable is the same in any set.
        static const std::string kSignature = "void material(inout MaterialCall call)";
        const size_t at = body.find(kSignature);
        if (at == std::string::npos) {
            if (error) *error = "the material callable shader has no entry";
            return false;
        }
        piece.entry = "material_" + gpu::SourceDigest(body).substr(0, 32);
        body.replace(at, kSignature.size(), "void " + piece.entry + "(inout MaterialCall call)");
        piece.source = std::move(body);
    }
    std::string pipelineKey;
    for (Piece& piece : pieces) {
        piece.key = gpu::SourceDigest(piece.source);
        pipelineKey += piece.key + ';';
    }
    std::vector<id<MTLFunction>> functions(programs);
    size_t reused = 0;
    {
        std::lock_guard lock(pipelinesMutex);
        if (auto found = callablePipelines.find(pipelineKey); found != callablePipelines.end()) {
            *result = found->second;
            if (prism::load_profile::Enabled())
                prism::load_profile::Mark("metal.callables",
                    std::format("variant={} programs={} compiled=0 reused={} pipeline=kept",
                                lightAovs ? "light_aovs" : "main", programs, programs));
            return true;
        }
        if (auto failed = failedPipelines.find(pipelineKey); failed != failedPipelines.end()) {
            if (error) *error = failed->second;
            return false;
        }
        for (size_t p = 0; p < programs; ++p)
            if (auto found = binaryFunctions.find(pieces[1 + p].key); found != binaryFunctions.end()) {
                functions[p] = found->second;
                pieces[1 + p].needed = false;
                ++reused;
            }
    }
    auto remember = [&](bool ok) {
        if (!ok) {
            std::lock_guard lock(pipelinesMutex);
            failedPipelines[pipelineKey] = error ? *error : std::string("GPU kernel compilation failed");
        }
        return ok;
    };
    // The metallibs the binary functions and the raygen kernel need, from
    // the shader cache or compiled, one task per piece.
    const auto cacheDirectory = gpu::ShaderCacheDirectory("metal");
    tbb::parallel_for(size_t(0), pieces.size(), [&](size_t i) {
        Piece& piece = pieces[i];
        if (!piece.needed) return;
        const auto cached = cacheDirectory / (piece.key + ".metallib");
        if (ReadFile(cached, &piece.metallib)) return;
        auto const translateStart = Clock::now();
        std::vector<char> dxil;
        if (!gpu::CompileHlsl(piece.source, gpu::HlslTarget::Dxil, cacheDirectory, &dxil, &piece.error,
                              gpu::HlslStage{"lib_6_6", ""}) ||
            !ConvertToMetallib(dxil, &piece.metallib, &piece.error, piece.entry.c_str(), piece.stage))
            return;
        piece.compiled = true;
        piece.translateSeconds = SecondsSince(translateStart);
        WriteFileAtomically(cached, piece.metallib.data(), piece.metallib.size());
    }, tbb::simple_partitioner());
    size_t compiled = 0;
    for (Piece const& piece : pieces) {
        if (!piece.needed) continue;
        if (!piece.error.empty() || piece.metallib.empty()) {
            if (error) *error = piece.entry + ": " + (piece.error.empty() ? std::string("no library") : piece.error);
            return remember(false);
        }
        compiled += piece.compiled ? 1 : 0;
    }
    if (compiled)
        std::cerr << std::format("PrismRT Metal: compiled {} of {} material callables{}{}\n",
                                 compiled - (pieces[0].compiled ? 1 : 0), programs,
                                 pieces[0].compiled ? " and the raygen kernel" : "",
                                 lightAovs ? " with light AOVs" : "");
    const double translateSeconds = SecondsSince(start);
    // The callables as binary functions, compiled once each.
    auto const binaryStart = Clock::now();
    tbb::parallel_for(size_t(0), programs, [&](size_t p) {
        Piece& piece = pieces[1 + p];
        if (!piece.needed) return;
        @autoreleasepool {
            auto const binaryStart = Clock::now();
            NSError* nsError = nil;
            dispatch_data_t bytes = dispatch_data_create(piece.metallib.data(), piece.metallib.size(), nullptr,
                                                         DISPATCH_DATA_DESTRUCTOR_DEFAULT);
            id<MTLLibrary> library = [device newLibraryWithData:bytes error:&nsError];
            id<MTLFunction> function = nil;
            if (library) {
                MTLFunctionDescriptor* descriptor = [MTLFunctionDescriptor functionDescriptor];
                descriptor.name = [NSString stringWithUTF8String:piece.entry.c_str()];
                descriptor.options = MTLFunctionOptionCompileToBinary;
                function = [library newFunctionWithDescriptor:descriptor error:&nsError];
            }
            if (function) functions[p] = function;
            else piece.error = std::string("Metal binary function: ") +
                (nsError ? nsError.localizedDescription.UTF8String : "not created");
            piece.binarySeconds = SecondsSince(binaryStart);
        }
    }, tbb::simple_partitioner());
    if (Verbose())
        for (size_t p = 0; p < programs; ++p)
            if (pieces[1 + p].needed)
                std::cerr << std::format("PrismRT Metal: {} DXC and shader converter {:.0f} ms, binary function {:.0f} ms\n",
                                         pieces[1 + p].entry, pieces[1 + p].translateSeconds * 1e3,
                                         pieces[1 + p].binarySeconds * 1e3);
    for (size_t p = 0; p < programs; ++p)
        if (!functions[p]) {
            if (error) *error = pieces[1 + p].entry + ": " + pieces[1 + p].error;
            return remember(false);
        }
    const double binarySeconds = SecondsSince(binaryStart);
    auto const pipelineStart = Clock::now();
    NSError* nsError = nil;
    dispatch_data_t raygenBytes = dispatch_data_create(pieces[0].metallib.data(), pieces[0].metallib.size(), nullptr,
                                                       DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    id<MTLLibrary> raygenLibrary = [device newLibraryWithData:raygenBytes error:&nsError];
    if (!raygenLibrary) {
        if (error) *error = std::string("Metal library: ") + nsError.localizedDescription.UTF8String;
        return remember(false);
    }
    MTLComputePipelineDescriptor* descriptor = [MTLComputePipelineDescriptor new];
    descriptor.computeFunction = [raygenLibrary newFunctionWithName:@"raygen"];
    if (!descriptor.computeFunction) {
        if (error) *error = "Metal library: no raygen kernel";
        return remember(false);
    }
    // Distinct programs have distinct callables; a function linked once.
    NSMutableArray<id<MTLFunction>>* linkedList = [NSMutableArray array];
    for (id<MTLFunction> function : functions)
        if (![linkedList containsObject:function]) [linkedList addObject:function];
    MTLLinkedFunctions* linked = [MTLLinkedFunctions linkedFunctions];
    linked.binaryFunctions = linkedList;
    descriptor.linkedFunctions = linked;
    id<MTLComputePipelineState> state = [device newComputePipelineStateWithDescriptor:descriptor
                                                                              options:MTLPipelineOptionNone
                                                                           reflection:nil
                                                                                error:&nsError];
    if (!state) {
        if (error) *error = std::string("Metal raygen pipeline: ") + nsError.localizedDescription.UTF8String;
        return remember(false);
    }
    id<MTLVisibleFunctionTable> table = NewFunctionTable(state, programs);
    for (size_t p = 0; p < programs; ++p)
        [table setFunction:[state functionHandleWithFunction:functions[p]] atIndex:p];
    std::vector<IRShaderIdentifier> identifiers(std::max<size_t>(2, 2 * programs));
    for (size_t i = 0; i < 2 * programs; ++i) IRShaderIdentifierInit(&identifiers[i], uint64_t(i / 2));
    auto built = std::make_shared<CallablePipeline>();
    built->state = state;
    built->functions = table;
    built->shaderTable = buffer(identifiers.data(), identifiers.size() * sizeof(IRShaderIdentifier));
    {
        std::lock_guard lock(pipelinesMutex);
        for (size_t p = 0; p < programs; ++p) binaryFunctions.emplace(pieces[1 + p].key, functions[p]);
        callablePipelines[pipelineKey] = built;
    }
    *result = built;
    if (prism::load_profile::Enabled())
        prism::load_profile::Mark("metal.callables",
            std::format("variant={} programs={} compiled={} reused={} raygen={} pipeline=linked translate_ms={:.0f} binary_ms={:.0f} "
                        "pipeline_ms={:.0f} total_ms={:.0f}", lightAovs ? "light_aovs" : "main", programs,
                        compiled - (pieces[0].compiled ? 1 : 0), reused, pieces[0].compiled ? "compiled" : "cached",
                        translateSeconds * 1e3, binarySeconds * 1e3, SecondsSince(pipelineStart) * 1e3,
                        SecondsSince(start) * 1e3));
    if (Verbose() || SecondsSince(pipelineStart) > 1.0)
        std::cerr << std::format("PrismRT Metal: raygen pipeline {:.1f} s\n", SecondsSince(pipelineStart));
    return true;
}
#endif // PRISM_HAS_METAL_IRCONVERTER

bool MetalDevice::Impl::compileSpirvCrossCallables(gpu::MdlShaderCode const& code, uint32_t features,
                                                   bool lightAovs, std::shared_ptr<const CallablePipeline>* result,
                                                   std::string* error)
{
#if PRISM_HAS_METAL_SPIRV_CROSS
    auto const start = Clock::now();
    // The kernel (pieces[0]) and one visible function per program, each
    // translated alone (DXC SPIR-V, SPIRV-Cross) and compiled from its MSL.
    // The kernel holds no material code: it depends on the features only.
    struct Piece {
        std::string entry;
        std::string source;
        std::string key;      // the MSL's cache name
        bool needed = true;   // no binary function of it in memory
        bool translated = false;
        std::string msl;
        std::string error;
        double frontSeconds = 0.0, backSeconds = 0.0;
    };
    const size_t programs = code.programs.size();
    std::vector<Piece> pieces(1 + programs);
    const std::string signature = metal::SpirvToMslSignature();
    {
        Piece& kernel = pieces[0];
        kernel.entry = "main0";
        if (!gpu::MetalCallingKernelSource(true, code.nestedDielectrics, code.varyingEmitters, lightAovs, features,
                                           ShaderSaltDefine(), &kernel.source, error))
            return false;
        kernel.key = gpu::SourceDigest(kernel.source + signature);
    }
    for (size_t p = 0; p < programs; ++p) {
        gpu::MdlProgramCode const& program = *code.programs[p];
        Piece& piece = pieces[1 + p];
        std::string body;
        if (!gpu::MetalMaterialFunctionSource(program, features, ShaderSaltDefine(), &body, error)) return false;
        // Named by the source: distinct in a pipeline, the same in any set.
        piece.key = gpu::SourceDigest(body + signature);
        piece.entry = "material_" + piece.key.substr(0, 32);
        piece.source = std::move(body);
    }
    std::string pipelineKey;
    for (Piece const& piece : pieces) pipelineKey += piece.key + ';';
    std::vector<id<MTLFunction>> functions(programs);
    size_t reused = 0;
    {
        std::lock_guard lock(pipelinesMutex);
        if (auto found = callablePipelines.find(pipelineKey); found != callablePipelines.end()) {
            *result = found->second;
            if (prism::load_profile::Enabled())
                prism::load_profile::Mark("metal.callables",
                    std::format("variant={} programs={} compiled=0 reused={} pipeline=kept path=spirv-cross",
                                lightAovs ? "light_aovs" : "main", programs, programs));
            return true;
        }
        if (auto failed = failedPipelines.find(pipelineKey); failed != failedPipelines.end()) {
            if (error) *error = failed->second;
            return false;
        }
        for (size_t p = 0; p < programs; ++p)
            if (auto found = binaryFunctions.find(pieces[1 + p].key); found != binaryFunctions.end()) {
                functions[p] = found->second;
                pieces[1 + p].needed = false;
                ++reused;
            }
    }
    auto remember = [&](bool ok) {
        if (!ok) {
            std::lock_guard lock(pipelinesMutex);
            failedPipelines[pipelineKey] = error ? *error : std::string("GPU kernel compilation failed");
        }
        return ok;
    };
    // The MSL of every needed piece (the kernel's always), from the shader
    // cache or translated, one task per piece.
    const auto cacheDirectory = gpu::ShaderCacheDirectory("metal");
    tbb::parallel_for(size_t(0), pieces.size(), [&](size_t i) {
        Piece& piece = pieces[i];
        if (!piece.needed) return;
        const auto cached = cacheDirectory / (piece.key + ".metal");
        std::vector<char> text;
        if (ReadFile(cached, &text)) {
            piece.msl.assign(text.begin(), text.end());
            return;
        }
        std::vector<char> bytes;
        if (!gpu::CompileHlsl(piece.source, gpu::HlslTarget::SpirvOptimized, cacheDirectory, &bytes, &piece.error))
            return;
        std::vector<uint32_t> spirv(bytes.size() / sizeof(uint32_t));
        std::memcpy(spirv.data(), bytes.data(), spirv.size() * sizeof(uint32_t));
        if (!metal::SpirvToMsl(spirv, &piece.msl, &piece.error)) return;
        const bool rewritten = i == 0 ? metal::MaterialFunctionKernelMsl(&piece.msl, &piece.error)
                                      : metal::MaterialFunctionMsl(piece.entry, &piece.msl, &piece.error);
        if (!rewritten) {
            piece.msl.clear();
            return;
        }
        piece.translated = true;
        WriteFileAtomically(cached, piece.msl.data(), piece.msl.size());
    }, tbb::simple_partitioner());
    size_t translated = 0;
    for (Piece const& piece : pieces) {
        if (!piece.needed) continue;
        if (!piece.error.empty() || piece.msl.empty()) {
            if (error) *error = piece.entry + ": " + (piece.error.empty() ? std::string("no MSL") : piece.error);
            return remember(false);
        }
        translated += piece.translated ? 1 : 0;
    }
    // The kernel and the functions pass the call and the argument buffer by
    // reference: one layout.
    for (size_t p = 0; p < programs; ++p) {
        if (!pieces[1 + p].needed) continue;
        const std::string mismatch = metal::MaterialFunctionAbiMismatch(pieces[0].msl, pieces[1 + p].msl);
        if (!mismatch.empty()) {
            if (error) *error = pieces[1 + p].entry + " cannot be called from the kernel: " + mismatch;
            return remember(false);
        }
    }
    if (translated)
        std::cerr << std::format("PrismRT Metal: translated {} of {} material functions{}{} (SPIRV-Cross path)\n",
                                 translated - (pieces[0].translated ? 1 : 0), programs,
                                 pieces[0].translated ? " and the kernel" : "", lightAovs ? " with light AOVs" : "");
    const double translateSeconds = SecondsSince(start);
    MTLCompileOptions* options = [MTLCompileOptions new];
    options.languageVersion = MTLLanguageVersion3_1;
    SetSpirvCrossMathMode(options, SpirvCrossMathMode());
    // Metal's front end (MSL -> AIR) per piece, and the functions' back end
    // (binary functions), one task per piece.
    id<MTLLibrary> kernelLibrary = nil;
    tbb::parallel_for(size_t(0), pieces.size(), [&](size_t i) {
        Piece& piece = pieces[i];
        if (!piece.needed) return;
        @autoreleasepool {
            NSError* nsError = nil;
            auto const frontStart = Clock::now();
            NSString* text = [[NSString alloc] initWithBytes:piece.msl.data() length:piece.msl.size()
                                                    encoding:NSUTF8StringEncoding];
            id<MTLLibrary> library = [device newLibraryWithSource:text options:options error:&nsError];
            piece.frontSeconds = SecondsSince(frontStart);
            if (!library) {
                piece.error = std::string("Metal library (MSL): ") +
                    (nsError ? nsError.localizedDescription.UTF8String : "not created");
                return;
            }
            if (i == 0) {
                kernelLibrary = library;
                return;
            }
            auto const backStart = Clock::now();
            // Compiled once, to GPU code, and not added to a binary archive:
            // adding a function to an archive compiles it again in Metal's
            // compiler service, and a reply to that second request that came
            // back without code crashed the process inside Metal (a NULL
            // binary entry), with several such requests in flight from this
            // loop. Metal's own shader cache still keeps the compiled function.
            MTLFunctionDescriptor* functionDescriptor = [MTLFunctionDescriptor functionDescriptor];
            functionDescriptor.name = [NSString stringWithUTF8String:piece.entry.c_str()];
            functionDescriptor.options = MTLFunctionOptionCompileToBinary;
            id<MTLFunction> function = [library newFunctionWithDescriptor:functionDescriptor error:&nsError];
            piece.backSeconds = SecondsSince(backStart);
            if (function) functions[i - 1] = function;
            else piece.error = std::string("Metal binary function: ") +
                (nsError ? nsError.localizedDescription.UTF8String : "not created");
        }
    }, tbb::simple_partitioner());
    for (Piece const& piece : pieces)
        if (piece.needed && !piece.error.empty()) {
            if (error) *error = piece.entry + ": " + piece.error;
            return remember(false);
        }
    const double libraries = SecondsSince(start) - translateSeconds;
    auto const pipelineStart = Clock::now();
    MTLComputePipelineDescriptor* descriptor = [MTLComputePipelineDescriptor new];
    descriptor.computeFunction = [kernelLibrary newFunctionWithName:@"main0"];
    if (!descriptor.computeFunction) {
        if (error) *error = "Metal library: no kernel function";
        return remember(false);
    }
    descriptor.maxTotalThreadsPerThreadgroup = 64; // as compileKernel's
    NSMutableArray<id<MTLFunction>>* linkedList = [NSMutableArray array];
    for (id<MTLFunction> function : functions)
        if (![linkedList containsObject:function]) [linkedList addObject:function];
    MTLLinkedFunctions* linked = [MTLLinkedFunctions linkedFunctions];
    linked.binaryFunctions = linkedList;
    descriptor.linkedFunctions = linked;
    NSError* nsError = nil;
    bool fromArchive = false;
    id<MTLComputePipelineState> state = ArchivedComputePipeline(
        device, descriptor,
        BinaryArchivePath(device, cacheDirectory, gpu::SourceDigest(pipelineKey), SpirvCrossMathMode()),
        &fromArchive, &nsError);
    if (!state) {
        if (error) *error = std::string("Metal pipeline: ") +
            (nsError ? nsError.localizedDescription.UTF8String : "not created");
        return remember(false);
    }
    id<MTLVisibleFunctionTable> table = NewFunctionTable(state, programs);
    for (size_t p = 0; p < programs; ++p)
        [table setFunction:[state functionHandleWithFunction:functions[p]] atIndex:p];
    auto built = std::make_shared<CallablePipeline>();
    built->state = state;
    built->functions = table;
    {
        std::lock_guard lock(pipelinesMutex);
        for (size_t p = 0; p < programs; ++p) binaryFunctions.emplace(pieces[1 + p].key, functions[p]);
        callablePipelines[pipelineKey] = built;
    }
    *result = built;
    double functionFront = 0.0, functionBack = 0.0;
    for (size_t p = 0; p < programs; ++p) {
        functionFront += pieces[1 + p].frontSeconds;
        functionBack += pieces[1 + p].backSeconds;
    }
    // As the shader converter path's mark: `compiled` counts the programs
    // translated (not from the shader cache), the kernel apart.
    const size_t compiledFunctions = translated - (pieces[0].translated ? 1 : 0);
    if (prism::load_profile::Enabled())
        prism::load_profile::Mark("metal.callables",
            std::format("variant={} programs={} compiled={} reused={} raygen={} pipeline=linked path=spirv-cross "
                        "archive={} "
                        "translate_ms={:.0f} libraries_ms={:.0f} kernel_front_ms={:.0f} function_front_ms={:.0f} "
                        "function_back_ms={:.0f} pipeline_ms={:.0f} total_ms={:.0f}",
                        lightAovs ? "light_aovs" : "main", programs, compiledFunctions, reused,
                        pieces[0].translated ? "compiled" : "cached", fromArchive ? "hit" : "miss", translateSeconds * 1e3, libraries * 1e3,
                        pieces[0].frontSeconds * 1e3, functionFront * 1e3, functionBack * 1e3,
                        SecondsSince(pipelineStart) * 1e3, SecondsSince(start) * 1e3));
    if (Verbose()) {
        for (size_t p = 0; p < programs; ++p)
            if (pieces[1 + p].needed)
                std::cerr << std::format("PrismRT Metal: {} front end {:.0f} ms, back end {:.0f} ms, {} KB of MSL\n",
                                         pieces[1 + p].entry, pieces[1 + p].frontSeconds * 1e3,
                                         pieces[1 + p].backSeconds * 1e3, pieces[1 + p].msl.size() >> 10);
        std::cerr << std::format("PrismRT Metal: kernel front end {:.0f} ms, {} KB of MSL\n",
                                 pieces[0].frontSeconds * 1e3, pieces[0].msl.size() >> 10);
    }
    if (Verbose() || SecondsSince(pipelineStart) > 1.0)
        std::cerr << std::format("PrismRT Metal: kernel pipeline {:.1f} s{}\n", SecondsSince(pipelineStart),
                                 fromArchive ? " (binary archive)" : "");
    return true;
#else
    (void)code, (void)features, (void)lightAovs, (void)result;
    if (error) *error = "the SPIRV-Cross path is not built in";
    return false;
#endif
}

bool MetalDevice::Impl::ensureScene(SceneManager& scene, std::string* error)
{
    // After a lost device the scene renders on the CPU (RendersOnCpu),
    // without being converted for a device that runs nothing.
    if (lost.load()) {
        if (error) *error = DeviceLostError();
        return false;
    }
    const bool prepared = boundScene == &scene && !dirty.load() && pipeline;
    if (prepared && !view->pending) return true;
    if (failedScene == &scene && !dirty.load()) {
        if (error) *error = failedError;
        return false;
    }
    failedScene = nullptr;
    failedShaders = false;
    std::string reason;
    try {
        if (prepared || moveInstances(scene)) {
            if (!view->pending || uploadImages(scene, /*prepared=*/true, &reason)) return true;
        } else if (prepareScene(scene, &reason)) {
            return true;
        }
    } catch (std::exception const& failure) {
        reason = failure.what();
    }
    return failScene(scene, reason, error);
}

bool MetalDevice::Impl::failScene(SceneManager& scene, std::string const& reason, std::string* error)
{
    pipeline = nil;
    callables = nullptr;
    boundScene = nullptr;
    // `data` was not uploaded: the next scene uploads its geometry and tables.
    primitiveStructures.clear();
    primitiveKeys.clear();
    primitiveRefits.clear();
    uploadedEnvironmentTables.reset();
    failedScene = &scene;
    failedError = reason.empty() ? std::string("the scene could not be prepared") : reason;
    if (error) *error = failedError;
    return false;
}

bool MetalDevice::Impl::prepareScene(SceneManager& scene, std::string* error)
{
    auto const start = Clock::now();
    dirty = false;
    boundScene = &scene;
    boundState = 0;
    // The buffers kept from the last preparation: only after it succeeded
    // (a failed one may have replaced some of them).
    const bool mirrored = buffersMirrored;
    buffersMirrored = false;
    ++totalScenePreparations;
    auto previous = std::move(data);
    // Metal traces the caustic pass's light paths (kModeCaustic). The
    // previous build lends its geometry arrays when the prototypes are the
    // same (gpu::SameGeometry still compares it: by its keys). Curves are
    // traced as procedural pieces.
    data = std::make_unique<GpuSceneData>(
        gpu::BuildGpuScene(scene, /*causticPass=*/true, previous.get()));
    // Edits that keep the geometry (placements, materials) keep the geometry
    // buffers and the per-prototype acceleration structures, unless a
    // blurring render moved them (motion blur places the new scene again).
    const bool sameGeometry =
        previous && !primitiveStructures.empty() && !motion.bound && gpu::SameGeometry(*previous, *data);
    // Other geometry needs the memory of the kept previews more. An edit of a light or a material takes
    // little, and new memory for each of its previews would have to be checked by the viewport again.
    if (!sameGeometry || !freeDeviceMemory()) freeCardPreviews();
    // What the instance structure was built from, compared below. Until it is
    // built or kept it is not this scene's: a preparation that fails leaves
    // it unmarked.
    const bool compareTopLevel = previous && topLevelMirrored;
    std::vector<GpuInstance> previousInstances;
    std::vector<std::array<float, 12>> previousTransforms;
    if (compareTopLevel) {
        previousInstances = std::move(previous->instances);
        previousTransforms = std::move(previous->instanceTransforms);
    }
    topLevelMirrored = false;
    releaseMotion();
    previous.reset();
    auto const t1 = Clock::now();
    for (auto const& warning : data->warnings) std::cerr << "PrismRT Metal: " << warning << '\n';
    if (std::string limit = gpu::LightLimitError(data->analyticLights, data->maxDepth); !limit.empty()) {
        if (error) *error = std::move(limit);
        return false;
    }
    // The MDL link step patches materials and adds MDL textures and images,
    // so it runs before the upload.
    if (!buildPipeline(error, mirrored)) {
        failedShaders = true;
        return false;
    }
    // After the link step, which marks the opaque instances.
    const bool sameInstances = compareTopLevel && SameTopLevel(previousInstances, previousTransforms, *data);
    previousInstances = {};
    previousTransforms = {};
    auto const t2 = Clock::now();
    uploadBuffers(sameGeometry, mirrored);
    totalBufferUploads += uploadedBuffers;
    totalLightingUploads += lightingUploads;
    totalEnvironmentTableUploads += tableUploads;
    totalBuffersKept += keptBuffers;
    if (!sameGeometry) ++totalGeometryUploads;
    auto const t3 = Clock::now();
    if (!uploadImages(scene, /*prepared=*/false, error)) return false;
    if (!uploadVolumes(error)) return false;
    auto const t4 = Clock::now();
    if (!buildAccelerationStructures(sameGeometry, error, false, sameInstances)) return false;
    totalKeptStructures += keptStructures;
    totalBuiltStructures += builtStructures;
    auto const t5 = Clock::now();
    writeHeap();
    buffersMirrored = true;
    if (Verbose()) std::cerr << std::format("PrismRT Metal: scene data {:.3f} s, shaders {:.3f} s, buffers {:.3f} s, images {:.3f} s, acceleration structures {:.3f} s, heap {:.3f} s\n",
        std::chrono::duration<double>(t1 - start).count(), std::chrono::duration<double>(t2 - t1).count(),
        std::chrono::duration<double>(t3 - t2).count(), std::chrono::duration<double>(t4 - t3).count(),
        std::chrono::duration<double>(t5 - t4).count(), std::chrono::duration<double>(Clock::now() - t5).count());
    boundState = scene.state;
    lastBuildSeconds = SecondsSince(start);
    if (prism::load_profile::Enabled())
        prism::load_profile::Mark("metal.scene", std::format("total_s={:.3f} acceleration_s={:.3f} geometry_kept={} "
                                                             "structures_kept={} structures_built={} top_level_kept={} "
                                                             "buffers_kept={} buffers_uploaded={} lighting_uploaded={} "
                                                             "tables_uploaded={}",
                                                             lastBuildSeconds, std::chrono::duration<double>(t5 - t4).count(),
                                                             sameGeometry ? 1 : 0, keptStructures, builtStructures,
                                                             keptTopLevel ? 1 : 0, keptBuffers, uploadedBuffers,
                                                             lightingUploads, tableUploads));
    if (Verbose())
        std::cerr << std::format("PrismRT Metal: scene ready in {:.2f} s ({} instances, {} triangles, {} spheres; "
                                 "{} primitive structures kept, {} built)\n",
                                 lastBuildSeconds, data->instances.size(), data->triangleCount(), data->spheres.size(),
                                 keptStructures, builtStructures);
    return true;
}

bool MetalDevice::Impl::moveInstances(SceneManager& scene)
{
    auto const moves = scene.moves;
    if (!moves || !boundState || moves->from != boundState || !data || !pipeline || primitiveStructures.empty() ||
        motion.bound || !buffersMirrored || !topLevelMirrored)
        return false;
    auto const start = Clock::now();
    const std::optional<gpu::GpuMoves> moved = gpu::MoveGpuInstances(scene, *data, moves->placements);
    if (!moved) return false;
    dirty = false;
    boundScene = &scene;
    boundState = 0;
    buffersMirrored = topLevelMirrored = false;
    // Every dispatch waits for its command buffer, so none reads the records
    // written in place here.
    GpuSceneData const& d = *data;
    for (uint32_t record : moved->records)
        WriteEntries(buffers[kSlotInstances], size_t(record) * sizeof(GpuInstance), &d.instances[record],
                     sizeof(GpuInstance));
    if (moved->lights) {
        // Light records and alias table weighed with the new bounds.
        auto upload = [&](int slot, const void* bytes, size_t size) {
            setBuffer(slot, buffer(bytes, size));
            uploadedBytes[slot].assign(static_cast<const uint8_t*>(bytes), static_cast<const uint8_t*>(bytes) + size);
        };
        upload(kSlotLights, d.lights.data(), Bytes(d.lights));
        upload(kSlotLightAlias, d.lightAlias.data(), Bytes(d.lightAlias));
    }
    std::string error;
    // Nothing moved in the end (away and back): the instance structure stays.
    if (!buildAccelerationStructures(true, &error, false, moved->records.empty())) {
        if (Verbose()) std::cerr << "PrismRT Metal: moving instances failed (" << error << ")\n";
        return false;
    }
    writeHeap();
    buffersMirrored = true;
    boundState = scene.state;
    ++totalInstanceMoves;
    if (Verbose())
        std::cerr << std::format("PrismRT Metal: moved {} instances in {:.3f} s (instance structure {}{})\n",
                                 moved->records.size(), SecondsSince(start), keptTopLevel ? "kept" : "rebuilt",
                                 moved->lights ? ", lights weighed again" : "");
    return true;
}

void MetalDevice::Impl::releaseVolumes()
{
    // The resource list also holds the buffer, and what the scene before used:
    // gone before free memory is measured (writeHeap makes the list again).
    readResources = nil;
    volumeBuffer = nil;
    volumeLayout = {};
    volumeRanges.reset();
}

bool MetalDevice::Impl::uploadVolumes(std::string* error)
{
    if (!data->volumes) {
        releaseVolumes();
        return true;
    }
    gpu::VolumeLayout layout = gpu::PlanVolumes(*data->volumes);
    const bool kept = volumeBuffer && gpu::SameVolumeGrids(volumeLayout, layout);
    volumeRanges.reset();
    if (!kept) {
        releaseVolumes();
        // The scene's buffers and images are allocated already, and the
        // acceleration structures check what is left after the volumes.
        if (std::string reason =
                gpu::VolumeMemoryError(layout.bytes(), uint64_t(device.maxBufferLength), freeDeviceMemory(), 0);
            !reason.empty()) {
            if (error) *error = std::move(reason);
            return false;
        }
        volumeBuffer = buffer(nullptr, size_t(layout.bytes()), "cannot allocate the scene's volume grids");
    }
    // Shared storage, and no dispatch in flight: the host writes in place.
    auto* words = static_cast<uint32_t*>(volumeBuffer.contents);
    const std::vector<uint32_t> header = gpu::VolumeHeader(*data->volumes, layout, data->maxVolumeDepth);
    std::memcpy(words, header.data(), Bytes(header));
    if (!kept) {
        for (auto const& placed : layout.grids) {
            std::memcpy(words + placed.words, placed.grid->words.data(), Bytes(placed.grid->words));
            std::memcpy(words + placed.majorants, placed.grid->majorant.data(), Bytes(placed.grid->majorant));
        }
        for (auto const& placed : layout.tables) {
            std::memcpy(words + placed.values, placed.table->values.data(), Bytes(placed.table->values));
            std::memcpy(words + placed.majorants, placed.table->majorant.data(), Bytes(placed.table->majorant));
        }
    }
    if (gpu::GpuVerbose())
        std::cerr << std::format("PrismRT Metal: {} volumes, {} grids ({}{})\n", data->volumes->volumes.size(),
                                 layout.grids.size(), gpu::MemorySize(layout.bytes()), kept ? ", kept" : "");
    volumeLayout = std::move(layout);
    return true;
}

bool MetalDevice::Impl::dispatchVolumes(GpuFrame const& frame, uint32_t threads, double* gpuSeconds,
                                        std::string* error, std::function<bool()> const& stop)
{
    // Another view may cost far more per thread.
    if (std::memcmp(frame.inverseProjection, volumeView.inverseProjection, sizeof(frame.inverseProjection)) != 0 ||
        std::memcmp(frame.cameraToWorld, volumeView.cameraToWorld, sizeof(frame.cameraToWorld)) != 0 ||
        std::memcmp(&frame.size, &volumeView.size, sizeof(frame.size)) != 0 || frame.work.z != volumeView.work.z)
        volumeRanges.reset();
    else if (frame.counts.z != volumeView.counts.z) // another sample index
        volumeRanges.nextPass();
    volumeView = frame;
    auto* words = static_cast<uint32_t*>(volumeBuffer.contents);
    uint32_t submissions = 0, most = 0;
    uint64_t lookups = 0;
    double longest = 0.0;
    for (ThreadRange range; range.first < threads; range.first = range.end) {
        if (range.first > 0 && stop()) return false;
        const uint32_t size = std::min(volumeRanges.next(), threads - range.first);
        range.end = range.first + size;
        words[kVolumeWordLookups] = 0; // counted per command buffer
        double seconds = 0.0;
        const auto start = Clock::now();
        if (!run(frame, threads, &seconds, error, &range)) return false;
        if (gpuSeconds) *gpuSeconds += seconds;
        if (!(seconds > 0.0)) seconds = SecondsSince(start);
        volumeRanges.note(size, seconds);
        ++submissions;
        most = std::max(most, size);
        lookups += words[kVolumeWordLookups];
        longest = std::max(longest, seconds);
    }
    volumeRanges.endDispatch();
    if (gpu::GpuVerbose())
        std::cerr << std::format("PrismRT Metal: {} threads through volumes in {} submissions of at most {}, "
                                 "{} lookups, the longest {:.1f} ms\n", threads, submissions, most, lookups,
                                 longest * 1e3);
    // The counters since the upload, for the session's warnings.
    data->volumes->stepCaps = words[kVolumeWordStepCaps];
    data->volumes->majorantMisses = words[kVolumeWordMajorantMisses];
    data->volumes->eventCaps = words[kVolumeWordEventCaps];
    return true;
}

bool MetalDevice::Impl::dispatch(GpuFrame const& frame, uint32_t threads, double* gpuSeconds, std::string* error,
                                 std::function<bool()> const& stop)
{
    if (threads == 0) return true;
    if (rendersVolumes()) return dispatchVolumes(frame, threads, gpuSeconds, error, stop);
    return run(frame, threads, gpuSeconds, error);
}

bool MetalDevice::Impl::run(GpuFrame const& work, uint32_t threads, double* gpuSeconds, std::string* error,
                            ThreadRange const* range)
{
    if (lost.load()) {
        if (error) *error = DeviceLostError();
        return false;
    }
    if (gpu::SimulateSubmissionFailure(error)) return false;
    GpuFrame frame = work;
    if (range) {
        threads = range->end - range->first;
        frame.dispatch = {0u, range->first, range->end, volumeHeapEntry};
    }
    std::memcpy(buffers[kSlotFrame].contents, &frame, sizeof(frame));
    @autoreleasepool {
        // The light AOV variant (prepareLightAovs) for frames that ask for it.
        const bool aovs = (frame.settings.z & kFrameLightAovs) != 0u && aovPipeline && aovBase == pipelineCode &&
                          aovFeatures == pipelineFeatures;
        CallablePipeline const* calls = (aovs ? aovCallables : callables).get();
#if PRISM_HAS_METAL_IRCONVERTER
        // Before the encoder: Metal aborts when a throw leaves one open.
        if (calls && !SpirvCrossPath()) {
            if (!dispatchArguments) dispatchArguments = buffer(nullptr, sizeof(IRDispatchRaysArgument));
            if (!globalRoot) globalRoot = buffer(nullptr, 256);
        }
#endif
        id<MTLCommandBuffer> commands = [queue commandBuffer];
        id<MTLComputeCommandEncoder> encoder = [commands computeCommandEncoder];
        [encoder setComputePipelineState:aovs ? aovPipeline : pipeline];
        if (SpirvCrossPath()) {
            // The argument buffer; with callables, its table entry names this
            // pipeline's visible function table. One argument buffer serves
            // every dispatch: this is safe because each waits for its command
            // buffer to complete (below) before the next one writes it.
            if (calls) {
                // The table takes an entry that has no buffer.
                if (buffers[metal::MaterialFunctionTableSlot()]) {
                    [encoder endEncoding];
                    if (error) *error = "Metal: the material function table's argument buffer entry is in use";
                    return false;
                }
                static_cast<uint64_t*>(argumentBuffer.contents)[metal::MaterialFunctionTableSlot()] =
                    ResourceId(calls->functions.gpuResourceID);
                [encoder useResource:calls->functions usage:MTLResourceUsageRead];
            }
            [encoder setBuffer:argumentBuffer offset:0 atIndex:0];
        }
#if PRISM_HAS_METAL_IRCONVERTER
        else if (calls) {
            // The raygen kernel takes the heaps, the callable shader table and
            // the visible function table through its dispatch arguments.
            auto* arguments = static_cast<IRDispatchRaysArgument*>(dispatchArguments.contents);
            std::memset(arguments, 0, sizeof(*arguments));
            arguments->DispatchRaysDesc.CallableShaderTable.StartAddress = calls->shaderTable.gpuAddress;
            arguments->DispatchRaysDesc.CallableShaderTable.SizeInBytes = calls->shaderTable.length;
            arguments->DispatchRaysDesc.CallableShaderTable.StrideInBytes = sizeof(IRShaderIdentifier);
            arguments->DispatchRaysDesc.Width = threads;
            arguments->DispatchRaysDesc.Height = 1;
            arguments->DispatchRaysDesc.Depth = 1;
            arguments->GRS = globalRoot.gpuAddress;
            arguments->ResDescHeap = resourceHeap.gpuAddress;
            arguments->SmpDescHeap = samplerHeap.gpuAddress;
            arguments->VisibleFunctionTable = calls->functions.gpuResourceID;
            [encoder setBuffer:dispatchArguments offset:0 atIndex:kIRRayDispatchArgumentsBindPoint];
            for (id<MTLResource> resource in @[ resourceHeap, samplerHeap, calls->shaderTable, globalRoot,
                                                calls->functions ])
                [encoder useResource:resource usage:MTLResourceUsageRead];
        } else {
            [encoder setBuffer:resourceHeap offset:0 atIndex:kIRDescriptorHeapBindPoint];
            [encoder setBuffer:samplerHeap offset:0 atIndex:kIRSamplerHeapBindPoint];
        }
#endif
        // Everything is reached through the descriptor heaps, so it must be
        // made resident explicitly.
        for (id<MTLResource> resource in readResources)
            [encoder useResource:resource usage:MTLResourceUsageRead | MTLResourceUsageWrite];
        [encoder dispatchThreads:MTLSizeMake(threads, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
        [encoder endEncoding];
        [commands commit];
        [commands waitUntilCompleted];
        if (commands.status != MTLCommandBufferStatusCompleted) {
            if (error) *error = "Metal command buffer failed: " + commandError(commands);
            return false;
        }
        // Test hook: PRISM_GPU_SIMULATE_DEVICE_LOST=<n> reports the n-th
        // kernel command buffer (1 the first) as a lost device (after it
        // completed, so no work is left running when the process ends).
        static std::atomic<int> simulateLost = [] {
            const char* value = std::getenv("PRISM_GPU_SIMULATE_DEVICE_LOST");
            return value && *value ? std::max(0, std::atoi(value)) : 0;
        }();
        if (simulateLost.load() > 0 && simulateLost.fetch_sub(1) == 1) {
            markLost("simulated: PRISM_GPU_SIMULATE_DEVICE_LOST");
            if (error) *error = "Metal command buffer failed: device lost (simulated: PRISM_GPU_SIMULATE_DEVICE_LOST)";
            return false;
        }
        if (gpuSeconds) *gpuSeconds += commands.GPUEndTime - commands.GPUStartTime;
        // Metal gives these times on the timeline's clock, in seconds.
        if (frame_timeline::Enabled())
            frame_timeline::RecordCard(frame_timeline::Event::Trace, int64_t(commands.GPUStartTime * 1e9),
                                       int64_t((commands.GPUEndTime - commands.GPUStartTime) * 1e9), 0);
    }
    return true;
}

std::unique_ptr<MetalDevice> MetalDevice::Create(std::unique_ptr<RenderDevice> cpu, std::string* reason)
{
    // DeviceOptions::disableMetal (PRISM_DISABLE_METAL) is checked by
    // CreateDevice (device.cpp).
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) {
        if (reason) *reason = "no Metal GPU";
        return nullptr;
    }
    if (!device.supportsRaytracing) {
        if (reason) *reason = std::string(device.name.UTF8String) + " has no ray tracing support";
        return nullptr;
    }
    // Kernels are converted when a scene is prepared; without the converter
    // the device would fail there, so it is unavailable from the start
    // (unless the SPIRV-Cross path, which does not use it, is chosen).
#if PRISM_HAS_METAL_IRCONVERTER
    if (!SpirvCrossPath() && !LoadIrConverter(reason)) return nullptr;
#else
    SpirvCrossPath(); // says once if PRISM_METAL_SHADER_PATH asks for the converter
#endif
    std::string source;
    if (!gpu::LoadShaderSource("gpu/kernel.hlsl", &source)) {
        if (reason) *reason = "the Metal kernel sources are missing";
        return nullptr;
    }
    auto impl = std::make_unique<Impl>();
    impl->device = device;
    impl->queue = [device newCommandQueue];
    // Samplers: index = wrapS * 3 + wrapT, wraps clamp / repeat / mirror.
    const MTLSamplerAddressMode modes[3] = {MTLSamplerAddressModeClampToEdge, MTLSamplerAddressModeRepeat,
                                            MTLSamplerAddressModeMirrorRepeat};
    for (int s = 0; s < 3; ++s) for (int t = 0; t < 3; ++t) {
        MTLSamplerDescriptor* descriptor = [MTLSamplerDescriptor new];
        descriptor.minFilter = MTLSamplerMinMagFilterLinear;
        descriptor.magFilter = MTLSamplerMinMagFilterLinear;
        descriptor.mipFilter = MTLSamplerMipFilterLinear;
        descriptor.maxAnisotropy = 16;
        descriptor.sAddressMode = modes[s];
        descriptor.tAddressMode = modes[t];
        descriptor.supportArgumentBuffers = YES;
        impl->samplers.push_back([device newSamplerStateWithDescriptor:descriptor]);
    }
    return std::unique_ptr<MetalDevice>(new MetalDevice(std::move(impl), std::move(cpu)));
}

MetalDevice::MetalDevice(std::unique_ptr<Impl> impl, std::unique_ptr<RenderDevice> cpu)
    : m_impl(std::move(impl)), m_cpu(std::move(cpu))
{
    m_impl->view = &m_textureView;
}
MetalDevice::~MetalDevice() = default;

prism::material::DeviceMaterialCaps MetalDevice::ExpectedMaterialCaps()
{
    prism::material::DeviceMaterialCaps caps;
    caps.device = "metal";
    caps.backends = {prism::material::Backend::Mdl};
    return caps;
}

prism::material::DeviceMaterialCaps const* MetalDevice::MaterialCaps() const
{
    static const prism::material::DeviceMaterialCaps caps = ExpectedMaterialCaps();
    return &caps;
}

DeviceInfo MetalDevice::Info() const
{
    DeviceInfo info;
    info.kind = DeviceKind::Metal;
    info.name = std::string(m_impl->device.name.UTF8String) + " (Metal)";
    // Apple9 GPUs (M3, A17 and newer) have ray-tracing hardware; earlier
    // ones run the same Metal ray-tracing API in software.
    info.hardwareRayTracing = [m_impl->device supportsFamily:MTLGPUFamilyApple9];
    // One instant per pass, as on Vulkan (docs/motion_blur.md).
    info.motionBlur = true;
    info.volumes = prism::volume::Supported();
    return info;
}

void MetalDevice::SceneChanged(SceneManager& scene)
{
    m_impl->dirty = true;
    m_cpu->SceneChanged(scene);
}

bool MetalDevice::RendersOnCpu(SceneManager& scene)
{
    std::lock_guard lock(m_renderMutex);
    std::string error;
    if (m_impl->ensureScene(scene, &error)) {
        if (!m_cpuReason.empty()) progress::Device("metal: " + Info().name);
        std::lock_guard reasonLock(m_cpuReasonMutex);
        m_cpuReason.clear();
        m_onCpu = false;
        return false;
    }
    // A lost device fails every later scene the same way: one report (the
    // command buffer's error the first time, then this one) instead of one per scene.
    if (m_impl->lost.load()) error = DeviceLostError();
    const std::string summary = FallbackSummary(error);
    if (m_required) {
        gpu::ThrowRenderFailure("the metal device was requested and cannot render the scene (" + summary + "): " +
                                    error, error);
    }
    if (error != m_cpuReason) {
        progress::Device("cpu (Metal fallback: " + summary + ")");
        const std::string message = std::string(LogPrefix()) + error + '\n' + LogPrefix() +
            "warning: cannot render the scene on the GPU (" + summary + "); rendering it with the CPU device";
        // Strict mode ends the process instead: no word of a CPU render.
        gpu::StrictFallback(std::string(LogPrefix()) + "cannot render the scene on the GPU (" + summary + "): " + error);
        if (m_impl->failedShaders) gpu::ReportShaderFailure(message, gpu::ShaderFailureEffect::CpuFallback);
        else std::cerr << message << '\n';
        std::lock_guard reasonLock(m_cpuReasonMutex);
        m_cpuReason = error;
    }
    m_onCpu = true;
    return true;
}

bool MetalDevice::LostDuringWork(SceneManager& scene, bool lostBefore)
{
    if (lostBefore || m_required || !m_impl->lost.load()) return false;
    return RendersOnCpu(scene);
}

// A device lost during the GPU's work (metal::LosesDevice): its results are
// discarded and, with the automatic placement, the work is done again from
// its start with the CPU device, which renders every later scene too. An
// image then equals the CPU device's render of the same request.

std::vector<float> MetalDevice::RenderImage(SceneManager& scene, ImageRequest const& request)
{
    SetRequestView(scene, request);
    if (RendersOnCpu(scene)) return m_cpu->RenderImage(scene, request);
    const bool lostBefore = m_impl->lost.load();
    try {
        return GpuRenderDevice::RenderImage(scene, request);
    } catch (...) {
        if (!LostDuringWork(scene, lostBefore)) throw;
    }
    return m_cpu->RenderImage(scene, request);
}

void MetalDevice::RenderPass(SceneManager& scene, PassRequest const& request)
{
    m_restartAccumulation.store(false);
    const bool traces = request.traceColor || (request.tracePrimary && request.resolvePrimary);
    if (request.traceColor) SetRequestView(scene, request);
    if (traces && RendersOnCpu(scene)) return m_cpu->RenderPass(scene, request);
    const bool lostBefore = m_impl->lost.load();
    try {
        GpuRenderDevice::RenderPass(scene, request);
    } catch (...) {
        if (!LostDuringWork(scene, lostBefore)) throw;
        m_restartAccumulation.store(true);
        return;
    }
    // A failed pass returns early with part of its output: the frontend
    // starts the accumulation again (TakeAccumulationRestart), on the CPU.
    // A device that was asked for then throws.
    if (traces && (LostDuringWork(scene, lostBefore) || m_impl->lost.load()))
        m_restartAccumulation.store(true);
}

bool MetalDevice::TrimPreviews(std::chrono::milliseconds unused)
{
    const std::unique_lock lock(m_renderMutex, std::try_to_lock);
    if (!lock) return false;
    // Nothing was allocated before the setup is done.
    if (!m_impl->cardPreviewSetup.valid() ||
        m_impl->cardPreviewSetup.wait_for(std::chrono::seconds(0)) != std::future_status::ready || !m_impl->cardPreview)
        return true;
    return m_impl->cardPreview->Trim(unused);
}

bool MetalDevice::KeepsPreviews() const { return m_impl->cardPreviewUnavailable.empty() && !Unusable(); }

bool MetalDevice::RenderPreview(SceneManager& scene, PreviewRequest const& request)
{
    // The CPU device keeps no preview: the caller asks again without one.
    auto onCpu = [&] {
        if (!request.card) return m_cpu->RenderPreview(scene, request);
        request.card->reason = "the scene renders on the CPU";
        request.card->refused = true;
        return false;
    };
    SetRequestView(scene, request);
    if (RendersOnCpu(scene)) return onCpu();
    const bool lostBefore = m_impl->lost.load();
    bool rendered = false;
    try {
        rendered = GpuRenderDevice::RenderPreview(scene, request);
    } catch (...) {
        if (!LostDuringWork(scene, lostBefore)) throw;
        return onCpu();
    }
    if (LostDuringWork(scene, lostBefore)) return onCpu();
    return rendered;
}

void MetalDevice::Prepare(SceneManager& scene)
{
    if (RendersOnCpu(scene)) {
        m_cpu->Prepare(scene);
        return;
    }
    if (!m_impl->expectAovs.load()) return;
    std::lock_guard lock(m_renderMutex);
    std::string ignored; // reported by the frame that needs the variant
    (void)m_impl->prepareLightAovs(&ignored);
}

void MetalDevice::PrepareAhead(SceneManager& scene)
{
    // Not RendersOnCpu: that would bind and upload this scene in place of the
    // one rendering, under the render mutex. Nothing of the rendering state
    // is touched here but the pipelines by digest.
    if (m_onCpu.load()) return;
    auto data = gpu::BuildGpuScene(scene, /*causticPass=*/true, nullptr);
    const auto code = m_impl->layoutCode(data.mdlMaterials, /*track=*/false, nullptr);
    if (!code->success) return;
    gpu::ApplyMdlShaderCode(data, *code);
    const uint32_t features = gpu::SceneKernelFeatures(data, *code, /*minLevel=*/true) |
        gpu::ForcedKernelFeatures();
    std::string error;
    id<MTLComputePipelineState> state = nil;
    // A failure shows when the scene is prepared.
    if (m_impl->compileLayout(*code, features, false, &state, nullptr, &error) && m_impl->usesAovs)
        m_impl->compileLayout(*code, features, true, &state, nullptr, &error);
}

void MetalDevice::CancelPreparation() { m_cpu->CancelPreparation(); }

TextureStreamingStats MetalDevice::TextureStreaming() const
{
    std::lock_guard lock(m_impl->streamingMutex);
    return m_impl->streaming;
}

AccelerationStats MetalDevice::Acceleration() const
{
    AccelerationStats stats;
    stats.structuresKept = m_impl->totalKeptStructures.load();
    stats.structuresBuilt = m_impl->totalBuiltStructures.load();
    stats.topLevelBuilt = m_impl->totalTopLevelBuilt.load();
    stats.topLevelKept = m_impl->totalTopLevelKept.load();
    stats.scenePreparations = m_impl->totalScenePreparations.load();
    stats.instanceMoves = m_impl->totalInstanceMoves.load();
    stats.geometryUploads = m_impl->totalGeometryUploads.load();
    stats.bufferUploads = m_impl->totalBufferUploads.load();
    stats.lightingUploads = m_impl->totalLightingUploads.load();
    stats.environmentTableUploads = m_impl->totalEnvironmentTableUploads.load();
    stats.buffersKept = m_impl->totalBuffersKept.load();
    return stats;
}

bool MetalDevice::Unusable() const { return m_impl->lost.load(); }

bool MetalDevice::PrepareScene(SceneManager& scene, std::string* error)
{
    return m_impl->ensureScene(scene, error);
}

bool MetalDevice::SetInstant(SceneManager& scene, std::shared_ptr<const prism::motion::Layer> const& layer,
                             double time, std::string* error)
{
    std::string reason;
    try {
        if (m_impl->setInstant(scene, layer, time, &reason)) return true;
    } catch (std::exception const& failure) {
        reason = failure.what();
    }
    // The scene is prepared again only after an edit, and renders on the CPU
    // until then. A pass only logs the failure: a device that was asked for
    // throws it.
    m_impl->releaseMotion();
    m_impl->failScene(scene, reason, error);
    if (m_required)
        gpu::ThrowRenderFailure(std::string(LogPrefix()) + "cannot place the scene at its shutter time: " +
                                    m_impl->failedError, m_impl->failedError);
    return false;
}

bool MetalDevice::PrepareLightAovs(std::string* error) { return m_impl->prepareLightAovs(error); }
bool MetalDevice::ExpectLightAovs()
{
    if (m_impl->expectAovs.exchange(true)) return true;
    std::shared_ptr<const gpu::MdlShaderCode> compiling;
    uint32_t features = 0;
    {
        std::lock_guard lock(m_impl->aovCompileMutex);
        compiling = m_impl->kernelCompiling;
        features = m_impl->kernelCompilingFeatures;
    }
    if (compiling) m_impl->startAovCompile(compiling, features);
    return false;
}

GpuSceneData const& MetalDevice::Data() const { return *m_impl->data; }
uint32_t MetalDevice::MdlTextureCount() const { return m_impl->mdlTextureCount; }
void* MetalDevice::RenderBuffer(int slot, size_t bytes) { return m_impl->renderBuffer(slot, bytes).contents; }

uint64_t MetalDevice::MaxBufferBytes() const { return uint64_t(m_impl->device.maxBufferLength); }

bool MetalDevice::Dispatch(GpuFrame const& frame, uint32_t threads, double* gpuSeconds, std::string* error)
{
    return m_impl->dispatch(frame, threads, gpuSeconds, error, [this] { return StopsDispatch(); });
}

bool MetalDevice::BeginCardPreview(PreviewRequest const& request, std::string* error)
{
    return m_impl->beginCardPreview(request, error);
}
bool MetalDevice::FinishCardPreview(PreviewRequest const& request, std::string* error)
{
    return m_impl->finishCardPreview(request, error);
}

bool MetalDevice::FilterPreview(PreviewFilterRequest const& request)
{
    if (m_impl->lost.load()) return false;
    metal::MetalPreviewFilter* filter = m_impl->gpuPreviewFilter(request.wait);
    if (!filter) return false;
    std::string error;
    const bool filtered = filter->Filter(request, &error);
    if (filtered && Verbose())
        std::cerr << std::format("PrismRT Metal: preview filter {}x{}, GPU {:.2f} ms\n", request.width, request.height,
                                 filter->LastGpuMilliseconds());
    if (!filtered && !m_impl->previewFilterFailed.exchange(true))
        std::cerr << "PrismRT Metal: the preview filter failed (" << error << "); filtering on the host\n";
    return filtered;
}

std::shared_ptr<Denoiser> MetalDevice::CreateDenoiser(std::string* error)
{
#if PRISM_HAS_METAL_OIDN
    // A lost device denoises with OIDN's CPU device.
    if (!m_impl->lost.load())
        if (auto denoiser = m_impl->gpuDenoiser()) return denoiser;
#endif
    return GpuRenderDevice::CreateDenoiser(error);
}

bool MetalDevice::DenoiseAccumulation(ImageRequest const& request, std::vector<int> const& samples)
{
#if PRISM_HAS_METAL_OIDN
    // Under m_renderMutex (RenderImage): the accumulation stays in place.
    // False (RenderImage then denoises its host images on the CPU) without a
    // GPU denoiser, on a lost device, and when the GPU denoise fails.
    if (m_impl->lost.load()) return false;
    auto denoiser = m_impl->gpuDenoiser();
    if (!denoiser || denoiser->Failed()) return false;
    try {
        denoiser->DenoiseAccumulation(m_impl->buffers[kSlotAccumulation], samples, request.width, request.height,
                                      request.denoise, request.denoised);
    } catch (std::exception const& failure) {
        // The denoiser warned; a lost device is not used again.
        if (std::string_view(failure.what()).find("device lost") != std::string_view::npos)
            m_impl->markLost("the GPU denoise");
        return false;
    }
    if (request.denoiser) *request.denoiser = denoiser->Name();
    return true;
#else
    (void)request;
    (void)samples;
    return false;
#endif
}

} // namespace prism::device
