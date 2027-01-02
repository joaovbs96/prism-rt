#pragma once

// glTF 2.0 scenes into a public prism::Scene (module prism_gltf; docs/gltf.md).

#include "scene.h"

#include <filesystem>
#include <string>
#include <vector>

namespace prism::gltf {

// A camera of a node of the default scene, as a USD-style camera: the node's world transform
// (cameras look down -Z, +Y up), perspective with the file's vertical field of view (a horizontal
// aperture of the file's aspect ratio, or 16:9 without one; the CLI sets it to the image's), or
// orthographic with the file's magnifications, and the clip range.
struct CameraInfo {
    std::string name;  // the camera's name, else its node's
    int index = 0;     // the camera's index in the file
    CameraDesc desc;
};

struct LoadOptions {
    // Multiplies the intensity of KHR_lights_punctual lights (candela and lux are used as the
    // renderer's radiant intensity and irradiance as they are: 1). 1 / 683 gives the Blender
    // importer's lumens-to-watts conversion (docs/gltf.md).
    float lightScale = 1.0f;
    // The KHR_materials_variants variant to draw, by name: primitives use the material the file maps
    // to it (their own material where it maps none). Empty: every primitive's own material.
    // Load throws prism::Error (InvalidArgument) listing the file's variants for an unknown name.
    std::string variant;
};

struct LoadResult {
    // The scene's geometry. The meshes of nodes that place a glTF mesh once (or mirrored) are
    // merged in world space into the first mesh (placed by an identity instance); a glTF mesh
    // that two or more nodes place is one prototype mesh with an instance per node.
    std::vector<MeshId> meshes;
    std::vector<InstanceId> instances;
    MeshId mesh;          // the first of `meshes`
    InstanceId instance;  // the first of `instances`
    std::vector<LightId> lights;       // KHR_lights_punctual lights of the default scene, added to it
    std::vector<CameraInfo> cameras;   // the file's cameras (not added to the scene)
    size_t triangles = 0; // of the distinct meshes (a prototype counts once)
    size_t materials = 0;       // converted to MaterialX
    size_t failedMaterials = 0; // rendered with the error material
};

// Adds the default scene of a .gltf or .glb file, through the loader that docs/gltf.md
// ("Loaders") names: OpenUSD's plugin or the built-in one. One mesh of all its
// triangles, an instance of it, and its materials (MaterialX gltf_pbr
// documents, compiled at commit). Throws prism::Error (NotFound, or
// InvalidArgument for a file that does not parse or has no triangles).
// The plugin also opens a file with lines only; `mesh` is then empty.
LoadResult Load(Scene& scene, std::filesystem::path const& path, LoadOptions const& options = {});

// The camera the command line's --camera names: the first whose name is `name`, else (for a
// number) the one of that index in the file. Throws prism::Error (NotFound) listing the cameras.
CameraInfo const& FindCamera(std::vector<CameraInfo> const& cameras, std::string const& name);

// The camera for a width x height image, as the command line renders it: the file's vertical
// field of view (or magnification) with the image's aspect ratio (horizontalAperture =
// verticalAperture * width / height).
CameraDesc CameraForImage(CameraInfo const& camera, unsigned width, unsigned height);

} // namespace prism::gltf
