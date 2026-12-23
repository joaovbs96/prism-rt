#pragma once

// Colour management (docs/color_management.md). The renderer works in one
// scene-linear working space (linear Rec.709 by default) taken from an OpenColorIO
// config (the renderer's, by default $OCIO, else the built-in studio config;
// RendererOptions::FromEnvironment). Everything that enters the
// renderer converts into it once: MaterialX colour-space tags (the MDL
// generator's colour transforms), light colours and blackbody temperatures
// (authored as linear Rec.709), and textures prepared with a colour space.
// Linear outputs (EXR, Hydra AOVs, the API's images) are in the working space unless an output space is set; 8-bit outputs
// go through the configured display and view (with the built-in config and no view set,
// Un-tone-mapped on sRGB).

#include "color/untagged_color.h"
#include "core/internal_export.h"
#include "prism/defaults.h"
#include "core/math_types.h"
#include "prism/options.h"

#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace prism::color {

// Row-major 3x3 matrix applied to column vectors: out = M * in.
using Matrix3 = std::array<float, 9>;
inline constexpr Matrix3 kIdentity{1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
// Rec.709 / sRGB luminance (the weights the renderer used before colour management).
inline constexpr std::array<float, 3> kRec709Luminance{0.2126f, 0.7152f, 0.0722f};
inline constexpr const char *kDefaultConfig = "ocio://studio-config-latest";
inline constexpr const char *kDefaultWorkingSpace = prism::defaults::kWorkingSpace;

inline Float3 Apply(Matrix3 const &m, Float3 const &c)
{
    return Float3(m[0] * c.x() + m[1] * c.y() + m[2] * c.z(),
                  m[3] * c.x() + m[4] * c.y() + m[5] * c.z(),
                  m[6] * c.x() + m[7] * c.y() + m[8] * c.z());
}

// The public colour options (include/prism/options.h); an empty config is
// kDefaultConfig, an empty working space the renderingColorSpace's
// (RenderingColorSpaceWorkingSpace), else kDefaultWorkingSpace (linear Rec.709).
using Options = prism::ColorOptions;

class PRISM_INTERNAL_API ColorManagement {
public:
    // Throws std::runtime_error for an unreadable config, an unknown or
    // non-linear working space, a config without linear Rec.709 (looked up
    // by name and its usual aliases). kDefaultConfig where the linked
    // OpenColorIO lacks it loads its newest built-in studio config, and with
    // `view` a display or view the config lacks becomes its default; both
    // are reported to standard error. Without `view` no view processor is built: display() and
    // view() are the requested names and ApplyView only clamps (hosts that
    // apply their own view, the Hydra delegate).
    static std::shared_ptr<const ColorManagement> Create(Options const &options, bool view = true);
    // Never throws: Create(options, view), else with the built-in config
    // (kDefaultConfig) and the same working space, else the built-in config's
    // defaults, else PassThrough(options). Each failure goes to `warn`; the
    // fallback of kDefaultConfig to a versioned built-in config is not a
    // failure and goes to `info` (standard error when empty).
    // requested() is `options` whichever succeeded.
    static std::shared_ptr<const ColorManagement> CreateOrFallback(
        Options const &options, bool view, std::function<void(std::string const &)> const &warn,
        std::function<void(std::string const &)> const &info = {});
    // Linear Rec.709 working space without a config: nothing converts,
    // every colour space name resolves to itself, ApplyView only clamps.
    static std::shared_ptr<const ColorManagement> PassThrough(Options const &requested);
    bool passThrough() const noexcept;

    // The matrix from the working space to the scene-linear colour space
    // `space` (an OCIO name or alias, a renderingColorSpace token such as
    // lin_rec709_scene; data, raw and identity are linear Rec.709), with the
    // config's name of that space in *name. False, with a message in *error,
    // when the config has no such space or it is not scene-linear.
    bool OutputMatrix(std::string const &space, Matrix3 *matrix, std::string *name, std::string *error) const;
    // OutputMatrix for an output space setting: empty or "working" (any
    // case) is the working space itself (identity), as in every front end.
    bool ResolveOutputSpace(std::string const &space, Matrix3 *matrix, std::string *name, std::string *error) const;
    // The MaterialX name (acescg, lin_rec709, ...) of the scene-linear space
    // `space` (a name OutputMatrix resolved), or empty when MaterialX has none.
    std::string MaterialXSpaceOf(std::string const &space) const;
    // The config's name of linear Rec.709.
    std::string const &rec709Space() const noexcept;

    Options const &requested() const noexcept;
    std::string const &config() const noexcept;       // the config loaded (path or URI)
    std::string const &configName() const noexcept;   // its name
    std::string const &workingSpace() const noexcept; // canonical OCIO name
    // The working space's MaterialX colour-space name (acescg, lin_rec709,
    // ...), or "prism_working_<hash>" when MaterialX has none for it.
    std::string const &materialXSpace() const noexcept;
    std::string const &display() const noexcept;
    std::string const &view() const noexcept;
    // Config, working space and matrices: part of every cache key whose
    // contents depend on the working space.
    std::string const &identity() const noexcept;
    // The working space is linear Rec.709: nothing converts.
    bool rec709() const noexcept;
    Matrix3 const &fromRec709() const noexcept;
    Matrix3 const &toRec709() const noexcept;
    std::array<float, 3> const &luminanceWeights() const noexcept;

    Float3 FromRec709(Float3 const &c) const;
    float Luminance(Float3 const &c) const;

    // The config's name for `space` (OCIO names, aliases and the MaterialX
    // names its aliases cover), or empty when the config has none. A USD name
    // the config lacks (lin_ap1_scene) resolves through the same space's older
    // name (lin_ap1) when the config has that.
    std::string Resolve(std::string const &space) const;
    // Reports, once per name, a colour-space tag that Resolve does not know.
    void WarnUnknownTag(std::string const &tag) const;
    // Pixels in `space` differ from the working space: `space` resolves, is
    // not data (Raw) and is not the working space itself.
    bool NeedsConversion(std::string const &space) const;
    // Converts the first three of `channels` floats of `count` pixels from
    // `space` into the working space; other channels are kept. Throws for an
    // unknown space.
    void ToWorkingSpace(std::string const &space, float *pixels, size_t count, int channels) const;
    // Working space to the display/view encoding, clamped to [0, 1], for
    // 8-bit outputs. The first three of `channels` floats are converted.
    void ApplyView(float *pixels, size_t count, int channels) const;

    struct Impl;
    explicit ColorManagement(std::shared_ptr<Impl> impl);

private:
    std::shared_ptr<Impl> m_impl;
};

// There is no process-wide colour management: each renderer context owns one
// (renderer/renderer_context.h) and hands it to its loaders, materials,
// textures and scenes (SceneManager::colorManagement), which devices read.

// The newest built-in studio config of `names` (OpenColorIO's built-in config
// names, e.g. studio-config-v4.0.0_aces-v2.0_ocio-v2.5), or empty when there is
// none. kDefaultConfig falls back to it where an OpenColorIO has no
// studio-config-latest (2.2).
PRISM_INTERNAL_API std::string SelectBuiltinStudioConfig(std::vector<std::string> const &names);
// The names in the linked OpenColorIO's built-in config registry.
PRISM_INTERNAL_API std::vector<std::string> BuiltinConfigNames();
// Makes kDefaultConfig fail to load as on an OpenColorIO without it (tests).
PRISM_INTERNAL_API void SetDefaultConfigUnavailableForTesting(bool unavailable);

// The working space that a UsdRenderSettings.renderingColorSpace token asks
// for in the OpenColorIO config `config` (empty: the default config), as a
// name of that config; empty for the default working space.
// USD's names (GfColorSpaceNames: lin_rec709_scene, lin_ap1_scene, ...)
// resolve through the config's aliases. data, raw and identity ("no source
// colour transforms") take linear Rec.709, the space USD authors untagged
// colours and light colours in. unknown and an empty token take the default;
// so do names the config lacks and spaces that are not scene-linear, with a
// message in *warning.
PRISM_INTERNAL_API std::string RenderingColorSpaceWorkingSpace(std::string const &token, std::string const &config,
                                            std::string *warning = nullptr);

// Colour space names of the colour-space metadata authored on USD attributes
// (UsdColorSpaceAPI and ASWF interop names such as lin_rec709_scene) resolve
// through Resolve() as well; this is the default for authored light colours.
inline constexpr const char *kLightColorSpace = "lin_rec709";

// The colour space name an untagged `input` is read in under `policy`
// (untagged_color.h), as the string texture and environment descriptions
// take; empty: the working space.
inline std::string UntaggedColorSpaceName(UntaggedColorInput input,
                                          UntaggedColorPolicy policy = kDefaultUntaggedColorPolicy)
{
    return std::string(UntaggedColorSpace(input, policy));
}

// A colour read in `space` (a tag, or an untagged input's space), in
// `color`'s working space: as authored for an empty space, data (raw) or the
// working space itself; through FromRec709 for linear Rec.709 under any of
// its names (the matrix every other Rec.709 colour takes); else through
// OpenColorIO. A space the config lacks leaves the colour as authored.
inline Float3 ColorToWorkingSpace(ColorManagement const &color, Float3 const &c, std::string const &space)
{
    if (space.empty()) return c;
    if (space == kLightColorSpace) return color.FromRec709(c);
    const std::string resolved = color.Resolve(space);
    if (resolved.empty()) return c;
    if (resolved == color.rec709Space()) return color.FromRec709(c);
    if (!color.NeedsConversion(space)) return c;
    float pixel[3] = {c.x(), c.y(), c.z()};
    color.ToWorkingSpace(space, pixel, 1, 3);
    return Float3(pixel[0], pixel[1], pixel[2]);
}

// The matrix ColorToWorkingSpace applies, for colours converted per hit (a
// varying displayColor): kIdentity where it leaves colours as authored,
// fromRec709() for linear Rec.709, else the conversion of the unit colours
// (exact for a linear space; a non-linear one keeps only its primaries).
inline Matrix3 ColorToWorkingSpaceMatrix(ColorManagement const &color, std::string const &space)
{
    if (space.empty()) return kIdentity;
    const std::string resolved = space == kLightColorSpace ? color.rec709Space() : color.Resolve(space);
    if (resolved.empty()) return kIdentity;
    if (resolved == color.rec709Space()) return color.rec709() ? kIdentity : color.fromRec709();
    if (!color.NeedsConversion(space)) return kIdentity;
    Matrix3 m{};
    for (int column = 0; column < 3; ++column) {
        float pixel[3] = {column == 0 ? 1.0f : 0.0f, column == 1 ? 1.0f : 0.0f, column == 2 ? 1.0f : 0.0f};
        color.ToWorkingSpace(space, pixel, 1, 3);
        for (int row = 0; row < 3; ++row) m[size_t(row * 3 + column)] = pixel[row];
    }
    return m;
}

// The space a colour of `input` with colour-space tag `tag` (MaterialX or
// USD metadata; empty: none) is read in: the tag when `color` knows it, else
// the untagged space of `input` under `policy`, with a warning naming the tag.
inline std::string TaggedOrUntaggedColorSpace(ColorManagement const *color, std::string const &tag,
                                              UntaggedColorInput input, UntaggedColorPolicy policy)
{
    if (!tag.empty() && color) {
        if (!color->Resolve(tag).empty()) return tag;
        color->WarnUnknownTag(tag);
    }
    return UntaggedColorSpaceName(input, policy);
}

// An untagged colour of `input` in `color`'s working space under `policy`:
// as authored when the policy reads it in the working space, through
// FromRec709 when in linear Rec.709, else through OpenColorIO.
inline Float3 UntaggedToWorkingSpace(ColorManagement const &color, Float3 const &c, UntaggedColorInput input,
                                     UntaggedColorPolicy policy = kDefaultUntaggedColorPolicy)
{
    return ColorToWorkingSpace(color, c, UntaggedColorSpaceName(input, policy));
}

// As above, for readers whose colour management may be absent (null): an
// input the policy reads in the working space needs none; another throws
// std::invalid_argument without one.
inline Float3 UntaggedToWorkingSpace(ColorManagement const *color, Float3 const &c, UntaggedColorInput input,
                                     UntaggedColorPolicy policy = kDefaultUntaggedColorPolicy)
{
    if (UntaggedColorSpace(input, policy).empty()) return c;
    if (!color) throw std::invalid_argument("an untagged colour needs a colour management to convert");
    return UntaggedToWorkingSpace(*color, c, input, policy);
}

} // namespace prism::color
