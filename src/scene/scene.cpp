// The public scene (include/prism/scene.h): descriptions by handle and
// their edits, and the renderer's scene creation.

#include "scene_impl.h"

#include "core/utf8_path.h"

namespace prism {
namespace scene_detail {

[[noreturn]] void Throw(ErrorCode code, std::string const& message) { throw Error(code, message); }

void Check(bool ok, std::string const& message)
{
    if (!ok) Throw(ErrorCode::InvalidArgument, message);
}

} // namespace scene_detail

using namespace scene_detail;

// ── Scene

Scene::Scene(std::shared_ptr<Impl> impl) : m_impl(std::move(impl)) {}
Scene::~Scene() = default;

MeshId Scene::addMesh(MeshDesc const& desc)
{
    const MeshId id{m_impl->meshes.add({RetainMesh(desc), ++m_impl->versions})};
    m_impl->edited(DirtyKind::Structure);
    return id;
}
void Scene::updateMesh(MeshId id, MeshDesc const& desc)
{
    auto& mesh = m_impl->meshes.get(id.v, "mesh");
    mesh.desc = RetainMesh(desc);
    mesh.version = ++m_impl->versions;
    m_impl->edited(DirtyKind::Prototype);
}
void Scene::updateMeshPoints(MeshId id, Sampled<BufferView> const& points)
{
    MeshDesc desc = m_impl->meshes.get(id.v, "mesh").desc;
    desc.points = points;
    auto& mesh = m_impl->meshes.get(id.v, "mesh");
    mesh.desc = RetainMesh(std::move(desc));
    mesh.version = ++m_impl->versions;
    m_impl->edited(DirtyKind::Prototype);
}
SpheresId Scene::addSpheres(SpheresDesc const& desc)
{
    const SpheresId id{m_impl->spheres.add({RetainSpheres(desc), ++m_impl->versions})};
    m_impl->edited(DirtyKind::Structure);
    return id;
}
void Scene::updateSpheres(SpheresId id, SpheresDesc const& desc)
{
    auto& spheres = m_impl->spheres.get(id.v, "spheres");
    spheres.desc = RetainSpheres(desc);
    spheres.version = ++m_impl->versions;
    m_impl->edited(DirtyKind::Prototype);
}
CurvesId Scene::addCurves(CurvesDesc const& desc)
{
    const CurvesId id{m_impl->curves.add({RetainCurves(desc), ++m_impl->versions})};
    m_impl->edited(DirtyKind::Structure);
    return id;
}
void Scene::updateCurves(CurvesId id, CurvesDesc const& desc)
{
    auto& curves = m_impl->curves.get(id.v, "curves");
    curves.desc = RetainCurves(desc);
    curves.version = ++m_impl->versions;
    m_impl->edited(DirtyKind::Prototype);
}
void Scene::Impl::checkPrototype(PrototypeId prototype)
{
    switch (prototype.kind()) {
    case PrototypeId::Kind::Mesh: meshes.get(prototype.value(), "mesh"); break;
    case PrototypeId::Kind::Spheres: spheres.get(prototype.value(), "spheres"); break;
    case PrototypeId::Kind::Curves: curves.get(prototype.value(), "curves"); break;
    case PrototypeId::Kind::Volume: volumes.get(prototype.value(), "volume"); break;
    default: Throw(ErrorCode::InvalidArgument, "the prototype has an unknown kind");
    }
}

InstanceId Scene::addInstance(InstanceDesc const& desc)
{
    InstanceDesc retained = RetainInstance(desc);
    m_impl->checkPrototype(retained.prototype);
    for (MaterialId material : retained.materials)
        if (material) m_impl->materials.get(material.v, "material");
    m_impl->edited(Impl::instanceEdit(retained, uint32_t(DirtyKind::Structure)));
    const InstanceId id{m_impl->instances.add(std::move(retained))};
    return id;
}
void Scene::updateInstance(InstanceId id, InstanceDesc const& desc)
{
    m_impl->instances.get(id.v, "instance");
    InstanceDesc retained = RetainInstance(desc);
    m_impl->checkPrototype(retained.prototype);
    for (MaterialId material : retained.materials)
        if (material) m_impl->materials.get(material.v, "material");
    InstanceDesc& instance = m_impl->instances.get(id.v, "instance");
    const uint32_t kinds = DirtyKind::Structure | DirtyKind::Placement | DirtyKind::Material;
    m_impl->edited(Impl::instanceEdit(instance, kinds) | Impl::instanceEdit(retained, kinds));
    instance = std::move(retained);
}
void Scene::setTransform(InstanceId id, Sampled<Matrix4d> const& transform)
{
    Check(!transform.empty(), "an instance needs a transform");
    InstanceDesc& instance = m_impl->instances.get(id.v, "instance");
    instance.transform = transform;
    if (instance.prototype.kind() == PrototypeId::Kind::Volume) return m_impl->edited(DirtyKind::Volume);
    if (!m_impl->editedBesidesMoves) m_impl->movedInstances.push_back(id.v);
    m_impl->dirty |= uint32_t(DirtyKind::Placement);
}
void Scene::setVisible(InstanceId id, bool visible)
{
    InstanceDesc& instance = m_impl->instances.get(id.v, "instance");
    instance.visible = visible;
    m_impl->edited(Impl::instanceEdit(instance, uint32_t(DirtyKind::Placement)));
}
void Scene::setMaterials(InstanceId id, std::vector<MaterialId> const& materials)
{
    for (MaterialId material : materials)
        if (material) m_impl->materials.get(material.v, "material");
    InstanceDesc& instance = m_impl->instances.get(id.v, "instance");
    instance.materials = materials;
    m_impl->edited(Impl::instanceEdit(instance, uint32_t(DirtyKind::Material)));
}

MaterialId Scene::addMaterial(MaterialDesc const& desc)
{
    Impl::MaterialEntry entry;
    entry.desc = desc;
    const MaterialId id{m_impl->materials.add(std::move(entry))};
    m_impl->edited(DirtyKind::Material);
    return id;
}
bool Scene::Impl::mentionsImage(MaterialEntry const& entry, std::set<std::string> const& names) const
{
    std::string text;
    if (entry.desc.kind == MaterialDesc::Kind::MaterialXString) {
        text = entry.desc.document;
    } else if (entry.desc.kind == MaterialDesc::Kind::MaterialXFile) {
        std::ifstream in(Utf8Path(entry.desc.path), std::ios::binary);
        if (in) text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    for (std::string const& name : names)
        if (text.find(name) != std::string::npos) return true;
    return false;
}

void Scene::setImage(std::string const& name, ImageDesc const& image)
{
    Impl& impl = *m_impl;
    if (!impl.images)
        impl.images = std::make_unique<detail::ImageSource>(impl.context->materialSettings().cacheDirectory);
    if (impl.images->set(name, image)) {
        impl.changedImages.insert(name);
        impl.edited(DirtyKind::Material);
    }
}
void Scene::removeImage(std::string const& name)
{
    Impl& impl = *m_impl;
    if (impl.images && impl.images->release(name)) {
        impl.changedImages.insert(name);
        impl.edited(DirtyKind::Material);
    }
}
void Scene::updateMaterial(MaterialId id, MaterialDesc const& desc)
{
    auto& entry = m_impl->materials.get(id.v, "material");
    entry.desc = desc;
    entry.compiled.reset();
    entry.volume.reset();
    entry.surfaceWarned = false;
    entry.prebuilt = false;
    entry.converted = false;
    entry.problems.clear();
    entry.inspected = false;
    m_impl->edited(DirtyKind::Material);
}
LightId Scene::addLight(LightDesc const& desc)
{
    Check(!desc.transform.empty(), "a light needs a transform");
    const LightId id{m_impl->lights.add(desc)};
    m_impl->edited(DirtyKind::Light);
    return id;
}
void Scene::updateLight(LightId id, LightDesc const& desc)
{
    Check(!desc.transform.empty(), "a light needs a transform");
    m_impl->lights.get(id.v, "light") = desc;
    m_impl->edited(DirtyKind::Light);
}
EnvironmentId Scene::addEnvironment(EnvironmentDesc const& desc)
{
    Check(!desc.transform.empty(), "an environment needs a transform");
    Check(desc.kind != EnvironmentDesc::Kind::LatLong || !desc.texture.empty(), "a lat-long environment needs a texture");
    const EnvironmentId id{m_impl->environments.add(desc)};
    m_impl->edited(DirtyKind::Environment);
    return id;
}
void Scene::updateEnvironment(EnvironmentId id, EnvironmentDesc const& desc)
{
    Check(!desc.transform.empty(), "an environment needs a transform");
    m_impl->environments.get(id.v, "environment") = desc;
    m_impl->edited(DirtyKind::Environment);
}
CameraId Scene::addCamera(CameraDesc const& desc)
{
    Check(!desc.cameraToWorld.empty(), "a camera needs a transform");
    std::lock_guard lock(m_impl->camerasMutex);
    return CameraId{m_impl->cameras.add(desc)};
}
void Scene::updateCamera(CameraId id, CameraDesc const& desc)
{
    Check(!desc.cameraToWorld.empty(), "a camera needs a transform");
    std::lock_guard lock(m_impl->camerasMutex);
    m_impl->cameras.get(id.v, "camera") = desc;
}
CameraDesc Scene::camera(CameraId id) const
{
    std::lock_guard lock(m_impl->camerasMutex);
    return m_impl->cameras.get(id.v, "camera");
}

VolumeId Scene::addVolume(VolumeDesc const& desc)
{
    const VolumeId id{m_impl->volumes.add({RetainVolume(desc), {}, {}})};
    m_impl->edited(DirtyKind::Volume);
    return id;
}
void Scene::updateVolume(VolumeId id, VolumeDesc const& desc)
{
    auto& volume = m_impl->volumes.get(id.v, "volume");
    volume = {RetainVolume(desc), {}, {}};
    m_impl->edited(DirtyKind::Volume);
}

void Scene::remove(MeshId id)
{
    m_impl->meshes.remove(id.v, "mesh");
    m_impl->edited(DirtyKind::Structure);
}
void Scene::remove(SpheresId id)
{
    m_impl->spheres.remove(id.v, "spheres");
    m_impl->edited(DirtyKind::Structure);
}
void Scene::remove(CurvesId id)
{
    m_impl->curves.remove(id.v, "curves");
    m_impl->edited(DirtyKind::Structure);
}
void Scene::remove(InstanceId id)
{
    const uint32_t kinds =
        Impl::instanceEdit(m_impl->instances.get(id.v, "instance"), uint32_t(DirtyKind::Structure));
    m_impl->instances.remove(id.v, "instance");
    m_impl->edited(kinds);
}
void Scene::remove(MaterialId id)
{
    m_impl->materials.remove(id.v, "material");
    m_impl->edited(DirtyKind::Material);
}
void Scene::remove(LightId id)
{
    m_impl->lights.remove(id.v, "light");
    m_impl->edited(DirtyKind::Light);
}
void Scene::remove(EnvironmentId id)
{
    m_impl->environments.remove(id.v, "environment");
    m_impl->edited(DirtyKind::Environment);
}
void Scene::remove(VolumeId id)
{
    m_impl->volumes.remove(id.v, "volume");
    m_impl->edited(DirtyKind::Volume);
}
void Scene::remove(CameraId id)
{
    std::lock_guard lock(m_impl->camerasMutex);
    m_impl->cameras.remove(id.v, "camera");
}

CommitResult Scene::commit(ProgressCallback const& progress) { return m_impl->commit(progress); }
uint64_t Scene::revision() const { return m_impl->revision; }
uint32_t Scene::pendingEdits() const { return m_impl->dirty; }
std::vector<Diagnostic> Scene::diagnostics() const { return m_impl->diagnostics; }
std::vector<MaterialOutputInfo> Scene::materialOutputs(MaterialId id) const
{
    auto const& entry = m_impl->materials.get(id.v, "material");
    if (!entry.compiled) return {};
    return Impl::outputInfos(entry);
}
SceneOptions const& Scene::options() const { return m_impl->options; }

// ── Renderer

// The key function of Error: its vtable and type information live in the
// core library, which exports them (prism/types.h).
Error::~Error() = default;

Renderer::Renderer() : Renderer(RendererOptions::FromEnvironment()) {}
Renderer::Renderer(RendererOptions const& options) : m_context(std::make_shared<RendererContext>(options)) {}
Renderer::Renderer(std::shared_ptr<RendererContext> context) : m_context(std::move(context))
{
    if (!m_context) Throw(ErrorCode::InvalidArgument, "a renderer needs a context");
}

Scene Renderer::createScene(SceneOptions const& options) const
{
    Check(defaults::ValidCurveWidth(options.defaultCurveWidth), "SceneOptions::defaultCurveWidth must be positive");
    auto impl = std::make_shared<Scene::Impl>();
    impl->context = m_context;
    impl->options = options;
    return Scene(std::move(impl));
}

} // namespace prism
