#include "metal_spirv_cross.h"

#include "integrator/cpp/hlsl_math.h"
#include "shared/prism_gpu_types.h"

#include <spirv_cross/spirv_cross_c.h>
#include <spirv_cross/spirv_msl.hpp>

#include <cctype>
#include <cstdlib>
#include <format>
#include <map>
#include <regex>
#include <sstream>

namespace prism::device::metal {

namespace {

// The declared size of the image array (SPIR-V's is unsized), large enough for
// any scene and within Metal's limit of textures a stage can access from an
// argument buffer (Metal Feature Set Tables, tier 2); only the entries the
// host writes are read.
constexpr uint32_t kImageArrayBound = 1000000;

// The SPIR-V bindings (shaders/gpu/metal_spirv/resources.hlsl) whose argument
// buffer entry is another number: the image array, which follows the samplers
// there, and the volume buffer, at Vulkan's binding.
constexpr uint32_t kImageBinding = kSlotImageBase + kSamplerCount;
constexpr uint32_t kVolumeBinding = kSlotImageBase + 1;

// `binding` at argument buffer entry `entry`.
spirv_cross::MSLResourceBinding Binding(spirv_cross::SPIRType::BaseType type, uint32_t binding, uint32_t entry,
                                        uint32_t count)
{
    spirv_cross::MSLResourceBinding b;
    b.stage = spv::ExecutionModelGLCompute;
    b.basetype = type;
    b.desc_set = 0;
    b.binding = binding;
    b.count = count;
    b.msl_buffer = b.msl_texture = b.msl_sampler = entry;
    return b;
}

// Every read of a read-only buffer other than the geometry's and the volumes'
// reloads the buffer's address from the argument buffer (a volatile pointer
// member), so Metal cannot merge reads of the same element far apart: the
// merged values stayed live in registers across the path's bounce and spilled.
// (Metal shader converter's code reloads its descriptors the same way.)
void ReloadBufferPointers(std::string* msl)
{
    static const std::regex member(R"(\n    device (type_StructuredBuffer_\w+)\* (g_\w+) \[\[id)");
    static const std::regex geometry(
        "g_(positions|normals|texcoords|tangents|indices|argumentBlocks|roData|mdlTextures|mdlTiles|bsdfData|images|volumes)");
    // Members ([[id]]) are only in the argument buffer's struct: the scan
    // stays inside it.
    size_t begin = msl->find("\nstruct spvDescriptorSetBuffer0\n{\n");
    size_t end = begin == std::string::npos ? std::string::npos : msl->find("\n};\n", begin);
    if (end == std::string::npos) begin = 0;
    std::string const& text = *msl;
    const auto first = text.cbegin() + std::ptrdiff_t(begin);
    const auto last = end == std::string::npos ? text.cend() : text.cbegin() + std::ptrdiff_t(end);
    std::string out(text.cbegin(), first);
    auto copied = first;
    for (auto it = std::sregex_iterator(first, last, member); it != std::sregex_iterator(); ++it) {
        const std::smatch& m = *it;
        out.append(copied, m[0].first);
        if (std::regex_match(m[2].str(), geometry)) out += m.str();
        else out += "\n    device " + m[1].str() + "* volatile " + m[2].str() + " [[id";
        copied = m[0].second;
    }
    out.append(copied, text.cend());
    *msl = std::move(out);
}

} // namespace

uint32_t SpirvVolumeSlot() { return kSlotImageBase + kSamplerCount; }

uint32_t SpirvImageBase() { return SpirvVolumeSlot() + 1; }

uint32_t SpirvImageArrayBound() { return kImageArrayBound; }

#ifndef PRISM_SPIRV_CROSS_BUILD_ID
#define PRISM_SPIRV_CROSS_BUILD_ID "unknown"
#endif

namespace {
// PRISM_METAL_FP_CONTRACT=on: Metal's own contraction of multiply-adds (a
// diagnostic, for measuring what keeping them apart costs).
bool KeepContraction()
{
    static const bool keep = [] {
        const char* value = std::getenv("PRISM_METAL_FP_CONTRACT");
        return value && std::string_view(value) == "on";
    }();
    return keep;
}

bool IsWordChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// Replaces every occurrence of `from` in `text`; with `word`, only where it is
// not part of a longer identifier. A plain scan: std::regex is slow over the
// megabyte of MSL a material program can translate to.
void ReplaceAll(std::string* text, std::string_view from, std::string_view to, bool word = false)
{
    std::string out;
    size_t start = 0;
    for (size_t at = text->find(from); at != std::string::npos; at = text->find(from, at + from.size())) {
        const size_t after = at + from.size();
        if (word && ((at > 0 && IsWordChar((*text)[at - 1])) || (after < text->size() && IsWordChar((*text)[after]))))
            continue;
        if (out.empty()) out.reserve(text->size() + text->size() / 16);
        out.append(*text, start, at - start);
        out += to;
        start = after;
    }
    if (start == 0) return;
    out.append(*text, start);
    *text = std::move(out);
}

// SPIRV-Cross writes `precise` (NoContraction) arithmetic through helpers kept
// out of line ("[[clang::optnone]] T spvFAdd(...)", spvFSub, spvFMul*); this
// makes them always_inline.
void InlinePreciseHelpers(std::string* msl)
{
    static constexpr std::string_view kOptnone = "[[clang::optnone]] ";
    static const std::regex helper(R"(\w+(?:<[^>\n]*>)? spvF(?:Add|Sub|Mul\w*)\()");
    std::string out;
    size_t start = 0;
    for (size_t at = msl->find(kOptnone); at != std::string::npos; at = msl->find(kOptnone, at + kOptnone.size())) {
        const size_t head = at + kOptnone.size();
        const size_t open = msl->find('(', head);
        if (open == std::string::npos || msl->find('\n', head) < open) continue;
        if (!std::regex_match(msl->begin() + head, msl->begin() + open + 1, helper)) continue;
        out.append(*msl, start, at - start);
        out += "inline __attribute__((always_inline)) ";
        start = head;
    }
    if (start == 0) return;
    out.append(*msl, start);
    *msl = std::move(out);
}

// Metal's source compiler may fuse a multiply and an add into one FMA
// (llvm.fmuladd) even in its safe math mode; DXIL, which the shader
// converter path compiles, keeps them apart, as the CPU integrator's
// code does. The fused rounding differs, and manifold walks (MNEE)
// amplify it into different paths, so the kernel keeps them apart too.
// Explicit fma() calls (HLSL mad) are unaffected.
void KeepOperationsApart(std::string* msl)
{
    if (KeepContraction()) return;
    msl->insert(0, "#pragma clang fp contract(off)\n");
    // SPIRV-Cross writes `precise` (NoContraction) arithmetic through
    // helpers kept out of line ([[clang::optnone]]) so that nothing
    // contracts them; with contraction off for the whole source they
    // can be inlined with the same results, and their arguments no
    // longer pass through the kernel's private memory.
    InlinePreciseHelpers(msl);
}
} // namespace

std::string SpirvToMslSignature()
{
    // Bump the last field when the options below change. The C API version
    // does not change with every SPIRV-Cross release, so the linked libraries'
    // digest (PRISM_SPIRV_CROSS_BUILD_ID, from CMake) names the build.
    return std::format("spirv-cross {}.{} {} msl 3.1 argument-buffers tier2 padded constant-frame reload 1 "
                       "material-functions 1 contract-{} 1 inline-precise 1 volumes 1 images {}",
                       SPVC_C_API_VERSION_MAJOR, SPVC_C_API_VERSION_MINOR, PRISM_SPIRV_CROSS_BUILD_ID,
                       KeepContraction() ? "on" : "off", kImageArrayBound);
}

bool SpirvToMsl(std::vector<uint32_t> const& spirv, std::string* msl, std::string* error)
{
    try {
        spirv_cross::CompilerMSL compiler(spirv);
        spirv_cross::CompilerMSL::Options options;
        options.platform = spirv_cross::CompilerMSL::Options::macOS;
        options.set_msl_version(3, 1);
        options.argument_buffers = true;
        options.argument_buffers_tier = spirv_cross::CompilerMSL::Options::ArgumentBuffersTier::Tier2;
        // Every binding keeps its entry (8 bytes each in tier 2) whether the
        // kernel uses it or not, so the host writes one layout for all kernels.
        options.pad_argument_buffer_resources = true;
        compiler.set_msl_options(options);
        // The argument buffer stays in the constant address space (the
        // default), which Metal reads through its constant cache; the image
        // array has a declared size, which SPIRV-Cross requires there.

        using Type = spirv_cross::SPIRType;
        // Buffers and the acceleration structure pad as buffers (Void: SPIRV-Cross's
        // padding knows buffers, images and samplers only).
        for (uint32_t slot = 0; slot < kSlotCount; ++slot)
            compiler.add_msl_resource_binding(Binding(Type::Void, slot, slot, 1));
        compiler.add_msl_resource_binding(Binding(Type::Sampler, kSlotImageBase, kSlotImageBase, kSamplerCount));
        compiler.add_msl_resource_binding(Binding(Type::Void, kVolumeBinding, SpirvVolumeSlot(), 1));
        compiler.add_msl_resource_binding(Binding(Type::Image, kImageBinding, SpirvImageBase(), kImageArrayBound));
        *msl = compiler.compile();
        // The frame record is read at one address by every thread: in the
        // constant address space Metal keeps its values in uniform registers,
        // where device memory would hold them per thread.
        const std::string frameDevice = "device type_StructuredBuffer_GpuFrame* g_frame";
        if (const size_t at = msl->find(frameDevice); at != std::string::npos)
            msl->replace(at, std::string_view("device").size(), "constant");
        // Functions SPIRV-Cross keeps out of line take the frame by reference,
        // const or not depending on the SPIRV-Cross version (the Vulkan SDK's
        // older one leaves it non-const); the frame is never written.
        ReplaceAll(msl, "const device type_StructuredBuffer_GpuFrame&", "const constant type_StructuredBuffer_GpuFrame&");
        ReplaceAll(msl, "device type_StructuredBuffer_GpuFrame&", "const constant type_StructuredBuffer_GpuFrame&");
        ReloadBufferPointers(msl);
        // The volume buffer's two declarations share one entry: SPIRV-Cross
        // makes the counters' reference from the read-only pointer, a cast
        // Metal rejects while that pointer is const.
        ReplaceAll(msl, "\n    const device type_StructuredBuffer_uint* g_volumes ",
                   "\n    device type_StructuredBuffer_uint* g_volumes ");
        KeepOperationsApart(msl);
        return true;
    } catch (std::exception const& e) {
        if (error) *error = std::format("SPIRV-Cross failed: {}", e.what());
        return false;
    }
}

bool SpirvBuffersToMsl(std::vector<uint32_t> const& spirv, uint32_t buffers, std::string* msl, std::string* error)
{
    try {
        spirv_cross::CompilerMSL compiler(spirv);
        spirv_cross::CompilerMSL::Options options;
        options.platform = spirv_cross::CompilerMSL::Options::macOS;
        options.set_msl_version(3, 1);
        compiler.set_msl_options(options);
        for (uint32_t binding = 0; binding < buffers; ++binding)
            compiler.add_msl_resource_binding(Binding(spirv_cross::SPIRType::Void, binding, binding, 1));
        *msl = compiler.compile();
        KeepOperationsApart(msl);
        return true;
    } catch (std::exception const& e) {
        if (error) *error = std::format("SPIRV-Cross failed: {}", e.what());
        return false;
    }
}

uint32_t MaterialFunctionTableSlot() { return kSlotTextureFeedback; }

std::string MslStruct(std::string const& msl, std::string const& name)
{
    const std::string head = "\nstruct " + name + "\n{\n";
    const size_t at = msl.find(head);
    if (at == std::string::npos) return {};
    const size_t end = msl.find("\n};\n", at + head.size());
    return end == std::string::npos ? std::string() : msl.substr(at + 1, end + 3 - (at + 1));
}

namespace {

// The first line where `a` and `b` differ, as "`line of a`" vs "`line of b`".
std::string FirstDifference(std::string const& a, std::string const& b)
{
    std::istringstream left(a), right(b);
    std::string l, r;
    while (true) {
        const bool hasLeft = bool(std::getline(left, l)), hasRight = bool(std::getline(right, r));
        if (!hasLeft && !hasRight) return {};
        if (!hasLeft) l = "(end)";
        if (!hasRight) r = "(end)";
        if (l != r) return std::format("`{}` vs `{}`", l, r);
    }
}

// The members of an argument buffer struct by [[id(n)]]: their type and name.
std::map<uint32_t, std::string> ArgumentBufferMembers(std::string const& structText)
{
    std::map<uint32_t, std::string> members;
    static const std::regex member(R"(^\s+(.+) \[\[id\((\d+)\)\]\];$)");
    std::istringstream lines(structText);
    for (std::string line; std::getline(lines, line);) {
        std::smatch match;
        if (std::regex_match(line, match, member)) members[uint32_t(std::stoul(match[2]))] = match[1];
    }
    return members;
}

bool IsPadding(std::string const& member) { return member.find("_pad") != std::string::npos; }

} // namespace

std::string MaterialFunctionAbiMismatch(std::string const& kernelMsl, std::string const& functionMsl)
{
    const std::string kernelCall = MslStruct(kernelMsl, "MaterialCall");
    const std::string functionCall = MslStruct(functionMsl, "MaterialCall");
    if (kernelCall.empty() || functionCall.empty()) return "no MaterialCall struct";
    if (kernelCall != functionCall) return "MaterialCall differs: " + FirstDifference(kernelCall, functionCall);
    // The functions take the kernel's argument buffer by reference but are
    // compiled against their own declaration of it: every entry must sit at
    // the same offset. Tier 2 entries are 8 bytes (a buffer address or a
    // resource ID) whatever their type, so an entry one side uses and the
    // other pads matches; the arrays and every entry both sides use must be
    // the same. The function table's entry holds the functions' call buffer
    // in their own declaration (never read: they are not kernels).
    const auto kernel = ArgumentBufferMembers(MslStruct(kernelMsl, "spvDescriptorSetBuffer0"));
    const auto function = ArgumentBufferMembers(MslStruct(functionMsl, "spvDescriptorSetBuffer0"));
    if (kernel.empty() || function.empty()) return "no argument buffer struct";
    for (auto const& [slot, member] : kernel) {
        auto other = function.find(slot);
        if (other == function.end()) return std::format("argument buffer entry {} (`{}`) is missing", slot, member);
        if (member == other->second || slot == MaterialFunctionTableSlot()) continue;
        const bool array = member.starts_with("array<") || other->second.starts_with("array<");
        if (array || (!IsPadding(member) && !IsPadding(other->second)))
            return std::format("argument buffer entry {} differs: `{}` vs `{}`", slot, member, other->second);
    }
    for (auto const& [slot, member] : function)
        if (!kernel.contains(slot)) return std::format("argument buffer entry {} (`{}`) is extra", slot, member);
    return {};
}

namespace {

// The out-of-line (SPIR-V DontInline) function `name`'s definition in
// SPIRV-Cross's MSL: [begin, end) of its text and its parameter list.
bool FindFunction(std::string const& msl, std::string const& name, size_t* begin, size_t* end, std::string* params)
{
    const std::string head = "\nvoid " + name + "(";
    const size_t at = msl.find(head);
    if (at == std::string::npos) return false;
    const size_t close = msl.find(")\n{\n", at + head.size());
    if (close == std::string::npos) return false;
    *params = msl.substr(at + head.size(), close - (at + head.size()));
    // SPIRV-Cross puts its inline attribute on the line before.
    static const std::string kInline = "\nstatic inline __attribute__((always_inline))";
    *begin = at;
    if (at >= kInline.size() && msl.compare(at - kInline.size(), kInline.size(), kInline) == 0) *begin = at - kInline.size();
    const size_t bodyEnd = msl.find("\n}\n", close);
    if (bodyEnd == std::string::npos) return false;
    *end = bodyEnd + 2;
    return true;
}

// Splits a parameter list at its top-level commas (template arguments have commas).
std::vector<std::string> SplitParameters(std::string const& params)
{
    std::vector<std::string> out;
    int depth = 0;
    std::string current;
    for (char c : params) {
        if (c == '<' || c == '(') ++depth;
        if (c == '>' || c == ')') --depth;
        if (c == ',' && depth == 0) {
            out.push_back(current);
            current.clear();
            continue;
        }
        if (!(current.empty() && c == ' ')) current += c;
    }
    if (!current.empty()) out.push_back(current);
    return out;
}

// The parameter's name (its last word).
std::string ParameterName(std::string const& parameter)
{
    const size_t at = parameter.find_last_of(" &*");
    return at == std::string::npos ? parameter : parameter.substr(at + 1);
}

// The call's struct as `MaterialCall` in every piece's MSL. SPIRV-Cross names
// a struct used in two layouts once per layout (MaterialCall, MaterialCall_1):
// the function-local one, which the table's type passes, takes the plain name.
bool NormalizeCallStruct(std::string* msl, std::string const& local)
{
    if (local == "MaterialCall") return msl->find("\nstruct MaterialCall\n{") != std::string::npos;
    ReplaceAll(msl, "MaterialCall", "PrismMaterialCallLayout", /*word=*/true);
    ReplaceAll(msl, local, "MaterialCall", /*word=*/true);
    return msl->find("\nstruct MaterialCall\n{") != std::string::npos;
}

const std::string kTableType =
    "struct spvDescriptorSetBuffer0;\n"
    "using PrismMaterialFunction = void(thread MaterialCall&, constant spvDescriptorSetBuffer0&);\n\n";

} // namespace

bool MaterialFunctionKernelMsl(std::string* msl, std::string* error)
{
    auto fail = [&](std::string const& why) {
        if (error) *error = "material function kernel: " + why;
        return false;
    };
    size_t begin = 0, end = 0;
    std::string params;
    if (!FindFunction(*msl, "prism_material_function", &begin, &end, &params))
        return fail("no prism_material_function in the MSL");
    const std::vector<std::string> parameters = SplitParameters(params);
    if (parameters.size() != 2 || parameters[1].find("MaterialCall&") == std::string::npos)
        return fail("unexpected prism_material_function parameters: " + params);
    static const std::regex callParameter(R"(thread (MaterialCall\w*)& \w+)");
    std::smatch type;
    if (!std::regex_match(parameters[1], type, callParameter))
        return fail("unexpected prism_material_function parameter: " + parameters[1]);
    const std::string slot = ParameterName(parameters[0]);
    const std::string call = ParameterName(parameters[1]);
    std::string text = msl->substr(0, begin);
    std::string rest = msl->substr(end);
    // Every call passes the argument buffer as well.
    static constexpr std::string_view kSite = "prism_material_function(";
    std::vector<size_t> closes;
    for (size_t at = rest.find(kSite); at != std::string::npos; at = rest.find(kSite, at + kSite.size())) {
        if (at > 0 && IsWordChar(rest[at - 1])) continue;
        const size_t semicolon = rest.find(';', at + kSite.size());
        if (semicolon != std::string::npos && rest[semicolon - 1] == ')') closes.push_back(semicolon - 1);
    }
    for (auto it = closes.rbegin(); it != closes.rend(); ++it) rest.insert(*it, ", spvDescriptorSet0");
    text += std::format("\nstatic inline __attribute__((always_inline))\n"
                        "void prism_material_function({}, {}, constant spvDescriptorSetBuffer0& spvDescriptorSet0)\n"
                        "{{\n    spvDescriptorSet0.g_materialFunctions[{} >> 1u]({}, spvDescriptorSet0);\n}}\n",
                        parameters[0], parameters[1], slot, call);
    text += rest;
    // The table at its entry, in place of the padding SPIRV-Cross put there.
    const std::regex padding(std::format(R"(\n    [^\n;]*\[\[id\({}\)\]\];)", MaterialFunctionTableSlot()));
    std::smatch m;
    if (!std::regex_search(text, m, padding)) return fail("no argument buffer entry for the table");
    text.replace(size_t(m.position()), size_t(m.length()),
                 std::format("\n    visible_function_table<PrismMaterialFunction> g_materialFunctions [[id({})]];",
                             MaterialFunctionTableSlot()));
    const size_t declaration = text.find("\nstruct spvDescriptorSetBuffer0\n{");
    const size_t callStruct = text.find("\nstruct " + type[1].str() + "\n{");
    if (declaration == std::string::npos || callStruct == std::string::npos || callStruct > declaration)
        return fail("MaterialCall is not declared before the argument buffer");
    if (!NormalizeCallStruct(&text, type[1].str())) return fail("no MaterialCall declaration");
    text.insert(text.find("\nstruct spvDescriptorSetBuffer0\n{") + 1, kTableType);
    *msl = std::move(text);
    return true;
}

namespace {

// The address space a declaration names (device, constant, thread,
// threadgroup), or empty.
std::string AddressSpace(std::string const& declaration)
{
    static const std::regex space(R"(\b(device|constant|threadgroup|thread)\b)");
    std::smatch match;
    return std::regex_search(declaration, match, space) ? match[1].str() : std::string();
}

} // namespace

std::string MaterialEntryAddressSpaceMismatch(std::string const& functionMsl)
{
    // The wrapper's call, the last one in the MSL, against the definition.
    static constexpr std::string_view kCall = "\n    prism_material_entry(";
    const size_t at = functionMsl.rfind(kCall);
    if (at == std::string::npos) return "no call of prism_material_entry";
    const size_t close = functionMsl.find(");", at);
    if (close == std::string::npos) return "no call of prism_material_entry";
    const std::vector<std::string> arguments =
        SplitParameters(functionMsl.substr(at + kCall.size(), close - (at + kCall.size())));
    size_t begin = 0, end = 0;
    std::string params;
    if (!FindFunction(functionMsl, "prism_material_entry", &begin, &end, &params))
        return "no prism_material_entry";
    const std::vector<std::string> parameters = SplitParameters(params);
    if (arguments.size() != parameters.size())
        return std::format("prism_material_entry takes {} parameters, the call passes {}", parameters.size(),
                           arguments.size());
    std::map<std::string, std::string> members;
    for (auto const& [slot, member] : ArgumentBufferMembers(MslStruct(functionMsl, "spvDescriptorSetBuffer0")))
        members[ParameterName(member)] = member;
    static const std::regex bufferArgument(R"(^\(\*spvDescriptorSet0\.(\w+)\)$)");
    static const std::regex local(R"(^\w+$)");
    for (size_t i = 0; i < arguments.size(); ++i) {
        std::string space;
        std::smatch match;
        if (std::regex_match(arguments[i], match, bufferArgument)) {
            auto found = members.find(match[1].str());
            if (found != members.end()) space = AddressSpace(found->second);
        } else if (std::regex_match(arguments[i], local)) {
            space = "thread";
        }
        const std::string expected = AddressSpace(parameters[i]);
        if (!space.empty() && !expected.empty() && space != expected)
            return std::format("prism_material_entry's parameter {} (`{}`) is in the {} address space, its argument "
                               "`{}` in the {} address space",
                               i, parameters[i], expected, arguments[i], space);
    }
    return {};
}

bool MaterialFunctionMsl(std::string const& entry, std::string* msl, std::string* error)
{
    auto fail = [&](std::string const& why) {
        if (error) *error = "material function " + entry + ": " + why;
        return false;
    };
    // The compute entry (last in SPIRV-Cross's output) calls the program with
    // its resources and private globals as arguments: the wrapper makes the
    // same call, its locals declared as the entry declares them, and the
    // entry is removed (left in, Metal would compile the program twice).
    const size_t kernel = msl->find("\nkernel void main0(");
    if (kernel == std::string::npos) return fail("no compute entry");
    const std::string main = msl->substr(kernel);
    static const std::regex callSite(R"(\n    prism_material_entry\(([^;]*)\);)");
    std::smatch site;
    if (!std::regex_search(main, site, callSite)) return fail("the compute entry does not call prism_material_entry");
    std::vector<std::string> arguments = SplitParameters(site[1].str());
    if (arguments.empty()) return fail("prism_material_entry takes no arguments");
    std::string locals;
    for (size_t i = 1; i < arguments.size(); ++i) {
        static const std::regex identifier(R"(\w+)");
        if (!std::regex_match(arguments[i], identifier)) continue; // a resource of the argument buffer
        const std::regex declaration("\n    [^\n;=]+ " + arguments[i] + "( = [^;\n]+)?;");
        std::smatch found;
        const std::string before = main.substr(0, size_t(site.position()));
        if (!std::regex_search(before, found, declaration))
            return fail("no declaration of the program's private " + arguments[i]);
        locals += found.str().substr(1) + "\n";
    }
    arguments[0] = "call";
    std::string call = "prism_material_entry(";
    for (size_t i = 0; i < arguments.size(); ++i) call += (i ? ", " : "") + arguments[i];
    call += ");";
    msl->resize(kernel + 1);
    size_t begin = 0, end = 0;
    std::string params;
    if (!FindFunction(*msl, "prism_material_entry", &begin, &end, &params))
        return fail("no prism_material_entry in the MSL");
    const std::vector<std::string> parameters = SplitParameters(params);
    static const std::regex callParameter(R"(thread (MaterialCall\w*)& \w+)");
    std::smatch type;
    if (parameters.empty() || !std::regex_match(parameters[0], type, callParameter))
        return fail("unexpected first parameter: " + (parameters.empty() ? std::string() : parameters[0]));
    if (!NormalizeCallStruct(msl, type[1].str())) return fail("no MaterialCall declaration");
    *msl += std::format("\n[[visible]] void {}(thread MaterialCall& call, constant spvDescriptorSetBuffer0& "
                        "spvDescriptorSet0)\n{{\n{}    {}\n}}\n",
                        entry, locals, call);
    // Metal does not convert a reference between address spaces: name the
    // argument here rather than leave it to the Metal compiler's error.
    if (const std::string mismatch = MaterialEntryAddressSpaceMismatch(*msl); !mismatch.empty()) return fail(mismatch);
    return true;
}

} // namespace prism::device::metal
