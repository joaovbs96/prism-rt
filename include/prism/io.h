#pragma once

// Image files of render results (module prism_io; docs/sdk.md;
// docs/color_management.md, "Outputs"):
// - EXR: every layer as named float channels, linear in the renderer's
//   working space, tagged with its colour space and chromaticities; a crop
//   keeps its data window inside the display window. The first Color layer
//   is the beauty (R, G, B); other layers are prefixed with their names
//   (normal.X, albedo.R, primId.id, ...). One part holds every layer, or a
//   part per layer (WriteOptions::multiPart).
// - Other formats (PNG, JPEG, ...): the first colour layer (Color or
//   Denoised) only, display-encoded through the renderer's display and view
//   exactly once; other layers are dropped with a warning.
// - WriteOptions::oiioAttributes passes OpenImageIO attributes to the file
//   (compression, JPEG quality, ...). 8-bit colour outputs are dithered by
//   default ("oiio:dither" 1; set it to 0 to turn it off); data layers never
//   are.

#include "renderer.h"
#include "session.h"

#include <map>
#include <string>
#include <variant>
#include <vector>

namespace prism::io {

struct Layer {
    Aov aov = Aov::Color;
    std::string name;         // empty: the AOV's name (AovName)
    // Channels written; 0: the image's. A colour layer of 4 from an RGB
    // image gets alpha 1 (the CLI's images are opaque).
    unsigned components = 0;
    // Non-empty: the material AOV of this name (RenderResult::materialAovs)
    // instead of `aov`, written as data (no colour conversion) with channels
    // <name>.Y (one value), .X/.Y (vector2), .X/.Y/.Z (vector3) or .R/.G/.B
    // (color3).
    std::string materialAov;
};

// An OpenImageIO attribute value (an ImageSpec attribute of that type).
using OiioAttributeValue = std::variant<int, float, std::string>;

struct WriteOptions {
    // Empty: every AOV of the result, in the order of the Aov enum (Color
    // first), then every material AOV in name order.
    std::vector<Layer> layers;
    bool multiPart = false;   // EXR: a part per layer, named after it
    // OpenImageIO attributes of the file by name, e.g. {"compression", "dwaa:45"}
    // (EXR), {"compression", "jpeg:90"} (JPEG), {"png:compressionLevel", 6},
    // {"oiio:dither", 0}. Formats ignore the ones they do not use. The colour
    // space tags, "oiio:UnassociatedAlpha" and "DateTime" are PrismRT's own:
    // a value for them is ignored with a warning.
    std::map<std::string, OiioAttributeValue> oiioAttributes;
};

// True for formats written as linear floats with every layer (EXR).
bool IsMultiChannelFormat(std::string const& path);

// Writes `result` to `path` through `renderer`'s colour management. Layers
// whose AOV was not rendered, or that the format cannot hold, are left out
// with a message in *warnings. Throws Error(InvalidArgument) for a result
// with nothing to write and Error(Internal) when the file cannot be written.
// `path` is UTF-8.
void Write(std::string const& path, RenderResult const& result, Renderer const& renderer,
           WriteOptions const& options = {}, std::vector<std::string>* warnings = nullptr);

// The display-encoded colour, as Write encodes 8-bit files (and the CLI its
// PNG and JPEG outputs): `color` (RGB, or RGBA with premultiplied alpha, in
// the working space) through `renderer`'s display and view, clamped to
// [0, 1]; RGBA keeps its alpha, the colour unpremultiplied. Float32 with the
// same channels; scale by 255 for 8-bit values. Throws
// Error(InvalidArgument) for an image without 3 or 4 float channels.
Image ToDisplay(Image const& color, Renderer const& renderer);
// The result's colour (Color, else Denoised) display-encoded; throws
// Error(NotFound) when it has neither.
Image ToDisplay(RenderResult const& result, Renderer const& renderer);

} // namespace prism::io
