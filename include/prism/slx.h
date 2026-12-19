#pragma once

// ShadingLanguageX (.mxsl) materials for a public prism::Scene
// (docs/material_preview.md). A .mxsl file compiles in memory, with mxslc, to
// a MaterialX document, which then takes the MaterialX path of any other
// material (Scene::addMaterial, the material preview).

#include "export.h"
#include "material.h"
#include "scene.h"

#include <filesystem>
#include <string>
#include <vector>

namespace prism::slx {

struct SlxMaterialOptions {
    // The material; empty: the document's first.
    std::string name;
    // Directories searched, after the source's own, for #include and #library
    // files.
    std::vector<std::filesystem::path> includePaths;
    // Where textures are looked for after the source's own directory; may be
    // empty.
    std::filesystem::path searchPath;
    // The compiled MaterialX document is also written here; empty: not
    // written.
    std::filesystem::path exportFile;
};

struct SlxMaterial {
    MaterialDesc desc;               // the compiled document, for Scene::addMaterial
    std::string name;                // the chosen material in the document
    std::vector<std::string> names;  // all the document's materials, in document order
    std::string document;            // the compiled MaterialX document (XML)
};

// Whether the path has the extension .mxsl, in any case.
PRISM_API bool IsSlxFile(std::filesystem::path const& path);

// Whether this build compiles ShadingLanguageX (it was built with mxslc). When
// it did not, the functions below throw Error(Unsupported).
PRISM_API bool Available();

// The compiler's version ("" when this build has none).
PRISM_API std::string CompilerVersion();

// One material of a ShadingLanguageX file, compiled with the MaterialX
// libraries this build uses. Adds nothing to the scene. Compiles are
// serialised across threads and scenes. Throws prism::Error: NotFound for a
// missing file, an #include that cannot be found or a name the document does
// not have (the message lists its materials), InvalidArgument for a source
// that does not compile, a document without materials or an export file that
// cannot be written, Unsupported without mxslc, Internal when the staged
// MaterialX libraries are missing.
PRISM_API SlxMaterial LoadSlxMaterial(Scene& scene, std::filesystem::path const& path,
                                      SlxMaterialOptions const& options = {});

// The same for source text. Textures and includes resolve against
// options.searchPath and options.includePaths.
PRISM_API SlxMaterial LoadSlxSource(Scene& scene, std::string const& source,
                                    SlxMaterialOptions const& options = {});

} // namespace prism::slx
