// Strict mode (SceneOptions::strict): a material that fails to compile, a
// texture file that is missing and one that cannot be read (or claims an
// impossible size) are Error diagnostics that name the material and the file;
// strict scenes fail the commit instead of rendering without them.
//   prism_strict_mode_test <tests/strict directory>
#include <prism/renderer.h>
#include <prism/scene.h>

#include "../scoped_cache_dir.h"

#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

prism::RendererOptions options()
{
    prism::RendererOptions result = prism::RendererOptions::FromEnvironment();
    result.color = {};
    result.color.workingSpace = "lin_rec709";
    return result;
}

prism::MeshDesc quad()
{
    static const std::vector<float> points = {-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0};
    static const std::vector<int32_t> counts = {4};
    static const std::vector<int32_t> indices = {0, 1, 2, 3};
    prism::MeshDesc desc;
    desc.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
    desc.faceVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
    desc.faceVertexIndices = prism::BufferView::Of(indices, 1, prism::DataType::Int32);
    return desc;
}

// An image node in a standard_surface; `file` is relative to `searchPath`.
prism::MaterialDesc textured(std::string const& name, std::string const& file, std::string const& searchPath)
{
    prism::MaterialDesc desc;
    desc.kind = prism::MaterialDesc::Kind::MaterialXString;
    desc.name = name;
    desc.searchPath = searchPath;
    desc.document = R"(<?xml version="1.0"?>
<materialx version="1.39" colorspace="lin_rec709">
  <image name="tex" type="color3">
    <input name="file" type="filename" value=")" + file + R"(" />
  </image>
  <standard_surface name="surface" type="surfaceshader">
    <input name="base_color" type="color3" nodename="tex" />
  </standard_surface>
  <surfacematerial name="mat" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="surface" />
  </surfacematerial>
</materialx>)";
    return desc;
}

prism::MaterialDesc broken(std::string const& name)
{
    prism::MaterialDesc desc;
    desc.kind = prism::MaterialDesc::Kind::MaterialXString;
    desc.name = name;
    desc.document = "<materialx version=\"1.39\"><surfacematerial name=";  // not XML
    return desc;
}

std::vector<prism::Diagnostic> errors(prism::Scene const& scene)
{
    std::vector<prism::Diagnostic> result;
    for (auto const& diagnostic : scene.diagnostics())
        if (diagnostic.level == prism::DiagnosticLevel::Error) result.push_back(diagnostic);
    return result;
}

bool mentions(std::vector<prism::Diagnostic> const& list, std::string const& material, std::string const& file)
{
    for (auto const& diagnostic : list)
        if (diagnostic.message.find(material) != std::string::npos &&
            (file.empty() || diagnostic.message.find(file) != std::string::npos))
            return true;
    return false;
}

prism::Scene sceneWith(prism::Renderer const& renderer, bool strict, prism::MaterialDesc const& material)
{
    prism::SceneOptions sceneOptions;
    sceneOptions.strict = strict;
    prism::Scene scene = renderer.createScene(sceneOptions);
    prism::InstanceDesc instance;
    instance.prototype = scene.addMesh(quad());
    instance.materials = {scene.addMaterial(material)};
    scene.addInstance(instance);
    return scene;
}

// One failing material: the default commit succeeds with an Error diagnostic
// naming `name` and `file`; the strict commit throws InvalidArgument with
// both in its message, publishes nothing, and keeps throwing until the
// material is replaced.
void failing(prism::Renderer const& renderer, std::string const& what, prism::MaterialDesc const& material,
             std::string const& file, prism::MaterialDesc const& fixed)
{
    {
        prism::Scene scene = sceneWith(renderer, false, material);
        try {
            scene.commit();
        } catch (std::exception const& error) {
            check(false, what + ": the default commit threw: " + error.what());
        }
        check(scene.revision() == 1, what + ": the default commit publishes the scene");
        check(mentions(errors(scene), material.name, file),
              what + ": an Error diagnostic names the material and the file");
    }
    prism::SceneOptions strictOptions;
    strictOptions.strict = true;
    prism::Scene scene = renderer.createScene(strictOptions);
    prism::InstanceDesc instance;
    instance.prototype = scene.addMesh(quad());
    prism::MaterialId id = scene.addMaterial(material);
    instance.materials = {id};
    scene.addInstance(instance);
    auto commitFails = [&](char const* when) {
        try {
            scene.commit();
        } catch (prism::Error const& error) {
            const std::string text = error.what();
            check(error.code() == prism::ErrorCode::InvalidArgument, what + ": " + when + ": error code");
            check(text.find(material.name) != std::string::npos, what + ": " + when + ": the message names the material: " + text);
            check(file.empty() || text.find(file) != std::string::npos,
                  what + ": " + when + ": the message names the file: " + text);
            return;
        } catch (...) {
            check(false, what + ": " + when + ": a different exception");
            return;
        }
        check(false, what + ": " + when + ": the strict commit did not throw");
    };
    commitFails("first");
    check(scene.revision() == 0, what + ": a failed strict commit publishes nothing");
    check(mentions(errors(scene), material.name, file), what + ": the diagnostics stay readable after the failure");
    commitFails("again");
    scene.updateMaterial(id, fixed);
    try {
        scene.commit();
    } catch (std::exception const& error) {
        check(false, what + ": the commit after the fix threw: " + error.what());
    }
    check(scene.revision() == 1 && errors(scene).empty(), what + ": a fixed material commits cleanly");
}

// A dome texture and a rect light texture that do not exist, given to the Scene API: the file
// is read at commit, so the commit fails in every mode and nothing renders around it silently
// (the USD loader resolves these files itself: see cli_strict).
void missingLightTextures(prism::Renderer const& renderer)
{
    for (bool strict : {false, true}) {
        for (bool dome : {true, false}) {
            prism::SceneOptions sceneOptions;
            sceneOptions.strict = strict;
            prism::Scene scene = renderer.createScene(sceneOptions);
            if (dome) {
                prism::EnvironmentDesc environment;
                environment.kind = prism::EnvironmentDesc::Kind::Dome;
                environment.texture = "does_not_exist_dome.exr";
                scene.addEnvironment(environment);
            } else {
                prism::LightDesc light;
                light.shape = prism::LightDesc::Shape::Rect;
                light.texture = "does_not_exist_light.exr";
                scene.addLight(light);
            }
            bool threw = false;
            try {
                scene.commit();
            } catch (std::exception const&) {
                threw = true;
            }
            check(threw, std::string("a missing ") + (dome ? "dome" : "light") + " texture fails the commit" +
                             (strict ? " (strict)" : " (default)"));
        }
    }
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::cerr << "usage: prism_strict_mode_test <tests/strict directory>\n";
        return 2;
    }
    const std::string textures = std::string(argv[1]) + "/textures";
    try {
        const prism::RendererOptions rendererOptions = options();
        const prism::Renderer renderer(rendererOptions);
        if (rendererOptions.materials.materialxLibraries.empty()) {
            std::cout << "strict mode checks skipped (no PRISM_MATERIALX_LIBRARY_PATH)\n";
            return 77;
        }
        const prism::MaterialDesc good = textured("good", "ok.png", textures);
        failing(renderer, "broken document", broken("broken-doc"), "", good);
        failing(renderer, "missing texture", textured("missing-tex", "missing.png", textures), "missing.png", good);
        failing(renderer, "unreadable texture", textured("garbage-tex", "garbage.png", textures), "garbage.png", good);
        // A header that claims more pixels than fit in memory: a texture that cannot be read.
        const ScopedCacheDir pictures("strict-mode-pictures", false);
        std::ofstream(pictures.path() / "huge.hdr", std::ios::binary)
            << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1000000 +X 1000000\n" << std::string(64, '\x80');
        failing(renderer, "texture of an impossible size", textured("huge-tex", "huge.hdr", pictures.path().generic_string()),
                "huge.hdr", good);
        // A UDIM family without tiles is an Error diagnostic in every mode (USD scenes report it
        // in strict mode only; see cli_strict).
        failing(renderer, "UDIM family without tiles", textured("udim-none", "tile.<UDIM>.png", textures), "tile.<UDIM>.png", good);
        missingLightTextures(renderer);

        // No failure: strict and default scenes agree, with no Error diagnostic.
        for (bool strict : {false, true}) {
            prism::Scene scene = sceneWith(renderer, strict, good);
            scene.commit();
            check(scene.revision() == 1, "a good material commits");
            check(errors(scene).empty(), "a good material has no Error diagnostic");
        }
    } catch (std::exception const& error) {
        std::cerr << "FAILED with an exception: " << error.what() << '\n';
        return 1;
    }
    if (failures) return 1;
    std::cout << "strict mode: all checks passed\n";
    return 0;
}
