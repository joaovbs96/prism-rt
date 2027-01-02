// Texture coordinate sets a program reads (texcoord_sets.h: generated MDL
// modules, class keys) and the kernel feature that bounds the sets the GPU
// state fills (kernel_features.h). No GPU device is opened.
#include "device/gpu/kernel_features.h"
#include "material/program/texcoord_sets.h"

#include <iostream>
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
} // namespace

int main()
{
    using namespace prism::material;
    using namespace prism::device::gpu;

    // Generated MDL: MaterialX texcoord/tangent nodes and direct state calls.
    check(TextureSpacesOfMdl("float3 c = color(1.0);") == 1, "MDL without texture coordinates");
    check(TextureSpacesOfMdl("x = materialx::stdlib_1_9::mx_texcoord_vector2(mxp_index:0);") == 1, "MDL set 0");
    check(TextureSpacesOfMdl("a(mxp_index:0); b(mxp_index: 2 ); c(mxp_space:x, mxp_index:1)") == 3, "MDL sets 0..2");
    check(TextureSpacesOfMdl("float3 t = state::texture_tangent_u(1);") == 2, "MDL state call");
    // MaterialX's generator passes the index as a uniform parameter whose
    // default is the material's value.
    const char* parameters = "export material m(\n"
                             "    uniform int geomprop_UV0_index = 0,\n"
                             "    uniform int mtlxtexcoord1_index = 2 [[ anno::unused() ]],\n"
                             "    uniform int geomprop_Tworld_index = 0)\n"
                             "= let { float2 a = mx_texcoord_vector2(mxp_index:geomprop_UV0_index);\n"
                             "        float2 b = mx_texcoord_vector2(mxp_index:mtlxtexcoord1_index);\n"
                             "        float3 t = mx_tangent_vector3(mxp_space:s, mxp_index:geomprop_Tworld_index); }";
    check(TextureSpacesOfMdl(parameters) == 3, "MDL parameter defaults");
    check(TextureSpacesOfMdl("uniform int i = 0, x = mx_texcoord_vector2(mxp_index:i);") == 1,
          "MDL parameter set 0");
    check(TextureSpacesOfMdl("x = mx_texcoord_vector2(mxp_index:mxp_set);") == kMaxTextureSpaces,
          "MDL unresolved index");
    check(TextureSpacesOfMdl("int mxp_setter = 1; x = mx_texcoord_vector2(mxp_index:mxp_set);") ==
              kMaxTextureSpaces,
          "MDL parameter names match whole");
    check(TextureSpacesOfMdl("x = mx_texcoord_vector2(mxp_index:7);") == kMaxTextureSpaces, "MDL index clamped");

    // Class keys carry the count beyond one set.
    check(TextureSpacesClassSuffix(1).empty(), "no suffix for set 0");
    check(TextureSpacesOfClassKey("abc:2:x=int") == 1, "key without sets");
    check(TextureSpacesOfClassKey("abc:2:x=int" + TextureSpacesClassSuffix(3)) == 3, "key with three sets");

    // The kernel feature: a count in two bits; every bit set is every set.
    check(KernelTextureSpaces(kAllKernelFeatures) == 4u, "the full kernel fills every set");
    check(KernelFeatureDefines(kAllKernelFeatures).empty(), "the full kernel has no defines");
    for (uint32_t spaces = 1; spaces <= 4; ++spaces)
        check(KernelTextureSpaces(WithKernelTextureSpaces(kAllKernelFeatures, spaces)) == spaces,
              "round trip " + std::to_string(spaces));
    check(KernelTextureSpaces(WithKernelTextureSpaces(kAllKernelFeatures, 0)) == 1u, "clamped below");
    check(KernelTextureSpaces(WithKernelTextureSpaces(kAllKernelFeatures, 9)) == 4u, "clamped above");
    check(KernelFeatureDefines(WithKernelTextureSpaces(kAllKernelFeatures, 1)) ==
              "#define PRISM_FEATURE_TEXTURE_SPACES 1\n",
          "one set");
    check(KernelFeatureDefines(WithKernelTextureSpaces(kAllKernelFeatures & ~kFeatureSpheres, 2)) ==
              "#define PRISM_FEATURE_SPHERES 0\n#define PRISM_FEATURE_TEXTURE_SPACES 2\n",
          "two sets without spheres");
    check(AbsentKernelFeatures(WithKernelTextureSpaces(kAllKernelFeatures, 2)) == "texture_spaces>2",
          "the feature name");
    check(AbsentKernelFeatures(kAllKernelFeatures) == "none", "nothing absent");
    // The prediction fills one set; a scene's own features fill what its programs read.
    check(KernelTextureSpaces(PredictedKernelFeatures(std::nullopt, false, false, false)) == 1u,
          "the prediction");

    if (failures) return 1;
    std::cout << "texture spaces: ok\n";
    return 0;
}
