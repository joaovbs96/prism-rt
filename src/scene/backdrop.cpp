// The public backdrop helpers (include/prism/backdrop.h): the scene's bounds
// and the backdrop's mesh, material, lights and dome as scene objects.
#include "backdrop_geometry.h"
#include "scene_impl.h"

#include <algorithm>
#include <cctype>

namespace prism {

using namespace scene_detail;

namespace {

bool Same(std::string_view a, std::string_view b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

void Extend(Bounds& bounds, Vec3d const& p)
{
    for (size_t c = 0; c < 3; ++c) {
        if (!std::isfinite(p[c])) return;
    }
    for (size_t c = 0; c < 3; ++c) {
        bounds.min[c] = std::min(bounds.min[c], p[c]);
        bounds.max[c] = std::max(bounds.max[c], p[c]);
    }
}

} // namespace

void backdrop::ExtendByCurves(Bounds& bounds, CurvesDesc const& desc, double defaultWidth, Matrix4d const& transform)
{
    if (desc.points.empty()) return;
    BufferView const& points = Nearest(desc.points);
    double r = desc.widths.empty() ? 0.5 * defaultWidth : 0.0;
    // As they render: negative and non-finite widths count as 0.
    for (size_t i = 0; i < desc.widths.count; ++i)
        if (const double width = FloatAt(desc.widths, i); std::isfinite(width)) r = std::max(r, 0.5 * width);
    for (size_t i = 0; i < points.count; ++i) {
        const Vec3d c(FloatAt(points, 3 * i), FloatAt(points, 3 * i + 1), FloatAt(points, 3 * i + 2));
        for (int k = 0; k < 8; ++k)
            Extend(bounds, transform.transform(Vec3d(c[0] + ((k & 1) ? r : -r), c[1] + ((k & 2) ? r : -r),
                                                     c[2] + ((k & 4) ? r : -r))));
    }
}

const char* BackdropStyleName(BackdropStyle style)
{
    switch (style) {
    case BackdropStyle::Light: return "light";
    case BackdropStyle::Dark: return "dark";
    case BackdropStyle::None: break;
    }
    return "none";
}

bool ParseBackdropStyle(std::string_view name, BackdropStyle* style)
{
    for (BackdropStyle s : {BackdropStyle::None, BackdropStyle::Light, BackdropStyle::Dark})
        if (Same(name, BackdropStyleName(s))) {
            *style = s;
            return true;
        }
    return false;
}

const char* BackdropShapeName(BackdropShape shape) { return shape == BackdropShape::Wall ? "wall" : "cyclorama"; }

bool ParseBackdropShape(std::string_view name, BackdropShape* shape)
{
    for (BackdropShape s : {BackdropShape::Cyclorama, BackdropShape::Wall})
        if (Same(name, BackdropShapeName(s))) {
            *shape = s;
            return true;
        }
    return false;
}

const char* BackdropLightBounceName(BackdropLightBounce bounce)
{
    return bounce == BackdropLightBounce::Neutral ? "neutral" : "color";
}

bool ParseBackdropLightBounce(std::string_view name, BackdropLightBounce* bounce)
{
    for (BackdropLightBounce b : {BackdropLightBounce::Color, BackdropLightBounce::Neutral})
        if (Same(name, BackdropLightBounceName(b))) {
            *bounce = b;
            return true;
        }
    return false;
}

const char* UpAxisName(UpAxis axis) { return axis == UpAxis::Z ? "z" : "y"; }

bool ParseUpAxis(std::string_view name, UpAxis* axis)
{
    if (Same(name, "y")) *axis = UpAxis::Y;
    else if (Same(name, "z")) *axis = UpAxis::Z;
    else return false;
    return true;
}

Bounds SceneBounds(Scene const& scene)
{
    Scene::Impl& impl = detail::SceneAccess::impl(scene);
    Bounds bounds;
    const uint64_t backdrop = impl.backdrop ? impl.backdrop->instance : 0;
    impl.instances.forEach([&](uint64_t handle, InstanceTable::Instance const& instance) {
        if (!instance.visible() || instance.shadowCatcher() || handle == backdrop) return;
        const PrototypeId prototype = instance.prototype();
        // Volumes are not measured (their grids load at commit).
        if (prototype.kind() == PrototypeId::Kind::Volume) return;
        const Matrix4d transform = instance.world();
        if (prototype.kind() == PrototypeId::Kind::Mesh) {
            MeshDesc const& desc = impl.meshes.get(prototype.value(), "mesh").desc;
            if (desc.points.empty()) return;
            BufferView const& points = Nearest(desc.points);
            if (points.components < 3) return;
            // An instanced mesh (a prototype): the corners of its points' box,
            // as the Hydra delegate measures instanced prims; otherwise every
            // point.
            Bounds local;
            for (size_t i = 0; i < points.count; ++i) {
                const size_t base = size_t(points.components) * i;
                const Vec3d p(FloatAt(points, base), FloatAt(points, base + 1), FloatAt(points, base + 2));
                if (desc.instanced) Extend(local, p);
                else Extend(bounds, transform.transform(p));
            }
            if (desc.instanced && !local.empty())
                for (int k = 0; k < 8; ++k)
                    Extend(bounds, transform.transform(Vec3d((k & 1) ? local.max[0] : local.min[0],
                                                             (k & 2) ? local.max[1] : local.min[1],
                                                             (k & 4) ? local.max[2] : local.min[2])));
        } else if (prototype.kind() == PrototypeId::Kind::Curves) {
            backdrop::ExtendByCurves(bounds, impl.curves.get(prototype.value(), "curves").desc,
                                     impl.options.defaultCurveWidth, transform);
        } else {
            SpheresDesc const& desc = impl.spheres.get(prototype.value(), "spheres").desc;
            if (desc.centers.empty()) return;
            BufferView const& centers = Nearest(desc.centers);
            for (size_t i = 0; i < centers.count; ++i) {
                const double r = i < desc.radii.count ? std::abs(FloatAt(desc.radii, i)) : 0.0;
                const size_t base = size_t(centers.components) * i;
                const Vec3d c(FloatAt(centers, base), FloatAt(centers, base + 1), FloatAt(centers, base + 2));
                // The corners of the sphere's box, transformed.
                for (int k = 0; k < 8; ++k)
                    Extend(bounds, transform.transform(Vec3d(c[0] + ((k & 1) ? r : -r), c[1] + ((k & 2) ? r : -r),
                                                             c[2] + ((k & 4) ? r : -r))));
            }
        }
    });
    return bounds;
}

CameraDesc BackdropCamera(Bounds const& bounds, UpAxis upAxis, double aspectRatio, double azimuth)
{
    return backdrop::Camera(bounds, upAxis, aspectRatio, azimuth);
}

Backdrop AddBackdrop(Scene& scene, BackdropOptions const& options)
{
    Scene::Impl& impl = detail::SceneAccess::impl(scene);
    if (impl.backdrop) throw Error(ErrorCode::InvalidArgument, "the scene has a backdrop already");
    if (options.style == BackdropStyle::None) throw Error(ErrorCode::InvalidArgument, "backdrop style none");
    const Bounds bounds = options.bounds ? *options.bounds : SceneBounds(scene);
    if (!backdrop::Usable(bounds))
        throw Error(ErrorCode::InvalidArgument,
                    bounds.empty() ? "the scene has no visible geometry to put on a backdrop"
                                   : "the backdrop's bounds are not finite or are a single point");
    // Without a facing point the turn is the azimuth itself (no 0 + azimuth
    // rounding).
    const double azimuth = options.facing
        ? backdrop::FacingTurn(bounds, options.upAxis, *options.facing) + options.azimuth
        : options.azimuth;
    const backdrop::Geometry geometry = backdrop::Make(bounds, options.style, options.upAxis, azimuth, options.shape);
    Backdrop result;
    result.style = options.style;
    result.shape = options.shape;
    result.lightBounce = options.lightBounce;
    result.upAxis = options.upAxis;
    result.azimuth = azimuth;
    result.bounds = bounds;
    result.camera = backdrop::Camera(bounds, options.upAxis, options.aspectRatio, azimuth);

    auto points = std::make_shared<const std::vector<float>>(geometry.points);
    auto normals = std::make_shared<const std::vector<float>>(geometry.normals);
    auto indices = std::make_shared<const std::vector<int32_t>>(geometry.indices);
    MeshDesc mesh;
    mesh.points = Constant(BufferView::Of(points, 3, DataType::Float32));
    mesh.normals = BufferView::Of(normals, 3, DataType::Float32);
    mesh.normalsInterpolation = Interpolation::Vertex;
    mesh.faceVertexIndices = BufferView::Of(indices, 1, DataType::Int32);
    mesh.doubleSided = true;
    result.mesh = scene.addMesh(mesh);

    // Matte, in the working space (the colour is linear Rec.709), as the
    // Hydra delegate's fallback material renders the same backdrop.
    MaterialDesc material;
    material.kind = MaterialDesc::Kind::Diffuse;
    material.name = "backdrop";
    std::shared_ptr<const color::ColorManagement> color = impl.context ? impl.context->colorManagement() : nullptr;
    material.color = color ? color::ColorToWorkingSpace(*color, geometry.surface, color::kLightColorSpace)
                           : geometry.surface;
    result.material = scene.addMaterial(material);

    InstanceDesc instance;
    instance.prototype = result.mesh;
    instance.materials = {result.material};
    result.instance = scene.addInstance(instance);

    LightDesc key;
    key.shape = LightDesc::Shape::Rect;
    key.transform = Constant(geometry.key.transform);
    key.width = geometry.key.width;
    key.height = geometry.key.height;
    key.intensity = geometry.key.intensity;
    key.normalize = true;
    key.color = geometry.key.color;
    key.colorSpace = "lin_rec709";
    result.lights.push_back(scene.addLight(key));

    if (options.dome) {
        EnvironmentDesc dome;
        dome.kind = EnvironmentDesc::Kind::Dome;
        dome.color = geometry.dome;
        dome.colorSpace = "lin_rec709";
        result.environment = scene.addEnvironment(dome);
    }

    Scene::Impl::BackdropState state;
    state.instance = result.instance.v;
    for (LightId light : result.lights) state.lights.insert(light.v);
    if (result.environment) state.environments.insert(result.environment.v);
    state.sceneEnvironments = !options.dome;
    state.neutral = options.lightBounce == BackdropLightBounce::Neutral;
    impl.backdrop = std::move(state);
    impl.instances.leaveOutCatchers(true);
    impl.edited(DirtyKind::Light | DirtyKind::Environment);
    return result;
}

void RemoveBackdrop(Scene& scene, Backdrop const& backdrop)
{
    Scene::Impl& impl = detail::SceneAccess::impl(scene);
    if (backdrop.instance) scene.remove(backdrop.instance);
    if (backdrop.mesh) scene.remove(backdrop.mesh);
    if (backdrop.material) scene.remove(backdrop.material);
    for (LightId light : backdrop.lights) scene.remove(light);
    if (backdrop.environment) scene.remove(backdrop.environment);
    impl.backdrop.reset();
    impl.instances.leaveOutCatchers(false);
    impl.edited(DirtyKind::Light | DirtyKind::Environment);
}

} // namespace prism

bool SceneManager::transparentBackground(BackgroundView const& view) const
{
    return view.alpha && (!view.domeVisible || noEnvironment) && !view.backdrop &&
        std::ranges::any_of(placements(), [&](auto const& placed) {
            return !disabled_placements.contains(placed.first) && transmits(placed.first, placed.second);
        });
}

bool SceneManager::transmits(int id, Geometry* geometry) const
{
    bool found = false;
    auto visit = [&](Material const* material) { found = found || (material && material->transmissive()); };
    if (!geometry || !(triangles(id) || spheres(id))) return false;
    if (auto const* bound = binding(id)) {
        visit(bound->fallback);
        bound->triangles.forEach(visit);
    }
    if (auto const* mesh = dynamic_cast<Mesh const*>(geometry)) {
        visit(mesh->material_override);
        for (auto const& [index, material] : mesh->materials) visit(material);
    } else {
        for (int i = 0; i < geometry->vertex_count && !found; ++i) visit(geometry->getMaterial(unsigned(i), 0u));
    }
    return found;
}
