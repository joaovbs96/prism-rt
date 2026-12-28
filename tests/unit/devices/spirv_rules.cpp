// SpirvRuleViolation (device/gpu/spirv_rules.h) on small modules, and on
// what DXC makes of the shader forms the rules are about. Runs DXC only and
// opens no device; the build's shader check applies the rules to every
// Vulkan kernel.
#include "device/gpu/hlsl_compiler.h"
#include "device/gpu/shader_sources.h"
#include "device/gpu/spirv_rules.h"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace prism::device::gpu;

namespace {

int failures = 0;

void expect(std::string const& violation, const char* part, std::string const& what)
{
    const bool ok = *part ? violation.find(part) != std::string::npos : violation.empty();
    if (ok) return;
    std::cerr << "FAILED: " << what << ": \"" << violation << "\"\n";
    ++failures;
}

std::string rules(std::vector<uint32_t> words)
{
    std::vector<uint32_t> module{0x07230203u, 0x00010600u, 0u, 100u, 0u};
    module.insert(module.end(), words.begin(), words.end());
    return SpirvRuleViolation(module.data(), module.size() * 4);
}

uint32_t op(uint32_t count, uint32_t opcode) { return count << 16 | opcode; }

std::string compiled(std::string const& source, HlslStage const& stage = {})
{
    std::vector<char> spirv;
    std::string error;
    if (!CompileHlsl(source, HlslTarget::Spirv, ShaderCacheDirectory("test"), &spirv, &error, stage))
        return "does not compile: " + error;
    return SpirvRuleViolation(spirv.data(), spirv.size());
}

} // namespace

int main()
{
    const std::vector<uint32_t> decorate{op(3, 71), 7, 5300}, sample{op(7, 88), 1, 2, 7, 3, 2, 4},
        write{op(4, 99), 7, 3, 4}, isNan{op(4, 156), 1, 2, 3}, mode{op(4, 16), 1, 4461, 32};
    auto join = [](std::vector<uint32_t> a, std::vector<uint32_t> const& b) {
        a.insert(a.end(), b.begin(), b.end());
        return a;
    };
    expect(rules({}), "", "an empty module");
    expect(rules(join(decorate, sample)), "", "a marked sample");
    expect(rules(sample), "1 of 1 image accesses", "an unmarked sample");
    expect(rules(join(decorate, write)), "", "a marked write");
    expect(rules(write), "1 of 1 image accesses", "an unmarked write");
    expect(rules(isNan), "1 OpIsNan and OpIsInf", "a NaN test without the mode");
    expect(rules(join(mode, isNan)), "", "a NaN test with the mode");
    expect(rules({op(2, 17), 11}), "", "64-bit integers");
    expect(rules({op(2, 17), 10}), "64-bit floats", "64-bit floats");
    // A distance (12) that may be the infinite constant (10), less another: a test of its bits.
    const std::vector<uint32_t> distance{op(4, 43), 1, 10, 0x7f800000u, op(4, 43), 2, 11, 0x7fffffffu,
                                         op(7, 245), 1, 12, 10, 3, 4, 5};
    auto test = [](uint32_t value) { return std::vector<uint32_t>{op(4, 124), 2, 15, value, op(5, 199), 2, 16, 15, 11}; };
    expect(rules(join(distance, test(12))), "", "a test of a distance");
    expect(rules(join(join(distance, {op(5, 131), 1, 13, 12, 14}), test(13))), "1 tests for infinity",
           "a test of a difference from infinity");
    expect(rules(join(join(distance, {op(5, 131), 1, 13, 4, 14}), test(13))), "", "a test of a finite difference");
    // A loop (header 20) that adds the constant 11 to the float 13, which starts at 12, after `before`.
    auto wrap = [&](std::vector<uint32_t> const& before, std::vector<uint32_t> const& variables) {
        const std::vector<uint32_t> constants{op(4, 43), 1, 11, 0x40c90fdbu, op(4, 43), 2, 10, 0x7fffffffu};
        const std::vector<uint32_t> body{op(4, 246), 23, 22, 0, op(2, 248), 21, op(5, 129), 1, 14, 13, 11};
        return join(join(join(join(constants, before), {op(2, 248), 20}), variables), body);
    };
    const std::vector<uint32_t> angle{op(7, 245), 1, 13, 12, 19, 14, 22}, counter{op(7, 245), 2, 17, 5, 19, 18, 22};
    expect(rules(wrap({}, angle)), "1 loops that a NaN", "a loop on an untested float");
    expect(rules(wrap({op(4, 124), 2, 15, 12, op(5, 199), 2, 16, 15, 10}, angle)), "",
           "a loop on a float with a test of its bits");
    expect(rules(wrap({op(4, 43), 1, 12, 0u}, angle)), "", "a loop from a constant");
    expect(rules(wrap({}, join(angle, counter))), "", "a loop with a counter");
    expect(rules({op(9, 88), 1}), "truncated", "a truncated instruction");
    expect(SpirvRuleViolation("DXBC", 4), "not a SPIR-V module", "another format");

    // One lookup with the texture and the sampler as the kernels name them.
    const std::string resources = "[[vk::binding(0)]] Texture2D<float4> g_textures[];\n"
                                  "[[vk::binding(1)]] SamplerState g_samplers[2];\n"
                                  "[[vk::binding(2)]] RWStructuredBuffer<float4> g_out;\n";
    const std::string body = "[numthreads(8, 1, 1)] void main(uint3 id : SV_DispatchThreadID)\n{\n"
                             "    const uint i = asuint(g_out[id.x].x);\n"
                             "    g_out[id.x] = imageTexture(i).SampleGrad(imageSampler(i & 1u), g_out[id.x].yz, "
                             "(float2)0.1f, (float2)0.1f);\n}\n";
    expect(compiled(resources + "#define imageTexture(i) g_textures[NonUniformResourceIndex(i)]\n"
                                "#define imageSampler(i) g_samplers[NonUniformResourceIndex(i)]\n" + body),
           "", "a texture named by a macro");
    expect(compiled(resources + "Texture2D<float4> imageTexture(uint i) { return g_textures[NonUniformResourceIndex(i)]; }\n"
                                "SamplerState imageSampler(uint i) { return g_samplers[NonUniformResourceIndex(i)]; }\n" + body),
           "1 of 1 image accesses", "a texture returned by a function");

    // The denoiser's passes, which are compiled from this file alone.
    std::string source;
    if (LoadShaderSource("gpu/vulkan/denoise.hlsl", &source)) expect(compiled(source), "", "the denoiser's shader");
    else expect("missing", "", "the denoiser's shader source");

    // The preview's filter: the shared functions, then its entry point.
    std::string entry;
    if (LoadShaderSource("gpu/preview_filter_common.hlsl", &source) &&
        LoadShaderSource("gpu/vulkan/preview_filter.hlsl", &entry))
        expect(compiled(source + "\n" + entry), "", "the preview filter's shader");
    else expect("missing", "", "the preview filter's shader source");

    // The previews kept on the card.
    if (LoadShaderSource("gpu/vulkan/preview_present.hlsl", &source) &&
        LoadShaderSource("gpu/preview_present.hlsl", &entry))
        expect(compiled(source + "\n" + entry), "", "the shader of previews kept on the card");
    else expect("missing", "", "the shader source of previews kept on the card");

    if (failures) return 1;
    std::cout << "SPIR-V rules: ok\n";
    return 0;
}
