// Material::smoothLobes and smoothRefractionIor (the caustic pass's probe)
// through the full MaterialX -> MDL -> native pipeline: smooth glass, smooth
// metal, a smooth coat and smooth thin glass have smooth lobes; only closed
// glass refracts smoothly, with its IOR. Rough metal, the default OpenPBR
// surface, glass with a medium and dispersive glass have none. Samples of the
// smooth glass weigh at most 1 at the largest random number too (bsdfPoint).
#include "material/mdl/context.h"
#include "material/mdl/mdl_material.h"
#include "renderer/renderer_options.h"

#include "integrator/cpp/hlsl_math.h"
#include "integrator/types.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>

namespace {
void require(bool condition, std::string const& message)
{
    if (!condition) throw std::runtime_error(message);
}

prism::MaterialSettings Settings()
{
    prism::MaterialSettings settings{prism::color::ColorManagement::Create({}),
                                     prism::RendererOptions::FromEnvironment().CacheRoot()};
    settings.untaggedColors = prism::color::UntaggedColorPolicy::MaterialsInWorkingSpace;
    return settings;
}

std::string Document(std::string const& inputs)
{
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n"
           "  <open_pbr_surface name=\"Surface\" type=\"surfaceshader\">\n" + inputs +
           "  </open_pbr_surface>\n"
           "  <surfacematerial name=\"PrismMaterial\" type=\"material\">\n"
           "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
           "  </surfacematerial>\n</materialx>\n";
}

std::string Input(std::string const& name, std::string const& type, std::string const& value)
{
    return "    <input name=\"" + name + "\" type=\"" + type + "\" value=\"" + value + "\" />\n";
}

// The largest weight of the samples whose fourth random number is the largest
// one, on the plane z = 0 seen `degrees` from its normal.
float LargestWeight(MDLMaterial& material, float degrees)
{
    const float angle = degrees * 3.14159265f / 180.0f;
    RTCRayHit raw{};
    raw.ray.dir_x = std::sin(angle);
    raw.ray.dir_z = -std::cos(angle);
    raw.ray.org_x = -raw.ray.dir_x;
    raw.ray.org_z = -raw.ray.dir_z;
    raw.ray.tfar = 1.0f;
    raw.hit.Ng_z = 1.0f;
    raw.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
    RayHit hit(raw, nullptr, RTC_GEOMETRY_TYPE_USER);
    hit.tangent = Float3(1.0f, 0.0f, 0.0f);
    Material::PreparedShadingContext context;
    require(material.prepare(hit, context), "prepare failed");
    context.hasXi = true;
    std::mt19937 generator(5);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    unsigned seed = 3;
    float largest = 0.0f;
    for (int i = 0; i < 20000; ++i) {
        const float x = uniform(generator), y = uniform(generator), z = uniform(generator);
        const float4 xi = bsdfPoint(float4(x, y, z, uintToUnit(0xffffffffu)));
        context.xi[0] = xi.x;
        context.xi[1] = xi.y;
        context.xi[2] = xi.z;
        context.xi[3] = xi.w;
        const BRDFSample s = material.samplePrepared(hit, seed, context);
        if (s.scattered) largest = std::max({largest, s.color.x(), s.color.y(), s.color.z()});
    }
    return largest;
}
} // namespace

int main()
{
    const char* libraries = std::getenv("PRISM_MATERIALX_LIBRARY_PATH");
    const char* mdlPath = std::getenv("PRISM_MATERIALX_MDL");
    if (!libraries || !*libraries || !mdlPath || !*mdlPath) return 77;
    try {
        mdl::Context context;
        require(context.is_valid(), "MDL context initialization failed");
        const auto dir = std::filesystem::temp_directory_path() / "prism-smooth-lobes";
        std::filesystem::create_directories(dir);
        const std::string glass = Input("transmission_weight", "float", "1") +
                                  Input("specular_roughness", "float", "0");
        const std::string metal = Input("base_metalness", "float", "1") + Input("base_color", "color3", "1, 1, 1");
        struct Case {
            const char* name;
            std::string inputs;
            bool smooth;
            double ior; // smoothRefractionIor
        };
        const Case cases[] = {
            {"glass", glass + Input("specular_ior", "float", "1.5"), true, 1.5},
            {"glass_1.33", glass + Input("specular_ior", "float", "1.33"), true, 1.33},
            {"thin_glass", glass + Input("geometry_thin_walled", "boolean", "true"), true, 0.0},
            {"mirror", metal + Input("specular_roughness", "float", "0"), true, 0.0},
            {"rough_metal", metal + Input("specular_roughness", "float", "0.3"), false, 0.0},
            {"coated", Input("coat_weight", "float", "1") + Input("coat_roughness", "float", "0"), true, 0.0},
            {"default", "", false, 0.0},
            {"tinted_glass", glass + Input("transmission_color", "color3", "0.5, 1, 0.5") +
                                 Input("transmission_depth", "float", "1"), false, 0.0},
            {"dispersive_glass", glass + Input("transmission_dispersion_scale", "float", "1"), false, 0.0},
        };
        for (auto const& test : cases) {
            const auto path = dir / (std::string(test.name) + ".mtlx");
            { std::ofstream out(path); out << Document(test.inputs); }
            MDLMaterial material(path.string(), context, libraries, mdlPath, Settings());
            require(material.is_valid(), std::string("compile failed: ") + test.name);
            std::cout << test.name << ": smooth lobes " << material.smoothLobes() << ", refraction ior "
                      << material.smoothRefractionIor() << "\n";
            require(material.smoothLobes() == test.smooth, std::string(test.name) + ": wrong smoothLobes");
            require(std::abs(material.smoothRefractionIor() - test.ior) <= 1e-4 * std::max(1.0, test.ior),
                    std::string(test.name) + ": wrong smoothRefractionIor");
            require(material.noCutout(), std::string(test.name) + ": has a cutout");
            if (test.ior > 0.0) {
                for (float degrees : {20.0f, 36.0f, 60.0f}) {
                    const float weight = LargestWeight(material, degrees);
                    require(weight > 0.0f && weight <= 1.001f,
                            std::string(test.name) + ": a sample weighs " + std::to_string(weight));
                }
            }
        }
        std::filesystem::remove_all(dir);
    } catch (std::exception const& e) {
        std::cerr << "FAILED: " << e.what() << "\n";
        return 1;
    }
    std::cout << "smooth lobes ok\n";
    return 0;
}
