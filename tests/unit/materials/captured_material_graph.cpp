#include "material/materialx/captured_material.h"
#include "material/materialx/clear_images.h"
#include "material/materialx/prepared_template.h"
#include "material/materialx/preview_surface.h"

#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetwork2Interface.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/usd/ar/defaultResolverContext.h>

#include <iostream>
#include <future>
#include <fstream>
#include <stdexcept>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

HdMaterialNetwork2 makeNetwork(const SdfPath& root,
                               const TfToken& surfaceName,
                               const TfToken& textureName)
{
    HdMaterialNetwork2 network;
    const SdfPath surface=root.AppendChild(surfaceName);
    const SdfPath texture=root.AppendChild(textureName);
    auto& image=network.nodes[texture];
    image.nodeTypeId=TfToken("ND_image_color3");
    image.parameters[TfToken("file")]=VtValue(
        SdfAssetPath("textures/albedo.exr","C:/resolved/a/albedo.exr"));
    image.parameters[TfToken("typeName:file")]=VtValue(TfToken("filename"));
    image.parameters[TfToken("colorSpace:file")]=VtValue(TfToken("lin_rec709"));
    auto& shader=network.nodes[surface];
    shader.nodeTypeId=TfToken("ND_open_pbr_surface_surfaceshader");
    shader.parameters[TfToken("base_weight")]=VtValue(1.0f);
    shader.parameters[TfToken("base_color")]=VtValue(GfVec3f(.2f,.3f,.4f));
    shader.parameters[TfToken("typeName:base_color")]=VtValue(TfToken("color3f"));
    shader.parameters[TfToken("colorSpace:base_color")]=VtValue(TfToken("lin_rec709"));
    shader.inputConnections[TfToken("base_color")].push_back({texture,TfToken("out")});
    network.terminals[TfToken("surface")]=HdMaterialConnection2{surface,TfToken("out")};
    return network;
}

// Models the scene-index adapter's logical parameter enumeration while using
// the same retained network payload. The legacy Network2 adapter additionally
// enumerates its typeName:/colorSpace: storage keys.
class SceneIndexParameterInterface final : public HdMaterialNetwork2Interface {
public:
    using HdMaterialNetwork2Interface::HdMaterialNetwork2Interface;
    TfTokenVector GetAuthoredNodeParameterNames(const TfToken& node) const override
    {
        auto names=HdMaterialNetwork2Interface::GetAuthoredNodeParameterNames(node);
        std::erase_if(names,[](const TfToken& name) {
            const std::string& text=name.GetString();
            return text.starts_with("typeName:") || text.starts_with("colorSpace:");
        });
        return names;
    }
};

prism::materialx::CapturedMaterialGraph capture(HdMaterialNetwork2& network,
                                                 const SdfPath& root)
{
    HdMaterialNetwork2Interface networkInterface(root,&network);
    return prism::materialx::CaptureMaterialGraph(
        networkInterface,TfToken("mtlx"),root);
}
}

int main()
{
    try {
        const SdfPath firstRoot("/World/Looks/First");
        const SdfPath secondRoot("/Other/Looks/Renamed");
        auto first=makeNetwork(firstRoot,TfToken("SurfaceA"),TfToken("ImageA"));
        auto renamed=makeNetwork(secondRoot,TfToken("ShaderZ"),TfToken("TextureZ"));
        const auto canonical=capture(first,firstRoot);
        const auto canonicalRenamed=capture(renamed,secondRoot);
        require(canonical==canonicalRenamed,
                "equivalent graphs depend on USD paths or node names");
        SceneIndexParameterInterface sceneIndexInterface(firstRoot,&first);
        require(canonical==prism::materialx::CaptureMaterialGraph(
                    sceneIndexInterface,TfToken("mtlx"),firstRoot),
                "legacy metadata pseudo-parameters changed cross-interface identity");

        auto topology=renamed;
        topology.nodes[secondRoot.AppendChild(TfToken("ShaderZ"))]
            .inputConnections.clear();
        require(!(canonical==capture(topology,secondRoot)),
                "different graph topology compared equal");
        auto nodeType=renamed;
        nodeType.nodes[secondRoot.AppendChild(TfToken("TextureZ"))].nodeTypeId=
            TfToken("ND_constant_color3");
        require(!(canonical==capture(nodeType,secondRoot)),
                "different node types compared equal");
        auto value=renamed;
        value.nodes[secondRoot.AppendChild(TfToken("ShaderZ"))]
            .parameters[TfToken("base_weight")]=VtValue(.5f);
        require(!(canonical==capture(value,secondRoot)),
                "different typed values compared equal");
        auto colorSpace=renamed;
        colorSpace.nodes[secondRoot.AppendChild(TfToken("ShaderZ"))]
            .parameters[TfToken("colorSpace:base_color")]=VtValue(TfToken("acescg"));
        require(!(canonical==capture(colorSpace,secondRoot)),
                "different color spaces compared equal");
        auto unit=canonicalRenamed;
        unit.nodes.front().typeInfo.emplace_back(TfToken("unit"),VtValue(TfToken("meter")));
        require(!(canonical==unit),"different unit metadata compared equal");
        auto config=canonicalRenamed;
        config.config.emplace_back(TfToken("materialTag"),VtValue(TfToken("masked")));
        require(!(canonical==config),"different material configuration compared equal");
        auto resolved=renamed;
        resolved.nodes[secondRoot.AppendChild(TfToken("TextureZ"))]
            .parameters[TfToken("file")]=VtValue(
                SdfAssetPath("textures/albedo.exr","D:/resolved/b/albedo.exr"));
        require(!(canonical==capture(resolved,secondRoot)),
                "relative assets with different resolved paths aliased");

        auto& registry=prism::materialx::CapturedMaterialRegistry::Shared();
        registry.clear();
        prism::materialx::CapturedConversionArtifact artifact;
        artifact.libraries="libraries-v1";
        artifact.resolverIdentity="resolver-a";
        artifact.resolverContext=ArResolverContext(
            ArDefaultResolverContext({"C:/search/a"}));
        artifact.sourceVersion="source-v1";
        artifact.graph=canonical;
        artifact.materialName="Published";
        artifact.xml="<materialx/>";
        registry.publish(artifact);
        prism::materialx::CapturedConversionArtifact found;
        require(registry.find(artifact,&found),"published artifact was not found");
        auto differentContext=artifact;
        differentContext.resolverIdentity="resolver-b";
        differentContext.resolverContext=ArResolverContext(
            ArDefaultResolverContext({"C:/search/b"}));
        require(!registry.find(differentContext,&found),
                "registry aliased distinct resolver contexts");
        auto differentVersion=artifact;
        differentVersion.sourceVersion="source-v2";
        require(!registry.find(differentVersion,&found),
                "registry aliased distinct source versions");

        registry.clear();
        auto owner=registry.acquire(artifact);
        auto waiter=registry.acquire(artifact);
        require(owner.isOwner()&&!waiter.isOwner(),
                "same conversion key did not singleflight");
        auto waited=std::async(std::launch::async,[ticket=std::move(waiter)]() mutable {
            prism::materialx::CapturedConversionArtifact result;
            return std::pair{ticket.wait(&result),result.materialName};
        });
        require(owner.publish(artifact),"singleflight owner could not publish");
        const auto shared=waited.get();
        require(shared.first&&shared.second==artifact.materialName,
                "singleflight waiter did not receive the published artifact");
        // Model a caller whose find() missed just before the owner published.
        // Its subsequent acquisition must consume the completed result.
        auto lateWaiter=registry.acquire(artifact);
        require(!lateWaiter.isOwner()&&lateWaiter.wait(&found)&&
                    found.materialName==artifact.materialName,
                "find/acquire publication race repeated material conversion");

        auto keyA=artifact, keyB=artifact;
        keyA.sourceVersion="parallel-a"; keyB.sourceVersion="parallel-b";
        auto parallelA=registry.acquire(keyA);
        auto parallelB=registry.acquire(keyB);
        require(parallelA.isOwner()&&parallelB.isOwner(),
                "different conversion keys incorrectly serialized");
        auto publishA=std::async(std::launch::async,
            [ticket=std::move(parallelA),keyA]() mutable { return ticket.publish(keyA); });
        auto publishB=std::async(std::launch::async,
            [ticket=std::move(parallelB),keyB]() mutable { return ticket.publish(keyB); });
        require(publishA.get()&&publishB.get(),
                "independent conversion publication failed");

        auto failedKey=artifact;
        failedKey.sourceVersion="failure-retry";
        auto failedWaiter=registry.acquire(failedKey);
        {
            auto failedOwner=std::move(failedWaiter);
            require(failedOwner.isOwner(),"failure fixture did not acquire ownership");
            auto waiting=registry.acquire(failedKey);
            failedOwner.fail();
            require(!waiting.wait(nullptr),"failed conversion reported success");
        }
        auto retry=registry.acquire(failedKey);
        require(retry.isOwner()&&retry.publish(failedKey),
                "failed conversion could not be retried");

        auto staleKey=artifact;
        staleKey.sourceVersion="pre-clear";
        auto staleOwner=registry.acquire(staleKey);
        auto staleWaiter=registry.acquire(staleKey);
        registry.clear();
        require(!staleWaiter.wait(nullptr),"clear did not cancel a waiting conversion");
        require(!staleOwner.publish(staleKey),
                "pre-clear owner republished into the new generation");
        require(!registry.find(staleKey,&found),
                "pre-clear artifact survived registry clear");
        auto freshOwner=registry.acquire(staleKey);
        require(freshOwner.isOwner()&&freshOwner.publish(staleKey),
                "post-clear generation could not publish");
        registry.clear();

        const auto udimRoot=std::filesystem::temp_directory_path()/
            "prism_captured_material_udim";
        std::filesystem::create_directories(udimRoot/"cache");
        for (const int tile : {1001,1002}) {
            std::ofstream out(udimRoot/("tile."+std::to_string(tile)+".ppm"),
                              std::ios::binary|std::ios::trunc);
            out << "P3\n1 1\n255\n" << (tile==1001?"255 0 0\n":"0 255 0\n");
        }
        const auto pattern=(udimRoot/"tile.<UDIM>.ppm").string();
        const auto family=prism::materialx::PrepareMaterialUdimResource(
            pattern,pattern,ArResolverContext(),"0",udimRoot/"cache",".ppm");
        require(family.tiles.size()==2&&family.mdlPath.find("<UDIM>")!=std::string::npos,
                "two-tile UDIM family was not preserved");
        for (const int tile : {1001,1002}) {
            auto path=udimRoot/"cache"/
                (family.mdlPath.substr(1,family.mdlPath.find("<UDIM>")-1)+
                 std::to_string(tile)+".ppm");
            require(std::filesystem::is_regular_file(path),
                    "materialized UDIM tile is missing");
        }
        std::error_code cleanup;
        std::filesystem::remove_all(udimRoot,cleanup);
        // Template structure: a value that switches a repair (and a kernel
        // feature) off stays structural, so a material with the part and one
        // without never share a program; values that keep it on share one.
        {
            auto surface=[](char const* type, char const* input, float value) {
                prism::materialx::CapturedMaterialGraph graph;
                prism::materialx::CapturedNode node;
                node.name=TfToken("Surface");
                node.type=TfToken(type);
                for (auto [n, v] : {std::pair<char const*, float>{"roughness", 0.3f}, {input, value}}) {
                    prism::materialx::CapturedParameter parameter;
                    parameter.name=TfToken(n);
                    parameter.data.value=VtValue(v);
                    node.parameters.push_back(parameter);
                }
                graph.nodes.push_back(node);
                HdMaterialNetworkInterface::InputConnection terminal;
                terminal.upstreamNodeName=node.name;
                terminal.upstreamOutputName=TfToken("out");
                graph.terminals.emplace_back(TfToken("surface"), terminal);
                return graph;
            };
            auto structure=[&](char const* type, char const* input, float value) {
                prism::materialx::CapturedMaterialGraph result;
                require(prism::materialx::CompatibleTemplateStructure(surface(type, input, value), &result),
                        "template fixture has no template values");
                return result;
            };
            struct Case { char const* type; char const* input; float off, on, otherOn; };
            for (auto const& c : {Case{"ND_gltf_pbr_surfaceshader", "dispersion", 0.0f, 5.0f, 2.0f},
                                  Case{"ND_gltf_pbr_surfaceshader", "thickness", 0.0f, 1.0f, 0.5f},
                                  Case{"ND_gltf_pbr_surfaceshader", "attenuation_distance", 1e30f, 2.0f, 3.0f},
                                  // gltf-pbr-unit-ior-specular: specular 0 at an IOR of at most 1.
                                  Case{"ND_gltf_pbr_surfaceshader", "ior", 1.0f, 1.5f, 1.33f},
                                  Case{"ND_open_pbr_surface_surfaceshader", "transmission_dispersion_scale",
                                       0.0f, 1.0f, 0.5f},
                                  Case{"ND_open_pbr_surface_surfaceshader", "transmission_dispersion_abbe_number",
                                       0.0f, 20.0f, 40.0f}}) {
                require(!(structure(c.type, c.input, c.off)==structure(c.type, c.input, c.on)),
                        "a value that switches a repair off shares a template with one that leaves it on");
                require(structure(c.type, c.input, c.on)==structure(c.type, c.input, c.otherOn),
                        "values that leave a repair on do not share a template");
            }
        }
        // The wrap modes of a texture are written out as the source's own defaults:
        // USD's for a UsdUVTexture, none for a node of MaterialX's type.
        {
            using namespace prism::materialx;
            using Modes=std::pair<std::string,std::string>;
            int asked=0;
            auto modes=[&](char const* type, char const* file, Modes authored, TextureWrapModes own) {
                HdMaterialNetwork2 network;
                auto& node=network.nodes[SdfPath("/Material/Texture")];
                node.nodeTypeId=TfToken(type);
                if (*file) node.parameters[TfToken("file")]=VtValue(SdfAssetPath(file));
                if (!authored.first.empty()) node.parameters[TfToken("wrapS")]=VtValue(TfToken(authored.first));
                if (!authored.second.empty()) node.parameters[TfToken("wrapT")]=VtValue(TfToken(authored.second));
                HdMaterialNetwork2Interface net(SdfPath("/Material"),&network);
                ApplyPreviewTextureWrapModes(net,[&](VtValue const&) { ++asked; return own; });
                auto mode=[&](char const* name) {
                    const VtValue value=net.GetNodeParameterData(TfToken("/Material/Texture"),TfToken(name)).value;
                    return value.IsHolding<TfToken>() ? value.UncheckedGet<TfToken>().GetString() : std::string();
                };
                return Modes(mode("wrapS"),mode("wrapT"));
            };
            const TextureWrapModes none, mirrorBlack{"mirror","black"}, onlyT{"","repeat"};
            for (const char* authored : {"","useMetadata"}) {
                require(modes("UsdUVTexture","a.png",{authored,authored},none)==Modes("black","black"),
                        "a UsdUVTexture without a wrap mode is not black outside its image");
                require(modes("UsdUVTexture","a.exr",{authored,authored},mirrorBlack)==Modes("mirror","black") &&
                            modes("UsdUVTexture","a.exr",{authored,authored},onlyT)==Modes("black","repeat"),
                        "a UsdUVTexture without a wrap mode does not take those of its file");
                asked=0;
                require(modes("UsdUVTexture","a.<UDIM>.exr",{authored,authored},mirrorBlack)==Modes("clamp","clamp") && asked==0,
                        "UDIM tiles are not clamped, or a tile was asked for its wrap modes");
            }
            asked=0;
            require(modes("UsdUVTexture","a.exr",{"","clamp"},mirrorBlack)==Modes("mirror","clamp") &&
                        modes("UsdUVTexture","a.exr",{"repeat","clamp"},mirrorBlack)==Modes("repeat","clamp") && asked==1 &&
                        modes("UsdUVTexture","a.exr",{"repeat","black"},mirrorBlack)==Modes("repeat","black"),
                    "an authored wrap mode does not win over the file's");
            require(modes("UsdUVTexture","a.<UDIM>.exr",{"repeat","black"},none)==Modes("repeat","clamp"),
                    "the wrap mode black of UDIM tiles does not clamp");
            require(modes("UsdUVTexture","",{"",""},mirrorBlack)==Modes("black","black"), "a texture without a file");
            for (const char* type : {"ND_UsdUVTexture_23","ND_UsdUVTexture"}) {
                require(modes(type,"a.exr",{"",""},mirrorBlack)==Modes("",""),
                        "a MaterialX node without a wrap mode does not keep the default of its definition");
                require(modes(type,"a.exr",{"useMetadata",""},mirrorBlack)==Modes("mirror",""),
                        "an authored useMetadata of a MaterialX node");
            }
            require(modes("ND_image_color3","a.exr",{"",""},mirrorBlack)==Modes("",""), "an image node changed");
            // "black" has an alpha of 0: the node's fallback becomes 0, unless the file cannot be read.
            auto fallback=[&](char const* file, char const* mode, std::optional<TextureWrapModes> own) {
                HdMaterialNetwork2 network;
                auto& node=network.nodes[SdfPath("/Material/Texture")];
                node.nodeTypeId=TfToken("UsdUVTexture");
                node.parameters[TfToken("file")]=VtValue(SdfAssetPath(file));
                node.parameters[TfToken("fallback")]=VtValue(GfVec4f(1.0f));
                if (*mode) node.parameters[TfToken("wrapS")]=node.parameters[TfToken("wrapT")]=VtValue(TfToken(mode));
                HdMaterialNetwork2Interface net(SdfPath("/Material"),&network);
                ApplyPreviewTextureWrapModes(net,[&](VtValue const&) { return own; });
                return net.GetNodeParameterData(TfToken("/Material/Texture"),TfToken("fallback")).value;
            };
            const VtValue zero(GfVec4f(0.0f)), one(GfVec4f(1.0f));
            for (const char* mode : {"","black"})
                require(fallback("a.png",mode,none)==zero && fallback("a.png",mode,std::nullopt)==one &&
                            fallback("a.<UDIM>.png",mode,none)==one,
                        "the fallback of a texture with the wrap mode black");
            require(fallback("a.png","clamp",none)==one, "the fallback of a clamped texture changed");
        }
        // Modules of documents with a constant address mode call functions that clamp inside [0, 1].
        {
            using namespace prism::materialx;
            auto document=[](char const* input, char const* mode) {
                auto doc=MaterialX::createDocument();
                doc->addNode("image","Image","color3")->setInputValue(input,std::string(mode));
                return HasClearImages(doc);
            };
            require(document("uaddressmode","constant") && document("wrapT","constant"), "a constant address mode");
            require(!document("uaddressmode","clamp") && !document("frameendaction","constant"),
                    "a document without a constant address mode");
            const std::string header="mdl 1.11;\n\nimport ::tex::*;\nusing ::materialx::core import *;\n";
            const std::string body="\ncolor4 f() { return materialx::stdlib_1_11::mx_image_color4(a, b); }\n"
                                   "color g() { return materialx::stdlib_1_11::mx_image_color3(a) + "
                                   "materialx::stdlib_1_11::mx_image_color3(b); }\n";
            std::string source=header+body;
            require(ClampClearImages(source)==2 && source.starts_with(header) &&
                        source.ends_with("\ncolor4 f() { return prism_image_color4(a, b); }\n"
                                         "color g() { return prism_image_color3(a) + prism_image_color3(b); }\n") &&
                        source.find("\ncolor prism_image_color3\n(")!=std::string::npos &&
                        source.find("return materialx::stdlib_1_11::mx_image_color3(mxp_file")!=std::string::npos,
                    "the image functions of a module");
            std::string other=header+"\nfloat h() { return materialx::stdlib_1_11::mx_extract_color4(a, 0); }\n";
            const std::string before=other;
            require(ClampClearImages(other)==0 && other==before, "a module without images changed");
        }
        // The values of nodes that the multi-output-node-names repair renames
        // find their parameters, unless two nodes could have the same name.
        {
            using namespace prism::materialx;
            auto bind=[](std::vector<std::string> const& names, std::vector<std::string> const& generated,
                         std::vector<CompatibleBinding>& bindings) {
                CapturedMaterialGraph graph;
                for (size_t i=0;i<names.size();++i) {
                    CapturedNode node;
                    node.name=TfToken("n"+std::to_string(i));
                    node.sourceName=TfToken("/Look/"+names[i]);
                    node.type=TfToken("ND_UsdUVTexture_23");
                    CapturedParameter file;
                    file.name=TfToken("file");
                    file.data.value=VtValue(SdfAssetPath(names[i]+".png"));
                    node.parameters.push_back(file);
                    graph.nodes.push_back(node);
                }
                std::vector<GeneratedUniform> uniforms;
                for (auto const& name : generated) uniforms.push_back({name, name+"/file", "filename", nullptr});
                return BuildCompatibleBindings(graph, uniforms, &bindings);
            };
            std::vector<CompatibleBinding> bindings;
            require(bind({"_MainTex","_BumpMap"}, {"n_BumpMap","n_MainTex"}, bindings) && bindings.size()==2 &&
                        bindings[0].uniform=="n_MainTex" && bindings[1].uniform=="n_BumpMap",
                    "a renamed node's value does not find its parameter");
            require(!bind({"_MainTex","n_MainTex"}, {"n_MainTex_","n_MainTex"}, bindings),
                    "a renamed node takes the parameter of the node that has its name");
        }
        // The files whose alpha is the network's cutout, by their resolved path.
        {
            const SdfPath root("/World/Looks/Leaf");
            const TfToken image("Image"), alpha("Alpha"), shader("Surface");
            auto network=makeNetwork(root,shader,TfToken("Color"));
            auto& rgba=network.nodes[root.AppendChild(image)];
            rgba.nodeTypeId=TfToken("ND_image_color4");
            rgba.parameters[TfToken("file")]=VtValue(SdfAssetPath("textures/albedo.exr","C:/resolved/a/albedo.exr"));
            auto& extract=network.nodes[root.AppendChild(alpha)];
            extract.nodeTypeId=TfToken("ND_extract_color4");
            extract.parameters[TfToken("index")]=VtValue(3);
            extract.inputConnections[TfToken("in")].push_back({root.AppendChild(image),TfToken("out")});
            require(prism::materialx::CutoutFiles(capture(network,root)).empty(),"a network without an opacity has a cutout");
            auto& surface=network.nodes[root.AppendChild(shader)];
            surface.inputConnections[TfToken("geometry_opacity")].push_back({root.AppendChild(alpha),TfToken("out")});
            const std::set<std::string> leaf{"C:/resolved/a/albedo.exr"};
            require(prism::materialx::CutoutFiles(capture(network,root))==leaf,"an opacity's file is not found");
            extract.parameters[TfToken("index")]=VtValue(0);
            require(prism::materialx::CutoutFiles(capture(network,root)).empty(),"a colour channel is taken for the alpha");
            // glTF's alpha counts by its mode, UsdUVTexture's by its output.
            extract.parameters[TfToken("index")]=VtValue(3);
            surface.nodeTypeId=TfToken("ND_gltf_pbr_surfaceshader");
            surface.inputConnections.clear();
            surface.inputConnections[TfToken("alpha")].push_back({root.AppendChild(alpha),TfToken("out")});
            require(prism::materialx::CutoutFiles(capture(network,root)).empty(),"glTF's OPAQUE has a cutout");
            surface.parameters[TfToken("alpha_mode")]=VtValue(1);
            require(prism::materialx::CutoutFiles(capture(network,root))==leaf,"glTF's MASK has no cutout");
            surface.nodeTypeId=TfToken("ND_UsdPreviewSurface_surfaceshader");
            surface.inputConnections.clear();
            rgba.nodeTypeId=TfToken("ND_UsdUVTexture_23");
            for (auto const& [output,cutout] : {std::pair{"a",true},std::pair{"r",false}}) {
                surface.inputConnections[TfToken("opacity")]={{root.AppendChild(image),TfToken(output)}};
                require(prism::materialx::CutoutFiles(capture(network,root)).empty()!=cutout,
                        "UsdUVTexture's output does not decide");
            }
            surface.inputConnections[TfToken("opacity")]={{root.AppendChild(image),TfToken("a")}};
            rgba.parameters[TfToken("scale")]=VtValue(GfVec4f(1,1,1,-1));
            rgba.parameters[TfToken("bias")]=VtValue(GfVec4f(0,0,0,1));
            require(prism::materialx::CutoutFiles(capture(network,root)).empty(),"an inverted alpha is taken for the cutout");
            rgba.parameters[TfToken("scale")]=VtValue(GfVec4f(1,1,1,0.5f));
            rgba.parameters[TfToken("bias")]=VtValue(GfVec4f(0));
            require(prism::materialx::CutoutFiles(capture(network,root))==leaf,"a scaled alpha has no cutout");
        }
        std::cout << "captured material graph canonical identity passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "captured_material_graph: " << error.what() << '\n';
        return 1;
    }
}
