#pragma once

// Texture sizes planned from the camera, before anything renders: the finest
// mip level of each image that a lookup can need. Independent of the graphics
// API and of the scene classes (texture_plan_scene.h fills the input).
//
// A path keeps its pixel's angle at every bounce and its footprint only grows
// with the distance travelled (shaders/integrator/path_tracer.h: spawnRay), and
// no path between the camera and a point is shorter than the straight line. So
// the footprint at a point is at least the straight distance times the smallest
// pixel angle of the picture, facing the camera, whatever was hit on the way and
// also outside the picture. Each triangle of each instance turns that width into
// texels of the images its material reads, and so into a level.
//
// An image gets the coarsest level that serves all but a thousandth of the solid
// angle of the surfaces that read it, and all but a few pixels of it (Negligible).
// Without that, a sliver at a texture seam whose coordinates are stretched over a few
// texels asks for the finest level of an image that the rest of its surface shows far
// coarser; with the thousandth alone, a large surface could give up a visible part.
//
// The rule does not know the footprint of every lookup. Such images are marked
// `whole` and keep all their levels: those read without a footprint (cutouts,
// single texels, the glass solver's and the caustic pass's paths), at coordinates
// that are not a fixed linear map of the mesh's texture coordinates, or by
// surfaces the plan does not measure.
//
// A path that scatters inside a medium does not add the distance it travelled in it
// to its footprint. The plan takes the size of the scene's media off every distance
// (TexturePlanInput::mediaReach): small media change little, and surfaces nearer
// than a wide one is wide keep their finest level.
//
// A limit on the size of an image is applied by its caller: an image given at the
// size it may have at most gets levels counted from that size.
//
// The level is the one of the footprint's short side, or of a sixteenth of its long
// side, as in the lookups of the GPU devices, whose level of detail has that lower
// bound (accessors.hlsl: gpu_image_min_level). The reference filter has a rule of
// its own (TexelRule). Over the budget the images that cover the least of the
// picture for their bytes lose levels first.

#include "core/internal_export.h"
#include "device/gpu/texture_streaming.h"
#include "prism/math/float2.h"
#include "prism/math/float3.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace prism {
struct CameraRayParameters;
}

namespace prism::device::gpu {

// Where a picture's rays start and how fast they part.
struct PlanCamera {
    std::vector<Float3> positions{Float3(0.0f)}; // over the shutter
    // How far a ray may start from the nearest position: the lens, and the
    // motion between two positions.
    float reach = 0.0f;
    float pixelAngle = 0.0f; // the smallest angle between two pixels' rays (0: orthographic)
    float pixelWidth = 0.0f; // the smallest distance between two pixels' origins (orthographic)
    // The cone around the picture, for the importance of what is inside it.
    Float3 direction{0.0f, 0.0f, -1.0f};
    float coneCosine = -1.0f;
    bool orthographic = false;
    // The levels are the same whatever is loaded already (no KeepLoaded).
    bool repeatable = false;

    bool operator==(PlanCamera const& other) const;
};

PRISM_INTERNAL_API PlanCamera MakePlanCamera(CameraRayParameters const& camera, unsigned width, unsigned height);

struct PlanSphere {
    Float3 center;
    float radius = 0.0f;
};

// Triangles or spheres; the arrays belong to the caller.
struct PlanGeometry {
    Float3 const* positions = nullptr;
    size_t vertices = 0;
    Float2 const* texcoords = nullptr; // per vertex; null: none, read as 0
    unsigned const* indices = nullptr; // three per triangle
    size_t triangles = 0;
    std::vector<PlanSphere> spheres;

    size_t primitives() const { return spheres.empty() ? triangles : spheres.size(); }
};

struct PlanInstance {
    uint32_t geometry = 0;
    uint32_t material = 0;                 // of all primitives ...
    uint32_t const* materials = nullptr;   // ... or one per primitive
    std::array<float, 12> toWorld{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}; // row-major 3 x 4
};

// An image a material reads at s = map[0] u + map[1] v + map[2],
// t = map[3] u + map[4] v + map[5].
struct PlanLookup {
    uint32_t image = 0;
    std::array<float, 6> map{1, 0, 0, 0, 1, 0};
    // A UDIM tile: read where floor(s), floor(t) are these.
    bool tiled = false;
    int tileU = 0, tileV = 0;
};

struct PlanMaterial {
    std::vector<PlanLookup> lookups;
};

struct PlanImage {
    StreamedImage image;
    bool whole = false;
    bool keepResolution = false; // whole, and not halved for the budget either
};

struct TexturePlanInput {
    std::vector<PlanGeometry> geometries;
    std::vector<PlanInstance> instances;
    std::vector<PlanMaterial> materials;
    std::vector<PlanImage> images;
    // The lookups use the reference filter (accessors.hlsl: gpu_image_reference).
    bool referenceFilter = false;
    // The distance a path can travel inside the scene's scattering media.
    float mediaReach = 0.0f;
};

// What the view needs of an image.
struct ImageNeed {
    uint32_t level = kNoRequest; // the level its footprints need (kNoRequest: none)
    // The solid angle of the surfaces that read it, those outside the picture
    // counted less, in 1/4096 of the smallest pixel's.
    uint64_t importance = 0;
    // Per level: the part of it that needs this level or a finer one, so what a
    // plan without the level shows too coarsely.
    static constexpr uint32_t kLevels = 32;
    std::array<uint64_t, kLevels> upTo{};
};

// The largest factor by which a row-major 3 x 4 transform stretches a length, exact
// for rotations with a uniform scale and an upper bound for the others.
PRISM_INTERNAL_API float LargestScale(std::array<float, 12> const& m);

// The part of an image's solid angle whose need the plan may leave out: at most this
// share of it, and at most what this many pixels cover.
inline constexpr double kNegligibleShare = 0.001;
inline constexpr double kNegligiblePixels = 64.0;
struct Negligible {
    double share = kNegligibleShare;
    double pixels = kNegligiblePixels;
};

// The level a footprint `width` wide needs of a surface with `density` texels
// per unit of length (TexelDensity), and that need for each image.
PRISM_INTERNAL_API uint32_t FootprintLevel(float width, float density, uint32_t levels);
// The finest level the reference filter reads of an image whose smaller side has
// `side` texels, for a footprint `texels` of them wide.
PRISM_INTERNAL_API uint32_t ReferenceLevel(float texels, uint32_t side, uint32_t levels);
PRISM_INTERNAL_API std::vector<ImageNeed> ImageNeeds(TexturePlanInput const& input, PlanCamera const& camera,
                                                       Negligible const& negligible = {});

// What the needs take from the scene alone: how densely each geometry shows the
// images of its materials, measured once however many instances it has and views
// are planned. Primitives next to each other form clusters. One that is far for its
// size counts as a whole: its nearest point with its densest coordinates, in steps
// of a sixteenth of a level, so never coarser than its primitives one by one.
// `input` and the arrays it names must stay as they are.
class PRISM_INTERNAL_API PlanSurfaces {
public:
    explicit PlanSurfaces(TexturePlanInput const& input);
    ~PlanSurfaces();
    // `exact`: every primitive by itself, whatever its distance.
    std::vector<ImageNeed> needs(PlanCamera const& camera, Negligible const& negligible = {}, bool exact = false) const;

private:
    struct Data;
    std::unique_ptr<Data> m_data;
};

// How a filter takes the width of a footprint more than sixteen times as long as
// wide: the sampler a sixteenth of its length, the reference filter the mean of
// that and the width. The reference filter also counts texels of the image's
// smaller side along both of its axes.
enum class TexelRule { Sampler, Reference };

// Texels per unit of length along the direction in which a surface shows the
// fewest of them, by `rule` for the largest anisotropy. `gram`: the dot products e1 e1, e1 e2, e2 e2 of two
// vectors spanning the surface; `t1`, `t2`: the steps in texels along them.
PRISM_INTERNAL_API float TexelDensity(std::array<double, 3> const& gram, std::array<double, 2> const& t1,
                                      std::array<double, 2> const& t2, TexelRule rule = TexelRule::Sampler);

struct TexturePlan {
    std::vector<uint32_t> finest; // per image: the finest level to load
    uint64_t bytes = 0;
    uint32_t belowNeed = 0;       // images coarser than the view needs (budget)
};

// The levels to load within `budget` bytes, first those that the largest part of the
// picture needs for their size. Whole images are halved, the largest
// first, when they exceed what the needs of the others leave, or half the budget
// if that is more.
PRISM_INTERNAL_API TexturePlan FitNeeds(std::vector<PlanImage> const& images, std::vector<ImageNeed> const& needs,
                                        uint64_t budget);

// Finer levels that are loaded already (`loaded`: the finest one per image,
// kNoRequest: none) stay in the plan while they fit `budget`: a view that needs
// nothing finer than what is loaded loads nothing.
PRISM_INTERNAL_API void KeepLoaded(std::vector<PlanImage> const& images, std::vector<uint32_t> const& loaded,
                                   uint64_t budget, TexturePlan& plan);

} // namespace prism::device::gpu
