// Texture sizes planned from the camera (src/device/gpu/texture_plan.h): the
// footprint of the distance rule against the renderer's own camera rays, its
// exceptions, UDIM tiles, and what goes first when the budget is short.

#include "camera/camera_rays.h"
#include "device/gpu/texture_plan.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

using namespace prism;
using namespace prism::device::gpu;

namespace {

int failures = 0;

void check(bool condition, std::string const& what)
{
    if (condition) return;
    std::cerr << "FAILED: " << what << '\n';
    ++failures;
}

bool Near(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance * std::max(std::abs(a), std::abs(b)); }

PlanImage Picture(uint32_t width, uint32_t height, bool whole = false)
{
    PlanImage result;
    result.image.width = width;
    result.image.height = height;
    result.image.levels = 1;
    for (uint32_t s = std::max(width, height); s > 1; s /= 2) ++result.image.levels;
    result.image.tailLevel = TailLevel(width, height, result.image.levels, 128);
    result.whole = whole;
    return result;
}

PlanImage Square(uint32_t size, bool whole = false) { return Picture(size, size, whole); }

// The finest level accessors.hlsl's gpu_texture_levels reads with a weight, for a
// footprint `minor` wide in units of the image.
uint32_t FilterLevel(float minor, uint32_t width, uint32_t height)
{
    auto highestBit = [](uint32_t x) { return uint32_t(std::bit_width(x)) - 1; };
    const uint32_t side = std::min(width, height), levels = highestBit(std::max(width, height)) + 1;
    if (minor * float(side) <= 1.0f) return 0;
    if (!(minor <= 1.0f)) return levels - 1;
    const uint32_t m = highestBit(side / (uint32_t(1.0f / minor) + 1)) + 1;
    if (m >= levels) return levels - 1;
    const float blend = std::clamp(2.0f * minor * float(std::max(1u, side >> m)) - 1.0f, 0.0f, 1.0f);
    return blend < 1.0f ? m - 1 : m;
}

// A camera at the origin looking down -z, `degrees` high, one unit to its image plane.
CameraRayParameters Perspective(double degrees, double aspect)
{
    CameraRayParameters camera;
    const double tangent = std::tan(degrees * 3.14159265358979323846 / 360.0);
    camera.inverseProjection = Matrix4d(1.0);
    camera.inverseProjection[0][0] = tangent * aspect;
    camera.inverseProjection[1][1] = tangent;
    return camera;
}

// A square of side `size` facing the camera at z = -distance, uv 0 to 1.
struct Quad {
    std::vector<Float3> positions;
    std::vector<Float2> uvs{Float2(0, 0), Float2(1, 0), Float2(1, 1), Float2(0, 1)};
    std::vector<unsigned> indices{0, 1, 2, 0, 2, 3};
    explicit Quad(float size, float distance = 0.0f)
    {
        const float h = 0.5f * size;
        positions = {Float3(-h, -h, -distance), Float3(h, -h, -distance), Float3(h, h, -distance), Float3(-h, h, -distance)};
    }
    PlanGeometry geometry() const
    {
        PlanGeometry g;
        g.positions = positions.data();
        g.vertices = positions.size();
        g.texcoords = uvs.data();
        g.indices = indices.data();
        g.triangles = indices.size() / 3;
        return g;
    }
};

PlanInstance At(float x, float y, float z, uint32_t material = 0, uint32_t geometry = 0)
{
    PlanInstance instance;
    instance.toWorld[3] = x;
    instance.toWorld[7] = y;
    instance.toWorld[11] = z;
    instance.material = material;
    instance.geometry = geometry;
    return instance;
}

constexpr uint64_t kPlenty = uint64_t(1) << 40;

PlanCamera Pinhole(float angle)
{
    PlanCamera camera;
    camera.pixelAngle = angle;
    camera.coneCosine = 0.9f;
    return camera;
}

} // namespace

int main()
{
    // Levels: a footprint of n texels needs level log2(n), rounded down.
    check(FootprintLevel(1.0f, 1.0f, 13) == 0 && FootprintLevel(1.9f, 1.0f, 13) == 0, "a texel or less: level 0");
    check(FootprintLevel(1.0f, 2.0f, 13) == 1 && FootprintLevel(4.0f, 1.9f, 13) == 2, "levels round to the finer one");
    check(FootprintLevel(1e9f, 1e9f, 5) == 4, "no level past the chain");
    check(FootprintLevel(0.0f, 5.0f, 5) == 0, "no footprint: level 0");

    // Density: texels along the axis that shows the fewest, or a sixteenth of the other's.
    check(Near(TexelDensity({4.0, 0.0, 4.0}, {200.0, 0.0}, {0.0, 200.0}), 100.0f, 1e-5f), "density of a square");
    check(Near(TexelDensity({4.0, 0.0, 1.0}, {200.0, 0.0}, {0.0, 200.0}), 100.0f, 1e-5f), "density along the stretched axis");
    check(Near(TexelDensity({4.0, 2.0, 2.0}, {200.0, 0.0}, {100.0, 100.0}), 100.0f, 1e-5f), "density of a sheared basis");
    check(Near(TexelDensity({1.0, 0.0, 1.0}, {3200.0, 0.0}, {0.0, 10.0}), 200.0f, 1e-5f), "the filter's largest anisotropy");
    check(TexelDensity({1.0, 0.0, 1.0}, {0.0, 0.0}, {0.0, 0.0}) == 0.0f, "one texel all over");

    // The reference filter: the mean of the width and a sixteenth of the length, and
    // the level its own shader code finds, for every size of image.
    check(Near(TexelDensity({1.0, 0.0, 1.0}, {3200.0, 0.0}, {0.0, 10.0}, TexelRule::Reference), 105.0f, 1e-5f) &&
              Near(TexelDensity({1.0, 0.0, 1.0}, {3200.0, 0.0}, {0.0, 300.0}, TexelRule::Reference), 300.0f, 1e-5f),
          "the reference filter's largest anisotropy");
    for (const auto [width, height] : {std::pair{4096u, 4096u}, {4096u, 1024u}, {1000u, 3000u}, {1023u, 1023u}, {5u, 640u}}) {
        const uint32_t side = std::min(width, height), levels = Picture(width, height).image.levels;
        bool same = true, bound = true;
        for (float minor = 1e-5f; minor < 2.0f; minor *= 1.003f) {
            const uint32_t plan = ReferenceLevel(minor * float(side), side, levels), read = FilterLevel(minor, width, height);
            bound = bound && plan <= read;
            same = same && (plan == read || minor > 0.99f);
        }
        check(bound && same, "the reference filter's level, " + std::to_string(width) + " x " + std::to_string(height));
    }

    // The camera's angle is a lower bound of the differentials of its own rays,
    // close to the smallest one, with a lens as without.
    for (const bool lens : {false, true}) {
        CameraRayParameters camera = Perspective(60.0, 16.0 / 9.0);
        if (lens) {
            camera.apertureRadius = 0.05;
            camera.focusDistance = 2.0;
        }
        camera.cameraToWorld = Matrix4d(1.0);
        const PlanCamera plan = MakePlanCamera(camera, 1920, 1080);
        float smallest = 1.0f;
        unsigned seed = 7;
        for (unsigned y = 0; y < 1080; y += 27)
            for (unsigned x = 0; x < 1920; x += (x == 1890 ? 29 : 27)) {
                const RayFootprint f = GenerateCameraRays(camera, x, y, 1920, 1080, seed).footprint;
                smallest = std::min(smallest, f.spread);
                // The thin axis of the pixel, not only its longer side.
                const float a = dot(f.dDdx, f.dDdx), b = dot(f.dDdx, f.dDdy), c = dot(f.dDdy, f.dDdy);
                const float thin = std::sqrt(0.5f * (a + c - std::sqrt((a - c) * (a - c) + 4.0f * b * b)));
                check(thin >= plan.pixelAngle * 0.99f, "no pixel is narrower than the plan's angle");
            }
        check(smallest < plan.pixelAngle * 2.0f, "the plan's angle is near the smallest pixel's");
        check(lens ? plan.reach >= 0.05f && plan.reach < 0.2f : plan.reach == 0.0f, "the lens's reach");
        check(plan.positions.size() == 1 && plan.pixelWidth == 0.0f, "one position, no width");
    }

    // Twice the distance: one level less. Half the picture's height: one more.
    const Quad quad(1.0f);
    TexturePlanInput input;
    input.geometries = {quad.geometry()};
    input.materials = {{{PlanLookup{0}}}};
    input.images = {Square(4096)};
    auto level = [&](PlanCamera const& camera) { return ImageNeeds(input, camera)[0].level; };
    input.instances = {At(0, 0, -1.1f)};
    const PlanCamera pinhole = Pinhole(1.0f / 1000.0f); // 4.1 texels at distance 1.1 ... rounded finer
    check(level(pinhole) == 2, "a 4K image one unit away");
    input.instances = {At(0, 0, -2.2f)};
    check(level(pinhole) == 3, "twice as far: one level coarser");
    check(level(Pinhole(1.0f / 2000.0f)) == 2, "twice the pixels: one level finer");

    // The nearest instance counts, also behind the camera and outside the
    // picture: a mirror may show it.
    input.instances = {At(0, 0, -20.0f), At(0, 0, 1.1f)};
    check(level(pinhole) == 2, "an instance behind the camera");
    input.instances = {At(0, 0, -20.0f)};
    check(level(pinhole) == 6, "the far instance alone");
    // Larger instances show fewer texels per unit, and stretched ones along the stretched side.
    input.instances = {At(0, 0, -8.8f)};
    input.instances[0].toWorld[0] = input.instances[0].toWorld[5] = input.instances[0].toWorld[10] = 4.0f;
    check(level(pinhole) == 3, "a scaled instance");
    input.instances[0].toWorld[5] = 0.25f;
    check(level(pinhole) == 3, "an instance stretched one way");

    // Faces that each show one point of a palette read its finest level from afar too.
    {
        Quad point(1.0f);
        for (Float2& uv : point.uvs) uv = Float2(0.3f, 0.3f);
        input.instances = {At(0, 0, -20.0f)};
        input.geometries = {point.geometry()};
        check(level(pinhole) == 0, "constant texture coordinates");
        input.geometries[0].texcoords = nullptr;
        check(level(pinhole) == 0, "no texture coordinates");
        input.referenceFilter = true;
        check(level(pinhole) == 0, "constant texture coordinates through the reference filter");
        input.referenceFilter = false;
        input.geometries = {quad.geometry()};
    }

    // The distance is to the triangle, not to its vertices or centre.
    {
        TexturePlanInput floor = input;
        const Quad wide(100.0f);
        floor.geometries = {wide.geometry()};
        floor.instances = {At(20.0f, 7.0f, -1.1f)};
        floor.images = {Square(16384)};
        const ImageNeed need = ImageNeeds(floor, pinhole)[0];
        check(need.level == FootprintLevel(1.1f * 0.98f / 1000.0f, 163.84f, 15), "distance to the middle of a triangle");
        floor.instances = {At(0.0f, 0.0f, -110.0f)};
        check(ImageNeeds(floor, pinhole)[0].level == 4, "the same floor from afar");
    }

    // The lens and the camera's motion bring surfaces nearer.
    {
        PlanCamera camera = pinhole;
        input.instances = {At(0, 0, -1.1f)};
        camera.reach = 0.6f;
        check(level(camera) == 1, "a lens half a unit wide");
        camera.reach = 0.0f;
        camera.positions.push_back(Float3(0, 0, -0.6f));
        check(level(camera) == 1, "a camera that moves nearer");
        // A lens reaches as far as its rim, in a camera turned, scaled and skewed.
        for (const double skew : {0.0, 0.5, 1.0}) {
            CameraRayParameters lens = Perspective(40.0, 1.0);
            lens.apertureRadius = 0.1;
            lens.focusDistance = 2.0;
            lens.cameraToWorld[0][0] = lens.cameraToWorld[1][1] = 1.8;
            lens.cameraToWorld[0][1] = 2.4;
            lens.cameraToWorld[1][0] = -2.4 + skew;
            float rim = 0.0f;
            for (int i = 0; i < 720; ++i) {
                const double turn = double(i) * 3.14159265358979323846 / 360.0;
                const prism::Vec3d p = lens.cameraToWorld.transformDir(prism::Vec3d(0.1 * std::cos(turn), 0.1 * std::sin(turn), 0.0));
                rim = std::max(rim, float(std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2])));
            }
            check(Near(MakePlanCamera(lens, 512, 512).reach, rim, 1e-4f), "a lens reaches to its rim");
        }
        CameraRayParameters moving = Perspective(40.0, 1.0);
        moving.motion.active = true;
        moving.motion.shutter = {0.0, 1.0};
        Matrix4d end(1.0);
        end[3][2] = -4.0;
        moving.motion.cameraToWorld = {{0.0, Matrix4d(1.0)}, {1.0, end}};
        const PlanCamera plan = MakePlanCamera(moving, 512, 512);
        bool start = false, stop = false;
        for (Float3 const& p : plan.positions) {
            start = start || std::abs(p.z()) < 1e-4f;
            stop = stop || std::abs(p.z() + 4.0f) < 1e-4f;
        }
        check(start && stop && plan.reach > 0.0f && plan.reach < 0.5f, "the positions of a moving camera");
    }

    // An orthographic camera: the pixel's width, whatever the distance.
    {
        CameraRayParameters camera;
        camera.orthographic = true;
        camera.inverseProjection = Matrix4d(1.0); // two units high
        const PlanCamera plan = MakePlanCamera(camera, 1000, 1000);
        check(plan.pixelAngle == 0.0f && Near(plan.pixelWidth, 0.002f, 1e-3f), "an orthographic pixel");
        input.instances = {At(0, 0, -1.0f)};
        const uint32_t nearby = level(plan);
        input.instances = {At(0, 0, -500.0f)};
        check(nearby == 3 && level(plan) == 3, "an orthographic level does not depend on the distance");
    }

    // An image limited to half its size: the same texels, a level less to drop.
    input.instances = {At(0, 0, -1.1f)};
    input.images = {Square(2048)};
    check(level(pinhole) == 1, "an image given at half its size");
    input.images = {Square(4096)};

    // A fixed tiling multiplies the density; a rotation does not change it.
    input.materials[0].lookups[0].map = {8, 0, 0, 0, 8, 0};
    check(level(pinhole) == 5, "tiling by eight");
    input.materials[0].lookups[0].map = {0, 1, 0, -1, 0, 1};
    check(level(pinhole) == 2, "a rotation");
    input.materials[0].lookups[0].map = {8, 0, 0, 0, 1, 0};
    check(level(pinhole) == 2, "tiling along one side only");
    input.materials[0].lookups = {PlanLookup{0, {8, 0, 0, 0, 8, 0}}, PlanLookup{0}};
    check(level(pinhole) == 2, "two lookups of an image: the finer one counts");
    input.materials[0].lookups = {PlanLookup{0}};

    // An image four times as wide as high, on a surface of that shape: the sampler
    // counts its texels, the reference filter those of a square of its smaller side.
    {
        TexturePlanInput wide = input;
        wide.images = {Picture(4096, 1024)};
        wide.instances[0].toWorld[0] = 4.0f; // 1024 texels per unit both ways
        wide.instances[0].toWorld[11] = -4.4f;
        check(level(pinhole) == 2 && ImageNeeds(wide, pinhole)[0].level == 2, "a wide image, sampled");
        wide.referenceFilter = true;
        check(ImageNeeds(wide, pinhole)[0].level == 0, "a wide image through the reference filter");
        wide.instances[0].toWorld[0] = 1.0f;
        wide.images = {Square(1024)};
        check(ImageNeeds(wide, pinhole)[0].level == 2, "a square one through the reference filter");
    }

    // Spheres.
    {
        TexturePlanInput ball = input;
        ball.geometries[0] = {};
        ball.geometries[0].spheres = {{Float3(0.0f), 0.5f}};
        ball.instances = {At(0, 0, -1.6f)};
        // 4096 texels around pi: 1304 per unit at the equator, 2608 from pole to pole.
        check(ImageNeeds(ball, pinhole)[0].level == 0, "a sphere at distance 1.1");
        ball.instances = {At(0, 0, -5.0f)};
        check(ImageNeeds(ball, pinhole)[0].level == 2, "a sphere at distance 4.5");
        ball.instances = {At(0, 0, 0.1f)};
        check(ImageNeeds(ball, pinhole)[0].level == 0, "the camera inside a sphere");
    }

    // Materials per primitive, and images no surface reads.
    {
        TexturePlanInput split = input;
        split.images = {Square(4096), Square(4096), Square(4096)};
        split.materials = {{{PlanLookup{0}}}, {{PlanLookup{1}}}};
        const std::vector<uint32_t> materials{1, 1};
        split.instances[0].materials = materials.data();
        const std::vector<ImageNeed> needs = ImageNeeds(split, pinhole);
        check(needs[0].level == kNoRequest && needs[1].level == 2 && needs[2].level == kNoRequest, "materials per primitive");
        const TexturePlan plan = FitNeeds(split.images, needs, kPlenty);
        check(plan.finest == std::vector<uint32_t>({5, 2, 5}), "images nothing reads keep their tail");
    }

    // A sliver at a seam, its coordinates stretched over a few texels, asks for
    // nothing while it is a negligible part of the image's surface: under a
    // thousandth of it and under kNegligiblePixels.
    {
        static_assert(kNegligiblePixels == 4.0, "a visible patch of a picture: a change shows in renders");
        const Quad large(2.0f);
        const float unit = std::sqrt(float(kNegligiblePixels) / 64.0f);
        Quad sliver(0.01f * unit); // a third of them
        for (Float2& uv : sliver.uvs) uv = Float2(0.001f * unit * uv.u(), 0.001f * unit * uv.v());
        TexturePlanInput seam = input;
        seam.geometries = {large.geometry(), sliver.geometry()};
        seam.instances = {At(0, 0, -2.2f), At(0.1f, 0, -2.2f, 0, 1)};
        auto scaled = [&](float side) {
            seam.instances[1].toWorld[0] = seam.instances[1].toWorld[5] = side;
            return ImageNeeds(seam, pinhole)[0].level;
        };
        check(scaled(1.0f) == 2, "a negligible sliver");
        check(ImageNeeds(seam, pinhole, {0.0, kNegligiblePixels})[0].level == 0, "... counts when nothing may be left out");
        // Three times as many, still a small share of the surface: a patch that can be seen.
        check(scaled(3.0f) == 0, "a stretched patch of many pixels, though a small share");
        check(ImageNeeds(seam, pinhole, {0.001, 4.0 * kNegligiblePixels})[0].level == 2, "... is left out with a larger limit");
        // Four materials with a surface and a sliver each: the limit is the image's, not each one's.
        seam.instances[1].toWorld[0] = seam.instances[1].toWorld[5] = 1.4f; // under two thirds of them
        check(ImageNeeds(seam, pinhole)[0].level == 2, "one sliver under the limit");
        TexturePlanInput shared = seam;
        shared.materials.resize(4, seam.materials[0]);
        for (uint32_t m = 1; m < 4; ++m)
            for (size_t i = 0; i < 2; ++i) {
                shared.instances.push_back(seam.instances[i]);
                shared.instances.back().material = m;
            }
        check(ImageNeeds(shared, pinhole)[0].level == 0, "slivers of several materials add up");
        // Few pixels, but not a small share of what reads the image.
        seam.instances[0].toWorld[0] = seam.instances[0].toWorld[5] = 0.1f * unit;
        check(scaled(1.0f) == 0, "a small stretched part that is not negligible");
        seam.instances = {At(0, 0, -2.2f, 0, 1)};
        check(ImageNeeds(seam, pinhole)[0].level == 0, "the sliver alone");
        // Twice the pixels per side: the same part covers four times as many.
        seam.instances = {At(0, 0, -2.2f), At(0.1f, 0, -2.2f, 0, 1)};
        check(ImageNeeds(seam, Pinhole(1.0f / 2000.0f))[0].level == 0, "the limit is in pixels of the picture");
    }

    // Paths can cross a medium without a wider footprint: its size comes off
    // every distance, down to the finest level.
    {
        TexturePlanInput fog = input;
        fog.instances = {At(0, 0, -8.8f)};
        check(ImageNeeds(fog, pinhole)[0].level == 5, "a surface far away");
        fog.mediaReach = 0.05f;
        check(ImageNeeds(fog, pinhole)[0].level == 5, "a small medium changes little");
        fog.mediaReach = 5.0f;
        check(ImageNeeds(fog, pinhole)[0].level == 3, "a medium half as wide as the distance");
        fog.mediaReach = 9.0f;
        check(ImageNeeds(fog, pinhole)[0].level == 0, "a medium wider than the distance: the finest level");
    }

    // UDIM tiles: each by the triangles inside it.
    {
        Quad nearby(1.0f), distant(1.0f);
        for (Float2& uv : distant.uvs) uv = Float2(uv.u() + 1.0f, uv.v());
        TexturePlanInput tiles;
        tiles.geometries = {nearby.geometry(), distant.geometry()};
        tiles.instances = {At(0, 0, -1.1f, 0, 0), At(0, 0, -8.8f, 0, 1)};
        tiles.images = {Square(4096), Square(4096), Square(4096)};
        const std::array<float, 6> same{1, 0, 0, 0, 1, 0};
        tiles.materials = {{{PlanLookup{0, same, true, 0, 0}, PlanLookup{1, same, true, 1, 0}, PlanLookup{2, same, true, 0, 1}}}};
        const std::vector<ImageNeed> needs = ImageNeeds(tiles, pinhole);
        check(needs[0].level == 2 && needs[1].level == 5 && needs[2].level == kNoRequest, "a level per tile");

        // One image on both: what needs each level, for the order within a budget.
        tiles.materials = {{{PlanLookup{0}}}};
        const ImageNeed both = ImageNeeds(tiles, pinhole)[0];
        check(both.upTo[1] == 0 && both.upTo[2] == needs[0].importance && both.upTo[4] == both.upTo[2],
              "the near surface needs the finer level");
        check(both.upTo[5] == both.importance && both.importance == needs[0].importance + needs[1].importance,
              "the far one the coarser");
    }

    // Budgets. Two images that need level 2; the second covers more of the picture.
    {
        std::vector<PlanImage> images{Square(4096), Square(4096)};
        std::vector<ImageNeed> needs(2);
        needs[0].level = needs[1].level = 2;
        // An image all of whose surface needs the same level.
        auto from = [](uint32_t level, uint64_t importance) {
            ImageNeed need;
            need.level = level;
            need.importance = importance;
            for (uint32_t l = level; l < ImageNeed::kLevels; ++l) need.upTo[l] = importance;
            return need;
        };
        needs[0] = from(2, 10);
        needs[1] = from(2, 1000);
        auto bytes = [&](uint32_t a, uint32_t b) { return StreamedBytes(images[0].image, a) + StreamedBytes(images[1].image, b); };
        using Levels = std::vector<uint32_t>;
        TexturePlan plan = FitNeeds(images, needs, kPlenty);
        check(plan.finest == Levels({2, 2}) && plan.belowNeed == 0 && plan.bytes == bytes(2, 2),
              "nothing finer than needed, whatever the budget");
        check(FitNeeds(images, needs, bytes(2, 2)).finest == Levels({2, 2}), "the needs just fit");
        plan = FitNeeds(images, needs, bytes(2, 2) - 1);
        check(plan.finest == Levels({3, 2}) && plan.belowNeed == 1, "the least important image loses a level");
        check(FitNeeds(images, needs, 0).finest == Levels({5, 5}), "tails are always loaded");
        // A large surface of which only a corner needs the finest level, and a small one all of which does.
        std::vector<ImageNeed> corner{from(2, 1000), from(2, 100)};
        corner[0].upTo[2] = 10;
        check(FitNeeds(images, corner, bytes(2, 2) - 1).finest == Levels({3, 2}),
              "a level counts for what needs it, not for the image's whole surface");
        check(FitNeeds(images, corner, bytes(4, 5)).finest == Levels({4, 5}), "... the coarser ones for all of it");

        // What is loaded stays while it fits, so a view that needs less, or the
        // same again, loads nothing.
        auto kept = [&](Levels const& loaded, uint64_t budget) {
            TexturePlan result = FitNeeds(images, needs, budget);
            KeepLoaded(images, loaded, budget, result);
            check(result.bytes == bytes(result.finest[0], result.finest[1]), "the kept levels are counted");
            return result.finest;
        };
        check(kept({0, 1}, kPlenty) == Levels({0, 1}), "finer levels stay loaded");
        check(kept({4, kNoRequest}, kPlenty) == Levels({2, 2}), "coarser ones are replaced");
        check(kept({1, 0}, bytes(1, 2)) == Levels({1, 2}), "... while they fit the budget");
        check(kept({0, 0}, bytes(2, 2)) == Levels({2, 2}), "no level is kept in place of a needed one");

        // Images the rule does not cover stay whole.
        images[0].whole = true;
        plan = FitNeeds(images, needs, bytes(0, 2) + 16); // FitImages rounds up
        check(plan.finest == Levels({0, 2}) && plan.belowNeed == 0, "a whole image keeps its levels");
        needs[0].level = kNoRequest;
        check(FitNeeds(images, needs, kPlenty).finest[0] == 0, "whole without a need");
        check(FitNeeds(images, needs, bytes(0, 2) - (1u << 20)).finest == Levels({1, 2}),
              "whole images are halved for what the others need");
        images[0].whole = false;
        images[0].keepResolution = true;
        check(FitNeeds(images, needs, 0).finest[0] == 0, "one that keeps its resolution never is");
    }

    // A whole image takes no part in the measuring, and the result does not
    // depend on the threads.
    {
        std::vector<Quad> quads;
        TexturePlanInput many;
        for (int i = 0; i < 40; ++i) quads.emplace_back(0.3f + 0.1f * float(i));
        for (Quad const& q : quads) many.geometries.push_back(q.geometry());
        for (int i = 0; i < 4000; ++i)
            many.instances.push_back(At(float(i % 7) - 3.0f, float(i % 11) - 5.0f, float(i % 113) - 60.0f, i % 5, i % 40));
        for (uint32_t i = 0; i < 5; ++i) {
            many.images.push_back(Square(256u << i, i == 3));
            many.materials.push_back({{PlanLookup{i}}});
        }
        const std::vector<ImageNeed> first = ImageNeeds(many, pinhole);
        check(first[3].level == kNoRequest && first[4].level != kNoRequest, "whole images are not measured");
        for (int run = 0; run < 5; ++run) {
            const std::vector<ImageNeed> again = ImageNeeds(many, pinhole);
            for (size_t i = 0; i < first.size(); ++i)
                check(again[i].level == first[i].level && again[i].importance == first[i].importance, "the same plan again");
        }
    }

    // Clusters of primitives that are far for their size count as a whole: never
    // coarser than one by one, and almost never finer.
    {
        // A wavy sheet of 7200 triangles whose coordinates get denser along it.
        Quad sheet(1.0f);
        sheet.positions.clear();
        sheet.uvs.clear();
        sheet.indices.clear();
        constexpr unsigned kSide = 60;
        for (unsigned y = 0; y <= kSide; ++y)
            for (unsigned x = 0; x <= kSide; ++x) {
                const float u = float(x) / kSide, v = float(y) / kSide;
                sheet.positions.push_back(Float3(u - 0.5f, v - 0.5f, 0.05f * std::sin(20.0f * u)));
                sheet.uvs.push_back(Float2(u * (1.0f + u), v));
                if (x == kSide || y == kSide) continue;
                const unsigned i = y * (kSide + 1) + x;
                for (unsigned corner : {i, i + 1, i + kSide + 2, i, i + kSide + 2, i + kSide + 1}) sheet.indices.push_back(corner);
            }
        TexturePlanInput many;
        many.geometries = {sheet.geometry(), {}};
        for (int i = 0; i < 200; ++i)
            many.geometries[1].spheres.push_back({Float3(0.01f * float(i % 10), 0.01f * float(i / 10), 0.0f), 0.004f});
        many.materials = {{{PlanLookup{0}, PlanLookup{1, {3, 0, 0, 0, 3, 0}}}}, {{PlanLookup{2}}}};
        many.images = {Square(4096), Picture(2048, 1024), Square(1024)};
        for (int i = 0; i < 300; ++i) {
            PlanInstance instance = At(float(i % 9) - 4.0f, float(i % 7) - 3.0f, -1.0f - 0.2f * float(i), uint32_t(i % 4 == 3),
                                       uint32_t(i % 4 == 3));
            const float scale = 0.2f + 0.1f * float(i % 13);
            instance.toWorld[0] = scale;
            instance.toWorld[5] = i % 5 == 0 ? 0.5f * scale : scale;
            instance.toWorld[10] = scale;
            many.instances.push_back(instance);
        }
        const PlanSurfaces surfaces(many);
        int views = 0, finer = 0;
        for (const bool reference : {false, true}) {
            TexturePlanInput other = many;
            other.referenceFilter = reference;
            const PlanSurfaces filtered(other);
            for (float z = 0.0f; z < 400.0f; z = 1.1f * z + 0.3f) {
                PlanCamera camera = Pinhole(1.0f / 1500.0f);
                camera.positions = {Float3(0.0f, 0.0f, z)};
                const std::vector<ImageNeed> exact = filtered.needs(camera, {}, true), together = filtered.needs(camera);
                if (!reference) {
                    const std::vector<ImageNeed> again = surfaces.needs(camera), alone = ImageNeeds(many, camera);
                    for (size_t i = 0; i < again.size(); ++i)
                        check(again[i].level == alone[i].level && again[i].importance == alone[i].importance &&
                                  again[i].level == together[i].level, "surfaces that serve several views");
                }
                for (size_t i = 0; i < exact.size(); ++i) {
                    check(together[i].level <= exact[i].level, "a cluster is never coarser than its primitives");
                    check(together[i].level + 1 >= exact[i].level, "a cluster is a level finer at most");
                    check(Near(float(together[i].importance), float(exact[i].importance), 0.3f), "a cluster's importance");
                    ++views;
                    finer += together[i].level < exact[i].level ? 1 : 0;
                }
            }
        }
        check(views > 300 && finer * 8 < views, "clusters ask for finer levels in " + std::to_string(finer) + " of " +
              std::to_string(views) + " cases");
    }

    if (failures == 0) std::cout << "texture plan: all checks passed\n";
    return failures == 0 ? 0 : 1;
}
