#include "texture_plan_scene.h"

#include "device/gpu/texture_budget.h"
#include "motion/motion_layer.h"
#include "scene/batched_spheres.h"
#include "scene/scene_manager.h"
#include "scene/volume_grid.h"
#include "texture/texture_service.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <map>
#include <tuple>
#include <unordered_map>

namespace prism::device::gpu {

namespace {

// Whether paths meet the material without a footprint: the glass solver's chains
// and the caustic pass's light paths, which read level 0.
bool ReadWithoutFootprint(SceneManager const& scene, Material const& material)
{
    if (scene.mneeMode != prism::MneeMode::Off && material.smoothGlassIor() > 0.0f) return true;
    return scene.causticPassMode != prism::CausticPassMode::Off &&
        (material.smoothLobes() || material.thinTransmissive() || !material.noCutout());
}

// The material of a primitive as SceneManager::getMaterial finds it.
Material* PlacedMaterial(SceneManager& scene, int id, Geometry* geometry, unsigned primitive)
{
    if (auto const* binding = scene.binding(id)) {
        if (Material* own = binding->triangles.at(size_t(primitive))) return own;
        if (binding->fallback) return binding->fallback;
    }
    try {
        return geometry->getMaterial(primitive, scene.instanced(id) ? unsigned(id) : RTC_INVALID_GEOMETRY_ID);
    } catch (std::exception const&) {
        return nullptr;
    }
}

size_t PrimitiveCount(Geometry const* geometry)
{
    if (auto const* mesh = dynamic_cast<Mesh const*>(geometry)) return mesh->indices.size() / 3;
    if (auto const* spheres = dynamic_cast<BatchedSpheres const*>(geometry)) return spheres->entries.size();
    return geometry->type == RTC_GEOMETRY_TYPE_SPHERE_POINT ? 1 : 0;
}

PlanGeometry MakeGeometry(Geometry const* geometry, size_t primitives)
{
    PlanGeometry result;
    if (auto const* mesh = dynamic_cast<Mesh const*>(geometry)) {
        result.positions = mesh->vertices.data();
        result.vertices = mesh->vertices.size();
        if (mesh->texcoords.size() >= mesh->vertices.size()) result.texcoords = mesh->texcoords.data();
        result.indices = mesh->indices.data();
        result.triangles = primitives;
        return result;
    }
    result.spheres.resize(primitives);
    for (size_t i = 0; i < primitives; ++i)
        geometry->analyticSphere(unsigned(i), &result.spheres[i].center, &result.spheres[i].radius);
    return result;
}

struct Box {
    Float3 low{std::numeric_limits<float>::max()}, high{std::numeric_limits<float>::lowest()};

    void add(Float3 const& p)
    {
        low = Float3(std::min(low.x(), p.x()), std::min(low.y(), p.y()), std::min(low.z(), p.z()));
        high = Float3(std::max(high.x(), p.x()), std::max(high.y(), p.y()), std::max(high.z(), p.z()));
    }
    float diagonal() const { return low.x() <= high.x() ? (high - low).length() : 0.0f; }
};

// The diagonal of the box around all volumes that scatter.
float VolumeReach(SceneManager const& scene)
{
    Box box;
    if (!scene.volumes) return 0.0f;
    for (prism::volume::Placed const& placed : scene.volumes->volumes) {
        const bool scatters = placed.table || placed.sigmaS[0] > 0.0f || placed.sigmaS[1] > 0.0f || placed.sigmaS[2] > 0.0f;
        if (!placed.grid || placed.emission || !scatters) continue;
        const prism::Matrix4d toWorld = placed.worldToIndex.inverse();
        std::array<float, 3> const& low = placed.grid->boxMin;
        std::array<float, 3> const& high = placed.grid->boxMax;
        for (int corner = 0; corner < 8; ++corner) {
            const prism::Vec3d p = toWorld.transform(prism::Vec3d(corner & 1 ? high[0] : low[0],
                                                                  corner & 2 ? high[1] : low[1],
                                                                  corner & 4 ? high[2] : low[2]));
            box.add(Float3(float(p[0]), float(p[1]), float(p[2])));
        }
    }
    return box.diagonal();
}

// The diagonal of a geometry's box in its own space.
float ObjectSize(PlanGeometry const& geometry)
{
    Box box;
    for (size_t i = 0; i < geometry.vertices; ++i) box.add(geometry.positions[i]);
    for (PlanSphere const& sphere : geometry.spheres) {
        const Float3 r(std::abs(sphere.radius));
        box.add(sphere.center - r);
        box.add(sphere.center + r);
    }
    return box.diagonal();
}

} // namespace

ScenePlanInput MakeScenePlanInput(SceneManager& scene,
                                  std::vector<std::shared_ptr<const prism::TextureResource>> const& images,
                                  std::vector<StreamedImage> const& stored, std::vector<bool> const& pinned)
{
    ScenePlanInput result;
    TexturePlanInput& input = result.input;
    input.images.resize(images.size());
    input.referenceFilter = scene.gpuTextureFilter == prism::GpuTextureFilter::Reference;
    std::unordered_multimap<std::string, uint32_t> index; // files several images share
    for (size_t i = 0; i < images.size(); ++i) {
        input.images[i].image = stored[i];
        input.images[i].keepResolution = i < pinned.size() && pinned[i];
        input.images[i].whole = scene.textureFiltering != prism::TextureFiltering::Filtered;
        index.emplace(images[i]->preparedPath().string(), uint32_t(i));
    }
    std::vector<bool> read(images.size(), false); // by a material that says where

    std::vector<bool> scatters; // per material: paths scatter behind its surfaces
    std::unordered_map<Material*, uint32_t> materials;
    auto material = [&](Material* placed) {
        auto [found, added] = materials.emplace(placed, uint32_t(input.materials.size()));
        if (!added) return found->second;
        PlanMaterial& plan = input.materials.emplace_back();
        scatters.push_back(placed && placed->scatteringMedium());
        if (!placed) return found->second;
        // A use the material does not show counts like an unknown one: under some
        // condition its surfaces may read the image.
        const bool whole = ReadWithoutFootprint(scene, *placed);
        for (prism::TextureUse const& use : placed->textureUses()) {
            const auto [begin, end] = index.equal_range(use.image->preparedPath().string());
            for (auto image = begin; image != end; ++image) {
                read[image->second] = true;
                if (whole || use.kind != prism::TextureUse::Kind::Mapped) input.images[image->second].whole = true;
                else plan.lookups.push_back({image->second, use.map, use.tiled, use.tileU, use.tileV});
            }
        }
        return found->second;
    };
    auto keepWhole = [&](uint32_t used) {
        for (PlanLookup const& lookup : input.materials[used].lookups) input.images[lookup.image].whole = true;
    };

    std::unordered_map<Geometry*, uint32_t> geometries;
    std::vector<size_t> primitives; // per geometry
    std::vector<float> sizes;       // per geometry: ObjectSize, once measured (else negative)
    float mediumReach = 0.0f;       // the size of the largest object that paths scatter in
    // Placements of equal geometry and binding share their materials.
    struct Table {
        uint32_t material = 0;
        std::vector<uint32_t> const* perPrimitive = nullptr;
        bool scatters = false; // behind some primitive
    };
    std::map<std::tuple<Geometry*, Material*, void const*>, Table> tables;
    for (auto const& [id, geometry] : scene.placements()) {
        if (!geometry || scene.disabled_placements.contains(id)) continue;
        const bool curves = scene.curves(id);
        auto [known, added] = geometries.emplace(geometry, uint32_t(input.geometries.size()));
        if (added) {
            primitives.push_back(curves ? 1 : PrimitiveCount(geometry));
            input.geometries.push_back(curves ? PlanGeometry{} : MakeGeometry(geometry, primitives.back()));
            sizes.push_back(-1.0f);
        }
        const size_t count = primitives[known->second];
        if (count == 0) continue;
        auto const* binding = scene.binding(id);
        const auto key = std::tuple{geometry, binding ? binding->fallback : nullptr,
                                    binding ? binding->triangles.storage() : nullptr};
        auto table = tables.find(key);
        if (table == tables.end()) {
            std::vector<uint32_t> perPrimitive(count);
            Material* last = nullptr;
            for (size_t p = 0; p < count; ++p) {
                Material* placed = PlacedMaterial(scene, id, geometry, unsigned(p));
                perPrimitive[p] = p > 0 && placed == last ? perPrimitive[p - 1] : material(placed);
                last = placed;
            }
            Table made{perPrimitive.front(), nullptr};
            made.scatters = std::any_of(perPrimitive.begin(), perPrimitive.end(), [&](uint32_t m) { return scatters[m]; });
            if (std::any_of(perPrimitive.begin(), perPrimitive.end(), [&](uint32_t m) { return m != made.material; })) {
                result.tables.push_back(std::make_unique<std::vector<uint32_t>>(std::move(perPrimitive)));
                made.perPrimitive = result.tables.back().get();
            }
            table = tables.emplace(key, made).first;
        }
        // Curves are not measured, nor what moves during the shutter.
        if (curves || (scene.motion && scene.motion->placements.contains(id))) {
            if (!table->second.perPrimitive) keepWhole(table->second.material);
            else for (uint32_t used : *table->second.perPrimitive) keepWhole(used);
            continue;
        }
        PlanInstance instance;
        instance.geometry = known->second;
        instance.material = table->second.material;
        instance.materials = table->second.perPrimitive ? table->second.perPrimitive->data() : nullptr;
        if (scene.instanced(id))
            if (RTCGeometry embree = rtcGetGeometry(scene.scene, unsigned(id)))
                rtcGetGeometryTransform(embree, 0.0f, RTC_FORMAT_FLOAT3X4_ROW_MAJOR, instance.toWorld.data());
        if (table->second.scatters) {
            float& size = sizes[known->second];
            if (size < 0.0f) size = ObjectSize(input.geometries[known->second]);
            mediumReach = std::max(mediumReach, size * LargestScale(instance.toWorld));
        }
        input.instances.push_back(instance);
    }
    input.mediaReach = mediumReach + VolumeReach(scene);
    for (size_t i = 0; i < images.size(); ++i)
        if (!read[i]) input.images[i].whole = true;
    return result;
}

StreamedImage StoredImage(prism::TextureResource const& image, gpu_texture::Component component)
{
    StreamedImage stored;
    stored.width = uint32_t(std::max(1, image.width()));
    stored.height = uint32_t(std::max(1, image.height()));
    stored.levels = gpu_texture::FullChainLevels(stored.width, stored.height);
    const int channels = std::clamp(image.channels(), 1, 4);
    stored.texelBytes = uint32_t(channels == 3 ? 4 : channels) * gpu_texture::ComponentBytes(component);
    stored.tailLevel = TailLevel(stored.width, stored.height, stored.levels, 128);
    return stored;
}

class ScenePlan {
public:
    ScenePlan(SceneManager& scene, std::vector<std::shared_ptr<const prism::TextureResource>> const& images,
              std::vector<StreamedImage> const& stored, std::vector<bool> const& pinned)
        : made(MakeScenePlanInput(scene, images, stored, pinned)), surfaces(made.input), m_scene(&scene),
          m_state(scene.state), m_filtering(scene.textureFiltering), m_filter(scene.gpuTextureFilter),
          m_mnee(scene.mneeMode), m_causticPass(scene.causticPassMode),
          m_images(images.begin(), images.end()), m_stored(stored), m_pinned(pinned) {}

    // Whether this is the plan of the scene as it is, with these images. A scene
    // may keep its state while its settings change: all that MakeScenePlanInput
    // reads are compared here.
    bool of(SceneManager const& scene, std::vector<std::shared_ptr<const prism::TextureResource>> const& images,
            std::vector<StreamedImage> const& stored, std::vector<bool> const& pinned) const
    {
        const auto same = [](StreamedImage const& a, StreamedImage const& b) {
            return a.width == b.width && a.height == b.height && a.levels == b.levels && a.texelBytes == b.texelBytes &&
                a.tailLevel == b.tailLevel;
        };
        const auto sameImage = [](std::weak_ptr<const prism::TextureResource> const& a, auto const& b) { return a.lock() == b; };
        return scene.state != 0 && m_state == scene.state && m_scene == &scene && m_pinned == pinned &&
            m_filtering == scene.textureFiltering && m_filter == scene.gpuTextureFilter &&
            m_mnee == scene.mneeMode && m_causticPass == scene.causticPassMode &&
            std::equal(m_stored.begin(), m_stored.end(), stored.begin(), stored.end(), same) &&
            std::equal(m_images.begin(), m_images.end(), images.begin(), images.end(), sameImage);
    }

    const ScenePlanInput made;
    const PlanSurfaces surfaces; // refers to `made`

private:
    SceneManager const* m_scene;
    uint64_t m_state;
    prism::TextureFiltering m_filtering;
    prism::GpuTextureFilter m_filter;
    prism::MneeMode m_mnee;
    prism::CausticPassMode m_causticPass;
    std::vector<std::weak_ptr<const prism::TextureResource>> m_images;
    std::vector<StreamedImage> m_stored;
    std::vector<bool> m_pinned;
};

SceneTextureLevels ChooseTextureLevels(SceneManager& scene,
                                       std::vector<std::shared_ptr<const prism::TextureResource>> const& images,
                                       DeviceImages const& device, PlanCamera const* camera, uint64_t budget,
                                       std::shared_ptr<ScenePlan>* kept, uint64_t plannedFrom)
{
    const size_t count = images.size();
    SceneTextureLevels result;
    result.finest.assign(count, 0);
    // The plan sees each image at the size it may have at most.
    std::vector<StreamedImage> stored = device.stored;
    for (size_t i = 0; i < count; ++i) {
        const uint32_t limit = i < device.limit.size() ? std::min(device.limit[i], std::max(1u, stored[i].levels) - 1) : 0;
        result.finest[i] = limit;
        stored[i].width = std::max(1u, stored[i].width >> limit);
        stored[i].height = std::max(1u, stored[i].height >> limit);
        stored[i].levels = std::max(1u, stored[i].levels) - limit;
        stored[i].tailLevel -= std::min(stored[i].tailLevel, limit);
        result.bytes += StreamedBytes(stored[i], 0);
    }
    std::shared_ptr<ScenePlan> own;
    std::shared_ptr<ScenePlan>& scenePlan = kept ? *kept : own;
    const bool final = camera && camera->textures == ViewTextures::Final && scene.textureStreaming;
    if (result.bytes <= (final ? std::min(budget, plannedFrom) : budget)) {
        scenePlan.reset();
        return result;
    }
    if (!camera || !scene.textureStreaming) {
        scenePlan.reset();
        std::vector<ImageFootprint> footprints(count);
        for (size_t i = 0; i < count; ++i)
            footprints[i] = {int(stored[i].width), int(stored[i].height), 1, int(stored[i].texelBytes),
                             i < device.pinned.size() && device.pinned[i]};
        const std::vector<int> shift = FitImages(footprints, budget);
        result.bytes = 0;
        for (size_t i = 0; i < count; ++i) {
            result.finest[i] += uint32_t(shift[i]);
            result.halved += shift[i] > 0 ? 1 : 0;
            result.bytes += StreamedBytes(stored[i], uint32_t(shift[i]));
        }
        return result;
    }
    if (!scenePlan || !scenePlan->of(scene, images, stored, device.pinned)) {
        scenePlan.reset(); // before the next one takes memory
        scenePlan = std::make_shared<ScenePlan>(scene, images, stored, device.pinned);
    }
    std::vector<PlanImage> const& planImages = scenePlan->made.input.images;
    TexturePlan plan = FitNeeds(planImages, scenePlan->surfaces.needs(*camera), budget);
    if (camera->textures == ViewTextures::Interactive) {
        std::vector<uint32_t> loaded = device.loaded;
        loaded.resize(count, kNoRequest);
        for (size_t i = 0; i < count; ++i)
            if (loaded[i] != kNoRequest) loaded[i] -= std::min(loaded[i], result.finest[i]);
        KeepLoaded(planImages, loaded, budget, plan);
    }
    for (size_t i = 0; i < count; ++i) result.finest[i] += plan.finest[i];
    result.bytes = plan.bytes;
    result.belowNeed = plan.belowNeed;
    result.planned = true;
    return result;
}

} // namespace prism::device::gpu
