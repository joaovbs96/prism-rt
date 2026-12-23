#include "spirv_rules.h"

#include <cstdint>
#include <cstring>
#include <format>
#include <unordered_set>
#include <vector>

namespace prism::device::gpu {

namespace {

constexpr uint32_t kOpExecutionMode = 16;
constexpr uint32_t kOpCapability = 17;
constexpr uint32_t kOpDecorate = 71;
constexpr uint32_t kOpImageSampleImplicitLod = 87; // the first instruction that accesses an image
constexpr uint32_t kOpImageWrite = 99;             // the last one, without a result
constexpr uint32_t kOpIsNan = 156;
constexpr uint32_t kOpIsInf = 157;
constexpr uint32_t kCapabilityFloat64 = 10;
constexpr uint32_t kDecorationNonUniform = 5300;
constexpr uint32_t kSignedZeroInfNanPreserve = 4461;

} // namespace

std::string SpirvRuleViolation(const void* spirv, size_t bytes)
{
    std::vector<uint32_t> words(bytes / 4);
    if (words.size() < 5 || bytes % 4 != 0) return "not a SPIR-V module";
    std::memcpy(words.data(), spirv, bytes);
    if (words[0] != 0x07230203u) return "not a SPIR-V module";
    // Execution modes and decorations come before the functions.
    std::unordered_set<uint32_t> nonUniform;
    bool keepsNan = false, float64 = false;
    size_t accesses = 0, unmarked = 0, tests = 0;
    for (size_t i = 5; i < words.size();) {
        const uint32_t count = words[i] >> 16, opcode = words[i] & 0xffffu;
        if (count == 0 || i + count > words.size()) return "truncated SPIR-V instruction";
        if (opcode == kOpExecutionMode && count >= 3 && words[i + 2] == kSignedZeroInfNanPreserve) keepsNan = true;
        if (opcode == kOpCapability && count >= 2 && words[i + 1] == kCapabilityFloat64) float64 = true;
        if (opcode == kOpDecorate && count >= 3 && words[i + 2] == kDecorationNonUniform)
            nonUniform.insert(words[i + 1]);
        if (opcode >= kOpImageSampleImplicitLod && opcode <= kOpImageWrite) {
            const uint32_t operand = opcode == kOpImageWrite ? 1 : 3; // after the result type and id
            if (count <= operand) return "truncated SPIR-V instruction";
            ++accesses;
            if (!nonUniform.count(words[i + operand])) ++unmarked;
        }
        if (opcode == kOpIsNan || opcode == kOpIsInf) ++tests;
        i += count;
    }
    std::string violation;
    if (unmarked)
        violation = std::format("{} of {} image accesses are not marked NonUniform (NonUniformResourceIndex, the "
                                "array access and the sample must be one expression)", unmarked, accesses);
    if (tests && !keepsNan)
        violation += std::format("{}{} OpIsNan and OpIsInf instructions that a driver may drop "
                                 "(shaders/integrator/finite.h)", violation.empty() ? "" : "; ", tests);
    if (float64) violation += std::format("{}64-bit floats, which some devices lack", violation.empty() ? "" : "; ");
    return violation;
}

} // namespace prism::device::gpu
