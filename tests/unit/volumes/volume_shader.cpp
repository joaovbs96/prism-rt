// MaterialX volume materials evaluated as functions of a volume field
// (material/volume_shader.h): constant, scaled, affine and curved
// coefficients, weighted and mixed VDFs, the anisotropy, the emission's
// units, a field the volume does not have, and what is not supported.
#include "material/materialx/cached_document.h"
#include "material/materialx/shared_mdl_context.h"
#include "material/volume_shader.h"
#include "renderer/material_settings.h"
#include "renderer/renderer_options.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>

namespace {

using prism::material::VolumeShader;

int failures = 0;

void Check(bool ok, std::string const& what)
{
    std::printf("%s: %s\n", ok ? "ok" : "FAILED", what.c_str());
    if (!ok) ++failures;
}

bool Near(std::array<float, 3> const& a, std::array<float, 3> const& b)
{
    for (size_t c = 0; c < 3; ++c)
        if (std::abs(a[c] - b[c]) > 1e-5f * std::max(1.0f, std::abs(b[c]))) {
            std::printf("  (%g %g %g), expected (%g %g %g)\n", a[0], a[1], a[2], b[0], b[1], b[2]);
            return false;
        }
    return true;
}

std::string Document(std::string const& body, bool emission = false)
{
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n" + body +
           "  <volume name=\"V\" type=\"volumeshader\">\n"
           "    <input name=\"vdf\" type=\"VDF\" nodename=\"Vdf\" />\n" +
           (emission ? "    <input name=\"edf\" type=\"EDF\" nodename=\"Edf\" />\n" : "") +
           "  </volume>\n"
           "  <volumematerial name=\"M\" type=\"material\">\n"
           "    <input name=\"volumeshader\" type=\"volumeshader\" nodename=\"V\" />\n"
           "  </volumematerial>\n</materialx>\n";
}

std::string Vdf(std::string const& name, std::string const& absorption, std::string const& scattering,
                std::string const& anisotropy)
{
    auto input = [](std::string const& input, std::string const& type, std::string const& value) {
        const bool node = !value.empty() && std::isalpha((unsigned char)value[0]);
        return "    <input name=\"" + input + "\" type=\"" + type + "\" " + (node ? "nodename" : "value") + "=\"" +
               value + "\" />\n";
    };
    return "  <anisotropic_vdf name=\"" + name + "\" type=\"VDF\">\n" + input("absorption", "vector3", absorption) +
           input("scattering", "vector3", scattering) + input("anisotropy", "float", anisotropy) +
           "  </anisotropic_vdf>\n";
}

std::string Field(std::string const& name, std::string const& field, std::string const& fallback)
{
    return "  <geompropvalue name=\"" + name + "\" type=\"float\">\n"
           "    <input name=\"geomprop\" type=\"string\" value=\"" + field + "\" />\n"
           "    <input name=\"default\" type=\"float\" value=\"" + fallback + "\" />\n  </geompropvalue>\n";
}

// name = in * color (vector3).
std::string Scale(std::string const& name, std::string const& in, std::string const& color)
{
    return "  <multiply name=\"" + name + "\" type=\"vector3\">\n"
           "    <input name=\"in1\" type=\"vector3\" value=\"" + color + "\" />\n"
           "    <input name=\"in2\" type=\"float\" nodename=\"" + in + "\" />\n  </multiply>\n";
}

prism::ColorOptions LinearRec709()
{
    prism::ColorOptions color;
    color.workingSpace = "lin_rec709";
    return color;
}

std::shared_ptr<const VolumeShader> Compile(std::string const& document)
{
    static const prism::RendererOptions options = prism::RendererOptions::FromEnvironment();
    prism::MaterialSettings settings{prism::color::ColorManagement::Create(LinearRec709()), options.CacheRoot()};
    const auto path = prism::materialx::PublishMaterialXDocument(document, settings.cacheDirectory / "materials", "test_");
    return VolumeShader::Compile(path.string(), "", prism::materials::SharedMdlContext(),
                                 std::getenv("PRISM_MATERIALX_LIBRARY_PATH"), std::getenv("PRISM_MATERIALX_MDL"),
                                 settings, "test");
}

} // namespace

int main()
{
    if (!std::getenv("PRISM_MATERIALX_LIBRARY_PATH") || !std::getenv("PRISM_MATERIALX_MDL")) {
        std::printf("no MaterialX libraries\n");
        return 77;
    }
    try {
        const float half = 0.5f, two = 2.0f;
        {
            const std::string document = Document(Vdf("Vdf", "0.1, 0.2, 0.3", "1, 2, 3", "0.6"));
            Check(VolumeShader::IsVolumeMaterial(document, "") && VolumeShader::IsVolumeMaterial(document, "M") &&
                      !VolumeShader::IsVolumeMaterial(document, "Other"),
                  "a volumematerial is recognised");
            auto shader = Compile(document);
            auto const c = shader->extinction(&half);
            Check(shader->extinctionField().empty() && shader->extinctionProblem().empty() && shader->notes().empty() &&
                      Near(c.sigmaA, {0.1f, 0.2f, 0.3f}) && Near(c.sigmaS, {1, 2, 3}) && std::abs(c.g - 0.6f) < 1e-6f,
                  "constant coefficients");
            Check(Near(shader->emission(&half), {0, 0, 0}), "no EDF emits nothing");
        }
        {
            auto shader = Compile(Document(Field("D", "density", "0.25") + Scale("A", "D", "0.5, 1, 1.5") +
                                           Scale("S", "D", "4, 2, 1") + Vdf("Vdf", "A", "S", "-0.3")));
            auto const c = shader->extinction(&two);
            Check(shader->extinctionField() == "density" && shader->extinctionProblem().empty() &&
                      Near(c.sigmaA, {1, 2, 3}) && Near(c.sigmaS, {8, 4, 2}) && std::abs(c.g + 0.3f) < 1e-6f,
                  "coefficients scaled by a field");
            Check(Near(shader->extinction(nullptr).sigmaS, {1, 0.5f, 0.25f}), "a missing field reads its fallback");
            const float negative = -1.0f;
            Check(Near(shader->extinction(&negative).sigmaS, {0, 0, 0}), "negative coefficients are 0");
        }
        {
            // A weighted VDF: both coefficients scale.
            auto shader = Compile(Document(Field("D", "density", "0") + Vdf("Unit", "0.25, 0.5, 1", "2, 1, 0.5", "0.4") +
                                           "  <multiply name=\"Vdf\" type=\"VDF\">\n"
                                           "    <input name=\"in1\" type=\"VDF\" nodename=\"Unit\" />\n"
                                           "    <input name=\"in2\" type=\"float\" nodename=\"D\" />\n  </multiply>\n"));
            auto const c = shader->extinction(&two);
            Check(shader->extinctionProblem().empty() && Near(c.sigmaA, {0.5f, 1, 2}) && Near(c.sigmaS, {4, 2, 1}) &&
                      std::abs(c.g - 0.4f) < 1e-6f,
                  "a VDF multiplied by a field");
        }
        {
            auto shader = Compile(Document(Vdf("A", "0, 0, 0", "3, 3, 3", "0.8") + Vdf("B", "1, 1, 1", "1, 1, 1", "-0.4") +
                                           "  <add name=\"Vdf\" type=\"VDF\">\n"
                                           "    <input name=\"in1\" type=\"VDF\" nodename=\"A\" />\n"
                                           "    <input name=\"in2\" type=\"VDF\" nodename=\"B\" />\n  </add>\n"));
            auto const c = shader->extinction(&half);
            Check(Near(c.sigmaA, {1, 1, 1}) && Near(c.sigmaS, {4, 4, 4}) && std::abs(c.g - 0.5f) < 1e-5f &&
                      shader->notes().size() == 1,
                  "two lobes scatter with their mean cosine, noted");
        }
        {
            // Emission from another field, a square curve; radiance per distance, without uniform_edf's pi.
            auto shader = Compile(Document(
                Field("D", "density", "0") + Field("T", "temperature", "0") + Scale("S", "D", "1, 1, 1") +
                    Vdf("Vdf", "0, 0, 0", "S", "0") +
                    "  <power name=\"P\" type=\"float\">\n    <input name=\"in1\" type=\"float\" nodename=\"T\" />\n"
                    "    <input name=\"in2\" type=\"float\" value=\"2\" />\n  </power>\n"
                    "  <multiply name=\"C\" type=\"color3\">\n    <input name=\"in1\" type=\"color3\" value=\"4, 2, 1\" />\n"
                    "    <input name=\"in2\" type=\"float\" nodename=\"P\" />\n  </multiply>\n"
                    "  <uniform_edf name=\"Edf\" type=\"EDF\">\n    <input name=\"color\" type=\"color3\" nodename=\"C\" />\n"
                    "  </uniform_edf>\n",
                true));
            Check(shader->extinctionField() == "density" && shader->emissionField() == "temperature" &&
                      shader->emissionProblem().empty() && Near(shader->emission(&half), {1, 0.5f, 0.25f}) &&
                      Near(shader->emission(&two), {16, 8, 4}),
                  "emission from its own field");
        }
        {
            auto shader = Compile(Document(
                Field("T", "temperature", "0") + Vdf("Vdf", "0, 0, 0", "0, 0, 0", "0") +
                    "  <blackbody name=\"C\" type=\"color3\">\n    <input name=\"temperature\" type=\"float\" nodename=\"T\" />\n"
                    "  </blackbody>\n"
                    "  <uniform_edf name=\"Edf\" type=\"EDF\">\n    <input name=\"color\" type=\"color3\" nodename=\"C\" />\n"
                    "  </uniform_edf>\n",
                true));
            for (float t : {0.0f, 1.0f, 500.0f, 1000.0f, 2000.0f, 6500.0f}) {
                auto const e = shader->emission(&t);
                std::printf("  blackbody(%g K) = %g %g %g\n", t, e[0], e[1], e[2]);
            }
            const float warm = 2000.0f;
            auto const e = shader->emission(&warm);
            Check(shader->emissionProblem().empty() && e[0] > e[1] && e[1] > e[2], "a blackbody of a field");
        }
        {
            auto shader = Compile(Document(Field("D", "density", "0") + Field("F", "flame", "0") + Scale("A", "D", "1, 1, 1") +
                                           Scale("S", "F", "1, 1, 1") + Vdf("Vdf", "A", "S", "0")));
            Check(shader->extinctionProblem().find("more than one field (density, flame)") != std::string::npos,
                  "two fields are not supported: " + shader->extinctionProblem());
        }
        {
            auto shader = Compile(Document("  <position name=\"P\" type=\"vector3\" />\n" + Vdf("Vdf", "0, 0, 0", "P", "0")));
            Check(shader->extinctionProblem().find("position") != std::string::npos,
                  "the position is not supported: " + shader->extinctionProblem());
        }
        {
            auto shader = Compile(Document("  <geompropvalue name=\"C\" type=\"vector3\">\n"
                                           "    <input name=\"geomprop\" type=\"string\" value=\"Cd\" />\n  </geompropvalue>\n" +
                                           Vdf("Vdf", "0, 0, 0", "C", "0")));
            Check(shader->extinctionProblem().find("not a float") != std::string::npos,
                  "a vector field is not supported: " + shader->extinctionProblem());
        }
        Check(!VolumeShader::IsVolumeMaterial("<?xml version=\"1.0\"?><materialx version=\"1.39\"><!-- volume -->"
                                              "<surfacematerial name=\"M\" type=\"material\" /></materialx>", ""),
              "a surfacematerial is not a volume material");
    } catch (std::exception const& e) {
        std::fprintf(stderr, "FAILED: %s\n", e.what());
        return 1;
    }
    return failures ? 1 : 0;
}
