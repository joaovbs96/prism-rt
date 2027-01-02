// CompileHlsl (device/gpu/hlsl_compiler.h) in work directories with accents,
// Japanese and Cyrillic letters and spaces, and in a relative one: the same
// SPIR-V as in a plain one, and no file left. Runs DXC only, no device.
#include "device/gpu/hlsl_compiler.h"

#include <filesystem>
#include <iostream>
#include <string>
#include <unistd.h>
#include <vector>

using namespace prism::device::gpu;
namespace fs = std::filesystem;

int main()
{
    const std::string source = "[[vk::binding(0)]] RWStructuredBuffer<float> g_out;\n"
                               "[numthreads(8, 1, 1)] void main(uint3 id : SV_DispatchThreadID) { g_out[id.x] = id.x; }\n";
    const fs::path root = fs::temp_directory_path() / ("prism_dxc_folder_names_" + std::to_string(getpid()));
    int failures = 0;
    std::vector<char> plain;
    auto compile = [&](fs::path const& directory, std::string const& what) {
        fs::create_directories(directory);
        std::vector<char> spirv;
        std::string error;
        const bool ok = CompileHlsl(source, HlslTarget::Spirv, directory, &spirv, &error);
        if (ok && plain.empty()) plain = spirv;
        const bool left = !fs::is_empty(directory);
        if (ok && !spirv.empty() && spirv == plain && !left) return;
        std::cerr << "FAILED: " << what << ": " << (!ok ? error : left ? "files are left" : "other SPIR-V") << "\n";
        ++failures;
    };
    compile(root / "plain", "a plain name");
    compile(root / "Gr\u00f6\u00dfe \u00e9", "accents and a space");
    compile(root / "\u5834\u9762 1", "Japanese letters and a space");
    compile(root / "\u0421\u0446\u0435\u043d\u0430", "Cyrillic letters");
    fs::current_path(root);
    compile("relative \u5834", "a relative folder");
    fs::current_path(fs::temp_directory_path());
    fs::remove_all(root);
    if (failures) return 1;
    std::cout << "DXC folder names: ok\n";
    return 0;
}
