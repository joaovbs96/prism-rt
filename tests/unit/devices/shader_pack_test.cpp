// The shader pack (src/device/gpu/shader_pack.h): what is written is read
// back, damage is a miss, the key follows the source and DXC's options and
// nothing of the machine, and a PRISM_DXC of the user's turns the pack off.
//   prism_shader_pack_test <scratch directory>
#include "device/gpu/shader_pack.h"

#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <string>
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
    _putenv_s(name, value);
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
    check(WriteShaderPack(file, "a compiler", {{"one", first}, {"two", second}}, &error), "the pack is written: " + error);
    const ShaderPack pack(file);
    std::vector<char> bytes;
    check(pack.error().empty() && pack.size() == 2 && pack.note() == "a compiler", "the pack is read");
    check(pack.find("one", &bytes) && bytes == first, "the first entry comes back");
    check(pack.find("two", &bytes) && bytes == second, "the second entry comes back");
    check(!pack.find("three", &bytes), "an unknown key misses");

    // The last bytes belong to the second entry.
    std::vector<char> damaged = ReadAll(file);
    damaged.back() = char(damaged.back() ^ 0x55);
    WriteAll(scratch / "damaged.pack", damaged);
    const ShaderPack broken(scratch / "damaged.pack");
    check(broken.find("one", &bytes) && bytes == first, "an entry beside a damaged one is found");
    check(!broken.find("two", &bytes), "a damaged entry misses");

    std::vector<char> cut = ReadAll(file);
    cut.resize(40);
    WriteAll(scratch / "cut.pack", cut);
    check(ShaderPack(scratch / "cut.pack").size() == 0 && !ShaderPack(scratch / "cut.pack").error().empty(),
          "a file that ends early is no pack");
    std::vector<char> other = ReadAll(file);
    other[15] = '9';
    WriteAll(scratch / "other.pack", other);
    check(ShaderPack(scratch / "other.pack").size() == 0, "a file of another version is no pack");
    check(!ShaderPack(scratch / "missing.pack").error().empty(), "a missing file is no pack");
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

void CheckChoice(fs::path const& scratch)
{
    const std::string dxc = (scratch / "dxc").string(), users = (scratch / "users_dxc").string();
    WriteAll(dxc, Bytes("dxc"));
    WriteAll(users, Bytes("another"));
    const fs::path directory = scratch / "library";
    fs::create_directories(directory);
    std::error_code ignored;
    fs::remove(directory / "prism_shaders.pack", ignored);
    check(ShaderPackFile(nullptr, nullptr, dxc.c_str(), directory).empty(), "a library without a pack has none");
    WriteAll(directory / "prism_shaders.pack", Bytes("pack"));
    const fs::path file = directory / "prism_shaders.pack";
    check(ShaderPackFile(nullptr, nullptr, dxc.c_str(), directory) == file, "the pack beside the library is used");
    check(ShaderPackFile(nullptr, dxc.c_str(), dxc.c_str(), directory) == file, "also with PRISM_DXC naming the build's DXC");
    check(ShaderPackFile(nullptr, users.c_str(), dxc.c_str(), directory).empty(), "another PRISM_DXC turns it off");
    check(ShaderPackFile(nullptr, users.c_str(), nullptr, directory).empty(), "also where the build names no DXC");
    check(ShaderPackFile("0", nullptr, dxc.c_str(), directory).empty(), "PRISM_SHADER_PACK=0 turns it off");
    check(ShaderPackFile("named.pack", users.c_str(), nullptr, directory) == fs::path("named.pack"),
          "PRISM_SHADER_PACK names a file");
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::cerr << "usage: prism_shader_pack_test <scratch directory>\n";
        return 2;
    }
    const fs::path scratch = argv[1];
    fs::create_directories(scratch);
    CheckFile(scratch);
    CheckKey();
    CheckChoice(scratch);
    if (failures) return 1;
    std::cout << "shader pack: all checks passed\n";
    return 0;
}
