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
// angle of the surfaces that read it. Without that, a sliver at a texture seam
// whose coordinates are stretched over a few texels asks for the finest level of
// an image that the rest of its surface shows far coarser.
//
// The rule does not know the footprint of every lookup. Such images are marked
// `whole` and keep all their levels: those read without a footprint (cutouts,
// single texels, the glass solver's and the caustic pass's paths), at coordinates
// that are not a fixed linear map of the mesh's texture coordinates, or by
// surfaces the plan does not measure. Not covered: a path that scatters inside a
// medium does not add the distance to that event to its footprint, so surfaces in
// or behind a wide medium can ask for finer levels than planned.
//
// A limit on the size of an image is applied by its caller: an image given at the
// size it may have at most gets levels counted from that size.
//
// The hardware's anisotropic filter rounds its number of probes up, so it may
// read one level finer than the footprint needs. The plan includes that level
// while it fits the budget. Over the budget it goes first, then the levels of the
// images that cover the least of the picture for their bytes.

#include "core/internal_export.h"
#include "device/gpu/texture_streaming.h"
#include "prism/math/float2.h"
#include "prism/math/float3.h"

#include <array>
#include <cstddef>
#include <cstdint>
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
    Float2 const* texcoords = nullptr; // per vertex; null: none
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
};

struct TexturePlanInput {
    std::vector<PlanGeometry> geometries;
    std::vector<PlanInstance> instances;
    std::vector<PlanMaterial> materials;
    std::vector<PlanImage> images;
};

// What the view needs of an image.
struct ImageNeed {
    uint32_t level = kNoRequest; // the level its footprints need (kNoRequest: none)
    // The solid angle of the surfaces that read it, those outside the picture
    // counted less, in units of 2^-24 sr.
    uint64_t importance = 0;
};

// The share of an image's solid angle whose need the plan may leave out.
constexpr double kNegligibleShare = 0.001;

// The level a footprint `width` wide needs of a surface with `density` texels
// per unit of length (TexelDensity), and that need for each image.
PRISM_INTERNAL_API uint32_t FootprintLevel(float width, float density, uint32_t levels);
PRISM_INTERNAL_API std::vector<ImageNeed> ImageNeeds(TexturePlanInput const& input, PlanCamera const& camera,
                                                       double negligible = kNegligibleShare);

// Texels per unit of length along the direction in which a surface shows the
// fewest of them, at least a sixteenth of the direction that shows the most (the
// filter's largest anisotropy). `gram`: the dot products e1 e1, e1 e2, e2 e2 of two
// vectors spanning the surface; `t1`, `t2`: the steps in texels along them.
PRISM_INTERNAL_API float TexelDensity(std::array<double, 3> const& gram, std::array<double, 2> const& t1,
                                      std::array<double, 2> const& t2);

struct TexturePlan {
    std::vector<uint32_t> finest; // per image: the finest level to load
    uint64_t bytes = 0;
    uint32_t extraLevels = 0;     // images with the filter's extra level
    uint32_t belowNeed = 0;       // images coarser than the view needs (budget)
};

// The levels to load within `budget` bytes. `extraLevel`: also the level the
// hardware's filter may ask for, while it fits.
PRISM_INTERNAL_API TexturePlan FitNeeds(std::vector<PlanImage> const& images, std::vector<ImageNeed> const& needs,
                                        uint64_t budget, bool extraLevel = true);

// Every image whole when that fits the budget, whatever the camera; otherwise
// the levels its view needs.
PRISM_INTERNAL_API TexturePlan PlanTextures(TexturePlanInput const& input, PlanCamera const& camera, uint64_t budget,
                                            bool extraLevel = true);

} // namespace prism::device::gpu
