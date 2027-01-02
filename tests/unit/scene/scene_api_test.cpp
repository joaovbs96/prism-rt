// The public scene API (include/prism/scene.h): scenes built from arrays,
// commit, a small CPU render, handle lifetime and errors on misuse.
//   prism_scene_api_test [studio_env.hdr]
#include <filesystem>
#include <prism/renderer.h>
#include <prism/scene.h>

#include "scene/batched_spheres.h"
#include "camera/camera_rays.h"
#include "device/device.h"
#include "scene/environment.h"
#include "renderer/renderer_context.h"
#include "scene/scene_manager.h"
#include "scene/scene_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

// Runs `f`; true when it throws prism::Error with `code`.
bool throws(prism::ErrorCode code, std::function<void()> const& f)
{
    try {
        f();
    } catch (prism::Error const& error) {
        return error.code() == code;
    } catch (...) {
        return false;
    }
    return false;
}

template <class T>
prism::BufferView view(std::vector<T> const& values, uint32_t components, prism::DataType type)
{
    return prism::BufferView::Of(values, components, type);  // copied by the scene (no owner)
}

prism::Matrix4d translate(double x, double y, double z)
{
    prism::Matrix4d m;
    m[3][0] = x; m[3][1] = y; m[3][2] = z;
    return m;
}

// A 2x2 quad at z = 0 facing +Z: as a polygon mesh, or a triangle list.
prism::MeshDesc quad(bool triangles)
{
    static const std::vector<float> points{-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0};
    static const std::vector<int32_t> counts{4}, polygon{0, 1, 2, 3}, list{0, 1, 2, 0, 2, 3};
    prism::MeshDesc mesh;
    mesh.points = prism::Constant(view(points, 3, prism::DataType::Float32));
    if (triangles) {
        mesh.faceVertexIndices = view(list, 1, prism::DataType::Int32);
    } else {
        mesh.faceVertexCounts = view(counts, 1, prism::DataType::Int32);
        mesh.faceVertexIndices = view(polygon, 1, prism::DataType::Int32);
    }
    return mesh;
}

// A cube of 6 quads (a Catmull-Clark surface when `subdivide`).
prism::MeshDesc cube(bool subdivide)
{
    static const std::vector<float> points{-1, -1, -1, 1, -1, -1, 1, 1, -1, -1, 1, -1,
                                           -1, -1, 1,  1, -1, 1,  1, 1, 1,  -1, 1, 1};
    static const std::vector<int32_t> counts(6, 4);
    static const std::vector<int32_t> indices{0, 3, 2, 1, 4, 5, 6, 7, 0, 1, 5, 4, 2, 3, 7, 6, 1, 2, 6, 5, 0, 4, 7, 3};
    prism::MeshDesc mesh;
    mesh.points = prism::Constant(view(points, 3, prism::DataType::Float32));
    mesh.faceVertexCounts = view(counts, 1, prism::DataType::Int32);
    mesh.faceVertexIndices = view(indices, 1, prism::DataType::Int32);
    if (subdivide) mesh.subdivision.scheme = prism::SubdivisionDesc::Scheme::CatmullClark;
    return mesh;
}

prism::RendererOptions options()
{
    prism::RendererOptions result = prism::RendererOptions::FromEnvironment();
    result.color = {};
    result.color.workingSpace = "lin_rec709";
    return result;
}

RayHit cast(SceneManager& scene, Float3 origin, Float3 direction)
{
    return scene.cast_ray(initialize_ray(origin, direction));
}

void buildAndRender(prism::Renderer const& renderer)
{
    prism::Scene scene = renderer.createScene();
    prism::MaterialDesc red;
    red.color = Color3(0.8f, 0.1f, 0.1f);
    const prism::MaterialId material = scene.addMaterial(red);
    const prism::MeshId mesh = scene.addMesh(quad(false));
    prism::InstanceDesc instance;
    instance.prototype = mesh;
    instance.materials = {material};
    instance.primId = 7;
    const prism::InstanceId placed = scene.addInstance(instance);
    prism::EnvironmentDesc environment;
    environment.kind = prism::EnvironmentDesc::Kind::Constant;
    environment.color = Color3(0.25f, 0.5f, 0.75f);
    scene.addEnvironment(environment);
    prism::LightDesc light;
    light.shape = prism::LightDesc::Shape::Sphere;
    light.transform = prism::Constant(translate(0, 0, 3));
    light.intensity = 10;
    scene.addLight(light);

    const prism::CommitResult result = scene.commit();
    check(result.revision == 1 && scene.revision() == 1, "the first commit is revision 1");
    check(result.triangles == 2 && result.instances == 1 && result.meshes == 1 && result.lights == 1,
          "the quad commits as two triangles in one placement");
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    const RayHit hit = cast(manager, Float3(0.5f, 0.25f, 2), Float3(0, 0, -1));
    check(hit.geomid != int(RTC_INVALID_GEOMETRY_ID) && std::abs(hit.p.z()) < 1e-5f, "a ray hits the quad");
    check(manager.getMaterial(hit) != nullptr && manager.lights.size() == 1, "the hit has the material; one light");
    auto const info = prism::detail::SceneAccess::placement(scene, unsigned(hit.geomid));
    check(info && info->primId == 7 && info->instance == placed, "the placement reports the instance's prim id");

    // A 16x16 CPU render looking down -Z from z = 4.
    prism::device::ImageRequest request;
    request.width = request.height = 16;
    request.samples = 4;
    request.adaptive.threshold = 0.0f;
    request.camera.cameraToWorld = translate(0, 0, 4);
    const double n = 0.1, f = 100.0, t = std::tan(0.25);  // a narrow field of view
    prism::Matrix4d projection(1.0 / t, 0, 0, 0, 0, 1.0 / t, 0, 0, 0, 0, (f + n) / (n - f), -1, 0, 0,
                               2 * f * n / (n - f), 0);
    request.camera.inverseProjection = projection.inverse();
    auto deviceOptions = renderer.context()->deviceOptions();
    auto device = prism::device::CreateDevice(prism::device::DevicePreference::Cpu, deviceOptions);
    device->SceneChanged(manager);
    const std::vector<float> pixels = device->RenderImage(manager, request);
    check(pixels.size() == 16 * 16 * 3, "the render has 16x16 RGB pixels");
    const float* centre = pixels.data() + (8 * 16 + 8) * 3;
    check(centre[0] > centre[2] && centre[0] > 0.0f && std::isfinite(centre[0]), "the centre sees the red quad");
    bool finite = true;
    for (float value : pixels) finite = finite && std::isfinite(value) && value >= 0.0f;
    check(finite, "every pixel is finite and nonnegative");

    // Edits take effect at the next commit: moving the instance.
    scene.setTransform(placed, prism::Constant(translate(10, 0, 0)));
    check(cast(prism::detail::SceneAccess::committed(scene), Float3(0.5f, 0.25f, 2), Float3(0, 0, -1)).geomid !=
              int(RTC_INVALID_GEOMETRY_ID),
          "an edit does not change the committed revision");
    scene.commit();
    SceneManager& moved = prism::detail::SceneAccess::committed(scene);
    check(cast(moved, Float3(0.5f, 0.25f, 2), Float3(0, 0, -1)).geomid == int(RTC_INVALID_GEOMETRY_ID) &&
              cast(moved, Float3(10.5f, 0.25f, 2), Float3(0, 0, -1)).geomid != int(RTC_INVALID_GEOMETRY_ID),
          "the moved instance is hit at its new place after commit");
    check(scene.revision() == 2, "the second commit is revision 2");

    // Hidden instances are not placed.
    scene.setVisible(placed, false);
    check(scene.commit().instances == 0, "a hidden instance is not placed");
}

// A triangle list without normals is faceted: each triangle is shaded by its
// geometric normal, bit for bit as if those were authored on unshared
// vertices, and differently from smooth normals.
std::vector<float> renderFold(prism::Renderer const& renderer, std::vector<float> const& points,
                              std::vector<int32_t> const& indices, std::vector<float> const* normals)
{
    prism::Scene scene = renderer.createScene();
    prism::MaterialDesc red;
    red.color = Color3(0.8f, 0.1f, 0.1f);
    const prism::MaterialId material = scene.addMaterial(red);
    prism::MeshDesc mesh;
    mesh.points = prism::Constant(view(points, 3, prism::DataType::Float32));
    mesh.faceVertexIndices = view(indices, 1, prism::DataType::Int32);
    if (normals) mesh.normals = view(*normals, 3, prism::DataType::Float32);
    prism::InstanceDesc instance;
    instance.prototype = scene.addMesh(mesh);
    instance.materials = {material};
    scene.addInstance(instance);
    prism::EnvironmentDesc environment;
    environment.kind = prism::EnvironmentDesc::Kind::Constant;
    environment.color = Color3(0.25f, 0.5f, 0.75f);
    scene.addEnvironment(environment);
    prism::LightDesc light;
    light.shape = prism::LightDesc::Shape::Sphere;
    light.transform = prism::Constant(translate(0, 0, 3));
    light.intensity = 10;
    scene.addLight(light);
    scene.commit();
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    prism::device::ImageRequest request;
    request.width = request.height = 16;
    request.samples = 8;
    request.adaptive.threshold = 0.0f;
    request.camera.cameraToWorld = translate(0, 0, 4);
    const double n = 0.1, f = 100.0, t = std::tan(0.25);
    prism::Matrix4d projection(1.0 / t, 0, 0, 0, 0, 1.0 / t, 0, 0, 0, 0, (f + n) / (n - f), -1, 0, 0,
                               2 * f * n / (n - f), 0);
    request.camera.inverseProjection = projection.inverse();
    auto device = prism::device::CreateDevice(prism::device::DevicePreference::Cpu,
                                              renderer.context()->deviceOptions());
    device->SceneChanged(manager);
    return device->RenderImage(manager, request);
}

void facetedTriangleList(prism::Renderer const& renderer)
{
    // Two triangles folded along their shared edge.
    const std::vector<float> points{-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0.6f};
    const std::vector<int32_t> indices{0, 1, 2, 0, 2, 3};
    const std::vector<float> corners = [&] {
        std::vector<float> out;
        for (int32_t i : indices) out.insert(out.end(), points.begin() + 3 * i, points.begin() + 3 * i + 3);
        return out;
    }();
    std::vector<float> flat, smooth(points.size(), 0.0f);
    for (size_t t = 0; t < 2; ++t) {
        auto at = [&](size_t k) { return Float3(corners[9 * t + 3 * k], corners[9 * t + 3 * k + 1], corners[9 * t + 3 * k + 2]); };
        const Float3 face = cross(at(1) - at(0), at(2) - at(0));
        const Float3 unit = face.normalize();
        for (size_t k = 0; k < 3; ++k) {
            flat.insert(flat.end(), {unit.x(), unit.y(), unit.z()});
            const size_t v = size_t(indices[3 * t + k]);
            smooth[3 * v] += face.x();
            smooth[3 * v + 1] += face.y();
            smooth[3 * v + 2] += face.z();
        }
    }
    for (size_t v = 0; v < 4; ++v) {
        const Float3 n = Float3(smooth[3 * v], smooth[3 * v + 1], smooth[3 * v + 2]).normalize();
        smooth[3 * v] = n.x();
        smooth[3 * v + 1] = n.y();
        smooth[3 * v + 2] = n.z();
    }
    const std::vector<int32_t> sequence{0, 1, 2, 3, 4, 5};
    const std::vector<float> faceted = renderFold(renderer, points, indices, nullptr);
    check(faceted == renderFold(renderer, corners, sequence, &flat),
          "a triangle list without normals renders as its geometric normals authored per corner");
    check(faceted != renderFold(renderer, points, indices, &smooth),
          "a triangle list without normals is not smooth");
}

void geometry(prism::Renderer const& renderer)
{
    // A triangle list placed with a transform: an Embree instance.
    {
        prism::Scene scene = renderer.createScene();
        prism::InstanceDesc instance;
        instance.prototype = scene.addMesh(quad(true));
        instance.transform = prism::Constant(translate(0, 0, -2));
        std::vector<float> value{0.25f, 0.5f};
        instance.primvars.push_back({"tint", prism::Interpolation::Constant, view(value, 2, prism::DataType::Float32)});
        scene.addInstance(instance);
        scene.commit();
        SceneManager& manager = prism::detail::SceneAccess::committed(scene);
        const RayHit hit = cast(manager, Float3(0.25f, 0.5f, 2), Float3(0, 0, -1));
        check(hit.geomid != int(RTC_INVALID_GEOMETRY_ID) && std::abs(hit.p.z() + 2.0f) < 1e-5f,
              "a transformed triangle list is hit at its place");
        check(manager.placements().size() == 1 && manager.instanced(hit.geomid) && manager.instancePrimvars(hit.geomid),
              "it is an instance with its instance primvars");
        float tint[2] = {0, 0};
        check(hit.instancePrimvars &&
                  static_cast<InstancePrimvars const*>(hit.instancePrimvars)->lookup("tint", tint, 2) && tint[1] == 0.5f,
              "the instance primvar reaches the hit");
    }
    // Subdivision: a Catmull-Clark cube refines; level 0 renders its hull.
    for (int level : {0, 2}) {
        prism::SceneOptions options;
        options.subdivisionLevel = level;
        prism::Scene scene = renderer.createScene(options);
        prism::InstanceDesc instance;
        instance.prototype = scene.addMesh(cube(true));
        scene.addInstance(instance);
        const size_t triangles = scene.commit().triangles;
        check(level == 0 ? triangles == 12 : triangles == 6 * 16 * 2,
              "a Catmull-Clark cube at level " + std::to_string(level) + " has " + std::to_string(triangles) +
                  " triangles");
    }
    // A polygon mesh with two instances shares one prototype.
    {
        prism::Scene scene = renderer.createScene();
        prism::InstanceDesc instance;
        instance.prototype = scene.addMesh(cube(false));
        scene.addInstance(instance);
        instance.transform = prism::Constant(translate(5, 0, 0));
        scene.addInstance(instance);
        const auto result = scene.commit();
        SceneManager& manager = prism::detail::SceneAccess::committed(scene);
        const RayHit a = cast(manager, Float3(0, 0, 5), Float3(0, 0, -1));
        const RayHit b = cast(manager, Float3(5, 0, 5), Float3(0, 0, -1));
        check(result.meshes == 1 && result.instances == 2 && a.geomid != b.geomid &&
                  manager.placedGeometry(a.geomid) == manager.placedGeometry(b.geomid),
              "two instances of a mesh share its prototype");
    }
    // Per-face material slots.
    {
        prism::Scene scene = renderer.createScene();
        prism::MaterialDesc first, second;
        second.kind = prism::MaterialDesc::Kind::Emissive;
        prism::MeshDesc mesh = quad(true);
        std::vector<int32_t> slots{0, 1};
        mesh.faceMaterialSlots = view(slots, 1, prism::DataType::Int32);
        prism::InstanceDesc instance;
        instance.prototype = scene.addMesh(mesh);
        instance.materials = {scene.addMaterial(first), scene.addMaterial(second)};
        scene.addInstance(instance);
        scene.commit();
        SceneManager& manager = prism::detail::SceneAccess::committed(scene);
        Material* lower = manager.getMaterial(cast(manager, Float3(0.5f, -0.5f, 1), Float3(0, 0, -1)));
        Material* upper = manager.getMaterial(cast(manager, Float3(-0.5f, 0.5f, 1), Float3(0, 0, -1)));
        check(lower && upper && lower != upper && dynamic_cast<Emissive*>(upper), "faces take their slot's material");
    }
    // Analytic spheres: one and several per description.
    {
        prism::Scene scene = renderer.createScene();
        std::vector<float> centers{0, 0, 0, 3, 0, 0}, radii{1, 0.5f};
        prism::SpheresDesc spheres;
        spheres.centers = prism::Constant(view(centers, 3, prism::DataType::Float32));
        spheres.radii = view(radii, 1, prism::DataType::Float32);
        prism::InstanceDesc instance;
        instance.prototype = scene.addSpheres(spheres);
        scene.addInstance(instance);
        scene.commit();
        SceneManager& manager = prism::detail::SceneAccess::committed(scene);
        const RayHit a = cast(manager, Float3(0, 0, 5), Float3(0, 0, -1));
        const RayHit b = cast(manager, Float3(3, 0, 5), Float3(0, 0, -1));
        check(std::abs(a.p.z() - 1.0f) < 1e-4f && std::abs(b.p.z() - 0.5f) < 1e-4f &&
                  dynamic_cast<BatchedSpheres*>(manager.placedGeometry(a.geomid)),
              "a spheres description renders its analytic spheres");
    }
    // Light linking: categories become bits, in light order.
    {
        prism::Scene scene = renderer.createScene();
        prism::LightDesc key, fill;
        key.lightLinkCategory = "key";
        fill.shadowLinkCategory = "fill";
        scene.addLight(key);
        scene.addLight(fill);
        prism::InstanceDesc instance;
        instance.prototype = scene.addMesh(quad(false));
        instance.lightLinkCategories = {"key"};
        instance.shadowLinkCategories = {"fill", "unknown"};
        scene.addInstance(instance);
        scene.commit();
        SceneManager& manager = prism::detail::SceneAccess::committed(scene);
        check(manager.lightLinking && manager.lights[0].lightLinkBit == 1u && manager.lights[1].shadowLinkBit == 1u &&
                  manager.placements().size() == 1 && manager.linkMasks(0) == SceneManager::LinkMasks(1u, 1u),
              "link categories become bits of the lights and the placement");
    }
}

void environments(prism::Renderer const& renderer, std::string const& texture)
{
    // Without the USD module (this test links the core alone), the default
    // dome is PrismRT's own texture, installed beside the core library.
    const std::string builtInDome = prism::DefaultDomeTexture();
    check(builtInDome.size() > 16 && builtInDome.ends_with("default_dome.hdr") &&
              std::filesystem::is_regular_file(builtInDome),
          "PrismRT's default dome texture is found beside the core library");
    // Nothing lights the scene: without the default dome it stays black.
    prism::SceneOptions options;
    options.defaultDome = true;
    options.defaultDomeTexture = texture;
    prism::Scene scene = renderer.createScene(options);
    prism::InstanceDesc instance;
    instance.prototype = scene.addMesh(quad(false));
    scene.addInstance(instance);
    scene.commit();
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    if (!texture.empty())
        check(dynamic_cast<TransformedEnvironmentMap*>(manager.environment) != nullptr,
              "an unlit scene gets the default dome");
    // Two domes add up.
    prism::EnvironmentDesc dome;
    dome.kind = prism::EnvironmentDesc::Kind::Dome;
    scene.addEnvironment(dome);
    scene.addEnvironment(dome);
    scene.commit();
    check(dynamic_cast<CompositeEnvironment*>(prism::detail::SceneAccess::committed(scene).environment) != nullptr,
          "two domes make a composite environment");
}

void materials(prism::Renderer const& renderer)
{
    if (renderer.context()->options().materials.materialxLibraries.empty()) {
        std::cout << "MaterialX checks skipped (no PRISM_MATERIALX_LIBRARY_PATH)\n";
        return;
    }
    prism::Scene scene = renderer.createScene();
    prism::MaterialDesc good;
    good.kind = prism::MaterialDesc::Kind::MaterialXString;
    good.name = "red standard_surface";
    good.document = R"(<?xml version="1.0"?>
<materialx version="1.39">
  <standard_surface name="surface" type="surfaceshader">
    <input name="base_color" type="color3" value="0.8, 0.1, 0.1" />
  </standard_surface>
  <surfacematerial name="Red" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="surface" />
  </surfacematerial>
</materialx>)";
    prism::MaterialDesc broken = good;
    broken.name = "broken";
    broken.document = "<materialx version=\"1.39\"><surfacematerial name=";  // not XML
    prism::InstanceDesc instance;
    instance.prototype = scene.addMesh(quad(false));
    instance.materials = {scene.addMaterial(good)};
    scene.addInstance(instance);
    instance.materials = {scene.addMaterial(broken)};
    instance.transform = prism::Constant(translate(5, 0, 0));
    scene.addInstance(instance);
    scene.commit();
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    Material* compiled = manager.getMaterial(cast(manager, Float3(0, 0, 2), Float3(0, 0, -1)));
    Material* failed = manager.getMaterial(cast(manager, Float3(5, 0, 2), Float3(0, 0, -1)));
    check(compiled && dynamic_cast<ErrorMaterial*>(compiled) == nullptr, "a MaterialX string compiles");
    check(failed == ErrorMaterial::Shared(), "a broken document renders with the error material");
    bool diagnosed = false;
    for (auto const& diagnostic : scene.diagnostics())
        diagnosed = diagnosed || (diagnostic.category == "material" && diagnostic.message.find("broken") != std::string::npos);
    check(diagnosed, "the failure is a diagnostic of the commit");
    // A missing file is an error of the commit.
    prism::MaterialDesc missing;
    missing.kind = prism::MaterialDesc::Kind::MaterialXFile;
    missing.path = "does-not-exist.mtlx";
    scene.addMaterial(missing);
    check(throws(prism::ErrorCode::NotFound, [&] { scene.commit(); }), "a missing MaterialX file throws NotFound");
}

// Several MaterialX materials compile on the material workers: each
// placement gets its own material, failures are diagnosed in the materials'
// order, and progress reaches every material on the committing thread.
void parallelMaterials(prism::Renderer const& renderer)
{
    if (renderer.context()->options().materials.materialxLibraries.empty()) return;
    prism::Scene scene = renderer.createScene();
    auto document = [](int i) {
        const std::string value = std::to_string(0.1 * (i + 1));
        const std::string model = i % 2 ? "open_pbr_surface" : "standard_surface";
        return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n  <" + model +
               " name=\"surface\" type=\"surfaceshader\">\n    <input name=\"base_color\" type=\"color3\" value=\"" + value + ", 0.2, 0.3\" />\n  </" + model +
               ">\n  <surfacematerial name=\"M\" type=\"material\">\n    <input name=\"surfaceshader\" "
               "type=\"surfaceshader\" nodename=\"surface\" />\n  </surfacematerial>\n</materialx>";
    };
    const int count = 7;
    const auto mesh = scene.addMesh(quad(false));
    for (int i = 0; i < count; ++i) {
        prism::MaterialDesc desc;
        desc.kind = prism::MaterialDesc::Kind::MaterialXString;
        desc.name = "parallel " + std::to_string(i);
        // The second and the sixth are broken.
        desc.document = i == 1 || i == 5 ? "<materialx version=\"1.39\"><surfacematerial name=" : document(i);
        prism::InstanceDesc instance;
        instance.prototype = mesh;
        instance.materials = {scene.addMaterial(desc)};
        instance.transform = prism::Constant(translate(5.0 * i, 0, 0));
        scene.addInstance(instance);
    }
    // A cancelled commit while materials compile leaves the edits pending.
    check(throws(prism::ErrorCode::Cancelled, [&] {
              scene.commit([](prism::ProgressInfo const& info) {
                  return !(info.phase == "materials" && info.done == 2);
              });
          }),
          "a commit cancelled during the materials throws Cancelled");
    check(scene.pendingEdits() != 0, "the cancelled commit's edits stay pending");
    size_t last = 0, total = 0;
    bool monotonic = true;
    scene.commit([&](prism::ProgressInfo const& info) {
        if (info.phase == "materials") {
            monotonic = monotonic && info.done >= last;
            last = info.done;
            total = info.total;
        }
        return true;
    });
    check(monotonic && total == size_t(count) && last == total, "material progress counts every material in order");
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    std::vector<Material*> seen;
    for (int i = 0; i < count; ++i) {
        Material* material = manager.getMaterial(cast(manager, Float3(5.0f * i, 0, 2), Float3(0, 0, -1)));
        const bool broken = i == 1 || i == 5;
        check(broken ? material == ErrorMaterial::Shared()
                     : material && dynamic_cast<ErrorMaterial*>(material) == nullptr &&
                           std::find(seen.begin(), seen.end(), material) == seen.end(),
              "parallel material " + std::to_string(i) + " is its own");
        seen.push_back(material);
    }
    std::vector<std::string> failed;
    for (auto const& diagnostic : scene.diagnostics())
        if (diagnostic.category == "material") failed.push_back(diagnostic.message);
    check(failed.size() == 2 && failed[0].find("parallel 1") != std::string::npos &&
              failed[1].find("parallel 5") != std::string::npos,
          "material failures are diagnosed in the materials' order");
}

void misuse(prism::Renderer const& renderer)
{
    prism::Scene scene = renderer.createScene();
    check(throws(prism::ErrorCode::InvalidArgument, [&] { scene.addMesh(prism::MeshDesc{}); }), "a mesh needs points");
    check(throws(prism::ErrorCode::InvalidArgument, [&] {
              prism::MeshDesc mesh = quad(true);
              std::vector<int32_t> indices{0, 1};
              mesh.faceVertexIndices = view(indices, 1, prism::DataType::Int32);
              scene.addMesh(mesh);
          }),
          "a triangle list needs three indices per triangle");
    check(throws(prism::ErrorCode::InvalidArgument, [&] {
              prism::MeshDesc mesh = quad(true);
              std::vector<float> normals{0, 0};
              mesh.normals = view(normals, 2, prism::DataType::Float32);
              scene.addMesh(mesh);
          }),
          "normals need three components");
    check(throws(prism::ErrorCode::InvalidArgument, [&] {
              prism::BufferView points;
              points.count = 4;
              points.components = 3;
              prism::MeshDesc mesh;
              mesh.points = prism::Constant(points);
              scene.addMesh(mesh);
          }),
          "a view without data is rejected");
    // Velocities and accelerations are read as three floats per point.
    check(throws(prism::ErrorCode::InvalidArgument, [&] {
              prism::MeshDesc mesh = quad(true);
              std::vector<float> velocities(4);
              mesh.velocities = view(velocities, 1, prism::DataType::Float32);
              scene.addMesh(mesh);
          }),
          "velocities need three components");
    check(throws(prism::ErrorCode::InvalidArgument, [&] {
              prism::MeshDesc mesh = quad(true);
              std::vector<int32_t> velocities(12);
              mesh.velocities = view(velocities, 3, prism::DataType::Int32);
              scene.addMesh(mesh);
          }),
          "velocities need floats");
    check(throws(prism::ErrorCode::InvalidArgument, [&] {
              prism::MeshDesc mesh = quad(true);
              std::vector<float> velocities(12);
              std::vector<uint8_t> accelerations(12);
              mesh.velocities = view(velocities, 3, prism::DataType::Float32);
              mesh.accelerations = view(accelerations, 3, prism::DataType::UInt8);
              scene.addMesh(mesh);
          }),
          "accelerations need floats");
    check(throws(prism::ErrorCode::InvalidHandle, [&] {
              prism::InstanceDesc instance;
              instance.prototype = prism::MeshId{12345};
              scene.addInstance(instance);
          }),
          "an instance of an unknown mesh");
    const prism::MeshId mesh = scene.addMesh(quad(false));
    prism::InstanceDesc instance;
    instance.prototype = mesh;
    const prism::InstanceId placed = scene.addInstance(instance);
    scene.remove(placed);
    check(throws(prism::ErrorCode::InvalidHandle, [&] { scene.setVisible(placed, true); }), "a removed instance");
    check(throws(prism::ErrorCode::InvalidHandle, [&] { scene.remove(placed); }), "removing twice");
    // The slot is reused under a new generation; the old handle stays invalid.
    const prism::InstanceId again = scene.addInstance(instance);
    check(again != placed && throws(prism::ErrorCode::InvalidHandle, [&] { scene.setVisible(placed, true); }),
          "a reused slot does not revive the removed handle");
    // A removed mesh still referenced by an instance fails the commit.
    scene.remove(mesh);
    check(throws(prism::ErrorCode::InvalidHandle, [&] { scene.commit(); }), "an instance of a removed mesh");
    // Out-of-range indices fail the commit, and the committed revision stays.
    prism::Scene bad = renderer.createScene();
    prism::MeshDesc broken = quad(true);
    std::vector<int32_t> indices{0, 1, 9};
    broken.faceVertexIndices = view(indices, 1, prism::DataType::Int32);
    instance.prototype = bad.addMesh(broken);
    bad.addInstance(instance);
    check(throws(prism::ErrorCode::InvalidArgument, [&] { bad.commit(); }) && bad.revision() == 0,
          "a triangle with an index out of range fails the commit");
    check(throws(prism::ErrorCode::InvalidArgument, [&] { prism::detail::SceneAccess::committed(bad); }),
          "an uncommitted scene has no committed revision");
    // Cameras are stored for the sessions.
    prism::CameraDesc camera;
    camera.focalLength = 35;
    const prism::CameraId id = scene.addCamera(camera);
    check(scene.camera(id).focalLength == 35.0f, "a camera reads back");
}

// Light and environment colour spaces: a known tag converts, an unknown name
// is read as untagged linear Rec.709 with one warning per name.
void lightColorSpaces()
{
    prism::RendererOptions colorOptions = options();
    colorOptions.color.workingSpace = "ACEScg";
    const prism::Renderer renderer(colorOptions);
    const Color3 authored(0.6f, 0.3f, 0.1f);
    struct Result {
        Color3 radiance, tint, environment;
        int warnings = 0;
        bool named = false;
    };
    auto commitWith = [&](std::string const& space) {
        prism::Scene scene = renderer.createScene();
        prism::LightDesc light;
        light.shape = prism::LightDesc::Shape::Point;
        light.color = authored;
        light.colorSpace = space;
        light.shaping.active = true;
        light.shaping.focusTint = authored;
        light.shaping.focusTintColorSpace = space;
        scene.addLight(light);
        prism::EnvironmentDesc environment;
        environment.kind = prism::EnvironmentDesc::Kind::Constant;
        environment.color = authored;
        environment.colorSpace = space;
        scene.addEnvironment(environment);
        scene.commit();
        Result result;
        SceneManager& manager = prism::detail::SceneAccess::committed(scene);
        result.radiance = manager.lights.at(0).radiance;
        result.tint = manager.lights.at(0).shaping.focusTint;
        result.environment = manager.environment->radiance(Float3(0, 0, 1));
        for (auto const& diagnostic : scene.diagnostics())
            if (diagnostic.level == prism::DiagnosticLevel::Warning && diagnostic.message.find(space) != std::string::npos) {
                ++result.warnings;
                result.named = true;
            }
        return result;
    };
    auto same = [](Color3 const& a, Color3 const& b) {
        return std::abs(a.x() - b.x()) < 1e-6f && std::abs(a.y() - b.y()) < 1e-6f && std::abs(a.z() - b.z()) < 1e-6f;
    };
    const Result untagged = commitWith("lin_rec709");
    const Result unknown = commitWith("no_such_space");
    const Result known = commitWith("ACEScg");
    check(untagged.warnings == 0 && known.warnings == 0, "a known colour space does not warn");
    check(!same(untagged.radiance, authored), "linear Rec.709 converts into the working space");
    check(same(unknown.radiance, untagged.radiance), "an unknown light colour space reads as untagged");
    check(same(unknown.tint, untagged.tint), "an unknown focus tint space reads as untagged");
    check(same(unknown.environment, untagged.environment), "an unknown environment colour space reads as untagged");
    check(unknown.warnings == 3 && unknown.named, "the unknown space warns once per input kind");
    const float scale = known.radiance.x() / authored.x();  // the light's power scale
    check(same(known.radiance, authored * scale), "a known tag still converts (ACEScg is the working space)");
    check(same(known.tint, authored), "a known focus tint tag still converts");
    check(same(known.environment, authored), "a known environment tag still converts");
}

} // namespace

// A missing light or dome image fails the commit with NotFound and its name;
// the committed revision stays, and the scene commits again once the image is
// corrected or its user removed.
void missingTextures(prism::Renderer const& renderer)
{
    const std::string missing = "/nowhere/missing_texture.exr";
    auto names = [&](prism::Scene& scene) {
        try {
            scene.commit();
        } catch (prism::Error const& error) {
            return error.code() == prism::ErrorCode::NotFound &&
                   std::string(error.what()).find(missing) != std::string::npos;
        } catch (...) {
        }
        return false;
    };
    prism::Scene scene = renderer.createScene();
    prism::InstanceDesc instance;
    instance.prototype = scene.addMesh(quad(false));
    scene.addInstance(instance);
    const uint64_t revision = scene.commit().revision;

    prism::LightDesc light;
    light.shape = prism::LightDesc::Shape::Rect;
    light.texture = missing;
    const prism::LightId lightId = scene.addLight(light);
    check(names(scene), "a missing light texture is NotFound and named");
    check(names(scene), "it stays NotFound until it is corrected");
    check(scene.revision() == revision, "a failed commit keeps the committed revision");
    light.texture.clear();
    scene.updateLight(lightId, light);
    check(scene.commit().lights == 1, "a corrected light commits");

    prism::EnvironmentDesc dome;
    dome.kind = prism::EnvironmentDesc::Kind::Dome;
    dome.texture = missing;
    const prism::EnvironmentId domeId = scene.addEnvironment(dome);
    check(names(scene), "a missing dome texture is NotFound and named");
    scene.remove(domeId);
    check(scene.commit().triangles == 2, "the scene commits without the removed dome");

    prism::SceneOptions defaults;
    defaults.defaultDome = true;
    defaults.defaultDomeTexture = missing;
    prism::Scene unlit = renderer.createScene(defaults);
    unlit.addInstance([&] {
        prism::InstanceDesc desc;
        desc.prototype = unlit.addMesh(quad(false));
        return desc;
    }());
    check(names(unlit), "a missing default dome texture is NotFound and named");
    unlit.addLight(light);
    check(unlit.commit().lights == 1, "the unlit scene commits with a light");
}

// Faces whose counts or indices do not fit are left out with a diagnostic
// that names the mesh; an Error when nothing of it is left.
void malformedFaces(prism::Renderer const& renderer)
{
    auto reported = [](prism::Scene const& scene, prism::DiagnosticLevel level, std::string const& text) {
        const std::vector<prism::Diagnostic> all = scene.diagnostics();
        return std::count_if(all.begin(), all.end(), [&](prism::Diagnostic const& diagnostic) {
            return diagnostic.category == "geometry" && diagnostic.level == level &&
                   diagnostic.message.find(text) != std::string::npos;
        });
    };
    static const std::vector<int32_t> tooMany{5}, two{3, 3}, outside{0, 1, 2, 0, 2, 9};
    prism::Scene scene = renderer.createScene();
    prism::MeshDesc bad = quad(false);
    bad.name = "wrong counts";
    bad.faceVertexCounts = view(tooMany, 1, prism::DataType::Int32);
    prism::InstanceDesc instance;
    const prism::MeshId badId = scene.addMesh(bad);
    instance.prototype = badId;
    scene.addInstance(instance);
    instance.transform = prism::Constant(translate(3, 0, 0));
    scene.addInstance(instance);
    prism::MeshDesc partly = quad(false);
    partly.faceVertexCounts = view(two, 1, prism::DataType::Int32);
    partly.faceVertexIndices = view(outside, 1, prism::DataType::Int32);
    const prism::MeshId partlyId = scene.addMesh(partly);
    instance.prototype = partlyId;
    scene.addInstance(instance);
    check(scene.commit().triangles == 1, "the valid face renders");
    check(reported(scene, prism::DiagnosticLevel::Error, "mesh <wrong counts> skipped 1 malformed faces") == 1,
          "a mesh without a valid face is one Error that names it");
    check(reported(scene, prism::DiagnosticLevel::Warning,
                   "mesh <MeshId " + std::to_string(partlyId.v) + "> skipped 1 malformed faces") == 1,
          "a mesh with a malformed face is a Warning; without a name it gives the handle");
    // Corrected: no diagnostics, and the mesh renders.
    scene.updateMesh(badId, quad(false));
    scene.updateMesh(partlyId, quad(false));
    check(scene.commit().triangles == 6, "corrected meshes render");
    check(reported(scene, prism::DiagnosticLevel::Error, "malformed") == 0 &&
              reported(scene, prism::DiagnosticLevel::Warning, "malformed") == 0,
          "corrected meshes are not reported");
    // A hole is no malformed face.
    static const std::vector<int32_t> hole{0};
    prism::MeshDesc open = quad(false);
    open.subdivision.holeIndices = view(hole, 1, prism::DataType::Int32);
    scene.updateMesh(partlyId, open);
    scene.commit();
    check(reported(scene, prism::DiagnosticLevel::Error, "malformed") == 0, "a hole is not reported");
}

int main(int argc, char** argv)
{
    try {
        // The scene keeps its renderer alive: the renderer handle may go first.
        prism::Scene survivor = [] {
            prism::Renderer temporary(options());
            return temporary.createScene();
        }();
        prism::InstanceDesc instance;
        instance.prototype = survivor.addMesh(quad(false));
        survivor.addInstance(instance);
        check(survivor.commit().triangles == 2, "a scene outlives the renderer handle it came from");

        const prism::Renderer renderer(options());
        buildAndRender(renderer);
        facetedTriangleList(renderer);
        geometry(renderer);
        environments(renderer, argc > 1 ? argv[1] : "");
        materials(renderer);
        parallelMaterials(renderer);
        misuse(renderer);
        missingTextures(renderer);
        malformedFaces(renderer);
        lightColorSpaces();
    } catch (std::exception const& error) {
        std::cerr << "FAILED with an exception: " << error.what() << '\n';
        return 1;
    }
    if (failures) return 1;
    std::cout << "scene API: all checks passed\n";
    return 0;
}
