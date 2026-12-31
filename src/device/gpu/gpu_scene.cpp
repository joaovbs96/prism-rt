#include "gpu_scene.h"
#include "instance_split.h"

#include "device/light_table.h"
#include "device/caustic_scene.h"
#include "device/hair_surfaces.h"
#include "device/mnee_scene.h"

#include "scene/batched_spheres.h"
#include "scene/curve_geometry.h"
#include "scene/environment_cache.h"
#include "hydra/fallback_material.h"
#include "material/program/program_producers.h"
#include "scene/scene_manager.h"
#include "scene/volume_grid.h"

#include <atomic>
#include <bit>
#include <algorithm>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <map>
#include <unordered_map>

namespace prism::device::gpu {


namespace {

float4 F4(Float3 const& v, float w = 0.0f) { return {v.x(), v.y(), v.z(), w}; }

// The warning for a prototype the GPU devices do not trace (its instances are
// skipped); one per scene.
void WarnUnsupported(std::vector<std::string>& warnings)
{
    const std::string message = "unsupported geometry type skipped";
    if (std::find(warnings.begin(), warnings.end(), message) == warnings.end()) warnings.push_back(message);
}
float4 F4(float v) { return {v, v, v, v}; }
float4 F4(Float4 const& v) { return {v.x(), v.y(), v.z(), v.w()}; }

class Builder {
public:
    explicit Builder(GpuSceneData& data) : m_data(data) {}

    uint32_t image(std::shared_ptr<const prism::TextureResource> const& resource)
    {
        if (!resource) return kImageNone;
        auto [found, inserted] = m_images.emplace(resource.get(), uint32_t(m_data.images.size()));
        if (inserted) m_data.images.push_back(resource);
        return found->second;
    }

    template <class T>
    uint32_t texture(Texture<T> const* texture)
    {
        if (!texture) return kTextureNone;
        auto found = m_textures.find(texture);
        if (found != m_textures.end()) return found->second;
        GpuLegacyTexture record;
        record.info.z = sizeof(T) / sizeof(float);
        if (auto const* value = dynamic_cast<ValueTexture<T> const*>(texture)) {
            record.info.x = kTextureValue;
            record.value = F4(value->value);
        } else if (auto const* image = dynamic_cast<ImageTexture<T> const*>(texture)) {
            record.info.x = kTextureImage;
            record.info.y = this->image(image->resource);
        } else if (auto const* mix = dynamic_cast<ImageMixTexture<T> const*>(texture)) {
            record.info.x = kTextureImageMix;
            record.info.y = this->image(mix->_image ? mix->_image->resource : nullptr);
            record.value = F4(mix->_value ? mix->_value->value : T(1.0f));
        } else {
            // Unknown texture: evaluate it once, as a constant.
            record.info.x = kTextureValue;
            record.value = F4(texture->sample(0.0f, 0.0f, Float3(0.0f)));
            m_data.warnings.push_back("unsupported texture type evaluated as a constant");
        }
        if (record.info.x != kTextureValue && record.info.y == kImageNone) {
            record.info.x = kTextureValue;
            record.value = F4(0.0f);
        }
        const uint32_t index = uint32_t(m_data.legacyTextures.size());
        m_data.legacyTextures.push_back(record);
        m_textures.emplace(texture, index);
        return index;
    }

    uint32_t material(Material* material)
    {
        auto found = m_materials.find(material);
        if (found != m_materials.end()) return found->second;
        GpuMaterial record;
        record.info.x = kMaterialInvalid;
        record.textures = {kTextureNone, kTextureNone, kTextureNone, kTextureNone};
        record.textures2 = {kTextureNone, kTextureNone, 0, 0};
        record.params.w = 1.0f;
        record.matrix0 = record.matrix1 = record.matrix2 = float4(0.0f, 0.0f, 0.0f, 0.0f);
        if (material) {
            if (const auto program = prism::material::ProgramMaterialOf(material);
                program != prism::material::ProgramMaterial::None) {
                if (program == prism::material::ProgramMaterial::Valid) {
                    record.info.x = kMaterialMdl;
                    record.info.y = uint32_t(m_data.mdlMaterials.size());
                    m_data.mdlMaterials.push_back(material);
                }
            } else if (auto const* fallback = dynamic_cast<prism::hydra::FallbackMaterial const*>(material)) {
                record.info.x = kMaterialFallback;
                record.textures.x = texture(fallback->diffuse_color);
                record.params.x = fallback->opacity();
                if (fallback->primvarColor()) record.info.w |= kMaterialPrimvarColor;
                if (fallback->primvarOpacity()) record.info.w |= kMaterialPrimvarOpacity;
                if (fallback->primvarColor() && fallback->primvarMatrix() != prism::color::kIdentity) {
                    auto const& m = fallback->primvarMatrix();
                    record.info.w |= kMaterialPrimvarColorMatrix;
                    record.matrix0 = float4(m[0], m[1], m[2], 0.0f);
                    record.matrix1 = float4(m[3], m[4], m[5], 0.0f);
                    record.matrix2 = float4(m[6], m[7], m[8], 0.0f);
                }
            } else if (auto const* diffuse = dynamic_cast<Diffuse const*>(material)) {
                record.info.x = kMaterialDiffuse;
                record.textures.x = texture(diffuse->diffuse_color);
            } else if (auto const* emissive = dynamic_cast<Emissive const*>(material)) {
                record.info.x = kMaterialEmissive;
                record.textures.x = texture(emissive->emissive_color);
                record.params.x = emissive->emissive_multiplier;
            } else {
                m_data.warnings.push_back("unsupported material type rendered as invalid");
            }
        }
        const uint32_t index = uint32_t(m_data.materials.size());
        m_data.materials.push_back(record);
        m_materials.emplace(material, index);
        m_materialOrder.push_back(material);
        return index;
    }

    Material const* materialAt(uint32_t index) const
    {
        return index < m_materialOrder.size() ? m_materialOrder[index] : nullptr;
    }

    std::optional<uint32_t> materialIndex(Material const* material) const
    {
        auto found = m_materials.find(const_cast<Material*>(material));
        if (found == m_materials.end()) return std::nullopt;
        return found->second;
    }

    // One prototype per distinct geometry.
    uint32_t prototype(Geometry* geometry)
    {
        auto found = m_prototypes.find(geometry);
        if (found != m_prototypes.end()) return found->second;
        GpuPrototype record;
        const uint32_t firstVertex = uint32_t(m_data.positions.size() / 3);
        record.info.y = firstVertex;
        record.attributes = uint4(kAttributeAbsent, kAttributeAbsent, kAttributeAbsent, 0u);
        auto pushVertex = [&](float const* p) {
            m_data.positions.insert(m_data.positions.end(), p, p + 3);
        };
        if (geometry->type == RTC_GEOMETRY_TYPE_TRIANGLE) {
            auto* mesh = dynamic_cast<Mesh*>(geometry);
            record.info.x = kProtoTriangles;
            record.info.z = uint32_t(m_data.indices.size() / 3);
            const size_t vertexCount = mesh ? mesh->vertices.size() : 0;
            // The Embree vertex buffer holds any baked transform.
            float const* embree = geometry->geom ? static_cast<float const*>(
                rtcGetGeometryBufferData(geometry->geom, RTC_BUFFER_TYPE_VERTEX, 0)) : nullptr;
            // Sized once and filled in place: scenes rebuild this on every edit.
            const size_t base = m_data.positions.size() / 3;
            m_data.positions.resize(3 * (base + vertexCount));
            float* positions = m_data.positions.data() + 3 * base;
            // Float3 and Float2 are packed floats: the arrays copy as they are.
            static_assert(sizeof(Float3) == 3 * sizeof(float) && sizeof(Float2) == 2 * sizeof(float));
            if (embree) std::memcpy(positions, embree, vertexCount * 3 * sizeof(float));
            else if (vertexCount) std::memcpy(positions, mesh->vertices.data(), vertexCount * 3 * sizeof(float));
            // Normals: one per vertex, beside the positions (the kernels read
            // them at the vertex index, as they always have; every mesh has
            // them). Texture coordinates and tangents only where they carry
            // something: an array that shades as an absent one (a mesh without
            // texture coordinates has zero ones and zero-length tangents)
            // takes no room. A partial array is padded with zeros. Scenes with
            // motion keep every array, since an instant's deformed tangents are
            // written over them.
            m_data.normals.resize(3 * (base + vertexCount), 0.0f);
            if (const size_t n = std::min(vertexCount, mesh ? mesh->normals.size() : 0))
                std::memcpy(m_data.normals.data() + 3 * base, mesh->normals.data(), n * 3 * sizeof(float));
            record.attributes.x = uint32_t(base);
            record.attributes.w = uint32_t(vertexCount);
            if (mesh && vertexCount) {
                auto append = [&](std::vector<float>& array, size_t components, float const* source,
                                  size_t floats, bool handedness) {
                    floats = std::min(floats, components * vertexCount);
                    if (!m_data.motion && ReadsAsAbsent(source, floats, components, handedness))
                        return kAttributeAbsent;
                    return AppendAttribute(array, components, vertexCount, source, floats);
                };
                record.attributes.y = append(m_data.texcoords, 2,
                                             reinterpret_cast<float const*>(mesh->texcoords.data()),
                                             2 * mesh->texcoords.size(), false);
                record.attributes.z = append(m_data.tangents, 4, mesh->tangents.data(), mesh->tangents.size(), true);
            }
            const size_t triangles = mesh ? mesh->indices.size() / 3 : 0;
            m_data.indices.insert(m_data.indices.end(), mesh->indices.begin(),
                                  mesh->indices.begin() + triangles * 3);
            record.info.w = uint32_t(triangles);
            record.info2.x = mesh && mesh->texcoords.size() == vertexCount ? 1u : 0u;
            if (mesh && mesh->primvarStride > 0 &&
                mesh->primvarValues.size() == vertexCount * size_t(mesh->primvarStride)) {
                record.info2.y = uint32_t(m_data.primvars.size());
                record.info2.z = uint32_t(mesh->primvars.size());
                record.info2.w = uint32_t(m_data.primvarValues.size());
                m_data.primvarValues.insert(m_data.primvarValues.end(), mesh->primvarValues.begin(),
                                            mesh->primvarValues.end());
                for (auto const& primvar : mesh->primvars) {
                    GpuPrimvar entry;
                    // displayColor / displayOpacity also serve fallback materials.
                    uint32_t role = primvar.name == "displayColor" ? kPrimvarDisplayColor
                        : primvar.name == "displayOpacity" ? kPrimvarDisplayOpacity : 0u;
                    // Texture coordinate sets 1 .. 3 fill the material state's sets.
                    if (primvar.texcoordSet >= 1 && primvar.texcoordSet <= int(kPrimvarTexcoordSetMask) &&
                        primvar.components >= 2)
                        role |= uint32_t(primvar.texcoordSet) << kPrimvarTexcoordSetShift;
                    entry.info = {0u, uint32_t(primvar.components) | role, uint32_t(primvar.offset),
                                  uint32_t(mesh->primvarStride)};
                    m_data.primvars.push_back(entry);
                    m_data.primvarNames.push_back(primvar.name);
                }
            }
                } else if (geometry->type == RTC_GEOMETRY_TYPE_SPHERE_POINT) {
            record.info.x = kProtoSpheres;
            record.info.z = uint32_t(m_data.spheres.size());
            uint32_t count = 0;
            if (auto* batch = dynamic_cast<BatchedSpheres*>(geometry)) {
                for (auto const& entry : batch->entries)
                    m_data.spheres.push_back(F4(entry.center, entry.radius));
                count = uint32_t(batch->entries.size());
            } else if (auto* sphere = dynamic_cast<Sphere*>(geometry)) {
                m_data.spheres.push_back(F4(sphere->pos, sphere->r));
                count = 1;
            }
            record.info.w = count;
        } else if (geometry->type == RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE) {
            curvePrototype(static_cast<CurveGeometry const&>(*geometry), record);
        } else {
            WarnUnsupported(m_data.warnings);
            record.info.x = kProtoTriangles;
            record.info.w = 0;
        }
        const uint32_t index = uint32_t(m_data.prototypes.size());
        m_data.prototypes.push_back(record);
        m_prototypes.emplace(geometry, index);
        return index;
    }

    // A curve prototype's records (kProtoCurves): its pieces with Embree's
    // neighbour flags, then its vertices, tangents and frames; its primvars
    // per vertex, read through vertices (a, b, b) of each piece.
    void curvePrototype(CurveGeometry const& curve, GpuPrototype& record)
    {
        auto const& c = curve.data;
        const size_t pieces = c.pieces.size(), vertices = c.curveU.size();
        record.info = {kProtoCurves, 0u, uint32_t(m_data.spheres.size()), uint32_t(pieces)};
        record.attributes.w = uint32_t(vertices);
        auto& out = m_data.spheres;
        out.reserve(out.size() + pieces + 3 * vertices);
        if (curve.cubic) cubicRecords(curve, record);
        for (size_t i = 0; i < pieces; ++i) {
            const uint32_t a = c.pieces[i];
            uint32_t flags = 0;
            if (i > 0 && c.pieces[i - 1] + 1 == a) flags |= kCurveLeft;
            if (i + 1 < pieces && c.pieces[i + 1] == a + 1) flags |= kCurveRight;
            const float length = i < c.pieceCurve.size() ? c.curveLengths[c.pieceCurve[i]] : 0.0f;
            out.push_back({std::bit_cast<float>(a), std::bit_cast<float>(flags), length, 0.0f});
        }
        for (size_t v = 0; v < vertices; ++v)
            out.push_back({c.vertices[4 * v], c.vertices[4 * v + 1], c.vertices[4 * v + 2], c.vertices[4 * v + 3]});
        for (size_t v = 0; v < vertices; ++v)
            out.push_back({c.tangents[3 * v], c.tangents[3 * v + 1], c.tangents[3 * v + 2], c.curveU[v]});
        for (size_t v = 0; v < vertices; ++v)
            out.push_back({c.frames[3 * v], c.frames[3 * v + 1], c.frames[3 * v + 2], 0.0f});
        for (auto const& primvar : c.primvars)
            if (primvar.name == "st" && primvar.components >= 2) record.attributes.y = uint32_t(primvar.offset);
        auto const& values = curve.primvarTable.primvarValues;
        if (!values.empty()) {
            record.info2.y = uint32_t(m_data.primvars.size());
            record.info2.z = uint32_t(c.primvars.size());
            record.info2.w = uint32_t(m_data.primvarValues.size());
            m_data.primvarValues.insert(m_data.primvarValues.end(), values.begin(), values.end());
            for (auto const& primvar : c.primvars) {
                GpuPrimvar entry;
                const uint32_t role = primvar.name == "displayColor" ? kPrimvarDisplayColor
                    : primvar.name == "displayOpacity" ? kPrimvarDisplayOpacity : 0u;
                entry.info = {0u, uint32_t(primvar.components) | role, uint32_t(primvar.offset),
                              uint32_t(c.primvarStride)};
                m_data.primvars.push_back(entry);
                m_data.primvarNames.push_back(primvar.name);
            }
        }
    }

    // The records of curves traced as cubic segments (kCubicBoxBits).
    void cubicRecords(CurveGeometry const& curve, GpuPrototype& record)
    {
        prism::curves::CubicCurves const& cubic = *curve.cubic;
        const size_t segments = cubic.segments.size();
        auto& out = m_data.spheres;
        const size_t guards = segments * cubic.boxes + curve.data.curveLengths.size();
        out.reserve(out.size() + segments + guards + (cubic.ends.size() + cubic.controls.size()) / 4);
        record.info.w = uint32_t(segments * cubic.boxes);
        record.attributes.z =
            uint32_t(std::countr_zero(cubic.boxes)) | (cubic.halves == 2 ? kCubicQuadraticPrimvars : 0u);
        record.attributes.w = uint32_t(curve.data.curveLengths.size());
        for (size_t s = 0; s < segments; ++s) {
            const uint32_t flags = (cubic.joinedBefore(s) ? kCurveLeft : 0u) | (cubic.joinedAfter(s) ? kCurveRight : 0u);
            out.push_back({std::bit_cast<float>(cubic.segments[s]), std::bit_cast<float>(flags),
                           curve.data.curveLengths[cubic.curve(s)], 0.0f});
        }
        out.resize(out.size() + guards);
        if (guards > 0) cubic.guards(&out[out.size() - guards].x);
        for (std::vector<float> const* values : {&cubic.ends, &cubic.controls})
            for (size_t i = 0; i + 3 < values->size(); i += 4)
                out.push_back({(*values)[i], (*values)[i + 1], (*values)[i + 2], (*values)[i + 3]});
    }

    // The prototypes of `geometries`, in order, taken from an earlier build
    // (BuildGpuScene's `previous`).
    void adoptPrototypes(std::vector<Geometry*> const& geometries)
    {
        for (uint32_t i = 0; i < geometries.size(); ++i) m_prototypes.emplace(geometries[i], i);
    }

    // Per-primitive materials of one placement, shared between equal tables.
    uint32_t primitiveMaterials(std::vector<uint32_t> const& table)
    {
        auto [found, inserted] = m_materialTables.emplace(table, uint32_t(m_data.primitiveMaterials.size()));
        if (inserted)
            m_data.primitiveMaterials.insert(m_data.primitiveMaterials.end(), table.begin(), table.end());
        return found->second;
    }

private:
    struct TableHash {
        size_t operator()(std::vector<uint32_t> const& table) const noexcept
        {
            uint64_t hash = 0xcbf29ce484222325ull ^ table.size();
            for (uint32_t value : table) hash = (hash ^ value) * 0x100000001b3ull;
            return size_t(hash ^ (hash >> 32));
        }
    };

    GpuSceneData& m_data;
    std::unordered_map<const void*, uint32_t> m_images;
    std::unordered_map<const void*, uint32_t> m_textures;
    std::unordered_map<Material*, uint32_t> m_materials;
    std::vector<Material*> m_materialOrder;
    std::unordered_map<Geometry*, uint32_t> m_prototypes;
    std::unordered_map<std::vector<uint32_t>, uint32_t, TableHash> m_materialTables;
};

void SetMatrixRows(float4 rows[3], std::array<float, 9> const& m)
{
    for (int r = 0; r < 3; ++r) rows[r] = {m[r * 3], m[r * 3 + 1], m[r * 3 + 2], 0.0f};
}

// The GPU form of a map's importance tables, built once per map. The cache
// is keyed by the tables' storage, checked against a sample of the content
// so storage reused by another map is not mistaken for it.
std::shared_ptr<const GpuSceneData::EnvironmentTables> SharedEnvironmentTables(EnvironmentMap const& map)
{
    struct Entry {
        const float* storage = nullptr;
        size_t size = 0;
        std::vector<float> sample;
        std::shared_ptr<const GpuSceneData::EnvironmentTables> tables;
    };
    const size_t size = map.texelDensity.size();
    std::vector<float> sample;
    for (size_t i = 0; i < size; i += std::max<size_t>(1, size / 1024)) sample.push_back(map.texelDensity[i]);
    static std::mutex mutex;
    static std::vector<Entry> cache;
    std::lock_guard lock(mutex);
    for (auto const& entry : cache)
        if (entry.storage == map.texelDensity.data() && entry.size == size && entry.sample == sample)
            return entry.tables;
    auto tables = std::make_shared<GpuSceneData::EnvironmentTables>();
    tables->texelPdf = map.texelDensity;
    tables->rowStart = map.rowStart;
    tables->columnStart = map.columnStart;
    constexpr size_t maxEntries = 2;
    if (cache.size() >= maxEntries) cache.erase(cache.begin());
    cache.push_back({map.texelDensity.data(), size, std::move(sample), tables});
    return tables;
}

// One dome's record; its lat-long map (if any) is returned through *map.
GpuEnvironment BuildEnvironmentRecord(Environment const* environment, Builder& builder, GpuSceneData& data,
                                      EnvironmentMap const** map)
{
    GpuEnvironment record{};
    record.info.x = kEnvConstant;
    record.info.y = kImageNone;
    SetMatrixRows(record.toLocal, {1, 0, 0, 0, 1, 0, 0, 0, 1});
    SetMatrixRows(record.toWorld, {1, 0, 0, 0, 1, 0, 0, 0, 1});
    record.multiplier.w = 1.0f;
    record.selection = {1.0f, 1.0f, 1.0f, 0.0f}; // x: selection, y, z: diffuse / specular multipliers
    *map = nullptr;
    if (!environment) return record;

    auto setLatLong = [&](EnvironmentMap const& latlong) {
        record.info.x = kEnvLatlong;
        record.multiplier = F4(latlong.multiplier, record.multiplier.w);
        if (auto const* image = dynamic_cast<ImageTexture<Color3> const*>(latlong.texture);
            image && image->width > 0 && image->height > 0)
            record.info.y = builder.image(image->resource);
        else if (latlong.texture)
            record.color0 = F4(latlong.texture->sampleInterp(0.0f, 0.0f, Float3(0.0f)));
        if (!latlong.rowStart.empty()) {
            record.info.z = uint32_t(latlong.width);
            record.info2.x = uint32_t(latlong.height);
            *map = &latlong;
        }
    };
    auto setTransform = [&](std::array<float, 9> const& toLocal,
                            std::array<float, 9> const& toWorld, float det) {
        record.info.w |= kEnvTransformed;
        SetMatrixRows(record.toLocal, toLocal);
        SetMatrixRows(record.toWorld, toWorld);
        record.multiplier.w = det;
    };

    if (auto const* cached = dynamic_cast<prism::revision::CachedTransformedEnvironment const*>(environment)) {
        setTransform(cached->worldToEnvironment(), cached->environmentToWorld(),
                     cached->transformDeterminant());
        setLatLong(cached->localMap());
    } else if (auto const* transformed = dynamic_cast<TransformedEnvironmentMap const*>(environment)) {
        setTransform(transformed->worldToEnvironment(), transformed->environmentToWorld(),
                     transformed->transformDeterminant());
        setLatLong(*transformed);
    } else if (auto const* latlong = dynamic_cast<EnvironmentMap const*>(environment)) {
        setLatLong(*latlong);
    } else if (auto const* cylindrical = dynamic_cast<CylindricalEnvironmentMap const*>(environment)) {
        record.info.x = kEnvCylindrical;
        if (auto const* image = dynamic_cast<ImageTexture<Color3> const*>(cylindrical->texture))
            record.info.y = builder.image(image->resource);
        else if (cylindrical->texture)
            record.color0 = F4(cylindrical->texture->sampleInterp(0.0f, 0.0f, Float3(0.0f)));
    } else if (auto const* gradient = dynamic_cast<GradientBackground const*>(environment)) {
        record.info.x = kEnvGradient;
        record.color0 = F4(gradient->t0->sample(0, 0, Float3(0.0f)));
        record.color1 = F4(gradient->t1->sample(0, 0, Float3(0.0f)));
    } else if (auto const* constant = dynamic_cast<ConstantColorBackground const*>(environment)) {
        record.color0 = F4(constant->texture->sample(0, 0, Float3(0.0f)));
    } else {
        // Unknown environments are directional constants at best; sample one.
        record.color0 = F4(environment->radiance(Float3(0.0f, 1.0f, 0.0f)));
        data.warnings.push_back("unsupported environment type rendered as a constant");
    }
    return record;
}

void BuildEnvironment(Environment const* environment, Builder& builder, GpuSceneData& data)
{
    data.environments.clear();
    data.environmentTables.reset();
    std::vector<Environment const*> parts{environment};
    std::vector<float> weights{1.0f};
    if (auto const* composite = dynamic_cast<CompositeEnvironment const*>(environment);
        composite && !composite->parts.empty()) {
        parts = composite->parts;
        weights = composite->weights;
    }
    std::vector<EnvironmentMap const*> maps;
    for (size_t i = 0; i < parts.size(); ++i) {
        EnvironmentMap const* map = nullptr;
        GpuEnvironment record = BuildEnvironmentRecord(parts[i], builder, data, &map);
        record.selection.x = weights[i];
        if (parts[i]) {
            record.selection.y = parts[i]->diffuseFactor;
            record.selection.z = parts[i]->specularFactor;
        }
        data.environments.push_back(record);
        maps.push_back(map);
    }
    size_t mapCount = 0;
    for (auto const* map : maps) mapCount += map ? 1 : 0;
    if (mapCount == 1) {
        for (auto const* map : maps)
            if (map) data.environmentTables = SharedEnvironmentTables(*map);
    } else if (mapCount > 1) {
        auto tables = std::make_shared<GpuSceneData::EnvironmentTables>();
        for (size_t i = 0; i < maps.size(); ++i) {
            if (!maps[i]) continue;
            // One offset for a map's densities (width x height) and its
            // column starts (width x (height + 1)).
            tables->texelPdf.resize(tables->columnStart.size());
            data.environments[i].info3.x = uint32_t(tables->texelPdf.size());
            tables->texelPdf.insert(tables->texelPdf.end(), maps[i]->texelDensity.begin(),
                                    maps[i]->texelDensity.end());
            data.environments[i].info3.y = uint32_t(tables->rowStart.size());
            tables->rowStart.insert(tables->rowStart.end(), maps[i]->rowStart.begin(), maps[i]->rowStart.end());
            tables->columnStart.insert(tables->columnStart.end(), maps[i]->columnStart.begin(),
                                       maps[i]->columnStart.end());
        }
        data.environmentTables = std::move(tables);
    }
}

// Fills the transforms and shading frames of placement `id`'s instance. Returns
// the object space of geometry flattened into world space, for the caller to store.
PlacementTransform const* PlaceInstance(SceneManager const& scene, int id, bool instanced, GpuInstance& instance,
                                        std::array<float, 12>& transform)
{
    transform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    if (instanced) {
        if (RTCGeometry embree = rtcGetGeometry(scene.scene, unsigned(id)))
            rtcGetGeometryTransform(embree, 0.0f, RTC_FORMAT_FLOAT3X4_ROW_MAJOR, transform.data());
    }
    PlacementTransform const* placement = scene.placementTransform(id);
    if (placement) {
        auto const& p = *placement;
        instance.info.y |= kInstancePlacement;
        if (p.mirrored) instance.info.y |= kInstanceMirrored;
        for (int c = 0; c < 3; ++c) {
            instance.normalColumns[c] = {p.normal[c], p.normal[3 + c], p.normal[6 + c], 0.0f};
            instance.tangentColumns[c] = {p.tangent[c], p.tangent[3 + c], p.tangent[6 + c], 0.0f};
        }
    }
    if (!placement) return scene.flattenedObject(id);
    if (!placement->object) return nullptr;
    for (int c = 0; c < 3; ++c) {
        instance.tangentColumns[c].w = placement->toWorldOrigin[c];
        instance.normalColumns[c].w = placement->toObjectOrigin[c];
    }
    return nullptr;
}

// emissiveSphereNee and separateDome only matter with emissive spheres in the
// table, or a dome beside other lights: other scenes' kernels leave their code
// out (GpuSceneData::samplingOptions).
bool SamplingOptions(SceneManager const& scene, LightTable const& lights)
{
    const size_t dome = lights.records.size();
    const bool spheres = scene.emissiveSphereNee && lights.emitterSpheres > 0;
    const bool separate = scene.separateDome && dome > 0 && lights.alias.size() > dome &&
        std::bit_cast<uint32_t>(lights.alias[dome].w) != 0u;
    return scene.rouletteMode != 0 || scene.sobolGroups > 4 || scene.domeFolding || spheres || separate;
}

} // namespace

bool SameGeometry(GpuSceneData const& a, GpuSceneData const& b)
{
    // Prototypes built from the same geometry content have the same arrays.
    if (a.keyed && b.keyed && a.prototypeKeys == b.prototypeKeys) return true;
    // Other geometry objects may still hold the same content (a scene
    // converted again).
    auto same = [](auto const& x, auto const& y) {
        return x.size() == y.size() &&
            (x.empty() || std::memcmp(x.data(), y.data(), x.size() * sizeof(x[0])) == 0);
    };
    return same(a.prototypes, b.prototypes) && same(a.indices, b.indices) && same(a.positions, b.positions) &&
        same(a.spheres, b.spheres) && same(a.normals, b.normals) && same(a.texcoords, b.texcoords) &&
        same(a.tangents, b.tangents);
}

GpuSceneData BuildGpuScene(SceneManager& scene, bool causticPass, GpuSceneData* previous)
{
    static std::atomic<uint64_t> builds{0};
    GpuSceneData data;
    data.build = ++builds;
    Builder builder(data);
    if (prism::volume::HasVolumes(scene.volumes)) data.volumes = scene.volumes;
    data.maxVolumeDepth = scene.max_volume_depth;
    data.maxDepth = scene.max_depth;
    data.rouletteDepth = scene.rr_min_depth;
    data.environmentMis = scene.environmentSampling;
    data.filteredTextures = scene.textureFiltering == prism::TextureFiltering::Filtered;
    data.referenceTextures = scene.gpuTextureFilter == prism::GpuTextureFilter::Reference;
    data.luminanceWeights = scene.color().luminanceWeights();
    data.metersPerUnit = scene.metersPerUnit;
    data.motion = scene.hasMotion();

    // Deterministic order: by placement id.
    std::vector<int> placements;
    placements.reserve(scene.placements().size());
    for (auto const& [id, geometry] : scene.placements())
        if (!scene.disabled_placements.contains(id)) placements.push_back(id);
    std::sort(placements.begin(), placements.end());

    // The prototypes first, one per geometry in the order of first use, with
    // their primvars ahead of the instances'. Prototypes of the same keys as
    // `previous`'s (an edit of placements, materials or lights) take its
    // arrays instead of converting the geometry again.
    {
        std::vector<Geometry*> geometries;
        std::unordered_map<Geometry*, uint32_t> seen;
        for (int id : placements)
            if (Geometry* geometry = scene.placedGeometry(id); geometry && seen.emplace(geometry, 0).second)
                geometries.push_back(geometry);
        data.prototypeKeys.reserve(geometries.size());
        for (Geometry* geometry : geometries)
            data.prototypeKeys.push_back({geometry->serial.value, geometry->revision});
        data.keyed = true;
        if (previous && previous->keyed && previous->prototypeKeys == data.prototypeKeys &&
            previous->prototypes.size() == geometries.size()) {
            data.positions = std::move(previous->positions);
            data.normals = std::move(previous->normals);
            data.texcoords = std::move(previous->texcoords);
            data.tangents = std::move(previous->tangents);
            data.indices = std::move(previous->indices);
            data.prototypes = std::move(previous->prototypes);
            data.spheres = std::move(previous->spheres);
            data.primvarValues = std::move(previous->primvarValues);
            data.primvars = std::move(previous->primvars);
            data.primvarNames = std::move(previous->primvarNames);
            data.primvarValues.resize(previous->prototypePrimvarValues);
            data.primvars.resize(previous->prototypePrimvars);
            data.primvarNames.resize(previous->prototypePrimvars);
            builder.adoptPrototypes(geometries);
            for (Geometry* geometry : geometries)
                if (geometry->type != RTC_GEOMETRY_TYPE_TRIANGLE && geometry->type != RTC_GEOMETRY_TYPE_SPHERE_POINT &&
                    geometry->type != RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE)
                    WarnUnsupported(data.warnings);
        } else {
            for (Geometry* geometry : geometries) builder.prototype(geometry);
        }
        data.prototypePrimvars = data.primvars.size();
        data.prototypePrimvarValues = data.primvarValues.size();
    }

    std::vector<uint32_t> table;
    const bool culling = scene.cullsBackFaces();
    // A placement's material table depends only on its geometry, its binding
    // (fallback and triangle table) and, with culling, whether the placement
    // is single-sided: getMaterial does not depend on the instance id, and
    // SceneManager::culledBackFace reads nothing else of the placement.
    // Placements of equal keys take the first one's table and culling flag,
    // which registered their materials already; the build stays identical.
    struct TableKey {
        Geometry* geometry = nullptr;
        bool bound = false;
        Material* fallback = nullptr;
        const void* triangles = nullptr;
        bool instanced = false;
        bool singleSided = false;
        bool operator==(TableKey const&) const = default;
    };
    struct TableKeyHash {
        size_t operator()(TableKey const& key) const noexcept
        {
            size_t hash = std::hash<const void*>()(key.geometry);
            for (size_t value : {std::hash<const void*>()(key.fallback), std::hash<const void*>()(key.triangles),
                                 size_t(key.bound) | size_t(key.instanced) << 1 | size_t(key.singleSided) << 2})
                hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
            return hash;
        }
    };
    struct TableResult {
        uint32_t offset = 0;
        bool cullsBackFaces = false;
    };
    std::unordered_map<TableKey, TableResult, TableKeyHash> tables;
    data.instances.reserve(placements.size());
    data.instanceTransforms.reserve(placements.size());
    for (int id : placements) {
        Geometry* geometry = scene.placedGeometry(id);
        if (!geometry) continue;
        const uint32_t prototype = builder.prototype(geometry);
        GpuPrototype const& proto = data.prototypes[prototype];
        if (proto.info.w == 0) continue;

        GpuInstance instance;
        instance.info.x = prototype;
        instance.info.w = uint32_t(id);
        instance.links = {~0u, ~0u, 0u, 0u};
        instance.emitters = {kInstanceNoEmitters, kInstanceNoObject, 0u, 0u};
        if (scene.lightLinking) {
            const auto masks = scene.linkMasks(id);
            instance.links.x = masks.first;
            instance.links.y = masks.second;
        }
        if (scene.isNeutralBackdrop(id)) instance.info.y |= kInstanceNeutralBackdrop;
        if (scene.isShadowCatcher(id)) instance.info.y |= kInstanceShadowCatcher;
        // Per-instance primvars: directory entries after the prototypes',
        // their value at an absolute offset (GpuInstance.links.z, .w).
        if (auto const* primvars = scene.instancePrimvars(id)) {
            instance.links.z = uint32_t(data.primvars.size());
            instance.links.w = uint32_t(primvars->values.size());
            for (auto const& value : primvars->values) {
                GpuPrimvar entry;
                entry.info = {0u, uint32_t(value.components), uint32_t(data.primvarValues.size()), 0u};
                data.primvarValues.insert(data.primvarValues.end(), value.value.begin(),
                                          value.value.begin() + value.components);
                data.primvars.push_back(entry);
                data.primvarNames.push_back(value.name);
            }
        }
        std::array<float, 12> transform;
        const bool instanced = scene.instanced(id);
        // Geometry flattened into world space keeps its object space among
        // the primvar values.
        if (PlacementTransform const* flattened = PlaceInstance(scene, id, instanced, instance, transform)) {
            const ObjectTransform o = ObjectTransformOf(*flattened);
            instance.emitters.y = uint32_t(data.primvarValues.size());
            for (int r = 0; r < 3; ++r)
                data.primvarValues.insert(data.primvarValues.end(), o.toWorld[r], o.toWorld[r] + 4);
            for (int r = 0; r < 3; ++r)
                data.primvarValues.insert(data.primvarValues.end(), o.toObject[r], o.toObject[r] + 4);
        }

        auto const* binding = scene.binding(id);
        const bool bound = binding != nullptr;
        const bool cullsTriangles = culling && proto.info.x == kProtoTriangles;
        const TableKey key{geometry, bound, bound ? binding->fallback : nullptr,
                           bound ? binding->triangles.storage() : nullptr, instanced,
                           cullsTriangles && scene.single_sided_placements.contains(id)};
        if (auto known = tables.find(key); known != tables.end()) {
            instance.info.z = known->second.offset;
            if (known->second.cullsBackFaces) instance.info.y |= kInstanceCullBackFaces;
            data.instances.push_back(instance);
            data.instanceTransforms.push_back(transform);
            continue;
        }

        // SceneManager::getMaterial for every primitive of the placement.
        const uint32_t primitives = proto.info.w;
        table.assign(primitives, 0);
        const unsigned instanceId = instanced ? unsigned(id) : RTC_INVALID_GEOMETRY_ID;
        // Runs of one material look its record up once.
        Material* runMaterial = nullptr;
        uint32_t runRecord = 0;
        bool run = false;
        for (uint32_t prim = 0; prim < primitives; ++prim) {
            Material* material = nullptr;
            bool resolved = false;
            if (binding) {
                if (Material* triangle = binding->triangles.at(size_t(prim))) {
                    material = triangle;
                    resolved = true;
                } else if (binding->fallback) {
                    material = binding->fallback;
                    resolved = true;
                }
            }
            if (!resolved) {
                try { material = geometry->getMaterial(prim, instanceId); }
                catch (std::exception const&) { material = nullptr; }
            }
            if (!run || material != runMaterial) {
                runRecord = builder.material(material);
                runMaterial = material;
                run = true;
            }
            table[prim] = runRecord;
        }
        // prism:geometry:honorDoubleSided: single-sided, non-transmissive triangles.
        bool cullsBackFaces = false;
        if (cullsTriangles) {
            for (uint32_t prim = 0; prim < primitives; ++prim) {
                if (!scene.culledBackFace(id, int(prim))) continue;
                table[prim] |= kPrimitiveCullBackFace;
                cullsBackFaces = true;
            }
        }
        if (cullsBackFaces) instance.info.y |= kInstanceCullBackFaces;
        instance.info.z = builder.primitiveMaterials(table);
        tables.emplace(key, TableResult{instance.info.z, cullsBackFaces});
        data.instances.push_back(instance);
        data.instanceTransforms.push_back(transform);
    }
    if (std::any_of(data.mdlMaterials.begin(), data.mdlMaterials.end(),
                    [](Material const* material) { return material->hairBsdf(); }))
        WarnHairOnSurfaces(scene);

    BuildEnvironment(scene.environment, builder, data);
    data.lightLinking = scene.lightLinking;
    for (auto const& light : scene.lights) data.shadowLinks |= scene.lightLinking && light.shadowLinkBit != 0u;

    LightTable lights = BuildLightTable(scene);
    data.lightSceneRadius = LightSceneRadius(scene);
    data.mnee = MneeSceneEnabled(scene, &lights);
    data.causticPass = causticPass && CausticPassSceneEnabled(scene, &lights) && BuildCausticAlias(lights);
    if (data.causticPass) data.causticSun = TracesCausticSuns(lights);
    else ClearCausticBoxes(lights);
    data.analyticLights = lights.analyticCount;
    data.lightLobes = lights.lobes;
    data.samplingOptions = SamplingOptions(scene, lights);
    data.transparentBackground = scene.transparentBackground();
    data.backgroundLight = lights.backgroundLight;
    GpuLights target{data.lights, data.lightAlias, data.materials, data.instances, data.primitiveMaterials};
    ApplyLightTable(lights, target, [&](std::shared_ptr<const prism::TextureResource> const& resource) {
        return builder.image(resource);
    }, [&](Material const* material) { return builder.materialIndex(material); });
    // The caustic pass's alias table after everything else of the light alias buffer.
    if (data.causticPass) {
        data.causticAliasOffset = uint32_t(data.lightAlias.size());
        data.causticAliasCount = uint32_t(lights.causticAlias.size());
        data.causticMass = lights.causticMass;
        data.causticAim = CausticAimMode() != CausticAim::Off;
        data.lightAlias.insert(data.lightAlias.end(), lights.causticAlias.begin(), lights.causticAlias.end());
    }
    // MNEE's glass boxes after that. The host places a blurring render's
    // instances and vertices at each pass's instant, so scenes with motion
    // data test no boxes.
    if (data.mnee && !data.motion) {
        const MneeGlassBounds glass = MneeGlassBoxes(scene);
        if (glass.complete) {
            data.mneeBoxes = true;
            data.mneeBoxOffset = uint32_t(data.lightAlias.size());
            data.mneeBoxCount = uint32_t(glass.boxes.size());
            for (auto const& box : glass.boxes) {
                data.lightAlias.push_back({box[0], box[1], box[2], 0.0f});
                data.lightAlias.push_back({box[3], box[4], box[5], 0.0f});
            }
        }
    }
    for (uint32_t i = 0; i < data.materials.size(); ++i)
        if (auto const* material = builder.materialAt(i)) data.materialIndices.emplace(material, i);
    data.mdlTextures.resize(1);
    return data;
}

void SetCausticAim(GpuSceneData& data, std::vector<float4> const& targets)
{
    data.causticAimKnown = true;
    data.causticPathsPerSample = CausticPathsPerSample(data.lights, targets);
    if (targets.empty()) return;
    data.causticAimOffset = uint32_t(data.lightAlias.size());
    data.lightAlias.insert(data.lightAlias.end(), targets.begin(), targets.end());
    // The discs of distant lights: their share scales these lights' part of the
    // choice, which both ends of a path read. The table takes the place of the
    // one without a list, of the same lights.
    if (asuint(targets[0].w) == 0u) return;
    const CausticChoice choice = ChooseCausticLights(data.lights, targets);
    data.causticAliasCount = uint32_t(std::min<size_t>(choice.alias.size(), data.causticAliasCount));
    std::copy_n(choice.alias.begin(), data.causticAliasCount, data.lightAlias.begin() + data.causticAliasOffset);
    data.causticMass = choice.mass;
}

std::optional<GpuMoves> MoveGpuInstances(SceneManager& scene, GpuSceneData& data, std::vector<int> const& placements)
{
    // Light records of emitters and MNEE's glass boxes are in world space; a
    // blurring render places its instances per pass.
    if (data.motion || data.mnee || data.causticPass || scene.hasMotion()) return std::nullopt;
    GpuMoves moves;
    // Distant lights and domes weigh their power with the scene's bounds: a
    // move that changes them makes the light table again, when it holds
    // analytic lights alone.
    const float radius = LightSceneRadius(scene);
    std::vector<LightRecord> lightRecords;
    std::vector<float4> lightAlias;
    if (radius != data.lightSceneRadius) {
        LightTable lights = BuildLightTable(scene);
        if (lights.records.size() != lights.analyticCount || !lights.emitters.empty() ||
            !lights.varyingEmitters.empty() || !lights.sphereEmitters.empty() ||
            lights.analyticCount != data.analyticLights || lights.lobes != data.lightLobes ||
            SamplingOptions(scene, lights) != data.samplingOptions || MneeSceneEnabled(scene, &lights) ||
            CausticPassSceneEnabled(scene, &lights))
            return std::nullopt;
        ClearCausticBoxes(lights);
        bool imaged = true;
        GpuLights target{lightRecords, lightAlias, data.materials, data.instances, data.primitiveMaterials};
        ApplyLightTable(lights, target, [&](std::shared_ptr<const prism::TextureResource> const& resource) -> uint32_t {
            for (uint32_t i = 0; i < data.images.size(); ++i)
                if (data.images[i] == resource) return i;
            imaged = false;
            return kImageNone;
        }, [](Material const*) -> std::optional<uint32_t> { return std::nullopt; });
        if (!imaged) return std::nullopt;
        moves.lights = true;
    }
    std::vector<uint32_t>& records = moves.records;
    for (int id : placements) {
        // The records are in placement order (BuildGpuScene).
        auto found = std::lower_bound(data.instances.begin(), data.instances.end(), uint32_t(id),
                                      [](GpuInstance const& i, uint32_t v) { return i.info.w < v; });
        if (found == data.instances.end() || found->info.w != uint32_t(id) ||
            !scene.placementTransform(id) || !scene.instanced(id))
            return std::nullopt;
        GpuInstance& instance = *found;
        if (instance.emitters.x != kInstanceNoEmitters) return std::nullopt;
        const uint32_t primitives = data.prototypes[instance.info.x].info.w;
        for (uint32_t p = 0; p < primitives; ++p)
            if (data.materials[data.primitiveMaterials[instance.info.z + p] & kPrimitiveMaterialMask].emitter.x != 0.0f)
                return std::nullopt;
        records.push_back(uint32_t(found - data.instances.begin()));
    }
    for (uint32_t record : records) {
        GpuInstance& instance = data.instances[record];
        GpuInstance placed;
        PlaceInstance(scene, int(instance.info.w), true, placed, data.instanceTransforms[record]);
        constexpr uint32_t flags = kInstancePlacement | kInstanceMirrored;
        instance.info.y = (instance.info.y & ~flags) | (placed.info.y & flags);
        for (int c = 0; c < 3; ++c) {
            instance.normalColumns[c] = placed.normalColumns[c];
            instance.tangentColumns[c] = placed.tangentColumns[c];
        }
    }
    if (moves.lights) {
        data.lights = std::move(lightRecords);
        data.lightAlias = std::move(lightAlias);
        data.lightSceneRadius = radius;
    }
    // Measured where the glass stands.
    if (data.transparentBackground) data.backgroundLight = BuildLightTable(scene).backgroundLight;
    return moves;
}

void ApplyLightTable(LightTable const& lights, GpuLights target,
                     std::function<uint32_t(std::shared_ptr<const prism::TextureResource> const&)> const& image,
                     std::function<std::optional<uint32_t>(Material const*)> const& materialIndex)
{
    target.lights = lights.records;
    target.lightAlias = lights.alias;
    for (auto& record : target.lights) {
        if ((record.info.y & kLightTextured) == 0u) continue;
        auto const* texture = dynamic_cast<ImageTexture<Color3> const*>(lights.textures[record.info.z].get());
        record.info.z = texture ? image(texture->resource) : kImageNone;
    }
    for (auto const& [material, emitter] : lights.emitters)
        if (auto index = materialIndex(material))
            target.materials[*index].emitter = {emitter.pdfArea, emitter.twoSided ? 1.0f : 0.0f, 0.0f, 0.0f};
    // Varying emitters: their records name the instance instead of the
    // placement, and instances find their per-primitive densities after the
    // primitive material tables.
    if (!lights.varyingEmitters.empty()) {
        std::unordered_map<uint32_t, uint32_t> instanceOf;
        for (uint32_t i = 0; i < target.instances.size(); ++i) instanceOf.emplace(target.instances[i].info.w, i);
        for (auto& record : target.lights) {
            if (record.info.x != kLightTriangle || (record.info.y & kLightVaryingEmission) == 0u) continue;
            auto found = instanceOf.find(asuint(record.p0.w));
            if (found != instanceOf.end()) record.p0.w = asfloat(found->second);
            else record.info.y &= ~kLightVaryingEmission; // no instance (cannot happen): emits nothing
        }
        for (auto const& [placement, densities] : lights.varyingEmitters) {
            auto found = instanceOf.find(uint32_t(placement));
            if (found == instanceOf.end() || densities.empty()) continue;
            target.instances[found->second].emitters.x = uint32_t(target.primitiveMaterials.size());
            for (float density : densities) target.primitiveMaterials.push_back(asuint(density));
        }
    }
    // Emissive spheres (prism:paths:emissiveSphereNee): sphere instances list
    // each primitive's light record the same way (GpuBackend::emitterSphere).
    if (!lights.sphereEmitters.empty()) {
        std::unordered_map<uint32_t, uint32_t> instanceOf;
        for (uint32_t i = 0; i < target.instances.size(); ++i) instanceOf.emplace(target.instances[i].info.w, i);
        std::vector<int> placements;
        for (auto const& [placement, records] : lights.sphereEmitters) placements.push_back(placement);
        std::sort(placements.begin(), placements.end());
        for (int placement : placements) {
            auto const& records = lights.sphereEmitters.at(placement);
            auto found = instanceOf.find(uint32_t(placement));
            if (found == instanceOf.end() || records.empty()) continue;
            target.instances[found->second].emitters.x = uint32_t(target.primitiveMaterials.size());
            for (uint32_t record : records) target.primitiveMaterials.push_back(record);
        }
    }
}

void ApplyMdlShaderCode(GpuSceneData& data, MdlShaderCode const& code)
{
    data.mediumScattering = code.mediumScattering;
    for (auto& material : data.materials) {
        if (material.info.x != kMaterialMdl) continue;
        auto const& record = code.materials.at(material.info.y);
        if (!code.success || !record.valid) {
            material.info.x = kMaterialInvalid;
            continue;
        }
        material.info.y = record.program;
        material.info.z = record.argBlockOffset;
        // Per-program layout: the program's read-only data and tables.
        material.textures = {record.roDataOffset, record.textureTable, record.stringTable, 0u};
        if (record.reflectionOnly) material.info.w |= kMaterialReflectionOnly;
        if (record.refractionOnly) material.info.w |= kMaterialRefractionOnly;
        if (record.setsNormals) material.info.w |= kMaterialSetsNormals;
        if (record.dispersive) material.info.w |= kMaterialDispersive;
        if (record.thinWall) material.info.w |= kMaterialThinWall;
        if (record.mayMatchIndex) material.info.w |= kMaterialMayMatchIndex;
        // Only scenes that run manifold next-event estimation mark smooth
        // glass, so the others upload the same materials as without it.
        if (data.mnee && record.smoothGlassIor > 0.0f) {
            material.info.w |= kMaterialSmoothGlass;
            material.textures2.x = std::bit_cast<uint32_t>(record.smoothGlassIor);
        }
        if (data.mnee && record.diffuseEmission) material.info.w |= kMaterialDiffuseEmission;
        // Likewise smooth lobes, only in scenes that run the caustic pass.
        if (data.causticPass && record.smoothLobes) {
            material.info.w |= kMaterialSmoothLobes;
            material.textures2.y = std::bit_cast<uint32_t>(record.smoothRefractionIor);
            material.textures2.z = std::bit_cast<uint32_t>(record.smoothRefractionDispersion);
        }
        if (record.constantCutout) {
            material.info.w |= kMaterialConstantCutout;
            material.params.w = *record.constantCutout;
        }
    }
    // Instances whose every material always blocks shadow rays. The answer
    // depends on the prototype and the instance's primitive material table
    // only: instances that share a table (BuildGpuScene builds one per
    // geometry and binding) are scanned once.
    data.hasCutouts = false;
    std::unordered_map<uint64_t, bool> opaqueTables;
    for (auto& instance : data.instances) {
        const uint64_t table = (uint64_t(instance.info.x) << 32) | instance.info.z;
        auto [known, first] = opaqueTables.try_emplace(table, true);
        if (first) {
            const uint32_t primitives = data.prototypes[instance.info.x].info.w;
            bool opaque = true;
            for (uint32_t p = 0; p < primitives && opaque; ++p)
                opaque = AlwaysBlocksShadows(
                    data.materials[data.primitiveMaterials[instance.info.z + p] & kPrimitiveMaterialMask]);
            known->second = opaque;
        }
        bool opaque = known->second;
        if (data.shadowLinks && instance.links.y != ~0u) opaque = false;
        if (opaque) instance.info.y |= kInstanceOpaque;
        else data.hasCutouts = true;
    }

    // Named primvars answer the scene data lookups of their name.
    std::unordered_map<std::string, uint32_t> stringIds;
    for (size_t i = 1; i < code.stringConstants.size(); ++i)
        if (!code.stringConstants[i].empty()) stringIds.emplace(code.stringConstants[i], uint32_t(i));
    for (size_t i = 0; i < data.primvars.size(); ++i) {
        auto found = stringIds.find(data.primvarNames[i]);
        data.primvars[i].info.x = found != stringIds.end() ? found->second : 0u;
    }

    data.mdlTextures.assign(1, GpuMdlTexture{});
    data.mdlTiles.clear();
    data.bsdfData.clear();
    std::unordered_map<const void*, uint32_t> images;
    for (uint32_t i = 0; i < data.images.size(); ++i) images.emplace(data.images[i].get(), i);
    auto image = [&](std::shared_ptr<const prism::TextureResource> const& resource) {
        auto [found, inserted] = images.emplace(resource.get(), uint32_t(data.images.size()));
        if (inserted) data.images.push_back(resource);
        return found->second;
    };
    for (size_t t = 1; t < code.textures.size(); ++t) {
        auto const& texture = code.textures[t];
        GpuMdlTexture record;
        if (texture.kind == MdlTexture::Kind::Image && !texture.tiles.empty()) {
            int uMin = texture.tiles.front().first.first, uMax = uMin;
            int vMin = texture.tiles.front().first.second, vMax = vMin;
            for (auto const& [tile, resource] : texture.tiles) {
                uMin = std::min(uMin, tile.first); uMax = std::max(uMax, tile.first);
                vMin = std::min(vMin, tile.second); vMax = std::max(vMax, tile.second);
            }
            // The table spans the tiles' bounding box: tile numbers far apart
            // (scene input) would allocate without bound. UDIMs span at most
            // 10 x 900 tiles; a larger box leaves the texture missing.
            const int64_t uSpan = int64_t(uMax) - uMin + 1, vSpan = int64_t(vMax) - vMin + 1;
            constexpr int64_t kMaxTiles = int64_t(1) << 20;
            if (uSpan > kMaxTiles || vSpan > kMaxTiles || uSpan * vSpan > kMaxTiles) {
                data.mdlTextures.push_back(record);
                continue;
            }
            const uint32_t uCount = uint32_t(uSpan), vCount = uint32_t(vSpan);
            record.info = {kMdlTextureImage, uint32_t(data.mdlTiles.size()),
                           uint32_t(uMin), uint32_t(vMin)};
            record.info2 = {uCount, vCount, texture.tiled ? 1u : 0u, 0u};
            const size_t first = data.mdlTiles.size();
            data.mdlTiles.resize(first + size_t(uCount) * vCount, kTileMissing);
            for (auto const& [tile, resource] : texture.tiles)
                data.mdlTiles[first + size_t(tile.second - vMin) * uCount + (tile.first - uMin)] =
                    image(resource);
        } else if (texture.kind == MdlTexture::Kind::BsdfData && texture.values) {
            record.info = {kMdlTextureBsdfData, uint32_t(data.bsdfData.size()),
                           uint32_t(texture.width), uint32_t(texture.height)};
            record.info2 = {uint32_t(texture.depth), uint32_t(texture.components), 0u, 0u};
            data.bsdfData.insert(data.bsdfData.end(), texture.values,
                texture.values + texture.width * texture.height * texture.depth * texture.components);
        }
        data.mdlTextures.push_back(record);
    }
}

} // namespace prism::device::gpu
