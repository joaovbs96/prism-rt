// Which loader prism::gltf::Load and prism::obj::Load take (docs/gltf.md, "Loaders").
//   prism_scene_file_loader_test <tests directory> <native|usd>    the loader without PRISM_SCENE_LOADER
// prism_scene_file_loader_core_test is the same program without prism/usd.h.
#include <prism/gltf.h>
#include <prism/obj.h>
#include <prism/renderer.h>
#include <prism/scene.h>
#if PRISM_TEST_WITH_USD
#include <prism/usd.h>

#include <pxr/usd/sdf/fileFormat.h>
#endif

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>

namespace {

constexpr bool kWithUsd =
#if PRISM_TEST_WITH_USD
    true;
#else
    false;
#endif

int failures = 0;

void check(bool condition, std::string const& message)
{
    if (condition) return;
    std::cerr << "FAILED: " << message << '\n';
    ++failures;
}

void SetLoader(std::string const& name)
{
#ifdef _WIN32
    _putenv_s("PRISM_SCENE_LOADER", name.c_str());
#else
    if (name.empty()) unsetenv("PRISM_SCENE_LOADER");
    else setenv("PRISM_SCENE_LOADER", name.c_str(), 1);
#endif
}

// Loads the file: the loader its line of the output names, or the error's text.
std::string Load(prism::Renderer const& renderer, std::filesystem::path const& path)
{
    prism::Scene scene = renderer.createScene();
    std::ostringstream text;
    std::streambuf* const output = std::cout.rdbuf(text.rdbuf());
    std::string error;
    try {
        if (path.extension() == ".obj") {
            const prism::obj::LoadResult result = prism::obj::Load(scene, path);
            check(result.triangles > 0 && !result.meshes.empty() && result.meshes.front() == result.mesh &&
                      result.instances.size() == result.meshes.size(), "the result of " + path.string());
        } else {
            check(prism::gltf::Load(scene, path).triangles > 0, "the result of " + path.string());
        }
    } catch (prism::Error const& e) {
        error = e.what();
    }
    std::cout.rdbuf(output);
    if (!error.empty()) return error;
    const bool plugin = text.str().find(": opened with OpenUSD's plugin usd") != std::string::npos;
    const bool builtIn = text.str().find(": opened with the built-in loader") != std::string::npos;
    return plugin == builtIn ? "no loader or both in the output" : plugin ? "usd" : "native";
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::cerr << "usage: scene_file_loader <tests directory> <native|usd>\n";
        return 2;
    }
    const std::filesystem::path tests = argv[1];
    const std::string expected = argv[2];
#if PRISM_TEST_WITH_USD
    if (expected == "native" && pxr::SdfFileFormat::FindByExtension("gltf")) {
        std::cout << "OpenUSD has a glTF plugin in this environment\n";
        return 77;
    }
#endif
    prism::Renderer renderer;
    for (std::filesystem::path const& path : {tests / "gltf" / "textured.gltf", tests / "obj" / "pbr.obj"}) {
        const std::string name = path.filename().string();
        SetLoader("");
        std::string loader = Load(renderer, path);
        check(loader == expected, name + " without the variable: " + loader);
        SetLoader("native");
        loader = Load(renderer, path);
        check(loader == "native", name + " with native: " + loader);
        SetLoader("usd");
        loader = Load(renderer, path);
        const std::string message = !kWithUsd ? "does not use prism_usd" : "has no file format plugin";
        check(expected == "usd" ? loader == "usd" : loader.find(message) != std::string::npos,
              name + " with usd: " + loader);
        SetLoader("other");
        loader = Load(renderer, path);
        check(loader.find("must be native or usd") != std::string::npos, name + " with other: " + loader);
    }
    prism::finishDeviceTeardowns();
    if (!failures) std::cout << "scene file loader checks passed\n";
    return failures ? 1 : 0;
}
