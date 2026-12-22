// Writes the shader pack (src/device/gpu/shader_pack.h): compiles the shaders
// that hold no material code and common scenes use
// (src/device/vulkan/packed_shaders.cpp) with DXC, as the Vulkan device does.
//
//   prism_shader_pack --work <dir> --output <file> [--note <text>] [--jobs <n>]
//   prism_shader_pack --list
//
// --work: DXC's files, and the SPIR-V of earlier runs, so that a later run
//         compiles only shaders whose source changed;
// --note: names the compiler in the pack, for information;
// --list: lists the shaders without compiling.
// Exit code 0 when the pack is written, 1 when a shader fails, 2 on usage.

#include "device/gpu/hlsl_compiler.h"
#include "device/gpu/shader_pack.h"
#include "device/vulkan/packed_shaders.h"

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
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace prism::device::gpu;

std::vector<char> ReadFile(fs::path const& file)
{
    std::ifstream in(file, std::ios::binary);
    return std::vector<char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

int Usage()
{
    std::cerr << "usage: prism_shader_pack --work <dir> --output <file> [--note <text>] [--jobs <n>] | --list\n";
    return 2;
}

} // namespace

int main(int argc, char** argv)
{
    fs::path work, output;
    std::string note;
    int jobs = 0;
    bool list = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--list") {
            list = true;
            continue;
        }
        if (i + 1 >= argc) return Usage();
        const char* value = argv[++i];
        if (arg == "--work") work = value;
        else if (arg == "--output") output = value;
        else if (arg == "--note") note = value;
        else if (arg == "--jobs") jobs = std::atoi(value);
        else return Usage();
    }
    if (!list && (work.empty() || output.empty())) return Usage();

    std::vector<prism::device::vulkan::PackedSource> sources;
    std::string error;
    if (!prism::device::vulkan::PackedSources(&sources, &error)) {
        std::cerr << "prism_shader_pack: " << error << '\n';
        return 1;
    }
    if (list) {
        for (auto const& shader : sources) std::cout << shader.name << '\n';
        return 0;
    }

    const auto start = std::chrono::steady_clock::now();
    std::error_code ignored;
    fs::create_directories(work, ignored);
    if (jobs <= 0) jobs = int(std::clamp<unsigned>(std::thread::hardware_concurrency() / 2, 1u, 8u));
    std::vector<std::pair<std::string, std::vector<char>>> entries(sources.size());
    std::mutex outputMutex;
    std::atomic<size_t> compiled{0}, failed{0};
    tbb::task_arena arena(jobs);
    arena.execute([&] {
        tbb::parallel_for(size_t(0), sources.size(), [&](size_t i) {
            auto const& shader = sources[i];
            auto& [key, bytes] = entries[i];
            key = HlslPackKey(shader.source, HlslTarget::Spirv, shader.stage);
            const fs::path kept = work /
                (SourceDigest(key + HlslCompilerSignature(HlslTarget::Spirv, shader.stage)) + ".pack.spv");
            bytes = ReadFile(kept);
            if (!bytes.empty()) return;
            std::string message;
            if (!CompileHlsl(shader.source, HlslTarget::Spirv, work, &bytes, &message, shader.stage)) {
                ++failed;
                std::lock_guard lock(outputMutex);
                std::cerr << "prism_shader_pack: FAILED " << shader.name << ": " << message.substr(0, 4000) << '\n';
                return;
            }
            ++compiled;
            fs::path partial = kept;
            partial += ".tmp";
            std::ofstream(partial, std::ios::binary).write(bytes.data(), std::streamsize(bytes.size()));
            std::error_code renamed;
            fs::rename(partial, kept, renamed);
        }, tbb::simple_partitioner());
    });
    if (failed.load() > 0) return 1;
    if (!WriteShaderPack(output, note, entries, &error)) {
        std::cerr << "prism_shader_pack: " << error << '\n';
        return 1;
    }
    size_t bytes = 0;
    for (auto const& entry : entries) bytes += entry.second.size();
    std::cout << std::format("prism_shader_pack: {} shaders ({} compiled), {} KB of SPIR-V in {} KB, {:.1f} s\n",
                             entries.size(), compiled.load(), bytes / 1024, fs::file_size(output, ignored) / 1024,
                             std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    return 0;
}
