// glTF -> MaterialX gltf_pbr conversion (src/gltf/gltf_material.cpp):
// the document structure for each mapped feature of the fixtures in
// tests/gltf, validity against the standard library, and MDL generation with
// the colour transforms into ACEScg.
//
// prism_gltf_material_test <tests/gltf directory>
// prism_gltf_material_test --check-normal-map <render of normal_map.gltf>
//   (camera at 0,0,6 looking at the origin, vertical FOV 40 degrees): each
//   normal-mapped half shades like the quad rotated to its mapped normal.
// prism_gltf_material_test --check-thin <render of thin_transmission.gltf>
//   (camera at 0,0,8 looking at the origin, vertical FOV 30 degrees): thin
//   walls show the stripes behind them in place, the solid sphere does not.
// prism_gltf_material_test --check-unit-ior <render of unit_ior.gltf>
//   (the same camera): solid glass of IOR 1 leaves the stripes in place and
//   unattenuated, the IOR 1.5 sphere does not.
// prism_gltf_material_test --check-emission-unlit <render of emission_unlit.gltf> dark|bright
//   (camera at 0,0,8 looking at the origin, vertical FOV 30 degrees, linear
//   Rec.709): emission does not depend on transmission, and unlit quads show
//   their base colour in a black or a white environment.
// prism_gltf_material_test --check-variants <render of variants.gltf> default|green_variant|blue_variant
//   (camera at 0,0,8 looking at the origin, vertical FOV 30 degrees, black environment): each quad
//   shows the material the selected variant maps it to, or its own.
// prism_gltf_material_test --check-error-material <render>: the geometry of a
//   render whose materials failed shows the magenta error material.
// prism_gltf_material_test --check-back-emission <render of gltf_double_sided_emission.usda>:
//   the back of a double-sided emissive gltf_pbr quad emits as its front does,
//   the back of a single-sided one does not.
#include "gltf/gltf_material.h"
#include "material/materialx/mdl_generator.h"
#include "material/materialx/loader.h"
#include "color/color_management.h"

#include <MaterialXCore/Material.h>
#include <MaterialXFormat/XmlIo.h>
#include <OpenImageIO/imagebuf.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace mx = MaterialX;

namespace {

int failures = 0;

void Check(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << "\n";
        ++failures;
    }
}

tinygltf::Model Load(const std::filesystem::path& path)
{
    tinygltf::TinyGLTF loader;
    loader.SetImagesAsIs(true);
    tinygltf::Model model;
    std::string err, warn;
    const bool ok = path.extension() == ".glb" ? loader.LoadBinaryFromFile(&model, &err, &warn, path.string())
                                               : loader.LoadASCIIFromFile(&model, &err, &warn, path.string());
    if (!ok) throw std::runtime_error("cannot load " + path.string() + ": " + err);
    return model;
}

int MaterialIndex(const tinygltf::Model& model, const std::string& name)
{
    for (size_t i = 0; i < model.materials.size(); ++i)
        if (model.materials[i].name == name) return int(i);
    throw std::runtime_error("no material " + name);
}

struct Converted {
    prism::gltf::MaterialConversion conversion;
    std::set<int> images;
    mx::NodePtr shader;
};

Converted Convert(const tinygltf::Model& model, int material, bool vertexColor = false)
{
    Converted result;
    prism::gltf::MaterialConversionOptions options;
    options.vertexColor = vertexColor;
    options.imageFile = [&](int image) {
        result.images.insert(image);
        return "image_" + std::to_string(image) + ".png";
    };
    result.conversion = prism::gltf::ConvertGltfMaterial(model, material, options);
    auto materials = result.conversion.document->getMaterialNodes();
    if (materials.size() != 1 || materials[0]->getName() != prism::gltf::kMaterialName)
        throw std::runtime_error("expected one surfacematerial");
    auto shaders = mx::getShaderNodes(materials[0]);
    if (shaders.size() != 1 || shaders[0]->getCategory() != "gltf_pbr")
        throw std::runtime_error("expected one gltf_pbr shader");
    result.shader = shaders[0];
    return result;
}

mx::NodePtr Upstream(const mx::NodePtr& node, const std::string& input)
{
    auto port = node->getInput(input);
    return port ? port->getConnectedNode() : nullptr;
}

template <class T>
bool Value(const mx::NodePtr& node, const std::string& input, const T& expected)
{
    auto port = node ? node->getInput(input) : nullptr;
    if (!port || !port->getValue() || !port->getValue()->isA<T>()) return false;
    if constexpr (std::is_same_v<T, float>)
        return std::abs(port->getValue()->asA<float>() - expected) < 1e-5f;
    else
        return port->getValue()->asA<T>() == expected;
}

std::string ColorSpace(const mx::NodePtr& node, const std::string& input)
{
    auto port = node ? node->getInput(input) : nullptr;
    return port ? port->getColorSpace() : "<missing>";
}

bool IsChannel(const mx::NodePtr& node, int index)
{
    return node && node->getCategory() == "extract" && Value(node, "index", index);
}

void TestFactors(const std::filesystem::path& dir)
{
    const auto model = Load(dir / "metal_rough_spheres.gltf");
    auto dielectric = Convert(model, 0);
    Check(Value(dielectric.shader, "base_color", mx::Color3(0.8f, 0.2f, 0.15f)), "factor base colour value");
    Check(ColorSpace(dielectric.shader, "base_color") == "lin_rec709", "base colour factor tagged lin_rec709");
    Check(Value(dielectric.shader, "metallic", 0.0f) && Value(dielectric.shader, "roughness", 0.1f),
          "metallic and roughness factors");
    Check(!dielectric.shader->getInput("alpha_mode") && !dielectric.shader->getInput("normal"),
          "opaque material without normal map sets neither");
    Check(dielectric.images.empty() && dielectric.conversion.warnings.empty(), "factor-only material");
    auto metal = Convert(model, 7);
    Check(Value(metal.shader, "metallic", 1.0f) && Value(metal.shader, "roughness", 1.0f), "metal factors");
}

void TestTextured(const std::filesystem::path& dir)
{
    const auto model = Load(dir / "textured.gltf");
    auto textured = Convert(model, MaterialIndex(model, "textured"));
    const auto& shader = textured.shader;
    // base_color <- convert <- multiply(factor) <- gltf_image color4 (sRGB)
    auto convert = Upstream(shader, "base_color");
    Check(convert && convert->getCategory() == "convert", "base colour converts color4 to color3");
    auto factor = convert ? Upstream(convert, "in") : nullptr;
    Check(factor && factor->getCategory() == "multiply" && ColorSpace(factor, "in2") == "lin_rec709" &&
              Value(factor, "in2", mx::Color4(1.0f, 0.9f, 0.8f, 1.0f)),
          "base colour factor multiplies the texture, tagged lin_rec709");
    auto base = factor ? Upstream(factor, "in1") : nullptr;
    Check(base && base->getCategory() == "gltf_image" && base->getType() == "color4", "base colour gltf_image");
    Check(ColorSpace(base, "file") == "srgb_texture", "base colour texture is sRGB");
    Check(Value(base, "offset", mx::Vector2(0.25f, 0.5f)) && Value(base, "scale", mx::Vector2(2.0f, 3.0f)) &&
              Value(base, "rotate", float(0.5 * 180.0 / 3.14159265358979323846)),
          "KHR_texture_transform offset/scale/rotation (degrees)");
    Check(Value(base, "operationorder", 0), "KHR_texture_transform applies T * R * S (place2d order 0)");
    // Metallic (B) and roughness (G) from one raw lookup.
    auto metallic = Upstream(shader, "metallic"), roughness = Upstream(shader, "roughness");
    Check(IsChannel(metallic, 2) && IsChannel(roughness, 1), "metallic = B, roughness = G");
    auto orm = metallic ? Upstream(metallic, "in") : nullptr;
    Check(orm && orm == Upstream(roughness, "in") && orm->getType() == "vector3" &&
              ColorSpace(orm, "file").empty(),
          "metallic-roughness texture is one raw vector3 lookup");
    // Normal map with scale.
    auto normal = Upstream(shader, "normal");
    Check(normal && normal->getCategory() == "normalmap" && Value(normal, "scale", 0.5f) &&
              Upstream(normal, "in") && Upstream(normal, "in")->getCategory() == "gltf_image" &&
              ColorSpace(Upstream(normal, "in"), "file").empty(),
          "normal texture through normalmap with its scale, raw");
    // Emissive texture on TEXCOORD_1.
    auto emissive = Upstream(shader, "emissive");
    Check(emissive && emissive->getCategory() == "multiply" && ColorSpace(emissive, "in2") == "lin_rec709",
          "emissive factor multiplies the texture");
    auto emissiveImage = emissive ? Upstream(emissive, "in1") : nullptr;
    Check(emissiveImage && ColorSpace(emissiveImage, "file") == "srgb_texture", "emissive texture is sRGB");
    auto texcoord = emissiveImage ? Upstream(emissiveImage, "texcoord") : nullptr;
    Check(texcoord && texcoord->getCategory() == "geompropvalue" &&
              Value(texcoord, "geomprop", std::string(prism::gltf::kTexcoord1Primvar)),
          "TEXCOORD_1 is the TEXCOORD_1 primvar");
    Check(textured.conversion.texcoordSets == 2u && !textured.conversion.usesVertexColor, "primvar use reported");
    Check(!Upstream(base, "texcoord"), "TEXCOORD_0 is the default texture coordinate");

    auto clamped = Convert(model, MaterialIndex(model, "clamped_vertex_color"), true);
    auto rgb = Upstream(clamped.shader, "base_color");
    auto colored = rgb ? Upstream(rgb, "in") : nullptr;
    Check(colored && colored->getCategory() == "multiply", "vertex colour multiplies the base colour");
    auto vertex = colored ? Upstream(colored, "in2") : nullptr;
    Check(vertex && vertex->getCategory() == "geompropvalue" && vertex->getType() == "color4" &&
              Value(vertex, "geomprop", std::string(prism::gltf::kColor0Primvar)),
          "COLOR_0 primvar");
    auto image = colored ? Upstream(colored, "in1") : nullptr;
    // The sampler's magFilter alone is NEAREST: minified texels still filter.
    Check(image && Value(image, "uaddressmode", std::string("clamp")) &&
              Value(image, "vaddressmode", std::string("mirror")) && !image->getInput("filtertype"),
          "sampler wrap modes, and linear filtering with a NEAREST magFilter alone");
    // Point sampling needs both filters NEAREST.
    auto nearest = model;
    for (auto& sampler : nearest.samplers)
        if (sampler.magFilter == TINYGLTF_TEXTURE_FILTER_NEAREST) sampler.minFilter = TINYGLTF_TEXTURE_FILTER_NEAREST;
    auto pointSampled = Convert(nearest, MaterialIndex(nearest, "clamped_vertex_color"), true);
    auto pointRgb = Upstream(pointSampled.shader, "base_color");
    auto pointColored = pointRgb ? Upstream(pointRgb, "in") : nullptr;
    auto pointImage = pointColored ? Upstream(pointColored, "in1") : nullptr;
    Check(pointImage && Value(pointImage, "filtertype", std::string("closest")),
          "nearest filtering when magFilter and minFilter are NEAREST");
    Check(clamped.conversion.usesVertexColor, "vertex colour use reported");
    Check(!clamped.shader->getInput("alpha"), "opaque material ignores alpha");
}

// texCoord 1 .. 3 read TEXCOORD_1 .. TEXCOORD_3 (the mesh's texture coordinate sets).
void TestTexcoordSets(const std::filesystem::path& dir)
{
    const auto model = Load(dir / ".." / "hydra" / "fixtures" / "texture_filtering" / "texcoord_sets.gltf");
    for (int set = 0; set < prism::gltf::kMaxTexcoordSets; ++set) {
        auto converted = Convert(model, MaterialIndex(model, ("Texcoord" + std::to_string(set)).c_str()));
        mx::NodePtr image;
        for (auto const& node : converted.conversion.document->getNodes())
            if (node->getCategory() == "gltf_image") image = node;
        auto texcoord = image ? Upstream(image, "texcoord") : nullptr;
        const std::string label = "texCoord " + std::to_string(set);
        if (set == 0) {
            Check(image && !texcoord && converted.conversion.texcoordSets == 0u, label + ": the default set");
            continue;
        }
        Check(texcoord && texcoord->getCategory() == "geompropvalue" &&
                  Value(texcoord, "geomprop", prism::gltf::TexcoordPrimvar(set)),
              label + " reads the " + prism::gltf::TexcoordPrimvar(set) + " primvar");
        Check(converted.conversion.texcoordSets == (1u << unsigned(set)), label + ": its set reported");
    }
}

void TestFeatures(const std::filesystem::path& dir)
{
    const auto model = Load(dir / "features.gltf");
    auto mask = Convert(model, MaterialIndex(model, "mask"));
    Check(Value(mask.shader, "alpha_mode", 1) && Value(mask.shader, "alpha_cutoff", 0.4f) &&
              IsChannel(Upstream(mask.shader, "alpha"), 3),
          "MASK: alpha mode, cutoff and texture alpha");
    auto blend = Convert(model, MaterialIndex(model, "blend"));
    Check(Value(blend.shader, "alpha_mode", 2) && Value(blend.shader, "alpha", 0.35f), "BLEND: factor alpha");
    auto glass = Convert(model, MaterialIndex(model, "glass"));
    Check(Value(glass.shader, "transmission", 1.0f) && Value(glass.shader, "ior", 1.45f) &&
              Value(glass.shader, "thickness", 1.0f) && Value(glass.shader, "attenuation_distance", 2.0f) &&
              Value(glass.shader, "attenuation_color", mx::Color3(0.9f, 0.6f, 0.3f)) &&
              ColorSpace(glass.shader, "attenuation_color") == "lin_rec709",
          "transmission, volume and IOR (uniform attenuation colour, tagged with its space: no conversion here)");
    // IOR 1 is an interface between equal media: no reflection, so the base
    // keeps all its albedo (a specular extension states its own strength).
    // The document leaves specular unwritten: DocumentLoader's
    // gltf-pbr-unit-ior-specular repair gives it 0 (materialx_loader_repairs).
    {
        auto unitIor = model;
        tinygltf::Material plain;
        plain.pbrMetallicRoughness.baseColorFactor = {0.8, 0.8, 0.8, 1.0};
        tinygltf::Value::Object ior;
        ior["ior"] = tinygltf::Value(1.0);
        plain.extensions["KHR_materials_ior"] = tinygltf::Value(ior);
        unitIor.materials.push_back(plain);
        auto unit = Convert(unitIor, int(unitIor.materials.size()) - 1);
        Check(Value(unit.shader, "ior", 1.0f) && !unit.shader->getInput("specular"),
              "IOR 1 is written as it is, its specular left to the loader's repair");
        unitIor.materials.back().extensions["KHR_materials_specular"] = tinygltf::Value(tinygltf::Value::Object{});
        Check(!Value(Convert(unitIor, int(unitIor.materials.size()) - 1).shader, "specular", 0.0f),
              "IOR 1 with a specular extension keeps the extension's strength");
        unitIor.materials.back().extensions.erase("KHR_materials_specular");
        ior["ior"] = tinygltf::Value(1.5);
        unitIor.materials.back().extensions["KHR_materials_ior"] = tinygltf::Value(ior);
        Check(!Convert(unitIor, int(unitIor.materials.size()) - 1).shader->getInput("specular"),
              "a dielectric IOR leaves the specular input at its default");
    }
    auto clearcoat = Convert(model, MaterialIndex(model, "clearcoat"));
    Check(Value(clearcoat.shader, "clearcoat", 1.0f) && Value(clearcoat.shader, "clearcoat_roughness", 0.05f),
          "clearcoat");
    auto sheen = Convert(model, MaterialIndex(model, "sheen"));
    Check(Value(sheen.shader, "sheen_color", mx::Color3(1.0f, 0.8f, 0.9f)) &&
              ColorSpace(sheen.shader, "sheen_color") == "lin_rec709" && Value(sheen.shader, "sheen_roughness", 0.4f),
          "sheen");
    auto specular = Convert(model, MaterialIndex(model, "specular"));
    Check(Value(specular.shader, "specular", 0.8f) &&
              Value(specular.shader, "specular_color", mx::Color3(1.0f, 0.7f, 0.3f)),
          "specular");
    auto iridescence = Convert(model, MaterialIndex(model, "iridescence"));
    Check(Value(iridescence.shader, "iridescence", 1.0f) && Value(iridescence.shader, "iridescence_ior", 1.8f) &&
              Value(iridescence.shader, "iridescence_thickness", 550.0f),
          "iridescence (no thickness texture: the maximum)");
    auto emissive = Convert(model, MaterialIndex(model, "emissive"));
    Check(Value(emissive.shader, "emissive", mx::Color3(1.0f, 0.6f, 0.2f)) &&
              Value(emissive.shader, "emissive_strength", 4.0f),
          "emissive factor and strength");
    auto unlit = Convert(model, MaterialIndex(model, "unlit"));
    Check(Value(unlit.shader, "emissive", mx::Color3(0.2f, 0.7f, 0.9f)) &&
              Value(unlit.shader, "base_color", mx::Color3(0.0f)) && Value(unlit.shader, "specular", 0.0f) &&
              unlit.conversion.warnings.size() == 1,
          "unlit approximated as emission (with a warning)");
    auto anisotropy = Convert(model, MaterialIndex(model, "anisotropy"));
    auto strength = Upstream(anisotropy.shader, "anisotropy_strength");
    auto rotation = Upstream(anisotropy.shader, "anisotropy_rotation");
    Check(strength && strength->getCategory() == "multiply" && IsChannel(Upstream(strength, "in1"), 2) &&
              Value(strength, "in2", 0.8f),
          "anisotropy strength = factor * texture B");
    auto angle = rotation ? Upstream(rotation, "in1") : nullptr;
    Check(rotation && rotation->getCategory() == "add" && Value(rotation, "in2", 0.3f) && angle &&
              angle->getCategory() == "atan2",
          "anisotropy rotation = factor + atan2 of the texture direction");
    Check(anisotropy.conversion.warnings.empty(), "anisotropy texture supported");
    auto unknown = Convert(model, MaterialIndex(model, "unknown_extension"));
    Check(unknown.conversion.warnings.size() == 1 &&
              unknown.conversion.warnings[0].find("EXT_prism_unknown") != std::string::npos,
          "an unsupported material extension warns");
    const auto unsupported = prism::gltf::UnsupportedExtensions(model);
    Check(unsupported == std::vector<std::string>{"EXT_prism_unknown"}, "unsupported extensions listed");
    tinygltf::Model webp;
    webp.extensionsUsed = {"EXT_texture_webp"};
    Check(prism::gltf::UnsupportedExtensions(webp).empty(), "EXT_texture_webp is read (WebP images)");
}

void TestEmbedded(const std::filesystem::path& dir)
{
    const auto model = Load(dir / "embedded.glb");
    Check(model.images.size() == 1 && model.images[0].bufferView >= 0 && model.images[0].as_is &&
              !model.images[0].image.empty(),
          "GLB image kept encoded");
    auto textured = Convert(model, 0);
    Check(textured.images == std::set<int>{0}, "the buffer-view image is requested");
    auto fallback = Convert(model, -1);
    Check(Value(fallback.shader, "base_color", mx::Color3(1.0f)) && Value(fallback.shader, "metallic", 1.0f) &&
              Value(fallback.shader, "roughness", 1.0f) && fallback.images.empty(),
          "the default material is glTF's (white, metallic 1, roughness 1)");
}

// Every fixture material validates against the standard library and
// generates MDL; tagged colours convert into the working space.
void TestGeneration(const std::filesystem::path& dir, const std::string& libraries)
{
    const auto color = prism::color::ColorManagement::Create({"", "acescg", "", ""});
    auto generator = MDLGenerator::shared(libraries);
    for (auto const* name : {"metal_rough_spheres.gltf", "textured.gltf", "features.gltf", "embedded.glb"}) {
        const auto model = Load(dir / name);
        for (int m = -1; m < int(model.materials.size()); ++m) {
            auto converted = Convert(model, m, true);
            auto doc = converted.conversion.document;
            doc->importLibrary(generator->get_stdlib());
            std::string message;
            Check(doc->validate(&message), std::string(name) + " material " + std::to_string(m) +
                                               " validates: " + message);
            auto generated = generator->generate(doc, prism::gltf::kMaterialName, *color);
            Check(generated.success, std::string(name) + " material " + std::to_string(m) +
                                         " generates MDL: " + generated.error_message);
            if (std::string(name) == "textured.gltf" && m == 0) {
                Check(generated.mdl_source.find("srgb_texture_to_acescg") != std::string::npos,
                      "sRGB textures convert into ACEScg");
                Check(generated.mdl_source.find("lin_rec709_to_acescg") != std::string::npos,
                      "lin_rec709 factors convert into ACEScg");
            }
        }
    }
}

// DocumentLoader's LayerGltfPbrVolume (src/material/materialx/repairs/dielectric.cpp): a gltf_pbr
// with a finite attenuation_distance gets a private copy of its graph with its
// transmission layered over its absorbing VDF; one without attenuation (the converter's 1e30) gets
// no volume; other lobes (clearcoat) and texture inputs survive. Both have a non-zero thickness (closed solids;
// thickness 0 is a thin wall, TestThinWall).
void TestVolumeLayer(const std::filesystem::path& dir, const std::string& libraries)
{
    auto generator = MDLGenerator::shared(libraries);
    const auto path = std::filesystem::temp_directory_path() /
        ("prism_gltf_volume_layer_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
         ".mtlx");
    {
        std::ofstream out(path);
        out << R"(<?xml version="1.0"?>
<materialx version="1.39">
  <image name="tint_image" type="color3"><input name="file" type="filename" value="tint.png" /></image>
  <gltf_pbr name="absorbing" type="surfaceshader">
    <input name="transmission" type="float" value="1" />
    <input name="thickness" type="float" value="1" />
    <input name="base_color" type="color3" nodename="tint_image" />
    <input name="attenuation_distance" type="float" value="2" />
    <input name="attenuation_color" type="color3" value="0.5, 0.8, 0.9" />
    <input name="clearcoat" type="float" value="1" />
  </gltf_pbr>
  <surfacematerial name="Absorbing" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="absorbing" />
  </surfacematerial>
  <gltf_pbr name="clear" type="surfaceshader">
    <input name="transmission" type="float" value="1" />
    <input name="thickness" type="float" value="1" />
    <input name="attenuation_distance" type="float" value="1e+30" />
  </gltf_pbr>
  <surfacematerial name="Clear" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="clear" />
  </surfacematerial>
</materialx>
)";
    }
    DocumentLoader loader(generator->get_stdlib());
    // Checks the repair's graph (the fixture is metallic, which pruning
    // would reduce to its metal lobe): no pruning on top.
    loader.setPruneRules(DocumentLoader::PruneRules::None());
    auto doc = loader.load(path.string());
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    Check(bool(doc), "volume layer fixture loads");
    if (!doc) return;
    // Both nodes get a private copy of their graph (ClonePrivateGraph). The
    // clear glass's couples its reflection and transmission (an RT
    // dielectric) but has no volume layer. The absorbing one (textured
    // base_color) is coupled through prism_dielectric_split, its RT lobe over
    // the volume.
    auto graphOf = [&](const char* name) -> MaterialX::NodeGraphPtr {
        auto node = doc->getNode(name);
        auto implementation = node ? node->getImplementation("genmdl") : nullptr;
        auto graph = implementation ? implementation->asA<MaterialX::NodeGraph>() : nullptr;
        return graph && graph->getDocument() == doc ? graph : nullptr;
    };
    auto absorbingGraph = graphOf("absorbing"), clearGraph = graphOf("clear");
    Check(bool(absorbingGraph), "the attenuating gltf_pbr has a private graph");
    Check(bool(clearGraph) && clearGraph != absorbingGraph, "the clear glass is coupled in a graph of its own");
    int layers = 0, volumeLayers = 0;
    bool clearcoat = false;
    std::vector<MaterialX::NodePtr> nodes;
    for (auto const& graph : {absorbingGraph, clearGraph})
        if (graph)
            for (auto const& node : graph->getNodes()) nodes.push_back(node);
    for (auto const& node : nodes) {
        if (node->getCategory() == "layer" && node->getType() == "BSDF") {
            auto top = Upstream(node, "top"), base = Upstream(node, "base");
            if (base && base->getCategory() == "anisotropic_vdf") ++volumeLayers;
            if (top && base && top->getCategory() == "dielectric_bsdf" &&
                top->getInput("scatter_mode") &&
                (top->getInput("scatter_mode")->getValueString() == "T" ||
                 top->getInput("scatter_mode")->getValueString() == "RT") &&
                base->getCategory() == "anisotropic_vdf") {
                ++layers;
                Check(!node->getDownstreamPorts().empty(), "the volume layer replaces the transmission downstream");
            }
        }
        // the clearcoat's reflection lobe, or its layer split (which replaces the lobe and its layer),
        // either with the rough dielectric curve
        if ((node->getCategory() == "dielectric_bsdf" && !node->getInput("scatter_mode")) ||
            node->getCategory() == "prism_dielectric_layer_split" ||
            node->getCategory() == "prism_dielectric_reflection" ||
            node->getCategory() == "prism_dielectric_reflection_split")
            clearcoat = true;
    }
    Check(layers == 1 && volumeLayers == 1, "exactly one transmission is layered over its volume");
    Check(clearcoat, "the clearcoat lobe survives the expansion");
    bool tint = false;
    for (auto const& node : doc->getNodes())
        for (auto const& input : node->getInputs())
            if (input->getNodeName() == "tint_image") tint = true;
    Check(tint, "texture inputs stay connected");
    for (auto const* material : {"Absorbing", "Clear"}) {
        auto generated = generator->generate(doc, material, *prism::color::ColorManagement::Create({}));
        Check(generated.success, std::string("volume layer fixture ") + material + " generates MDL: " +
                                     generated.error_message);
    }
}

// thin_transmission.gltf: transmission without KHR_materials_volume writes no
// thickness, thicknessFactor 0 the constant 0 (its texture dropped), a solid
// its factor; DocumentLoader's gltf-pbr-thin-walled repair makes the first two
// thin-walled (a backface shader) and leaves the solid and the opaque sphere
// closed.
void TestThinWall(const std::filesystem::path& dir, const std::string& libraries)
{
    const auto model = Load(dir / "thin_transmission.gltf");
    auto generator = MDLGenerator::shared(libraries);
    struct Expected { const char* material; bool thin; };
    for (auto const& [material, thin] : {Expected{"thin", true}, Expected{"thin_zero_thickness", true},
                                         Expected{"solid", false}, Expected{"opaque", false}}) {
        auto converted = Convert(model, MaterialIndex(model, material));
        const std::string name = material;
        auto thickness = converted.shader->getInput("thickness");
        if (name == "thin") Check(!thickness, "thin: no thickness without KHR_materials_volume");
        if (name == "thin_zero_thickness")
            Check(thickness && !thickness->getConnectedNode() && Value(converted.shader, "thickness", 0.0f) &&
                      converted.images.empty(),
                  "thicknessFactor 0: the constant 0, the thickness texture unused");
        if (name == "solid") Check(Value(converted.shader, "thickness", 1.0f), "solid: thicknessFactor 1");
        const auto path = std::filesystem::temp_directory_path() /
            ("prism_gltf_thin_wall_" + name + "_" +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".mtlx");
        mx::writeToXmlFile(converted.conversion.document, path.string());
        DocumentLoader loader(generator->get_stdlib());
        auto doc = loader.load(path.string());
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
        Check(bool(doc), name + ": loads");
        if (!doc) continue;
        auto node = doc->getNode(prism::gltf::kMaterialName);
        Check(node && bool(node->getInput("backsurfaceshader")) == thin,
              name + (thin ? ": thin-walled (a backface shader)" : ": closed (no backface shader)"));
        auto generated = generator->generate(doc, prism::gltf::kMaterialName, *prism::color::ColorManagement::Create({}));
        Check(generated.success, name + ": generates MDL: " + generated.error_message);
        if (generated.success)
            Check((generated.mdl_source.find("thin_walled: true") != std::string::npos) == thin,
                  name + (thin ? ": thin_walled: true in the MDL" : ": no thin_walled: true in the MDL"));
    }
}

// Double-sided emitters and unlit surfaces shade their back faces like their
// front faces: the converter names the shader as backsurfaceshader too, and
// DocumentLoader makes the material thin-walled (MDL emits from the front of a
// closed surface only). Single-sided ones stay closed.
void TestDoubleSidedEmission(const std::filesystem::path& dir, const std::string& libraries)
{
    const auto model = Load(dir / "emission_unlit.gltf");
    auto generator = MDLGenerator::shared(libraries);
    struct Expected { const char* material; bool twoSided; };
    for (auto const& [material, twoSided] : {Expected{"unlit_double_sided", true}, Expected{"unlit", false},
                                             Expected{"emissive", false},
                                             Expected{"emissive_transmission_0_double_sided", true}}) {
        auto converted = Convert(model, MaterialIndex(model, material));
        const std::string name = material;
        auto surface = converted.conversion.document->getNode(prism::gltf::kMaterialName);
        auto back = surface ? surface->getInput("backsurfaceshader") : nullptr;
        Check(bool(back && back->getConnectedNode() == converted.shader) == twoSided,
              name + (twoSided ? ": the shader is also the backsurfaceshader" : ": no backsurfaceshader"));
        const auto path = std::filesystem::temp_directory_path() /
            ("prism_gltf_double_sided_" + name + "_" +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".mtlx");
        mx::writeToXmlFile(converted.conversion.document, path.string());
        DocumentLoader loader(generator->get_stdlib());
        auto doc = loader.load(path.string());
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
        Check(bool(doc), name + ": loads");
        if (!doc) continue;
        auto generated = generator->generate(doc, prism::gltf::kMaterialName, *prism::color::ColorManagement::Create({}));
        Check(generated.success, name + ": generates MDL: " + generated.error_message);
        if (generated.success)
            Check((generated.mdl_source.find("thin_walled: true") != std::string::npos) == twoSided,
                  name + (twoSided ? ": thin_walled: true in the MDL" : ": no thin_walled: true in the MDL"));
    }
}

// thin_transmission.gltf rendered from (0, 0, 8) looking at the origin with a
// vertical FOV of 30 degrees (and its USD equivalent): through a thin wall the
// stripes behind (z = -2, lit where floor(x / 0.5) is even) stay where the
// camera ray meets them, so inside the thin spheres' discs the image follows
// the stripes as the open background does; the solid ball lens scrambles them.
// Pearson correlation of luminance with the stripe pattern per region.
// Pixel sums of a render of emissive stripes behind spheres (camera at
// (0, 0, 8) looking down -z, vertical FOV 30 degrees; stripes at z = -2, width
// 0.5, where floor(x / 0.5) is even; spheres of radius 0.6 on the x axis):
// the stripe pattern x against the luminance y, for the open background
// (regions[0]) and each sphere's inner disc (regions[i + 1]).
struct StripeSums { double n = 0, x = 0, y = 0, xx = 0, yy = 0, xy = 0; };

bool StripeRegions(const std::string& path, std::vector<double> const& centres, std::vector<StripeSums>& regions)
{
    OIIO::ImageBuf image(path);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::cerr << "cannot read " << path << "\n";
        return false;
    }
    const auto& spec = image.spec();
    const double t = std::tan(15.0 * 3.14159265358979323846 / 180.0);
    const double aspect = double(spec.width) / spec.height;
    const double radius = 0.6;
    regions.assign(centres.size() + 1, StripeSums{});
    float pixel[4]{};
    for (int py = 0; py < spec.height; ++py)
        for (int px = 0; px < spec.width; ++px) {
            const double dx = ((px + 0.5) / spec.width * 2.0 - 1.0) * t * aspect;
            const double dy = (1.0 - (py + 0.5) / spec.height * 2.0) * t;
            // The camera ray (0, 0, 8) + s (dx, dy, -1) meets z = -2 at s = 10.
            const double stripe = (static_cast<long long>(std::floor(dx * 10.0 / 0.5)) % 2 == 0) ? 1.0 : 0.0;
            int region = -1;
            double nearest = 1e30;
            for (size_t i = 0; i < centres.size(); ++i) {
                // Distance of the ray from the sphere's centre (cx, 0, 0).
                const double ox = -centres[i], oy = 0.0, oz = 8.0; // origin - centre
                const double cx = oy * -1.0 - oz * dy, cy = oz * dx - ox * -1.0, cz = ox * dy - oy * dx;
                const double distance = std::sqrt(cx * cx + cy * cy + cz * cz) / std::sqrt(dx * dx + dy * dy + 1.0);
                if (distance < nearest) {
                    nearest = distance;
                    if (distance < 0.6 * radius) region = int(i) + 1;
                }
            }
            if (region < 0 && nearest > 1.25 * radius) region = 0;
            if (region < 0) continue;
            image.getpixel(px, py, pixel, 4);
            const double luminance = 0.2126 * pixel[0] + 0.7152 * pixel[1] + 0.0722 * pixel[2];
            StripeSums& s = regions[region];
            s.n += 1;
            s.x += stripe;
            s.y += luminance;
            s.xx += stripe * stripe;
            s.yy += luminance * luminance;
            s.xy += stripe * luminance;
        }
    return true;
}

double StripeCorrelation(StripeSums const& s)
{
    if (s.n <= 0) return 0.0;
    const double cov = s.xy / s.n - (s.x / s.n) * (s.y / s.n);
    const double vx = s.xx / s.n - (s.x / s.n) * (s.x / s.n), vy = s.yy / s.n - (s.y / s.n) * (s.y / s.n);
    return vx > 0 && vy > 0 ? cov / std::sqrt(vx * vy) : 0.0;
}

int CheckThin(const std::string& path)
{
    std::vector<StripeSums> regions;
    if (!StripeRegions(path, {-2.4, -0.8, 0.8, 2.4}, regions)) return 2;
    const char* names[5] = {"background", "thin", "thin (thickness 0)", "solid", "opaque"};
    double r[5];
    for (int i = 0; i < 5; ++i) {
        r[i] = StripeCorrelation(regions[i]);
        std::cout << names[i] << ": correlation with the stripes " << r[i] << " (" << regions[i].n << " pixels)\n";
    }
    Check(r[0] > 0.9, "the open background shows the stripes");
    Check(r[1] > 0.8 && r[2] > 0.8, "the thin walls show the stripes in place (no refraction)");
    Check(r[3] < 0.5, "the solid sphere refracts the stripes");
    return failures ? 1 : 0;
}

// dispersion_prism*.gltf and tests/hydra/fixtures/dispersion.usda, seen with
// a vertical FOV of 20 degrees: each glass wedge (one per horizontal band of
// the image, top to bottom) shows the black-white edge behind it deviated to
// about the image centre. In the middle rows of a band, each channel's edge
// is the column where it first rises half way from its darkest to its
// brightest (linear between pixels). `bands` says per band whether the
// channels' edges part (s: blue's and red's by at least kSplit pixels) or
// coincide (n: within kNone).
int CheckDispersion(const std::string& path, const std::string& bands)
{
    OIIO::ImageBuf image(path);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::cerr << "cannot read " << path << "\n";
        return 2;
    }
    constexpr double kSplit = 2.0, kNone = 0.5;
    const auto& spec = image.spec();
    const int count = int(bands.size());
    const int x0 = spec.width / 4, x1 = spec.width * 3 / 4;
    float pixel[4]{};
    for (int band = 0; band < count; ++band) {
        const int height = spec.height / count;
        const int y0 = band * height + height * 3 / 10, y1 = band * height + height * 7 / 10;
        std::vector<std::array<double, 3>> profile(size_t(x1 - x0));
        for (int x = x0; x < x1; ++x) {
            std::array<double, 3> sum{};
            for (int y = y0; y < y1; ++y) {
                image.getpixel(x, y, pixel, 4);
                for (int c = 0; c < 3; ++c) sum[c] += pixel[c];
            }
            for (int c = 0; c < 3; ++c) profile[size_t(x - x0)][c] = sum[c] / std::max(1, y1 - y0);
        }
        double edge[3]{}, rise[3]{};
        for (int c = 0; c < 3; ++c) {
            double lo = 1e30, hi = -1e30;
            for (auto const& p : profile) {
                lo = std::min(lo, p[c]);
                hi = std::max(hi, p[c]);
            }
            rise[c] = hi - lo;
            const double half = 0.5 * (lo + hi);
            edge[c] = -1.0;
            for (size_t i = 1; i < profile.size(); ++i)
                if (profile[i][c] >= half && profile[i - 1][c] < half) {
                    const double t = (half - profile[i - 1][c]) / (profile[i][c] - profile[i - 1][c]);
                    edge[c] = double(x0) + double(i - 1) + t;
                    break;
                }
        }
        const double split = edge[2] - edge[0];
        std::cout << "band " << band << ": edge columns R " << edge[0] << ", G " << edge[1] << ", B " << edge[2]
                  << " (blue - red " << split << " pixels; rises " << rise[0] << ", " << rise[1] << ", " << rise[2]
                  << ")\n";
        const std::string label = "band " + std::to_string(band);
        Check(rise[0] > 0.3 && rise[1] > 0.3 && rise[2] > 0.3 && edge[0] >= 0 && edge[1] >= 0 && edge[2] >= 0,
              label + ": the edge shows through the wedge");
        if (bands[size_t(band)] == 's')
            Check(std::abs(split) >= kSplit, label + ": blue and red part (dispersion)");
        else
            Check(std::abs(split) <= kNone, label + ": blue and red coincide (no dispersion)");
    }
    return failures ? 1 : 0;
}

// A solid glass of IOR 1 bounds no change of medium: the stripes behind it
// stay in place, and without attenuation keep their brightness (no Fresnel
// reflection); the IOR 1.5 control refracts them.
int CheckUnitIor(const std::string& path)
{
    std::vector<StripeSums> regions;
    if (!StripeRegions(path, {-1.6, 0.0, 1.6}, regions)) return 2;
    const char* names[4] = {"background", "IOR 1", "IOR 1 (attenuated)", "IOR 1.5"};
    double r[4], gain[4];
    for (int i = 0; i < 4; ++i) {
        r[i] = StripeCorrelation(regions[i]);
        // Luminance per unit of stripe coverage (1 where nothing is in the way).
        gain[i] = regions[i].x > 0 ? regions[i].y / regions[i].x : 0.0;
        std::cout << names[i] << ": correlation with the stripes " << r[i] << ", luminance over coverage " << gain[i]
                  << " (" << regions[i].n << " pixels)\n";
    }
    Check(r[0] > 0.9, "the open background shows the stripes");
    Check(r[1] > 0.9 && r[2] > 0.9, "solid glass of IOR 1 leaves the stripes in place (no refraction)");
    Check(gain[0] > 0 && std::abs(gain[1] / gain[0] - 1.0) < 0.03,
          "solid clear glass of IOR 1 leaves the stripes unattenuated (no Fresnel reflection)");
    Check(r[3] < 0.5, "the IOR 1.5 sphere refracts the stripes");
    return failures ? 1 : 0;
}

// Mean luminance of the image around a point of the z = 0 plane.
double Region(const OIIO::ImageBuf& image, double x, double y, double radius = 0.15)
{
    const auto& spec = image.spec();
    const double t = std::tan(20.0 * 3.14159265358979323846 / 180.0) * 6.0;
    const double aspect = double(spec.width) / spec.height;
    auto column = [&](double wx) { return int((wx / (t * aspect) * 0.5 + 0.5) * spec.width); };
    auto row = [&](double wy) { return int((0.5 - wy / t * 0.5) * spec.height); };
    double sum = 0;
    int count = 0;
    float pixel[4]{};
    for (int py = row(y + radius); py < row(y - radius); ++py)
        for (int px = column(x - radius); px < column(x + radius); ++px) {
            image.getpixel(px, py, pixel, 4);
            sum += 0.2126 * pixel[0] + 0.7152 * pixel[1] + 0.0722 * pixel[2];
            ++count;
        }
    return count ? sum / count : 0.0;
}

// volume_sphere.gltf (camera at 0,0,6, a white background, linear Rec.709
// working space): through the sphere's centre light travels 2 units, one
// attenuationDistance, so Beer-Lambert leaves attenuationColor (0.5, 0.8,
// 0.9) of the background, within 5%; outside it is the untinted background.
int CheckVolume(const std::string& path)
{
    OIIO::ImageBuf image(path);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::cerr << "cannot read " << path << "\n";
        return 2;
    }
    const auto& spec = image.spec();
    const int cx = spec.width / 2, cy = spec.height / 2, r = std::max(1, spec.width / 32);
    double sum[3]{};
    int count = 0;
    float pixel[4]{};
    for (int y = cy - r; y < cy + r; ++y)
        for (int x = cx - r; x < cx + r; ++x) {
            image.getpixel(x, y, pixel, 4);
            for (int c = 0; c < 3; ++c) sum[c] += pixel[c];
            ++count;
        }
    const double expected[3] = {0.5, 0.8, 0.9};
    std::cout << "through the centre: " << sum[0] / count << ", " << sum[1] / count << ", " << sum[2] / count
              << " (expected 0.5, 0.8, 0.9)\n";
    for (int c = 0; c < 3; ++c)
        Check(std::abs(sum[c] / count - expected[c]) <= 0.05 * expected[c],
              "channel " + std::to_string(c) + " is tinted by Beer-Lambert absorption (5%)");
    image.getpixel(1, 1, pixel, 4);
    Check(std::abs(pixel[0] - 1.0f) < 0.02f && std::abs(pixel[2] - 1.0f) < 0.02f, "the background is white");
    return failures ? 1 : 0;
}

int CheckNormalMap(const std::string& path)
{
    OIIO::ImageBuf image(path);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::cerr << "cannot read " << path << "\n";
        return 2;
    }
    struct Pair { const char* name; double mapped, reference; };
    const Pair pairs[] = {
        {"U: left half (+x)", Region(image, -0.25, 0.8), Region(image, -1.6, 0.8)},
        {"U: right half (-x)", Region(image, 0.25, 0.8), Region(image, 1.6, 0.8)},
        {"V: top half (+y)", Region(image, 0.0, -0.55), Region(image, -1.6, -0.8)},
        {"V: bottom half (-y)", Region(image, 0.0, -1.05), Region(image, 1.6, -0.8)},
    };
    for (auto const& pair : pairs) {
        std::cout << pair.name << ": mapped " << pair.mapped << ", rotated quad " << pair.reference << "\n";
        Check(std::abs(pair.mapped - pair.reference) <= 0.2 * pair.reference,
              std::string(pair.name) + " shades like the rotated quad (20%)");
    }
    Check(pairs[0].mapped > 1.2 * pairs[1].mapped && pairs[2].mapped > 1.2 * pairs[3].mapped,
          "the halves of each normal map differ in the references' direction");
    return failures ? 1 : 0;
}

// emission_unlit.gltf rendered from (0, 0, 8) looking at the origin with a
// vertical FOV of 30 degrees in linear Rec.709: the emitters emit the same
// whether transmission is absent, 0, 0.001 or 1, from the front and from the
// back of double-sided ones (in a black environment exactly emissiveFactor *
// strength), and the unlit quads show their base colour whatever the
// environment. Mean RGB over the middle of each quad.
int CheckEmissionUnlit(const std::string& path, const std::string& lighting)
{
    OIIO::ImageBuf image(path);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::cerr << "cannot read " << path << "\n";
        return 2;
    }
    const bool dark = lighting == "dark";
    const auto& spec = image.spec();
    const double t = std::tan(15.0 * 3.14159265358979323846 / 180.0) * 8.0;
    const double aspect = double(spec.width) / spec.height;
    auto mean = [&](double x, double y) {
        const double half = 0.25; // of the unit quad's 0.5
        const int x0 = int(((x - half) / (t * aspect) * 0.5 + 0.5) * spec.width);
        const int x1 = int(((x + half) / (t * aspect) * 0.5 + 0.5) * spec.width);
        const int y0 = int((0.5 - (y + half) / t * 0.5) * spec.height);
        const int y1 = int((0.5 - (y - half) / t * 0.5) * spec.height);
        std::array<double, 3> sum{};
        int count = 0;
        float pixel[4]{};
        for (int py = y0; py < y1; ++py)
            for (int px = x0; px < x1; ++px) {
                image.getpixel(px, py, pixel, 4);
                for (int c = 0; c < 3; ++c) sum[c] += pixel[c];
                ++count;
            }
        for (double& s : sum) s /= std::max(count, 1);
        return sum;
    };
    auto close = [](const std::array<double, 3>& value, const std::array<double, 3>& expected, double relative) {
        for (int c = 0; c < 3; ++c)
            if (std::abs(value[c] - expected[c]) > relative * expected[c] + 0.002) return false;
        return true;
    };
    auto text = [](const std::array<double, 3>& v) {
        return std::to_string(v[0]) + ", " + std::to_string(v[1]) + ", " + std::to_string(v[2]);
    };
    const double xs[4] = {-1.8, -0.6, 0.6, 1.8};
    const char* emitters[4] = {"no transmission", "transmission 0", "transmission 0.001", "transmission 1"};
    const std::array<double, 3> reference = mean(xs[0], 1.2);
    for (int row = 0; row < 2; ++row)
        for (int i = 0; i < 4; ++i) {
            const auto value = mean(xs[i], row == 0 ? 1.2 : 0.0);
            const std::string name =
                std::string(row == 0 ? "emitter, " : "double-sided emitter, back face, ") + emitters[i];
            std::cout << name << ": " << text(value) << "\n";
            Check(close(value, reference, 0.01), name + " emits as much as the front without transmission (1%)");
            if (dark) Check(close(value, {2.0, 1.2, 0.6}, 0.02), name + " emits emissiveFactor * emissiveStrength (2%)");
        }
    // The texture's sRGB (128, 64, 32) decoded, times the factor (1, 1, 0.5).
    const auto srgb = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
    struct Unlit { const char* name; std::array<double, 3> expected; };
    const Unlit unlit[4] = {{"unlit factor", {0.2, 0.7, 0.9}},
                            {"unlit factor * COLOR_0", {0.5, 128.0 / 255.0, 0.0}},
                            {"unlit factor * texture", {srgb(128 / 255.0), srgb(64 / 255.0), 0.5 * srgb(32 / 255.0)}},
                            {"unlit double-sided, back face", {0.9, 0.3, 0.6}}};
    for (int i = 0; i < 4; ++i) {
        const auto value = mean(xs[i], -1.2);
        std::cout << unlit[i].name << ": " << text(value) << " (expected " << text(unlit[i].expected) << ")\n";
        Check(close(value, unlit[i].expected, 0.02), std::string(unlit[i].name) + " shows its base colour (2%)");
    }
    return failures ? 1 : 0;
}

// A render whose materials all failed to load: the geometry shows the magenta
// error material (unlit emission, so exactly (1, 0, 1) in linear Rec.709)
// over a good part of the image.
int CheckErrorMaterial(const std::string& path)
{
    OIIO::ImageBuf image(path);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::cerr << "cannot read " << path << "\n";
        return 2;
    }
    const auto& spec = image.spec();
    int magenta = 0;
    float pixel[4]{};
    for (int y = 0; y < spec.height; ++y)
        for (int x = 0; x < spec.width; ++x) {
            image.getpixel(x, y, pixel, 4);
            if (pixel[0] > 0.5f && pixel[2] > 0.5f && pixel[1] < 0.05f * pixel[0]) ++magenta;
        }
    const double share = double(magenta) / (double(spec.width) * spec.height);
    std::cout << "magenta pixels: " << share * 100.0 << "%\n";
    Check(share > 0.05, "the failed materials render magenta");
    return failures ? 1 : 0;
}

// variants.gltf rendered from (0, 0, 8) looking at the origin with a vertical
// FOV of 30 degrees in linear Rec.709 in a black environment, with
// --gltf-variant absent ("default"), green_variant or blue_variant: the left
// quad is red, green, blue and the right one white, white, blue (a primitive
// the variant does not map keeps its own material). Emission is exact.
int CheckVariants(const std::string& path, const std::string& variant)
{
    OIIO::ImageBuf image(path);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::cerr << "cannot read " << path << "\n";
        return 2;
    }
    const auto& spec = image.spec();
    const double t = std::tan(15.0 * 3.14159265358979323846 / 180.0) * 8.0;
    const double aspect = double(spec.width) / spec.height;
    using Color = std::array<double, 3>;
    auto mean = [&](double x) {
        const double half = 0.25;
        const int x0 = int(((x - half) / (t * aspect) * 0.5 + 0.5) * spec.width);
        const int x1 = int(((x + half) / (t * aspect) * 0.5 + 0.5) * spec.width);
        const int y0 = int((0.5 - half / t * 0.5) * spec.height);
        const int y1 = int((0.5 + half / t * 0.5) * spec.height);
        Color sum{};
        int count = 0;
        float pixel[4]{};
        for (int py = y0; py < y1; ++py)
            for (int px = x0; px < x1; ++px) {
                image.getpixel(px, py, pixel, 4);
                for (int c = 0; c < 3; ++c) sum[c] += pixel[c];
                ++count;
            }
        for (double& s : sum) s /= std::max(count, 1);
        return sum;
    };
    const Color red{1, 0, 0}, green{0, 1, 0}, blue{0, 0, 1}, white{1, 1, 1};
    Color left = red, right = white;
    if (variant == "green_variant") left = green;
    else if (variant == "blue_variant") left = right = blue;
    else if (variant != "default") {
        std::cerr << "unknown variant " << variant << "\n";
        return 2;
    }
    auto close = [](const Color& value, const Color& expected) {
        for (int c = 0; c < 3; ++c)
            if (std::abs(value[c] - expected[c]) > 0.02) return false;
        return true;
    };
    auto text = [](const Color& v) {
        return std::to_string(v[0]) + ", " + std::to_string(v[1]) + ", " + std::to_string(v[2]);
    };
    const Color l = mean(-1.0), r = mean(1.0);
    std::cout << variant << ": left " << text(l) << ", right " << text(r) << "\n";
    Check(close(l, left), "the left quad has the material the variant maps (" + text(left) + ")");
    Check(close(r, right), "the right quad has the material the variant maps, or its own (" + text(right) + ")");
    return failures ? 1 : 0;
}

// tests/hydra/fixtures/gltf_double_sided_emission.usda (the camera sees x in
// [-2, 2] and y in [-1, 1] of the z = 0 plane): the back of the double-sided
// emitter (x = 0) emits as its front (x = -1.2) does, within 2%; the back of
// the single-sided quad of the same material (x = 1.2) does not emit.
int CheckBackEmission(const std::string& path)
{
    OIIO::ImageBuf image(path);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::cerr << "cannot read " << path << "\n";
        return 2;
    }
    const auto& spec = image.spec();
    auto mean = [&](double x) {
        const double half = 0.2; // of the quad's 0.4
        const int x0 = int(((x - half) / 2.0 * 0.5 + 0.5) * spec.width);
        const int x1 = int(((x + half) / 2.0 * 0.5 + 0.5) * spec.width);
        const int y0 = int((0.5 - half * 0.5) * spec.height), y1 = int((0.5 + half * 0.5) * spec.height);
        double sum = 0.0;
        int count = 0;
        float pixel[4]{};
        for (int py = y0; py < y1; ++py)
            for (int px = x0; px < x1; ++px) {
                image.getpixel(px, py, pixel, 4);
                sum += 0.2126 * pixel[0] + 0.7152 * pixel[1] + 0.0722 * pixel[2];
                ++count;
            }
        return count ? sum / count : 0.0;
    };
    const double front = mean(-1.2), back = mean(0.0), single = mean(1.2);
    std::cout << "luminance: front " << front << ", double-sided back " << back << ", single-sided back " << single
              << "\n";
    Check(front > 0.3, "the front face emits");
    Check(std::abs(back - front) <= 0.02 * front, "the back of the double-sided quad emits as its front (2%)");
    Check(single < 0.1 * front, "the back of the single-sided quad does not emit");
    return failures ? 1 : 0;
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc == 3 && std::string(argv[1]) == "--check-back-emission") return CheckBackEmission(argv[2]);
        if (argc == 3 && std::string(argv[1]) == "--check-error-material") return CheckErrorMaterial(argv[2]);
        if (argc == 3 && std::string(argv[1]) == "--check-normal-map") return CheckNormalMap(argv[2]);
        if (argc == 3 && std::string(argv[1]) == "--check-volume") return CheckVolume(argv[2]);
        if (argc == 3 && std::string(argv[1]) == "--check-thin") return CheckThin(argv[2]);
        if (argc == 4 && std::string(argv[1]) == "--check-dispersion") return CheckDispersion(argv[2], argv[3]);
        if (argc == 4 && std::string(argv[1]) == "--check-variants") return CheckVariants(argv[2], argv[3]);
        if (argc == 3 && std::string(argv[1]) == "--check-unit-ior") return CheckUnitIor(argv[2]);
        if (argc == 4 && std::string(argv[1]) == "--check-emission-unlit") return CheckEmissionUnlit(argv[2], argv[3]);
        if (argc != 2) {
            std::cerr << "usage: prism_gltf_material_test <tests/gltf directory>\n";
            return 2;
        }
        const std::filesystem::path dir = argv[1];
        TestFactors(dir);
        TestTextured(dir);
        TestTexcoordSets(dir);
        TestFeatures(dir);
        TestEmbedded(dir);
        if (const char* libraries = std::getenv("PRISM_MATERIALX_LIBRARY_PATH"); libraries && *libraries)
        {
            TestGeneration(dir, libraries);
            TestVolumeLayer(dir, libraries);
            TestThinWall(dir, libraries);
            TestDoubleSidedEmission(dir, libraries);
        }
        else
            std::cout << "PRISM_MATERIALX_LIBRARY_PATH not set: MDL generation not tested\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "glTF material conversion: all checks passed\n";
    return 0;
}
