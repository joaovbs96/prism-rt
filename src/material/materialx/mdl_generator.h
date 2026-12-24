#pragma once

#include "core/internal_export.h"
#include <MaterialXCore/Document.h>
#include <MaterialXCore/Node.h>
#include "color/color_management.h"
#include "material/materialx/media_units.h"
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

struct GeneratedUniform {
    std::string name;
    std::string path;
    std::string type;
    MaterialX::ValuePtr value;
    // A texture parameter declared tex::gamma_srgb: its file is sRGB-encoded
    // and the texture service decodes it (MDLGenerator::predecodeSrgbImages).
    bool srgb = false;
};

struct GeneratedMDL {
    std::string module_name;
    std::string mdl_source;
    std::vector<std::string> texture_paths;
    // Generator-published mapping used only after the backend validates the
    // corresponding compiled parameter name and exact MDL type.
    std::vector<GeneratedUniform> uniforms;
    bool success;
    bool generationCacheHit = false;
    bool generationPersistentCacheHit = false;
    std::string error_message;
};

class PRISM_INTERNAL_API MDLGenerator {
public:
    // `color`, when given, prepares the generator for that colour management
    // (else the first generation does).
    explicit MDLGenerator(const std::string& mx_libraries_path,
                          prism::color::ColorManagement const* color = nullptr);
    ~MDLGenerator();

    // Process-wide generator for a libraries path, created on first use.
    // Loading the MaterialX standard library is by far the most expensive part
    // of construction, so materials should share one instance instead of
    // building their own. generate() is serialized internally.
    static std::shared_ptr<MDLGenerator> shared(const std::string& mx_libraries_path);
    // One generator per worker avoids serializing GenContext while retaining
    // standard-library reuse for all jobs executed by that worker. It is taken
    // from a process-wide idle pool and returned when the thread exits, so
    // short-lived batch threads do not each build one. A new one is prepared
    // for `color`.
    static std::shared_ptr<MDLGenerator> workerLocal(const std::string& mx_libraries_path,
                                                     prism::color::ColorManagement const* color = nullptr);
    // Fills the idle pool up to count generators (bounded), loading the
    // standard library first if needed; new ones are prepared for `color`.
    static void reserveWorkers(const std::string& mx_libraries_path, size_t count,
                               prism::color::ColorManagement const* color = nullptr);

    // Generates in `color`'s working space: tagged colours and textures
    // decode into it (the generator's colour transforms).
    // useGenerationCache: reuse generated templates from memory and disk
    // (MaterialOptions::generationCache).
    // `units`: in auto mode MaterialX's unit system converts every input
    // tagged with a distance unit to metres (kMediaTargetDistanceUnit, or the
    // unit its node definition names); in scene mode tags are ignored.
    GeneratedMDL generate(MaterialX::DocumentPtr doc,
                          const std::string& material_name,
                          prism::color::ColorManagement const& color,
                          bool useGenerationCache = true,
                          prism::materials::MediaUnits units = prism::materials::kDefaultMediaUnits);
    GeneratedMDL generate(MaterialX::OutputPtr output,
                          prism::color::ColorManagement const& color,
                          prism::materials::MediaUnits units = prism::materials::kDefaultMediaUnits);

    // Whether the linked MaterialX MDL generator drops the base of a layer
    // whose top is a mix of BSDFs (MaterialX 1.39.3; 1.39.5 distributes the
    // layer itself). Found once per libraries path by generating such a
    // layer (DocumentLoader::setDistributeLibraryLayers).
    static bool dropsLayerBaseUnderMix(const std::string& mx_libraries_path);
    // Whether the MaterialX MDL library under mx_mdl_path (libraries/mdl)
    // has the mx_dielectric_bsdf that reflects at grazing angles at IOR 1
    // (before 1.39.5). Read once per path
    // (DocumentLoader::setZeroUnitIorReflections).
    static bool reflectsAtUnitIor(const std::string& mx_mdl_path);

    // Moves the sRGB decode of colour image files from after the lookup to
    // before it. MaterialX converts a file's colour space on its node's
    // output, so mips and bilinear taps would average sRGB-encoded values.
    // Every unconnected filename input of a color3/color4 node, or of a
    // UsdUVTexture none of whose r, g, b outputs is read, whose colour space
    // is srgb_texture is retagged lin_rec709 (the generated
    // code keeps only the linear matrix into the working space) and marked;
    // generation declares the marked inputs' textures tex::gamma_srgb, which
    // the texture service decodes with the exact sRGB transfer before it
    // builds the mips. Run on the repaired document before generation and
    // before anything else reads its colour spaces. Returns the inputs
    // retagged.
    static size_t predecodeSrgbImages(const MaterialX::DocumentPtr& doc);
    // Before generation: predecodeSrgbImages, then the marked names
    // (cutout_textures.h) of the textures in `folders` whose alpha is the
    // cutout of `material`.
    static void prepareTextures(const MaterialX::DocumentPtr& doc, const std::string& material,
                                const std::vector<std::filesystem::path>& folders);
    // The attribute that marks a retagged input.
    static constexpr const char* kSrgbDecodeAttribute = "prism_predecoded";

    // Returns the stdlib document loaded by this generator.
    // Pass this to DocumentLoader so both share the same stdlib instance.
    MaterialX::DocumentPtr get_stdlib() const;
    // The node definitions of the colour transforms into the working space of
    // color (the standard library itself for lin_rec709).
    MaterialX::DocumentPtr colorTransformLibrary(prism::color::ColorManagement const& color) const;

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
