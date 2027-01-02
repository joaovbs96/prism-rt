// Scene::commit: the SceneManager devices render, from the scene's
// descriptions with the loaders' conversions (USD placements and shapes,
// glTF/OBJ triangle meshes and OBJ displacement, UsdLux lights, domes, the
// CLI's environments), or the spare revision updated in place.

#include "scene_impl.h"
#include "curve_conversion.h"

#include "core/load_profile.h"
#include "core/utf8_path.h"
#include "device/light_table.h"
#include "motion/motion_render.h"

#include <tbb/parallel_for.h>
#include <tbb/task_group.h>

#include <algorithm>
#include <deque>
#include <optional>
#include <set>

namespace prism {

using namespace scene_detail;

namespace {

// The space a colour of the SDK's light and environment descriptions is read
// in: `tag` when the colour management knows it (or it is empty: the working
// space), else linear Rec.709, the space of an untagged light colour, with
// one warning per unknown name and input (as the USD loaders read an unknown tag).
template <class Warn>
std::string knownColorSpaceOrDefault(std::string const& tag, color::ColorManagement const& colorManagement,
                                     char const* what, std::set<std::string>& warned, Warn&& warn)
{
    if (tag.empty() || tag == color::kLightColorSpace || !colorManagement.Resolve(tag).empty()) return tag;
    if (warned.insert(std::string(what) + ":" + tag).second)
        warn(std::string("unknown colour space '") + tag + "' on " + what + "; read as linear Rec.709");
    return color::kLightColorSpace;
}

// The reader of the descriptions' colour-space tags: knownColorSpaceOrDefault
// that reports an unknown tag as a scene diagnostic of `category` and once in
// the log.
template <class Diagnose>
auto ColorSpaceReader(color::ColorManagement const& colorManagement, std::set<std::string>& warned,
                      char const* category, Diagnose diagnose)
{
    return [&colorManagement, &warned, category, diagnose](std::string const& tag, char const* what) {
        return knownColorSpaceOrDefault(tag, colorManagement, what, warned, [&](std::string const& message) {
            diagnose(category, message);
            prism::logging::Current().warnOnce(category, message, message);
        });
    };
}

std::array<double, 16> Flat(Matrix4d const& m)
{
    std::array<double, 16> result{};
    for (int row = 0; row < 4; ++row)
        for (int column = 0; column < 4; ++column) result[size_t(row * 4 + column)] = m[size_t(row)][column];
    return result;
}

// Placements become Embree instances as the delegate's do (revision_parts.h).
using revision::AttachInstance;
using revision::PlacementTransformOf;

bool SameBits(Matrix4d const& a, Matrix4d const& b) { return std::memcmp(a.m, b.m, sizeof(a.m)) == 0; }

std::array<uint64_t, 16> Bits(Matrix4d const& m)
{
    std::array<uint64_t, 16> bits{};
    std::memcpy(bits.data(), m.m, sizeof(m.m));
    return bits;
}

bool SamePrimvars(std::shared_ptr<const InstancePrimvars> const& a, std::shared_ptr<const InstancePrimvars> const& b)
{
    if (a == b) return true;
    if (!a || !b || a->values.size() != b->values.size()) return false;
    for (size_t i = 0; i < a->values.size(); ++i) {
        auto const &x = a->values[i], &y = b->values[i];
        if (x.name != y.name || x.components != y.components ||
            std::memcmp(x.value.data(), y.value.data(), sizeof(x.value)) != 0)
            return false;
    }
    return true;
}

// A mesh's constant displayColor and displayOpacity, as placement values. The
// mesh conversion leaves them to the fallback material (NamedPrimvars), so a
// material that reads them (a primvar reader, geompropvalue) finds them on
// the placement instead. Null: the mesh has neither.
std::shared_ptr<const InstancePrimvars> ConstantDisplayPrimvars(MeshDesc const& desc)
{
    std::shared_ptr<InstancePrimvars> result;
    for (Primvar const& primvar : desc.primvars) {
        if (primvar.interpolation != Interpolation::Constant ||
            (primvar.name != "displayColor" && primvar.name != "displayOpacity")) continue;
        BufferView const& data = primvar.data;
        if (!data.data || data.count < 1 || data.components < 1 || data.components > 4 ||
            (data.type != DataType::Float32 && data.type != DataType::Float64)) continue;
        InstancePrimvars::Value value;
        value.name = primvar.name;
        value.components = int(data.components);
        for (int c = 0; c < value.components; ++c) value.value[size_t(c)] = FloatAt(data, size_t(c));
        if (!result) result = std::make_shared<InstancePrimvars>();
        result->values.push_back(std::move(value));
    }
    return result;
}

constexpr uint32_t kAllKinds = DirtyKind::Placement | DirtyKind::Prototype | DirtyKind::Material |
                               DirtyKind::Light | DirtyKind::Environment | DirtyKind::Structure |
                               DirtyKind::Volume;

} // namespace

// The conversion of a deforming mesh again, with other points (the same
// topology, so the same vertex count) and normals (empty: the same).
static std::unique_ptr<Mesh, mesh::ConvertedMeshDeleter> ConvertAt(ShapeStorage::Conversion const& conversion,
                                                                  bool verbatim, std::vector<float> const& points,
                                                                  std::vector<float> const& normals)
{
    MeshDesc desc = conversion.desc;
    BufferView view;
    view.data = points.data();
    view.count = points.size() / 3;
    view.components = 3;
    view.type = DataType::Float32;
    desc.points = Constant(view);
    if (!normals.empty()) {
        view.data = normals.data();
        view.count = normals.size() / 3;
        desc.normals = view;
    }
    if (verbatim) return TriangleMesh(desc);
    mesh::MeshSource source = SourceOf(desc, conversion.counts);
    source.deforms = true;
    // Faces are cut as the static mesh's: other triangles would change its vertices.
    source.cutPoints = SourceOf(conversion.desc, conversion.counts).points;
    if (conversion.level > 0 || !conversion.slotMaterials.empty())
        return mesh::ConvertMesh(source, conversion.subdivision,
                                 SlotDisplacers(desc, source.faceVertexCounts.size(), conversion.slotMaterials),
                                 conversion.level, conversion.tangentFree).mesh;
    std::unique_ptr<Mesh, mesh::ConvertedMeshDeleter> converted(new Mesh());
    std::vector<int> coarse;
    if (!mesh::BuildPolygonMesh(source, conversion.flatten ? conversion.world : Matrix4d(), *converted, coarse,
                                 mesh::SharesTangents(conversion.subdivision, conversion.tangentFree),
                                 &source.cutPoints))
        return nullptr;
    return converted;
}

// How a converted mesh deforms: converted again at each step's points.
static std::shared_ptr<const motion::Deformer> MeshDeformer(ShapeStorage const& storage, double timeCodesPerSecond)
{
    if (!storage.conversion || !storage.mesh) return nullptr;
    auto conversion = std::make_shared<const ShapeStorage::Conversion>(*storage.conversion);
    auto deformer = std::make_shared<motion::Deformer>();
    deformer->geometry = storage.mesh.get();
    for (auto const& sample : conversion->desc.points) deformer->times.push_back(sample.time);
    deformer->minimumSteps = conversion->desc.accelerations.empty() ? 2u : motion::kMaxSteps;
    const bool verbatim = storage.verbatim;
    Mesh const* converted = storage.mesh.get();
    deformer->evaluate = [conversion, verbatim, timeCodesPerSecond, converted](double time, motion::GeometryAt& out) {
        std::vector<float> points, normals;
        if (!PointsAt(conversion->desc, time, timeCodesPerSecond, points)) return false;
        if (conversion->reevaluation)
            return mesh::Reevaluate(*conversion->reevaluation, *converted, points, out.vertices, out.normals,
                                    out.tangents);
        NormalsAt(conversion->desc, time, normals);
        auto mesh = ConvertAt(*conversion, verbatim, points, normals);
        if (!mesh) return false;
        mesh->ensureTangents();
        out.vertices = std::move(mesh->vertices);
        out.normals = std::move(mesh->normals);
        out.tangents = std::move(mesh->tangents);
        return true;
    };
    return deformer;
}

// How spheres with centre samples move (the same radii).
static std::shared_ptr<const motion::Deformer> SphereDeformer(SpheresDesc const& desc, Geometry* geometry)
{
    if (!motion::Animated(desc.centers)) return nullptr;
    const size_t count = desc.radii.count;
    for (auto const& sample : desc.centers)
        if (sample.value.count != count) return nullptr;
    auto centers = std::make_shared<const Sampled<BufferView>>(Sorted(desc.centers));
    BufferView radii = desc.radii;
    auto deformer = std::make_shared<motion::Deformer>();
    deformer->geometry = geometry;
    for (auto const& sample : *centers) deformer->times.push_back(sample.time);
    deformer->evaluate = [centers, radii, count](double time, motion::GeometryAt& out) {
        const motion::Bracket b = motion::BracketOf(*centers, time);
        auto const* a = static_cast<float const*>((*centers)[b.lower].value.data);
        auto const* c = static_cast<float const*>((*centers)[b.upper].value.data);
        auto const* r = static_cast<float const*>(radii.data);
        const float w = float(b.weight);
        out.spheres.resize(4 * count);
        for (size_t i = 0; i < count; ++i) {
            for (int k = 0; k < 3; ++k) {
                const float x = a[3 * i + size_t(k)], y = c[3 * i + size_t(k)];
                out.spheres[4 * i + size_t(k)] = b.lower == b.upper ? x : x + (y - x) * w;
            }
            out.spheres[4 * i + 3] = r[i];
        }
        return true;
    };
    return deformer;
}

// A placement's materials: slot 0 for the placement, and per triangle the
// materials of the other slots (face slots, or the triangle slots of a
// displaced triangle list).
static SceneManager::PlacementMaterialBinding BindingOf(ShapeStorage* shape, std::vector<Material*> const& materials)
{
    SceneManager::PlacementMaterialBinding binding;
    binding.fallback = materials[0];
    if (!shape) return binding;
    BufferView const& faceSlots = shape->faceSlots;
    if (!faceSlots.empty() || !shape->triangleSlots.empty()) {
        if (auto made = shape->bindings.find(materials); made != shape->bindings.end()) {
            binding.triangles = made->second;
            return binding;
        }
        const size_t triangles = shape->mesh->indices.size() / 3;
        std::vector<Material*> table(triangles, nullptr);
        for (size_t t = 0; t < triangles; ++t) {
            int slot = 0;
            if (!shape->triangleSlots.empty()) {
                slot = t < shape->triangleSlots.size() ? shape->triangleSlots[t] : 0;
            } else {
                const size_t face = shape->coarseFaces.size() ? size_t(shape->coarseFaces[t]) : t;
                slot = face < faceSlots.count ? IntAt(faceSlots, face) : 0;
            }
            if (slot <= 0) continue;
            Material* material = size_t(slot) < materials.size() ? materials[size_t(slot)] : nullptr;
            table[t] = material ? material : materials[0];
        }
        binding.triangles = TriangleMaterials(std::move(table));
        shape->bindings.emplace(materials, binding.triangles);
    }
    return binding;
}

// A mesh in messages: its name, or its handle without one.
static std::string MeshLabel(MeshDesc const& desc, uint64_t handle)
{
    return "mesh <" + (desc.name.empty() ? "MeshId " + std::to_string(handle) : desc.name) + ">";
}

// The image file of a light or dome. A missing one fails the commit, which
// keeps the committed revision and the edits: the next commit tries again.
static std::filesystem::path TextureFile(const char* user, std::string const& texture)
{
    const std::filesystem::path path = Utf8Path(texture);
    std::error_code error;
    if (!std::filesystem::exists(path, error))
        Throw(ErrorCode::NotFound, std::string(user) + " texture " +
                                       (error ? "cannot be read (" + error.message() + ")" : "does not exist") + ": " +
                                       texture);
    return path;
}

// The images the edited lights and environments read, before the commit
// compiles materials and converts meshes.
void Scene::Impl::checkLightingTextures(uint32_t edits)
{
    if (Has(edits, DirtyKind::Environment))
        environments.forEach([&](uint64_t handle, EnvironmentDesc& desc) {
            // A backdrop's dome replaces the scene's environments.
            if (backdrop && !backdrop->sceneEnvironments && !backdrop->environments.count(handle)) return;
            if (desc.kind == EnvironmentDesc::Kind::LatLong) {
                if (!std::filesystem::exists(Utf8Path(desc.texture)))
                    Throw(ErrorCode::NotFound, "Environment does not exist: " + desc.texture);
            } else if (desc.kind == EnvironmentDesc::Kind::Dome && !desc.texture.empty()) {
                TextureFile("Dome", desc.texture);
            }
        });
    if (Has(edits, DirtyKind::Light))
        lights.forEach([&](uint64_t, LightDesc& desc) {
            if (desc.shape == LightDesc::Shape::Rect && !desc.texture.empty()) TextureFile("Light", desc.texture);
        });
}

// Environments, in order; several add up.
std::shared_ptr<EnvironmentStorage> Scene::Impl::buildEnvironment(
    std::shared_ptr<const color::ColorManagement> const& colorManagement)
{
    auto storage = std::make_shared<EnvironmentStorage>();
    std::set<std::string> warnedSpaces;
    auto readSpace = ColorSpaceReader(*colorManagement, warnedSpaces, "environment",
        [this](char const* category, std::string const& message) {
            diagnose(DiagnosticLevel::Warning, category, message, false);
        });
    auto toWorking = [&](Color3 const& color, std::string const& tag) {
        const std::string space = readSpace(tag, "an environment colour");
        if (space.empty()) return color;
        if (space == color::kLightColorSpace) return colorManagement->FromRec709(color);
        float pixel[3] = {color.x(), color.y(), color.z()};
        colorManagement->ToWorkingSpace(space, pixel, 1, 3);
        return Color3(pixel[0], pixel[1], pixel[2]);
    };
    auto black = std::make_unique<ColorTexture>(Color3(0));
    auto background = std::make_unique<ConstantColorBackground>(black.get());
    storage->environment = background.get();
    storage->textures.push_back(std::move(black));
    storage->environments.push_back(std::move(background));
    std::vector<Environment const*> domes;
    environments.forEach([&](uint64_t handle, EnvironmentDesc& desc) {
        // A backdrop's dome replaces the scene's environments.
        if (backdrop && !backdrop->sceneEnvironments && !backdrop->environments.count(handle)) return;
        std::unique_ptr<Environment> environment;
        if (desc.kind == EnvironmentDesc::Kind::Constant) {
            auto texture = std::make_unique<ColorTexture>(toWorking(desc.color, desc.colorSpace) *
                                                          (desc.intensity * std::exp2(desc.exposure)));
            environment = std::make_unique<ConstantColorBackground>(texture.get());
            storage->textures.push_back(std::move(texture));
        } else if (desc.kind == EnvironmentDesc::Kind::LatLong) {
            auto texture = std::make_unique<ImageTexture<Color3>>(Utf8Path(desc.texture), desc.textureColorSpace, colorManagement);
            texture->adjustExposure(desc.exposure);
            environment = std::make_unique<EnvironmentMap>(texture.get(), toWorking(desc.color, desc.colorSpace) *
                                                           desc.intensity, *colorManagement);
            storage->textures.push_back(std::move(texture));
        } else {
            // As the delegate's domes: over the cache's importance tables.
            std::shared_ptr<Texture<Color3>> texture = whiteEnvironment;
            if (!desc.texture.empty())
                texture = std::make_shared<ImageTexture<Color3>>(Utf8Path(desc.texture), desc.textureColorSpace, colorManagement);
            const Color3 multiplier = toWorking(desc.color, desc.colorSpace) * (desc.intensity * std::exp2(desc.exposure));
            const Matrix4d inverse = Nearest(desc.transform).inverse();
            std::array<float, 9> linear;
            for (int row = 0; row < 3; ++row)
                for (int col = 0; col < 3; ++col) linear[size_t(row * 3 + col)] = float(inverse[size_t(col)][row]);
            auto dome = std::make_unique<revision::CachedTransformedEnvironment>(
                environmentCache.Get(std::move(texture), multiplier, *colorManagement), linear);
            if (dome->singularTransform())
                diagnose(DiagnosticLevel::Warning, "environment", "invalid or singular dome transform; using identity");
            environment = std::move(dome);
        }
        environment->diffuseFactor = desc.diffuse;
        environment->specularFactor = desc.specular;
        domes.push_back(environment.get());
        storage->environments.push_back(std::move(environment));
    });
    if (domes.size() == 1) {
        storage->environment = const_cast<Environment*>(domes.front());
        storage->black = false;
    } else if (domes.size() > 1) {
        auto composite = std::make_unique<CompositeEnvironment>(domes, *colorManagement);
        storage->environment = composite.get();
        storage->black = false;
        storage->environments.push_back(std::move(composite));
    }
    return storage;
}

// The visible volume instances: each under its volume material (slot 0), or as
// the default volume of its density field, in scene units. Grids load once;
// one that cannot be read is an Error diagnostic and its volume is left out.
std::shared_ptr<const volume::VolumeSet> Scene::Impl::buildVolumes()
{
    auto set = std::make_shared<volume::VolumeSet>();
    const float unit = float(metersPerUnit());
    std::set<std::pair<uint64_t, std::string>> failed;  // fields reported this commit
    volumes.forEach([](uint64_t, VolumeEntry& entry) {
        for (VolumeEntry::Applied& applied : entry.applied) applied.used = false;
    });
    instances.forEach([&](uint64_t instanceHandle, InstanceTable::Instance const& instance) {
        if (instance.prototype().kind() != PrototypeId::Kind::Volume || !instance.visible()) return;
        const Sampled<Matrix4d> motion = instance.motion();
        if (std::any_of(motion.begin(), motion.end(), [&](auto const& sample) {
                return !(sample.value == motion.front().value);
            }) && volumeWarnedMotion.insert(instanceHandle).second)
            diagnose(DiagnosticLevel::Warning, "volume", "a volume moves; it renders without motion blur, at its "
                     "transform nearest the frame time");
        const uint64_t handle = instance.prototype().value();
        VolumeEntry& entry = volumes.get(handle, "volume (of an instance)");
        VolumeDesc const& desc = entry.desc;
        auto load = [&](VolumeFieldDesc const& field) -> std::shared_ptr<const volume::Grid> {
            if (failed.count({handle, field.name})) return nullptr;
            std::shared_ptr<const volume::Grid>& grid = entry.grids[field.name];
            if (grid) return grid;
            try {
                grid = field.file.empty()
                           ? volume::DenseGrid(field.dims, static_cast<float const*>(field.values.data),
                                               field.indexToObject)
                           : volume::LoadGrid(field.file, field.gridName, field.gridIndex);
            } catch (std::exception const& e) {
                diagnose(DiagnosticLevel::Error, "volume", std::string(e.what()) + "; the volume is not rendered");
                failed.insert({handle, field.name});
                return nullptr;
            }
            if (grid->nonFiniteValues > 0)
                diagnose(DiagnosticLevel::Warning, "volume", volume::NonFiniteNote(*grid, field.file));
            return grid;
        };
        VolumeFieldDesc const* density = nullptr;
        for (VolumeFieldDesc const& field : desc.fields)
            if (field.name == "density") density = &field;
        if (!density && desc.fields.size() == 1) density = &desc.fields.front();

        const MaterialId id = instance.materials().empty() ? MaterialId{} : instance.materials().front();
        MaterialEntry const* material = id ? &materials.get(id.v, "material") : nullptr;
        if (material && !material->volume && material->problems.empty() &&
            volumeWarnedMaterials.insert({handle, id.v}).second)
            diagnose(DiagnosticLevel::Warning, "volume", "material " + material->label() +
                     " of a volume is not a MaterialX volume material; the default volume renders");
        if (material && material->volume && !desc.fields.empty()) {
            auto found = std::find_if(entry.applied.begin(), entry.applied.end(), [&](VolumeEntry::Applied const& a) {
                return a.shader == material->volume && a.unit == unit;
            });
            if (found == entry.applied.end()) {
                volume::MaterialFields fields;
                fields.domain = load(density ? *density : desc.fields.front());
                if (!fields.domain) return;
                bool readable = true;
                fields.find = [&](std::string const& name) -> std::shared_ptr<const volume::Grid> {
                    for (VolumeFieldDesc const& field : desc.fields)
                        if (field.name == name) {
                            auto grid = load(field);
                            readable = readable && grid;
                            return grid;
                        }
                    return nullptr;
                };
                volume::MaterialVolumes applied = volume::ApplyMaterial(*material->volume, fields, unit);
                if (!readable) return;
                for (std::string const& note : applied.notes)
                    diagnose(DiagnosticLevel::Warning, "volume", "volume material " + material->label() + ": " + note);
                entry.applied.push_back({material->volume, unit, std::move(applied)});
                found = std::prev(entry.applied.end());
            }
            found->used = true;
            if (found->volumes.supported) {
                for (volume::Placed placed : found->volumes.placed) {
                    placed.worldToIndex = volume::WorldToIndex(*placed.grid, instance.world());
                    set->volumes.push_back(std::move(placed));
                }
                return;
            }
        }
        if (!density) {
            if (failed.insert({handle, ""}).second)
                diagnose(DiagnosticLevel::Error, "volume", "a volume has no density field; it is not rendered");
            return;
        }
        const std::shared_ptr<const volume::Grid> grid = load(*density);
        if (!grid || grid->activeVoxels == 0) return;
        set->volumes.push_back(volume::PlaceDefault(
            grid, instance.world(), {desc.extinction[0], desc.extinction[1], desc.extinction[2]},
            {desc.albedo[0], desc.albedo[1], desc.albedo[2]}, desc.anisotropy, unit));
    });
    volumes.forEach([](uint64_t, VolumeEntry& entry) {
        std::erase_if(entry.applied, [](VolumeEntry::Applied const& applied) { return !applied.used; });
    });
    return set;
}

// Lights, and the light and shadow link categories: a category bit per
// distinct category of the lights (at most 32 of each kind), in light order.
std::shared_ptr<LightStorage> Scene::Impl::buildLights(color::ColorManagement const& colorManagement)
{
    auto storage = std::make_shared<LightStorage>();
    bool warnedCategories = false;
    auto bit = [&](revision::LinkCategories<std::string>& categories, std::string const& name) -> uint32_t {
        const uint32_t bit = categories.bit(name, !name.empty());
        if (categories.overflowed && !warnedCategories) {
            diagnose(DiagnosticLevel::Warning, "light", "more than 32 light or shadow link collections; further ones are ignored");
            warnedCategories = true;
        }
        return bit;
    };
    std::shared_ptr<const color::ColorManagement> textures = context->colorManagement();
    std::set<std::string> warnedSpaces;
    auto readSpace = ColorSpaceReader(colorManagement, warnedSpaces, "light",
        [this](char const* category, std::string const& message) {
            diagnose(DiagnosticLevel::Warning, category, message, false);
        });
    // Lights that name the same file (the instances of one light) share it.
    std::map<std::string, std::shared_ptr<const IesProfile>> profiles;
    std::map<std::pair<std::string, std::string>, std::shared_ptr<ImageTexture<Color3>>> images;
    lights.forEach([&](uint64_t handle, LightDesc& desc) {
        // A backdrop lights the scene alone.
        if (backdrop && !backdrop->lights.count(handle)) return;
        LightParameters params;
        params.shape = LightShape(int(desc.shape));
        params.color = desc.color;
        params.colorSpace = readSpace(desc.colorSpace, "a light colour");
        params.intensity = desc.intensity;
        params.exposure = desc.exposure;
        params.normalize = desc.normalize;
        params.radius = desc.radius;
        params.width = desc.width;
        params.height = desc.height;
        params.length = desc.length;
        params.angle = desc.angle;
        params.treatAsPoint = desc.treatAsPoint;
        params.cameraVisible = desc.cameraVisible;
        params.diffuse = desc.diffuse;
        params.specular = desc.specular;
        params.shaping.active = desc.shaping.active;
        params.shaping.focus = desc.shaping.focus;
        params.shaping.focusTint = desc.shaping.focusTint;
        params.shaping.focusTintColorSpace = readSpace(desc.shaping.focusTintColorSpace, "a light focus tint");
        params.shaping.coneAngle = desc.shaping.coneAngle;
        params.shaping.coneSoftness = desc.shaping.coneSoftness;
        params.shaping.iesAngleScale = desc.shaping.iesAngleScale;
        params.shaping.iesNormalize = desc.shaping.iesNormalize;
        if (desc.shaping.active && !desc.shaping.iesFile.empty()) {
            auto [profile, added] = profiles.try_emplace(desc.shaping.iesFile);
            const auto file = Utf8Path(desc.shaping.iesFile);
            if (added && std::filesystem::exists(file)) profile->second = LoadIesProfile(file);
            else if (added) WarnUnresolvedIesProfile(desc.shaping.iesFile);
            params.shaping.ies = profile->second;
        }
        SceneLight light = MakeSceneLight(params, Flat(Nearest(desc.transform)), colorManagement);
        light.lightLinkBit = bit(storage->lightCategories, desc.lightLinkCategory);
        light.shadowLinkBit = bit(storage->shadowCategories, desc.shadowLinkCategory);
        if (desc.shape == LightDesc::Shape::Rect && !desc.texture.empty()) {
            auto& image = images[{desc.texture, desc.textureColorSpace}];
            if (!image) image = std::make_shared<ImageTexture<Color3>>(Utf8Path(desc.texture), desc.textureColorSpace, textures);
            light.texture = image;
        }
        storage->lights.push_back(std::move(light));
        storage->motion.push_back(motion::Animated(desc.transform) ? Sorted(desc.transform) : Sampled<Matrix4d>{});
        storage->placed.push_back(Nearest(desc.transform));
    });
    return storage;
}

// A scene with deforming meshes rebuilds the BVH over its meshes that are not
// instanced at every time.
static bool Deforming(PlacedTable const& placed)
{
    for (int id = 0; id < placed.size(); ++id)
        if (auto const& shape = placed[id].shape; shape && shape->conversion) return true;
    return false;
}

std::optional<detail::PlacementInfo> Revision::placement(int id) const
{
    if (id < 0 || id >= placed.size()) return std::nullopt;
    const PlacedTable::Placed at = placed[id];
    scene_detail::InstanceRecord const& record = instances.bySlot.at(int(at.instance));
    if (!record.visible()) return std::nullopt;
    detail::PlacementInfo info;
    info.instance = InstanceId{instances.handle(at.instance)};
    info.primId = record.primId;
    info.instanceId = record.instanceId;
    info.userData = record.userData;
    if (at.shape) {
        info.coarseFaces = &at.shape->coarseFaces;
        info.triangleList = at.shape->verbatim;
    }
    return info;
}

// The Embree geometry of a converted shape, and its prototype scene when it
// is instanced.
static void BuildEmbree(ShapeStorage& shape, RTCDevice device, BvhQuality quality)
{
    Mesh* mesh = shape.mesh.get();
    mesh->bvhQuality = quality;
    if (!shape.instanced) {
        mesh->createEmbreeGeometry(device);
    } else {
        shape.scene = rtcNewScene(device);
        SetSceneBvhQuality(shape.scene, quality);
        mesh->setupEmbree(device, shape.scene);
        rtcCommitScene(shape.scene);
    }
    shape.embree = true;
}

// Places revision.placed[id] (visible) with its maps: an instance as Embree
// geometry `id` of the revision's top-level scene; placeWorldMeshes attaches
// the others.
void Scene::Impl::attach(Revision& revision, unsigned id, RTCDevice device)
{
    const PlacedTable::Placed placed = revision.placed[int(id)];
    const Matrix4d world = instances.records().world(placed.instance);
    SceneManager& manager = *revision.manager;
    RTCScene top = revision.top->scene;
    const int key = int(id);
    if (placed.shape) {
        ShapeStorage& shape = *placed.shape;
        Mesh* mesh = shape.mesh.get();
        if (!shape.embree)
            BuildEmbree(shape, device, ResolveBvhQuality(options.bvhQuality, false, bool(shape.conversion)));
        manager.place(key, mesh, shape.instanced);
        if (!shape.instanced) {
            if (!(world == Matrix4d())) manager.setFlattenedObject(key, PlacementTransformOf(world, false));
        } else {
            AttachInstance(device, top, shape.scene, world, id);
            manager.setPlacementTransform(key, PlacementTransformOf(world, true));
        }
        manager.bind(key, BindingOf(&shape, placed.materials));
    } else {
        SphereStorage& spheres = *placed.spheres;
        AttachInstance(device, top, spheres.scene, world, id);
        manager.place(key, spheres.geometry.get(), true);
        // Reflection changes the UV frame's handedness, not sphere winding.
        manager.setPlacementTransform(key, PlacementTransformOf(world, false));
        manager.bind(key, BindingOf(nullptr, placed.materials));
    }
    manager.setInstancePrimvars(key, placed.primvars);
    manager.setBackdrop(key, backdrop && instances.records().handle(placed.instance) == backdrop->instance);
}

// A new revision placing what `from` places, with its maps. Its top level
// shares `from`'s Embree geometry, instances included: updates in place
// replace the instances they move instead of modifying them.
std::shared_ptr<Revision> Scene::Impl::copyRevision(Revision const& from, RTCDevice& device, BvhQuality quality)
{
    auto copy = std::make_shared<Revision>();
    copy->manager = std::make_unique<SceneManager>(device, from.manager->colorManagement);
    SceneManager& manager = *copy->manager;
    SceneManager const& previous = *from.manager;
    manager.setBvhQuality(quality);
    copy->top = std::make_shared<TopLevel>();
    copy->top->scene = manager.scene;
    for (int id = 0; id < from.placed.size(); ++id)
        if (from.instances.visible(from.placed[id].instance) && previous.instanced(id))
            rtcAttachGeometryByID(manager.scene, rtcGetGeometry(from.top->scene, unsigned(id)), unsigned(id));
    for (auto const& [id, geometry] : from.top->meshes) rtcAttachGeometryByID(manager.scene, geometry, id);
    copy->top->meshes = from.top->meshes;
    copy->top->apart = from.top->apart;
    manager.meshScene = previous.meshScene;
    manager.sharePlacements(previous);
    copy->placed = from.placed;
    copy->instances = from.instances;
    return copy;
}

uint64_t Scene::Impl::NewState()
{
    static std::atomic<uint64_t> states{0};
    return ++states;
}

// Removes placement `id` (attached) from the revision and its top-level
// scene; placeWorldMeshes replaces a MeshLevel that holds it.
void Scene::Impl::detach(Revision& revision, unsigned id)
{
    SceneManager& manager = *revision.manager;
    TopLevel& top = *revision.top;
    auto const mesh = std::lower_bound(top.meshes.begin(), top.meshes.end(), id,
                                       [](auto const& entry, unsigned other) { return entry.first < other; });
    const bool holdsMesh = mesh != top.meshes.end() && mesh->first == id;
    if (holdsMesh) mesh->second = nullptr;
    if (holdsMesh || manager.instanced(int(id))) rtcDetachGeometry(top.scene, id);
    manager.removePlacement(int(id));
}

// Attaches the meshes the revision places in world space: to its top-level
// scene, or beside instances to a scene of their own, the one it or the
// committed revision has when that holds the same meshes.
void Scene::Impl::placeWorldMeshes(Revision& revision, RTCDevice device)
{
    WorldMeshes meshes;
    bool instanced = false;
    for (int id = 0; id < revision.placed.size(); ++id) {
        const PlacedTable::Placed placed = revision.placed[id];
        if (!instances.records().visible(placed.instance)) continue;
        if (placed.shape && !placed.shape->instanced) meshes.push_back({unsigned(id), placed.shape->mesh->geom});
        else instanced = true;
    }
    TopLevel& top = *revision.top;
    if (!instanced || meshes.empty()) {
        top.apart.reset();
    } else {
        if (!top.apart || top.apart->meshes != meshes) {
            if (committed && committed->top->apart && committed->top->apart->meshes == meshes) {
                top.apart = committed->top->apart;
            } else {
                auto level = std::make_shared<MeshLevel>();
                level->scene = rtcNewScene(device);
                SetSceneBvhQuality(level->scene, revision.manager->bvhQuality);
                for (auto const& [id, geometry] : meshes) rtcAttachGeometryByID(level->scene, geometry, id);
                CommitLargeScene(level->scene);
                level->meshes = std::move(meshes);
                top.apart = std::move(level);
                ++meshLevelBuilds;
            }
        }
        meshes.clear();
    }
    if (top.meshes != meshes) {
        for (auto const& [id, geometry] : top.meshes)
            if (geometry) rtcDetachGeometry(top.scene, id);
        for (auto const& [id, geometry] : meshes) rtcAttachGeometryByID(top.scene, geometry, id);
        top.meshes = std::move(meshes);
    }
    revision.manager->meshScene = top.apart ? top.apart->scene : nullptr;
}

namespace {

// What shape conversions report to their commit.
struct ConversionCounters {
    std::atomic<bool> controlHulls{false};
    std::atomic<size_t> displacedSlots{0}, displacedTriangles{0};
};

// One shape's conversion into `storage` (its mesh, coarse faces and triangle slots), as the
// commit plans it: a triangle list taken as given (with displacing slot materials), a
// refined or displaced surface, or the polygon conversion. Throws on a failed conversion.
void ConvertShape(MeshDesc const& desc, bool verbatim, std::vector<std::shared_ptr<Material>> const& slotMaterials,
                  std::vector<int> const& counts, int level, bool flatten, Matrix4d const& world,
                  bool tangentFree, mesh::SubdivisionSettings const& subdivision, ShapeStorage& storage,
                  ConversionCounters& counters)
{
    if (verbatim) {
        storage.mesh = TriangleMesh(desc);
        if (!slotMaterials.empty()) {
            const size_t triangles = storage.mesh->indices.size() / 3;
            storage.triangleSlots.assign(triangles, 0);
            BufferView const& slots = desc.faceMaterialSlots;
            for (size_t t = 0; t < triangles && t < slots.count; ++t) storage.triangleSlots[t] = IntAt(slots, t);
            std::vector<Material*> slotPointers;
            for (auto const& material : slotMaterials) slotPointers.push_back(material.get());
            size_t slotsDisplaced = 0;
            counters.displacedTriangles += DisplaceTriangleSlots(*storage.mesh, storage.triangleSlots, slotPointers,
                                                                 subdivision, &slotsDisplaced);
            counters.displacedSlots += slotsDisplaced;
        }
        if (storage.mesh->indices.empty()) storage.mesh.reset();
        return;
    }
    mesh::MeshSource source = SourceOf(desc, counts);
    // A deforming surface keeps its refinement for its steps.
    source.deforms = storage.conversion.has_value();
    const std::string_view scheme = mesh::RefinementScheme(source.subdivisionScheme, !slotMaterials.empty());
    if (level > 0 || !slotMaterials.empty()) {
        const mesh::Displacers displacers = SlotDisplacers(desc, source.faceVertexCounts.size(), slotMaterials);
        mesh::MeshConversion conversion = mesh::ConvertMesh(source, subdivision, displacers, level, tangentFree);
        if (storage.conversion) storage.conversion->reevaluation = conversion.info.reevaluation;
        storage.coarseFaces = conversion.info.coarseFaces;
        storage.mesh = std::move(conversion.mesh);
        if (conversion.info.subdivisionControlHull) counters.controlHulls = true;
    } else {
        if (scheme != "none") counters.controlHulls = true;
        std::unique_ptr<Mesh, mesh::ConvertedMeshDeleter> converted(new Mesh());
        std::vector<int> coarse;
        if (mesh::BuildPolygonMesh(source, flatten ? world : Matrix4d(), *converted, coarse,
                                    mesh::SharesTangents(subdivision, tangentFree), nullptr, !tangentFree)) {
            storage.coarseFaces = mesh::SharedFaceTable(std::move(coarse));
            storage.mesh = std::move(converted);
        }
    }
}

// Stands in for a material still compiling when shapes are planned ahead of it: it displaces
// nothing and reads the tangent frame unless its loader knows the compiled material will not
// (MaterialEntry::pendingTangentFree), so the shapes planned ahead get the commit's keys. Never shades.
class CompilingMaterial final : public Diffuse {
public:
    explicit CompilingMaterial(bool tangentFree) : Diffuse(nullptr), m_tangentFree(tangentFree) {}
    bool tangentIndependent() const override { return m_tangentFree; }

private:
    bool m_tangentFree;
};

} // namespace

// The next revision when the edits since the last commit only move instances
// (null: they need the whole plan), and the ids it `changed`. `report` runs
// before anything is written: it may throw to stop the commit.
std::shared_ptr<Revision> Scene::Impl::moveInstances(RTCDevice& device, std::vector<int>& changed,
                                                     CommitResult& result, std::function<void()> const& report)
{
    if (editedBesidesMoves || !committed || !changedImages.empty() || commitBarrier || committed->manager->hasMotion())
        return nullptr;
    std::vector<int> ids;
    for (uint64_t handle : movedInstances) {
        const size_t slot = size_t(handle & 0xffffffffu);
        const int id = slot < placementOfSlot.size() ? placementOfSlot[slot] : -1;
        const InstanceTable::Instance instance = instances.get(handle);
        if (id < 0 || !instance.motion().empty()) return nullptr;
        const PlacedTable::Placed placed = committed->placed[id];
        if (committed->instances.handle(placed.instance) != handle || !committed->instances.visible(placed.instance) ||
            !(placed.spheres || (placed.shape && placed.shape->instanced)))
            return nullptr;
        // A triangle list's only instance is placed in world space at the
        // identity, as another shape: the whole plan finds out.
        if (placed.shape && placed.shape->verbatim && instance.world() == Matrix4d() &&
            !meshes.get(instance.prototype().value(), "mesh").desc.instanced)
            return nullptr;
        ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    for (int id : ids) {
        const uint32_t slot = committed->placed[id].instance;
        if (!SameBits(committed->instances.world(slot), instances.records().world(slot))) changed.push_back(id);
    }

    // After another kind of edit the spare's differences are unknown: the
    // whole plan finds them.
    const bool reuseSpare = revision::Exclusive(spare) && revision::Exclusive(spare->top);
    if (reuseSpare && !spareBehind) return nullptr;
    report();
    std::shared_ptr<Revision> next;
    if (reuseSpare) {
        ids.insert(ids.end(), spareBehind->begin(), spareBehind->end());
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        next = std::move(spare);
        result.revisionReused = true;
    } else {
        next = copyRevision(*committed, device, ResolveBvhQuality(options.bvhQuality, false, false));
    }
    SceneManager& manager = *next->manager;
    for (int id : ids) {
        const PlacedTable::Placed placed = next->placed[id];
        const Matrix4d now = instances.records().world(placed.instance);
        if (SameBits(next->instances.world(placed.instance), now)) continue;
        rtcDetachGeometry(next->top->scene, unsigned(id));
        AttachInstance(device, next->top->scene, placed.shape ? placed.shape->scene : placed.spheres->scene, now,
                       unsigned(id));
        manager.setPlacementTransform(id, PlacementTransformOf(now, bool(placed.shape)));
        ++result.placementsUpdated;
    }
    next->instances = instances.records();
    SceneManager const& previous = *committed->manager;
    next->materials = committed->materials;
    next->materialHandles = committed->materialHandles;
    next->materialOutputs = committed->materialOutputs;
    next->environment = committed->environment;
    next->lights = committed->lights;
    next->defaultDome = committed->defaultDome;
    next->volumes = committed->volumes;
    manager.colorManagement = previous.colorManagement;
    manager.metersPerUnit = previous.metersPerUnit;
    manager.environment = previous.environment;
    manager.noEnvironment = previous.noEnvironment;
    manager.lights = previous.lights;
    manager.volumes = previous.volumes;
    manager.lightLinking = previous.lightLinking;
    manager.neutralBackdrop = previous.neutralBackdrop;
    manager.shadowCatchers = previous.shadowCatchers;
    auto still = std::make_shared<motion::Inputs>();
    still->timeCodesPerSecond = options.timeCodesPerSecond;
    manager.setMotion(std::move(still));
    manager.commitScene();
    return next;
}

// Makes `next` the committed revision. `changed`: these placements' transforms
// are all that differs (none: anything may).
void Scene::Impl::publish(std::shared_ptr<Revision> next, std::optional<std::vector<int>> changed, CommitResult& result)
{
    SceneManager& manager = *next->manager;
    std::shared_ptr<Revision> retired;
    {
        // Sessions render the committed revision (and set their render
        // settings on it) under the render lock: a progressive session
        // yields at its next pass boundary and takes this revision. The
        // replaced one becomes the spare bank.
        detail::RenderLock lock(renderMutex, renderWaiters);
        manager.state = NewState();
        manager.moves.reset();
        if (changed) {
            auto moves = std::make_shared<SceneManager::InstanceMoves>();
            moves->from = committed->manager->state;
            moves->placements = *changed;
            manager.moves = std::move(moves);
        }
        manager.max_depth = renderSettings.maxDepth;
        manager.rr_min_depth = renderSettings.rouletteDepth;
        manager.max_volume_depth = renderSettings.maxVolumeDepth;
        manager.environmentSampling = renderSettings.environmentSampling;
        manager.emissiveSphereNee = renderSettings.emissiveSphereNee;
        manager.separateDome = renderSettings.separateDome;
        manager.rouletteMode = renderSettings.rouletteMode;
        manager.sobolGroups = renderSettings.sobolGroups;
        manager.domeFolding = renderSettings.domeFolding;
        manager.mneeMode = renderSettings.mnee;
        manager.causticPassMode = renderSettings.causticPass;
        manager.setBackgroundView({renderSettings.outputAlpha, renderSettings.domeVisible, backdrop.has_value()});
        manager.textureFiltering = renderSettings.textureFiltering;
        manager.honorDoubleSided = renderSettings.honorDoubleSided;
        manager.textureStreaming = renderSettings.textureStreaming;
        manager.textureSizeLimit = renderSettings.textureSizeLimit;
        manager.gpuTextureBudgetMiB = renderSettings.gpuTextureBudgetMiB;
        manager.gpuTexturePrecision = renderSettings.gpuTexturePrecision;
        manager.gpuTextureFilter = renderSettings.gpuTextureFilter;
        retired = std::move(spare);
        spare = std::move(committed);
        committed = std::move(next);
        result.revision = ++this->revision;
    }
    retired.reset();
    spareBehind = std::move(changed);
    dirty = 0;
    movedInstances.clear();
    editedBesidesMoves = false;
}

CommitResult Scene::Impl::commit(ProgressCallback const& progress)
{
    const auto start = std::chrono::steady_clock::now();
    // Progress per phase (and material); a false return stops the commit.
    auto report = [&](const char* phase, size_t done, size_t total) {
        if (!progress) return;
        ProgressInfo info;
        info.phase = phase;
        info.done = done;
        info.total = total;
        info.fraction = total ? double(done) / double(total) : 0.0;
        info.elapsedSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (!progress(info)) Throw(ErrorCode::Cancelled, "the commit was cancelled");
    };
    // Diagnostics of deep code (IES profiles, materials) go to this scene's
    // renderer, whichever thread commits (the Python module commits on its own).
    prism::logging::Bind logBinding(&context->logger());
    auto colorManagement = context->colorManagement();
    RTCDevice& device = context->embreeDevice();
    CommitResult result;
    // The edits this commit publishes: all of them the first time; a new
    // working space reloads the lighting.
    uint32_t edits = dirty;
    if (!committed) edits = kAllKinds;
    else if (committed->manager->colorManagement != colorManagement) edits |= DirtyKind::Light | DirtyKind::Environment;
    auto counts = [&](Revision const& revision) {
        std::set<Mesh const*> meshes;
        result.instances = result.triangles = result.vertices = 0;
        for (int id = 0; id < revision.placed.size(); ++id) {
            const PlacedTable::Placed placed = revision.placed[id];
            if (!revision.instances.visible(placed.instance)) continue;
            ++result.instances;
            if (!placed.shape) continue;
            if (meshes.insert(placed.shape->mesh.get()).second) result.vertices += placed.shape->mesh->vertices.size();
            result.triangles += placed.shape->mesh->indices.size() / 3;
        }
        result.meshes = meshes.size();
        result.lights = revision.manager->lights.size();
    };
    if (committed && edits == 0) {
        checkStrict();
        // Nothing to publish: the committed revision stays.
        result.revision = revision;
        result.materials = size_t(0);
        materials.forEach([&](uint64_t, MaterialEntry&) { ++result.materials; });
        counts(*committed);
        result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        return result;
    }
    result.dirty = edits;
    diagnostics.clear();
    if (edits == uint32_t(DirtyKind::Placement)) {
        std::vector<int> changed;
        if (std::shared_ptr<Revision> next =
                moveInstances(device, changed, result, [&] { report("acceleration", 0, 0); })) {
            checkStrict();
            result.materials = next->materialHandles.size();
            counts(*next);
            result.meshesReused = result.meshes;
            publish(std::move(next), std::move(changed), result);
            result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            return result;
        }
    }

    checkLightingTextures(edits);

    // Loading timeline spans of the commit's phases (PRISM_LOAD_PROFILE).
    std::optional<prism::load_profile::Scope> phase;
    auto beginPhase = [&](std::string_view name) {
        phase.reset();
        if (prism::load_profile::Enabled()) phase.emplace(name);
    };

    // ── Mesh placements and the conversions they need ("shapes"): one per
    // mesh and displacing material(s), in the order of their first instance.
    // Hidden instances count: showing them only places them.
    struct Shape {
        uint64_t mesh = 0;
        MeshEntry const* entry = nullptr;
        bool verbatim = false;                 // a triangle list taken as given
        // Of a mesh with displacing slots; a polygon mesh's null where a slot does not displace.
        std::vector<std::shared_ptr<Material>> slotMaterials;
        bool flatten = false;                  // baked into world space (one placement)
        Matrix4d world;
        std::vector<int> counts;               // a triangle list's faces (polygon conversion)
        int level = 0;
        std::shared_ptr<ShapeStorage> storage;
        bool convert = false;                  // not in the pool: converted now
        bool tangentFree = true;               // every placement's materials are free of the tangent frame
        std::string error;
    };
    struct Placement {
        uint64_t instance = 0;
        size_t shape = 0;
        std::vector<std::shared_ptr<Material>> materials;
    };
    struct ShapePlan {
        std::vector<std::unique_ptr<Shape>> shapes;
        std::vector<Placement> placements;
        std::vector<ShapeKey> keys;  // per shape: its conversion's pool key
    };
    auto raw = [](std::vector<std::shared_ptr<Material>> const& list) {
        std::vector<Material*> result;
        for (auto const& material : list) result.push_back(material.get());
        return result;
    };
    mesh::SubdivisionSettings subdivision;
    subdivision.level = options.subdivisionLevel;
    subdivision.maxFaces = size_t(options.subdivisionMaxFaces);
    subdivision.budgetFaces = size_t(options.subdivisionBudgetFaces);
    subdivision.displacementLevel = options.displacementLevel;
    subdivision.displacementMaxFaces = size_t(options.displacementMaxFaces);
    subdivision.sharedTangents = mesh::ResolveSharedTangents(options.sharedTangents);
    subdivision.bvhQuality = ResolveBvhQuality(options.bvhQuality, false, false);

    // The shapes and placements with the materials `materialsOf` binds to the instances' material ids:
    // refinement levels within the scene's budget (`faceUse` collects the faces they came from), and
    // each shape's pool key.
    auto planShapes = [&](auto const& materialsOf, decltype(refinementFaces)* faceUse) {
        ShapePlan plan;
        auto& shapes = plan.shapes;
        auto& placements = plan.placements;
        std::map<uint64_t, size_t> instanceCounts;
        instances.forEach([&](uint64_t, InstanceTable::Instance const& instance) {
            const PrototypeId prototype = instance.prototype();
            if (prototype.kind() == PrototypeId::Kind::Mesh) ++instanceCounts[prototype.value()];
        });
        std::map<std::pair<uint64_t, std::vector<Material*>>, size_t> shapeIndex;
        instances.forEach([&](uint64_t handle, InstanceTable::Instance const& instance) {
            if (instance.prototype().kind() != PrototypeId::Kind::Mesh) return;
            const uint64_t meshHandle = instance.prototype().value();
            MeshEntry const& entry = meshes.get(meshHandle, "mesh (of an instance)");
            MeshDesc const& desc = entry.desc;
            Placement placement;
            placement.instance = handle;
            placement.materials = materialsOf(instance.materials());
            const bool verbatim = VerbatimTriangles(desc);
            std::vector<std::shared_ptr<Material>> slotMaterials = placement.materials;
            if (!verbatim && desc.faceMaterialSlots.empty()) slotMaterials.resize(1);
            bool displaces = false;
            for (auto& material : slotMaterials) {
                const bool moves = material && material->hasDisplacement();
                displaces |= moves;
                // As its faces bind it (BindingOf): a slot without a material takes slot 0's.
                if (!verbatim && !moves)
                    material = !material && placement.materials[0]->hasDisplacement() ? placement.materials[0] : nullptr;
            }
            if (!displaces) slotMaterials.clear();
            const bool single = instanceCounts[meshHandle] == 1 && !desc.instanced;
            auto key = std::make_pair(meshHandle, raw(slotMaterials));
            auto found = shapeIndex.find(key);
            if (found == shapeIndex.end() || single) {
                auto shape = std::make_unique<Shape>();
                shape->mesh = meshHandle;
                shape->entry = &entry;
                shape->verbatim = verbatim;
                shape->slotMaterials = slotMaterials;
                shape->flatten = single;
                shape->world = instance.world();
                if (!verbatim && desc.faceVertexCounts.empty())
                    shape->counts.assign(desc.faceVertexIndices.count / 3, 3);
                found = shapeIndex.insert_or_assign(key, shapes.size()).first;
                shapes.push_back(std::move(shape));
            }
            placement.shape = found->second;
            {
                // prism:geometry:sharedTangents auto: a shape serves every placement with its key, so all of
                // their materials must be free of the tangent frame.
                bool placementFree = true;
                for (auto const& material : placement.materials)
                    placementFree = placementFree && material && material->tangentIndependent();
                shapes[found->second]->tangentFree = shapes[found->second]->tangentFree && placementFree;
            }
            placements.push_back(std::move(placement));
        });

        // Refinement levels within the scene's budget.
        std::vector<std::vector<size_t>> faces(shapes.size());
        std::vector<bool> fixed(shapes.size(), false);
        for (size_t i = 0; i < shapes.size(); ++i) {
            Shape const& shape = *shapes[i];
            if (shape.verbatim) continue;
            std::vector<bool> displacing;
            for (auto const& material : shape.slotMaterials) displacing.push_back(bool(material));
            const auto cacheKey = std::make_tuple(shape.mesh, shape.entry->version, displacing);
            auto cached = refinementFaces.find(cacheKey);
            if (cached == refinementFaces.end()) {
                const mesh::MeshSource source = SourceOf(shape.entry->desc, shape.counts);
                const mesh::Displacers displacers =
                    SlotDisplacers(shape.entry->desc, source.faceVertexCounts.size(), shape.slotMaterials);
                cached = refinementFaces.emplace(cacheKey, mesh::RefinementFaces(source.faceVertexCounts,
                    source.subdivisionScheme, !displacers.empty(), subdivision, displacers.faces)).first;
            }
            faces[i] = cached->second;
            if (faceUse) faceUse->emplace(cacheKey, cached->second);
        }
        const std::vector<int> levels =
            mesh::BudgetSubdivisionLevels(faces, fixed, subdivision.budgetFaces, nullptr, nullptr);
        for (size_t i = 0; i < shapes.size(); ++i) {
            Shape& shape = *shapes[i];
            ShapeKey key;
            key.mesh = shape.mesh;
            key.version = shape.entry->version;
            key.tangentFree = shape.tangentFree;
            for (auto const& material : shape.slotMaterials) key.slotMaterials.push_back(material.get());
            if (shape.verbatim) {
                key.instanced = !shape.flatten || !(shape.world == Matrix4d());
            } else {
                shape.level = levels[i];
                if (shape.entry->desc.subdivision.level >= 0)
                    shape.level = std::min(shape.level, shape.entry->desc.subdivision.level);
                key.level = shape.level;
                key.instanced = shape.level > 0 || !shape.slotMaterials.empty() || !shape.flatten;
                if (!key.instanced) {
                    key.baked = true;
                    key.world = Bits(shape.world);
                }
            }
            plan.keys.push_back(std::move(key));
        }
        return plan;
    };

    // Shape conversions ahead: beside the materials' compiles, the shapes are planned by the materials
    // known before they compile (CompilingMaterial stands in for the others) and converted with their
    // Embree geometry. The commit takes a conversion whose pool
    // key it then plans (same key, same conversion) and drops the others.
    struct AheadShape {
        Shape const* shape = nullptr;
        std::shared_ptr<ShapeStorage> storage;
        ConversionCounters counters;
        std::string error;
        bool taken = false;
    };
    struct Ahead {
        std::optional<ShapePlan> plan;
        std::deque<AheadShape> shapes;
        std::map<ShapeKey, AheadShape*> byKey;
        // Last: destroyed first, it waits for its tasks (a cancelled commit unwinds past the wait).
        tbb::task_group group;
    } ahead;
    // Volumes are no geometry of the acceleration structure (volume boxes are clipped by the integrator).
    const bool lightingOnly =
        committed && (edits & ~(DirtyKind::Light | DirtyKind::Environment | DirtyKind::Volume)) == 0;
    auto convertAhead = [&] {
        if (ahead.plan) return;
        try {
            auto compiling = std::make_shared<CompilingMaterial>(false);
            auto compilingFree = std::make_shared<CompilingMaterial>(true);
            // The grey of geometry without a material, as the commit makes it (a Diffuse).
            auto defaultGrey = std::make_shared<Diffuse>(nullptr);
            auto guess = [&](std::vector<MaterialId> const& ids) {
                std::vector<std::shared_ptr<Material>> resolved;
                for (MaterialId id : ids) {
                    if (!id) {
                        resolved.push_back(nullptr);
                        continue;
                    }
                    auto const& entry = materials.get(id.v, "material");
                    if (entry.compiled) resolved.push_back(entry.compiled);
                    else resolved.push_back(entry.pendingTangentFree ? compilingFree : compiling);
                }
                if (resolved.empty()) resolved.push_back(nullptr);
                if (!resolved[0]) resolved[0] = grey ? grey : defaultGrey;
                return resolved;
            };
            ahead.plan = planShapes(guess, nullptr);
        } catch (std::exception const&) {
            // The commit's own planning reports it.
            ahead.plan.reset();
            return;
        }
        // The tasks run on TBB threads, and the progress model and logger are
        // bound per thread: carry the committing thread's over.
        prism::Progress* const progressModel = prism::Progress::Current();
        Logger const* const logger = &prism::logging::Current();
        for (size_t i = 0; i < ahead.plan->shapes.size(); ++i) {
            Shape const& shape = *ahead.plan->shapes[i];
            ShapeKey const& key = ahead.plan->keys[i];
            // Displacement evaluates materials, and deforming meshes keep their conversion's inputs: both
            // convert with the commit.
            if (!shape.slotMaterials.empty() || Deforms(shape.entry->desc)) continue;
            if (auto pooled = shapePool.find(key); pooled != shapePool.end() && !pooled->second.expired()) continue;
            if (ahead.byKey.count(key)) continue;
            AheadShape& item = ahead.shapes.emplace_back();
            item.shape = &shape;
            item.storage = std::make_shared<ShapeStorage>();
            item.storage->verbatim = shape.verbatim;
            item.storage->instanced = key.instanced;
            item.storage->faceSlots = shape.entry->desc.faceMaterialSlots;
            ahead.byKey.emplace(key, &item);
            if (shape.verbatim) {
                // A triangle list converts the same whatever its materials read.
                ShapeKey other = key;
                other.tangentFree = !key.tangentFree;
                ahead.byKey.emplace(std::move(other), &item);
            }
            ahead.group.run([&item, &subdivision, &device, progressModel, logger] {
                prism::progress::Bind progressBinding(progressModel);
                prism::logging::Bind logBinding(logger);
                Shape const& shape = *item.shape;
                ShapeStorage& storage = *item.storage;
                try {
                    ConvertShape(shape.entry->desc, shape.verbatim, {}, shape.counts, shape.level,
                                 shape.flatten, shape.world, shape.tangentFree, subdivision, storage, item.counters);
                } catch (std::exception const& error) {
                    item.error = error.what();
                    return;
                }
                if (storage.mesh) BuildEmbree(storage, device, subdivision.bvhQuality);
            });
        }
    };

    // ── Materials: compiled once per description (load time only).
    beginPhase("scene.commit.materials");
    if (commitBarrier) {
        // A loader finishing its materials: the shapes convert meanwhile.
        if (!lightingOnly) convertAhead();
        auto barrier = std::move(commitBarrier);
        commitBarrier = nullptr;
        barrier();
    }
    std::vector<MaterialEntry*> entries;
    std::vector<uint64_t> entryHandles;
    materials.forEach([&](uint64_t handle, MaterialEntry& entry) {
        if (entry.pending)
            Throw(ErrorCode::InvalidArgument, "the material '" + entry.label() + "' was left pending by its loader");
        entries.push_back(&entry);
        entryHandles.push_back(handle);
    });
    // The materials that name an image edited since the last commit compile again.
    if (!changedImages.empty()) {
        for (MaterialEntry* entry : entries)
            if (entry->compiled && !entry->prebuilt && mentionsImage(*entry, changedImages)) {
                entry->compiled.reset();
                entry->problems.clear();
                entry->inspected = false;
            }
        changedImages.clear();
    }
    const size_t materialCount = entries.size();
    size_t materialsDone = 0;
    bool outputsChanged = false;  // some material's outputs were reported this commit
    report("materials", 0, materialCount);
    {
        // MaterialX materials compile in parallel (compileAll); the rest,
        // and every result, in the materials' order.
        std::vector<MaterialEntry*> pending;
        std::vector<CompileJob> jobs;
        for (MaterialEntry* entry : entries) {
            if (entry->compiled) {
                // A loader's material: its outputs once, as a compile's.
                if (entry->prebuilt && !entry->outputsReported) {
                    reportOutputs(*entry);
                    outputsChanged = true;
                }
                report("materials", ++materialsDone, materialCount);
                continue;
            }
            CompileJob job;
            if (auto material = prepareCompile(*entry, job)) {
                entry->compiled = std::move(material);
                reportOutputs(*entry);
                ++result.materialsCompiled;
                report("materials", ++materialsDone, materialCount);
                continue;
            }
            pending.push_back(entry);
            jobs.push_back(std::move(job));
        }
        // Materials compile here (no loader compiled them while reading the
        // scene): the renderer's devices learn the scene's lights,
        // environments and spheres first (a GPU device predicts its raygen
        // shader variant from them while the materials compile).
        if (!jobs.empty())
            if (auto const& signal = context->varyingEmitters()) {
                SceneOutlook outlook;
                lights.forEach([&](uint64_t, LightDesc& light) { AddLightOutlook(outlook, light); });
                environments.forEach(
                    [&](uint64_t, EnvironmentDesc& environment) { AddEnvironmentOutlook(outlook, environment); });
                spheres.forEach([&](uint64_t, SpheresEntry&) { outlook.spheres = true; });
                curves.forEach([&](uint64_t, CurvesEntry&) { outlook.curves = true; });
                volumes.forEach([&](uint64_t, VolumeEntry&) { outlook.volumes = true; });
                bool singleSided = false;
                meshes.forEach([&](uint64_t, MeshEntry& mesh) {
                    singleSided = singleSided || !mesh.desc.doubleSided || mesh.desc.singleSidedFaces.count > 0;
                });
                outlook.doubleSidedOnly = !singleSided;
                outlook.neutralBackdrop = backdrop && backdrop->neutral;
                outlook.shadowCatchers = !backdrop && instances.shadowCatchers() > 0;
                signal->NoteScene(outlook);
            }
        if (!jobs.empty() && !lightingOnly) convertAhead();
        const size_t before = materialsDone;
        compileAll(jobs, [&](size_t finished) { report("materials", before + finished, materialCount); });
        for (size_t i = 0; i < jobs.size(); ++i) {
            const bool compiledOk = bool(jobs[i].material);
            pending[i]->compiled = finishCompile(jobs[i]);
            pending[i]->volume = std::move(jobs[i].volume);
            if (!compiledOk)
                pending[i]->problems.push_back({jobs[i].label, "", "failed to load (" +
                    (jobs[i].failure.empty() ? std::string("unknown error") : jobs[i].failure) + ")"});
            reportOutputs(*pending[i]);
            ++result.materialsCompiled;
            outputsChanged = true;
        }
    }
    // Scene-level outputs whose source no material has: their AOVs are 0.
    if (outputsChanged)
        for (MaterialOutputDesc const& output : options.materialOutputs) {
            bool declared = false;
            for (MaterialEntry* entry : entries)
                if (MaterialOutputs const* outputs = entry->declared())
                    for (MaterialOutputInfo const& info : outputs->infos()) declared |= info.name == output.name;
            if (!declared)
                diagnose(DiagnosticLevel::Warning, "material",
                         "no material of the scene has the source '" +
                             (output.source.empty() ? output.name : output.source) + "' of the material output '" +
                             output.name + "' (its AOV is 0)");
        }
    // Replaced and removed images are not needed once their materials compiled.
    if (images) images->collect();
    inspectMaterials(entries);
    checkStrict();
    if (std::any_of(entries.begin(), entries.end(), [](MaterialEntry* entry) { return bool(entry->volume); }))
        instances.forEach([&](uint64_t, InstanceTable::Instance const& instance) {
            if (instance.prototype().kind() == PrototypeId::Kind::Volume) return;
            for (MaterialId id : instance.materials()) {
                if (!id) continue;
                MaterialEntry& entry = materials.get(id.v, "material");
                if (!entry.volume || std::exchange(entry.surfaceWarned, true)) continue;
                diagnose(DiagnosticLevel::Warning, "material", "volume material " + entry.label() +
                         " is bound to a surface, which renders with the default grey material");
            }
        });
    std::vector<std::shared_ptr<Material>> used;
    used.reserve(entries.size());
    detail::SceneAccess::MaterialOutputTable usedOutputs;
    for (MaterialEntry* entry : entries) {
        used.push_back(entry->compiled);
        if (auto outputs = entry->sharedOutputs()) usedOutputs.emplace_back(entry->compiled.get(), std::move(outputs));
    }
    result.materials = used.size();
    // Geometry without a material: the delegate's fallback grey (one for
    // the scene's lifetime, so revisions agree on it).
    bool greyUsed = false;
    auto defaultMaterial = [&]() -> std::shared_ptr<Material> const& {
        if (!grey) {
            MaterialEntry fallback;
            fallback.desc.kind = MaterialDesc::Kind::Diffuse;
            fallback.desc.color = Color3(0.5f);
            grey = compile(fallback);
        }
        greyUsed = true;
        return grey;
    };
    auto resolve = [&](std::vector<MaterialId> const& ids) {
        std::vector<std::shared_ptr<Material>> resolved;
        for (MaterialId id : ids) resolved.push_back(id ? materials.get(id.v, "material").compiled : nullptr);
        if (resolved.empty()) resolved.push_back(nullptr);
        if (!resolved[0]) resolved[0] = defaultMaterial();
        return resolved;
    };
    auto instancePrimvars = [&](InstanceTable::Instance const& instance) -> std::shared_ptr<const InstancePrimvars> {
        if (instance.primvars().empty()) return nullptr;
        auto values = std::make_shared<InstancePrimvars>();
        for (auto const& primvar : instance.primvars()) {
            InstancePrimvars::Value value;
            value.name = primvar.name;
            value.components = int(primvar.data.components);
            for (int c = 0; c < value.components; ++c)
                value.value[size_t(c)] = primvar.data.type == DataType::Int32
                    ? float(static_cast<int32_t const*>(primvar.data.data)[c])
                    : primvar.data.type == DataType::UInt32 ? float(static_cast<uint32_t const*>(primvar.data.data)[c])
                    : FloatAt(primvar.data, size_t(c));
            values->values.push_back(std::move(value));
        }
        return values;
    };
    // A mesh placement's values: the instance's, then its mesh's constant
    // display primvars where the instance has none of that name. Placements
    // without values of their own share their mesh's.
    std::unordered_map<uint64_t, std::shared_ptr<const InstancePrimvars>> meshDisplayPrimvars;
    auto meshPlacementPrimvars = [&](InstanceTable::Instance const& instance, Shape const& shape)
        -> std::shared_ptr<const InstancePrimvars> {
        std::shared_ptr<const InstancePrimvars> own = instancePrimvars(instance);
        auto [found, added] = meshDisplayPrimvars.try_emplace(shape.mesh);
        if (added && shape.entry) found->second = ConstantDisplayPrimvars(shape.entry->desc);
        std::shared_ptr<const InstancePrimvars> const& display = found->second;
        if (!display) return own;
        if (!own) return display;
        auto merged = std::make_shared<InstancePrimvars>(*own);
        for (auto const& value : display->values)
            if (std::none_of(own->values.begin(), own->values.end(),
                             [&](auto const& v) { return v.name == value.name; }))
                merged->values.push_back(value);
        return merged;
    };

    // Lighting edits alone keep the placements and the acceleration
    // structure of the committed revision.
    beginPhase("scene.commit.geometry");
    if (!ahead.shapes.empty()) {
        prism::load_profile::Scope wait("scene.commit.shapes_ahead.wait");
        ahead.group.wait();
    }
    PlacedTable placed;
    decltype(refinementFaces) facesUsed;
    if (lightingOnly) {
        report("geometry", 0, 0);
        placed = committed->placed;
    } else {
        ShapePlan plan = planShapes(resolve, &facesUsed);
        auto& shapes = plan.shapes;
        auto& placements = plan.placements;
        report("geometry", 0, shapes.size());
        // Each shape's conversion: from the pool, converted ahead, or converted now: meshes that refine
        // or displace by the shared conversion (as prototypes), the others by the polygon conversion.
        ConversionCounters counters;
        std::vector<Shape*> pending;
        size_t convertedAhead = 0;
        for (size_t i = 0; i < shapes.size(); ++i) {
            Shape& shape = *shapes[i];
            ShapeKey const& key = plan.keys[i];
            auto found = shapePool.find(key);
            if (found != shapePool.end()) shape.storage = found->second.lock();
            if (shape.storage) {
                ++result.meshesReused;
                continue;
            }
            if (auto converted = ahead.byKey.find(key); converted != ahead.byKey.end()) {
                AheadShape& item = *converted->second;
                if (!item.taken && item.error.empty()) {
                    item.taken = true;
                    if (item.counters.controlHulls) counters.controlHulls = true;
                    shape.storage = item.storage;
                    shapePool[key] = shape.storage;
                    ++convertedAhead;
                    continue;
                }
            }
            shape.storage = std::make_shared<ShapeStorage>();
            shape.storage->verbatim = shape.verbatim;
            shape.storage->instanced = key.instanced;
            shape.storage->faceSlots = shape.entry->desc.faceMaterialSlots;
            shape.storage->keyMaterials = shape.slotMaterials;
            shapePool[key] = shape.storage;
            shape.convert = true;
            // A deforming mesh keeps what it was converted from (a triangle
            // list whose slots displace renders static).
            if (Deforms(shape.entry->desc) && !(shape.verbatim && !shape.slotMaterials.empty())) {
                ShapeStorage::Conversion conversion;
                conversion.desc = shape.entry->desc;
                conversion.desc.points = Sorted(conversion.desc.points);
                conversion.desc.normalSamples = Sorted(conversion.desc.normalSamples);
                conversion.counts = shape.counts;
                conversion.slotMaterials = shape.slotMaterials;
                conversion.level = shape.level;
                conversion.flatten = !key.instanced;
                conversion.world = shape.world;
                conversion.subdivision = subdivision;
                conversion.tangentFree = shape.tangentFree;
                shape.storage->conversion = std::move(conversion);
            }
            pending.push_back(&shape);
        }
        // The conversions ahead the plan did not take: released before the shapes convert again,
        // so the two never hold their meshes and Embree geometry at the same time.
        for (AheadShape& item : ahead.shapes)
            if (!item.taken) item.storage.reset();
        // The tasks run on TBB threads, and the progress model and logger are
        // bound per thread: carry the committing thread's over.
        tbb::parallel_for(size_t(0), pending.size(), [&, progressModel = prism::Progress::Current(),
                                                      logger = &prism::logging::Current()](size_t i) {
            prism::progress::Bind progressBinding(progressModel);
            prism::logging::Bind logBinding(logger);
            Shape& shape = *pending[i];
            try {
                ConvertShape(shape.entry->desc, shape.verbatim, shape.slotMaterials, shape.counts, shape.level,
                             shape.flatten, shape.world, shape.tangentFree, subdivision, *shape.storage, counters);
            } catch (std::exception const& error) {
                shape.error = error.what();
            }
        });
        for (Shape* shape : pending) {
            if (shape->error.empty()) continue;
            // A failed conversion is not a pool entry.
            for (Shape* other : pending) other->storage.reset();
            Throw(ErrorCode::InvalidArgument, MeshLabel(shape->entry->desc, shape->mesh) + ": " + shape->error);
        }
        result.meshesConverted = pending.size() + convertedAhead;
        // The faces the conversions left out, per mesh. Printed once per description; a diagnostic of
        // every commit that plans the shapes.
        struct PolygonMesh {
            MeshEntry* entry = nullptr;
            Shape const* shape = nullptr;
            bool rendered = false;
            bool counted = false;
        };
        std::vector<PolygonMesh> polygonMeshes;
        std::unordered_map<uint64_t, size_t> polygonMeshOf;
        for (auto const& shape : shapes) {
            if (shape->verbatim) continue;
            auto const [found, added] = polygonMeshOf.try_emplace(shape->mesh, polygonMeshes.size());
            if (added) polygonMeshes.push_back({&meshes.get(shape->mesh, "mesh"), shape.get()});
            polygonMeshes[found->second].rendered |= bool(shape->storage->mesh);
        }
        tbb::parallel_for(size_t(0), polygonMeshes.size(), [&](size_t i) {
            PolygonMesh& polygons = polygonMeshes[i];
            if (polygons.entry->facesChecked == polygons.entry->version) return;
            const mesh::MeshSource source = SourceOf(polygons.entry->desc, polygons.shape->counts);
            polygons.entry->malformedFaces = mesh::MalformedFaceCount(
                source.faceVertexCounts, source.faceVertexIndices, source.holeIndices, source.points.size);
            polygons.entry->facesChecked = polygons.entry->version;
            polygons.counted = true;
        });
        for (PolygonMesh const& polygons : polygonMeshes) {
            if (!polygons.entry->malformedFaces) continue;
            // Worded as mesh::MalformedFacesWarning.
            std::string message = MeshLabel(polygons.entry->desc, polygons.shape->mesh) + " skipped " +
                                  std::to_string(polygons.entry->malformedFaces) + " malformed faces";
            if (!polygons.rendered) message += "; it has no other faces and is not rendered";
            diagnose(polygons.rendered ? DiagnosticLevel::Warning : DiagnosticLevel::Error, "geometry",
                     std::move(message), polygons.counted);
        }
        if (!ahead.shapes.empty())
            prism::load_profile::Mark("scene.commit.shapes_ahead",
                                      "converted=" + std::to_string(ahead.shapes.size()) +
                                          " taken=" + std::to_string(convertedAhead) +
                                          " converted_now=" + std::to_string(pending.size()));
        for (Shape* shape : pending)
            if (shape->storage->conversion)
                shape->storage->deformer = MeshDeformer(*shape->storage, options.timeCodesPerSecond);
        if (counters.controlHulls)
            diagnose(DiagnosticLevel::Warning, "geometry", "some subdivision surfaces are rendered as control hulls "
                     "(subdivision level 0, over the maximum faces, or the refinement budget)");
        if (counters.displacedSlots) {
            diagnose(DiagnosticLevel::Info, "geometry", "displaced the faces of " +
                     std::to_string(counters.displacedSlots.load()) + " material(s) into " +
                     std::to_string(counters.displacedTriangles.load()) + " triangles", false);
            std::cout << "PrismRT: " << diagnostics.back().message << '\n';
        }

        // ── Placements by geometry id: meshes in instance order, then
        // spheres (a prototype per spheres description, placed by Embree
        // instances: affine instances keep nonuniformly scaled spheres
        // analytic).
        for (Placement const& placement : placements) {
            Shape& shape = *shapes[placement.shape];
            if (!shape.storage->mesh) continue;
            placed.set(placed.size(), {uint32_t(placement.instance), shape.storage, nullptr, raw(placement.materials),
                                       meshPlacementPrimvars(instances.get(placement.instance), shape)});
        }
        instances.forEach([&](uint64_t handle, InstanceTable::Instance const& instance) {
            if (instance.prototype().kind() != PrototypeId::Kind::Spheres) return;
            const uint64_t spheresHandle = instance.prototype().value();
            SpheresEntry const& entry = spheres.get(spheresHandle, "spheres (of an instance)");
            SpheresDesc const& desc = entry.desc;
            const auto key = std::make_pair(spheresHandle, entry.version);
            std::shared_ptr<SphereStorage> prototype;
            if (auto found = spherePool.find(key); found != spherePool.end()) prototype = found->second.lock();
            if (!prototype) {
                prototype = std::make_shared<SphereStorage>();
                BufferView const& centers = Nearest(desc.centers);
                auto const* c = static_cast<float const*>(centers.data);
                auto const* r = static_cast<float const*>(desc.radii.data);
                if (centers.count == 1) {
                    prototype->geometry.reset(new Sphere(Float3(c[0], c[1], c[2]), r[0], nullptr));
                } else {
                    auto* batch = new BatchedSpheres();
                    for (size_t i = 0; i < centers.count; ++i)
                        batch->entries.push_back({Float3(c[3 * i], c[3 * i + 1], c[3 * i + 2]), r[i], nullptr});
                    prototype->geometry.reset(batch);
                }
                prototype->scene = rtcNewScene(device);
                SetSceneBvhQuality(prototype->scene, subdivision.bvhQuality);
                prototype->geometry->setupEmbree(device, prototype->scene);
                rtcCommitScene(prototype->scene);
                prototype->deformer = SphereDeformer(desc, prototype->geometry.get());
                spherePool[key] = prototype;
            }
            placed.set(placed.size(), {uint32_t(handle), nullptr, prototype, {resolve(instance.materials())[0].get()},
                                       instancePrimvars(instance)});
        });
        // Curves: a prototype per curves description, placed like spheres.
        size_t defaultWidthCurves = 0, curvesWithNormals = 0;
        bool deformingCurves = false;
        instances.forEach([&](uint64_t handle, InstanceTable::Instance const& instance) {
            if (instance.prototype().kind() != PrototypeId::Kind::Curves) return;
            const uint64_t curvesHandle = instance.prototype().value();
            CurvesEntry const& entry = curves.get(curvesHandle, "curves (of an instance)");
            const auto key = std::make_pair(curvesHandle, entry.version);
            std::shared_ptr<SphereStorage> prototype;
            if (auto found = curvePool.find(key); found != curvePool.end()) prototype = found->second.lock();
            if (!prototype) {
                curves::ConvertedCurves converted = curves::Convert(entry.desc, options.defaultCurveWidth, false,
                                                                  options.curveAcceleration);
                for (std::string const& warning : converted.warnings)
                    diagnose(DiagnosticLevel::Warning, "geometry", "curves: " + warning);
                if (converted.droppedCurves > 16)
                    diagnose(DiagnosticLevel::Warning, "geometry",
                             "curves: " + std::to_string(converted.droppedCurves) + " curves skipped in all");
                defaultWidthCurves += converted.defaultWidths ? 1 : 0;
                curvesWithNormals += converted.normalsIgnored ? 1 : 0;
                prototype = std::make_shared<SphereStorage>();
                prototype->geometry.reset(new CurveGeometry(std::move(converted)));
                prototype->scene = rtcNewScene(device);
                SetSceneBvhQuality(prototype->scene, subdivision.bvhQuality);
                prototype->geometry->setupEmbree(device, prototype->scene);
                rtcCommitScene(prototype->scene);
                curvePool[key] = prototype;
            }
            // When the curves first show.
            if (instance.visible() && !prototype->deformationReported && motion::Animated(entry.desc.points))
                deformingCurves = prototype->deformationReported = true;
            placed.set(placed.size(), {uint32_t(handle), nullptr, prototype, {resolve(instance.materials())[0].get()},
                                       instancePrimvars(instance)});
        });
        // Not printed: the loaders name each prim.
        if (defaultWidthCurves)
            diagnose(DiagnosticLevel::Warning, "geometry",
                     std::to_string(defaultWidthCurves) + " curves description(s) without widths; using " +
                         std::to_string(options.defaultCurveWidth) + " (SceneOptions::defaultCurveWidth)",
                     false);
        if (curvesWithNormals)
            diagnose(DiagnosticLevel::Warning, "geometry",
                     std::to_string(curvesWithNormals) + " curves description(s) with normals render as tubes "
                                                         "(ribbons are not supported yet)",
                     false);
        if (deformingCurves)
            diagnose(DiagnosticLevel::Warning, "geometry", motion::WarnDeformingCurves(), false);
        // The Embree geometry of the shapes placed for the first time, which
        // attach() would build one after the other.
        std::vector<ShapeStorage*> unbuilt;
        for (int id = 0; id < placed.size(); ++id) {
            const PlacedTable::Placed entry = placed[id];
            if (entry.shape && !entry.shape->embree && instances.records().visible(entry.instance))
                unbuilt.push_back(entry.shape.get());
        }
        std::sort(unbuilt.begin(), unbuilt.end());
        unbuilt.erase(std::unique(unbuilt.begin(), unbuilt.end()), unbuilt.end());
        tbb::parallel_for(size_t(0), unbuilt.size(), [&](size_t i) {
            BuildEmbree(*unbuilt[i], device,
                        ResolveBvhQuality(options.bvhQuality, false, bool(unbuilt[i]->conversion)));
        });
    }
    if (greyUsed) used.push_back(grey);

    // ── Environments and lights: rebuilt when they changed (before any
    // placement is touched, so a failure leaves the revisions as they are).
    beginPhase("scene.commit.lights");
    report("lights", 0, 0);
    std::shared_ptr<EnvironmentStorage> environment =
        committed && !Has(edits, DirtyKind::Environment) ? committed->environment : buildEnvironment(colorManagement);
    std::shared_ptr<LightStorage> lightStorage =
        committed && !Has(edits, DirtyKind::Light) ? committed->lights : buildLights(*colorManagement);
    result.lightingRebuilt = !committed || Has(edits, DirtyKind::Light) || Has(edits, DirtyKind::Environment);

    beginPhase("scene.commit.revision");
    // ── The revision: lighting edits share the committed one's geometry; a
    // spare bank nothing renders, placing the same instances, is updated in
    // place; without one (the first edit, or a spare still held), a copy of
    // the committed revision is; otherwise a new revision over the pooled
    // conversions.
    std::shared_ptr<Revision> next;
    auto sameInstances = [&](Revision const& revision) {
        if (revision.placed.size() != placed.size()) return false;
        for (int id = 0; id < placed.size(); ++id)
            if (PlacedTable::Placed const was = revision.placed[id], now = placed[id];
                was.instance != now.instance || bool(was.shape) != bool(now.shape) ||
                revision.instances.handle(was.instance) != instances.records().handle(now.instance))
                return false;
        return true;
    };
    const bool reuseSpare =
        !lightingOnly && revision::Exclusive(spare) && revision::Exclusive(spare->top) && sameInstances(*spare);
    const bool copyCommitted = !lightingOnly && !reuseSpare && committed && sameInstances(*committed);
    if (lightingOnly) {
        next = std::make_shared<Revision>();
        next->manager = std::make_unique<SceneManager>(device, colorManagement);
        SceneManager& manager = *next->manager;
        SceneManager const& previous = *committed->manager;
        rtcReleaseScene(manager.scene);
        next->top = committed->top;
        manager.scene = next->top->scene;
        manager.meshScene = previous.meshScene;
        manager.sharePlacements(previous);
        manager.disabled_placements = previous.disabled_placements;
        manager.single_sided_placements = previous.single_sided_placements;
        next->placed = std::move(placed);
        next->materials = committed->materials;
        next->materialHandles = committed->materialHandles;
        next->materialOutputs = committed->materialOutputs;
        result.accelerationShared = true;
    } else if (reuseSpare || copyCommitted) {
        if (reuseSpare) {
            next = std::move(spare);
            result.revisionReused = true;
        } else {
            next = copyRevision(*committed, device, ResolveBvhQuality(options.bvhQuality, false, Deforming(placed)));
        }
        SceneManager& manager = *next->manager;
        manager.colorManagement = colorManagement;
        for (int i = 0; i < placed.size(); ++i) {
            const unsigned id = unsigned(i);
            const PlacedTable::Placed old = next->placed[i], now = placed[i];
            const bool shown = next->instances.visible(old.instance), shows = instances.records().visible(now.instance);
            const bool sameShape = old.shape == now.shape && old.spheres == now.spheres;
            // Written only where they differ: revisions share the rest.
            const bool sameMaterials = old.materials == now.materials;
            const bool samePrimvars = SamePrimvars(old.primvars, now.primvars);
            if (!sameShape || shown != shows) {
                // Another conversion, or shown or hidden: placed again.
                if (shown) detach(*next, id);
                next->placed.set(i, now);
                if (shows) {
                    attach(*next, id, device);
                    ++result.placementsAttached;
                }
                if (shown || shows) ++result.placementsUpdated;
                continue;
            }
            if (!shows) {
                if (!sameMaterials || !samePrimvars) next->placed.set(i, now);
                continue;
            }
            bool changed = false;
            if (const Matrix4d world = instances.records().world(now.instance);
                !SameBits(next->instances.world(old.instance), world)) {
                // Only Embree instances move here: a world-space conversion
                // has its world in its key, so it is another conversion. A
                // new instance replaces the old one, which a copied revision
                // shares with the revision it was copied from.
                rtcDetachGeometry(next->top->scene, id);
                AttachInstance(device, next->top->scene, now.shape ? now.shape->scene : now.spheres->scene, world, id);
                manager.setPlacementTransform(int(id), PlacementTransformOf(world, bool(now.shape)));
                changed = true;
            }
            if (!sameMaterials) {
                manager.bind(int(id), BindingOf(now.shape.get(), now.materials));
                changed = true;
            }
            if (!samePrimvars) {
                manager.setInstancePrimvars(int(id), now.primvars);
                changed = true;
            }
            if (changed) ++result.placementsUpdated;
            if (!sameMaterials || !samePrimvars) next->placed.set(i, now);
        }
        next->materials = used;
        next->materialHandles = entryHandles;
        next->materialOutputs = usedOutputs;
    } else {
        next = std::make_shared<Revision>();
        next->manager = std::make_unique<SceneManager>(device, colorManagement);
        next->manager->setBvhQuality(ResolveBvhQuality(options.bvhQuality, false, Deforming(placed)));
        next->top = std::make_shared<TopLevel>();
        next->top->scene = next->manager->scene;
        next->placed = std::move(placed);
        for (int id = 0; id < next->placed.size(); ++id) {
            if (!instances.records().visible(next->placed[id].instance)) continue;
            attach(*next, unsigned(id), device);
            ++result.placementsAttached;
        }
        next->materials = used;
        next->materialHandles = entryHandles;
        next->materialOutputs = usedOutputs;
    }
    next->instances = instances.records();
    SceneManager& manager = *next->manager;
    manager.metersPerUnit = float(metersPerUnit());
    // Auto media units in a scene not in metres: its media values are
    // converted (1 in scene media units, which convert nothing). Once per
    // scene and value.
    if (manager.metersPerUnit != 1.0f && warnedMetersPerUnit != metersPerUnit() &&
        std::any_of(next->materials.begin(), next->materials.end(),
                    [](std::shared_ptr<Material> const& m) { return m && m->hasMedium(); })) {
        warnedMetersPerUnit = metersPerUnit();
        diagnose(DiagnosticLevel::Warning, "material", MetersPerUnitNote(metersPerUnit()));
    }

    // ── Lighting on the revision: environment, lights and link masks.
    next->environment = environment;
    next->lights = lightStorage;
    manager.environment = environment->environment;
    manager.noEnvironment = environment->black;
    manager.lights = lightStorage->lights;
    next->volumes = buildVolumes();
    manager.volumes = next->volumes;
    if (manager.metersPerUnit != 1.0f && warnedVolumeMetersPerUnit != metersPerUnit() &&
        volume::HasVolumes(next->volumes)) {
        warnedVolumeMetersPerUnit = metersPerUnit();
        diagnose(DiagnosticLevel::Warning, "volume", VolumeMetersPerUnitNote(metersPerUnit()));
    }
    manager.lightLinking = !lightStorage->lightCategories.empty() || !lightStorage->shadowCategories.empty();
    if (manager.lightLinking) {
        auto mask = [](revision::LinkCategories<std::string> const& categories, std::vector<std::string> const& names) {
            return categories.mask([&](std::string const& category) {
                return std::find(names.begin(), names.end(), category) != names.end();
            });
        };
        for (int id = 0; id < next->placed.size(); ++id) {
            const InstanceTable::Instance instance = instances.get(next->instances.handle(next->placed[id].instance));
            if (!instance.visible()) continue;
            manager.setLinkMasks(id, {mask(lightStorage->lightCategories, instance.lightLinkCategories()),
                                      mask(lightStorage->shadowCategories, instance.shadowLinkCategories())});
        }
    } else {
        manager.clearLinkMasks();
    }
    manager.neutralBackdrop = backdrop && backdrop->neutral;
    manager.shadowCatchers = false;
    for (int id = 0; instances.shadowCatchers() > 0 && id < next->placed.size(); ++id) {
        scene_detail::InstanceRecord const& record = next->instances.bySlot.at(int(next->placed[id].instance));
        if (!record.visible()) continue;
        manager.setShadowCatcher(id, record.shadowCatcher());
        manager.shadowCatchers = manager.shadowCatchers || record.shadowCatcher();
    }

    beginPhase("scene.commit.acceleration");
    report("acceleration", 0, 0);
    if (!result.accelerationShared) {
        placeWorldMeshes(*next, device);
        manager.commitScene();
    }
    phase.reset();

    // A scene with no lights, emissive geometry or environment would render
    // black: usdview's default dome. Here, where it is added unasked, emissive
    // geometry (or a volume) stands in for the lights; the Hydra delegate applies the host's
    // dome whatever the scene emits (scene_bridge.cpp _ApplyDefaultDome).
    next->defaultDome.reset();
    const bool domeCandidate = options.defaultDome && environment->black && manager.lights.empty();
    const bool emitters = domeCandidate && device::SceneHasEmitters(manager);
    if (emitters) {
        // Emissive geometry counts as the scene's light, so no default dome is
        // added; name the emitters so a scene lit by small parts (status LEDs)
        // that renders dark is easy to explain.
        std::vector<std::string> names;
        for (MaterialEntry* entry : entries) {
            auto const emission = entry->compiled ? entry->compiled->constantEmission() : std::nullopt;
            if (!emission || device::light_table_detail::Luminance(manager.color(), emission->radiance) <= 0.0f)
                continue;
            if (std::find(names.begin(), names.end(), entry->label()) == names.end()) names.push_back(entry->label());
        }
        constexpr size_t shown = 3;
        std::string list;
        for (size_t i = 0; i < names.size() && i < shown; ++i) list += (i ? ", '" : "'") + names[i] + "'";
        if (names.size() > shown) list += " and " + std::to_string(names.size() - shown) + " more";
        diagnose(DiagnosticLevel::Warning, "environment",
                 "the scene has emissive materials" + (list.empty() ? std::string() : " (" + list + ")") +
                     ", so USD's default dome is not added; if they are too dim to light the scene, pass --env, "
                     "--env-color or a dome light");
    }
    if (domeCandidate && !emitters) {
        const std::string domeTexture =
            options.defaultDomeTexture.empty() ? DefaultDomeTexture() : options.defaultDomeTexture;
        if (domeTexture.empty()) {
            diagnose(DiagnosticLevel::Warning, "environment", "the scene has no lights, emissive geometry or "
                     "environment, and no default dome texture was found (USD's or resources/default_dome); the "
                     "image will be black (pass --env or --env-color)");
        } else {
            // As a USD dome (intensity 1, exposure 0, untransformed), like usdview's.
            if (!defaultDome || defaultDome->colorManagement != colorManagement || defaultDome->path != domeTexture) {
                auto dome = std::make_shared<DefaultDomeStorage>();
                dome->colorManagement = colorManagement;
                dome->path = domeTexture;
                dome->texture = std::make_unique<ImageTexture<Color3>>(
                    TextureFile("Default dome", domeTexture),
                    color::UntaggedColorSpaceName(color::UntaggedColorInput::LightTexture),
                    colorManagement);
                dome->dome = std::make_unique<TransformedEnvironmentMap>(
                    dome->texture.get(), Color3(1.0f), std::array<float, 9>{1, 0, 0, 0, 1, 0, 0, 0, 1}, *colorManagement);
                defaultDome = std::move(dome);
            }
            next->defaultDome = defaultDome;
            manager.environment = defaultDome->dome.get();
            manager.noEnvironment = false;
            diagnose(DiagnosticLevel::Info, "environment", "the scene has no lights, emissive geometry or environment; "
                     "lighting it with USD's default dome (" + domeTexture + "). --env, --env-color or "
                     "--default-dome false override this");
        }
    }
    counts(*next);
    if (!lightingOnly) {
        placementOfSlot.clear();
        for (int id = 0; id < next->placed.size(); ++id) {
            const size_t slot = next->placed[id].instance;
            if (slot >= placementOfSlot.size()) placementOfSlot.resize(slot + 1, -1);
            placementOfSlot[slot] = id;
        }
    }

    // ── Motion: what moves, beside the static scene (docs/motion_blur.md).
    {
        auto inputs = std::make_shared<motion::Inputs>();
        inputs->timeCodesPerSecond = options.timeCodesPerSecond;
        // Analytic lights that move (SceneManager::lights is the storage's).
        for (size_t i = 0; i < lightStorage->motion.size(); ++i)
            if (!lightStorage->motion[i].empty())
                inputs->lights.emplace(i, motion::LightMotion{lightStorage->motion[i], lightStorage->placed[i]});
        for (int id = 0; id < next->placed.size(); ++id) {
            const PlacedTable::Placed placed = next->placed[id];
            const InstanceTable::Instance instance = instances.get(next->instances.handle(placed.instance));
            if (!instance.visible()) continue;
            Sampled<Matrix4d> samples = instance.motion();
            const bool rigid = !samples.empty();
            std::shared_ptr<const motion::Deformer> deformer =
                placed.shape ? placed.shape->deformer : placed.spheres ? placed.spheres->deformer : nullptr;
            if (!rigid && !deformer) continue;
            motion::PlacementMotion moving;
            if (rigid) moving.transform = Sorted(std::move(samples));
            moving.attached = instance.world();
            moving.baked = placed.shape && !placed.shape->instanced;
            moving.flipWithMirror = bool(placed.shape);
            moving.prototype = motion::RetainedScene(placed.shape ? placed.shape->scene : placed.spheres->scene);
            moving.deformer = std::move(deformer);
            inputs->placements.emplace(id, std::move(moving));
        }
        manager.setMotion(std::move(inputs));
    }

    // ── Instance moves alone (SceneManager::moves): devices update their
    // copy of the committed revision instead of converting this one.
    std::vector<int> moved;
    bool movesOnly = committed && !lightingOnly && edits == uint32_t(DirtyKind::Placement) &&
        environment == committed->environment && lightStorage == committed->lights &&
        next->defaultDome == committed->defaultDome && next->materials == committed->materials &&
        !manager.hasMotion() && !committed->manager->hasMotion() &&
        manager.metersPerUnit == committed->manager->metersPerUnit &&
        manager.sameLinkMasks(*committed->manager) &&
        next->placed.size() == committed->placed.size();
    for (int id = 0; movesOnly && id < next->placed.size(); ++id) {
        const PlacedTable::Placed now = next->placed[id];
        InstanceRecords const &to = next->instances, &from = committed->instances;
        const bool samePlaced = next->placed.shares(committed->placed, id);
        if (samePlaced && to.bySlot.sharesChunk(from.bySlot, int(now.instance))) continue;
        const PlacedTable::Placed was = committed->placed[id];
        movesOnly = to.handle(now.instance) == from.handle(was.instance) && now.shape == was.shape &&
            now.spheres == was.spheres && to.visible(now.instance) == from.visible(was.instance) &&
            to.shadowCatcher(now.instance) == from.shadowCatcher(was.instance) &&
            now.materials == was.materials && SamePrimvars(now.primvars, was.primvars);
        if (!movesOnly || SameBits(to.world(now.instance), from.world(was.instance))) continue;
        movesOnly = to.visible(now.instance) && (now.spheres || now.shape->instanced);
        moved.push_back(id);
    }

    publish(std::move(next), movesOnly ? std::optional(std::move(moved)) : std::nullopt, result);
    // Forget pool entries no revision holds, and faces of meshes that changed.
    std::erase_if(shapePool, [](auto const& entry) { return entry.second.expired(); });
    std::erase_if(spherePool, [](auto const& entry) { return entry.second.expired(); });
    if (!lightingOnly) refinementFaces = std::move(facesUsed);
    result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return result;
}

} // namespace prism
