// glTFMesh: a glTF file's nodes, materials, geometry, lights and cameras
// (gltf_scene.h).
#include "gltf/gltf_scene.h"
#include "core/scene_file_loader.h"
#include "material/program/texcoord_sets.h"

#include <limits>

glTFMesh::glTFMesh(const std::filesystem::path &file_path, bool materialx,
         prism::MaterialSettings materialSettings, const std::string &variant)
    : m_path(file_path), m_materials(std::move(materialSettings))
{
    if (!m_materials.color) throw std::invalid_argument("glTFMesh needs a colour management");
    tinygltf::TinyGLTF loader;
    // Materials read the encoded image files (materialized into the
    // cache); pixels are never decoded here. The bytes are kept as they are,
    // without tinygltf's header probe, which knows neither KTX2 nor WebP.
    loader.SetImageLoader([](tinygltf::Image* image, const int, std::string*, std::string*, int, int,
                             const unsigned char* bytes, int size, void*) {
        image->width = image->height = image->component = image->bits = image->pixel_type = -1;
        image->image.assign(bytes, bytes + size);
        return true;
    }, nullptr);
    std::string err, warn;
    const bool ret = prism::SceneFileExtension(file_path) == ".glb"
        ? loader.LoadBinaryFromFile(&m_model, &err, &warn, prism::Utf8(file_path))
        : loader.LoadASCIIFromFile(&m_model, &err, &warn, prism::Utf8(file_path));
    if (!warn.empty()) std::cout << "Warning: " << warn << std::endl;
    if (!err.empty()) std::cout << "Error: " << err << std::endl;
    if (!ret) throw std::runtime_error("Failed to parse glTF file: " + prism::Utf8(file_path));

    m_variant = findVariant(variant);

    // Material extensions warn per material (with what renders instead); the
    // others once for the file.
    for (auto const& extension : prism::gltf::UnsupportedExtensions(m_model)) {
        const bool onMaterial = std::any_of(m_model.materials.begin(), m_model.materials.end(),
            [&](const tinygltf::Material& m) { return m.extensions.contains(extension); });
        if (onMaterial) continue;
        const bool required = std::find(m_model.extensionsRequired.begin(), m_model.extensionsRequired.end(),
                                        extension) != m_model.extensionsRequired.end();
        std::cerr << "PrismRT glTF: extension " << extension << " is not supported; ignored"
                  << (required ? " (the file requires it, so it may render incorrectly)" : "") << "\n";
    }

    // Process scene hierarchy and calculate node transforms
    processSceneNodes(m_model);

    // Materials first: the geometry's texture coordinates follow
    // the convention of the material drawn with them.
    buildMaterials(materialx);

    buildGeometry();
    collectLightsAndCameras();
    for (auto const& [mode, count] : m_skippedModes)
        std::cerr << "PrismRT glTF: primitive mode " << modeName(mode) << " is not supported (" << count
                  << " primitive" << (count == 1 ? "" : "s") << "); skipped\n";
    size_t prototypeTriangles = 0;
    for (auto const& prototype : m_prototypes) prototypeTriangles += prototype->indices.size() / 3;
    std::cout << "glTF: " << vertices.size() << " vertices, " << indices.size() / 3 << " triangles, "
              << m_sources.size() << " material(s)";
    if (!m_prototypes.empty())
        std::cout << "; " << m_prototypes.size() << " mesh(es) of " << prototypeTriangles
                  << " triangles placed " << m_placements.size() << " times";
    std::cout << "\n";
    // Encoded and decoded images are no longer needed.
    m_model = tinygltf::Model();
}

int glTFMesh::findVariant(const std::string& name) const
{
    if (name.empty()) return -1;
    std::vector<std::string> names;
    auto found = m_model.extensions.find("KHR_materials_variants");
    if (found != m_model.extensions.end() && found->second.Has("variants")) {
        const tinygltf::Value& variants = found->second.Get("variants");
        for (size_t i = 0; i < variants.ArrayLen(); ++i) {
            const tinygltf::Value& entry = variants.Get(int(i));
            names.push_back(entry.Has("name") ? entry.Get("name").Get<std::string>() : std::string());
        }
    }
    for (size_t i = 0; i < names.size(); ++i)
        if (names[i] == name) return int(i);
    std::string message = "glTF variant '" + name + "' not found in " + prism::Utf8(m_path) + "; ";
    if (names.empty()) throw std::runtime_error(message + "the file has no material variants");
    message += "available variants: ";
    for (size_t i = 0; i < names.size(); ++i) message += (i ? ", '" : "'") + names[i] + "'";
    throw std::runtime_error(message);
}

int glTFMesh::primitiveMaterial(const tinygltf::Model& model, const tinygltf::Primitive& primitive) const
{
    int material = primitive.material;
    auto found = primitive.extensions.find("KHR_materials_variants");
    if (m_variant >= 0 && found != primitive.extensions.end() && found->second.Has("mappings")) {
        const tinygltf::Value& mappings = found->second.Get("mappings");
        for (size_t i = 0; i < mappings.ArrayLen(); ++i) {
            const tinygltf::Value& mapping = mappings.Get(int(i));
            if (!mapping.Has("material") || !mapping.Has("variants")) continue;
            const tinygltf::Value& variants = mapping.Get("variants");
            for (size_t v = 0; v < variants.ArrayLen(); ++v)
                if (variants.Get(int(v)).GetNumberAsInt() == m_variant) material = mapping.Get("material").GetNumberAsInt();
        }
    }
    return material < int(model.materials.size()) ? material : -1;
}

void glTFMesh::buildMaterials(bool materialx)
{
    // The materials primitives draw with (-1: the glTF default
    // material), and whether one of them has vertex colours.
    std::map<int, bool> used;
    for (auto const& mesh : m_model.meshes)
        for (auto const& primitive : mesh.primitives) {
            if (!isTriangleMode(primitive.mode)) continue;
            const int material = primitiveMaterial(m_model, primitive);
            used[material] = used[material] || primitive.attributes.contains("COLOR_0");
        }
    if (!materialx) {
        for (auto const& [m, vertexColor] : used) useErrorMaterial(m, "no MDL context or MaterialX libraries");
        return;
    }

    const auto start = std::chrono::steady_clock::now();
    const std::filesystem::path cache = m_materials.cacheDirectory / "materials";
    std::set<std::string> documents;
    std::set<std::string> warned;
    size_t reused = 0;
    unsigned texcoordSets = 0;
    bool color0 = false;
    for (auto const& [m, vertexColor] : used) {
        std::optional<prism::MaterialDesc> material;
        std::string failure;
        // Textures the conversion cannot use name this material (strict mode).
        prism::logging::ProblemScope problemScope(materialLabel(m));
        try {
            prism::gltf::MaterialConversionOptions options;
            options.vertexColor = vertexColor;
            options.imageFile = [&](int image) { return imageFile(image, cache); };
            options.fromLinearRec709 = [colors = m_materials.color](std::array<float, 3> c) {
                const Float3 w = colors->FromRec709(Float3(c[0], c[1], c[2]));
                return std::array<float, 3>{w.x(), w.y(), w.z()};
            };
            options.workingSpace = m_materials.color->materialXSpace();
            auto conversion = prism::gltf::ConvertGltfMaterial(m_model, m, options);
            for (auto const& warning : conversion.warnings)
                if (warned.insert(warning).second) std::cerr << "PrismRT glTF: " << warning << "\n";
            const std::string xml = MaterialX::writeToXmlString(conversion.document);
            // Equal documents publish to one file, which the loader
            // adds once.
            const auto path = prism::materialx::PublishMaterialXDocument(xml, cache, "gltf_");
            if (!documents.insert(prism::Utf8(path)).second) ++reused;
            material.emplace();
            material->kind = prism::MaterialDesc::Kind::MaterialXFile;
            material->path = prism::Utf8(path);
            material->materialName = prism::gltf::kMaterialName;
            // Textures resolve beside the cached documents (as for USD).
            material->searchPath = prism::Utf8(cache);
            material->name = materialLabel(m);
            texcoordSets |= conversion.texcoordSets;
            color0 = color0 || conversion.usesVertexColor;
        } catch (const std::exception& error) {
            failure = error.what();
        }
        if (material) {
            m_sources[m].desc = std::move(material);
            ++m_materialxCount;
        } else {
            useErrorMaterial(m, failure);
        }
    }
    for (int set = 1; set < prism::gltf::kMaxTexcoordSets; ++set)
        if (texcoordSets & (1u << unsigned(set)))
            addPrimvar(prism::gltf::TexcoordPrimvar(set).c_str(), 2, &m_texcoordOffsets[size_t(set)]);
    if (color0) addPrimvar(prism::gltf::kColor0Primvar, 4, &m_color0Offset);
    std::cout << "glTF: " << m_materialxCount << " MaterialX material(s) (" << documents.size()
              << " documents, " << reused << " reused), " << m_errorCount << " failed to convert, in "
              << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << " s\n";
}

void glTFMesh::useErrorMaterial(int m, const std::string& reason)
{
    std::cerr << "PrismRT glTF: material " << materialLabel(m) << " failed to load ("
              << (reason.empty() ? std::string("unknown error") : reason)
              << "); rendering it with the magenta error material\n";
    m_sources[m].failure = reason.empty() ? std::string("unknown error") : reason;
    {
        // The loader names the error material "glTF material <index>".
        prism::logging::ProblemScope problemScope("glTF material " + std::to_string(m));
        prism::logging::ReportProblem("", "failed to load (" + m_sources[m].failure + ")");
    }
    ++m_errorCount;
}

void glTFMesh::addPrimvar(const char* name, int components, int* offset)
{
    *offset = primvarStride;
    // TEXCOORD_k is the mesh's texture coordinate set k.
    primvars.push_back({name, components, primvarStride,
                        components == 2 ? prism::material::TexcoordSetOfPrimvar(name) : -1});
    primvarStride += components;
}

std::string glTFMesh::materialLabel(int m) const
{
    return m >= 0 ? std::to_string(m) + " '" + m_model.materials[size_t(m)].name + "'" : "(default)";
}

std::string glTFMesh::imageFile(int index, const std::filesystem::path& cache)
{
    if (auto found = m_imageFiles.find(index); found != m_imageFiles.end()) return found->second;
    std::string name;
    const tinygltf::Image& image = m_model.images[size_t(index)];
    if (!image.image.empty()) {
        std::string extension = image.mimeType == "image/jpeg" ? ".jpg"
            : image.mimeType == "image/png" ? ".png" : image.mimeType == "image/webp" ? ".webp"
            : image.mimeType == "image/ktx2" ? ".ktx2" : "";
        if (extension.empty() && !image.uri.empty() && image.uri.rfind("data:", 0) != 0)
            extension = prism::Utf8(prism::Utf8Path(image.uri).extension());
        auto resource = prism::materialx::PublishMaterialResourceBytes(
            reinterpret_cast<const char*>(image.image.data()), image.image.size(),
            extension.empty() ? ".bin" : extension, cache);
        name = prism::Utf8Generic(resource->path.filename());
    }
    m_imageFiles.emplace(index, name);
    return name;
}

void glTFMesh::finishMesh(Mesh& g)
{
    if (std::all_of(g.single_sided.begin(), g.single_sided.end(), [](uint8_t s) { return s != 0; })) {
        g.single_sided_all = !g.single_sided.empty();
        g.single_sided.clear();
    } else if (std::none_of(g.single_sided.begin(), g.single_sided.end(), [](uint8_t s) { return s != 0; })) {
        g.single_sided.clear();
    }
    finishTangents(g);
}

void glTFMesh::buildGeometry()
{
    const size_t meshCount = m_model.meshes.size();
    auto meshOf = [&](size_t node) {
        const int mesh = m_model.nodes[node].mesh;
        return m_reachable[node] && mesh >= 0 && mesh < int(meshCount) ? mesh : -1;
    };
    std::map<int, size_t> uses;
    for (size_t node = 0; node < m_model.nodes.size(); ++node)
        if (meshOf(node) >= 0 && !NodeFrame(nodeTransforms[node]).mirrored) ++uses[meshOf(node)];
    std::map<int, size_t> prototypeOf;
    for (auto const& [mesh, count] : uses) {
        if (count < 2) continue;
        auto prototype = std::make_shared<Mesh>();
        prototype->primvars = primvars;
        prototype->primvarStride = primvarStride;
        TransformMatrix identity;
        processMeshPrimitives(m_model, m_model.meshes[size_t(mesh)], identity, *prototype);
        finishMesh(*prototype);
        if (prototype->indices.empty()) continue;
        prototypeOf[mesh] = m_prototypes.size();
        m_prototypes.push_back(std::move(prototype));
    }
    for (size_t node = 0; node < m_model.nodes.size(); ++node) {
        const int mesh = meshOf(node);
        if (mesh < 0) continue;
        auto found = prototypeOf.find(mesh);
        if (found != prototypeOf.end() && !NodeFrame(nodeTransforms[node]).mirrored)
            m_placements.push_back({found->second, nodeTransforms[node]});
        else
            processMeshPrimitives(m_model, m_model.meshes[size_t(mesh)], nodeTransforms[node], *this);
    }
    finishMesh(*this);
}

void glTFMesh::collectLightsAndCameras()
{
    for (size_t n = 0; n < m_model.nodes.size(); ++n) {
        if (!m_reachable[n]) continue;
        const tinygltf::Node& node = m_model.nodes[n];
        if (node.light >= 0 && node.light < int(m_model.lights.size())) {
            const tinygltf::Light& source = m_model.lights[size_t(node.light)];
            LightNode light;
            light.name = !source.name.empty() ? source.name : node.name;
            light.type = source.type;
            for (size_t c = 0; c < 3 && c < source.color.size(); ++c) light.color[c] = float(source.color[c]);
            light.intensity = float(source.intensity);
            light.range = float(source.range);
            light.innerConeAngle = float(source.spot.innerConeAngle);
            light.outerConeAngle = float(source.spot.outerConeAngle);
            light.world = nodeTransforms[n];
            m_lights.push_back(std::move(light));
        }
        if (node.camera >= 0 && node.camera < int(m_model.cameras.size())) {
            const tinygltf::Camera& source = m_model.cameras[size_t(node.camera)];
            CameraNode camera;
            camera.name = !source.name.empty() ? source.name : node.name;
            camera.index = node.camera;
            camera.perspective = source.type != "orthographic";
            camera.yfov = float(source.perspective.yfov);
            camera.aspectRatio = float(source.perspective.aspectRatio);
            camera.xmag = float(source.orthographic.xmag);
            camera.ymag = float(source.orthographic.ymag);
            camera.znear = float(camera.perspective ? source.perspective.znear : source.orthographic.znear);
            camera.zfar = float(camera.perspective ? source.perspective.zfar : source.orthographic.zfar);
            camera.world = nodeTransforms[n];
            m_cameraNodes.push_back(std::move(camera));
        }
    }
}

bool glTFMesh::isTriangleMode(int mode)
{
    return mode < 0 || mode == TINYGLTF_MODE_TRIANGLES || mode == TINYGLTF_MODE_TRIANGLE_STRIP ||
           mode == TINYGLTF_MODE_TRIANGLE_FAN;
}

const char* glTFMesh::modeName(int mode)
{
    switch (mode) {
    case TINYGLTF_MODE_POINTS: return "POINTS";
    case TINYGLTF_MODE_LINE: return "LINES";
    case TINYGLTF_MODE_LINE_LOOP: return "LINE_LOOP";
    case TINYGLTF_MODE_LINE_STRIP: return "LINE_STRIP";
    default: return "(unknown)";
    }
}

void glTFMesh::processSceneNodes(const tinygltf::Model& model) {
    nodeTransforms.resize(model.nodes.size());
    m_reachable.assign(model.nodes.size(), 0);
    for (size_t i = 0; i < model.nodes.size(); ++i)
        nodeTransforms[i].identity();
    const int sceneIndex = model.defaultScene >= 0 ? model.defaultScene : 0;
    if (sceneIndex < int(model.scenes.size())) {
        for (int nodeIndex : model.scenes[size_t(sceneIndex)].nodes) {
            TransformMatrix parentTransform;  // Identity for root nodes
            processNode(model, nodeIndex, parentTransform);
        }
    } else {
        std::cout << "Warning: No valid scene found!" << std::endl;
    }
}

void glTFMesh::processNode(const tinygltf::Model& model, int nodeIndex, const TransformMatrix& parentTransform) {
    // Depth first, in the file's order, with an explicit stack: a file's
    // hierarchy can be as deep as it has nodes. A node's parent is visited
    // before it, so its transform is final when the node reads it.
    struct Pending { int node, parent; };
    std::vector<Pending> stack{{nodeIndex, -1}};
    while (!stack.empty()) {
        const Pending pending = stack.back();
        stack.pop_back();
        if (pending.node < 0 || pending.node >= int(model.nodes.size())) continue;
        if (m_reachable[size_t(pending.node)]) continue;  // a node has one parent
        m_reachable[size_t(pending.node)] = 1;
        const tinygltf::Node& node = model.nodes[size_t(pending.node)];
        TransformMatrix localTransform;
        getNodeTransform(node, localTransform);
        TransformMatrix& transform = nodeTransforms[size_t(pending.node)];
        transform = pending.parent < 0 ? parentTransform : nodeTransforms[size_t(pending.parent)];
        transform.multiply(localTransform);
        for (auto child = node.children.rbegin(); child != node.children.rend(); ++child)
            stack.push_back({*child, pending.node});
    }
}

void glTFMesh::getNodeTransform(const tinygltf::Node& node, TransformMatrix& transform) {
    transform.identity();
    if (node.matrix.size() == 16) {
        // glTF uses column-major, we need row-major
        float* m = transform.getMatrix();
        for (int row = 0; row < 4; ++row)
            for (int col = 0; col < 4; ++col)
                m[row * 4 + col] = static_cast<float>(node.matrix[col * 4 + row]);
    } else {
        // glTF specifies T * R * S
        if (node.translation.size() == 3)
            transform.translate(float(node.translation[0]), float(node.translation[1]), float(node.translation[2]));
        if (node.rotation.size() == 4)
            applyQuaternionRotation(transform, float(node.rotation[0]), float(node.rotation[1]),
                                    float(node.rotation[2]), float(node.rotation[3]));
        if (node.scale.size() == 3)
            transform.scale(float(node.scale[0]), float(node.scale[1]), float(node.scale[2]));
    }
}

void glTFMesh::applyQuaternionRotation(TransformMatrix& transform, float x, float y, float z, float w) {
    TransformMatrix rotMatrix;
    float* m = rotMatrix.getMatrix();
    float xx = x * x, yy = y * y, zz = z * z;
    float xy = x * y, xz = x * z, yz = y * z;
    float wx = w * x, wy = w * y, wz = w * z;
    m[0] = 1 - 2 * (yy + zz);   m[1] = 2 * (xy - wz);       m[2] = 2 * (xz + wy);       m[3] = 0;
    m[4] = 2 * (xy + wz);       m[5] = 1 - 2 * (xx + zz);   m[6] = 2 * (yz - wx);       m[7] = 0;
    m[8] = 2 * (xz - wy);       m[9] = 2 * (yz + wx);       m[10] = 1 - 2 * (xx + yy);  m[11] = 0;
    m[12] = 0;                  m[13] = 0;                  m[14] = 0;                  m[15] = 1;
    transform.multiply(rotMatrix);
}

bool glTFMesh::isIndexComponentType(int type)
{
    return type == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE || type == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT ||
           type == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT;
}

bool glTFMesh::isAttributeComponentType(int type)
{
    return isIndexComponentType(type) || type == TINYGLTF_COMPONENT_TYPE_BYTE ||
           type == TINYGLTF_COMPONENT_TYPE_SHORT || type == TINYGLTF_COMPONENT_TYPE_FLOAT;
}

const tinygltf::BufferView* glTFMesh::bufferView(const tinygltf::Model& model, int index)
{
    if (index < 0 || index >= int(model.bufferViews.size())) return nullptr;
    const tinygltf::BufferView& bv = model.bufferViews[size_t(index)];
    if (bv.buffer < 0 || bv.buffer >= int(model.buffers.size())) return nullptr;
    return &bv;
}

bool glTFMesh::viewData(const tinygltf::Model& model, int view, size_t byteOffset, size_t stride,
                     size_t elements, size_t elementSize, const unsigned char** data)
{
    const tinygltf::BufferView* bv = bufferView(model, view);
    if (!bv) return false;
    const size_t size = model.buffers[size_t(bv->buffer)].data.size();
    if (bv->byteOffset > size || byteOffset > size - bv->byteOffset) return false;
    const size_t begin = bv->byteOffset + byteOffset;
    if (elements > 0) {
        if (elementSize > size - begin) return false;
        if (stride > 0 && elements - 1 > (size - begin - elementSize) / stride) return false;
    }
    *data = model.buffers[size_t(bv->buffer)].data.data() + begin;
    return true;
}

bool glTFMesh::readAccessor(const tinygltf::Model& model, int index, int components, std::vector<float>* out)
{
    if (index < 0 || index >= int(model.accessors.size())) return false;
    const tinygltf::Accessor& accessor = model.accessors[size_t(index)];
    const int available = tinygltf::GetNumComponentsInType(uint32_t(accessor.type));
    const int componentSize = tinygltf::GetComponentSizeInBytes(uint32_t(accessor.componentType));
    if (available <= 0 || componentSize <= 0 || !isAttributeComponentType(accessor.componentType)) {
        std::cerr << "PrismRT glTF: accessor " << index << " has an unsupported type; ignored\n";
        return false;
    }
    const size_t count = accessor.count;
    auto decode = [&](const unsigned char* element, float* target) {
        for (int c = 0; c < std::min(available, components); ++c) {
            const unsigned char* p = element + size_t(c) * size_t(componentSize);
            float value = 0.0f;
            switch (accessor.componentType) {
            case TINYGLTF_COMPONENT_TYPE_FLOAT: std::memcpy(&value, p, 4); break;
            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE:
                value = accessor.normalized ? *p / 255.0f : float(*p); break;
            case TINYGLTF_COMPONENT_TYPE_BYTE: {
                const float v = float(*reinterpret_cast<const int8_t*>(p));
                value = accessor.normalized ? std::max(v / 127.0f, -1.0f) : v; break;
            }
            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT: {
                uint16_t v; std::memcpy(&v, p, 2);
                value = accessor.normalized ? v / 65535.0f : float(v); break;
            }
            case TINYGLTF_COMPONENT_TYPE_SHORT: {
                int16_t v; std::memcpy(&v, p, 2);
                value = accessor.normalized ? std::max(v / 32767.0f, -1.0f) : float(v); break;
            }
            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT: {
                uint32_t v; std::memcpy(&v, p, 4); value = float(v); break;
            }
            default: break;
            }
            target[c] = value;
        }
    };
    const size_t elementSize = size_t(available) * size_t(componentSize);
    const tinygltf::BufferView* bv = nullptr;
    if (accessor.bufferView >= 0) {
        bv = bufferView(model, accessor.bufferView);
        if (!bv) {
            std::cerr << "PrismRT glTF: accessor " << index << " names a missing buffer view; ignored\n";
            return false;
        }
    }
    // Without a buffer view the accessor is zeros (plus its sparse values), so
    // its count is bounded by nothing in the file: refuse counts larger than
    // the file's data, and counts whose floats would not fit in memory.
    size_t bufferBytes = 0;
    for (auto const& buffer : model.buffers) bufferBytes += buffer.data.size();
    if (count > std::numeric_limits<size_t>::max() / sizeof(float) / size_t(components) ||
        (!bv && count > bufferBytes)) {
        std::cerr << "PrismRT glTF: accessor " << index << " has a count no data backs; ignored\n";
        return false;
    }
    const size_t stride = bv && bv->byteStride ? bv->byteStride : elementSize;
    const unsigned char* data = nullptr;
    if (bv && !viewData(model, accessor.bufferView, accessor.byteOffset, stride, count, elementSize, &data)) {
        std::cerr << "PrismRT glTF: accessor " << index << " is out of bounds; ignored\n";
        return false;
    }
    const unsigned char* indexData = nullptr;
    const unsigned char* valueData = nullptr;
    const auto& sparse = accessor.sparse;
    const size_t sparseCount = sparse.isSparse ? size_t(std::max(sparse.count, 0)) : 0;
    const int indexSize = tinygltf::GetComponentSizeInBytes(uint32_t(sparse.indices.componentType));
    if (sparse.isSparse &&
        (sparse.count < 0 || !isIndexComponentType(sparse.indices.componentType) ||
         !viewData(model, sparse.indices.bufferView, sparse.indices.byteOffset, size_t(indexSize),
                   sparseCount, size_t(indexSize), &indexData) ||
         !viewData(model, sparse.values.bufferView, sparse.values.byteOffset, elementSize, sparseCount,
                   elementSize, &valueData))) {
        std::cerr << "PrismRT glTF: sparse accessor " << index << " is invalid; ignored\n";
        return false;
    }
    out->assign(count * size_t(components), 0.0f);
    if (bv)
        for (size_t i = 0; i < count; ++i)
            decode(data + i * stride, out->data() + i * size_t(components));
    if (sparse.isSparse) {
        for (size_t i = 0; i < sparseCount; ++i) {
            uint32_t target = 0;
            if (indexSize == 1) target = indexData[i];
            else if (indexSize == 2) { uint16_t v; std::memcpy(&v, indexData + 2 * i, 2); target = v; }
            else std::memcpy(&target, indexData + 4 * i, 4);
            if (target < count) decode(valueData + i * elementSize, out->data() + size_t(target) * size_t(components));
        }
    }
    return true;
}

void glTFMesh::makeFlat(PrimitiveData& primitive)
{
    PrimitiveData flat;
    const size_t corners = primitive.triangles.size();
    flat.positions.reserve(corners);
    flat.normals.reserve(corners);
    flat.uvs.reserve(corners);
    flat.triangles.resize(corners);
    const bool colors = !primitive.colors.empty();
    const bool tangents = !primitive.tangents.empty();
    for (size_t t = 0; t < corners; t += 3) {
        const Float3 a = primitive.positions[primitive.triangles[t]];
        const Float3 b = primitive.positions[primitive.triangles[t + 1]];
        const Float3 c = primitive.positions[primitive.triangles[t + 2]];
        Float3 normal = cross(b - a, c - a);
        normal = dot(normal, normal) > 0.0f ? normal.normalize() : Float3(0.0f, 1.0f, 0.0f);
        for (size_t k = 0; k < 3; ++k) {
            const uint32_t v = primitive.triangles[t + k];
            flat.positions.push_back(primitive.positions[v]);
            flat.normals.push_back(normal);
            flat.uvs.push_back(primitive.uvs[v]);
            for (size_t set = 1; set < primitive.uvSets.size(); ++set)
                if (!primitive.uvSets[set].empty())
                    flat.uvSets[set].insert(flat.uvSets[set].end(), primitive.uvSets[set].begin() + 2 * v,
                                            primitive.uvSets[set].begin() + 2 * v + 2);
            if (tangents) flat.tangents.insert(flat.tangents.end(), primitive.tangents.begin() + 4 * v, primitive.tangents.begin() + 4 * v + 4);
            if (colors) flat.colors.insert(flat.colors.end(), primitive.colors.begin() + 4 * v, primitive.colors.begin() + 4 * v + 4);
            flat.triangles[t + k] = uint32_t(t + k);
        }
    }
    primitive = std::move(flat);
}

bool glTFMesh::readPrimitive(const tinygltf::Model& model, const tinygltf::Primitive& primitive, int mode,
                   PrimitiveData* out)
{
    auto attribute = [&](const char* name) {
        auto found = primitive.attributes.find(name);
        return found == primitive.attributes.end() ? -1 : found->second;
    };
    std::vector<float> positions;
    if (!readAccessor(model, attribute("POSITION"), 3, &positions)) {
        std::cout << "No usable POSITION attribute found" << std::endl;
        return false;
    }
    const size_t vertexCount = positions.size() / 3;
    out->positions.resize(vertexCount);
    for (size_t i = 0; i < vertexCount; ++i)
        out->positions[i] = Float3(positions[3 * i], positions[3 * i + 1], positions[3 * i + 2]);

    std::vector<float> data;
    const bool hasNormals = readAccessor(model, attribute("NORMAL"), 3, &data) && data.size() == 3 * vertexCount;
    if (hasNormals) {
        out->normals.resize(vertexCount);
        for (size_t i = 0; i < vertexCount; ++i)
            out->normals[i] = Float3(data[3 * i], data[3 * i + 1], data[3 * i + 2]);
    }

    // Authored tangents (the handedness w is the sign of the bitangent, as the
    // renderer's own tangents carry it). A zero tangent is no tangent: the vertex keeps
    // the derived one.
    if (readAccessor(model, attribute("TANGENT"), 4, &data) && data.size() == 4 * vertexCount) {
        out->tangents.assign(4 * vertexCount, 0.0f);
        for (size_t i = 0; i < vertexCount; ++i) {
            const Float3 t(data[4 * i], data[4 * i + 1], data[4 * i + 2]);
            if (!(dot(t, t) > 0.0f)) continue;
            const Float3 unit = t.normalize();
            out->tangents[4 * i] = unit.x();
            out->tangents[4 * i + 1] = unit.y();
            out->tangents[4 * i + 2] = unit.z();
            out->tangents[4 * i + 3] = data[4 * i + 3] < 0.0f ? -1.0f : 1.0f;
        }
    }

    // MaterialX materials take V up (gltf_material.h).
    auto uv = [](float u, float v) { return Float2(u, 1.0f - v); };
    out->uvs.assign(vertexCount, Float2(0.0f, 0.0f));
    if (readAccessor(model, attribute("TEXCOORD_0"), 2, &data) && data.size() == 2 * vertexCount)
        for (size_t i = 0; i < vertexCount; ++i) out->uvs[i] = uv(data[2 * i], data[2 * i + 1]);

    for (int set = 1; set < prism::gltf::kMaxTexcoordSets; ++set) {
        if (m_texcoordOffsets[size_t(set)] < 0) continue;
        std::vector<float>& values = out->uvSets[size_t(set)];
        values.assign(2 * vertexCount, 0.0f);
        const std::string name = prism::gltf::TexcoordPrimvar(set);
        if (readAccessor(model, attribute(name.c_str()), 2, &data) && data.size() == 2 * vertexCount)
            for (size_t i = 0; i < vertexCount; ++i) {
                const Float2 t = uv(data[2 * i], data[2 * i + 1]);
                values[2 * i] = t.u();
                values[2 * i + 1] = t.v();
            }
    }
    if (m_color0Offset >= 0) {
        out->colors.assign(4 * vertexCount, 1.0f);
        const bool authored = readAccessor(model, attribute("COLOR_0"), 4, &data) && data.size() == 4 * vertexCount;
        const bool rgb = authored && model.accessors[size_t(attribute("COLOR_0"))].type == TINYGLTF_TYPE_VEC3;
        auto const& colors = m_materials.color;
        if (authored)
            for (size_t i = 0; i < vertexCount; ++i) {
                float* target = &out->colors[4 * i];
                // Linear Rec.709 into the working space, once.
                const Float3 c = colors ? colors->FromRec709(Float3(data[4 * i], data[4 * i + 1], data[4 * i + 2]))
                                        : Float3(data[4 * i], data[4 * i + 1], data[4 * i + 2]);
                target[0] = c.x(); target[1] = c.y(); target[2] = c.z();
                target[3] = rgb ? 1.0f : data[4 * i + 3];
            }
    }

    // The primitive's vertex indices (the vertices in order without an index accessor),
    // then triangles by mode.
    std::vector<uint32_t> order;
    if (primitive.indices >= 0) {
        if (primitive.indices >= int(model.accessors.size())) {
            std::cerr << "PrismRT glTF: index accessor " << primitive.indices << " does not exist; skipped\n";
            return false;
        }
        const tinygltf::Accessor& accessor = model.accessors[size_t(primitive.indices)];
        if (accessor.type != TINYGLTF_TYPE_SCALAR || !isIndexComponentType(accessor.componentType)) {
            std::cerr << "PrismRT glTF: index accessor " << primitive.indices
                      << " is not unsigned integer scalars; skipped\n";
            return false;
        }
        const int size = tinygltf::GetComponentSizeInBytes(uint32_t(accessor.componentType));
        const unsigned char* bytes = nullptr;
        if (accessor.bufferView < 0 || !viewData(model, accessor.bufferView, accessor.byteOffset, size_t(size),
                                                 accessor.count, size_t(size), &bytes)) {
            std::cerr << "PrismRT glTF: index accessor " << primitive.indices << " is out of bounds; skipped\n";
            return false;
        }
        order.resize(accessor.count);
        for (size_t i = 0; i < accessor.count; ++i) {
            if (size == 1) order[i] = bytes[i];
            else if (size == 2) { uint16_t v; std::memcpy(&v, bytes + 2 * i, 2); order[i] = v; }
            else { uint32_t v; std::memcpy(&v, bytes + 4 * i, 4); order[i] = v; }
        }
    } else {
        order.resize(vertexCount);
        for (size_t i = 0; i < vertexCount; ++i) order[i] = uint32_t(i);
    }
    size_t outOfRange = 0;
    auto addTriangle = [&](uint32_t a, uint32_t b, uint32_t c) {
        if (a >= vertexCount || b >= vertexCount || c >= vertexCount) {
            ++outOfRange;
            return;
        }
        out->triangles.insert(out->triangles.end(), {a, b, c});
    };
    if (mode == TINYGLTF_MODE_TRIANGLES) {
        for (size_t i = 0; i + 2 < order.size(); i += 3) addTriangle(order[i], order[i + 1], order[i + 2]);
    } else if (mode == TINYGLTF_MODE_TRIANGLE_STRIP) {
        // Every other triangle swaps two vertices to keep the winding.
        for (size_t i = 0; i + 2 < order.size(); ++i) {
            if (order[i] == order[i + 1] || order[i + 1] == order[i + 2] || order[i] == order[i + 2])
                continue;  // degenerate
            if (i % 2 == 0) addTriangle(order[i], order[i + 1], order[i + 2]);
            else addTriangle(order[i + 1], order[i], order[i + 2]);
        }
    } else {
        for (size_t i = 1; i + 1 < order.size(); ++i) addTriangle(order[0], order[i], order[i + 1]);
    }
    if (outOfRange)
        std::cerr << "PrismRT glTF: " << outOfRange << " triangle" << (outOfRange == 1 ? "" : "s")
                  << " of a primitive index past its " << vertexCount << " vertices; skipped\n";
    if (!hasNormals) makeFlat(*out);
    return true;
}

void glTFMesh::finishTangents(Mesh& g)
{
    if (g.tangents.empty()) return;
    std::vector<float> derived;
    buildTangents(g.vertices, g.texcoords, g.indices, derived);
    for (size_t v = 0; v < g.vertices.size(); ++v) {
        float* t = &g.tangents[4 * v];
        if (t[0] != 0.0f || t[1] != 0.0f || t[2] != 0.0f) continue;
        for (int c = 0; c < 4; ++c) t[c] = derived[4 * v + size_t(c)];
    }
}

void glTFMesh::processMeshPrimitives(const tinygltf::Model& model, const tinygltf::Mesh& mesh,
                           TransformMatrix& nodeTransform, Mesh& g) {
    for (const auto& primitive : mesh.primitives) {
        const int mode = primitive.mode < 0 ? TINYGLTF_MODE_TRIANGLES : primitive.mode;
        if (!isTriangleMode(mode)) {
            ++m_skippedModes[mode];
            continue;
        }
        PrimitiveData data;
        if (!readPrimitive(model, primitive, mode, &data)) continue;
        const int material = primitiveMaterial(model, primitive);
        const size_t vertexOffset = g.vertices.size();
        const size_t vertexCount = data.positions.size();
        const bool identity = nodeTransform.isIdentity();
        const NodeFrame frame(nodeTransform);

        for (size_t i = 0; i < vertexCount; ++i) {
            g.vertices.push_back(nodeTransform.transformPoint(data.positions[i]));
            Float3 normal = data.normals[i];
            if (!identity) {
                if (frame.conformal) {
                    // The matrix itself (the arithmetic of earlier versions, for the same images).
                    const Float4 transformed = nodeTransform.transformPoint(Float4(normal.x(), normal.y(), normal.z(), 0.0f));
                    normal = Float3(transformed.x(), transformed.y(), transformed.z()).normalize();
                } else {
                    normal = frame.normal(normal);
                }
            }
            g.normals.push_back(normal);
            g.texcoords.push_back(data.uvs[i]);
        }
        if (!data.tangents.empty() || !g.tangents.empty()) {
            // Per-vertex g.tangents for the whole mesh once any primitive has them; the
            // g.vertices without one (zero) get the derived tangent in finishTangents.
            g.tangents.resize(g.vertices.size() * 4, 0.0f);
            for (size_t i = 0; i < data.tangents.size() / 4; ++i) {
                const float* t = &data.tangents[4 * i];
                float* target = &g.tangents[4 * (vertexOffset + i)];
                if (t[0] == 0.0f && t[1] == 0.0f && t[2] == 0.0f) continue;
                const Float3 tangent = identity ? Float3(t[0], t[1], t[2])
                                                : frame.direction(Float3(t[0], t[1], t[2])).normalize();
                target[0] = tangent.x(); target[1] = tangent.y(); target[2] = tangent.z();
                // A mirroring node flips the bitangent with the handedness.
                target[3] = t[3] * frame.sign;
            }
        }
        if (g.primvarStride > 0) {
            g.primvarValues.resize(g.vertices.size() * size_t(g.primvarStride), 0.0f);
            float* values = g.primvarValues.data() + vertexOffset * size_t(g.primvarStride);
            for (size_t i = 0; i < vertexCount; ++i) {
                for (size_t set = 1; set < data.uvSets.size(); ++set) {
                    const int offset = m_texcoordOffsets[set];
                    if (offset < 0 || data.uvSets[set].empty()) continue;
                    values[i * size_t(g.primvarStride) + size_t(offset)] = data.uvSets[set][2 * i];
                    values[i * size_t(g.primvarStride) + size_t(offset) + 1] = data.uvSets[set][2 * i + 1];
                }
                if (m_color0Offset >= 0 && !data.colors.empty())
                    for (int c = 0; c < 4; ++c)
                        values[i * size_t(g.primvarStride) + size_t(m_color0Offset) + size_t(c)] = data.colors[4 * i + size_t(c)];
            }
        }

        const bool singleSided = material >= 0 && !model.materials[size_t(material)].doubleSided;
        for (size_t t = 0; t + 2 < data.triangles.size(); t += 3) {
            g.material_mapping[int(g.single_sided.size())] = material;
            g.single_sided.push_back(singleSided ? 1 : 0);
            // A mirroring node reverses the winding.
            const size_t order[3] = {0, frame.mirrored ? size_t(2) : size_t(1), frame.mirrored ? size_t(1) : size_t(2)};
            for (size_t k : order) g.indices.push_back(uint32_t(vertexOffset) + data.triangles[t + k]);
        }
    }
}
