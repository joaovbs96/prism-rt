// The shader pack (src/device/gpu/shader_pack.h): what is written is read
// back, damage is a miss of the shaders it hits, the key follows the source and DXC's options and
// nothing of the machine, a PRISM_DXC of the user's turns the pack off, and
// the device's own raygen sources for common scenes are in the pack's list
// (src/device/vulkan/packed_shaders.h) and are found without DXC. No device.
//   prism_shader_pack_test <scratch directory> [<pack of the build>]
#include "core/utf8_path.h"
#include "device/gpu/kernel_features.h"
#include "device/gpu/shader_pack.h"
#include "material/program/gpu_program_code.h"
#ifdef PRISM_HAS_VULKAN
#include "device/vulkan/packed_shaders.h"
#include "device/vulkan/vulkan_speculation.h"
#include "scene/volume_grid.h"
#endif

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace prism::device::gpu;
namespace fs = std::filesystem;
int failures = 0;

void check(bool condition, std::string const& message)
{
    if (condition) return;
    std::cerr << "FAILED: " << message << '\n';
    ++failures;
}

void SetVariable(const char* name, const char* value)
{
#ifdef _WIN32
    _wputenv_s(prism::Utf8Path(name).c_str(), prism::Utf8Path(value).c_str());
#else
    setenv(name, value, 1);
#endif
}

std::vector<char> Bytes(std::string const& text) { return {text.begin(), text.end()}; }

std::vector<char> ReadAll(fs::path const& file)
{
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void WriteAll(fs::path const& file, std::vector<char> const& bytes)
{
    std::ofstream(file, std::ios::binary).write(bytes.data(), std::streamsize(bytes.size()));
}

void CheckFile(fs::path const& scratch)
{
    const fs::path file = scratch / "written.pack";
    const std::vector<char> first(100000, 'a'), second = Bytes("second shader");
    std::string error;
    check(WriteShaderPack(file, "a compiler", {{"one", first, 0}, {"two", second, 1}}, &error),
          "the pack is written: " + error);
    const ShaderPack pack(file);
    std::vector<char> bytes;
    check(pack.error().empty() && pack.size() == 2 && pack.note() == "a compiler", "the pack is read");
    check(!pack.problem().empty(), "a pack of another compiler is not used");
    const fs::path own = scratch / "own.pack";
    check(WriteShaderPack(own, PackCompiler(), {{"one", first, 0}}, &error) && ShaderPack(own).problem().empty(),
          "a pack of the build's compiler is used");
    check(pack.find("one", &bytes) && bytes == first, "the first entry comes back");
    check(pack.find("two", &bytes) && bytes == second, "the second entry comes back");
    check(!pack.find("three", &bytes), "an unknown key misses");

    // The last bytes belong to the second entry.
    std::vector<char> damaged = ReadAll(file);
    damaged.back() = char(damaged.back() ^ 0x55);
    WriteAll(scratch / "damaged.pack", damaged);
    const ShaderPack broken(scratch / "damaged.pack");
    check(broken.find("one", &bytes) && bytes == first, "an entry beside a damaged one is found");
    bool entryDamaged = false;
    check(!broken.find("two", &bytes, &entryDamaged) && entryDamaged, "a damaged entry misses and says so");
    check(!broken.find("three", &bytes, &entryDamaged) && !entryDamaged, "an unknown key is not damage");

    std::vector<char> cut = ReadAll(file);
    cut.resize(40);
    WriteAll(scratch / "cut.pack", cut);
    check(ShaderPack(scratch / "cut.pack").size() == 0 && !ShaderPack(scratch / "cut.pack").error().empty(),
          "a file that ends early is no pack");
    std::vector<char> other = ReadAll(file);
    other[15] = '9';
    WriteAll(scratch / "other.pack", other);
    const ShaderPack newer(scratch / "other.pack");
    check(newer.size() == 0 && newer.problem().find("version 9") != std::string::npos,
          "a file of another version is no pack, and problem() names it: " + newer.problem());
    // The first format: no digest, and each shader by itself.
    WriteAll(scratch / "old.pack", Bytes(std::string("PRISMSHADERPACK1") + std::string("\1\0\0\0n\0\0\0\0", 9)));
    const ShaderPack old(scratch / "old.pack");
    check(old.size() == 0 && old.problem().find("version 1") != std::string::npos,
          "a file of the first version is no pack, and problem() names it: " + old.problem());
    other[15] = char(0xD5);
    WriteAll(scratch / "other.pack", other);
    check(ShaderPack(scratch / "other.pack").problem() == "it is damaged", "a damaged version is not printed");
    WriteAll(scratch / "text.pack", Bytes("no shader pack at all"));
    check(!ShaderPack(scratch / "text.pack").problem().empty(), "another file is no pack");
    check(!ShaderPack(scratch / "missing.pack").error().empty(), "a missing file is no pack");
}

// A pack's head, to write one that is wrong but whole.
struct Head {
    std::vector<char> file;
    size_t start = 0, bytes = 0; // of the head in the file

    template<class T> T number(size_t at) const
    {
        T value;
        std::memcpy(&value, file.data() + at, sizeof(value));
        return value;
    }
    explicit Head(fs::path const& pack) : file(ReadAll(pack))
    {
        start = 16 + 8 + 4; // the magic, the digest, the head's size
        bytes = number<uint32_t>(start - 4);
    }
    size_t frames() const { return start + 4 + number<uint32_t>(start); }
    // Offset, packed size, size.
    size_t frame(uint32_t index) const { return frames() + 4 + 16 * size_t(index); }
    // Frame, position, size.
    size_t entry(uint32_t index) const
    {
        size_t at = frame(number<uint32_t>(frames())) + 4;
        for (;; --index) {
            at += 4 + number<uint32_t>(at);
            if (index == 0) return at;
            at += 12;
        }
    }
    template<class T> std::vector<char> with(size_t at, T value, bool digest = true) const
    {
        std::vector<char> changed = file;
        std::memcpy(changed.data() + at, &value, sizeof(value));
        if (digest) {
            uint64_t sum = 1469598103934665603ull;
            for (size_t i = start; i < start + bytes; ++i) sum = (sum ^ (unsigned char)changed[i]) * 1099511628211ull;
            std::memcpy(changed.data() + 16, &sum, sizeof(sum));
        }
        return changed;
    }
};

// Shaders that are nearly the same, in one frame.
void CheckGroups(fs::path const& scratch)
{
    std::vector<char> shader(200000);
    uint32_t state = 1;
    for (char& byte : shader) byte = char((state = state * 1664525u + 1013904223u) >> 24);
    std::vector<ShaderPackEntry> entries;
    for (size_t i = 0; i < 7; ++i) {
        std::vector<char> variant = shader;
        variant.resize(shader.size() - 1000 * i);
        variant[100 * i] = char(i);
        entries.push_back({"shader " + std::to_string(i), variant, i < 6 ? 9 - i % 2 : 3});
    }
    std::string error;
    const fs::path file = scratch / "groups.pack", again = scratch / "groups_again.pack", apart = scratch / "apart.pack";
    check(WriteShaderPack(file, PackCompiler(), entries, &error) && WriteShaderPack(again, PackCompiler(), entries, &error),
          "a pack with groups is written: " + error);
    check(ReadAll(file) == ReadAll(again), "the same entries give the same file");
    const ShaderPack pack(file);
    check(pack.problem().empty() && pack.size() == entries.size() && pack.intact(), "it is read");
    std::vector<char> bytes;
    for (ShaderPackEntry const& entry : entries)
        check(pack.find(entry.key, &bytes) && bytes == entry.bytes, entry.key + " comes back");
    std::vector<ShaderPackEntry> single = entries;
    for (size_t i = 0; i < single.size(); ++i) single[i].group = i;
    check(WriteShaderPack(apart, PackCompiler(), single, &error) && fs::file_size(file) * 2 < fs::file_size(apart),
          "a group's shaders share what they have in common");

    // Several threads.
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    for (int thread = 0; thread < 8; ++thread)
        threads.emplace_back([&, thread] {
            std::vector<char> found;
            for (size_t i = 0; i < 40; ++i) {
                ShaderPackEntry const& entry = entries[(i + size_t(thread)) % entries.size()];
                if (!pack.find(entry.key, &found) || found != entry.bytes) ++wrong;
            }
        });
    for (std::thread& thread : threads) thread.join();
    check(wrong == 0, "several threads find the shaders");

    // Damage in the first frame, and a frame that has another size than the head says: only its shaders miss.
    const Head head(file);
    auto lost = [&](std::vector<char> const& changed, std::string const& what) {
        WriteAll(scratch / "lost.pack", changed);
        const ShaderPack broken(scratch / "lost.pack");
        check(broken.problem().empty() && !broken.intact(), what + ": the rest is used, and the check says so");
        for (ShaderPackEntry const& entry : entries) {
            const bool inside = entry.group == entries[0].group;
            bool damaged = false;
            const bool found = broken.find(entry.key, &bytes, &damaged);
            check(found != inside && damaged == inside && (inside ? bytes.empty() : bytes == entry.bytes),
                  what + ": " + entry.key);
        }
    };
    const size_t first = head.start + head.bytes + size_t(head.number<uint64_t>(head.frame(0)));
    lost(head.with(first + 5000, char(head.file[first + 5000] ^ 0x55)), "a damaged frame");
    lost(head.with(first, char(0)), "a frame without its start");
    lost(head.with(head.frame(0) + 12, head.number<uint32_t>(head.frame(0) + 12) + 1), "a wrong frame size");
    lost(head.with(head.frame(0) + 8, head.number<uint32_t>(head.frame(0) + 8) - 1), "a frame cut in the head");

    // What the head cannot say: no pack.
    auto refused = [&](std::vector<char> const& changed, std::string const& what) {
        WriteAll(scratch / "refused.pack", changed);
        const ShaderPack broken(scratch / "refused.pack");
        check(broken.size() == 0 && !broken.problem().empty() && !broken.find(entries[0].key, &bytes), what);
    };
    const size_t entry = head.entry(2);
    const uint32_t frameBytes = head.number<uint32_t>(head.frame(0) + 12);
    refused(head.with(entry, head.number<uint32_t>(head.frames())), "a frame number past the last");
    refused(head.with(entry, ~uint32_t(0)), "a frame number far past the last");
    refused(head.with(entry + 4, frameBytes + 1), "a position past the frame");
    refused(head.with(entry + 4, frameBytes - 1), "a shader that ends after its frame");
    refused(head.with(entry + 8, ~uint32_t(0)), "a shader size past the frame");
    refused(head.with(head.frame(1), uint64_t(head.file.size())), "a frame that starts after the file");
    refused(head.with(head.frame(1), ~uint64_t(0)), "a frame offset that wraps around");
    refused(head.with(head.frame(1) + 8, ~uint32_t(0)), "a frame that ends after the file");
    refused(head.with(head.frame(1) + 12, ~uint32_t(0)), "a frame too large to unpack");
    refused(head.with(head.frames(), ~uint32_t(0)), "too many frames");
    refused(head.with(head.frame(head.number<uint32_t>(head.frames())), ~uint32_t(0)), "too many shaders");
    refused(head.with(head.start, ~uint32_t(0)), "a note without an end");
    // Whole numbers, but not the ones that were written.
    refused(head.with(entry + 4, head.number<uint32_t>(entry + 4) + 4, false), "a changed position");
    refused(head.with(head.start - 4, uint32_t(head.bytes - 1), false), "a changed head size");
    for (size_t size : {size_t(3), size_t(15), size_t(16), size_t(18), size_t(30), head.start, head.start + head.bytes / 2,
                        head.start + head.bytes, head.file.size() - 1}) {
        std::vector<char> cut = head.file;
        cut.resize(size);
        refused(cut, "a file cut after " + std::to_string(size) + " bytes");
    }
}

// What the package checks read (ShaderPackStatus).
void CheckStatus(fs::path const& scratch)
{
    const HlslStage library{"lib_6_6", ""};
    const std::string source = "void main() {}\n", key = HlslPackKey(source, HlslTarget::Spirv, library);
    const std::vector<char> bytes(1000, 'a');
    const fs::path file = scratch / "status.pack";
    std::string error;
    auto status = [&](std::string const& compiler) {
        check(WriteShaderPack(file, compiler, {{key, bytes, 0}, {"other", bytes, 1}}, &error),
              "the pack is written: " + error);
        return ShaderPackStatus(file, source, library);
    };
    check(status(PackCompiler() + ".1").starts_with("not used"), "another version of DXC is refused");
    check(status(PackCompiler()) == std::format("2 shaders ({})", PackCompiler()), "a pack of the build's compiler is accepted");
    check(ShaderPackStatus(file, source + "// edited\n", library).starts_with("not used"), "a pack of other shaders is refused");
    std::vector<char> damaged = ReadAll(file);
    damaged.back() = char(damaged.back() ^ 0x55);
    WriteAll(file, damaged);
    check(ShaderPackStatus(file, source, library).starts_with("not used"), "a damaged pack is refused");
    check(ShaderPackStatus(scratch / "missing.pack", source, library).starts_with("not used"), "a missing pack is refused");
    check(ShaderPackStatus({}, source, library) == "none", "no pack");
}

void CheckKept(fs::path const& scratch)
{
    const HlslStage library{"lib_6_6", ""};
    const fs::path kept = KeptShaderFile(scratch, "key", library);
    check(kept == KeptShaderFile(scratch, "key", library, PackCompiler()), "a kept shader is found again");
    check(kept != KeptShaderFile(scratch, "another key", library), "another shader is kept apart");
    check(kept != KeptShaderFile(scratch, "key", library, "another version"), "another version of DXC keeps its own");
}

void CheckKey()
{
    const std::string source = "#define A 1\nvoid main() {}\n";
    const HlslStage library{"lib_6_6", ""};
    const std::string key = HlslPackKey(source, HlslTarget::Spirv, library);
    check(HlslPackKey("#define A 1\r\nvoid main() {}\r\n", HlslTarget::Spirv, library) == key,
          "line endings do not change the key");
    check(HlslPackKey("#define A 2\nvoid main() {}\n", HlslTarget::Spirv, library) != key, "a define changes the key");
    check(HlslPackKey(source, HlslTarget::Spirv) != key, "the stage changes the key");
    check(HlslPackKey(source, HlslTarget::SpirvOptimized, library) != key, "the target changes the key");
    HlslStage options = library;
    options.options = "-Zi";
    check(HlslPackKey(source, HlslTarget::Spirv, options) != key, "an option changes the key");
    SetVariable("PRISM_DXC", "another/dxc");
    SetVariable("PRISM_DXC_MEMORY_MIB", "777");
    check(HlslPackKey(source, HlslTarget::Spirv, library) == key, "the machine's DXC and memory do not change the key");
    SetVariable("PRISM_DXC_MEMORY_MIB", "");
}

// With characters inside and outside the Windows code page.
fs::path NonAsciiFolder(fs::path const& scratch)
{
    const fs::path folder = scratch / u8"paquet \u00e9 \u5834\u9762";
    fs::create_directories(folder);
    return folder;
}

void CheckChoice(fs::path const& scratch)
{
    const std::string dxc = prism::Utf8(scratch / "dxc"), users = prism::Utf8(scratch / "users_dxc");
    WriteAll(scratch / "dxc", Bytes("dxc"));
    WriteAll(scratch / "users_dxc", Bytes("another"));
    const fs::path directory = scratch / "library";
    fs::create_directories(directory);
    std::error_code ignored;
    fs::remove(directory / "prism_shaders.pack", ignored);
    check(ShaderPackFile(nullptr, nullptr, nullptr, dxc.c_str(), directory).empty(), "a library without a pack has none");
    WriteAll(directory / "prism_shaders.pack", Bytes("pack"));
    const fs::path file = directory / "prism_shaders.pack";
    check(ShaderPackFile(nullptr, nullptr, nullptr, dxc.c_str(), directory) == file, "the pack beside the library is used");
    check(ShaderPackFile(nullptr, dxc.c_str(), nullptr, dxc.c_str(), directory) == file,
          "also with PRISM_DXC naming the build's DXC");
    check(ShaderPackFile(nullptr, nullptr, dxc.c_str(), nullptr, directory) == file, "a package's DXC keeps it");
    check(ShaderPackFile(nullptr, dxc.c_str(), dxc.c_str(), nullptr, directory) == file,
          "also with PRISM_DXC naming the package's DXC");
    check(ShaderPackFile(nullptr, users.c_str(), dxc.c_str(), nullptr, directory).empty(),
          "another PRISM_DXC turns a package's off");
    check(ShaderPackFile(nullptr, users.c_str(), nullptr, dxc.c_str(), directory).empty(), "another PRISM_DXC turns it off");
    check(ShaderPackFile(nullptr, users.c_str(), nullptr, nullptr, directory).empty(), "also where the build names no DXC");
    check(ShaderPackFile("0", nullptr, nullptr, dxc.c_str(), directory).empty(), "PRISM_SHADER_PACK=0 turns it off");
    check(ShaderPackFile("named.pack", users.c_str(), nullptr, nullptr, directory) == fs::path("named.pack"),
          "PRISM_SHADER_PACK names a file");
}

// A package's DXC, which PRISM_DXC_DEFAULT names in the environment.
void CheckPackagedDxc(fs::path const& scratch)
{
    const std::string dxc = prism::Utf8(NonAsciiFolder(scratch) / "dxc");
    WriteAll(NonAsciiFolder(scratch) / "dxc", Bytes("dxc"));
    SetVariable("PRISM_DXC", "");
    SetVariable("PRISM_DXC_DEFAULT", dxc.c_str());
    check(HlslCompilerSignature(HlslTarget::Spirv).starts_with(dxc + " "), "a package's DXC in a non-ASCII folder is run");
    SetVariable("PRISM_DXC_DEFAULT", "");
}

// Shader variants that differ only in a kernel feature above bit 31 have their own names, keys and pack entries.
void CheckWideFeatures(fs::path const& scratch)
{
    check(KernelFeatureText(kAllKernelFeatures) == "e3ffffff" && KernelFeatureText(0u) == "0",
          "the text of features up to bit 31");
    const HlslStage stage{"lib_6_6", ""};
    std::vector<ShaderPackEntry> entries;
    std::set<std::string> keys;
    for (uint64_t above : {uint64_t(0), uint64_t(1) << 32, uint64_t(1) << 40, uint64_t(1) << 63}) {
        const uint64_t features = kAllKernelFeatures | above;
        MdlShaderCode code;
        code.kernelFeatures = features;
        const std::string text = KernelFeatureText(code.kernelFeatures);
        check(std::stoull(text, nullptr, 16) == features, text + " names every kernel feature");
        const std::string key = HlslPackKey("// kernel features " + text + "\n", HlslTarget::Spirv, stage);
        check(keys.insert(key).second, text + " has its own key");
        entries.push_back({key, Bytes(text), entries.size() / 2});
    }
    std::string error;
    const fs::path file = scratch / "wide_features.pack";
    check(WriteShaderPack(file, "a compiler", entries, &error), "the pack of wide features is written: " + error);
    const ShaderPack pack(file);
    std::vector<char> bytes;
    for (auto const& entry : entries)
        check(pack.find(entry.key, &bytes) && bytes == entry.bytes,
              std::string(entry.bytes.begin(), entry.bytes.end()) + " comes back from the pack");
}

#ifdef PRISM_HAS_VULKAN
// The raygen source a device predicts for a scene (PredictRaygen), or its light AOV variant; `more`: kernel
// features known only once the materials have compiled; `images`: some material samples an image.
std::string PredictedSource(prism::SceneOutlook const& scene, prism::MaterialTraits const& material, uint32_t programs,
                            bool reorders, bool lightAovs, uint64_t more = 0u, bool images = true)
{
    prism::VaryingEmitterSignal notes;
    notes.NoteScene(scene);
    notes.NoteMaterial(material);
    const auto p = prism::device::PredictRaygen(notes.Current(), programs, false, false, images, reorders);
    std::string source, error;
    check(prism::device::vulkan::RaygenSource(p.reorder, p.programs, p.varyingEmitters, &source, &error, lightAovs,
                                              p.nestedDielectrics, p.kernelFeatures | more),
          "a predicted raygen shader is assembled: " + error);
    return source;
}

void CheckSources(fs::path const& scratch, const char* buildPack)
{
    namespace vk = prism::device::vulkan;
    std::vector<vk::PackedSource> sources;
    std::string error;
    check(vk::PackedSources(&sources, &error), "the pack's shaders are assembled: " + error);
    std::cout << std::format("{} raygen variants, {} shaders\n", vk::PackedRaygens().size(), sources.size());
    std::set<std::string> keys;
    std::vector<ShaderPackEntry> entries;
    // A group: the raygen shaders of one name without the reorder mode ("raygen <mode> ..."), or one other shader.
    std::map<size_t, std::string> groups;
    std::set<std::string> kinds;
    for (auto const& shader : sources) {
        const std::string key = HlslPackKey(shader.source, HlslTarget::Spirv, shader.stage);
        check(keys.insert(key).second, shader.name + " is in the list once");
        entries.push_back({key, Bytes(shader.name), shader.group});
        std::string kind = shader.name;
        if (kind.starts_with("raygen ")) {
            const size_t rest = kind.find(' ', 7);
            kind = "raygen" + (rest == std::string::npos ? std::string() : kind.substr(rest));
        }
        kinds.insert(kind);
        check(groups.try_emplace(shader.group, kind).first->second == kind, shader.name + " is in a group of its kind");
    }
    check(groups.size() == kinds.size() && groups.size() < sources.size(), "a kind has one group");

    // A variant with a kernel feature above bit 31 has a name of its own; a bit of no feature leaves the source alone.
    vk::RaygenVariant wide = vk::PackedRaygens().front();
    const std::string narrowName = vk::PackedRaygenName(wide);
    auto assembled = [&error](vk::RaygenVariant const& v) {
        std::string source;
        check(vk::RaygenSource(v.reorder, 2, v.varyingEmitters, &source, &error, v.lightAovs, v.nestedDielectrics,
                               v.kernelFeatures),
              "a raygen shader is assembled: " + error);
        return source;
    };
    const std::string narrowSource = assembled(wide);
    check(narrowName == sources.front().name, "the name of the first raygen shader");
    wide.kernelFeatures |= 1ull << 40;
    check(vk::PackedRaygenName(wide) != narrowName &&
              vk::PackedRaygenName(wide).ends_with(" " + KernelFeatureText(wide.kernelFeatures)),
          "the name has the kernel feature above bit 31");
    check(assembled(wide) == narrowSource, "a bit of no kernel feature changes no source");

    // Common scenes' predictions are in the list.
    const HlslStage library{vk::kMaterialCallProfile, ""};
    prism::SceneOutlook dome, lights, both, spheres;
    dome.domes = both.domes = spheres.domes = 1;
    dome.textures = both.textures = spheres.textures = true;
    spheres.spheres = true;
    lights.analyticLights = both.analyticLights = true;
    lights.litLights = both.litLights = 2;
    prism::MaterialTraits opaque, glass;
    glass.interior = true;
    for (bool reorders : {false, true})
        for (uint32_t programs : {2u, 20u})
            for (auto const* scene : {&dome, &lights, &both})
                for (auto const* material : {&opaque, &glass})
                    check(keys.contains(HlslPackKey(PredictedSource(*scene, *material, programs, reorders, false),
                                                    HlslTarget::Spirv, library)),
                          std::format("the list has the shader of a scene of {} programs, {} domes, {} lights, "
                                      "interiors {}, reordering {}",
                                      programs, scene->domes, scene->litLights, material->interior, reorders));
    for (uint32_t programs : {2u, 20u})
        for (auto const* material : {&opaque, &glass}) {
            for (bool lightAovs : {false, true})
                check(keys.contains(HlslPackKey(PredictedSource(spheres, *material, programs, true, lightAovs),
                                                HlslTarget::Spirv, library)),
                      std::format("the list has the shader of a scene of spheres of {} programs, light AOVs {}",
                                  programs, lightAovs));
            for (auto const* scene : {&dome, &lights, &both})
                check(keys.contains(HlslPackKey(PredictedSource(*scene, *material, programs, true, true),
                                                HlslTarget::Spirv, library)),
                      std::format("the list has the light AOV shader of a scene of {} programs, {} domes, {} lights",
                                  programs, scene->domes, scene->litLights));
        }

    if (prism::volume::Supported())
        for (auto const* scene : {&dome, &lights, &both}) {
            prism::SceneOutlook smoke = *scene;
            smoke.volumes = smoke.textures = true;
            for (uint32_t programs : {2u, 20u})
                for (auto const* material : {&opaque, &glass})
                    for (auto const& [lightAovs, more] : {std::pair(false, uint64_t(0)), std::pair(true, uint64_t(0)),
                                                          std::pair(false, uint64_t(kFeatureVolumeMaterials))})
                        check(keys.contains(HlslPackKey(PredictedSource(smoke, *material, programs, true, lightAovs, more),
                                                        HlslTarget::Spirv, library)),
                              std::format("the list has the shader of a scene with volumes of {} programs, {} domes, "
                                          "{} lights, interiors {}, light AOVs {}, volume materials {}",
                                          programs, scene->domes, scene->litLights, material->interior, lightAovs,
                                          more != 0u));
        }

    // Hair, with and without a texture.
    for (auto const* scene : {&dome, &lights, &both}) {
        prism::SceneOutlook hair = *scene;
        hair.curves = true;
        for (auto const& [reorders, programs] : {std::pair(false, 2u), std::pair(true, 2u), std::pair(true, 20u)})
            for (auto const& [textures, lightAovs] : {std::pair(true, false), std::pair(true, true), std::pair(false, false)}) {
                hair.textures = textures;
                check(keys.contains(HlslPackKey(PredictedSource(hair, opaque, programs, reorders, lightAovs, 0u, textures),
                                                HlslTarget::Spirv, library)),
                      std::format("the list has the shader of hair of {} programs, {} domes, {} lights, textures {}, "
                                  "light AOVs {}, reordering {}",
                                  programs, scene->domes, scene->litLights, textures, lightAovs, reorders));
            }
    }

    // In every reorder mode: no texture, light AOVs, and a volume without a texture under lights and a dome.
    prism::SceneOutlook plain, plainSmoke = both;
    plain.domes = 1;
    plainSmoke.textures = false;
    plainSmoke.volumes = true;
    for (auto const& [reorders, programs] : {std::pair(false, 2u), std::pair(true, 2u), std::pair(true, 20u)}) {
        std::vector<std::pair<std::string, std::string>> scenes{
            {"without textures", PredictedSource(plain, opaque, programs, reorders, false, 0u, false)},
            {"with light AOVs", PredictedSource(dome, opaque, programs, reorders, true)}};
        if (prism::volume::Supported())
            scenes.push_back({"with a volume, lights and a dome, without textures",
                              PredictedSource(plainSmoke, opaque, programs, reorders, false, 0u, false)});
        for (auto const& [name, source] : scenes)
            check(keys.contains(HlslPackKey(source, HlslTarget::Spirv, library)),
                  std::format("the list has the shader of a scene {}, {} programs, reordering {}", name, programs,
                              reorders));
    }

    // The process's lookup finds every one, with a DXC that cannot run.
    const fs::path file = NonAsciiFolder(scratch) / "sources.pack";
    check(WriteShaderPack(file, PackCompiler(), entries, &error), "the list's pack is written: " + error);
    if (buildPack) fs::copy_file(buildPack, file, fs::copy_options::overwrite_existing);
    SetVariable("PRISM_DXC", "no/such/dxc");
    SetVariable("PRISM_SHADER_PACK", prism::Utf8(file).c_str());
    std::vector<char> bytes;
    for (auto const& shader : sources) {
        check(PackedShader(shader.source, HlslTarget::Spirv, shader.stage, &bytes), shader.name + " is found");
        if (buildPack)
            check(bytes.size() > 20 && bytes.size() % 4 == 0 && bytes[0] == 0x03 && bytes[1] == 0x02 &&
                      bytes[2] == 0x23 && bytes[3] == 0x07,
                  shader.name + " is SPIR-V");
        else check(bytes == Bytes(shader.name), shader.name + " comes back");
    }
    check(!PackedShader(sources.front().source + "// edited\n", HlslTarget::Spirv, sources.front().stage, &bytes),
          "an edited shader misses");
}
#endif

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::cerr << "usage: prism_shader_pack_test <scratch directory> [<pack of the build>]\n";
        return 2;
    }
    const fs::path scratch = argv[1];
    fs::create_directories(scratch);
    CheckFile(scratch);
    CheckGroups(scratch);
    CheckStatus(scratch);
    CheckKept(scratch);
    CheckKey();
    CheckWideFeatures(scratch);
    CheckChoice(NonAsciiFolder(scratch));
    CheckPackagedDxc(scratch);
#ifdef PRISM_HAS_VULKAN
    CheckSources(scratch, argc > 2 ? argv[2] : nullptr);
#endif
    if (failures) return 1;
    std::cout << "shader pack: all checks passed\n";
    return 0;
}
