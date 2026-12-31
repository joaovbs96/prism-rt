// The Metal device's SPIRV-Cross path without a GPU: a scene's compute kernel
// compiles (DXC -> SPIR-V -> MSL), and the MSL argument buffer's ids are the
// entries the host writes (metal_device.mm): every buffer at its kSlot*, the
// acceleration structure at kSlotAccel, the samplers from kSlotImageBase, the
// volume buffer at SpirvVolumeSlot() and the images from SpirvImageBase(),
// after them.
//   prism_metal_spirv_cross_layout_test <scene.usda> [spheres|hair|volumes|aim|aim_sun|callables|volumes_callables|aim_callables|aim_sun_callables]
// With "spheres" the kernel must also commit procedural (sphere) candidates;
// with "hair" also curve pieces, and dispatch the scene's hair BSDFs; with
// "volumes" the kernel is a scene's with volumes and volume materials (the
// volume code reads the buffer whatever the scene holds).
// With "aim" the kernel also aims the caustic pass's light paths
// (kFeatureCausticAim), which the scene's smooth surfaces must turn on; with
// "aim_sun" it also traces them from distant lights (kFeatureCausticSun).
// With "callables" the callable layout instead (metal_device.mm
// compileSpirvCrossCallables): the kernel calls the material functions through
// the visible function table at MaterialFunctionTableSlot(), each program is a
// [[visible]] function of the table's type, both pass the same MaterialCall,
// and each program takes every argument in the address space it is passed in
// ("volumes_callables": with the kernel of a scene with volumes;
// "aim_callables", "aim_sun_callables": of one with aimed light paths).
#include "device/gpu/gpu_scene.h"
#include "device/gpu/hlsl_compiler.h"
#include "device/gpu/hlsl_fp32_rewrite.h"
#include "device/gpu/kernel_features.h"
#include "device/gpu/program_set_cache.h"
#include "device/gpu/program_set_code.h"
#include "device/gpu/shader_sources.h"
#include "device/gpu/spirv_rules.h"
#include "device/metal/metal_spirv_cross.h"
#include "shared/prism_gpu_types.h"
#include "../scene_api_test_util.h"
#include "scene/scene_manager.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <format>
#include <iostream>
#include <map>
#include <regex>
#include <string_view>

using namespace prism::device::gpu;

namespace {
int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}
// DXC (SPIR-V) and SPIRV-Cross: `source`'s MSL.
bool Translate(std::string const& source, std::string* msl, std::string* error)
{
    std::vector<char> bytes;
    if (!CompileHlsl(source, HlslTarget::SpirvOptimized, ShaderCacheDirectory("test"), &bytes, error)) return false;
    std::vector<uint32_t> spirv(bytes.size() / sizeof(uint32_t));
    std::memcpy(spirv.data(), bytes.data(), spirv.size() * sizeof(uint32_t));
    return prism::device::metal::SpirvToMsl(spirv, msl, error);
}

// The argument buffer's members ([[id]]s by name) in `msl`.
std::map<std::string, uint32_t> Members(std::string const& msl)
{
    static const std::regex member(R"(\b(g_\w+)\s*\[\[id\((\d+)\)\]\])");
    std::map<std::string, uint32_t> found;
    for (auto it = std::sregex_iterator(msl.begin(), msl.end(), member); it != std::sregex_iterator(); ++it)
        found[(*it)[1].str()] = uint32_t(std::stoul((*it)[2].str()));
    return found;
}

int Callables(std::vector<Material const*> const& materials, GpuSceneData const& data, bool volumes, bool aim, bool sun)
{
    namespace metal = prism::device::metal;
    auto set = CachedProgramShaderCode(materials);
    check(set && set->success && set->perProgram && !set->programs.empty(), "the scene has per-program code");
    if (!set || !set->success || set->programs.empty()) return 1;
    const uint64_t features = SceneKernelFeatures(data, *set, /*textureFeedback=*/false) |
        (volumes ? uint64_t(kFeatureVolumes | kFeatureVolumeMaterials) : 0u);
    check(((features & kFeatureCausticAim) != 0u) == aim, "the kernel of a scene to aim at, and no other, aims");
    check(((features & kFeatureCausticSun) != 0u) == sun, "the kernel of a scene with a distant light, and no other, traces from it");
    std::string error, kernel, kernelMsl;
    check(AssembleShader("gpu/kernel.hlsl", {"gpu/metal_spirv"}, std::string(), &kernel, &error, /*costProfile=*/false,
                         volumes),
          "kernel: " + error);
    kernel = "#define PRISM_CALL_MATERIALS 1\n#define PRISM_MATERIAL_FUNCTIONS 1\n" + KernelFeatureDefines(features) + kernel;
    check(Translate(kernel, &kernelMsl, &error) && metal::MaterialFunctionKernelMsl(&kernelMsl, &error),
          "the material-calling kernel translates: " + error);
    const std::string table = std::format("visible_function_table<PrismMaterialFunction> g_materialFunctions [[id({})]]",
                                          metal::MaterialFunctionTableSlot());
    check(kernelMsl.find(table) != std::string::npos, "the kernel's argument buffer has the function table");
    check(kernelMsl.find("spvDescriptorSet0.g_materialFunctions[") != std::string::npos,
          "the kernel calls through the table");
    const std::map<std::string, uint32_t> kernelMembers = Members(kernelMsl);
    const auto grids = kernelMembers.find("g_volumes");
    check(volumes ? grids != kernelMembers.end() && grids->second == metal::SpirvVolumeSlot()
                  : grids == kernelMembers.end(),
          "the volume buffer is in the kernels of scenes with volumes only, at the host's entry");
    static const std::regex site(R"(prism_material_function\(([^;]*)\);)");
    size_t sites = 0;
    for (auto it = std::sregex_iterator(kernelMsl.begin(), kernelMsl.end(), site); it != std::sregex_iterator(); ++it) {
        ++sites;
        check((*it)[1].str().ends_with("spvDescriptorSet0"), "a call passes the argument buffer: " + it->str());
    }
    check(sites > 0, "the kernel calls material functions");
    const std::string callStruct = metal::MslStruct(kernelMsl, "MaterialCall");
    check(!callStruct.empty(), "the kernel declares MaterialCall");
    const std::string fusedLights = (features & kFeatureFusedLights) != 0u ? "#define PRISM_FUSED_LIGHTS 1\n" : "";
    for (size_t p = 0; p < set->programs.size(); ++p) {
        std::string fp32, body, msl;
        check(RewriteHlslToFp32(set->programs[p]->code, &fp32, &error) &&
                  AssembleShader("gpu/metal_spirv/material_function.hlsl", {"gpu/metal_spirv"}, fp32, &body, &error),
              "program source: " + error);
        body = "#define PRISM_MDL_PROGRAM_TABLES 1\n#define PRISM_MATERIAL_CALL_WHOLE 1\n" + fusedLights +
            std::format("#define PRISM_FEATURE_TEXTURE_SPACES {}\n", std::max(1u, set->programs[p]->textureSpaces)) +
            body;
        const std::string entry = std::format("material_test{}", p);
        bool ok = Translate(body, &msl, &error);
        // PRISM_MSL_DUMP=<directory>: each program's MSL before the wrapper, for diagnosis.
        if (const char* dump = std::getenv("PRISM_MSL_DUMP"); ok && dump)
            std::ofstream(std::filesystem::path(dump) / (entry + ".metal")) << msl;
        ok = ok && metal::MaterialFunctionMsl(entry, &msl, &error);
        check(ok, "program " + std::to_string(p) + " translates: " + error);
        if (!ok) continue;
        check(msl.find("[[visible]] void " + entry +
                       "(thread MaterialCall& call, constant spvDescriptorSetBuffer0& spvDescriptorSet0)") !=
                  std::string::npos,
              "program " + std::to_string(p) + " is a visible function of the table's type");
        check(msl.find("kernel void") == std::string::npos, "program " + std::to_string(p) + " has no kernel");
        const std::string mismatch = metal::MaterialFunctionAbiMismatch(kernelMsl, msl);
        check(mismatch.empty(), "program " + std::to_string(p) + " shares the kernel's MaterialCall and argument "
                                "buffer layout: " + mismatch);
        if (p == 0) {
            // The check sees a changed call struct and a changed argument buffer entry.
            std::string call = msl;
            const std::string head = "\nstruct MaterialCall\n{\n";
            call.insert(call.find(head) + head.size(), "    float extra;\n");
            check(!metal::MaterialFunctionAbiMismatch(kernelMsl, call).empty(), "a changed MaterialCall is caught");
            const std::string arguments = std::regex_replace(msl, std::regex(R"(array<sampler, \d+>)"),
                                                             "array<sampler, 1>");
            check(arguments != msl && !metal::MaterialFunctionAbiMismatch(kernelMsl, arguments).empty(),
                  "a changed argument buffer entry is caught");
            // The frame entry is in the constant address space: a parameter
            // taking it from device memory is caught.
            const std::string frame = std::regex_replace(
                msl, std::regex(R"((const )?constant type_StructuredBuffer_GpuFrame& g_frame)"),
                "device type_StructuredBuffer_GpuFrame& g_frame");
            check(frame != msl && !metal::MaterialEntryAddressSpaceMismatch(frame).empty(),
                  "a frame parameter in another address space is caught");
        }
        const std::string spaces = metal::MaterialEntryAddressSpaceMismatch(msl);
        check(spaces.empty(), "program " + std::to_string(p) + " takes each argument in its address space: " + spaces);
        for (auto const& [name, id] : Members(msl))
            if (name == "g_textures") check(id == metal::SpirvImageBase(), "program " + std::to_string(p) + " images");
            else if (name == "g_samplers") check(id == kSlotImageBase, "program " + std::to_string(p) + " samplers");
    }
    if (failures) return 1;
    std::cout << std::format("Metal SPIRV-Cross callables: kernel with {} call sites, {} material functions, "
                             "all checks passed\n", sites, set->programs.size());
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::cerr << "usage: prism_metal_spirv_cross_layout_test <scene.usda> "
                     "[spheres|hair|volumes|aim|aim_sun|callables|volumes_callables|aim_callables|aim_sun_callables]\n";
        return 2;
    }
    const bool hair = argc > 2 && std::string_view(argv[2]) == "hair";
    const bool spheres = hair || (argc > 2 && std::string_view(argv[2]) == "spheres");
    const bool volumes = argc > 2 && std::string_view(argv[2]).starts_with("volumes");
    const bool aim = argc > 2 && std::string_view(argv[2]).starts_with("aim");
    const bool sun = argc > 2 && std::string_view(argv[2]).starts_with("aim_sun");
    const bool callables = argc > 2 && std::string_view(argv[2]).ends_with("callables");
    const prism::Renderer renderer(prism::test::TestRendererOptions());
    prism::Scene api = renderer.createScene();
    SceneManager& scene = prism::test::LoadUsd(api, argv[1]);
    if (aim) scene.causticPassMode = prism::CausticPassMode::On;
    GpuSceneData data = BuildGpuScene(scene, /*causticPass=*/true, nullptr);
    std::vector<Material const*> materials(data.mdlMaterials.begin(), data.mdlMaterials.end());
    if (callables) return Callables(materials, data, volumes, aim, sun);
    std::string why, error;
    // The Metal device's compute kernel layout (programs translated alone).
    std::shared_ptr<const MdlShaderCode> code = CachedProgramKernelCode(materials, &why);
    check(code && code->success, "kernel code: " + why);
    if (!code || !code->success) return 1;
    const uint64_t features = SceneKernelFeatures(data, *code, /*textureFeedback=*/false) |
        (volumes ? uint64_t(kFeatureVolumes | kFeatureVolumeMaterials) : 0u);
    check(((features & kFeatureCausticAim) != 0u) == aim, "the kernel of a scene to aim at, and no other, aims");
    check(((features & kFeatureCausticSun) != 0u) == sun, "the kernel of a scene with a distant light, and no other, traces from it");
    std::string mdlCode, source;
    check(RewriteHlslToFp32(code->code, &mdlCode, &error) &&
              AssembleShader("gpu/kernel.hlsl", {"gpu/metal_spirv"}, mdlCode, &source, &error, /*costProfile=*/false,
                             volumes),
          "kernel source: " + error);
    source = KernelFeatureDefines(features) + source;
    if (hair)
        check((features & kFeatureCurves) != 0u && source.find("#define PRISM_HAIR_PROGRAMS 1") != std::string::npos &&
                  source.find("prism_mdl_hair_sample(uint program") != std::string::npos,
              "the kernel traces curves and dispatches hair BSDFs");
    if (code->form != prism::material::ProgramForm::HlslSource) source = "#define PRISM_MDL_PROGRAM_TABLES 1\n" + source;
    std::vector<char> bytes;
    const bool compiled = CompileHlsl(source, HlslTarget::SpirvOptimized, ShaderCacheDirectory("test"), &bytes, &error);
    check(compiled && bytes.size() > 1000, "kernel compiles to SPIR-V: " + error);
    if (!compiled) return 1;
    std::vector<uint32_t> spirv(bytes.size() / sizeof(uint32_t));
    std::memcpy(spirv.data(), bytes.data(), spirv.size() * sizeof(uint32_t));
    if (hair) {
        const SpirvFloatLoops loops = CountSpirvFloatLoops(bytes.data(), bytes.size());
        check(loops.loops > 0 && loops.untested == 0, "the kernel tests an angle for NaN before it wraps it in a loop");
    }
    std::string msl;
    check(prism::device::metal::SpirvToMsl(spirv, &msl, &error), "SPIR-V translates to MSL: " + error);

    // The host's entries (metal_device.mm writeHeap's argument buffer).
    const std::map<std::string, uint32_t> expected = {
        {"g_frame", kSlotFrame},
        {"g_scene", kSlotAccel},
        {"g_positions", kSlotPositions},
        {"g_normals", kSlotNormals},
        {"g_texcoords", kSlotTexcoords},
        {"g_tangents", kSlotTangents},
        {"g_indices", kSlotIndices},
        {"g_prototypes", kSlotPrototypes},
        {"g_instances", kSlotInstances},
        {"g_primitiveMaterials", kSlotPrimitiveMaterials},
        {"g_materials", kSlotMaterials},
        {"g_legacyTextures", kSlotLegacyTextures},
        {"g_spheres", kSlotSpheres},
        {"g_environment", kSlotEnvironment},
        {"g_envTexelPdf", kSlotEnvTexelPdf},
        {"g_envRowStart", kSlotEnvRowStart},
        {"g_envColumnStart", kSlotEnvColumnStart},
        {"g_argumentBlocks", kSlotArgumentBlocks},
        {"g_roData", kSlotRoData},
        {"g_mdlTextures", kSlotMdlTextures},
        {"g_mdlTiles", kSlotMdlTiles},
        {"g_bsdfData", kSlotBsdfData},
        {"g_images", kSlotImages},
        {"g_pixels", kSlotPixels},
        {"g_rng", kSlotRng},
        {"g_output", kSlotOutput},
        {"g_accumulation", kSlotAccumulation},
        {"g_lights", kSlotLights},
        {"g_lightAlias", kSlotLightAlias},
        {"g_primvarValues", kSlotPrimvarValues},
        {"g_primvarDirectory", kSlotPrimvarDirectory},
        {"g_samplers", kSlotImageBase},
        {"g_volumes", prism::device::metal::SpirvVolumeSlot()},
        // The same entry: SPIRV-Cross lists the second declaration in a comment.
        {"g_volumeCounters", prism::device::metal::SpirvVolumeSlot()},
        {"g_textures", prism::device::metal::SpirvImageBase()},
    };
    check(prism::device::metal::SpirvVolumeSlot() == kSlotImageBase + kSamplerCount &&
              prism::device::metal::SpirvImageBase() == prism::device::metal::SpirvVolumeSlot() + 1,
          "the volume buffer follows the samplers, the images the volume buffer");
    if (volumes) {
        check(msl.find("atomic_fetch_add_explicit(") != std::string::npos, "the kernel counts its volume lookups");
        check(msl.find("const device type_StructuredBuffer_uint* g_volumes") == std::string::npos,
              "the volume buffer's pointer is writable, for the counters");
    }
    static const std::regex member(R"(\b(g_\w+)\s*\[\[id\((\d+)\)\]\])");
    std::map<std::string, uint32_t> found;
    for (auto it = std::sregex_iterator(msl.begin(), msl.end(), member); it != std::sregex_iterator(); ++it)
        found[(*it)[1].str()] = uint32_t(std::stoul((*it)[2].str()));
    for (auto const& [name, id] : found) {
        auto e = expected.find(name);
        check(e != expected.end(), "an argument buffer member the host does not write: " + name);
        if (e != expected.end())
            check(e->second == id, std::format("{} at id {}, the host writes it at {}", name, id, e->second));
    }
    check((found.count("g_volumes") != 0) == volumes, "the volume buffer is in the kernels of scenes with volumes only");
    for (const char* name : {"g_frame", "g_scene", "g_samplers", "g_textures", "g_output"})
        check(found.count(name) != 0, std::string("the kernel's argument buffer has ") + name);
    check(msl.find("intersection_query<") != std::string::npos, "ray queries are Metal intersection queries");
    if (spheres)
        check(msl.find("commit_bounding_box_intersection(") != std::string::npos &&
                  msl.find("get_candidate_intersection_type()") != std::string::npos,
              "sphere candidates are committed as bounding-box intersections");
    if (failures) return 1;
    std::cout << std::format("Metal SPIRV-Cross layout: {} argument buffer members, all checks passed\n",
                             found.size());
    return 0;
}
