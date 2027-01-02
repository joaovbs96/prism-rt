// prism:geometry:sharedTangents on the polygon conversion of the SDK and the CLI (BuildPolygonMesh):
// a mesh with face-varying UVs has one vertex per face corner. With `on` and `auto` its corners
// merge as ConvertMesh merges them, whatever its material reads
// (tests/hydra/fixtures/shared_tangents_facevarying.usda: Mapped has a normal map); `off` keeps
// one vertex per corner.
#include "../scene_api_test_util.h"

#include <iostream>

namespace {

size_t Vertices(prism::Renderer const& renderer, std::string const& path, prism::SharedTangents mode,
                size_t* meshes)
{
    prism::SceneOptions options;
    options.sharedTangents = mode;
    prism::Scene scene = renderer.createScene(options);
    auto stage = pxr::UsdStage::Open(path);
    if (!stage) throw std::runtime_error("cannot open " + path);
    prism::usd::Load(scene, stage);
    const prism::CommitResult result = scene.commit();
    *meshes = result.meshes;
    return result.vertices;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) { std::cerr << "usage: prism_polygon_shared_tangents_test <scene.usda>\n"; return 2; }
    try {
        const prism::Renderer renderer(prism::test::TestRendererOptions());
        size_t meshesOff = 0, meshesAuto = 0, meshesOn = 0;
        const size_t off = Vertices(renderer, argv[1], prism::SharedTangents::Off, &meshesOff);
        const size_t autoMode = Vertices(renderer, argv[1], prism::SharedTangents::Auto, &meshesAuto);
        const size_t on = Vertices(renderer, argv[1], prism::SharedTangents::On, &meshesOn);
        std::cout << "vertices off " << off << ", auto " << autoMode << ", on " << on << "\n";
        int failures = 0;
        auto expect = [&](bool ok, char const* what) { if (!ok) { ++failures; std::cerr << "FAILED: " << what << "\n"; } };
        // Three meshes of nine quads: 36 corners each unmerged, 16 points merged.
        expect(meshesOff == 3 && meshesAuto == 3 && meshesOn == 3, "three meshes in every mode");
        expect(off == 3 * 36, "off keeps one vertex per face corner");
        expect(on == 3 * 16, "on merges the corners of every mesh");
        expect(autoMode == on, "auto merges as on does");
        return failures ? 1 : 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}
