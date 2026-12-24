#include "spirv_rules.h"

#include <cstdint>
#include <cstring>
#include <format>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace prism::device::gpu {

namespace {

constexpr uint32_t kOpExecutionMode = 16;
constexpr uint32_t kOpCapability = 17;
constexpr uint32_t kOpConstant = 43;
constexpr uint32_t kOpDecorate = 71;
constexpr uint32_t kOpImageSampleImplicitLod = 87; // the first instruction that accesses an image
constexpr uint32_t kOpImageWrite = 99;             // the last one, without a result
constexpr uint32_t kOpBitcast = 124;
constexpr uint32_t kOpFAdd = 129;
constexpr uint32_t kOpFSub = 131;
constexpr uint32_t kOpFMul = 133;
constexpr uint32_t kOpFDiv = 136;
constexpr uint32_t kOpIsNan = 156;
constexpr uint32_t kOpIsInf = 157;
constexpr uint32_t kOpSelect = 169;
constexpr uint32_t kOpBitwiseAnd = 199;
constexpr uint32_t kOpPhi = 245;
constexpr uint32_t kOpLoopMerge = 246;
constexpr uint32_t kOpLabel = 248;
constexpr uint32_t kCapabilityFloat64 = 10;
constexpr uint32_t kDecorationNonUniform = 5300;
constexpr uint32_t kSignedZeroInfNanPreserve = 4461;
constexpr uint32_t kInfinity = 0x7f800000u;
constexpr uint32_t kAllButSign = 0x7fffffffu;

// The tests for infinity on the bits of arithmetic with an operand that may be
// an infinite constant, directly or through OpPhi and OpSelect.
size_t TestsAfterInfiniteArithmetic(std::vector<uint32_t> const& words)
{
    std::unordered_set<uint32_t> infinite, masks;
    std::unordered_map<uint32_t, std::vector<uint32_t>> copies; // a value to the phis and selects of it
    std::unordered_map<uint32_t, uint32_t> bits;                // a bitcast to its operand
    std::vector<const uint32_t*> arithmetic, ands;
    std::vector<uint32_t> open;
    for (size_t i = 5; i < words.size(); i += words[i] >> 16) {
        const uint32_t count = words[i] >> 16, opcode = words[i] & 0xffffu;
        const uint32_t* const w = &words[i];
        if (opcode == kOpConstant && count == 4) {
            if ((w[3] & kAllButSign) == kInfinity && infinite.insert(w[2]).second) open.push_back(w[2]);
            if (w[3] == kAllButSign) masks.insert(w[2]);
        } else if (opcode == kOpPhi) {
            for (uint32_t k = 3; k < count; k += 2) copies[w[k]].push_back(w[2]);
        } else if (opcode == kOpSelect && count == 6) {
            for (uint32_t k = 4; k < count; ++k) copies[w[k]].push_back(w[2]);
        } else if (opcode == kOpBitcast && count == 4) {
            bits[w[2]] = w[3];
        } else if (opcode == kOpBitwiseAnd && count == 5) {
            ands.push_back(w);
        } else if ((opcode == kOpFAdd || opcode == kOpFSub || opcode == kOpFMul || opcode == kOpFDiv) && count == 5) {
            arithmetic.push_back(w);
        }
    }
    while (!open.empty()) {
        const uint32_t value = open.back();
        open.pop_back();
        for (uint32_t copy : copies[value])
            if (infinite.insert(copy).second) open.push_back(copy);
    }
    std::unordered_set<uint32_t> results;
    for (const uint32_t* w : arithmetic)
        if (infinite.count(w[3]) || infinite.count(w[4])) results.insert(w[2]);
    const auto tested = [&](uint32_t value, uint32_t mask) {
        const auto cast = bits.find(value);
        return masks.count(mask) && cast != bits.end() && results.count(cast->second);
    };
    size_t tests = 0;
    for (const uint32_t* w : ands)
        if (tested(w[3], w[4]) || tested(w[4], w[3])) ++tests;
    return tests;
}

} // namespace

SpirvFloatLoops CountSpirvFloatLoops(const void* spirv, size_t bytes)
{
    std::vector<uint32_t> words(bytes / 4);
    std::memcpy(words.data(), spirv, words.size() * 4);
    std::unordered_map<uint32_t, const uint32_t*> phis, steps; // by result: OpPhi, OpFAdd and OpFSub
    std::unordered_map<uint32_t, uint32_t> bits;               // a bitcast to its operand
    std::unordered_set<uint32_t> constants, masks, tested;
    std::vector<const uint32_t*> block, headers; // the phis of the current block, the only phi of a loop's header
    for (size_t i = 5; i < words.size(); i += words[i] >> 16) {
        const uint32_t count = words[i] >> 16, opcode = words[i] & 0xffffu;
        if (count == 0 || i + count > words.size()) return {};
        const uint32_t* const w = &words[i];
        if (opcode == kOpConstant && count == 4) {
            constants.insert(w[2]);
            if (w[3] == kAllButSign) masks.insert(w[2]);
        } else if (opcode == kOpLabel) {
            block.clear();
        } else if (opcode == kOpPhi) {
            phis[w[2]] = w;
            block.push_back(w);
        } else if (opcode == kOpLoopMerge) {
            if (block.size() == 1) headers.push_back(block[0]);
        } else if ((opcode == kOpFAdd || opcode == kOpFSub) && count == 5) {
            steps[w[2]] = w;
        } else if (opcode == kOpBitcast && count == 4) {
            bits[w[2]] = w[3];
        } else if (opcode == kOpBitwiseAnd && count == 5) {
            for (int k : {3, 4})
                if (const auto cast = bits.find(w[k]); cast != bits.end() && masks.count(w[7 - k]))
                    tested.insert(cast->second);
        }
    }
    // The value a loop's step adds a constant to, or 0.
    const auto stepped = [&](uint32_t value) {
        const auto step = steps.find(value);
        if (step == steps.end()) return 0u;
        const uint32_t* const w = step->second;
        return constants.count(w[4]) ? w[3] : constants.count(w[3]) ? w[4] : 0u;
    };
    std::unordered_set<uint32_t> variables;
    for (const uint32_t* phi : headers)
        for (uint32_t k = 3; k < phi[0] >> 16; k += 2)
            if (stepped(phi[k]) == phi[2]) variables.insert(phi[2]);
    SpirvFloatLoops result;
    result.loops = variables.size();
    for (uint32_t variable : variables) {
        // Back through phis and the steps of such loops to the values they start from.
        std::unordered_set<uint32_t> seen{variable};
        std::vector<uint32_t> open{variable};
        bool untested = false;
        while (!open.empty()) {
            const uint32_t value = open.back();
            open.pop_back();
            if (constants.count(value) || tested.count(value)) continue;
            if (const auto phi = phis.find(value); phi != phis.end()) {
                for (uint32_t k = 3; k < phi->second[0] >> 16; k += 2)
                    if (seen.insert(phi->second[k]).second) open.push_back(phi->second[k]);
            } else if (const uint32_t from = stepped(value); variables.count(from)) {
                if (seen.insert(from).second) open.push_back(from);
            } else {
                untested = true;
            }
        }
        result.untested += untested;
    }
    return result;
}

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
    if (const size_t undefined = TestsAfterInfiniteArithmetic(words))
        violation += std::format("{}{} tests for infinity on the result of arithmetic on one",
                                 violation.empty() ? "" : "; ", undefined);
    if (const SpirvFloatLoops loops = CountSpirvFloatLoops(spirv, bytes); loops.untested)
        violation += std::format("{}{} loops that a NaN may never leave", violation.empty() ? "" : "; ",
                                 loops.untested);
    if (float64) violation += std::format("{}64-bit floats, which some devices lack", violation.empty() ? "" : "; ");
    return violation;
}

} // namespace prism::device::gpu
