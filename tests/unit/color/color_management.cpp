// Colour management (src/color, docs/color_management.md).
//
// Without arguments: the working-space matrices and luminance weights, the
// views, texture conversion (and its cache identity), light colours, and the
// MaterialX colour transforms the MDL generator emits for each working space.
//
// --check-patches IMAGE.exr WORKING_SPACE: a render of
// tests/hydra/fixtures/color_management.usda holds every tagged colour
// converted exactly once (expected values from constants, not from OCIO).
//
// --check-untagged IMAGE.exr WORKING_SPACE [POLICY]: a render of
// tests/hydra/fixtures/untagged_colors.usda holds every untagged colour read
// as the untagged colour policy POLICY (lin_rec709, the default, or working;
// src/color/untagged_color.h) reads it.
//
// --check-tags IMAGE.exr POLICY: an ACEScg render of
// tests/hydra/fixtures/untagged_tags.usda holds every tagged colour in its
// tag's space and every untagged one as the untagged colour policy POLICY
// reads it.
//
// --check-standard-tags IMAGE.exr: a linear Rec.709 render of
// tests/hydra/fixtures/standard_color_tags.usda holds colours tagged
// lin_rec2020, lin_p3d65, lin_ap0 (and their aliases) in linear Rec.709, and
// the colour with an unknown tag as written.
//
// --check-standard-matrices: the matrices the loader adds for lin_rec2020 and
// lin_ap0 (standard_color_spaces.h) equal the config's (OCIO), within 1e-6.
//
// --check-light-tags IMAGE.exr: an ACEScg render of
// tests/hydra/fixtures/light_color_tags.usda holds every UsdLux colour and
// light texture in the space its tag names.
//
// --check-view IMAGE.exr IMAGE.png WORKING_SPACE DISPLAY VIEW: the 8-bit
// output is the linear output through the view, applied once.
//
// Diagnostics for comparing renders made in different working spaces:
// --encode IN.exr OUT.png WORKING_SPACE DISPLAY VIEW (the CLI's 8-bit output)
// --to-rec709 IN.exr OUT.exr WORKING_SPACE (linear Rec.709 primaries)
//
// Hydra output space (docs/color_management.md, "Output space"):
// --check-host-srgb LINEAR_REC709.exr HOST.png: an image a stock Hydra host in
// sRGB mode shows (prism_hydra_render --host-srgb) is the linear Rec.709
// render through the sRGB curve, within the noise floor.
// --check-output-matrix WORKING.exr OUTPUT.exr WORKING_SPACE: the delegate's
// default output is its working-space output times the working space's
// matrix to linear Rec.709.
// --check-exr-space IMAGE.exr SPACE: the file's oiio:ColorSpace tag is SPACE
// (the CLI's --output-space writes the output space's name).
// --check-scale BASE.exr SCALED.exr FACTOR: the mean of SCALED is FACTOR times
// the mean of BASE (renders of one scene and seed; --exposure STOPS scales by 2^STOPS).
// --side-by-side OUT.png IN.png... (one row)

#include "color/color_management.h"
#include "scene/scene_lights.h"
#include "renderer/material_settings.h"
#include "renderer/renderer_context.h"
#include "material/materialx/mdl_generator.h"
#include "material/materialx/standard_color_spaces.h"
#include "texture/texture.h"

#include <MaterialXFormat/XmlIo.h>
#include <OpenImageIO/imagebuf.h>
#include <OpenImageIO/imagebufalgo.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void Check(bool ok, std::string const& what)
{
    if (!ok) {
        std::printf("FAIL: %s\n", what.c_str());
        ++failures;
    }
}

bool Near(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance * std::max(1.0f, std::abs(b)); }
bool Near(Float3 a, Float3 b, float tolerance)
{
    return Near(a.x(), b.x(), tolerance) && Near(a.y(), b.y(), tolerance) && Near(a.z(), b.z(), tolerance);
}
std::string Text(Float3 c)
{
    char buffer[96];
    std::snprintf(buffer, sizeof(buffer), "(%.6f, %.6f, %.6f)", c.x(), c.y(), c.z());
    return buffer;
}

// Linear Rec.709 to ACEScg (Bradford adaptation D65 to the ACES white), the
// matrix of the ACES studio config.
constexpr prism::color::Matrix3 kRec709ToAcescg{
    0.6130974f, 0.3395231f, 0.0473795f,
    0.0701937f, 0.9163539f, 0.0134524f,
    0.0206156f, 0.1095698f, 0.8698151f};

float SrgbDecode(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }
Float3 SrgbDecode(Float3 c) { return Float3(SrgbDecode(c.x()), SrgbDecode(c.y()), SrgbDecode(c.z())); }

prism::color::Options Legacy()
{
    return {"", "lin_rec709", "Gamma 2.2 Rec.709 - Display", "Un-tone-mapped"};
}

void TestMatrices()
{
    auto aces = prism::color::ColorManagement::Create({"", "acescg", "", ""});
    Check(aces->workingSpace() == "ACEScg", "acescg working space, got " + aces->workingSpace());
    // The default working space is linear Rec.709 (include/prism/defaults.h).
    auto byDefault = prism::color::ColorManagement::Create({});
    Check(byDefault->rec709() && byDefault->workingSpace() == "Linear Rec.709 (sRGB)",
          "default working space is linear Rec.709, got " + byDefault->workingSpace());
    Check(aces->materialXSpace() == "acescg", "ACEScg's MaterialX name");
    Check(aces->display() == "sRGB - Display", "default display: " + aces->display());
    // The built-in config with no view requested: Un-tone-mapped; a view asked for wins.
    Check(aces->view() == "Un-tone-mapped", "default view: " + aces->view());
    auto aces2 = prism::color::ColorManagement::Create({"", "acescg", "", "ACES 2.0 - SDR 100 nits (Rec.709)"});
    Check(aces2->view() == "ACES 2.0 - SDR 100 nits (Rec.709)", "an explicit view wins: " + aces2->view());
    // The same default for a display other than the default one.
    auto gamma = prism::color::ColorManagement::Create({"", "acescg", "Gamma 2.2 Rec.709 - Display", ""});
    Check(gamma->view() == "Un-tone-mapped", "default view of another display: " + gamma->view());
    Check(!aces->rec709(), "ACEScg converts");
    auto const& m = aces->fromRec709();
    for (int i = 0; i < 9; ++i)
        Check(Near(m[i], kRec709ToAcescg[i], 2e-5f), "Rec.709 to ACEScg matrix entry " + std::to_string(i));
    for (int row = 0; row < 3; ++row)
        Check(Near(m[row * 3] + m[row * 3 + 1] + m[row * 3 + 2], 1.0f, 1e-5f), "white stays white");
    const Float3 probe(0.3f, 0.6f, 0.9f);
    Check(Near(prism::color::Apply(aces->toRec709(), aces->FromRec709(probe)), probe, 1e-5f), "inverse matrix");
    // The same colour has the same luminance in either space.
    for (Float3 c : {Float3(1, 0, 0), Float3(0, 1, 0), Float3(0, 0, 1), Float3(0.2f, 0.5f, 0.8f)}) {
        const float y709 = 0.2126f * c.x() + 0.7152f * c.y() + 0.0722f * c.z();
        Check(Near(aces->Luminance(aces->FromRec709(c)), y709, 1e-5f), "luminance of " + Text(c));
    }
    auto const& w = aces->luminanceWeights();
    Check(Near(w[0] + w[1] + w[2], 1.0f, 1e-5f), "ACEScg luminance weights sum to 1");
    Check(Near(w[0], 0.2676f, 1e-3f) && Near(w[1], 0.6744f, 1e-3f) && Near(w[2], 0.0580f, 2e-3f),
          "ACEScg luminance weights " + Text(Float3(w[0], w[1], w[2])));

    auto legacy = prism::color::ColorManagement::Create(Legacy());
    Check(legacy->rec709() && legacy->workingSpace() == "Linear Rec.709 (sRGB)", "lin_rec709 working space");
    Check(legacy->luminanceWeights() == prism::color::kRec709Luminance, "Rec.709 keeps its exact luminance weights");
    Check(legacy->materialXSpace() == "lin_rec709", "Rec.709's MaterialX name");
    const Float3 c(0.123f, 4.5f, -0.25f);
    const Float3 same = legacy->FromRec709(c);
    Check(same.x() == c.x() && same.y() == c.y() && same.z() == c.z(), "Rec.709 colours are unchanged");

    Check(aces->Resolve("acescg") == "ACEScg" && aces->Resolve("lin_rec709") == "Linear Rec.709 (sRGB)" &&
              aces->Resolve("srgb_texture") == "sRGB Encoded Rec.709 (sRGB)" && aces->Resolve("bogus").empty(),
          "colour space names resolve");
    Check(!aces->NeedsConversion("raw") && !aces->NeedsConversion("acescg") && !aces->NeedsConversion("") &&
              aces->NeedsConversion("lin_rec709") && aces->NeedsConversion("srgb_texture"),
          "which spaces convert into ACEScg");
    Check(!legacy->NeedsConversion("lin_rec709") && legacy->NeedsConversion("srgb_texture"),
          "which spaces convert into Rec.709");

    bool threw = false;
    try { prism::color::ColorManagement::Create({"", "srgb_texture", "", ""}); } catch (std::exception const&) { threw = true; }
    Check(threw, "a non-linear working space is refused");
    // An unknown view or display falls back to the config's default (with a
    // message on standard error).
    auto unknownView = prism::color::ColorManagement::Create({"", "", "", "No such view"});
    Check(unknownView->view() == aces->view() && unknownView->display() == aces->display(),
          "an unknown view becomes the display's default: " + unknownView->view());
    auto unknownDisplay = prism::color::ColorManagement::Create({"", "", "No such display", "No such view"});
    Check(unknownDisplay->view() == aces->view() && unknownDisplay->display() == aces->display(),
          "an unknown display and view become the defaults: " + unknownDisplay->display());
}

// UsdRenderSettings.renderingColorSpace: the working space below
// --working-space / prism:color:workingSpace.
void TestRenderingColorSpace()
{
    using prism::color::RenderingColorSpaceWorkingSpace;
    std::string warning;
    Check(RenderingColorSpaceWorkingSpace("lin_rec709_scene", "", &warning) == "Linear Rec.709 (sRGB)" &&
              warning.empty(), "lin_rec709_scene is linear Rec.709");
    Check(RenderingColorSpaceWorkingSpace("lin_ap1_scene", "") == "ACEScg", "lin_ap1_scene is ACEScg");
    for (const char* bypass : {"data", "raw", "identity"})
        Check(RenderingColorSpaceWorkingSpace(bypass, "") == "Linear Rec.709 (sRGB)",
              std::string(bypass) + " takes linear Rec.709 (no source transforms)");
    Check(RenderingColorSpaceWorkingSpace("unknown", "", &warning).empty() && warning.empty() &&
              RenderingColorSpaceWorkingSpace("", "").empty(), "unknown and empty take the default");
    for (const char* refused : {"srgb_rec709_scene", "no_such_space"}) {
        Check(RenderingColorSpaceWorkingSpace(refused, "", &warning).empty() && !warning.empty(),
              std::string(refused) + " takes the default with a warning");
    }

    prism::color::Options options;
    options.renderingColorSpace = "lin_rec709_scene";
    auto rendering = prism::color::ColorManagement::Create(options);
    Check(rendering->rec709() && rendering->workingSpace() == "Linear Rec.709 (sRGB)",
          "renderingColorSpace sets the working space: " + rendering->workingSpace());
    options.workingSpace = "acescg";
    Check(prism::color::ColorManagement::Create(options)->workingSpace() == "ACEScg",
          "workingSpace takes precedence over renderingColorSpace");
    options = {};
    options.renderingColorSpace = "srgb_rec709_scene";
    Check(prism::color::ColorManagement::Create(options)->rec709(),
          "a non-linear renderingColorSpace keeps the default working space");
    options.renderingColorSpace = "data";
    Check(prism::color::ColorManagement::Create(options)->rec709(), "data renders in linear Rec.709");
}

// Output spaces, fallbacks and odd configs (the Hydra delegate's).
void TestOutputAndFallbacks(std::filesystem::path const& directory)
{
    using prism::color::ColorManagement;
    auto aces = ColorManagement::Create({"", "acescg", "", ""});
    prism::color::Matrix3 m{};
    std::string name, error;
    Check(aces->OutputMatrix("lin_rec709", &m, &name, &error) && m == aces->toRec709() &&
              name == "Linear Rec.709 (sRGB)", "output lin_rec709 is the toRec709 matrix");
    Check(aces->OutputMatrix("lin_rec709_scene", &m, &name, &error) && m == aces->toRec709(),
          "USD's lin_rec709_scene");
    Check(aces->OutputMatrix("data", &m, &name, &error) && m == aces->toRec709(), "data is linear Rec.709");
    Check(aces->OutputMatrix("acescg", &m, &name, &error) && m == prism::color::kIdentity && name == "ACEScg",
          "the working space is the identity");
    Check(aces->OutputMatrix("lin_p3d65_scene", &m, &name, &error) && m != prism::color::kIdentity,
          "another linear space: " + name + " " + error);
    Check(!aces->OutputMatrix("srgb_texture", &m, &name, &error) && !error.empty(), "a non-linear output is refused");
    Check(!aces->OutputMatrix("bogus", &m, &name, &error), "an unknown output is refused");

    // Without a view processor an unknown view is only recorded.
    auto noView = ColorManagement::Create({"", "", "No such display", "No such view"}, false);
    Check(noView->view() == "No such view" && noView->rec709(), "no view: recorded only");

    std::filesystem::create_directories(directory);
    std::vector<std::string> warnings;
    auto warn = [&](std::string const& message) { warnings.push_back(message); };
    // A missing config: the built-in one, same working space.
    prism::color::Options missing{(directory / "missing.ocio").string(), "lin_rec709", "", ""};
    auto fallback = ColorManagement::CreateOrFallback(missing, false, warn);
    Check(warnings.size() == 1 && fallback->rec709() && !fallback->passThrough() && fallback->requested() == missing,
          "a missing config falls back to the built-in one with the same working space");
    // A config without linear Rec.709 under any name.
    const auto noRec709 = directory / "no_rec709.ocio";
    std::ofstream(noRec709) <<
        "ocio_profile_version: 2\n\nname: prism-test-no-rec709\nroles:\n  default: ACEScg\n"
        "  scene_linear: ACEScg\n  data: Raw\n\ndisplays:\n  Display:\n    - !<View> {name: Raw, colorspace: Raw}\n\n"
        "colorspaces:\n  - !<ColorSpace>\n    name: ACEScg\n    encoding: scene-linear\n    isdata: false\n"
        "  - !<ColorSpace>\n    name: Raw\n    encoding: data\n    isdata: true\n";
    bool threw = false;
    try { ColorManagement::Create({noRec709.string(), "", "", ""}); } catch (std::exception const&) { threw = true; }
    Check(threw, "Create refuses a config without linear Rec.709");
    warnings.clear();
    fallback = ColorManagement::CreateOrFallback({noRec709.string(), "", "", ""}, false, warn);
    Check(warnings.size() == 1 && fallback->rec709() && fallback->config() == prism::color::kDefaultConfig,
          "a config without linear Rec.709 falls back to the built-in config");
    // Linear Rec.709 under another name (an ACES 1.x style config).
    const auto aliased = directory / "aliased_rec709.ocio";
    std::ofstream(aliased) <<
        "ocio_profile_version: 2\n\nname: prism-test-aliased\nroles:\n  default: ACEScg\n"
        "  scene_linear: ACEScg\n  data: Raw\n\ndisplays:\n  Display:\n    - !<View> {name: Raw, colorspace: Raw}\n\n"
        "colorspaces:\n  - !<ColorSpace>\n    name: ACEScg\n    encoding: scene-linear\n    isdata: false\n"
        "  - !<ColorSpace>\n    name: Utility - Linear - sRGB\n    encoding: scene-linear\n    isdata: false\n"
        "    from_scene_reference: !<MatrixTransform> {matrix: [1.70505, -0.62179, -0.08326, 0, -0.13026, 1.1408, "
        "-0.01055, 0, -0.024, -0.12897, 1.15297, 0, 0, 0, 0, 1]}\n"
        "  - !<ColorSpace>\n    name: Raw\n    encoding: data\n    isdata: true\n";
    auto odd = ColorManagement::Create({aliased.string(), "ACEScg", "", ""});
    Check(odd->rec709Space() == "Utility - Linear - sRGB" && !odd->rec709() &&
              odd->Resolve("lin_rec709") == "Utility - Linear - sRGB" && odd->NeedsConversion("lin_rec709"),
          "linear Rec.709 found by its alias: " + odd->rec709Space());
    Check(Near(odd->toRec709()[0], 1.70505f, 1e-4f), "the alias's matrix");
    float rgb[] = {0.5f, 0.2f, 0.1f};
    odd->ToWorkingSpace("lin_rec709", rgb, 1, 3);
    Check(rgb[0] != 0.5f, "lin_rec709 converts through the alias");
    // Nothing usable at all: the defaults' failure is reported too.
    auto pass = ColorManagement::PassThrough({});
    float same[] = {0.25f, -1.0f, 4.0f};
    pass->ToWorkingSpace("lin_rec709", same, 1, 3);
    Check(pass->passThrough() && pass->rec709() && !pass->NeedsConversion("lin_rec709") && !pass->NeedsConversion("raw") &&
              same[0] == 0.25f && same[1] == -1.0f && pass->Resolve("anything") == "anything" &&
              pass->OutputMatrix("lin_rec709", &m, &name, &error) && m == prism::color::kIdentity &&
              !pass->OutputMatrix("acescg", &m, &name, &error),
          "pass-through leaves linear Rec.709 and data alone");
    // sRGB and its aliases still decode (analytically, no config); the
    // gamma 2.2 Rec.709 aliases too; other primaries cannot (used unconverted).
    for (const char* space : {"srgb_texture", "sRGB - Texture", "Utility - sRGB - Texture", "srgb_tx", "srgb_rec709_scene"}) {
        float srgb[] = {0.5f, 0.2f, 0.1f, 1.0f, 0.04f, -0.5f};
        pass->ToWorkingSpace(space, srgb, 2, 3);
        const Float3 expected = SrgbDecode(Float3(0.5f, 0.2f, 0.1f));
        Check(pass->NeedsConversion(space) && Near(Float3(srgb[0], srgb[1], srgb[2]), expected, 1e-5f) &&
                  Near(srgb[3], 1.0f, 1e-6f) && Near(srgb[4], 0.04f / 12.92f, 1e-5f) && srgb[5] < 0.0f,
              std::string("pass-through decodes sRGB as ") + space + ": " + Text(Float3(srgb[0], srgb[1], srgb[2])));
    }
    float gamma[] = {0.5f, 0.2f, 0.1f};
    pass->ToWorkingSpace("g22_rec709", gamma, 1, 3);
    Check(Near(gamma[0], std::pow(0.5f, 2.2f), 1e-5f), "pass-through decodes gamma 2.2 Rec.709");
    float alpha[] = {0.5f, 0.2f, 0.1f, 0.7f};
    pass->ToWorkingSpace("srgb_texture", alpha, 1, 4);
    Check(alpha[3] == 0.7f, "pass-through keeps the alpha channel");
    float acescg[] = {0.5f, 0.2f, 0.1f};
    pass->ToWorkingSpace("ACEScg", acescg, 1, 3);
    Check(!pass->NeedsConversion("ACEScg") && acescg[0] == 0.5f && acescg[1] == 0.2f && acescg[2] == 0.1f,
          "pass-through cannot convert other primaries and leaves them as they are");
}

// USD's colour space names in configs that have only the older names of the
// same spaces, both, or neither.
void TestOlderSpaceNames(std::filesystem::path const& directory)
{
    using prism::color::ColorManagement;
    using prism::color::ColorToWorkingSpace;
    std::filesystem::create_directories(directory);
    auto write = [&](std::string const& name, std::string const& spaces) {
        const auto path = directory / (name + ".ocio");
        std::ofstream(path) <<
            "ocio_profile_version: 2\n\nname: prism-test-" + name + "\nroles:\n  default: Rec709\n"
            "  scene_linear: Rec709\n  data: Raw\n\ndisplays:\n  Display:\n    - !<View> {name: Raw, colorspace: Raw}\n\n"
            "colorspaces:\n  - !<ColorSpace>\n    name: Rec709\n    aliases: [lin_rec709]\n"
            "    encoding: scene-linear\n    isdata: false\n"
            "  - !<ColorSpace>\n    name: Raw\n    encoding: data\n    isdata: true\n" + spaces;
        return ColorManagement::Create({path.string(), "lin_rec709", "", ""});
    };
    // A linear space `scale` times the reference, so each space is told from the others.
    auto space = [](std::string const& name, std::string const& aliases, std::string const& scale) {
        return "  - !<ColorSpace>\n    name: " + name + "\n    aliases: [" + aliases + "]\n    encoding: scene-linear\n"
               "    isdata: false\n    to_scene_reference: !<MatrixTransform> {matrix: [" + scale + ", 0, 0, 0, 0, " +
               scale + ", 0, 0, 0, 0, " + scale + ", 0, 0, 0, 0, 1]}\n";
    };
    const Float3 c(0.5f, 0.25f, 0.125f);

    auto older = write("older", space("Ap1", "lin_ap1", "2") + space("Texture", "srgb_tx", "4"));
    Check(older->Resolve("lin_ap1_scene") == "Ap1" && older->Resolve("LIN_AP1_SCENE") == "Ap1" &&
              older->Resolve("srgb_rec709_scene") == "Texture" && older->Resolve("lin_rec709_scene") == "Rec709",
          "USD names resolve through the config's older names");
    Check(Near(ColorToWorkingSpace(*older, c, "lin_ap1_scene"), Float3(1.0f, 0.5f, 0.25f), 1e-6f) &&
              Near(ColorToWorkingSpace(*older, c, "srgb_rec709_scene"), Float3(2.0f, 1.0f, 0.5f), 1e-6f),
          "and convert from that space");
    Check(older->Resolve("lin_ap0_scene").empty() && older->Resolve("lin_adobergb_scene").empty(),
          "a name whose older name the config lacks, or that has none, stays unknown");
    prism::color::Matrix3 m{};
    std::string name, error;
    Check(older->OutputMatrix("lin_ap1_scene", &m, &name, &error) && name == "Ap1", "as an output space: " + error);
    Check(ColorManagement::Create({(directory / "older.ocio").string(), "lin_ap1_scene", "", ""})->workingSpace() == "Ap1",
          "as the working space");
    Check(prism::color::RenderingColorSpaceWorkingSpace("lin_ap1_scene", (directory / "older.ocio").string()) == "Ap1",
          "as the rendering colour space");

    auto both = write("both", space("Ap1", "lin_ap1", "2") + space("Interop", "lin_ap1_scene", "3"));
    Check(both->Resolve("lin_ap1_scene") == "Interop" && both->Resolve("lin_ap1") == "Ap1",
          "a name the config has is never replaced");

    auto neither = write("neither", "");
    std::ostringstream log;
    std::streambuf* previous = std::cerr.rdbuf(log.rdbuf());
    std::string read;
    for (int i = 0; i < 3; ++i)
        read = prism::color::TaggedOrUntaggedColorSpace(neither.get(), "lin_ap1_scene",
                                                        prism::color::UntaggedColorInput::LightColor,
                                                        prism::color::kDefaultUntaggedColorPolicy);
    for (const char* token : {"identity", "unknown"})
        prism::color::TaggedOrUntaggedColorSpace(neither.get(), token, prism::color::UntaggedColorInput::LightColor,
                                                 prism::color::kDefaultUntaggedColorPolicy);
    std::cerr.rdbuf(previous);
    const std::string text = log.str();
    const size_t first = text.find("'lin_ap1_scene'");
    Check(neither->Resolve("lin_ap1_scene").empty() && read == "lin_rec709", "an unknown tag reads as untagged");
    Check(first != std::string::npos && text.find("'lin_ap1_scene'", first + 1) == std::string::npos,
          "with one warning naming it: " + text);
    Check(text.find("'identity'") == std::string::npos && text.find("'unknown'") == std::string::npos,
          "USD's tokens for no colour space give no warning: " + text);
}

// kDefaultConfig on an OpenColorIO without studio-config-latest (2.2), the
// built-in studio config choice, and a view or display the config lacks.
void TestDefaultConfigFallback(std::filesystem::path const& directory)
{
    using prism::color::ColorManagement;
    using prism::color::SelectBuiltinStudioConfig;
    Check(SelectBuiltinStudioConfig({"cg-config-v0.1.0_aces-v1.3_ocio-v2.1", "studio-config-v1.0.0_aces-v1.3_ocio-v2.1"}) ==
              "studio-config-v1.0.0_aces-v1.3_ocio-v2.1", "OpenColorIO 2.2's list: its studio config");
    Check(SelectBuiltinStudioConfig({"studio-config-v1.0.0_aces-v1.3_ocio-v2.1", "studio-config-latest",
                                     "cg-config-v4.0.0_aces-v2.0_ocio-v2.5", "studio-config-v4.0.0_aces-v2.0_ocio-v2.5",
                                     "studio-config-v2.1.0_aces-v1.3_ocio-v2.3", "studio-config-v10.0.0_aces-v2.1_ocio-v2.6",
                                     "studio-config-v5.0.0_aces-v2.1_ocio-v2.6"}) ==
              "studio-config-v10.0.0_aces-v2.1_ocio-v2.6", "the newest studio config wins (numerically), not latest or cg");
    Check(SelectBuiltinStudioConfig({"cg-config-v4.0.0_aces-v2.0_ocio-v2.5", "studio-config-latest"}).empty() &&
              SelectBuiltinStudioConfig({}).empty(), "no versioned studio config: none");
    Check(SelectBuiltinStudioConfig({"studio-config-v4.0.0_aces-v2.0_ocio-v2.5", "studio-config-v4.0.0_aces-v2.1_ocio-v2.5"}) ==
              "studio-config-v4.0.0_aces-v2.1_ocio-v2.5", "the config version, then ACES, then OpenColorIO");

    std::vector<std::string> warnings;
    auto warn = [&](std::string const& message) { warnings.push_back(message); };
    std::vector<std::string> infos;
    auto info = [&](std::string const& message) { infos.push_back(message); };
    prism::color::SetDefaultConfigUnavailableForTesting(true);
    auto fallback = ColorManagement::CreateOrFallback({}, true, warn, info);
    prism::color::SetDefaultConfigUnavailableForTesting(false);
    const auto names = prism::color::BuiltinConfigNames();
    const std::string chosen = SelectBuiltinStudioConfig(names);
    Check(!chosen.empty() && !fallback->passThrough() && fallback->config() == "ocio://" + chosen &&
              fallback->rec709() && fallback->Resolve("lin_rec709") == fallback->rec709Space() &&
              !fallback->view().empty() && !fallback->display().empty() && warnings.empty() && infos.size() == 1,
          "an unavailable default config loads the newest built-in studio config, with an info line and no warning: " +
              fallback->config() + (infos.empty() ? "" : " / " + infos[0]));
    // A renderer reports it through its caller's callback as well.
    infos.clear();
    prism::RendererContext renderer{prism::RendererOptions::FromEnvironment()};
    prism::color::SetDefaultConfigUnavailableForTesting(true);
    renderer.setColorOrFallback({}, false, warn, info);
    prism::color::SetDefaultConfigUnavailableForTesting(false);
    Check(infos.size() == 1 && warnings.empty(), "a renderer's config fallback reaches the caller's info callback");

    // A view (or display) the config lacks: the config's default, noted.
    std::filesystem::create_directories(directory);
    const auto simple = directory / "simple_views.ocio";
    std::ofstream(simple) <<
        "ocio_profile_version: 2\n\nname: prism-test-simple\nroles:\n  default: ACEScg\n"
        "  scene_linear: ACEScg\n  data: Raw\n\ndisplays:\n  Display:\n    - !<View> {name: Standard, colorspace: sRGB}\n"
        "    - !<View> {name: Raw, colorspace: Raw}\n\n"
        "colorspaces:\n  - !<ColorSpace>\n    name: ACEScg\n    encoding: scene-linear\n    isdata: false\n"
        "  - !<ColorSpace>\n    name: Linear Rec.709 (sRGB)\n    aliases: [lin_rec709]\n    encoding: scene-linear\n    isdata: false\n"
        "    from_scene_reference: !<MatrixTransform> {matrix: [1.70505, -0.62179, -0.08326, 0, -0.13026, 1.1408, "
        "-0.01055, 0, -0.024, -0.12897, 1.15297, 0, 0, 0, 0, 1]}\n"
        "  - !<ColorSpace>\n    name: sRGB\n    encoding: sdr-video\n    isdata: false\n"
        "    from_scene_reference: !<ExponentWithLinearTransform> {gamma: 2.4, offset: 0.055, direction: inverse}\n"
        "  - !<ColorSpace>\n    name: Raw\n    encoding: data\n    isdata: true\n";
    warnings.clear();
    auto olderConfig = ColorManagement::CreateOrFallback(
        {simple.string(), "", "", "ACES 2.0 - SDR 100 nits (Rec.709)"}, true, warn);
    Check(olderConfig->config() == simple.string() && olderConfig->view() == "Standard" && olderConfig->display() == "Display" &&
              warnings.size() == 1 && warnings[0].find("ACES 2.0") != std::string::npos,
          "the ACES 2.0 view is missing: the config's default view, with a warning: " + olderConfig->view());
    warnings.clear();
    auto olderDisplay = ColorManagement::CreateOrFallback(
        {simple.string(), "", "sRGB - Display", "ACES 2.0 - SDR 100 nits (Rec.709)"}, true, warn);
    Check(olderDisplay->display() == "Display" && olderDisplay->view() == "Standard" && warnings.size() == 2,
          "a missing display and view: the defaults, two warnings");
    warnings.clear();
    auto kept = ColorManagement::CreateOrFallback({simple.string(), "", "Display", "Raw"}, true, warn);
    Check(kept->view() == "Raw" && warnings.empty(), "a view the config has is kept, silently");
    // A config of the user's own keeps its default view even when it has Un-tone-mapped.
    const auto own = directory / "own_default_view.ocio";
    std::ofstream(own) <<
        "ocio_profile_version: 2\n\nname: prism-test-own\nroles:\n  default: ACEScg\n"
        "  scene_linear: ACEScg\n  data: Raw\n\ndisplays:\n  Display:\n    - !<View> {name: Standard, colorspace: sRGB}\n"
        "    - !<View> {name: Un-tone-mapped, colorspace: Raw}\n\n"
        "colorspaces:\n  - !<ColorSpace>\n    name: ACEScg\n    encoding: scene-linear\n    isdata: false\n"
        "  - !<ColorSpace>\n    name: Linear Rec.709 (sRGB)\n    aliases: [lin_rec709]\n    encoding: scene-linear\n    isdata: false\n"
        "    from_scene_reference: !<MatrixTransform> {matrix: [1.70505, -0.62179, -0.08326, 0, -0.13026, 1.1408, "
        "-0.01055, 0, -0.024, -0.12897, 1.15297, 0, 0, 0, 0, 1]}\n"
        "  - !<ColorSpace>\n    name: sRGB\n    encoding: sdr-video\n    isdata: false\n"
        "    from_scene_reference: !<ExponentWithLinearTransform> {gamma: 2.4, offset: 0.055, direction: inverse}\n"
        "  - !<ColorSpace>\n    name: Raw\n    encoding: data\n    isdata: true\n";
    warnings.clear();
    auto ownDefault = ColorManagement::CreateOrFallback({own.string(), "", "", ""}, true, warn);
    Check(ownDefault->view() == "Standard" && warnings.empty(),
          "a config of the user's own keeps its default view: " + ownDefault->view());
}

void TestViews()
{
    auto legacy = prism::color::ColorManagement::Create(Legacy());
    float pixels[] = {-0.5f, 0.0f, 0.0031f, 0.18f, 0.5f, 0.999f, 1.0f, 3.0f, 0.04f};
    float expected[9];
    for (int i = 0; i < 9; ++i) expected[i] = std::pow(std::clamp(pixels[i], 0.0f, 1.0f), 1.0f / 2.2f);
    legacy->ApplyView(pixels, 3, 3);
    for (int i = 0; i < 9; ++i)
        Check(Near(pixels[i], expected[i], 2e-6f), "gamma 2.2 view of value " + std::to_string(i) +
              ": " + std::to_string(pixels[i]) + " vs " + std::to_string(expected[i]));

    auto aces = prism::color::ColorManagement::Create({"", "acescg", "", "ACES 2.0 - SDR 100 nits (Rec.709)"});
    float grey[] = {0.0f, 0.0f, 0.0f, 0.18f, 0.18f, 0.18f, 1.0f, 1.0f, 1.0f, 100.0f, 100.0f, 100.0f};
    aces->ApplyView(grey, 4, 3);
    Check(grey[0] == 0.0f, "ACES view of black");
    Check(Near(grey[3], 0.3492f, 2e-3f), "ACES 2.0 SDR view of 18% grey: " + std::to_string(grey[3]));
    Check(grey[3] < grey[6] && grey[6] < grey[9] && grey[9] <= 1.0f, "ACES view is monotonic and bounded");
    Check(grey[6] < 0.8f, "the ACES view tone maps (1.0 is not white): " + std::to_string(grey[6]));
}

void TestConversions()
{
    auto aces = prism::color::ColorManagement::Create({"", "acescg", "", ""});
    float rgb[] = {0.5f, 0.2f, 0.1f};
    aces->ToWorkingSpace("srgb_texture", rgb, 1, 3);
    const Float3 expected = prism::color::Apply(kRec709ToAcescg, SrgbDecode(Float3(0.5f, 0.2f, 0.1f)));
    Check(Near(Float3(rgb[0], rgb[1], rgb[2]), expected, 2e-4f), "sRGB texture to ACEScg " + Text(Float3(rgb[0], rgb[1], rgb[2])));

    // Light colours (both loaders build lights with MakeSceneLight).
    prism::LightParameters params;
    params.shape = prism::LightShape::Distant;
    params.color = Color3(1.0f, 0.0f, 0.0f);
    const auto light = prism::MakeSceneLight(params, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, *aces);
    Check(Near(light.radiance, Float3(kRec709ToAcescg[0], kRec709ToAcescg[3], kRec709ToAcescg[6]), 1e-5f),
          "light colour converts from Rec.709: " + Text(light.radiance));
    const auto legacyLight = prism::MakeSceneLight(params, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1},
                                                   *prism::color::ColorManagement::Create(Legacy()));
    Check(legacyLight.radiance.x() == 1.0f && legacyLight.radiance.y() == 0.0f, "Rec.709 light colour unchanged");
}

bool Same(Float3 a, Float3 b) { return a.x() == b.x() && a.y() == b.y() && a.z() == b.z(); }

// Untagged colours (color/untagged_color.h), as each reader converts them,
// to the bit. By default material and display colours are linear Rec.709
// through FromRec709 (the matrix of every other Rec.709 colour); under the
// "working" policy they stay as authored. UsdLux colours and light textures
// are linear Rec.709 under both. The working policy adds nothing to the
// material cache keys (they are those from before the policy existed); the
// default adds its name.
void TestUntaggedColors()
{
    using prism::color::UntaggedColorInput;
    using prism::color::UntaggedColorPolicy;
    using prism::color::UntaggedToWorkingSpace;
    const auto working = UntaggedColorPolicy::MaterialsInWorkingSpace;
    const Float3 c(0.5f, 0.2f, 0.1f);
    for (auto const& options : {prism::color::Options{"", "acescg", "", ""}, Legacy()}) {
        auto color = prism::color::ColorManagement::Create(options);
        const std::string space = color->workingSpace();
        for (auto input : {UntaggedColorInput::MaterialColor, UntaggedColorInput::MaterialImage,
                           UntaggedColorInput::DisplayColor}) {
            Check(prism::color::UntaggedColorSpaceName(input) == prism::color::kLightColorSpace,
                  "untagged material input space in " + space);
            Check(Same(UntaggedToWorkingSpace(*color, c, input), color->FromRec709(c)),
                  "untagged material colour through FromRec709 in " + space);
            Check(prism::color::UntaggedColorSpaceName(input, working).empty(),
                  "working policy: untagged material input space in " + space);
            Check(Same(UntaggedToWorkingSpace(*color, c, input, working), c),
                  "working policy: untagged material colour as authored in " + space);
            Check(Same(UntaggedToWorkingSpace(color.get(), c, input, working), c),
                  "working policy: untagged display colour as authored in " + space);
        }
        Check(Same(UntaggedToWorkingSpace(nullptr, c, UntaggedColorInput::DisplayColor, working), c),
              "working policy: untagged display colour needs no colour management");

        // Tags, as the display colour readers take them: linear Rec.709
        // under any of its names through FromRec709, the working space and
        // data as authored, a name the config lacks as authored; the
        // matrix of a conversion is the conversion.
        using prism::color::ColorToWorkingSpace;
        using prism::color::ColorToWorkingSpaceMatrix;
        for (const char* rec709 : {"lin_rec709", "lin_rec709_scene"}) {
            Check(Same(ColorToWorkingSpace(*color, c, rec709), color->FromRec709(c)),
                  std::string(rec709) + " through FromRec709 in " + space);
            Check(Same(prism::color::Apply(ColorToWorkingSpaceMatrix(*color, rec709), c),
                       color->rec709() ? c : color->FromRec709(c)),
                  std::string(rec709) + " matrix in " + space);
        }
        Check(Same(ColorToWorkingSpace(*color, c, color->workingSpace()), c), "the working space as authored");
        Check(ColorToWorkingSpaceMatrix(*color, color->workingSpace()) == prism::color::kIdentity,
              "the working space's matrix is the identity");
        Check(Same(ColorToWorkingSpace(*color, c, "raw"), c), "raw as authored in " + space);
        Check(Same(ColorToWorkingSpace(*color, c, "not_a_colour_space"), c), "an unknown space as authored");
        const Float3 aces = ColorToWorkingSpace(*color, c, "lin_ap1_scene");
        Check(Near(prism::color::Apply(ColorToWorkingSpaceMatrix(*color, "lin_ap1_scene"), c), aces, 1e-6f),
              "the ACEScg matrix is its conversion in " + space);
        Check(prism::color::TaggedOrUntaggedColorSpace(color.get(), "lin_ap1_scene", UntaggedColorInput::DisplayColor,
                                                       working) == "lin_ap1_scene" &&
                  prism::color::TaggedOrUntaggedColorSpace(color.get(), "bogus", UntaggedColorInput::DisplayColor,
                                                           prism::color::kDefaultUntaggedColorPolicy) == "lin_rec709" &&
                  prism::color::TaggedOrUntaggedColorSpace(color.get(), "", UntaggedColorInput::DisplayColor, working)
                      .empty(),
              "a known tag wins over the policy, an unknown one does not");
        Check(prism::color::UntaggedColorSpaceName(UntaggedColorInput::LightColor) == prism::color::kLightColorSpace &&
              prism::color::UntaggedColorSpaceName(UntaggedColorInput::LightTexture) == prism::color::kLightColorSpace,
              "UsdLux colours and textures are linear Rec.709");
        Check(Same(UntaggedToWorkingSpace(*color, c, UntaggedColorInput::LightColor), color->FromRec709(c)),
              "untagged light colour through FromRec709 in " + space);

        // A light and its shaping tint, as both loaders build them.
        prism::LightParameters params;
        params.shape = prism::LightShape::Sphere;
        params.color = c;
        params.intensity = 3.0f;
        params.shaping.active = true;
        params.shaping.focusTint = Color3(0.1f, 0.6f, 0.3f);
        const auto light = prism::MakeSceneLight(params, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, *color);
        Check(Same(light.radiance, color->FromRec709(c) * 3.0f), "light radiance in " + space + ": " + Text(light.radiance));
        Check(Same(light.shaping.focusTint, color->FromRec709(params.shaping.focusTint)), "focus tint in " + space);

        // Tagged colours: the tag's space for the colour and the tint, never
        // the untagged one.
        params.colorSpace = "lin_ap1_scene";
        params.shaping.focusTintColorSpace = "srgb_rec709_scene";
        const auto tagged = prism::MakeSceneLight(params, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, *color);
        Check(Same(tagged.radiance, ColorToWorkingSpace(*color, c, "lin_ap1_scene") * 3.0f),
              "tagged light radiance in " + space + ": " + Text(tagged.radiance));
        Check(Same(tagged.shaping.focusTint, ColorToWorkingSpace(*color, params.shaping.focusTint, "srgb_rec709_scene")),
              "tagged focus tint in " + space);

        prism::MaterialSettings settings;
        settings.color = color;
        Check(settings.Identity() == color->identity() + "|untagged=lin_rec709",
              "the default untagged policy keys apart in " + space);
        settings.untaggedColors = working;
        Check(settings.Identity() == color->identity(), "the working policy keeps the earlier keys in " + space);
    }
    Check(prism::color::kDefaultUntaggedColorPolicy == UntaggedColorPolicy::LinearRec709,
          "untagged material colours are linear Rec.709 by default");
}

void TestTextures(std::filesystem::path const& directory)
{
    std::filesystem::create_directories(directory);
    const auto file = directory / "color_management_patch.ppm";
    {
        std::ofstream out(file);
        out << "P3\n2 2\n255\n128 51 26 128 51 26\n128 51 26 128 51 26\n";
    }
    const Float3 texel(128.0f / 255.0f, 51.0f / 255.0f, 26.0f / 255.0f);
    auto sample = [](ImageTexture<Color3> const& texture) { return texture.sample(0.5f, 0.5f, Float3(0.0f)); };

    auto aces = prism::color::ColorManagement::Create({"", "acescg", "", ""});
    ImageTexture<Color3> raw(file);
    ImageTexture<Color3> converted(file, "srgb_texture", aces);
    ImageTexture<Color3> data(file, "raw", aces);
    Check(Near(sample(raw), texel, 1e-5f), "an untagged texture is not converted: " + Text(sample(raw)));
    Check(Near(sample(data), texel, 1e-5f), "a Raw texture is not converted");
    const Float3 expected = prism::color::Apply(kRec709ToAcescg, SrgbDecode(texel));
    Check(Near(sample(converted), expected, 2e-4f), "an sRGB texture converts into ACEScg once: " +
          Text(sample(converted)) + " expected " + Text(expected));
    Check(raw.resource->preparedPath() != converted.resource->preparedPath(), "converted textures cache apart");

    const auto legacyColor = prism::color::ColorManagement::Create(Legacy());
    ImageTexture<Color3> legacy(file, "srgb_texture", legacyColor);
    Check(Near(sample(legacy), SrgbDecode(texel), 2e-4f), "an sRGB texture decodes into Rec.709: " + Text(sample(legacy)));
    Check(legacy.resource->preparedPath() != converted.resource->preparedPath(),
          "the working space is part of the texture cache key");
    ImageTexture<Color3> legacyRaw(file, "lin_rec709", legacyColor);
    Check(legacyRaw.resource->preparedPath() == raw.resource->preparedPath(),
          "a texture already in the working space shares the unconverted entry");
    // Pass-through colour management (no config) still decodes an sRGB texture.
    ImageTexture<Color3> passSrgb(file, "srgb_texture", prism::color::ColorManagement::PassThrough({}));
    Check(Near(sample(passSrgb), SrgbDecode(texel), 2e-4f), "an sRGB texture decodes without a config: " + Text(sample(passSrgb)));
    Check(passSrgb.resource->preparedPath() != raw.resource->preparedPath(),
          "pass-through's decoded texture is cached apart from the raw one");
}

// The MaterialX spike: MaterialX 1.39's default colour management only has
// transforms into lin_rec709. The generator's added library must produce one
// transform into the working space per tagged value, and none for values
// already in it or untagged.
void TestMaterialX(std::string const& libraries)
{
    auto document = [&](std::string const& attribute) {
        auto doc = MaterialX::createDocument();
        MaterialX::readFromXmlString(doc,
            "<?xml version=\"1.0\"?><materialx version=\"1.39\">"
            "<standard_surface name=\"surface\" type=\"surfaceshader\">"
            "<input name=\"base\" type=\"float\" value=\"0\"/>"
            "<input name=\"emission\" type=\"float\" value=\"1\"/>"
            "<input name=\"emission_color\" type=\"color3\" value=\"0.5, 0.2, 0.1\"" + attribute + "/>"
            "</standard_surface>"
            "<surfacematerial name=\"Patch\" type=\"material\">"
            "<input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"surface\"/>"
            "</surfacematerial></materialx>");
        return doc;
    };
    std::shared_ptr<const prism::color::ColorManagement> color;
    auto generate = [&](std::string const& attribute) {
        auto generator = MDLGenerator::shared(libraries);
        auto doc = document(attribute);
        doc->importLibrary(generator->get_stdlib());
        auto generated = generator->generate(doc, "Patch", *color);
        Check(generated.success, "MDL generation: " + generated.error_message);
        return generated.mdl_source;
    };
    auto count = [](std::string const& text, std::string const& word) {
        size_t n = 0;
        for (size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + 1)) ++n;
        return n;
    };
    color = prism::color::ColorManagement::Create({"", "acescg", "", ""});
    const std::string srgb = generate(" colorspace=\"srgb_texture\"");
    Check(count(srgb, "srgb_texture_to_acescg") > 0, "ACEScg: an sRGB-tagged colour converts into ACEScg");
    const std::string acescg = generate(" colorspace=\"acescg\"");
    Check(count(acescg, "_to_acescg") == 0 && count(acescg, "_to_lin_rec709") == 0,
          "ACEScg: an ACEScg-tagged colour is not converted");
    const std::string untagged = generate("");
    Check(count(untagged, "_to_acescg") == 0 && count(untagged, "_to_lin_rec709") == 0,
          "ACEScg: an untagged colour is not converted");
    const std::string rec709 = generate(" colorspace=\"lin_rec709\"");
    Check(count(rec709, "lin_rec709_to_acescg") > 0, "ACEScg: a lin_rec709-tagged colour converts");

    color = prism::color::ColorManagement::Create(Legacy());
    const std::string legacy = generate(" colorspace=\"srgb_texture\"");
    Check(count(legacy, "srgb_texture_to_lin_rec709") > 0 && count(legacy, "acescg") == 0,
          "Rec.709: an sRGB-tagged colour converts into lin_rec709 only");
    const std::string legacyRec709 = generate(" colorspace=\"lin_rec709\"");
    Check(count(legacyRec709, "_to_lin_rec709") == 0, "Rec.709: a lin_rec709-tagged colour is not converted");
}

Float3 Pixel(OIIO::ImageBuf const& image, float x, float y)
{
    // Sample of the pixel at fractional image coordinates (0..1).
    const int px = std::clamp(int(x * image.spec().width), 0, image.spec().width - 1);
    const int py = std::clamp(int(y * image.spec().height), 0, image.spec().height - 1);
    float value[4]{};
    image.getpixel(px, py, value, 4);
    return Float3(value[0], value[1], value[2]);
}

// The pixel farthest from `expected` among those wholly inside a camera-
// visible rect light of the fixtures (2 x 2 units centred at fractional image
// coordinates x, y; the orthographic camera sees 10 x 5 units), one pixel in
// from its edges. A textured light must be flat over its whole area, not only
// at its centre.
Float3 WorstInLight(OIIO::ImageBuf const& image, float x, float y, Float3 expected)
{
    const int width = image.spec().width, height = image.spec().height;
    const float halfX = 0.1f * float(width), halfY = 0.2f * float(height);
    const int x0 = int(std::ceil(x * float(width) - halfX)) + 1, x1 = int(std::floor(x * float(width) + halfX)) - 2;
    const int y0 = int(std::ceil(y * float(height) - halfY)) + 1, y1 = int(std::floor(y * float(height) + halfY)) - 2;
    Float3 worst = expected;
    float worstError = -1.0f;
    for (int py = std::max(y0, 0); py <= std::min(y1, height - 1); ++py)
        for (int px = std::max(x0, 0); px <= std::min(x1, width - 1); ++px) {
            float value[4]{};
            image.getpixel(px, py, value, 4);
            const Float3 found(value[0], value[1], value[2]);
            float error = 0.0f;
            for (int c = 0; c < 3; ++c)
                error = std::max(error, std::abs(found[c] - expected[c]) / std::max(1.0f, std::abs(expected[c])));
            if (error > worstError) { worstError = error; worst = found; }
        }
    return worst;
}

int CheckPatches(std::string const& path, std::string const& workingSpace)
{
    OIIO::ImageBuf image(path);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::printf("FAIL: cannot read %s\n", path.c_str());
        return 1;
    }
    const bool aces = workingSpace == "acescg" || workingSpace == "ACEScg";
    auto toWorking = [&](Float3 c) { return aces ? prism::color::Apply(kRec709ToAcescg, c) : c; };
    const Float3 color(0.5f, 0.2f, 0.1f);
    const Float3 texel(128.0f / 255.0f, 51.0f / 255.0f, 26.0f / 255.0f);
    struct Patch { char const* name; float x; Float3 expected; };
    const Patch patches[] = {
        // Untagged: linear Rec.709 (the default untagged colour policy).
        {"untagged", 0.2f, toWorking(color)},
        {"lin_rec709", 0.4f, toWorking(color)},
        {"srgb_texture", 0.6f, toWorking(SrgbDecode(color))},
        {"srgb_texture image", 0.8f, toWorking(SrgbDecode(texel))},
        {"dome", 0.5f, toWorking(Float3(0.2f, 0.5f, 0.8f))},
    };
    for (auto const& patch : patches) {
        const Float3 found = Pixel(image, patch.x, std::string(patch.name) == "dome" ? 0.05f : 0.5f);
        std::printf("%s: %s expected %s\n", patch.name, Text(found).c_str(), Text(patch.expected).c_str());
        Check(Near(found, patch.expected, 2e-3f), std::string(patch.name) + " patch in " + path);
    }
    return failures ? 1 : 0;
}

// The mean of the 9x9 pixels around fractional image coordinates (0..1).
Float3 Region(OIIO::ImageBuf const& image, float x, float y)
{
    const int cx = int(x * image.spec().width), cy = int(y * image.spec().height);
    Float3 sum(0.0f);
    int count = 0;
    for (int py = std::max(cy - 4, 0); py <= std::min(cy + 4, image.spec().height - 1); ++py)
        for (int px = std::max(cx - 4, 0); px <= std::min(cx + 4, image.spec().width - 1); ++px) {
            float value[4]{};
            image.getpixel(px, py, value, 4);
            sum = sum + Float3(value[0], value[1], value[2]);
            ++count;
        }
    return sum / float(count);
}

// A render of tests/hydra/fixtures/untagged_colors.usda: every untagged
// colour as `policy` reads it (color/untagged_color.h): by default material
// colours, material images and display colours as linear Rec.709, under
// "working" as working-space values; UsdLux colours and light textures as
// linear Rec.709 under both. Expected values from constants, not from OCIO.
int CheckUntagged(std::string const& path, std::string const& workingSpace, std::string const& policy)
{
    OIIO::ImageBuf image(path);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::printf("FAIL: cannot read %s\n", path.c_str());
        return 1;
    }
    const bool aces = workingSpace == "acescg" || workingSpace == "ACEScg";
    auto toWorking = [&](Float3 c) { return aces ? prism::color::Apply(kRec709ToAcescg, c) : c; };
    if (policy != "lin_rec709" && policy != "working") {
        std::printf("FAIL: unknown untagged colour policy %s\n", policy.c_str());
        return 1;
    }
    auto material = [&](Float3 c) { return policy == "working" ? c : toWorking(c); };
    const Float3 color(0.5f, 0.2f, 0.1f);
    const Float3 texel(128.0f / 255.0f, 51.0f / 255.0f, 26.0f / 255.0f);
    const Float3 dome = toWorking(Float3(1.0f));
    // The diffuse patches are lit by the dome: their albedo times its radiance.
    // The camera sees the dome through the rect lights, which add to it.
    const Float3 albedo = material(color);
    const Float3 lit(albedo.x() * dome.x(), albedo.y() * dome.y(), albedo.z() * dome.z());
    struct Patch { char const* name; float x, y; Float3 expected; float tolerance; };
    const Patch patches[] = {
        {"UsdShade image", 0.125f, 0.25f, material(texel), 2e-3f},
        {"MaterialX document constant", 0.375f, 0.25f, material(color), 2e-3f},
        {"MaterialX document image", 0.625f, 0.25f, material(texel), 2e-3f},
        {"UsdPreviewSurface emissiveColor", 0.875f, 0.25f, material(color), 2e-3f},
        {"rect light colour", 0.125f, 0.75f, toWorking(color) + dome, 2e-3f},
        {"rect light texture", 0.375f, 0.75f, toWorking(texel) + dome, 2e-3f},
        {"constant displayColor", 0.625f, 0.75f, lit, 3e-2f},
        {"vertex displayColor", 0.875f, 0.75f, lit, 3e-2f},
        {"dome", 0.5f, 0.5f, dome, 2e-3f},
    };
    for (auto const& patch : patches) {
        // The dome, between the patches, is a single pixel; the light texture
        // is checked over the whole light.
        const std::string name = patch.name;
        const Float3 found = name == "dome" ? Pixel(image, patch.x, patch.y)
            : name == "rect light texture" ? WorstInLight(image, patch.x, patch.y, patch.expected)
                                           : Region(image, patch.x, patch.y);
        std::printf("%s: %s expected %s\n", patch.name, Text(found).c_str(), Text(patch.expected).c_str());
        Check(Near(found, patch.expected, patch.tolerance), std::string(patch.name) + " patch in " + path);
    }
    return failures ? 1 : 0;
}

int CheckScale(std::string const& basePath, std::string const& scaledPath, double factor)
{
    auto mean = [](std::string const& path, double* result) {
        OIIO::ImageBuf image(path);
        if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) return false;
        auto const stats = OIIO::ImageBufAlgo::computePixelStats(image);
        double sum = 0;
        for (int c = 0; c < std::min(3, image.nchannels()); ++c) sum += stats.avg[c];
        *result = sum / std::min(3, image.nchannels());
        return true;
    };
    double base = 0, scaled = 0;
    if (!mean(basePath, &base) || !mean(scaledPath, &scaled) || base <= 0) {
        std::printf("FAIL: cannot read the means of %s and %s\n", basePath.c_str(), scaledPath.c_str());
        return 1;
    }
    const double ratio = scaled / base;
    if (std::fabs(ratio / factor - 1.0) > 2e-3) {
        std::printf("FAIL: the mean is %g times the base, expected %g\n", ratio, factor);
        return 1;
    }
    std::printf("scale: ok (%g)\n", ratio);
    return 0;
}

int CheckExrSpace(std::string const& path, std::string const& space)
{
    OIIO::ImageBuf image(path);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::printf("FAIL: cannot read %s\n", path.c_str());
        return 1;
    }
    const std::string tag = image.spec().get_string_attribute("oiio:ColorSpace");
    auto lower = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return text;
    };
    if (lower(tag) != lower(space)) {
        std::printf("FAIL: %s is tagged '%s', expected '%s'\n", path.c_str(), tag.c_str(), space.c_str());
        return 1;
    }
    std::printf("exr space: ok (%s)\n", tag.c_str());
    return 0;
}

// A render of tests/hydra/fixtures/untagged_tags.usda in ACEScg (see its
// header): tags win (colorSpace metadata, then UsdColorSpaceAPI on the prim
// or an ancestor, UsdUVTexture's sourceColorSpace), untagged colours follow
// `policy`. Expected values from constants, not from OCIO.
int CheckTags(std::string const& path, std::string const& policy)
{
    OIIO::ImageBuf image(path);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::printf("FAIL: cannot read %s\n", path.c_str());
        return 1;
    }
    if (policy != "lin_rec709" && policy != "working") {
        std::printf("FAIL: unknown untagged colour policy %s\n", policy.c_str());
        return 1;
    }
    const bool rec709 = policy == "lin_rec709";
    auto toWorking = [](Float3 c) { return prism::color::Apply(kRec709ToAcescg, c); };
    const Float3 color(0.5f, 0.2f, 0.1f);
    const Float3 texel(128.0f / 255.0f, 51.0f / 255.0f, 26.0f / 255.0f);
    const Float3 texel16(32768.0f / 65535.0f, 13107.0f / 65535.0f, 6554.0f / 65535.0f);
    const Float3 untagged = rec709 ? toWorking(color) : color;
    const Float3 srgb = toWorking(SrgbDecode(texel));
    const Float3 dome = toWorking(Float3(1.0f));
    auto lit = [&](Float3 albedo) { return Float3(albedo.x() * dome.x(), albedo.y() * dome.y(), albedo.z() * dome.z()); };
    struct Patch { char const* name; int column, row; Float3 expected; float tolerance; };
    const Patch patches[] = {
        {"A1 MaterialX untagged", 0, 0, untagged, 2e-3f},
        {"A2 MaterialX lin_rec709", 1, 0, toWorking(color), 2e-3f},
        {"A3 MaterialX acescg", 2, 0, color, 2e-3f},
        {"A4 MaterialX under ColorSpaceAPI lin_ap1_scene", 3, 0, color, 2e-3f},
        {"A5 MaterialX lin_rec709 under ColorSpaceAPI", 4, 0, toWorking(color), 2e-3f},
        {"B1 UsdPreviewSurface untagged", 0, 1, untagged, 2e-3f},
        {"B2 UsdPreviewSurface lin_rec709", 1, 1, toWorking(color), 2e-3f},
        {"B3 UsdPreviewSurface acescg", 2, 1, color, 2e-3f},
        {"B4 UsdPreviewSurface under ColorSpaceAPI", 3, 1, color, 2e-3f},
        {"B5 UsdPreviewSurface, ColorSpaceAPI on the shader", 4, 1, color, 2e-3f},
        {"C1 UsdUVTexture raw", 0, 2, texel, 2e-3f},
        {"C2 UsdUVTexture sRGB", 1, 2, srgb, 2e-3f},
        {"C3 UsdUVTexture auto (8-bit)", 2, 2, srgb, 2e-3f},
        {"C4 UsdUVTexture untagged (8-bit)", 3, 2, rec709 ? srgb : texel, 2e-3f},
        {"C5 UsdUVTexture untagged (16-bit)", 4, 2, texel16, 2e-3f},
        {"D1 constant displayColor untagged", 0, 3, lit(untagged), 3e-2f},
        {"D2 constant displayColor lin_ap1_scene", 1, 3, lit(color), 3e-2f},
        {"D3 constant displayColor under ColorSpaceAPI", 2, 3, lit(color), 3e-2f},
        {"D4 vertex displayColor untagged", 3, 3, lit(untagged), 3e-2f},
        {"D5 vertex displayColor under ColorSpaceAPI", 4, 3, lit(color), 3e-2f},
    };
    for (auto const& patch : patches) {
        const Float3 found = Region(image, 0.1f + 0.2f * float(patch.column), 0.125f + 0.25f * float(patch.row));
        std::printf("%s: %s expected %s\n", patch.name, Text(found).c_str(), Text(patch.expected).c_str());
        Check(Near(found, patch.expected, patch.tolerance), std::string(patch.name) + " patch in " + path);
    }
    return failures ? 1 : 0;
}

// A render of tests/hydra/fixtures/standard_color_tags.usda in linear Rec.709
// (see its header). Expected values from published matrices (Rec.2020 and
// Display P3 with the D65 white point, AP0 Bradford-adapted from D60), not from
// the renderer's own tables.
int CheckStandardTags(std::string const& path)
{
    OIIO::ImageBuf image(path);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::printf("FAIL: cannot read %s\n", path.c_str());
        return 1;
    }
    const Float3 color(0.5f, 0.2f, 0.1f);
    const Float3 rec2020(0.7054323f, 0.1634701f, 0.0826817f);
    const Float3 p3(0.567482f, 0.1873823f, 0.0842789f);
    const Float3 ap0(0.995263f, 0.12668f, 0.07855f);
    struct Patch { char const* name; int column, row; Float3 expected; };
    const Patch patches[] = {
        {"A1 MaterialX lin_rec2020", 0, 0, rec2020},
        {"A2 MaterialX lin_p3d65", 1, 0, p3},
        {"A3 MaterialX lin_ap0", 2, 0, ap0},
        {"A4 MaterialX ACES2065-1", 3, 0, ap0},
        {"A5 MaterialX unknown tag", 4, 0, color},
        {"B1 UsdPreviewSurface lin_rec2020", 0, 1, rec2020},
        {"B2 UsdPreviewSurface lin_p3d65", 1, 1, p3},
        {"B3 UsdPreviewSurface lin_ap0", 2, 1, ap0},
        {"B4 UsdPreviewSurface lin_ap0_scene", 3, 1, ap0},
        {"B5 UsdPreviewSurface unknown tag", 4, 1, color},
    };
    for (auto const& patch : patches) {
        const Float3 found = Region(image, 0.1f + 0.2f * float(patch.column), 0.125f + 0.25f * float(patch.row));
        std::printf("%s: %s expected %s\n", patch.name, Text(found).c_str(), Text(patch.expected).c_str());
        Check(Near(found, patch.expected, 3e-3f), std::string(patch.name) + " patch in " + path);
    }
    return failures ? 1 : 0;
}

// The loader's own lin_rec2020 / lin_ap0 matrices against the config's.
int CheckStandardMatrices()
{
    auto color = prism::color::ColorManagement::Create({"", "lin_rec709", "", ""});
    struct Space { char const* ours; char const* config; };
    for (Space const& space : {Space{"lin_rec2020", "Linear Rec.2020"}, Space{"lin_ap0", "ACES2065-1"}}) {
        prism::color::Matrix3 fromRec709{};
        std::string name, error;
        if (!color->OutputMatrix(space.config, &fromRec709, &name, &error)) {
            std::printf("FAIL: %s: %s\n", space.config, error.c_str());
            ++failures;
            continue;
        }
        std::array<double, 9> ours{};
        Check(prism::materialx::StandardColorSpaceToRec709(space.ours, ours), std::string(space.ours) + " known");
        // Ours maps the space to Rec.709: applied to the config's inverse it is the identity.
        double worst = 0.0;
        for (int row = 0; row < 3; ++row)
            for (int col = 0; col < 3; ++col) {
                double product = 0.0;
                for (int k = 0; k < 3; ++k) product += ours[row * 3 + k] * double(fromRec709[k * 3 + col]);
                worst = std::max(worst, std::abs(product - (row == col ? 1.0 : 0.0)));
            }
        std::printf("%s (%s): worst deviation from the config's inverse %.3g\n", space.ours, name.c_str(), worst);
        Check(worst < 1e-6, std::string(space.ours) + " matrix equals the config's");
    }
    return failures ? 1 : 0;
}

// A render of tests/hydra/fixtures/light_color_tags.usda in ACEScg (see its
// header): UsdLux colours and light textures in the space their tag names
// (attribute metadata, UsdColorSpaceAPI on an ancestor), linear Rec.709 when
// untagged or tagged with a name the config lacks. Expected values from
// constants, not from OCIO.
int CheckLightTags(std::string const& path)
{
    OIIO::ImageBuf image(path);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::printf("FAIL: cannot read %s\n", path.c_str());
        return 1;
    }
    auto toWorking = [](Float3 c) { return prism::color::Apply(kRec709ToAcescg, c); };
    const Float3 color(0.5f, 0.2f, 0.1f);
    const Float3 texel(128.0f / 255.0f, 51.0f / 255.0f, 26.0f / 255.0f);
    // The dome: its srgb-tagged colour times its texture, read as ACEScg.
    const Float3 domeColor = toWorking(SrgbDecode(Float3(0.5f, 0.4f, 0.3f)));
    const Float3 dome(domeColor.x() * texel.x(), domeColor.y() * texel.y(), domeColor.z() * texel.z());
    enum class Read { Region, Light, Pixel };
    struct Patch { char const* name; float x, y; Float3 emitted; Read read; };
    // The rect lights add to the dome seen through them. A uniform texture
    // must be flat over the whole light: its worst pixel is checked.
    const Patch patches[] = {
        {"untagged colour", 0.125f, 0.25f, toWorking(color), Read::Region},
        {"colour tagged acescg", 0.375f, 0.25f, color, Read::Region},
        {"colour tagged srgb_rec709_scene", 0.625f, 0.25f, toWorking(SrgbDecode(color)), Read::Region},
        {"colour under UsdColorSpaceAPI lin_ap1_scene", 0.875f, 0.25f, color, Read::Region},
        {"colour tagged lin_rec709 under lin_ap1_scene", 0.125f, 0.75f, toWorking(color), Read::Region},
        {"texture tagged srgb_rec709_scene", 0.375f, 0.75f, toWorking(SrgbDecode(texel)), Read::Light},
        {"texture under UsdColorSpaceAPI lin_ap1_scene", 0.625f, 0.75f, texel, Read::Light},
        {"colour tagged with an unknown space", 0.875f, 0.75f, toWorking(color), Read::Region},
        {"dome", 0.5f, 0.5f, Float3(0.0f), Read::Pixel},
    };
    for (auto const& patch : patches) {
        const Float3 expected = patch.emitted + dome;
        const Float3 found = patch.read == Read::Pixel ? Pixel(image, patch.x, patch.y)
            : patch.read == Read::Light ? WorstInLight(image, patch.x, patch.y, expected)
                                        : Region(image, patch.x, patch.y);
        std::printf("%s: %s expected %s\n", patch.name, Text(found).c_str(), Text(expected).c_str());
        Check(Near(found, expected, 2e-3f), std::string(patch.name) + " patch in " + path);
    }
    return failures ? 1 : 0;
}

int CheckView(std::string const& linear, std::string const& encoded, prism::color::Options const& options)
{
    OIIO::ImageBuf exr(linear), png(encoded);
    if (!exr.read(0, 0, true, OIIO::TypeDesc::FLOAT) || !png.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::printf("FAIL: cannot read %s or %s\n", linear.c_str(), encoded.c_str());
        return 1;
    }
    auto color = prism::color::ColorManagement::Create(options);
    const int width = exr.spec().width, height = exr.spec().height;
    if (png.spec().width != width || png.spec().height != height) {
        std::printf("FAIL: image sizes differ\n");
        return 1;
    }
    std::vector<float> pixels(size_t(width) * height * 3), expected;
    exr.get_pixels(OIIO::ROI(0, width, 0, height, 0, 1, 0, 3), OIIO::TypeDesc::FLOAT, pixels.data());
    expected = pixels;
    color->ApplyView(expected.data(), size_t(width) * height, 3);
    std::vector<float> found(pixels.size());
    png.get_pixels(OIIO::ROI(0, width, 0, height, 0, 1, 0, 3), OIIO::TypeDesc::FLOAT, found.data());
    double worst = 0.0;
    size_t bad = 0;
    for (size_t i = 0; i < found.size(); ++i) {
        const double error = std::abs(found[i] - expected[i]);
        worst = std::max(worst, error);
        // Rounding is half a code value; 8-bit outputs are dithered by
        // default, which moves a value by up to one code value.
        if (error > 1.0 / 255.0 + 1e-4) ++bad;
    }
    std::printf("view %s / %s: largest difference %.6f, %zu values over one code value\n",
                color->display().c_str(), color->view().c_str(), worst, bad);
    Check(bad == 0, "the 8-bit output is the linear output through the view, once");
    return failures ? 1 : 0;
}

bool ReadRgb(std::string const& path, std::vector<float>& pixels, int& width, int& height)
{
    OIIO::ImageBuf image(path);
    if (!image.read(0, 0, true, OIIO::TypeDesc::FLOAT)) return false;
    width = image.spec().width;
    height = image.spec().height;
    pixels.assign(size_t(width) * height * 3, 0.0f);
    const int channels = std::min(3, image.spec().nchannels);
    return image.get_pixels(OIIO::ROI(0, width, 0, height, 0, 1, 0, channels), OIIO::TypeDesc::FLOAT,
                            pixels.data(), 3 * sizeof(float));
}

bool WriteRgb(std::string const& path, std::vector<float> const& pixels, int width, int height)
{
    OIIO::ImageBuf image(OIIO::ImageSpec(width, height, 3, OIIO::TypeDesc::FLOAT));
    image.set_pixels(OIIO::ROI(0, width, 0, height, 0, 1, 0, 3), OIIO::TypeDesc::FLOAT, pixels.data());
    return image.write(path);
}

int Encode(std::string const& in, std::string const& out, prism::color::Options const& options)
{
    std::vector<float> pixels;
    int width = 0, height = 0;
    if (!ReadRgb(in, pixels, width, height)) return 1;
    prism::color::ColorManagement::Create(options)->ApplyView(pixels.data(), size_t(width) * height, 3);
    return WriteRgb(out, pixels, width, height) ? 0 : 1;
}

int ToRec709(std::string const& in, std::string const& out, std::string const& workingSpace)
{
    std::vector<float> pixels;
    int width = 0, height = 0;
    if (!ReadRgb(in, pixels, width, height)) return 1;
    auto color = prism::color::ColorManagement::Create({"", workingSpace, "", ""});
    for (size_t p = 0; p < size_t(width) * height; ++p) {
        const Float3 c = prism::color::Apply(color->toRec709(), Float3(pixels[3 * p], pixels[3 * p + 1], pixels[3 * p + 2]));
        for (int i = 0; i < 3; ++i) pixels[3 * p + i] = c[i];
    }
    return WriteRgb(out, pixels, width, height) ? 0 : 1;
}

int CheckHostSrgb(std::string const& linear, std::string const& host)
{
    std::vector<float> reference, shown;
    int width = 0, height = 0, w2 = 0, h2 = 0;
    if (!ReadRgb(linear, reference, width, height) || !ReadRgb(host, shown, w2, h2) || width != w2 || height != h2) {
        std::printf("FAIL: cannot read %s and %s at one size\n", linear.c_str(), host.c_str());
        return 1;
    }
    auto encode = [](float v) {
        v = std::clamp(v, 0.0f, 1.0f);
        return v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
    };
    double sum = 0.0, worst = 0.0;
    size_t over = 0;
    for (size_t i = 0; i < reference.size(); ++i) {
        const double error = std::abs(std::round(encode(reference[i]) * 255.0f) / 255.0 - shown[i]);
        sum += error;
        worst = std::max(worst, error);
        if (error > 2.5 / 255.0) ++over;
    }
    const double mean = sum / double(reference.size());
    std::printf("host sRGB vs linear Rec.709: mean difference %.3f, largest %.3f code values, %zu of %zu over 2\n",
                mean * 255.0, worst * 255.0, over, reference.size());
    Check(mean * 255.0 <= 0.5 && over <= reference.size() / 200,
          "a stock sRGB host shows the linear Rec.709 render");
    return failures ? 1 : 0;
}

int CheckOutputMatrix(std::string const& working, std::string const& output, std::string const& workingSpace)
{
    std::vector<float> a, b;
    int width = 0, height = 0, w2 = 0, h2 = 0;
    if (!ReadRgb(working, a, width, height) || !ReadRgb(output, b, w2, h2) || width != w2 || height != h2) {
        std::printf("FAIL: cannot read %s and %s at one size\n", working.c_str(), output.c_str());
        return 1;
    }
    auto color = prism::color::ColorManagement::Create({"", workingSpace, "", ""});
    double worst = 0.0, changed = 0.0;
    for (size_t p = 0; p < size_t(width) * height; ++p) {
        const Float3 in(a[3 * p], a[3 * p + 1], a[3 * p + 2]);
        const Float3 expected = prism::color::Apply(color->toRec709(), in);
        const double scale = std::max({1e-3, double(std::abs(in[0])), double(std::abs(in[1])), double(std::abs(in[2]))});
        for (int i = 0; i < 3; ++i) {
            // EXR halves: a few half ulps of the pixel's largest component.
            const double error = std::abs(b[3 * p + i] - expected[i]) / scale;
            worst = std::max(worst, error);
            changed = std::max(changed, double(std::abs(b[3 * p + i] - in[i])));
        }
    }
    std::printf("output vs working space x toRec709: largest relative difference %.6f (largest change %.4f)\n",
                worst, changed);
    Check(worst <= 2e-3, "the default output is the working-space output times the matrix");
    Check(color->rec709() || changed > 1e-3, "the output was converted");
    return failures ? 1 : 0;
}

int SideBySide(std::string const& out, std::vector<std::string> const& inputs)
{
    std::vector<OIIO::ImageBuf> images;
    int width = 0, height = 0;
    for (auto const& input : inputs) {
        images.emplace_back(input);
        if (!images.back().read(0, 0, true, OIIO::TypeDesc::FLOAT)) return 1;
        width += images.back().spec().width + (images.size() > 1 ? 8 : 0);
        height = std::max(height, images.back().spec().height);
    }
    OIIO::ImageBuf row(OIIO::ImageSpec(width, height, 3, OIIO::TypeDesc::FLOAT));
    OIIO::ImageBufAlgo::fill(row, {0.5f, 0.5f, 0.5f});
    int x = 0;
    for (auto const& image : images) {
        OIIO::ImageBufAlgo::paste(row, x, 0, 0, 0, image, OIIO::ROI(), 3);
        x += image.spec().width + 8;
    }
    return row.write(out) ? 0 : 1;
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc == 4 && std::string(argv[1]) == "--check-patches") return CheckPatches(argv[2], argv[3]);
        if ((argc == 4 || argc == 5) && std::string(argv[1]) == "--check-untagged")
            return CheckUntagged(argv[2], argv[3], argc == 5 ? argv[4] : "lin_rec709");
        if (argc == 4 && std::string(argv[1]) == "--check-tags") return CheckTags(argv[2], argv[3]);
        if (argc == 4 && std::string(argv[1]) == "--check-exr-space") return CheckExrSpace(argv[2], argv[3]);
        if (argc == 5 && std::string(argv[1]) == "--check-scale") return CheckScale(argv[2], argv[3], std::atof(argv[4]));
        if (argc == 2 && std::string(argv[1]) == "--check-standard-matrices") return CheckStandardMatrices();
        if (argc == 3 && std::string(argv[1]) == "--check-standard-tags") return CheckStandardTags(argv[2]);
        if (argc == 3 && std::string(argv[1]) == "--check-light-tags") return CheckLightTags(argv[2]);
        if (argc == 7 && std::string(argv[1]) == "--check-view")
            return CheckView(argv[2], argv[3], {"", argv[4], argv[5], argv[6]});
        if (argc == 7 && std::string(argv[1]) == "--encode")
            return Encode(argv[2], argv[3], {"", argv[4], argv[5], argv[6]});
        if (argc == 5 && std::string(argv[1]) == "--to-rec709") return ToRec709(argv[2], argv[3], argv[4]);
        if (argc == 4 && std::string(argv[1]) == "--check-host-srgb") return CheckHostSrgb(argv[2], argv[3]);
        if (argc == 5 && std::string(argv[1]) == "--check-output-matrix")
            return CheckOutputMatrix(argv[2], argv[3], argv[4]);
        if (argc >= 4 && std::string(argv[1]) == "--side-by-side")
            return SideBySide(argv[2], std::vector<std::string>(argv + 3, argv + argc));
        TestMatrices();
        TestRenderingColorSpace();
        {
            const char* cache = std::getenv("PRISM_CACHE_DIR");
            TestOutputAndFallbacks(std::filesystem::path(cache && *cache ? cache : std::filesystem::temp_directory_path().string()) /
                                   "color_management_configs");
            TestOlderSpaceNames(std::filesystem::path(cache && *cache ? cache : std::filesystem::temp_directory_path().string()) /
                                "color_older_names");
            TestDefaultConfigFallback(std::filesystem::path(cache && *cache ? cache : std::filesystem::temp_directory_path().string()) /
                                      "color_default_config");
        }
        TestViews();
        TestConversions();
        TestUntaggedColors();
        const char* cache = std::getenv("PRISM_CACHE_DIR");
        TestTextures(std::filesystem::path(cache && *cache ? cache : std::filesystem::temp_directory_path().string()) /
                     "color_management_test");
        if (const char* libraries = std::getenv("PRISM_MATERIALX_LIBRARY_PATH"); libraries && *libraries)
            TestMaterialX(libraries);
        else
            std::printf("PRISM_MATERIALX_LIBRARY_PATH unset: MaterialX colour transforms not checked\n");
    } catch (std::exception const& error) {
        std::printf("FAIL: %s\n", error.what());
        return 1;
    }
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("Colour management checks passed\n");
    return 0;
}
