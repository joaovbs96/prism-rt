#pragma once

// Textures whose alpha is the cutout of the material that reads them. The file
// gets a second, marked name in the material cache (cache::kCutoutMark), by which
// the texture runtime prepares it with TexturePrepareOptions::alphaWeightedLevels.

#include "core/internal_export.h"

#include <MaterialXCore/Document.h>

#include <algorithm>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace prism::materialx {

// Gives `name`, a texture of the material cache in `directory`, its marked name
// too, as a hard link or, where the file system has none, a copy. Returns that
// name; empty if it cannot be written.
PRISM_INTERNAL_API std::string PublishCutoutResource(std::filesystem::path const& directory, std::string const& name);

// The files whose alpha is the opacity of a surface shader, read as such or
// through nodes that leave nothing of a texel of alpha 0 (a factor, a clamp, a
// threshold): their levels ignore the colour of such texels. `Graph` is
// DocumentGraph (cutout_textures.cpp) or CapturedCutoutGraph.
template <class Graph>
void CollectCutoutFiles(Graph const& graph, typename Graph::Node const& surface, std::set<std::string>* files)
{
    using Node = typename Graph::Node;
    // `alpha`: only the fourth component of the value is wanted.
    auto follow = [&](auto const& self, Node const& from, char const* input, bool alpha, int depth,
                      std::set<std::string>* found) -> void {
        const std::pair<Node, std::string> source = graph.source(from, input);
        const Node& node = source.first;
        const std::string& output = source.second;
        if (!node || depth > 32) return;
        const std::string category = graph.category(node);
        auto is = [&](std::initializer_list<std::string_view> names) {
            return std::find(names.begin(), names.end(), category) != names.end();
        };
        auto next = [&](char const* name, bool fourth) { self(self, node, name, fourth, depth + 1, found); };
        // An input's constant, `absent` without one. A connected input is a
        // NaN, which fails every comparison.
        auto constant = [&](char const* name, float absent) {
            return graph.has(node, name) ? graph.number(node, name).value_or(std::numeric_limits<float>::quiet_NaN()) : absent;
        };
        if (is({"image", "tiledimage", "hextiledimage", "gltf_image", "gltf_colorimage", "UsdUVTexture"})) {
            if (!alpha && output != "a" && output != "outa") return;
            // The alpha is scaled, then biased.
            if (is({"UsdUVTexture"}) && !(constant("scale", 1.0f) > 0.0f && constant("bias", 0.0f) == 0.0f)) return;
            if (std::string file = graph.file(node); !file.empty()) found->insert(std::move(file));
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
            if (graph.source(node, "in2") == graph.source(node, "in1") &&
                graph.source(node, "in3") == graph.source(node, "in1"))
                next("in1", false);
        } else if (is({"convert"})) {
            if (!alpha) next("in", false);
        } else if (is({"dot"})) {
            next("in", alpha);
        } else if (is({"clamp"})) {
            if (constant("low", 0.0f) <= 0.0f) next("in", alpha);
        } else if (is({"smoothstep"})) {
            const float low = constant("low", 0.0f);
            if (low >= 0.0f && low < constant("high", 1.0f)) next("in", alpha);
        } else if (is({"power"})) {
            if (constant("in2", 1.0f) > 0.0f) next("in1", alpha);
        } else if (is({"multiply", "min"})) {
            next("in1", alpha);
            next("in2", alpha);
        } else if (is({"ifgreater", "ifgreatereq"})) {
            // A threshold that an alpha of 0 fails, with nothing below it: in1
            // where value1 is greater, else in2.
            const bool orEqual = is({"ifgreatereq"});
            const float value1 = constant("value1", 1.0f), value2 = constant("value2", 0.0f);
            if (constant("in2", 0.0f) <= 0.0f && (orEqual ? value2 > 0.0f : value2 >= 0.0f)) next("value1", alpha);
            if (constant("in1", 0.0f) <= 0.0f && (orEqual ? value1 >= 0.0f : value1 > 0.0f)) next("value2", alpha);
        }
    };
    auto shader = [&](auto const& self, Node const& node, int depth) -> std::set<std::string> {
        std::set<std::string> found;
        // A mix shows a texel that one of its surfaces shows.
        if (graph.has(node, "fg") || graph.has(node, "bg")) {
            const Node fg = graph.source(node, "fg").first, bg = graph.source(node, "bg").first;
            if (!fg || !bg || depth > 8) return found;
            found = self(self, fg, depth + 1);
            const std::set<std::string> others = self(self, bg, depth + 1);
            std::erase_if(found, [&](std::string const& file) { return !others.contains(file); });
            return found;
        }
        for (char const* opacity : {"opacity", "geometry_opacity", "presence"})
            follow(follow, node, opacity, false, 0, &found);
        // glTF's alpha, unless its mode is OPAQUE or its MASK keeps everything.
        const float mode = graph.number(node, "alpha_mode").value_or(0.0f);
        const float cutoff = graph.number(node, "alpha_cutoff").value_or(0.5f);
        if (mode != 0.0f && !(mode == 1.0f && cutoff <= 0.0f)) follow(follow, node, "alpha", false, 0, &found);
        return found;
    };
    if (surface) files->merge(shader(shader, surface, 0));
}

// Before the MDL generation: gives every image of `doc` that reads a cutout's
// file of `material` the name that `publish` returns for it (empty: keeps its
// own). Returns the number of inputs changed.
PRISM_INTERNAL_API size_t MarkCutoutTextures(MaterialX::DocumentPtr const& doc, std::string const& material,
                                             std::function<std::string(std::string const&)> const& publish);

} // namespace prism::materialx
