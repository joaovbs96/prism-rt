#pragma once

// Image outputs shared by the standalone CLI and prism_hydra_render
// (docs/color_management.md, "Outputs"; docs/hydra.md, "Render settings and products").
// - EXR: every layer as named float channels, linear in the working space,
//   tagged with oiio:ColorSpace and OpenEXR chromaticities; a cropped image
//   keeps its data window inside the display window. One part holds every
//   layer, or (Image::multiPart) each layer is a part named after it.
// - Other formats (PNG, JPEG, ...): the colour layer only, through the
//   display and view (ApplyView) exactly once; alpha stays linear.

#include "output/aov.h"

#include <string>
#include <variant>
#include <vector>

namespace prism::color { class ColorManagement; }

namespace prism::output {

// A user attribute for the image file (OpenImageIO's name and value; formats
// ignore the ones they do not use).
using OiioValue = std::variant<int, float, std::string>;
struct OiioAttribute {
    std::string name;
    OiioValue value;
};

// "name=value": split at the first '='. The value is an int when all of it
// parses as an integer, else a float when all of it parses as a number, else a
// string. Throws std::runtime_error (naming the text) for an empty name or no '='.
OiioAttribute ParseOiioAttribute(std::string const &text);

// Sets or replaces `overrides` by name in `base` (a name keeps its position).
void MergeOiioAttributes(std::vector<OiioAttribute> &base, std::vector<OiioAttribute> const &overrides);

struct ImageLayer {
    std::string name;                  // the RenderVar or AOV name (messages)
    std::vector<std::string> channels; // full channel names, e.g. R or normal.X
    std::vector<float> pixels;         // width*height*channels.size(), top row first
    // Radiance (RGB, optional alpha): the source of 8-bit outputs.
    bool color = false;
};

struct Image {
    int width = 0, height = 0;
    // Position of these pixels in a fullWidth x fullHeight display window
    // (a data window crop). Zero full size: the image is the whole window.
    int x = 0, y = 0, fullWidth = 0, fullHeight = 0;
    std::vector<ImageLayer> layers;
    // EXR: a part per layer (named after it, with the layer's channels).
    bool multiPart = false;
    // EXR: the scene-linear space the colour layers are in, when not the
    // working space (the caller converted them), and its MaterialX name for
    // the chromaticities (empty: none written).
    std::string colorSpace, colorSpaceMaterialX;
    // OpenImageIO attributes set on the file after the defaults (compression,
    // JPEG quality, oiio:dither, ...). The ones PrismRT owns (oiio:ColorSpace,
    // chromaticities, oiio:UnassociatedAlpha, oiio:subimagename, DateTime) are
    // ignored with a warning. 8-bit colour outputs are dithered unless this
    // sets oiio:dither to 0; data layers never are.
    std::vector<OiioAttribute> oiioAttributes;
};

// The channels of an AOV layer. The beauty layer is unprefixed R, G, B (and
// A with four components); other layers are prefixed with their name:
// colours and light AOVs <name>.R/G/B/A, vectors <name>.X/Y/Z, texture coordinates
// <name>.U/V, depths <name>.Z and ids <name>.id.
std::vector<std::string> LayerChannels(std::string const &layer, AovKind kind,
                                       int components, bool beauty);

// True for formats written as linear floats with every layer (EXR).
bool IsMultiChannelFormat(std::string const &path);

// Whether files of the path's format hold an alpha channel.
bool HoldsAlpha(std::string const &path);

// Display-encodes `count` pixels of `channels` (3, or 4 with premultiplied
// alpha) in place, as 8-bit outputs are: the colour unpremultiplied, then
// through the display and view (ApplyView), clamped to [0, 1]; alpha stays.
void EncodeForDisplay(float *pixels, size_t count, int channels, prism::color::ColorManagement const &color);

// Writes `image` to `path`. Layers that the format cannot hold are dropped
// with a message in *warnings. Throws std::runtime_error on failure.
void WriteImage(std::string const &path, Image const &image,
                prism::color::ColorManagement const &color,
                std::vector<std::string> *warnings = nullptr);

} // namespace prism::output
