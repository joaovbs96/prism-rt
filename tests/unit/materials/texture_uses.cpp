// Where materials read their images (Material::textureUses), which the GPU
// devices' texture plan relies on: fixed maps of the texture coordinates are
// found with their factors, and everything the plan cannot measure is told apart.
#include "material/mdl/context.h"
#include "material/mdl/mdl_material.h"
#include "renderer/renderer_options.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Kind = prism::TextureUse::Kind;

void require(bool condition, std::string const& message)
{
    if (!condition) throw std::runtime_error(message);
}

const std::string kImage = R"(
  <image name="Img" type="color3"><input name="file" type="filename" value="checker.ppm"/>)";
const std::string kEnd = "</image>\n";

std::string At(std::string const& node) { return "<input name=\"texcoord\" type=\"vector2\" nodename=\"" + node + "\"/>"; }

// A surface whose base colour is the node Img; `inputs` are more of its inputs.
std::string Document(std::string const& nodes, std::string const& inputs = {})
{
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n"
           "  <texcoord name=\"Uv\" type=\"vector2\"/>\n" + nodes + R"(
  <open_pbr_surface name="Surface" type="surfaceshader">
    <input name="base_color" type="color3" nodename="Img"/>)" + inputs + R"(
  </open_pbr_surface>
  <surfacematerial name="PrismMaterial" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="Surface"/>
  </surfacematerial>
</materialx>
)";
}

std::string Scaled(std::string const& name, std::string const& factor)
{
    return "  <multiply name=\"" + name + "\" type=\"vector2\"><input name=\"in1\" type=\"vector2\" nodename=\"Uv\"/>"
           "<input name=\"in2\" type=\"vector2\" value=\"" + factor + "\"/></multiply>\n";
}

class Harness {
public:
    Harness(char const* libraries, char const* mdlPath)
        : m_libraries(libraries), m_mdlPath(mdlPath), m_dir(std::filesystem::temp_directory_path() / "prism-texture-uses")
    {
        require(m_context.is_valid(), "MDL context initialization failed");
        std::filesystem::create_directories(m_dir);
        for (char const* name : {"checker.ppm", "other.ppm"}) {
            std::ofstream out(m_dir / name, std::ios::binary);
            out << "P6\n16 16\n255\n";
            for (int i = 0; i < 256; ++i) out << char(i) << char(255 - i) << char(name[0]);
        }
    }
    ~Harness()
    {
        std::error_code ec;
        std::filesystem::remove_all(m_dir, ec);
    }

    // The uses of the image `file`.
    std::vector<prism::TextureUse> Uses(std::string const& document, std::string const& file = "checker")
    {
        const auto path = m_dir / ("case_" + std::to_string(m_serial++) + ".mtlx");
        std::ofstream(path) << document;
        prism::MaterialSettings settings{prism::color::ColorManagement::Create({}),
                                         prism::RendererOptions::FromEnvironment().CacheRoot()};
        settings.generationCache = false;
        MDLMaterial material(path.string(), m_context, m_libraries, m_mdlPath, settings);
        require(material.is_valid(), "the material does not compile: " + path.filename().string());
        std::vector<prism::TextureUse> result;
        for (prism::TextureUse const& use : material.textureUses())
            if (use.image->sourcePath().stem() == file) result.push_back(use);
        return result;
    }

private:
    char const* m_libraries;
    char const* m_mdlPath;
    std::filesystem::path m_dir;
    mdl::Context m_context;
    int m_serial = 0;
};

bool Maps(prism::TextureUse const& use, float u, float v)
{
    return use.kind == Kind::Mapped && std::abs(std::abs(use.map[0]) - u) < 1e-3f * u &&
        std::abs(std::abs(use.map[4]) - v) < 1e-3f * v && std::abs(use.map[1]) < 1e-3f && std::abs(use.map[3]) < 1e-3f;
}

bool All(std::vector<prism::TextureUse> const& uses, bool (*test)(Kind))
{
    if (uses.empty()) return false;
    for (prism::TextureUse const& use : uses)
        if (!test(use.kind)) return false;
    return true;
}

} // namespace

int main()
{
    char const* libraries = std::getenv("PRISM_MATERIALX_LIBRARY_PATH");
    char const* mdlPath = std::getenv("PRISM_MATERIALX_MDL");
    if (!libraries || !mdlPath) {
        std::printf("skipped: no MaterialX libraries\n");
        return 77;
    }
    try {
        Harness h(libraries, mdlPath);
        auto uses = h.Uses(Document(kImage + kEnd));
        require(uses.size() == 1 && Maps(uses[0], 1.0f, 1.0f), "an image at the texture coordinates");
        uses = h.Uses(Document(Scaled("Tiled", "50, 20") + kImage + At("Tiled") + kEnd));
        require(uses.size() == 1 && Maps(uses[0], 50.0f, 20.0f), "a tiled image");

        // One file at two scales.
        const std::string twice = Scaled("Tiled", "8, 8") + kImage + kEnd + R"(
  <image name="Fine" type="float"><input name="file" type="filename" value="checker.ppm"/>)" + At("Tiled") + kEnd;
        uses = h.Uses(Document(twice, "<input name=\"specular_roughness\" type=\"float\" nodename=\"Fine\"/>"));
        bool one = false, eight = false;
        for (auto const& use : uses) {
            one = one || Maps(use, 1.0f, 1.0f);
            eight = eight || Maps(use, 8.0f, 8.0f);
        }
        require(one && eight, "an image read at two scales");

        // An image that is not read outside [0, 1] is known where enough probes read
        // it; a view keeps an unknown one whole.
        const std::string constant = R"(<input name="uaddressmode" type="string" value="constant"/>)"
                                     R"(<input name="vaddressmode" type="string" value="constant"/>)";
        uses = h.Uses(Document(Scaled("Tiled", "1, 1") + kImage + constant + At("Tiled") + kEnd));
        require(uses.size() == 1 && Maps(uses[0], 1.0f, 1.0f), "an image that is not read outside [0, 1]");
        uses = h.Uses(Document(Scaled("Tiled", "2, 2") + kImage + constant + At("Tiled") + kEnd));
        require(uses.size() == 1 && Maps(uses[0], 2.0f, 2.0f), "an image that is read in a quarter of it");
        require(All(h.Uses(Document(Scaled("Tiled", "40, 40") + kImage + constant + At("Tiled") + kEnd)),
                    [](Kind k) { return k != Kind::Mapped; }), "an image that no probe reads");
        // The same image again, larger and beside the texture coordinates' first
        // square: its map counts, or the image is unknown.
        const std::string beside = R"(
  <multiply name="Half" type="vector2"><input name="in1" type="vector2" nodename="Uv"/>
    <input name="in2" type="vector2" value="0.5, 0.5"/></multiply>
  <add name="Beside" type="vector2"><input name="in1" type="vector2" nodename="Half"/>
    <input name="in2" type="vector2" value="-1, 0"/></add>
  <image name="Large" type="float"><input name="file" type="filename" value="checker.ppm"/>)" + constant + At("Beside") + kEnd;
        for (std::string const& mode : {constant, std::string()}) {
            uses = h.Uses(Document(beside + kImage + mode + kEnd,
                                   "<input name=\"specular_roughness\" type=\"float\" nodename=\"Large\"/>"));
            bool half = false;
            for (auto const& use : uses) half = half || Maps(use, 0.5f, 0.5f) || use.kind != Kind::Mapped;
            require(half, "an image read again where most probes find nothing");
        }

        // Coordinates from the position, and from another image.
        const std::string position = R"(
  <position name="P" type="vector3" />
  <convert name="Planar" type="vector2"><input name="in" type="vector3" nodename="P"/></convert>)";
        require(All(h.Uses(Document(position + kImage + At("Planar") + kEnd)), [](Kind k) { return k == Kind::Unknown; }),
                "an image at the position");
        const std::string warped = R"(
  <image name="Warp" type="vector2"><input name="file" type="filename" value="other.ppm"/></image>
  <add name="Moved" type="vector2"><input name="in1" type="vector2" nodename="Uv"/>
    <input name="in2" type="vector2" nodename="Warp"/></add>)";
        require(All(h.Uses(Document(warped + kImage + At("Moved") + kEnd)), [](Kind k) { return k == Kind::Unknown; }),
                "an image at coordinates another one moves");
        uses = h.Uses(Document(warped + kImage + At("Moved") + kEnd), "other");
        require(uses.size() == 1 && Maps(uses[0], 1.0f, 1.0f), "the image that moves them");

        // Coordinates scaled by a primvar, whose value the mesh gives.
        const std::string byMesh = R"(
  <geompropvalue name="Tiling" type="float"><input name="geomprop" type="string" value="tiling"/>
    <input name="default" type="float" value="1"/></geompropvalue>
  <multiply name="Tiled" type="vector2"><input name="in1" type="vector2" nodename="Uv"/>
    <input name="in2" type="float" nodename="Tiling"/></multiply>)";
        require(All(h.Uses(Document(byMesh + kImage + At("Tiled") + kEnd)), [](Kind k) { return k == Kind::Unknown; }),
                "an image at coordinates scaled by a primvar");
        const std::string byInteger = R"(
  <geompropvalue name="Count" type="integer"><input name="geomprop" type="string" value="count"/>
    <input name="default" type="integer" value="1"/></geompropvalue>
  <convert name="Tiling" type="float"><input name="in" type="integer" nodename="Count"/></convert>
  <multiply name="Tiled" type="vector2"><input name="in1" type="vector2" nodename="Uv"/>
    <input name="in2" type="float" nodename="Tiling"/></multiply>)";
        require(All(h.Uses(Document(byInteger + kImage + At("Tiled") + kEnd)), [](Kind k) { return k == Kind::Unknown; }),
                "an image at coordinates scaled by an integer primvar");
        // A primvar elsewhere in the material changes no coordinates.
        const std::string tinted = R"(
  <geompropvalue name="Roughness" type="float"><input name="geomprop" type="string" value="roughness"/>
    <input name="default" type="float" value="0.5"/></geompropvalue>)";
        uses = h.Uses(Document(tinted + kImage + kEnd,
                               "<input name=\"specular_roughness\" type=\"float\" nodename=\"Roughness\"/>"));
        require(uses.size() == 1 && Maps(uses[0], 1.0f, 1.0f), "an image beside a primvar");
        // The texture coordinates under their name are the texture coordinates.
        const std::string named = R"(
  <geompropvalue name="St" type="vector2"><input name="geomprop" type="string" value="st"/></geompropvalue>)";
        uses = h.Uses(Document(named + kImage + At("St") + kEnd));
        require(uses.size() == 1 && Maps(uses[0], 1.0f, 1.0f), "the texture coordinates by name");

        // A cutout and a height read the finest level.
        const std::string mask = kImage + kEnd + R"(
  <image name="Mask" type="float"><input name="file" type="filename" value="other.ppm"/></image>)";
        const auto finest = [](Kind k) { return k == Kind::Finest || k == Kind::Unknown; };
        require(All(h.Uses(Document(mask, "<input name=\"geometry_opacity\" type=\"float\" nodename=\"Mask\"/>"), "other"),
                    [](Kind k) { return k == Kind::Finest; }), "a cutout");
        const std::string bump = mask + R"(
  <bump name="Bump" type="vector3"><input name="height" type="float" nodename="Mask"/></bump>)";
        require(All(h.Uses(Document(bump, "<input name=\"geometry_normal\" type=\"vector3\" nodename=\"Bump\"/>"), "other"),
                    finest), "a height");
        uses = h.Uses(Document(bump, "<input name=\"geometry_normal\" type=\"vector3\" nodename=\"Bump\"/>"));
        require(uses.size() == 1 && Maps(uses[0], 1.0f, 1.0f), "the colour beside a height");
    } catch (std::exception const& e) {
        std::fprintf(stderr, "FAILED: %s\n", e.what());
        return 1;
    }
    std::printf("the images' coordinates are found\n");
    return 0;
}
