#pragma once

// Materials of a public prism::Scene (docs/sdk.md).
// MaterialX stays out of the API: documents come as files or strings, and
// compile through MDL at Scene::commit() (load time, never while rendering).

#include "types.h"

#include <optional>
#include <string>
#include <vector>

namespace prism {

// A pixel array registered under a name (Scene::setImage): a material's
// MaterialX image node whose `file` is that name reads these pixels.
enum class ImageFormat { Float32, Float16, UInt8 };
struct ImageDesc {
    uint32_t width = 0, height = 0;
    uint32_t channels = 0;                  // 1 (grey), 2 (grey, alpha), 3 (RGB) or 4 (RGBA)
    ImageFormat format = ImageFormat::Float32;  // Float16: the IEEE half bits as uint16
    // Tightly packed rows, top row first, channels interleaved; copied by
    // setImage (it need not outlive the call). UInt8 values are n / 255.
    const void* data = nullptr;
    // The colour space of the values (a MaterialX name such as "srgb_texture"
    // or "lin_rec709"), used for image nodes that name none. Empty: the
    // values are read raw, as the node's own colour space (or the document's)
    // says.
    std::string colorSpace;
    // With an alpha channel: the colour channels are premultiplied by it.
    // False: straight (unassociated) alpha, as most image files and arrays
    // carry it.
    bool associatedAlpha = false;
};

// A value of a MaterialX material written as an AOV of its own
// (SessionOptions::materialAovs).
struct MaterialOutputDesc {
    // The AOV's name in sessions, results and files.
    std::string name;
    // What is evaluated, in the loaded (repaired) document: an input of the
    // material's surface shader by name ("base_color"), or the MaterialX
    // element path of a nodegraph output or of a node input
    // ("NG_bake/out_roughness", "NG_bake/normalmap1/in"). Empty: `name`.
    std::string source;
};

// A declared output of a committed material (Scene::materialOutputs).
struct MaterialOutputInfo {
    std::string name, source;
    std::string type;       // the MaterialX type ("float", "color3", ...); empty when unresolved
    unsigned channels = 0;  // 1, 2 or 3
    bool valid = false;     // compiled; false: see Scene::diagnostics()
    // The value when it is the same everywhere on the material.
    std::optional<std::vector<float>> constant;
};

struct MaterialDesc {
    enum class Kind {
        MaterialXFile,    // `path`: a .mtlx document
        MaterialXString,  // `document`: .mtlx XML text
        Diffuse,          // Lambertian `color` (the fallback of geometry without a material)
        Emissive,         // constant emission of `color`
    };
    Kind kind = Kind::Diffuse;
    std::string path;          // MaterialXFile (UTF-8)
    std::string document;      // MaterialXString
    std::string materialName;  // empty: the first material of the document
    // An MDL resource search path for the document's textures (added to the
    // MDL SDK's search paths before it compiles); UTF-8; empty: none.
    std::string searchPath;
    // Diffuse / Emissive, in the scene's working space.
    Color3 color{0.18f};
    float opacity = 1.0f;      // Diffuse: below 1 makes it a cutout
    float intensity = 1.0f;    // Emissive
    // Diffuse: the colour and opacity come from the hit geometry's
    // displayColor / displayOpacity primvars (USD's varying display colours);
    // `color` and `opacity` are their fallbacks.
    bool displayColorPrimvar = false, displayOpacityPrimvar = false;
    // A name for diagnostics (the front end's material path or index).
    std::string name;
    // MaterialX kinds: values written as material AOVs. Compiled at commit
    // into programs of their own (the render program does not change);
    // empty: nothing extra is compiled. An output that does not resolve, is
    // not a value (BSDF, shader, string, filename, matrix; color4 and vector4
    // are not supported yet) or fails to compile is a Warning diagnostic and
    // NaN in its AOV (SceneOptions::strict: an Error, and commit throws); the
    // material still renders.
    std::vector<MaterialOutputDesc> outputs;
};

} // namespace prism
