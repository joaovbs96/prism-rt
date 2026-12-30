// The caustic pass's records of a GPU scene's materials (GpuMaterial::
// textures2, read by GpuBackend::causticIor and causticIorAt) against the
// materials the CPU device asks: which ones have smooth lobes, and the same
// IOR at every wavelength of the paths' range, which is also the IOR the
// material's code refracts with. A device that weighs light paths by another
// index than its camera paths takes the refraction for no smooth event, and
// loses or doubles the caustic. Both material layouts (one link unit, programs
// alone) agree; without the pass the records stay empty. No GPU device is
// opened.
//   prism_caustic_material_records_test <scene> (a USD file with ordinary and dispersive smooth glass)
#include "device/gpu/gpu_scene.h"
#include "device/gpu/program_set_code.h"
#include "material/builtin_materials.h"
#include "material/program/dispersion.h"
#include "material/program/gpu_program_code.h"
#include "../scene_api_test_util.h"
#include "scene/scene_manager.h"

#include "integrator/cpp/hlsl_math.h"
#include "integrator/dispersion.h"

#include <bit>
#include <cmath>
#include <iostream>
#include <optional>
#include <string>

namespace {
int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

// The interior IOR of the material's code at the wavelength l (0: none).
std::optional<float> InteriorIor(Material const& material, float l)
{
    RTCRayHit raw{};
    raw.hit.geomID = RTC_INVALID_GEOMETRY_ID;
    RayHit hit(raw);
    hit.n = hit.n_g = Float3(0.0f, 0.0f, 1.0f);
    hit.tangent = Float3(1.0f, 0.0f, 0.0f);
    hit.u = hit.v = 0.3f;
    hit.front_face = true;
    hit.d = Float3(0.0f, 0.0f, -1.0f);
    hit.o = hit.p - hit.d;
    Material::PreparedShadingContext context;
    prism::SetDispersionWavelength(l);
    const std::optional<float> ior = material.interiorIor(hit, context);
    prism::SetDispersionWavelength(0.0f);
    return ior;
}
} // namespace

int main(int argc, char** argv)
{
    using namespace prism::device::gpu;
    if (argc < 2) {
        std::cerr << "usage: prism_caustic_material_records_test <scene>\n";
        return 2;
    }
    const std::string path = argv[1];
    const prism::Renderer renderer(prism::test::TestRendererOptions());
    prism::Scene api = renderer.createScene();
    SceneManager& scene = prism::test::LoadUsd(api, path);
    for (const bool pass : {true, false}) {
        scene.causticPassMode = pass ? prism::CausticPassMode::On : prism::CausticPassMode::Off;
        const GpuSceneData data = BuildGpuScene(scene, true);
        check(data.causticPass == pass, path + ": the caustic pass runs");
        const MdlShaderCode linked = GenerateMdlShaderCode(data.mdlMaterials);
        const MdlShaderCode alone = GenerateProgramShaderCode(data.mdlMaterials);
        for (MdlShaderCode const* code : {&linked, &alone}) {
            const std::string what = std::string(pass ? "pass on" : "pass off") +
                                     (code == &linked ? " (link unit)" : " (programs)");
            check(code->success, what + ": material code");
            if (!code->success) continue;
            GpuSceneData applied = data;
            ApplyMdlShaderCode(applied, *code);
            int ordinary = 0, dispersive = 0, others = 0;
            for (size_t i = 0; i < data.materials.size(); ++i) {
                if (data.materials[i].info.x != kMaterialMdl) continue;
                Material const& material = *data.mdlMaterials.at(data.materials[i].info.y);
                GpuMaterial const& record = applied.materials[i];
                const std::string name = what + ", material " + std::to_string(i);
                const float ior = std::bit_cast<float>(record.textures2.y);
                const float strength = std::bit_cast<float>(record.textures2.z);
                const bool smooth = (record.info.w & kMaterialSmoothLobes) != 0u;
                check(smooth == (pass && material.smoothLobes()), name + ": smooth lobes");
                if (!smooth) {
                    // The shaders read them only with the flag: as the scene left them.
                    check(record.textures2.y == data.materials[i].textures2.y &&
                              record.textures2.z == data.materials[i].textures2.z,
                          name + ": an IOR without smooth lobes");
                    ++others;
                    continue;
                }
                check(((record.info.w & kMaterialDispersive) != 0u) == (strength != 0.0f), name + ": dispersive");
                ++(strength != 0.0f ? dispersive : ordinary);
                // 0: no wavelength, then the paths' range in nanometres.
                for (int nm = 0; nm <= 700; nm = nm ? nm + 10 : 400) {
                    const float l = float(nm) / 1000.0f;
                    const float card = dispersedIor(ior, strength, l);
                    const float cpu =
                        dispersedIor(material.smoothRefractionIor(), material.smoothRefractionDispersion(), l);
                    const std::optional<float> own = InteriorIor(material, l);
                    check(card == cpu, name + ": another IOR than the CPU's at " + std::to_string(nm) + " nm");
                    check(own && std::abs(card - *own) <= 1e-5f * *own,
                          name + ": another IOR than the material's code at " + std::to_string(nm) + " nm");
                }
            }
            std::cout << what << ": " << ordinary << " ordinary, " << dispersive << " dispersive, " << others
                      << " other materials\n";
            if (pass)
                check(ordinary > 0 && dispersive > 0 && others > 0, what + ": the scene has each kind of material");
        }
    }
    if (failures) return 1;
    std::cout << "caustic material records: ok\n";
    return 0;
}
