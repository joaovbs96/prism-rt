#pragma once

// Wavefront OBJ scenes into a public prism::Scene (module prism_obj; docs/obj.md).

#include "material.h"
#include "scene.h"

#include <filesystem>
#include <string>
#include <vector>

namespace prism::obj {

struct LoadResult {
    MeshId mesh;          // the file's triangles, or the first of `meshes`
    InstanceId instance;  // its placement (identity)
    size_t triangles = 0;
    size_t materials = 0;       // MTL materials converted to MaterialX
    size_t failedMaterials = 0; // rendered with the error material
    // All that the file added: OpenUSD's plugin gives displaced geometry meshes of its own.
    std::vector<MeshId> meshes;
    std::vector<InstanceId> instances;
};

// Adds an OBJ file, through the loader that docs/gltf.md ("Loaders") names: OpenUSD's plugin
// or the built-in one. One mesh of its triangles, an instance of it, and its
// MTL materials (MaterialX open_pbr_surface documents, compiled at commit;
// faces of materials with MTL disp are displaced at commit with the scene's
// displacement settings). Throws prism::Error (NotFound, or InvalidArgument
// for a file that does not load or has no triangles).
LoadResult Load(Scene& scene, std::filesystem::path const& path);

struct MtlMaterialOptions {
    // The material; empty: the file's first.
    std::string name;
    // Where maps are looked for after the file's own directory; may be empty.
    std::filesystem::path searchPath;
    // The converted MaterialX document is also written here, with the MTL's
    // own maps, named relative to it (absolute on another drive); empty: not
    // written.
    std::filesystem::path exportFile;
};

struct MtlMaterial {
    MaterialDesc desc;               // the converted document, for Scene::addMaterial
    std::string name;                // in the MTL file
    std::vector<std::string> names;  // all of the file's, in file order
};

// Whether the path has the extension .mtl, in any case.
bool IsMtlFile(std::filesystem::path const& path);

// One material of a Wavefront .mtl file, converted as Load converts it, with
// the settings of the scene's renderer. Adds nothing to the scene. Throws
// prism::Error: NotFound for a missing file or a name the file does not have
// (the message lists its materials), InvalidArgument for a file without
// materials or an export file that cannot be written.
MtlMaterial LoadMtlMaterial(Scene& scene, std::filesystem::path const& path, MtlMaterialOptions const& options = {});

} // namespace prism::obj
