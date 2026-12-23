// The multi-output-node-names repair in one document: nodes named _MainTex, 2nd and
// export compile, and a material that compiles without it keeps its MDL.
#include "material/material_pipeline.h"
#include "material/materialx/loader.h"
#include "material/materialx/mdl_generator.h"
#include "material/mdl/context.h"
#include "material/mdl/mdl_material.h"
#include "renderer/renderer_options.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void require(bool condition, std::string const& message)
{
    if (!condition) throw std::runtime_error(message);
}

std::string Separate(std::string const& name)
{
    return "  <separate2 name=\"" + name + "\" type=\"multioutput\">\n"
           "    <input name=\"in\" type=\"vector2\" nodename=\"_st\" />\n  </separate2>\n";
}

std::string Material(std::string const& name, std::string const& color)
{
    return "  <open_pbr_surface name=\"" + name + "_surface\" type=\"surfaceshader\">\n"
           "    <input name=\"base_color\" type=\"color3\" nodename=\"" + color + "\" />\n  </open_pbr_surface>\n"
           "  <surfacematerial name=\"" + name + "\" type=\"material\">\n"
           "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"" + name + "_surface\" />\n"
           "  </surfacematerial>\n";
}

std::string Document()
{
    std::string text = "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n"
                       "  <texcoord name=\"_st\" type=\"vector2\" />\n";
    for (const char* name : {"_MainTex", "2nd", "export", "plain"}) text += Separate(name);
    text += "  <combine3 name=\"Sum\" type=\"color3\">\n"
            "    <input name=\"in1\" type=\"float\" nodename=\"_MainTex\" output=\"outx\" />\n"
            "    <input name=\"in2\" type=\"float\" nodename=\"2nd\" output=\"outy\" />\n"
            "    <input name=\"in3\" type=\"float\" nodename=\"export\" output=\"outx\" />\n  </combine3>\n" +
            Material("Named", "Sum");
    text += "  <combine3 name=\"color\" type=\"color3\">\n"
            "    <input name=\"in1\" type=\"float\" nodename=\"plain\" output=\"outx\" />\n"
            "    <input name=\"in2\" type=\"float\" nodename=\"plain\" output=\"outy\" />\n  </combine3>\n"
            "  <multiply name=\"3rd\" type=\"color3\">\n"
            "    <input name=\"in1\" type=\"color3\" nodename=\"color\" />\n"
            "    <input name=\"in2\" type=\"float\" value=\"0.5\" />\n  </multiply>\n" +
            Material("Working", "3rd");
    return text + "</materialx>\n";
}

} // namespace

int main()
{
    const char* libraries = std::getenv("PRISM_MATERIALX_LIBRARY_PATH");
    const char* mdlPath = std::getenv("PRISM_MATERIALX_MDL");
    if (!libraries || !*libraries || !mdlPath || !*mdlPath) return 77;
    const auto path = std::filesystem::temp_directory_path() / "prism-node-names.mtlx";
    try {
        std::ofstream(path) << Document();
        const prism::MaterialSettings settings{prism::color::ColorManagement::Create({}),
                                               prism::RendererOptions::FromEnvironment().CacheRoot()};
        auto generator = MDLGenerator::shared(libraries);
        auto generate = [&](const char* repairs, const char* material) {
            DocumentLoader loader(generator->get_stdlib(), true);
            loader.setRepairs(MaterialXRepairs::Parse(repairs));
            const auto doc = loader.load(path.string());
            require(doc != nullptr, "the document does not load");
            const GeneratedMDL generated = generator->generate(doc, material, *settings.color, false);
            require(generated.success, std::string(material) + ": " + generated.error_message);
            return generated.mdl_source;
        };
        require(generate("all", "Working") == generate("-multi-output-node-names", "Working"),
                "the repair changes the MDL of a material that needs none");
        const std::string named = generate("all", "Named");
        for (const char* variable : {" n_MainTex_result ", " n2nd_result ", " export_result "})
            require(named.find(variable) != std::string::npos, std::string("no variable") + variable);

        mdl::Context context;
        require(context.is_valid(), "MDL context initialization failed");
        for (const char* material : {"Named", "Working"})
            require(MDLMaterial(path.string(), context, libraries, mdlPath, settings, material).is_valid(),
                    std::string(material) + " does not compile");
        std::filesystem::remove(path);
        std::cout << "node names passed\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
}
