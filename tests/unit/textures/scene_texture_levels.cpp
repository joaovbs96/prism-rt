// Which levels of a scene's images a device loads (texture_plan_scene.h): whole
// ones while they fit, else those the camera needs, within the limits of each image.
//   prism_scene_texture_levels_test
#include "../scoped_cache_dir.h"
#include "color/color_management.h"
#include "device/gpu/texture_plan_scene.h"
#include "material/builtin_materials.h"
#include "scene/scene_manager.h"
#include "texture/texture.h"
#include "texture/texture_service.h"

#include <OpenImageIO/imagebuf.h>
#include <OpenImageIO/imagebufalgo.h>

#include <fstream>
#include <iostream>
#include <utility>

using namespace prism::device::gpu;
using prism::device::ViewTextures;
using Levels = std::vector<uint32_t>;

namespace {

int failures = 0;

void check(Levels const& found, Levels const& expected, std::string const& what)
{
    if (found == expected) return;
    ++failures;
    std::cerr << "FAILED: " << what << ":";
    for (uint32_t level : found) std::cerr << ' ' << level;
    std::cerr << '\n';
}

// A material that reads `image` at the texture coordinates.
class Textured : public Diffuse {
public:
    explicit Textured(std::shared_ptr<const prism::TextureResource> image) : Diffuse(nullptr), m_image(std::move(image)) {}
    std::vector<prism::TextureUse> textureUses() const override
    {
        prism::TextureUse use;
        use.image = m_image;
        use.kind = kind;
        return {use};
    }
    bool scatteringMedium() const override { return scatters; }
    bool scatters = false;
    prism::TextureUse::Kind kind = prism::TextureUse::Kind::Mapped;

private:
    std::shared_ptr<const prism::TextureResource> m_image;
};

// Adds a square of side 2 facing +z, `wide` times as wide, one image across it.
void AddSquare(Mesh& mesh, float x, float z, Material* material, float wide = 1.0f)
{
    const unsigned base = unsigned(mesh.vertices.size());
    for (Float2 c : {Float2(0, 0), Float2(1, 0), Float2(1, 1), Float2(0, 1)}) {
        mesh.vertices.push_back(Float3(x + wide * (2 * c.u() - 1), 2 * c.v() - 1, z));
        mesh.normals.push_back(Float3(0, 0, 1));
        mesh.texcoords.push_back(c);
    }
    for (unsigned i : {0u, 1u, 2u, 0u, 2u, 3u}) mesh.indices.push_back(base + i);
    mesh.material_override = material;
}

} // namespace

int main()
{
    ScopedCacheDir cache("scene-texture-levels");
    auto service = prism::TextureService::Acquire();
    std::vector<std::shared_ptr<const prism::TextureResource>> images;
    for (float value : {0.25f, 0.75f}) {
        OIIO::ImageBuf pixels(OIIO::ImageSpec(8, 8, 1, OIIO::TypeDesc::FLOAT));
        OIIO::ImageBufAlgo::fill(pixels, {value});
        images.push_back(service->prepare(pixels));
    }
    RTCDevice embree = rtcNewDevice(nullptr);
    {
        Textured nearby(images[0]), distant(images[1]);
        SceneManager scene(embree, prism::color::ColorManagement::Create({}));
        Mesh first, second;
        AddSquare(first, 0, -2.2f, &nearby); // 4.5 texels of 4096 per pixel: level 2
        AddSquare(second, 5, -8.8f, &distant); // at least 18: level 4
        scene.attachMesh(&first);
        scene.attachMesh(&second);
        scene.commitScene();

        // The device stores both at 4096 x 4096, 85 MiB each.
        DeviceImages device;
        device.stored = {StoredImage(*images[0], prism::gpu_texture::Component::Unorm8),
                         StoredImage(*images[1], prism::gpu_texture::Component::Srgb8)};
        if (device.stored[0].texelBytes != 1 || device.stored[0].levels != 4) {
            ++failures;
            std::cerr << "FAILED: an 8 x 8 image of one 8-bit channel\n";
        }
        for (StreamedImage& image : device.stored) image = {4096, 4096, 13, 4, 5};
        const uint64_t whole = 2 * StreamedBytes(device.stored[0], 0), half = whole / 2;
        PlanCamera camera;
        camera.pixelAngle = 0.001f;
        auto levels = [&](PlanCamera const* view, uint64_t budget) {
            return ChooseTextureLevels(scene, images, device, view, budget).finest;
        };

        check(levels(&camera, whole), {0, 0}, "images that fit are whole");
        check(levels(&camera, half), {2, 4}, "the levels the camera needs");
        check(levels(nullptr, half), {1, 1}, "without a camera, halved to fit");
        scene.textureStreaming = false;
        check(levels(&camera, half), {1, 1}, "without texture streaming too");
        scene.textureStreaming = true;

        device.limit = {3, 0};
        check(levels(&camera, half), {3, 4}, "a limit beyond the need");
        device.limit = {1, 0};
        check(levels(&camera, half), {2, 4}, "a need beyond the limit");
        check(levels(&camera, whole), {1, 0}, "a limit on whole images");
        device.loaded = {0, kNoRequest};
        check(levels(&camera, half), {1, 4}, "loaded levels stay down to the limit");
        device.limit.clear();
        device.loaded = {1, 5};
        check(levels(&camera, half), {1, 4}, "loaded levels stay, missing ones are added");
        PlanCamera repeatable = camera;
        repeatable.textures = ViewTextures::Repeatable;
        const std::vector<uint32_t> after = levels(&repeatable, half);
        device.loaded.clear();
        check(after, levels(&camera, half), "... unless the levels must not depend on them");
        device.loaded.clear();

        // A final image loads what its view needs of large images that fit.
        {
            PlanCamera final = camera;
            final.textures = ViewTextures::Final;
            auto fitting = [&](PlanCamera const& view, uint64_t plannedFrom) {
                return ChooseTextureLevels(scene, images, device, &view, whole, nullptr, plannedFrom).finest;
            };
            check(fitting(final, whole - 1), {2, 4}, "a final image of large images that fit");
            check(fitting(final, whole), {0, 0}, "... of images too small to plan for");
            check(fitting(camera, 0), {0, 0}, "a viewport's images that fit stay whole");
            check(fitting(repeatable, 0), {0, 0}, "... also when its levels must not depend on others");
            device.loaded = {0, 0};
            check(fitting(final, 0), {2, 4}, "a final image's levels do not depend on loaded ones");
            device.loaded.clear();
            scene.textureStreaming = false;
            check(fitting(final, 0), {0, 0}, "a final image without texture streaming");
            scene.textureStreaming = true;
        }

        device.pinned = {false, true};
        check(levels(&camera, half + (half >> 2)), {2, 0}, "a pinned image keeps its resolution");
        device.pinned.clear();

        // Views of one scene share what planning takes from it; an edited scene, or
        // one without a state, is measured again.
        {
            std::shared_ptr<ScenePlan> kept;
            auto plan = [&](uint64_t budget) { return ChooseTextureLevels(scene, images, device, &camera, budget, &kept).finest; };
            auto expect = [&](bool condition, char const* what) {
                if (condition) return;
                ++failures;
                std::cerr << "FAILED: " << what << '\n';
            };
            scene.state = 1;
            check(plan(half), {2, 4}, "a kept plan's first view");
            const std::weak_ptr<ScenePlan> first = kept;
            camera.pixelAngle = 0.002f;
            check(plan(half), {3, 5}, "a kept plan's second view");
            expect(kept && first.lock() == kept, "a second view shares the plan");
            device.limit = {1, 0};
            check(plan(half), {3, 5}, "a kept plan with another limit");
            expect(first.expired(), "images of another size are measured again");
            device.limit.clear();
            plan(half);
            const std::weak_ptr<ScenePlan> second = kept;
            scene.state = 2;
            plan(half);
            expect(kept && second.expired(), "an edited scene is measured again");
            const std::weak_ptr<ScenePlan> third = kept;
            plan(whole);
            expect(!kept && third.expired(), "whole images need no plan");
            // Settings that change where images are read finely, without another state.
            auto changes = [&](char const* what, auto& setting, auto value) {
                plan(half);
                const std::weak_ptr<ScenePlan> before = kept;
                const auto old = std::exchange(setting, value);
                plan(half);
                expect(before.expired(), what);
                setting = old;
            };
            changes("another texture filtering", scene.textureFiltering, prism::TextureFiltering::Bilinear);
            changes("another filter of the GPU", scene.gpuTextureFilter, prism::GpuTextureFilter::Reference);
            changes("another glass solver mode", scene.mneeMode, prism::MneeMode::Off);
            changes("another caustic pass", scene.causticPassMode, prism::CausticPassMode::On);
            changes("other pinned images", device.pinned, std::vector<bool>{false, true});
            scene.state = 0;
            plan(half);
            const std::weak_ptr<ScenePlan> unnamed = kept;
            plan(half);
            expect(unnamed.expired(), "a scene without a state is measured again");
            camera.pixelAngle = 0.001f;
        }

        // A second material that names the first image without showing where it reads
        // it: its surfaces may want any level.
        Textured hidden(images[0]);
        hidden.kind = prism::TextureUse::Kind::Unseen;
        Mesh third;
        AddSquare(third, -5, -8.8f, &hidden);
        scene.attachMesh(&third);
        scene.commitScene();
        auto show = [&](Mesh const& mesh, bool shown) {
            for (auto const& [id, geometry] : scene.placements())
                if (geometry == &mesh) {
                    if (shown) scene.disabled_placements.erase(id);
                    else scene.disabled_placements.insert(id);
                }
        };
        check(levels(&camera, whole - 1), {0, 4}, "an image one of two materials reads unseen");
        show(third, false);
        check(levels(&camera, whole - 1), {2, 4}, "... which no surface shows");

        // An image four times as wide as high on a surface of that shape: the
        // reference filter counts the texels of the smaller side.
        Mesh banner;
        AddSquare(banner, 0, -8.8f, &nearby, 4.0f);
        scene.attachMesh(&banner);
        scene.commitScene();
        show(first, false);
        device.stored[0].height = 1024;
        const uint64_t both = StreamedBytes(device.stored[0], 0) + StreamedBytes(device.stored[1], 0);
        check(levels(&camera, both - 1), {2, 4}, "a wide image, sampled");
        scene.gpuTextureFilter = prism::GpuTextureFilter::Reference;
        check(levels(&camera, both - 1), {0, 4}, "a wide image through the reference filter");
        scene.gpuTextureFilter = prism::GpuTextureFilter::Hardware;
        device.stored[0].height = 4096;
        show(first, true);
        show(banner, false);

        // One file that a light and a material read is two images on the device, and
        // the light's stays whole.
        {
            const std::filesystem::path file = cache.path() / "shared.ppm";
            std::ofstream(file, std::ios::binary) << "P6\n8 8\n255\n" << std::string(192, 'a');
            const ImageTexture<Color3> light(file);
            const auto read = service->prepare(file, prism::MdlTexturePrepareOptions(1.0f));
            Textured screen(read);
            Mesh fourth;
            AddSquare(fourth, 5, -8.8f, &screen);
            SceneManager lit(embree, prism::color::ColorManagement::Create({}));
            lit.attachMesh(&fourth);
            lit.commitScene();
            check(ChooseTextureLevels(lit, {light.resource, read}, device, &camera, whole - 1).finest, {0, 4},
                  "a file a light and a material read");
        }

        auto levelsOf = [&](SceneManager& other) {
            return ChooseTextureLevels(other, images, device, &camera, whole - 1).finest;
        };
        // What the plan takes from a scene's placements; the first image is read by
        // none of them unless said, and stays whole. Two whole images do not quite fit:
        // the second gives up a level.
        {
            Mesh square;
            AddSquare(square, 0, 0, &distant);
            RTCScene prototype = rtcNewScene(embree);
            square.setupEmbree(embree, prototype);
            rtcCommitScene(prototype);
            auto place = [&](float scale) {
                SceneManager instanced(embree, prism::color::ColorManagement::Create({}));
                RTCGeometry instance = rtcNewGeometry(embree, RTC_GEOMETRY_TYPE_INSTANCE);
                rtcSetGeometryInstancedScene(instance, prototype);
                const float toWorld[12] = {scale, 0, 0, 5, 0, scale, 0, 0, 0, 0, scale, -8.8f};
                rtcSetGeometryTransform(instance, 0, RTC_FORMAT_FLOAT3X4_ROW_MAJOR, toWorld);
                rtcCommitGeometry(instance);
                instanced.place(int(rtcAttachGeometry(instanced.scene, instance)), &square, true);
                rtcReleaseGeometry(instance);
                instanced.commitScene();
                return levelsOf(instanced);
            };
            check(place(1.0f), {0, 4}, "an instance where it is placed");
            check(place(4.0f), {0, 2}, "an instance of four times the size");
            rtcReleaseScene(prototype);
        }
        {
            Mesh squares;
            AddSquare(squares, 0, -2.2f, nullptr);
            AddSquare(squares, 5, -8.8f, nullptr);
            squares.material_override = &nearby;
            SceneManager placed(embree, prism::color::ColorManagement::Create({}));
            placed.attachMesh(&squares);
            placed.commitScene();
            const int id = (*placed.placements().begin()).first;
            check(levelsOf(placed), {2, 0}, "a mesh's own material");
            placed.bind(id, {&distant, TriangleMaterials(std::vector<Material*>{&nearby, &nearby})});
            check(levelsOf(placed), {2, 4}, "materials bound to triangles");

            auto motion = std::make_shared<prism::motion::Inputs>();
            motion->placements[id];
            placed.setMotion(motion);
            check(levelsOf(placed), {0, 1}, "what moves during the shutter is not measured");
            placed.setMotion(nullptr);

            squares.type = RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE; // as a placement of curves
            placed.place(id, &squares, false);
            check(levelsOf(placed), {0, 1}, "curves are not measured");
            squares.type = RTC_GEOMETRY_TYPE_TRIANGLE;
            placed.place(id, &squares, false);
            check(levelsOf(placed), {2, 4}, "... only those");

            squares.texcoords.clear(); // every lookup reads one point of the image, unfiltered
            check(levelsOf(placed), {0, 1}, "a mesh without texture coordinates");
        }

        distant.scatters = true; // paths may cross its square, 2.8 wide
        check(levels(&camera, whole - 1), {0, 3}, "distances shorten by the size of a medium");
    }
    rtcReleaseDevice(embree);
    if (failures) return 1;
    std::cout << "scene texture levels: all checks passed\n";
    return 0;
}
