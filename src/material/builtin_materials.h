#pragma once

#include "core/math_types.h"
#include "core/sampling.h"
#include "core/rng.h"
#include "core/ray.h"
#include "texture/texture.h"
#include "core/internal_export.h"
#include "material/program/texture_use.h"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace prism { class MaterialOutputs; }

struct BRDFSample {
    Float3 wi;
    Color3 color;
    Color3 emission;
    bool scattered;
    float pdf = 0.0f;
    bool delta = false;
    bool null_event = false;
    bool nee_compatible = false;
    bool transmitted = false;   // crossed the interface (enters or leaves the medium)
};

// The homogeneous medium behind a surface (MDL material_volume): per scene unit
// in scene media units, per metre in auto media units, where the integrator
// scales it by the metres per scene unit (SampleSettings::metersPerUnit).
struct SurfaceMedium {
    Color3 absorption = Color3(0.0f);
    Color3 scattering = Color3(0.0f);
    // The phase function (shaders/integrator/phase.h: makePhaseLobes): the
    // anisotropy of an anisotropic VDF, or the particle size of a fog VDF, of
    // up to two components, and their weights.
    float anisotropy = 0.0f;
    float secondValue = 0.0f;
    float weights[2] = {1.0f, 0.0f};
    unsigned phaseKind = 0; // kPhaseFog0, kPhaseFog1, kPhaseSecond
};

struct BRDFEvaluation {
    Color3 value = Color3(0.0f); // BSDF times abs(n.wi), in solid-angle measure
    float pdf = 0.0f;
    bool valid = false;
    Color3 diffuse = Color3(0.0f); // the diffuse lobes' part of value (the rest is glossy)
};

// Emission that is the same at every point and in every direction of a
// material (emissive triangles are then sampled as lights).
struct ConstantEmission {
    Color3 radiance = Color3(0.0f);
    bool twoSided = false;   // false: the front face only
};

class Material {
    public:
        struct PreparedShadingContext {
            alignas(16) std::byte storage[3072];
            const Material* owner = nullptr;
            bool valid = false;
            // Optional sample point for the BSDF sample of materials that
            // take one (MDL); otherwise they draw from the generator.
            bool hasXi = false;
            float xi[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            // The IOR on the far side of the interface from the material's own
            // (nested dielectrics; 1 outside every other object).
            float outsideIor = 1.0f;
            // evaluatePrepared reports the density MIS needs (MDL: the
            // generated pdf function's); false where only the value is used.
            bool misDensity = true;
        };
        static_assert(alignof(PreparedShadingContext) >= 16);
        Material() {}
        virtual ~Material() = default;

        // All materials need to define:
        // 1) How to sample the ray direction for the next bounce
        // 2) The color that the material contributes to the ray

        virtual BRDFSample sample(const RayHit& ray_hit, unsigned int &seed) {
            BRDFSample s;
            s.wi = sample_direction(ray_hit, seed);
            s.color = evaluate_color(ray_hit.p, ray_hit.n, -ray_hit.d, s.wi,
                ray_hit.u, ray_hit.v, seed, ray_hit.texture_footprint);
            s.emission = evaluate_emission(ray_hit);
            s.scattered = !s.wi.is_zero();
            return s;
        }

        virtual BRDFEvaluation evaluate(const RayHit&, const Float3&) { return {}; }
        virtual bool prepare(const RayHit&, PreparedShadingContext&) const { return false; }
        virtual BRDFSample samplePrepared(const RayHit& h,unsigned int& seed,
                                          PreparedShadingContext&) { return sample(h,seed); }
        virtual BRDFEvaluation evaluatePrepared(const RayHit& h,const Float3& wi,
                                                PreparedShadingContext&) {
            return evaluate(h,wi);
        }
        virtual bool supportsNee(const RayHit&) const { return false; }
        virtual float cutoutOpacity(const RayHit&) { return 1.0f; }
        virtual bool provenOpaque() const { return false; }
        // The BSDF only reflects: it is zero for directions below the geometric
        // surface (on the side away from the ray). Dome sampling folds those
        // directions above for such materials (prism:paths:domeFolding).
        virtual bool reflectionOnly() const { return false; }
        // The IOR depends on the wavelength (prism::kDispersionWavelengthName,
        // shaders/integrator/dispersion.h): a path that reaches it keeps one
        // wavelength, and that wavelength's channel weights, from then on.
        virtual bool dispersive() const { return false; }
        // A hair BSDF scatters at curve hits (RayHit::curve) instead of the surface's.
        virtual bool hairBsdf() const { return false; }
        // The BSDF may transmit (refract): back faces of single-sided geometry
        // with such a material are never culled (prism:geometry:honorDoubleSided).
        virtual bool transmissive() const { return false; }
        // A thin wall (thin-walled everywhere) whose transmission may go
        // straight through without refraction (smooth thin glass): shadow
        // rays cross it weighted by its sampled transmission, so it never
        // counts as provenOpaque.
        virtual bool thinTransmissive() const { return false; }
        // Smooth solid glass that manifold next-event estimation refracts
        // through (shaders/integrator/path_tracer.h, PRISM_FEATURE_MNEE): not
        // thin-walled, no medium, not dispersive, opaque cutout, every sampled
        // lobe sharp (transmissions along Snell's direction, reflections along
        // the mirror's) for one IOR everywhere. That IOR, or 0.
        virtual float smoothGlassIor() const { return 0.0f; }
        // Some sampled event of the BSDF may be smooth (the caustic pass,
        // shaders/integrator/caustic.h): a reflection along the mirror
        // direction or, with smoothRefractionIor, a transmission along
        // Snell's, within the caustic pass's tolerance. Only for materials
        // without a medium, not dispersive, with an opaque cutout and one
        // thin-walled flag everywhere. Whether one event is smooth is decided
        // per event from its directions; false keeps the material's paths
        // with the path tracer.
        virtual bool smoothLobes() const { return false; }
        // With smoothLobes: the IOR of the interior (not thin-walled, one IOR
        // everywhere) whose smooth transmissions follow Snell's law; 0: no
        // transmission counts as smooth.
        virtual float smoothRefractionIor() const { return 0.0f; }
        // The cutout opacity is 1 everywhere: no path crosses the surface as a
        // cutout (cutoutOpacity's default).
        virtual bool noCutout() const { return true; }
        // Emission that varies over the surface (variesEmission) through a
        // diffuse EDF (possibly under a dielectric layer that dims it toward
        // grazing) on the front face only, or on both faces alike. Manifold
        // next-event estimation picks its points by area alone and evaluates
        // the emission in the direction its path arrives from; EDFs that fall
        // off faster stay with the path tracer's BSDF sampling.
        virtual bool diffuseEmission() const { return false; }
        // A path may enter a medium behind it that absorbs or scatters (an
        // MDL volume; SceneManager::metersPerUnit scales it in auto media
        // units).
        virtual bool hasMedium() const { return false; }
        // With hasMedium: paths may scatter in it.
        virtual bool scatteringMedium() const { return false; }
        // With hasMedium: the boundary may be index-matched (an interior IOR
        // near 1, or one that is not uniform), so random walks inside may
        // connect to lights through it (PRISM_FEATURE_MATCHED_BOUNDARY).
        virtual bool mayMatchIndex() const { return false; }
        virtual std::optional<ConstantEmission> constantEmission() const { return std::nullopt; }
        // Emission that may be nonzero but is not constant (textures,
        // primvars, a cutout, a directional EDF): its triangles are sampled
        // as lights by their estimated average radiance, and the light
        // sample evaluates the emission at the sampled point (emittedRadiance).
        virtual bool variesEmission() const { return false; }
        // With variesEmission: the back face may emit too (thin-walled).
        virtual bool mayEmitBackFace() const { return false; }
        // The radiance leaving a surface point toward -hit.d, expected over
        // cutouts (hit prepared as for shading).
        virtual Color3 emittedRadiance(const RayHit& hit) { return evaluate_emission(hit); }
        // Displacement of the surface (applied to the geometry when it is built).
        virtual bool hasDisplacement() const { return false; }
        // Shading never reads the tangent frame (hit.tangent, bitangent_sign): meshes
        // bound only to such materials may merge their corners (prism:geometry:sharedTangents
        // auto). Unknown is false.
        virtual bool tangentIndependent() const { return false; }
        // Shading reads the placement's object space (MaterialX nodes with space "object", the transform
        // nodes): geometry bound to it keeps a placement of its own (Hydra's sphere batching does not merge it).
        virtual bool readsObjectSpace() const { return false; }
        virtual Float3 displacement(const RayHit&) const { return Float3(0.0f); }
        // The medium entered by transmission through the front face (after prepare).
        virtual std::optional<SurfaceMedium> medium(const RayHit&, PreparedShadingContext&) const {
            return std::nullopt;
        }
        // The refraction IOR of the interior a front-face transmission enters
        // (after prepare); none for thin-walled materials, which have no interior.
        virtual std::optional<float> interiorIor(const RayHit&, PreparedShadingContext&) const {
            return std::nullopt;
        }
        // The material's declared outputs (material AOVs, src/material/material_output_values.h);
        // null when it declares none.
        virtual prism::MaterialOutputs const* outputs() const { return nullptr; }
        // The images the material reads and where (material/program/texture_use.h).
        // An image it reads without listing it here may be read anywhere.
        virtual std::vector<prism::TextureUse> textureUses() const { return {}; }

        virtual Float3 sample_direction(const RayHit& ray_hit, unsigned int &seed) = 0;

        virtual Color3 evaluate_color(
            const Float3& p,    // surface hit point
            const Float3& n,    // surface normal vector
            const Float3& wo,   // ray outgoing towards the camera
            Float3& wi,         // ray incoming from the light
            float u, float v,   // UV coordinates
            unsigned int &seed  // random number generator seed
        ) = 0;
        virtual Color3 evaluate_color(
            const Float3& p, const Float3& n, const Float3& wo, Float3& wi,
            float u, float v, unsigned int &seed,
            prism::TextureFootprint const&) {
            return evaluate_color(p,n,wo,wi,u,v,seed);
        }

        virtual Color3 evaluate_emission(const RayHit& ray_hit) {
            return Color3(0.0f);
        }

};

class Diffuse : public Material {
    public:
        Diffuse(Texture<Float3>* texture) : diffuse_color(texture) {}

        bool tangentIndependent() const override { return true; }

        Float3 sample_direction(const RayHit& ray_hit, unsigned int &seed) override {
            // note that the ray incoming from the light (wi) is the next/scattered ray
            // don't forget that a ray tracer works "in reverse"
            Float3 wi = ray_hit.n + random_unit_vector(seed);

            // if the incoming ray is near zero, we take the normal instead
            if (wi.is_near_zero())
                wi = ray_hit.n;

            return wi;
        }

        Color3 evaluate_color(const Float3& p, const Float3& n, const Float3& wo, Float3& wi, float u, float v, unsigned int &seed) override {
            return diffuse_color->sample(u, v, p);
        }
        Color3 evaluate_color(const Float3& p, const Float3&, const Float3&,
            Float3&, float u, float v, unsigned int&,
            prism::TextureFootprint const& footprint) override {
            return diffuse_color->sample(u,v,p,footprint);
        }

        BRDFSample sample(const RayHit& ray_hit, unsigned int &seed) override {
            BRDFSample s = Material::sample(ray_hit, seed);
            const Float3 wi = s.wi.normalize();
            s.pdf = std::max(0.0f, dot(ray_hit.n, wi)) / PI;
            s.nee_compatible = s.pdf > 0.0f;
            return s;
        }
        BRDFEvaluation evaluate(const RayHit& hit, const Float3& wi) override {
            const float cosine = std::max(0.0f, dot(hit.n, wi.normalize()));
            BRDFEvaluation e;
            e.value = diffuse_color->sample(
                hit.u, hit.v, hit.p, hit.texture_footprint) * (cosine / PI);
            e.pdf = cosine / PI; e.valid = cosine > 0.0f; e.diffuse = e.value; return e;
        }
        bool supportsNee(const RayHit&) const override { return true; }
        bool reflectionOnly() const override { return true; }

        Texture<Float3>* diffuse_color;
};

class Emissive : public Material {
    public:
        Emissive(Texture<Float3>* emissive_color, float emissive_multiplier = 1.0f)
        : emissive_color(emissive_color), emissive_multiplier(emissive_multiplier) {}

        bool tangentIndependent() const override { return true; }

        Float3 sample_direction(const RayHit& ray_hit, unsigned int &seed) override {
            return Float3(0.0f);
        }

        Color3 evaluate_color(const Float3& p, const Float3& n, const Float3& wo, Float3& wi, float u, float v, unsigned int &seed) override {
            return Color3(0.0f);
        }

        Color3 evaluate_emission(const RayHit& ray_hit) override {
            return emissive_color->sample(ray_hit.u, ray_hit.v, ray_hit.p,
                ray_hit.texture_footprint) * emissive_multiplier;
        }

        std::optional<ConstantEmission> constantEmission() const override {
            auto const* value = dynamic_cast<ValueTexture<Color3> const*>(emissive_color);
            if (!value) return std::nullopt;
            return ConstantEmission{value->value * emissive_multiplier, true};
        }
        // A textured Emissive is left to BSDF sampling (not variesEmission):
        // GPU kernels evaluate the emission of MDL programs only.

        Texture<Color3>* emissive_color;
        float emissive_multiplier;
};

// The material of a material that failed to load or compile: magenta
// emission without scattering, as an invalid MDLMaterial renders. It is not a
// light (no constant emission), so it never brightens its surroundings.
class ErrorMaterial : public Emissive {
    public:
        ErrorMaterial() : Emissive(&m_magenta) {}
        std::optional<ConstantEmission> constantEmission() const override { return std::nullopt; }
        // One instance serves every failed material.
        // One per process, in the core library (src/core/module_state.cpp).
    PRISM_INTERNAL_API static ErrorMaterial* Shared();

    private:
        ValueTexture<Color3> m_magenta{Color3(1.0f, 0.0f, 1.0f)};
};
