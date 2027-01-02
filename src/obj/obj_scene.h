#pragma once

// The OBJ face loop of ObjMesh's constructor is derived from
// embree-tinyobj-example's include/scene.h
// (https://github.com/yumcyaWiz/embree-tinyobj-example), under this licence:
//
// MIT License
//
// Copyright (c) 2021 yumcyawiz
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

// STD Lib deps
#include <chrono>
#include <filesystem>
#include "renderer/logger.h"
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <set>

// External Deps
#include <tiny_obj_loader.h>

#include <prism/material.h>

// internal deps
#include "scene/geometry.h"
#include "core/math_types.h"
#include "core/transforms.h"
#include "core/utf8_path.h"
#include "material/builtin_materials.h"
#include "material/mdl/mdl_material.h"
#include "core/resource_limits.h"
#include "obj/mtl_library.h"
#include "renderer/render_defaults.h"
#include "mesh/mesh_conversion.h"

// Wavefront OBJ scenes, read for prism::obj::Load (src/obj/obj_loader.cpp):
// per-corner triangles and their MTL materials as MaterialX
// open_pbr_surface documents in the material cache (docs/obj.md), which the
// scene compiles through MDL at commit (and displaces the faces of materials
// with MTL disp). A material whose conversion fails renders with the magenta
// error material, after a one-line warning; faces without a material are
// grey (Diffuse 0.5).
class ObjMesh : public Mesh {
    public:
        // The document of an MTL material (-1: faces without one, a grey
        // Diffuse), or why it has none.
        struct MaterialSource {
            std::optional<prism::MaterialDesc> desc;
            std::string failure;
        };

        // materialSettings: the renderer's colour management (materials convert
        // into its working space) and cache directory. Without MaterialX
        // libraries every MTL material is the error material.
        ObjMesh(const std::filesystem::path &file_path, bool materialx,
                prism::MaterialSettings materialSettings)
            : m_path(file_path), m_materials(std::move(materialSettings))
        {
            if (!m_materials.color) throw std::invalid_argument("ObjMesh needs a colour management");
            // The face loop below: see the licence at the top of this file.
            std::cout << "Loading File: " << std::quoted(prism::Utf8(file_path)) << std::endl;
            std::ifstream stream(file_path, std::ios::binary);
            if (!stream) {
                std::cout << "Unable to open OBJ file (" << std::quoted(prism::Utf8(file_path.filename())) << ")" << std::endl;
                return;
            }
            prism::obj::MaterialFiles reader(file_path.parent_path());
            tinyobj::attrib_t attrib;
            std::vector<tinyobj::shape_t> shapes;
            std::vector<tinyobj::material_t> obj_materials;
            std::string warn, err;
            const bool loaded = tinyobj::LoadObj(&attrib, &shapes, &obj_materials, &warn, &err, &stream, &reader,
                                                 /*triangulate*/ true, /*default_vcols_fallback*/ true);
            if (!warn.empty()) std::cout << "Warning during OBJ load: " << prism::Utf8Text(warn) << std::endl;
            if (!loaded) {
                std::cout << "Unable to load OBJ file (" << std::quoted(prism::Utf8(file_path.filename())) << "): " << err << std::endl;
                return;
            }

            std::cout << "Finished loading file. " << std::endl;

            int index = 0, n_faces = 0;
            std::set<int> used;
            // tinyobj only warns about indices past the end of their arrays:
            // faces with such a vertex are skipped, and such a normal or
            // texture coordinate is treated as absent.
            const size_t vertexCount = attrib.vertices.size() / 3, normalCount = attrib.normals.size() / 3,
                         texcoordCount = attrib.texcoords.size() / 2;
            size_t skippedFaces = 0, droppedAttributes = 0;
            for (size_t s = 0; s < shapes.size(); ++s)
            {
                // for each face of the current mesh
                for (size_t f = 0; f < shapes[s].mesh.indices.size() / 3; f++)
                {
                    // Get the three indexes of the face (all faces are triangular)
                    tinyobj::index_t idx0 = shapes[s].mesh.indices[3 * f + 0];
                    tinyobj::index_t idx1 = shapes[s].mesh.indices[3 * f + 1];
                    tinyobj::index_t idx2 = shapes[s].mesh.indices[3 * f + 2];
                    bool valid = true;
                    for (tinyobj::index_t* corner : {&idx0, &idx1, &idx2}) {
                        valid = valid && corner->vertex_index >= 0 && size_t(corner->vertex_index) < vertexCount;
                        if (corner->normal_index >= 0 && size_t(corner->normal_index) >= normalCount) {
                            corner->normal_index = -1;
                            ++droppedAttributes;
                        }
                        if (corner->texcoord_index >= 0 && size_t(corner->texcoord_index) >= texcoordCount) {
                            corner->texcoord_index = -1;
                            ++droppedAttributes;
                        }
                    }
                    if (!valid) {
                        ++skippedFaces;
                        continue;
                    }

                    // get the vertex coordinates
                    make_Float3<std::vector<tinyobj::real_t>>(vertices, attrib.vertices, idx0.vertex_index);
                    make_Float3<std::vector<tinyobj::real_t>>(vertices, attrib.vertices, idx1.vertex_index);
                    make_Float3<std::vector<tinyobj::real_t>>(vertices, attrib.vertices, idx2.vertex_index);

                    const Float3 geometric = cross(vertices[vertices.size()-2]-vertices[vertices.size()-3],
                        vertices.back()-vertices[vertices.size()-3]).normalize();
                    for (const auto& corner : {idx0, idx1, idx2}) {
                        if (corner.normal_index >= 0)
                            make_Float3(normals, attrib.normals, corner.normal_index);
                        else normals.push_back(geometric);
                        if (corner.texcoord_index >= 0)
                            make_Float2(texcoords, attrib.texcoords, corner.texcoord_index);
                        else texcoords.emplace_back(0, 0);
                    }

                    // set index vector
                    indices.push_back(index++);
                    indices.push_back(index++);
                    indices.push_back(index++);

                    // per-face material
                    int material = shapes[s].mesh.material_ids[f];
                    if (material >= int(obj_materials.size())) material = -1;
                    material_mapping[n_faces++] = material;
                    used.insert(material);
                }
            }
            if (skippedFaces)
                std::cerr << "PrismRT OBJ: skipped " << skippedFaces
                          << " triangle(s) with a vertex index out of range\n";
            if (droppedAttributes)
                std::cerr << "PrismRT OBJ: ignored " << droppedAttributes
                          << " normal or texture coordinate index(es) out of range\n";
            std::cout << "Finished creating mesh data. " << std::endl;

            buildMaterials(obj_materials, used, reader, materialx);
            std::cout << "OBJ: " << vertices.size() << " vertices, " << indices.size() / 3 << " triangles, "
                      << m_sources.size() << " material(s)\n";
        }

        // Materials converted to MaterialX, and those rendered with the error
        // material.
        size_t materialxMaterialCount() const { return m_materialxCount; }
        size_t errorMaterialCount() const { return m_errorCount; }
        // By MTL material (-1: faces without one), the materials faces use.
        std::map<int, MaterialSource> const& materialSources() const { return m_sources; }

    private:
        std::filesystem::path m_path;
        prism::MaterialSettings m_materials;
        std::map<int, MaterialSource> m_sources;
        size_t m_materialxCount = 0, m_errorCount = 0;

        void buildMaterials(const std::vector<tinyobj::material_t>& source, const std::set<int>& used,
                            const prism::obj::MaterialFiles& files, bool materialx)
        {
            if (used.contains(-1)) {
                // Faces without a material.
                prism::MaterialDesc grey;
                grey.kind = prism::MaterialDesc::Kind::Diffuse;
                grey.color = Color3(.5f);
                grey.name = "OBJ faces without a material";
                m_sources[-1].desc = grey;
            }
            if (!materialx) {
                for (int m : used)
                    if (m >= 0) useErrorMaterial(source, m, "no MDL context or MaterialX libraries");
                return;
            }
            const auto start = std::chrono::steady_clock::now();
            prism::obj::MtlConverter converter(m_materials.cacheDirectory / "materials");
            std::set<std::string> documents;
            std::map<std::string, std::string> unsupported;               // -> first material
            std::set<std::string> warned;
            size_t reused = 0;
            for (int m : used) {
                if (m < 0) continue;
                const tinyobj::material_t& material = source[size_t(m)];
                const std::filesystem::path directory =
                    size_t(m) < files.directories.size() ? files.directories[size_t(m)] : m_path.parent_path();
                std::optional<prism::MaterialDesc> compiledMaterial;
                std::string failure;
                // Maps the conversion cannot use name this material (strict mode).
                prism::logging::ProblemScope problemScope("'" + material.name + "'");
                try {
                    auto conversion = converter.convert(material, files.statementsOf(material.name),
                                                        {directory, m_path.parent_path()});
                    for (auto const& warning : conversion.warnings)
                        if (warned.insert(warning).second) std::cerr << "PrismRT OBJ: " << prism::Utf8Text(warning) << "\n";
                    for (auto const& statement : conversion.unsupported) unsupported.emplace(statement, material.name);
                    // Equal documents publish to one file, which the loader
                    // adds once.
                    compiledMaterial = converter.publish(conversion, material.name);
                    if (!documents.insert(compiledMaterial->path).second) ++reused;
                } catch (const std::exception& error) {
                    failure = error.what();
                }
                if (compiledMaterial) {
                    m_sources[m].desc = std::move(compiledMaterial);
                    ++m_materialxCount;
                } else {
                    useErrorMaterial(source, m, failure);
                }
            }
            for (auto const& [statement, material] : unsupported)
                std::cerr << "PrismRT OBJ: MTL " << statement << " is not supported; ignored (first in material '"
                          << material << "')\n";
            std::cout << "OBJ: " << m_materialxCount << " MaterialX material(s) (" << documents.size()
                      << " documents, " << reused << " reused), " << m_errorCount << " failed to convert, in "
                      << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << " s\n";
        }

        // A material that cannot load renders magenta (as a failed USD or
        // glTF material does), with a one-line warning naming it and the reason.
        void useErrorMaterial(const std::vector<tinyobj::material_t>& source, int m, const std::string& reason)
        {
            std::cerr << "PrismRT OBJ: material '" << source[size_t(m)].name << "' failed to load ("
                      << (reason.empty() ? std::string("unknown error") : reason)
                      << "); rendering it with the magenta error material\n";
            m_sources[m].failure = reason.empty() ? std::string("unknown error") : reason;
            {
                // The loader names the error material "OBJ material <index>".
                prism::logging::ProblemScope problemScope("OBJ material " + std::to_string(m));
                prism::logging::ReportProblem("", "failed to load (" + m_sources[m].failure + ")");
            }
            ++m_errorCount;
        }
};
