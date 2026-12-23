#include <prism/gltf.h>

#include "core/scene_file_loader.h"
#include "gltf/gltf_scene.h"
#include "material/material_environment.h"
#include "renderer/renderer_context.h"
#include "scene/scene_internal.h"

#include <cstdlib>
#include <map>

namespace prism::gltf {

LoadResult Load(Scene& scene, std::filesystem::path const& path, LoadOptions const& options)
{
    if (!std::filesystem::exists(path)) throw Error(ErrorCode::NotFound, "glTF file not found: " + Utf8(path));
    if (std::optional<LoadResult> loaded = LoadThroughPlugin(scene, path, {".gltf", ".glb"}, options))
        return std::move(*loaded);
    RendererContext& renderer = detail::SceneAccess::context(scene);
    // Material problems of the load go to the scene's renderer (strict mode).
    prism::logging::Bind logBinding(&renderer.logger());
    std::shared_ptr<glTFMesh> mesh;
    try {
        const bool materialx = !renderer.options().materials.materialxLibraries.empty();
        // Named once on stderr; the materials then render with the error material.
        if (!materialx) prism::materials::CheckMaterialEnvironment("", "");
        mesh = std::make_shared<glTFMesh>(path, materialx, renderer.materialSettings(), options.variant);
    } catch (Error const&) {
        throw;
    } catch (std::exception const& error) {
        throw Error(ErrorCode::InvalidArgument, error.what());
    }
    if (mesh->indices.empty() && mesh->prototypes().empty())
        throw Error(ErrorCode::InvalidArgument, "Scene contains no renderable geometry");
    // glTF's units are metres (auto media units read media values in metres).
    detail::SceneAccess::setFileMetersPerUnit(scene, 1.0);

    LoadResult result;
    // One scene material per glTF material in use (-1, the default material, first).
    std::map<int, MaterialId> materialIds;
    std::map<std::string, MaterialId> documents;
    for (auto const& [index, source] : mesh->materialSources()) {
        MaterialId id;
        if (source.desc) {
            auto& known = documents[source.desc->path];
            if (!known) known = detail::SceneAccess::addConvertedMaterial(scene, *source.desc);
            id = known;
            ++result.materials;
        } else {
            id = detail::SceneAccess::addCompiledMaterial(
                scene, std::shared_ptr<Material>(std::shared_ptr<Material>(), ErrorMaterial::Shared()),
                "glTF material " + std::to_string(index));
            ++result.failedMaterials;
        }
        materialIds[index] = id;
    }

    // A mesh of the file: its arrays stay with their owner, which the scene holds until the mesh
    // is replaced. `instance` gets its material slots.
    auto addMesh = [&](std::shared_ptr<Mesh> const& source, InstanceDesc* instance) {
        auto owned = [&](auto const& vector) { return std::shared_ptr<const void>(source, vector.data()); };
        const size_t triangles = source->indices.size() / 3;
        MeshDesc desc;
        BufferView points;
        points.data = source->vertices.data();
        points.count = source->vertices.size();
        points.components = 3;
        points.strideBytes = sizeof(Float3);
        points.owner = owned(source->vertices);
        desc.points = Constant(points);
        BufferView indices;
        indices.data = source->indices.data();
        indices.count = source->indices.size();
        indices.type = DataType::UInt32;
        indices.owner = owned(source->indices);
        desc.faceVertexIndices = indices;
        BufferView normals = points;
        normals.data = source->normals.data();
        normals.count = source->normals.size();
        normals.owner = owned(source->normals);
        desc.normals = normals;
        desc.normalsInterpolation = Interpolation::Vertex;
        BufferView uvs;
        uvs.data = source->texcoords.data();
        uvs.count = source->texcoords.size();
        uvs.components = 2;
        uvs.strideBytes = sizeof(Float2);
        uvs.owner = owned(source->texcoords);
        desc.uvs = uvs;
        desc.uvsInterpolation = Interpolation::Vertex;
        // Authored TANGENT, as part of each vertex (a triangle list is never merged).
        if (!source->tangents.empty())
            desc.tangents = BufferView::Of(std::shared_ptr<const std::vector<float>>(source, &source->tangents), 4,
                                           DataType::Float32);
        // Interleaved primvars (TEXCOORD_1 .. TEXCOORD_3, COLOR_0) as one array each;
        // MeshDesc tags TEXCOORD_k as texture coordinate set k.
        for (auto const& primvar : source->primvars) {
            auto values = std::make_shared<std::vector<float>>(source->vertices.size() * size_t(primvar.components));
            for (size_t v = 0; v < source->vertices.size(); ++v)
                for (int c = 0; c < primvar.components; ++c)
                    (*values)[v * size_t(primvar.components) + size_t(c)] =
                        source->primvarValues[v * size_t(source->primvarStride) + size_t(primvar.offset) + size_t(c)];
            Primvar data;
            data.name = primvar.name;
            data.interpolation = Interpolation::Vertex;
            data.data = BufferView::Of(std::shared_ptr<const std::vector<float>>(values), uint32_t(primvar.components),
                                       DataType::Float32);
            desc.primvars.push_back(std::move(data));
        }
        // Slots in glTF material order (-1, the default material, first), the used ones.
        std::map<int, int> slots;
        for (auto const& [face, material] : source->material_mapping) slots[material] = 0;
        for (auto& [material, slot] : slots) {
            slot = int(instance->materials.size());
            instance->materials.push_back(materialIds.at(material));
        }
        auto faceSlots = std::make_shared<std::vector<int32_t>>(triangles, 0);
        for (size_t t = 0; t < triangles; ++t) (*faceSlots)[t] = slots.at(source->material_mapping.at(int(t)));
        desc.faceMaterialSlots = BufferView::Of(std::shared_ptr<const std::vector<int32_t>>(faceSlots), 1, DataType::Int32);
        if (source->single_sided_all) {
            desc.doubleSided = false;
        } else if (!source->single_sided.empty()) {
            desc.singleSidedFaces = BufferView::Of(
                std::shared_ptr<const std::vector<uint8_t>>(source, &source->single_sided), 1, DataType::UInt8);
        }
        result.triangles += triangles;
        return scene.addMesh(desc);
    };

    // The meshes placed once (merged in world space), then the prototypes with an instance per node.
    if (!mesh->indices.empty()) {
        InstanceDesc instance;
        const MeshId id = addMesh(std::shared_ptr<Mesh>(mesh, static_cast<Mesh*>(mesh.get())), &instance);
        instance.prototype = id;
        instance.primId = 0;
        result.meshes.push_back(id);
        result.instances.push_back(scene.addInstance(instance));
    }
    std::vector<InstanceDesc> prototypeInstances;
    for (auto const& prototype : mesh->prototypes()) {
        InstanceDesc instance;
        const MeshId id = addMesh(prototype, &instance);
        instance.prototype = id;
        result.meshes.push_back(id);
        prototypeInstances.push_back(std::move(instance));
    }
    for (auto const& placement : mesh->placements()) {
        InstanceDesc instance = prototypeInstances[placement.prototype];
        // glTF's column-vector matrix as the scene's row-vector one.
        Matrix4d world;
        const float* m = placement.world.getMatrix();
        for (size_t r = 0; r < 4; ++r)
            for (size_t c = 0; c < 4; ++c) world[c][r] = double(m[r * 4 + c]);
        instance.transform = Constant(world);
        instance.primId = 0;
        result.instances.push_back(scene.addInstance(instance));
    }
    // Matrix4d of a node's world transform (glTF's column-vector matrix as the scene's row-vector one).
    auto toMatrix4d = [](TransformMatrix const& transform) {
        Matrix4d world;
        const float* m = transform.getMatrix();
        for (size_t r = 0; r < 4; ++r)
            for (size_t c = 0; c < 4; ++c) world[c][r] = double(m[r * 4 + c]);
        return world;
    };

    // KHR_lights_punctual as UsdLux lights (docs/gltf.md, "Lights"). Candela and lux are the
    // radiant intensity and the irradiance of the renderer's units; a point or spot light is a
    // UsdLux point (a normalized sphere light of no size, whose intensity input is four times its
    // radiant intensity), a spot adds a ShapingAPI cone, a directional light is a distant light of
    // no angle. glTF's `range` has no physical meaning and is ignored.
    constexpr float pi = 3.14159265358979323846f;
    bool rangeIgnored = false;
    for (auto const& source : mesh->lights()) {
        LightDesc light;
        light.transform = Constant(toMatrix4d(source.world));
        light.color = Color3(source.color[0], source.color[1], source.color[2]);
        const float intensity = std::max(0.0f, source.intensity) * options.lightScale;
        if (source.type == "directional") {
            light.shape = LightDesc::Shape::Distant;
            light.angle = 0.0f;
            light.intensity = intensity;
        } else if (source.type == "point" || source.type == "spot") {
            light.shape = LightDesc::Shape::Sphere;
            light.treatAsPoint = true;
            light.normalize = true;
            light.intensity = 4.0f * intensity;
            if (source.type == "spot") {
                const float outer = std::clamp(source.outerConeAngle, 1e-4f, pi / 2.0f);
                const float inner = std::clamp(source.innerConeAngle, 0.0f, outer);
                light.shaping.active = true;
                light.shaping.coneAngle = outer * 180.0f / pi;
                light.shaping.coneSoftness = 1.0f - inner / outer;
            }
        } else {
            std::cerr << "PrismRT glTF: light type '" << source.type << "' is not supported; ignored\n";
            continue;
        }
        if (source.range > 0.0f && source.type != "directional") rangeIgnored = true;
        result.lights.push_back(scene.addLight(light));
    }
    if (rangeIgnored)
        std::cerr << "PrismRT glTF: the range of point and spot lights is ignored (inverse-square falloff only)\n";

    // Cameras: the node's world transform without its scale.
    for (auto const& source : mesh->cameraNodes()) {
        CameraInfo info;
        info.name = source.name;
        info.index = source.index;
        Matrix4d world = toMatrix4d(source.world);
        for (size_t axis = 0; axis < 3; ++axis) {
            const double length = std::sqrt(world[axis][0] * world[axis][0] + world[axis][1] * world[axis][1] +
                                            world[axis][2] * world[axis][2]);
            if (length > 0.0)
                for (size_t c = 0; c < 3; ++c) world[axis][c] /= length;
        }
        CameraDesc& camera = info.desc;
        camera.cameraToWorld = Constant(world);
        camera.nearClip = source.znear > 0.0f ? source.znear : camera.nearClip;
        camera.farClip = source.zfar > 0.0f ? source.zfar : 1e30f;
        if (source.perspective) {
            // USD units are tenths of the scene unit: the ratio of aperture to focal length is the
            // field of view's tangent.
            const float aspect = source.aspectRatio > 0.0f ? source.aspectRatio : 16.0f / 9.0f;
            camera.projection = CameraDesc::Projection::Perspective;
            camera.focalLength = 50.0f;
            camera.verticalAperture = 2.0f * camera.focalLength * std::tan(0.5f * source.yfov);
            camera.horizontalAperture = camera.verticalAperture * aspect;
        } else {
            // The window is 2 xmag by 2 ymag scene units, in tenths of a unit.
            camera.projection = CameraDesc::Projection::Orthographic;
            camera.horizontalAperture = 20.0f * source.xmag;
            camera.verticalAperture = 20.0f * source.ymag;
        }
        result.cameras.push_back(std::move(info));
    }

    result.mesh = result.meshes.front();
    result.instance = result.instances.front();
    return result;
}

CameraInfo const& FindCamera(std::vector<CameraInfo> const& cameras, std::string const& name)
{
    // By name (the camera's, else its node's), else by index in the file.
    for (auto const& camera : cameras)
        if (camera.name == name) return camera;
    if (!name.empty() && name.find_first_not_of("0123456789") == std::string::npos)
        for (auto const& camera : cameras)
            if (camera.index == std::atoi(name.c_str())) return camera;
    std::string known;
    for (auto const& camera : cameras)
        known += (known.empty() ? "" : ", ") + std::to_string(camera.index) + " '" + camera.name + "'";
    throw Error(ErrorCode::NotFound, "The glTF scene has no camera '" + name + "'" +
                                         (known.empty() ? " (it has no cameras)" : " (cameras: " + known + ")"));
}

CameraDesc CameraForImage(CameraInfo const& camera, unsigned width, unsigned height)
{
    if (width == 0 || height == 0) throw Error(ErrorCode::InvalidArgument, "CameraForImage: the image is empty");
    CameraDesc desc = camera.desc;
    desc.horizontalAperture = desc.verticalAperture * float(width) / float(height);
    return desc;
}

} // namespace prism::gltf
