#pragma once

// Textures whose alpha is the cutout of the material that reads them. The file
// gets a second, marked name in the material cache, by which the texture runtime
// prepares it with TexturePrepareOptions::alphaWeightedLevels.

#include "core/internal_export.h"

#include <MaterialXCore/Document.h>

#include <algorithm>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace prism::materialx {

// Whether a published file (its name or path) is marked.
PRISM_INTERNAL_API bool IsCutoutResource(std::string_view file);

// The marked name of a texture of the material cache ("<sha1>.png",
// "<sha1>.<UDIM>.png"); empty for other files and marked ones.
PRISM_INTERNAL_API std::string CutoutResourceName(std::string_view name);

// Gives `name`, a texture of the material cache in `directory`, its marked name
// too, as a hard link or, where the file system has none, a copy. Returns that
// name; empty if it cannot be written.
PRISM_INTERNAL_API std::string PublishCutoutResource(std::filesystem::path const& directory, std::string const& name);

// The files whose alpha is the opacity of a surface shader, read as such or
// through nodes that keep its meaning (a factor, a clamp, a threshold). `Graph`
// is DocumentGraph (cutout_textures.cpp) or CapturedCutoutGraph.
template <class Graph>
void CollectCutoutFiles(Graph const& graph, typename Graph::Node const& surface, std::set<std::string>* files)
{
    using Node = typename Graph::Node;
    // `alpha`: only the fourth component of the value is wanted.
    auto follow = [&](auto const& self, Node const& from, char const* input, bool alpha, int depth) -> void {
        const std::pair<Node, std::string> source = graph.source(from, input);
        const Node& node = source.first;
        const std::string& output = source.second;
        if (!node || depth > 32) return;
        const std::string category = graph.category(node);
        auto is = [&](std::initializer_list<std::string_view> names) {
            return std::find(names.begin(), names.end(), category) != names.end();
        };
        auto next = [&](char const* name, bool fourth) { self(self, node, name, fourth, depth + 1); };
        if (is({"image", "tiledimage", "hextiledimage", "gltf_image", "gltf_colorimage", "UsdUVTexture"})) {
            if (!alpha && output != "a" && output != "outa") return;
            if (std::string file = graph.file(node); !file.empty()) files->insert(std::move(file));
        } else if (is({"extract"})) {
            if (graph.number(node, "index") == 3.0f) next("in", true);
        } else if (is({"separate4"})) {
            if (output == "outa" || output == "outw") next("in", true);
        } else if (is({"swizzle"})) {
            const std::string channels = graph.text(node, "channels");
            if (!channels.empty() && channels.find_first_not_of("aw") == std::string::npos) next("in", true);
        } else if (is({"combine2", "combine4"})) {
            if (alpha) next(category == "combine2" ? "in2" : "in4", false);
        } else if (is({"combine3"})) {
            next("in1", false);
        } else if (is({"convert"})) {
            if (!alpha) next("in", false);
        } else if (is({"dot", "clamp", "smoothstep"})) {
            next("in", alpha);
        } else if (is({"power"})) {
            next("in1", alpha);
        } else if (is({"multiply", "min"})) {
            next("in1", alpha);
            next("in2", alpha);
        } else if (is({"ifgreater", "ifgreatereq"})) {
            // A threshold: opaque above it.
            const float above = graph.number(node, "in1").value_or(0.0f), below = graph.number(node, "in2").value_or(0.0f);
            if (above > below) next("value1", alpha);
            if (above < below) next("value2", alpha);
        }
    };
    auto shader = [&](auto const& self, Node const& node, int depth) -> void {
        for (char const* opacity : {"opacity", "geometry_opacity", "presence"})
            follow(follow, node, opacity, false, 0);
        // glTF's alpha, unless its mode is OPAQUE.
        if (graph.number(node, "alpha_mode").value_or(0.0f) != 0.0f) follow(follow, node, "alpha", false, 0);
        // Mixed surface shaders.
        for (char const* input : {"fg", "bg"})
            if (const auto [mixed, output] = graph.source(node, input); mixed && depth < 8) self(self, mixed, depth + 1);
    };
    if (surface) shader(shader, surface, 0);
}

// Before the MDL generation: gives every image of `doc` that reads a cutout's
// file of `material` the name that `publish` returns for it (empty: keeps its
// own). Returns the number of inputs changed.
PRISM_INTERNAL_API size_t MarkCutoutTextures(MaterialX::DocumentPtr const& doc, std::string const& material,
                                             std::function<std::string(std::string const&)> const& publish);

} // namespace prism::materialx
