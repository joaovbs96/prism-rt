// Texture sizes planned from the camera (src/device/gpu/texture_plan.h): the
// footprint of the distance rule against the renderer's own camera rays, its
// exceptions, UDIM tiles, and what goes first when the budget is short.

#include "camera/camera_rays.h"
#include "device/gpu/texture_plan.h"

#include <algorithm>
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

PlanImage Square(uint32_t size, bool whole = false)
{
    PlanImage result;
    result.image.width = result.image.height = size;
    result.image.levels = 1;
    for (uint32_t s = size; s > 1; s /= 2) ++result.image.levels;
    result.image.tailLevel = TailLevel(size, size, result.image.levels, 128);
    result.whole = whole;
    return result;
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
        check(plan.finest == std::vector<uint32_t>({5, 1, 5}), "images nothing reads keep their tail");
    }

    // A sliver at a seam, its coordinates stretched over a few texels, asks for
    // nothing while it is a negligible part of the image's surface.
    {
        const Quad large(2.0f);
        Quad sliver(0.02f);
        for (Float2& uv : sliver.uvs) uv = Float2(0.001f * uv.u(), 0.001f * uv.v());
        TexturePlanInput seam = input;
        seam.geometries = {large.geometry(), sliver.geometry()};
        seam.instances = {At(0, 0, -2.2f), At(0.1f, 0, -2.2f, 0, 1)}; // 1/10000 of the square's area
        check(ImageNeeds(seam, pinhole)[0].level == 2, "a negligible sliver");
        check(ImageNeeds(seam, pinhole, 0.0)[0].level == 0, "... counts when nothing may be left out");
        seam.instances[1].toWorld[0] = seam.instances[1].toWorld[5] = 5.0f; // 1/400
        check(ImageNeeds(seam, pinhole)[0].level == 0, "a small stretched part that is not negligible");
        seam.instances.pop_back();
        seam.instances[0].geometry = 1;
        check(ImageNeeds(seam, pinhole)[0].level == 0, "the sliver alone");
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
    }

    // Budgets. Two images that need level 2; `important` covers more of the picture.
    {
        std::vector<PlanImage> images{Square(4096), Square(4096)};
        std::vector<ImageNeed> needs(2);
        needs[0].level = needs[1].level = 2;
        needs[0].importance = 10;
        needs[1].importance = 1000;
        const uint64_t atNeed = StreamedBytes(images[0].image, 2);
        const uint64_t withExtra = StreamedBytes(images[0].image, 1);
        TexturePlan plan = FitNeeds(images, needs, kPlenty);
        check(plan.finest == std::vector<uint32_t>({1, 1}) && plan.extraLevels == 2 && plan.belowNeed == 0 &&
                  plan.bytes == 2 * withExtra, "the filter's extra level while there is room");
        check(FitNeeds(images, needs, kPlenty, false).finest == std::vector<uint32_t>({2, 2}), "without the extra level");
        plan = FitNeeds(images, needs, atNeed + withExtra);
        check(plan.finest == std::vector<uint32_t>({2, 1}) && plan.extraLevels == 1, "one extra level: the important image's");
        plan = FitNeeds(images, needs, 2 * atNeed);
        check(plan.finest == std::vector<uint32_t>({2, 2}) && plan.extraLevels == 0 && plan.belowNeed == 0,
              "the extra levels go before any the view needs");
        plan = FitNeeds(images, needs, 2 * atNeed - 1);
        check(plan.finest == std::vector<uint32_t>({3, 2}) && plan.extraLevels == 0 && plan.belowNeed == 1,
              "the least important image loses a level");
        plan = FitNeeds(images, needs, 0);
        check(plan.finest == std::vector<uint32_t>({5, 5}), "tails are always loaded");
        // Images the rule does not cover stay whole; the others give way.
        images[0].whole = true;
        plan = FitNeeds(images, needs, StreamedBytes(images[0].image, 0) + StreamedBytes(images[1].image, 3));
        check(plan.finest == std::vector<uint32_t>({0, 3}), "a whole image keeps its levels");
        needs[0].level = kNoRequest;
        check(FitNeeds(images, needs, kPlenty).finest[0] == 0, "whole without a need");
        plan = FitNeeds(images, needs, StreamedBytes(images[0].image, 1) + (1u << 20));
        check(plan.finest[0] == 1, "whole images alone over the budget are halved");
    }

    // Within the budget everything is loaded, whatever the view needs.
    {
        TexturePlanInput all = input;
        all.instances = {At(0, 0, -20.0f)};
        const uint64_t whole = StreamedBytes(all.images[0].image, 0);
        const TexturePlan fits = PlanTextures(all, pinhole, whole);
        check(fits.finest == std::vector<uint32_t>({0}) && fits.bytes == whole, "all fits: whole");
        check(PlanTextures(all, pinhole, whole - 1).finest == std::vector<uint32_t>({5}), "a byte short: planned");
        check(PlanTextures(all, pinhole, whole - 1, false).finest == std::vector<uint32_t>({5}), "... the tail bounds it");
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

    if (failures == 0) std::cout << "texture plan: all checks passed\n";
    return failures == 0 ? 0 : 1;
}
