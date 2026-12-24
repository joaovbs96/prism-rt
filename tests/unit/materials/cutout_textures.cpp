// Which textures of a document have an alpha that is the material's cutout,
// and their files' second, marked name (material/materialx/cutout_textures.h).
#include "material/materialx/cutout_textures.h"

#include "cache/policy.h"
#include "core/utf8_path.h"

#include <MaterialXFormat/XmlIo.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <system_error>
#include <tuple>
#include <vector>

namespace fs = std::filesystem;
namespace mx = MaterialX;
using namespace prism::materialx;
using prism::cache::CutoutFileName;
using prism::cache::IsCutoutFile;

namespace {

int failures = 0;

void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

const std::string kDigest = "0CC8A1CEC1C3E4A92BD447B26208381008CBACCB";

void names()
{
    const std::string file = kDigest + ".png", marked = kDigest + ".cutout.png";
    check(CutoutFileName(file) == marked, "the marked name of a file");
    check(CutoutFileName("/" + file) == "/" + marked, "the marked name of a file below the resource root");
    check(CutoutFileName("/session/" + file) == "/session/" + marked, "the marked name of a file in a folder");
    check(CutoutFileName(kDigest + ".<UDIM>.png") == kDigest + ".cutout.<UDIM>.png", "the marked name of UDIM tiles");
    for (std::string const& other : {std::string("leaf.png"), marked, std::string(), kDigest, "x" + file,
                                     std::string("maps/leaf.cutout.png")})
        check(CutoutFileName(other).empty(), "'" + other + "' has a marked name");
    for (std::string const& yes : {marked, "cache\\materials\\" + marked, "/cache/materials/" + marked,
                                   kDigest + ".cutout.1001.png"})
        check(IsCutoutFile(yes), "'" + yes + "' is not recognised");
    for (std::string const& no : {file, std::string("leaf.cutout.png"), std::string(), marked + "/" + file,
                                  kDigest + ".cutouts.png"})
        check(!IsCutoutFile(no), "'" + no + "' is taken for a cutout's texture");
}

std::string text(fs::path const& path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void publishing()
{
    const fs::path root = fs::temp_directory_path() / "prism-cutout-textures-test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);
    auto write = [&](std::string const& name, std::string const& content) {
        std::ofstream(root / name, std::ios::binary) << content;
    };
    write(kDigest + ".png", "leaf");
    check(PublishCutoutResource(root, "/" + kDigest + ".png") == "/" + kDigest + ".cutout.png", "a file's marked name");
    const fs::path marked = root / (kDigest + ".cutout.png");
    check(text(marked) == "leaf" && text(root / (kDigest + ".png")) == "leaf", "the content of both names");
    const auto info = prism::cache::Classify("materials/" + kDigest + ".cutout.png");
    check(info.cutout && !prism::cache::Classify("materials/" + kDigest + ".png").cutout, "the cache knows the mark");
    if (fs::hard_link_count(marked, ec) == 2 && !ec)
        check(prism::cache::CountedBytes(info, marked, 4) == 0, "a second name counts twice");
    fs::copy_file(marked, root / "copy", ec);
    check(prism::cache::CountedBytes(info, root / "copy", 4) == 4, "a copy does not count");
    check(PublishCutoutResource(root, kDigest + ".png") == kDigest + ".cutout.png", "a file published before");

    for (char const* tile : {"1001", "1002"}) write(kDigest + "." + tile + ".png", tile);
    check(PublishCutoutResource(root, "/" + kDigest + ".<UDIM>.png") == "/" + kDigest + ".cutout.<UDIM>.png",
          "a UDIM family's marked name");
    check(text(root / (kDigest + ".cutout.1002.png")) == "1002", "a tile's content");

    check(PublishCutoutResource(root, std::string(40, 'A') + ".png").empty(), "a missing file is published");
    check(PublishCutoutResource(root, std::string(40, 'A') + ".<UDIM>.png").empty(), "a missing family is published");
    check(PublishCutoutResource(root, "leaf.png").empty(), "a file that is not of the cache is published");
    fs::remove_all(root, ec);
}

// The images of a document marked for its material `mat`: "color" and "rgba"
// read the same file by their own, "other" another one.
std::vector<std::string> marked(std::string const& shader, std::string const& nodes = {})
{
    const mx::DocumentPtr doc = mx::createDocument();
    mx::readFromXmlString(doc, R"(<?xml version="1.0"?><materialx version="1.39">
  <image name="color" type="color3"><input name="file" type="filename" value="leaf.png"/></image>
  <image name="rgba" type="color4"><input name="file" type="filename" value="leaf.png"/></image>
  <image name="other" type="float"><input name="file" type="filename" value="other.png"/></image>
  <extract name="alpha" type="float">
    <input name="in" type="color4" nodename="rgba"/><input name="index" type="integer" value="3"/></extract>
  <extract name="red" type="float">
    <input name="in" type="color4" nodename="rgba"/><input name="index" type="integer" value="0"/></extract>
  )" + nodes + shader + R"(
  <surfacematerial name="mat" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="surface"/></surfacematerial>
</materialx>)");
    std::vector<std::string> asked, result;
    const size_t changed = MarkCutoutTextures(doc, "mat", [&](std::string const& file) {
        asked.push_back(file);
        return "marked_" + file;
    });
    for (auto const& image : doc->getNodes())
        if (const auto file = image->getInput("file"); file && file->getValueString().starts_with("marked_"))
            result.push_back(image->getName());
    check(changed == result.size() && asked.empty() == result.empty(), "the inputs changed are not counted");
    return result;
}

std::string surface(std::string const& type, std::string const& inputs)
{
    return "<" + type + " name=\"surface\" type=\"surfaceshader\"><input name=\"base_color\" type=\"color3\" "
           "nodename=\"color\"/>" + inputs + "</" + type + ">";
}

std::string from(std::string const& input, std::string const& node, std::string const& output = {})
{
    return "<input name=\"" + input + "\" type=\"float\" nodename=\"" + node + "\"" +
        (output.empty() ? "" : " output=\"" + output + "\"") + "/>";
}

std::string number(std::string const& input, std::string const& value, std::string const& type = "float")
{
    return "<input name=\"" + input + "\" type=\"" + type + "\" value=\"" + value + "\"/>";
}

std::string node(std::string const& category, std::string const& name, std::string const& inputs,
                 std::string const& type = "float")
{
    return "<" + category + " name=\"" + name + "\" type=\"" + type + "\">" + inputs + "</" + category + ">";
}

void documents()
{
    const std::vector<std::string> leaf{"color", "rgba"}, none;
    auto opacity = [](std::string const& last, std::string const& nodes = {}) {
        return marked(surface("open_pbr_surface", from("geometry_opacity", last)), nodes);
    };
    check(opacity("alpha") == leaf, "the alpha as the opacity: every lookup of the file is marked");
    check(marked(surface("standard_surface", from("opacity", "grey")),
                 node("convert", "grey", from("in", "alpha"), "color3")) == leaf, "standard_surface's colour opacity");
    check(opacity("cut", node("multiply", "cut", from("in1", "alpha") + number("in2", "0.5"))) == leaf, "a factor");
    check(opacity("cut", node("clamp", "cut", from("in", "alpha"))) == leaf, "a clamp");
    check(opacity("cut", node("ifgreatereq", "cut", from("value1", "alpha") + number("value2", "0.5") +
                              number("in1", "1") + number("in2", "0"))) == leaf, "a threshold");
    check(marked(surface("UsdPreviewSurface", "<input name=\"opacity\" type=\"float\" nodename=\"uv\" output=\"a\"/>"),
                 "<UsdUVTexture name=\"uv\" type=\"multioutput\"><input name=\"file\" type=\"filename\" "
                 "value=\"leaf.png\"/></UsdUVTexture>") == std::vector<std::string>{"color", "rgba", "uv"},
          "UsdUVTexture's output a");
    check(opacity("cut", "<separate4 name=\"parts\" type=\"multioutput\"><input name=\"in\" type=\"color4\" "
                         "nodename=\"rgba\"/></separate4>" +
                         node("clamp", "cut", "<input name=\"in\" type=\"float\" nodename=\"parts\" output=\"outa\"/>")) ==
              leaf, "separate4's output outa");

    check(marked(surface("open_pbr_surface", "")) == none, "no opacity");
    check(marked(surface("open_pbr_surface", number("geometry_opacity", "0.5"))) == none, "a constant opacity");
    check(opacity("red") == none, "a colour channel as the opacity");
    check(opacity("other") == none, "a file of the opacity alone");
    // What keeps some of a texel of alpha 0 keeps the plain levels.
    check(opacity("cut", node("invert", "cut", from("in", "alpha"))) == none, "the alpha inverted");
    check(opacity("cut", node("clamp", "cut", from("in", "alpha") + number("low", "0.1"))) == none, "a clamp above 0");
    check(opacity("cut", node("clamp", "cut", from("in", "alpha") + from("low", "other"))) == none, "a clamp by a texture");
    check(opacity("cut", node("smoothstep", "cut", from("in", "alpha"))) == leaf, "a smoothstep");
    check(opacity("cut", node("smoothstep", "cut", from("in", "alpha") + number("low", "1") + number("high", "0"))) ==
              none, "a falling smoothstep");
    check(opacity("cut", node("ifgreater", "cut", from("value1", "alpha") + number("value2", "0.5") +
                              number("in1", "1") + number("in2", "0.2"))) == none, "a threshold with a rest below");
    check(opacity("cut", node("ifgreater", "cut", from("value1", "alpha") + number("value2", "0.5") +
                              number("in1", "0") + number("in2", "1"))) == none, "opaque below a threshold");
    check(opacity("cut", node("ifgreater", "cut", number("value1", "0.5") + from("value2", "alpha") +
                              number("in1", "0") + number("in2", "1"))) == leaf, "a threshold before the alpha");
    check(opacity("cut", node("ifgreatereq", "cut", from("value1", "alpha") + number("value2", "0") +
                              number("in1", "1"))) == none, "a threshold that everything passes");
    for (auto const& [scale, bias, expected] :
         {std::tuple{"1, 1, 1, -1", "0, 0, 0, 1", none}, std::tuple{"1, 1, 1, 1", "0, 0, 0, 0.25", none},
          std::tuple{"0.5, 0.5, 0.5, 0.5", "0.1, 0.1, 0.1, 0", std::vector<std::string>{"color", "rgba", "uv"}}})
        check(marked(surface("UsdPreviewSurface", from("opacity", "uv", "a")),
                     node("UsdUVTexture", "uv", number("file", "leaf.png", "filename") + number("scale", scale, "vector4") +
                                                    number("bias", bias, "vector4"), "multioutput")) == expected,
              std::string("UsdUVTexture's scale ") + scale + " and bias " + bias);
    check(marked(surface("standard_surface", from("opacity", "grey")),
                 node("combine3", "grey", from("in1", "alpha") + from("in2", "alpha") + from("in3", "other"), "color3")) ==
              none, "an opacity of two files");
    check(marked(surface("open_pbr_surface", from("specular_roughness", "alpha"))) == none,
          "the alpha as another parameter");
    // glTF: by the alpha mode.
    for (auto const& [mode, expected] : {std::pair{"0", none}, std::pair{"1", leaf}, std::pair{"2", leaf}})
        check(marked(surface("gltf_pbr", from("alpha", "alpha") + number("alpha_mode", mode, "integer"))) == expected,
              std::string("glTF alpha mode ") + mode);
    check(marked(surface("gltf_pbr", from("alpha", "alpha"))) == none, "glTF without an alpha mode");
    check(marked(surface("gltf_pbr", from("alpha", "alpha") + number("alpha_mode", "1", "integer") +
                                     number("alpha_cutoff", "0"))) == none, "a glTF mask that keeps everything");
    // A mix of surfaces, where both or one have the cutout.
    for (bool both : {true, false}) {
        const std::string alpha = from("geometry_opacity", "alpha");
        const std::string mix = node("open_pbr_surface", "one", alpha, "surfaceshader") +
            node("open_pbr_surface", "two", both ? alpha : std::string(), "surfaceshader") +
            "<mix name=\"surface\" type=\"surfaceshader\"><input name=\"fg\" type=\"surfaceshader\" nodename=\"one\"/>"
            "<input name=\"bg\" type=\"surfaceshader\" nodename=\"two\"/>" + number("mix", "0.5") + "</mix>";
        check(marked(mix) == (both ? leaf : none), both ? "a mix of cutouts" : "a mix with an opaque surface");
    }

    // Through a node graph and its interface.
    const mx::DocumentPtr doc = mx::createDocument();
    mx::readFromXmlString(doc, R"(<?xml version="1.0"?><materialx version="1.39">
  <nodegraph name="graph">
    <input name="map" type="filename" value="leaf.png"/>
    <image name="rgba" type="color4"><input name="file" type="filename" interfacename="map"/></image>
    <extract name="alpha" type="float">
      <input name="in" type="color4" nodename="rgba"/><input name="index" type="integer" value="3"/></extract>
    <output name="opacity" type="float" nodename="alpha"/>
  </nodegraph>
  <open_pbr_surface name="surface" type="surfaceshader">
    <input name="geometry_opacity" type="float" nodegraph="graph" output="opacity"/></open_pbr_surface>
  <surfacematerial name="mat" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="surface"/></surfacematerial>
</materialx>)");
    check(MarkCutoutTextures(doc, "mat", [](std::string const& file) { return "marked_" + file; }) == 1 &&
              doc->getNodeGraph("graph")->getInput("map")->getValueString() == "marked_leaf.png",
          "a node graph's interface");
    check(MarkCutoutTextures(doc, "mat", [](std::string const&) { return std::string(); }) == 0 &&
              doc->getNodeGraph("graph")->getInput("map")->getValueString() == "marked_leaf.png",
          "a file that cannot be published keeps its name");
}

} // namespace

int main()
{
    names();
    publishing();
    documents();
    if (failures) return 1;
    std::cout << "cutout textures: ok\n";
    return 0;
}
