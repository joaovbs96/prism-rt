// USDMesh: a stage's gprims, instances, materials and motion, and their
// placements in a prism::Scene (usd_stage_mesh.h).
#include "usd/usd_stage_mesh.h"
#include "usd/loaded_prims.h"

#include "material/material_pipeline.h"
#include "material/materialx/repairs/registry.h"
#include "core/progress.h"
#include "mesh/mesh_conversion.h"
#include "mesh/subdivision.h"
#include "motion/motion_render.h"
#include "usd/light_instances.h"
#include "usd/shadow_catcher.h"

#include <pxr/usd/usdLux/lightAPI.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <future>
#include <map>
#include <tbb/parallel_for.h>

// Phase 1 of a load: the material service and the stage's bound materials. With deferred
// materials, also the placeholders placements bind meanwhile and the scene materials emit made.
struct USDMesh::MaterialJob {
    pxr::UsdStageRefPtr stage;
    mdl::Context* mdlContext = nullptr;
    std::string librariesPath, mdlPath;
    prism::MaterialSettings settings;
    std::unique_ptr<prism::materials::MaterialService> service;
    std::map<SdfPath, UsdMaterialSource> sources;
    // Deferred: a placeholder per bound material (never shades), the pending scene materials emit
    // added for them (in order), the scene materials of the loader's materials, and the placements
    // binding a placeholder.
    std::map<SdfPath, std::unique_ptr<Material>> placeholders;
    std::map<Material const*, SdfPath> placeholderPaths;
    std::vector<std::pair<Material const*, prism::MaterialId>> pending;
    std::map<Material const*, prism::MaterialId> sceneIds;
    struct Emitted {
        prism::InstanceId instance;
        bool sphere = false;
        bool curves = false;
        size_t placement = 0;
        std::vector<prism::MaterialId> materials;
    };
    std::vector<Emitted> emitted;
    // The service's Prefetch on its own thread. Last: destroyed first, it waits for the thread.
    std::future<void> prefetch;
};

Material* USDMesh::placeholder(SdfPath const& material) const
{
    auto found = m_materialJob->placeholders.find(material);
    return found == m_materialJob->placeholders.end() ? nullptr : found->second.get();
}

std::vector<Material*> USDMesh::slotMaterials(MeshPlacement const& placement) const
{
    std::vector<Material*> slots{material_override ? material_override : placement.material};
    if (!material_override)
        for (auto const& cover : m_shapes[placement.shape]->coverSets) {
            // The last subset of the cover with a material (none: the
            // mesh's, slot 0's fallback).
            Material* material = nullptr;
            for (auto k = cover.rbegin(); k != cover.rend() && !material; ++k)
                if (size_t(*k) < placement.subsetMaterials.size()) material = placement.subsetMaterials[size_t(*k)];
            slots.push_back(material);
        }
    return slots;
}

prism::MaterialId USDMesh::sceneMaterial(prism::Scene& scene, Material* material,
                                         std::map<Material const*, prism::MaterialId>& ids)
{
    if (!material) return {};
    auto [found, added] = ids.try_emplace(material);
    if (!added) return found->second;
    if (m_materialJob) {
        // Deferred: a placeholder's material is pending until finishMaterials.
        auto placeholder = m_materialJob->placeholderPaths.find(material);
        if (placeholder != m_materialJob->placeholderPaths.end()) {
            // Read from the network, as the service marks the compiled material: shapes the commit
            // converts ahead of the compile then share tangents as they will once it is compiled.
            auto source = m_materialJob->sources.find(placeholder->second);
            const bool tangentFree = source != m_materialJob->sources.end() && source->second.dataSource &&
                prism::materials::MaterialService::TangentFrameFree(source->second.dataSource, placeholder->second);
            found->second = prism::detail::SceneAccess::addPendingMaterial(scene, placeholder->second.GetString(),
                                                                           tangentFree);
            m_materialJob->pending.emplace_back(material, found->second);
            return found->second;
        }
    }
    auto owned = m_ownedByPointer.find(material);
    std::shared_ptr<Material> shared = owned != m_ownedByPointer.end()
        ? owned->second : std::shared_ptr<Material>(std::shared_ptr<Material>(), material);
    // Named by the first prim path it was compiled for (the name
    // diagnostics and strict mode report).
    std::string name;
    for (auto const& [path, index] : m_mdl_material_lookup)
        if (materials.at(index) == material) { name = path.GetString(); break; }
    auto outputs = m_materialOutputs.find(material);
    found->second = prism::detail::SceneAccess::addCompiledMaterial(
        scene, std::move(shared), std::move(name),
        outputs != m_materialOutputs.end() ? outputs->second : nullptr);
    return found->second;
}

size_t USDMesh::renderablePlacementCount() const
{
    size_t count = 0;
    for (auto const& p : m_meshPlacements) count += p.enabled;
    for (auto const& p : m_spherePlacements) count += p.enabled;
    return count + m_curvePlacements.size();
}

void USDMesh::emit(prism::Scene& scene, LinkCategories const& categories,
          std::vector<std::pair<pxr::SdfPath, prism::MaterialId>> const& overrides)
{
    auto overrideOf = [&](pxr::SdfPath const& path) {
        prism::MaterialId found;
        size_t depth = 0;
        for (auto const& [root, material] : overrides)
            if (path.HasPrefix(root) && root.GetPathElementCount() + 1 > depth) {
                found = material;
                depth = root.GetPathElementCount() + 1;
            }
        return found;
    };
    std::map<Material const*, prism::MaterialId> localIds;
    auto& ids = m_materialJob ? m_materialJob->sceneIds : localIds;
    auto idOf = [&](Material* material) { return sceneMaterial(scene, material, ids); };
    // Deferred materials: the placements binding a placeholder, bound again by finishMaterials.
    auto note = [&](prism::InstanceId instance, bool sphere, size_t placement, std::vector<Material*> const& slots,
                    std::vector<prism::MaterialId> const& bound, bool curves = false) {
        if (!m_materialJob) return;
        for (Material* material : slots)
            if (material && m_materialJob->placeholderPaths.count(material)) {
                m_materialJob->emitted.push_back({instance, sphere, curves, placement, bound});
                return;
            }
    };
    std::vector<prism::MeshId> meshes(m_shapes.size());
    for (size_t i = 0; i < m_shapes.size(); ++i) {
        Shape const& shape = *m_shapes[i];
        if (!shape.source) continue;
        prism::MeshDesc desc = MeshDescOf(shape, m_motionTimes);
        if (desc.faceVertexCounts.count) {
            // The scene's conversion drops these faces silently: the same warnings as Hydra's.
            auto const& source = *shape.source;
            const size_t pointCount = desc.points.empty() ? 0 : desc.points.front().value.count;
            const std::span<const int> counts(source.faceVertexCounts.cdata(), source.faceVertexCounts.size());
            const std::span<const int> indices(source.faceVertexIndices.cdata(), source.faceVertexIndices.size());
            const std::span<const int> holes(source.holeIndices.cdata(), source.holeIndices.size());
            const std::string path = shape.prim.GetPath().GetString();
            if (desc.subdivision.scheme != prism::SubdivisionDesc::Scheme::None) {
                prism::subdivision::Input topology;
                topology.faceVertexCounts = counts;
                topology.faceVertexIndices = indices;
                topology.holes = holes;
                topology.creaseIndices = {source.creaseIndices.cdata(), source.creaseIndices.size()};
                topology.cornerIndices = {source.cornerIndices.cdata(), source.cornerIndices.size()};
                if (!prism::subdivision::ValidTopology(topology, pointCount))
                    std::cerr << prism::mesh::InvalidSubdivisionTopologyWarning(path) << '\n';
            }
            if (const size_t malformed = prism::mesh::MalformedFaceCount(counts, indices, holes, pointCount))
                std::cerr << prism::mesh::MalformedFacesWarning(path, malformed) << '\n';
        }
        meshes[i] = scene.addMesh(std::move(desc));
    }
    auto instanceOf = [&](PlacementIds const& ids, pxr::GfMatrix4d const& world,
                          std::shared_ptr<const InstancePrimvars> const& primvars,
                          std::vector<pxr::GfMatrix4d> const& worldSamples = {}) {
        prism::InstanceDesc instance;
        instance.transform = prism::Constant(prism::usd::ToMatrix4d(world));
        if (!worldSamples.empty()) {
            // Moving: its transform at the motion times.
            instance.transform.clear();
            for (size_t k = 0; k < worldSamples.size(); ++k)
                instance.transform.push_back({m_motionTimes[k], prism::usd::ToMatrix4d(worldSamples[k])});
        }
        instance.primId = ids.primId;
        instance.instanceId = ids.instanceId;
        instance.shadowCatcher = ids.shadowCatcher;
        if (primvars)
            for (auto const& value : primvars->values) {
                auto data = std::make_shared<std::vector<float>>(value.value.begin(),
                                                                 value.value.begin() + value.components);
                prism::Primvar primvar;
                primvar.name = value.name;
                primvar.interpolation = prism::Interpolation::Constant;
                primvar.data = prism::BufferView::Of(std::shared_ptr<const std::vector<float>>(data),
                                                     uint32_t(value.components), prism::DataType::Float32);
                instance.primvars.push_back(std::move(primvar));
            }
        if (categories) categories(ids, &instance.lightLinkCategories, &instance.shadowLinkCategories);
        return instance;
    };
    for (size_t p = 0; p < m_meshPlacements.size(); ++p) {
        MeshPlacement const& placement = m_meshPlacements[p];
        if (!meshes[placement.shape]) continue;
        prism::InstanceDesc instance = instanceOf(placement.ids, placement.world, placement.instancePrimvars,
                                                  placement.worldSamples);
        instance.prototype = meshes[placement.shape];
        if (const prism::MaterialId forced = overrideOf(placement.ids.path)) {
            instance.materials.push_back(forced);
            scene.addInstance(instance);
            continue;
        }
        const std::vector<Material*> slots = slotMaterials(placement);
        for (Material* material : slots) instance.materials.push_back(idOf(material));
        note(scene.addInstance(instance), false, p, slots, instance.materials);
    }
    std::map<float, prism::SpheresId> spheres;
    for (size_t p = 0; p < m_spherePlacements.size(); ++p) {
        SpherePlacement const& placement = m_spherePlacements[p];
        auto& prototype = spheres[placement.radius];
        if (!prototype) {
            prism::SpheresDesc desc;
            auto center = std::make_shared<std::vector<float>>(3, 0.0f);
            auto radius = std::make_shared<std::vector<float>>(1, placement.radius);
            desc.centers = prism::Constant(prism::BufferView::Of(
                std::shared_ptr<const std::vector<float>>(center), 3, prism::DataType::Float32));
            desc.radii = prism::BufferView::Of(std::shared_ptr<const std::vector<float>>(radius), 1,
                                               prism::DataType::Float32);
            prototype = scene.addSpheres(desc);
        }
        prism::InstanceDesc instance = instanceOf(placement.ids, placement.world, placement.instancePrimvars,
                                                  placement.worldSamples);
        instance.prototype = prototype;
        const prism::MaterialId forced = overrideOf(placement.ids.path);
        Material* bound = material_override ? material_override : placement.material;
        instance.materials.push_back(forced ? forced : idOf(bound));
        const prism::InstanceId added = scene.addInstance(instance);
        if (!forced) note(added, true, p, {bound}, instance.materials);
    }
    std::vector<prism::CurvesId> curves(m_curves.size());
    for (size_t p = 0; p < m_curvePlacements.size(); ++p) {
        CurvePlacement const& placement = m_curvePlacements[p];
        auto& prototype = curves[placement.curves];
        // Null curves: the scene rejected them at an earlier placement.
        if (!prototype && m_curves[placement.curves]) {
            try {
                prototype = scene.addCurves(*m_curves[placement.curves]);
            } catch (prism::Error const& error) {
                std::cerr << "[USDMesh] curves <" << placement.gprim << "> are skipped: " << error.what() << '\n';
                m_curves[placement.curves] = nullptr;
            }
        }
        if (!prototype) continue;
        prism::InstanceDesc instance = instanceOf(placement.ids, placement.world, placement.instancePrimvars,
                                                  placement.worldSamples);
        instance.prototype = prototype;
        const prism::MaterialId forced = overrideOf(placement.ids.path);
        Material* bound = material_override ? material_override : placement.material;
        instance.materials.push_back(forced ? forced : idOf(bound));
        const prism::InstanceId added = scene.addInstance(instance);
        if (!forced) note(added, false, p, {bound}, instance.materials, true);
    }
}

void USDMesh::load(pxr::UsdStageRefPtr const& stage, mdl::Context* mdl_context,
          const std::string& mx_libraries_path, const std::string& mx_mdl_path)
{
    // ── Phase 1: Compile the bound materials ───────────────────────────
    // Through the Hydra delegate's material service: conversions and
    // compilations on a worker pool, compatible materials sharing one
    // program through templates, class parameters folded (by
    // PRISM_MDL_COMPILE_MODE), and the process and on-disk caches.
    if (mdl_context && !mx_libraries_path.empty()) {
        ArResolverContextBinder materialResolver(
            stage->GetPathResolverContext());
        auto job = std::make_shared<MaterialJob>();
        job->mdlContext = mdl_context;
        job->librariesPath = mx_libraries_path;
        job->mdlPath = mx_mdl_path;
        prism::RendererOptions serviceOptions = m_options.renderer;
        serviceOptions.materials.materialxLibraries = mx_libraries_path;
        serviceOptions.materials.materialxMdlPath = mx_mdl_path;
        prism::MaterialSettings& settings = job->settings;
        settings = m_options.materials;
        if (!settings.color) {
            // No renderer's settings: those of the options.
            settings.color = prism::color::ColorManagement::Create(serviceOptions.color);
            settings.sssFallback = serviceOptions.materials.sssFallback;
            settings.materialxRepairs = MaterialXRepairs::Parse(serviceOptions.materials.materialxRepairs).spec();
            settings.generationCache = serviceOptions.materials.generationCache;
            settings.mdlResourceMode = serviceOptions.materials.mdlResourceMode;
        }
        if (settings.cacheDirectory.empty()) settings.cacheDirectory = prism::PersistentCacheRoot();
        // Each load is an association scope of its own: a scene's materials
        // reuse no template or compiled material of another scene's batches
        // that compiled them another way, so they render the same whatever
        // rendered before them in the process.
        static std::atomic<uint64_t> loads{0};
        const uint64_t scope = prism::materials::MaterialService::kPrivateScope | ++loads;
        job->service = std::make_unique<prism::materials::MaterialService>(mdl_context, serviceOptions, settings,
                                                                           scope);
        prism::materials::MaterialService& service = *job->service;
        // Loads the MaterialX and MDL libraries while bindings are read.
        service.Prewarm();
        std::cout << "[USDMesh] Scanning for MaterialX materials...\n";
        {
            prism::load_profile::Scope bindingProfile("usd.bindings");
            job->sources = CollectBoundMaterials(stage, m_bindingPurposes, m_options.time, &m_bindingCaches);
        }
        std::vector<prism::materials::MaterialService::Request> requests;
        for (auto const& [path, source] : job->sources)
            if (source.dataSource) requests.push_back({source.dataSource, path});
        if (m_options.deferMaterials && !job->sources.empty()) {
            job->stage = stage;
            for (auto const& [path, source] : job->sources) {
                // Stands in for the material until it compiles; never shades.
                auto placeholder = std::make_unique<Diffuse>(nullptr);
                job->placeholderPaths.emplace(placeholder.get(), path);
                job->placeholders.emplace(path, std::move(placeholder));
            }
            // The service's workers take the loading thread's diagnostics, progress and asset
            // resolution from the thread calling Prefetch.
            job->prefetch = std::async(std::launch::async,
                [&service, requests = std::move(requests), stage, logger = &prism::logging::Current(),
                 progressModel = prism::Progress::Current()] {
                    prism::logging::Bind logBinding(logger);
                    prism::progress::Bind progressBinding(progressModel);
                    ArResolverContextBinder resolver(stage->GetPathResolverContext());
                    service.Prefetch(requests);
                });
            m_materialJob = std::move(job);
        } else {
            service.Prefetch(requests);
            resolveMaterials(*job);
        }
    } else {
        // No MDL context or MaterialX libraries (reported by the caller):
        // the bound materials render with the error material, not as
        // unbound geometry.
        auto sources = CollectBoundMaterials(stage, m_bindingPurposes, m_options.time, &m_bindingCaches);
        if (!sources.empty()) {
            std::shared_ptr<Material> error(std::shared_ptr<Material>(), ErrorMaterial::Shared());
            const int id = int(m_owned_materials.size());
            materials[id] = error.get();
            m_ownedByPointer.emplace(error.get(), error);
            m_owned_materials.push_back(error);
            for (auto const& [path, source] : sources) m_mdl_material_lookup[path] = id;
        }
    }

    // ── Phase 2: Collect geometry (converted at the scene's commit) ────
    {
        prism::load_profile::Scope geometryProfile("usd.geometry");
        collectGeometry(stage);
    }

    size_t instanced = 0;
    for (auto const& placement : m_meshPlacements) instanced += m_shapes[placement.shape]->instanced;
    std::cout << "Finished processing USD file:\n"
              << "    Mesh placements: " << m_meshPlacements.size() << " (" << instanced
              << " instanced), spheres: " << m_spherePlacements.size()
              << ", curves: " << m_curvePlacements.size() << "\n"
              << "    Total materials: " << materials.size() + (m_materialJob ? m_materialJob->sources.size() : 0)
              << (m_materialJob ? " (compiling in the background)" : "") << "\n";
}

void USDMesh::resolveMaterials(MaterialJob& job)
{
    prism::materials::MaterialService& service = *job.service;
    prism::MaterialSettings const& settings = job.settings;
    mdl::Context* mdl_context = job.mdlContext;
    std::string const& mx_libraries_path = job.librariesPath;
    std::string const& mx_mdl_path = job.mdlPath;

    std::map<Material const*, int> ids;
    // Referenced .mtlx files by (canonical path, material name).
    std::map<std::pair<std::string, std::string>, std::shared_ptr<Material>> files;
    size_t failed = 0;
    // The first USD material of each compiled material from a
    // network, whose document its outputs compile from.
    std::vector<prism::materials::MaterialService::Request> outputRequests;
    std::vector<Material const*> outputMaterials;
    for (auto const& [path, source] : job.sources) {
        std::shared_ptr<Material> material;
        // Problems found for this material name it (strict mode).
        prism::logging::ProblemScope problemScope(path.GetString());
        if (!source.problem.empty()) {
            material = std::shared_ptr<Material>(std::shared_ptr<Material>(), ErrorMaterial::Shared());
            prism::logging::ReportProblem("", source.problem);
        } else if (source.dataSource) {
            material = service.Resolve(source.dataSource, path);
        } else {
            std::error_code error;
            const std::filesystem::path authored = prism::Utf8Path(source.mtlxFilePath);
            auto canonical = std::filesystem::weakly_canonical(authored, error);
            auto& file = files[{prism::Utf8Generic(error ? authored : canonical), source.materialName}];
            if (!file) file = prism::material::CompileMaterial(source.mtlxFilePath, *mdl_context,
                mx_libraries_path, mx_mdl_path, settings, source.materialName, nullptr,
                MDLMaterial::CompileSelector{}, "", std::vector<prism::MaterialOutputDesc>{},
                m_options.materialOutputs);
            material = file;
        }
        if (material.get() == ErrorMaterial::Shared()) ++failed; // reported with its reason
        // As in the delegate: a material that failed to compile
        // renders magenta; one that could not be converted is unbound.
        if (auto* mdl = dynamic_cast<MDLMaterial*>(material.get()); !material || (mdl && !mdl->is_valid())) {
            std::cerr << "[USDMesh] Failed to compile MaterialX material: " << path << "\n";
            ++failed;
            if (!material)
                prism::logging::ReportProblem("", "the material could not be converted; it is left unbound");
            if (!material) continue;
        }
        auto [id, added] = ids.try_emplace(material.get(), int(m_owned_materials.size()));
        if (added) {
            if (source.dataSource && !m_options.materialOutputs.empty()) {
                outputRequests.push_back({source.dataSource, path});
                outputMaterials.push_back(material.get());
            }
            materials[id->second] = material.get();
            m_ownedByPointer.emplace(material.get(), material);
            m_owned_materials.push_back(std::move(material));
        }
        m_mdl_material_lookup[path] = id->second;
        if (UsdMaterialVerbose()) std::cout << "[USDMesh] MaterialX material '"
                  << path << "' -> mat_id " << id->second << "\n";
    }
    const auto stats = service.GetStats();
    std::cout << "[USDMesh] " << m_owned_materials.size() << " MaterialX material(s) for "
              << m_mdl_material_lookup.size() << " bound USD material(s): "
              << stats.compilations << " compiled (" << stats.foldedCompilations << " folded), "
              << stats.templateCacheHits << " template bindings, " << failed << " failed\n";
    if (UsdMaterialVerbose() || prism::load_profile::Enabled())
        std::cout << "[USDMesh] material work: batch " << stats.batchWallSeconds
                  << " s; summed over workers: conversion " << stats.conversionSeconds
                  << " s (resources " << stats.resourceReadSeconds << " s), generation "
                  << stats.generationSeconds << " s, MDL compile " << stats.classCompilationSeconds
                  << " s, native JIT " << stats.nativeJitSeconds << " s\n";
    // Declared outputs (material AOVs), after the materials and apart
    // from them: their programs, sharing and caches stay as they are.
    if (!outputRequests.empty()) {
        const auto start = std::chrono::steady_clock::now();
        auto outputs = service.ResolveOutputs(outputRequests, m_options.materialOutputs);
        size_t declaring = 0;
        for (size_t i = 0; i < outputs.size(); ++i)
            if (outputs[i]) {
                m_materialOutputs[outputMaterials[i]] = std::move(outputs[i]);
                ++declaring;
            }
        std::cout << "[USDMesh] material outputs: " << declaring << " of " << outputRequests.size()
                  << " material(s) declare some, compiled in "
                  << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count()
                  << " s\n";
    }
}

void USDMesh::finishMaterials(prism::Scene& scene)
{
    if (!m_materialJob) return;
    // Kept until the end: the placeholders are compared by address.
    std::shared_ptr<MaterialJob> job = m_materialJob;
    {
        prism::load_profile::Scope wait("usd.materials.wait");
        job->prefetch.get();
    }
    ArResolverContextBinder materialResolver(job->stage->GetPathResolverContext());
    resolveMaterials(*job);
    // From here the loader's materials are emitted as an undeferred load emits them.
    m_materialJob.reset();
    auto compiled = [&](Material* material) -> Material* {
        auto placeholder = job->placeholderPaths.find(material);
        if (placeholder == job->placeholderPaths.end()) return material;
        auto found = m_mdl_material_lookup.find(placeholder->second);
        return found == m_mdl_material_lookup.end() ? nullptr : materials.at(found->second);
    };
    auto& ids = job->sceneIds;
    // Each compiled material takes the first pending material binding it (where an undeferred
    // load adds it); the others, and those of unbound materials, are removed.
    std::vector<prism::MaterialId> unused;
    for (auto const& [placeholder, id] : job->pending) {
        Material* material = compiled(const_cast<Material*>(placeholder));
        if (!material || ids.count(material)) {
            unused.push_back(id);
            continue;
        }
        ids.emplace(material, id);
        std::string name;
        for (auto const& [path, index] : m_mdl_material_lookup)
            if (materials.at(index) == material) { name = path.GetString(); break; }
        auto outputs = m_materialOutputs.find(material);
        prism::detail::SceneAccess::resolvePendingMaterial(
            scene, id, m_ownedByPointer.at(material), std::move(name),
            outputs != m_materialOutputs.end() ? outputs->second : nullptr);
    }
    // The placements as an undeferred load binds them: unbound materials leave a gprim on its
    // fallback and a face subset to the subsets before it.
    for (auto const& emitted : job->emitted) {
        std::vector<Material*> slots;
        if (emitted.curves) {
            CurvePlacement& placement = m_curvePlacements[emitted.placement];
            placement.material = compiled(placement.material);
            if (!placement.material) placement.material = fallbackMaterial(job->stage->GetPrimAtPath(placement.gprim));
            slots = {material_override ? material_override : placement.material};
        } else if (emitted.sphere) {
            SpherePlacement& placement = m_spherePlacements[emitted.placement];
            placement.material = compiled(placement.material);
            if (!placement.material) placement.material = fallbackMaterial(job->stage->GetPrimAtPath(placement.gprim));
            slots = {material_override ? material_override : placement.material};
        } else {
            MeshPlacement& placement = m_meshPlacements[emitted.placement];
            placement.material = compiled(placement.material);
            if (!placement.material) placement.material = fallbackMaterial(job->stage->GetPrimAtPath(placement.gprim));
            for (Material*& material : placement.subsetMaterials) material = compiled(material);
            slots = slotMaterials(placement);
        }
        std::vector<prism::MaterialId> bound;
        for (Material* material : slots) bound.push_back(sceneMaterial(scene, material, ids));
        if (bound != emitted.materials) scene.setMaterials(emitted.instance, bound);
    }
    for (prism::MaterialId id : unused) scene.remove(id);
}

pxr::GfMatrix4d USDMesh::localTransform(pxr::UsdPrim const& prim, bool* resets) const
{
    *resets = false;
    pxr::UsdGeomXformable xformable(prim);
    if (!xformable) return pxr::GfMatrix4d(1.0);
    pxr::GfMatrix4d local(1.0);
    xformable.GetLocalTransformation(&local, resets, m_options.time);
    return local;
}

USDMesh::PointInstancerData const& USDMesh::instancerData(pxr::UsdGeomPointInstancer const& instancer)
{
    auto [it, added] = m_instancerData.try_emplace(instancer.GetPath());
    if (!added) return it->second;
    PointInstancerData& data = it->second;
    const pxr::UsdTimeCode time = m_options.time;
    if (m_motionPass) {
        // The instances of the frame time (stable ordinals), placed at
        // this pass's time.
        instancer.GetProtoIndicesAttr().Get(&data.protoIndices, m_motionBase);
        data.mask = instancer.ComputeMaskAtTime(m_motionBase);
        data.computed = instancer.ComputeInstanceTransformsAtTime(&data.transforms, time, m_motionBase,
            pxr::UsdGeomPointInstancer::ExcludeProtoXform, pxr::UsdGeomPointInstancer::IgnoreMask);
        return data;
    }
    instancer.GetPositionsAttr().Get(&data.positions, time);
    instancer.GetScalesAttr().Get(&data.scales, time);
    instancer.GetOrientationsAttr().Get(&data.orientations, time);
    instancer.GetOrientationsfAttr().Get(&data.orientationsf, time);
    instancer.GetProtoIndicesAttr().Get(&data.protoIndices, time);
    // invisibleIds (and inactiveIds): the instances to skip, as Hydra's
    // instancer topology mask does.
    data.mask = instancer.ComputeMaskAtTime(time);
    for (pxr::UsdGeomPrimvar const& primvar : pxr::UsdGeomPrimvarsAPI(instancer.GetPrim()).GetPrimvarsWithValues()) {
        const pxr::TfToken interpolation = primvar.GetInterpolation();
        const std::string name = primvar.GetPrimvarName().GetString();
        if ((interpolation != pxr::UsdGeomTokens->vertex && interpolation != pxr::UsdGeomTokens->varying) ||
            name.find(':') != std::string::npos) continue;
        pxr::VtValue value;
        if (!primvar.ComputeFlattened(&value, time)) continue;
        PointInstancerData::Column column;
        column.name = name;
        if (!prism::usd::PrimvarFloats(value, &column.values, &column.components) ||
            column.components < 1 || column.components > 4) continue;
        data.primvars.push_back(std::move(column));
    }
    return data;
}

pxr::GfMatrix4d USDMesh::instanceTransform(PointInstancerData const& data, int index)
{
    pxr::GfMatrix4d transform(1.0);
    const size_t i = size_t(index);
    if (data.computed) return i < data.transforms.size() ? data.transforms[i] : transform;
    if (i < data.positions.size()) {
        pxr::GfMatrix4d m(1.0); m.SetTranslate(pxr::GfVec3d(data.positions[i])); transform = m * transform;
    }
    bool hasRotation = false;
    pxr::GfMatrix4d rotation(1.0);
    if (i < data.orientationsf.size()) {
        rotation.SetRotate(pxr::GfQuatd(data.orientationsf[i])); hasRotation = true;
    } else if (i < data.orientations.size()) {
        rotation.SetRotate(pxr::GfQuatd(data.orientations[i])); hasRotation = true;
    }
    if (hasRotation) transform = rotation * transform;
    if (i < data.scales.size()) {
        pxr::GfMatrix4d m(1.0); m.SetScale(pxr::GfVec3d(data.scales[i])); transform = m * transform;
    }
    return transform;
}

std::vector<USDMesh::Instance> const& USDMesh::placementsOf(pxr::UsdPrim const& prim, bool* instanced, int depth)
{
    static const std::vector<Instance> none;
    auto cached = m_placementCache.find(prim.GetPath());
    if (cached != m_placementCache.end()) {
        *instanced = cached->second.first;
        return cached->second.second;
    }
    auto& entry = m_placementCache[prim.GetPath()];
    entry.first = false;
    if (depth > 16) {
        std::cerr << "[USDMesh] instancing depth exceeds 16 at " << prim.GetPath() << "\n";
        return entry.second;
    }
    std::vector<Instance> result;
    // Whether the prim also draws where it is authored (below a prototype outside its instancer).
    // Nothing below an `over` or a class does, nor do the native instances there.
    bool inPlace = prim.IsDefined() && !prim.IsAbstract();
    entry.first = !inPlace;
    for (pxr::UsdPrim root = prim; root && !root.IsPseudoRoot(); root = root.GetParent()) {
        // The subtree of a PointInstancer or an `over` draws only through prototypes listed in it.
        if (root != prim && (root.IsA<pxr::UsdGeomPointInstancer>() || !root.HasDefiningSpecifier())) {
            entry.first = true;
            inPlace = false;
            break;
        }
        auto roots = m_prototypeRoots.find(root.GetPath());
        if (roots != m_prototypeRoots.end()) {
            entry.first = true;
            // Prototype hierarchy transforms up to (and with) the root.
            pxr::GfMatrix4d toRoot(1.0);
            for (pxr::UsdPrim p = prim; p; p = p.GetParent()) {
                bool resets = false;
                toRoot *= localTransform(p, &resets);
                if (resets || p == root) break;
            }
            for (auto const& [instancerPrim, prototypeIndex] : roots->second) {
                pxr::UsdGeomPointInstancer instancer(instancerPrim);
                PointInstancerData const& data = instancerData(instancer);
                std::vector<int> sources;
                for (size_t i = 0; i < data.protoIndices.size(); ++i)
                    if (data.protoIndices[i] == prototypeIndex && (i >= data.mask.size() || data.mask[i]))
                        sources.push_back(int(i));
                bool parentInstanced = false;
                std::vector<Instance> parents = placementsOf(instancerPrim, &parentInstanced, depth + 1);
                if (!parentInstanced) {
                    Instance world;
                    world.toWorld = m_xformCache->GetLocalToWorldTransform(instancerPrim);
                    parents = {world};
                }
                for (Instance const& parent : parents) {
                    // An instancer can list the prim itself and a parent of it: a chain for each.
                    const int instancers = instancerChain(
                        instancerChain(parent.instancers, instancerPrim.GetPath()), root.GetPath());
                    for (size_t ordinal = 0; ordinal < sources.size(); ++ordinal) {
                        Instance placement;
                        placement.toWorld = (toRoot * instanceTransform(data, sources[ordinal])) * parent.toWorld;
                        placement.instanceId = std::max(parent.instanceId, 0) * int(sources.size()) + int(ordinal);
                        placement.instancers = instancers;
                        placement.chain = parent.chain;
                        placement.chain.push_back({instancerPrim, sources[ordinal], false,
                                                   parent.proxyOf(instancerPrim.GetPath())});
                        placement.prototypeRoot = parent.prototypeRoot;
                        placement.proxyRoot = parent.proxyRoot;
                        result.push_back(std::move(placement));
                    }
                }
            }
        }
        if (root.IsPrototype()) {
            entry.first = true;
            pxr::GfMatrix4d toRoot(1.0);
            for (pxr::UsdPrim p = prim; p && p != root; p = p.GetParent()) {
                bool resets = false;
                toRoot *= localTransform(p, &resets);
                if (resets) break;
            }
            std::vector<pxr::UsdPrim> instances = root.GetInstances();
            std::sort(instances.begin(), instances.end(),
                      [](auto const& a, auto const& b) { return a.GetPath() < b.GetPath(); });
            for (size_t ordinal = 0; ordinal < instances.size(); ++ordinal) {
                pxr::UsdPrim const& instance = instances[ordinal];
                bool parentInstanced = false;
                std::vector<Instance> parents = placementsOf(instance, &parentInstanced, depth + 1);
                if (!parentInstanced) {
                    Instance world;
                    world.toWorld = m_xformCache->GetLocalToWorldTransform(instance);
                    parents = {world};
                }
                for (Instance const& parent : parents) {
                    Instance placement;
                    placement.toWorld = toRoot * parent.toWorld;
                    placement.instanceId = std::max(parent.instanceId, 0) * int(instances.size()) + int(ordinal);
                    placement.instancers = instancerChain(parent.instancers, root.GetPath());
                    placement.chain = parent.chain;
                    placement.prototypeRoot = root.GetPath();
                    placement.proxyRoot = parent.proxyOf(instance.GetPath());
                    // The native level's primvars are read from the proxy.
                    placement.chain.push_back({instance.GetStage()->GetPrimAtPath(placement.proxyRoot), -1, true,
                                               placement.proxyRoot});
                    result.push_back(std::move(placement));
                }
            }
            inPlace = false;
            break;
        }
    }
    if (entry.first && inPlace) {
        Instance world;
        world.toWorld = m_xformCache->GetLocalToWorldTransform(prim);
        result.push_back(std::move(world));
    }
    entry.second = std::move(result);
    *instanced = entry.first;
    return entry.second;
}

bool USDMesh::visible(pxr::UsdPrim const& prim, std::vector<InstanceLevel> const& chain) const
{
    if (pxr::UsdGeomImageable(prim).ComputeVisibility(m_options.time) == pxr::UsdGeomTokens->invisible) return false;
    for (auto const& level : chain)
        if (!level.native && pxr::UsdGeomImageable(level.instancer).ComputeVisibility(m_options.time) ==
                pxr::UsdGeomTokens->invisible) return false;
    return true;
}

bool USDMesh::eligible(pxr::UsdPrim const& prim, std::vector<InstanceLevel> const& chain) const
{
    pxr::UsdGeomImageable imageable(prim);
    if (!imageable) return true;
    if (!visible(prim, chain)) return false;
    const pxr::TfToken purpose = imageable.ComputePurpose();
    if (purpose == pxr::UsdGeomTokens->default_) return true;
    auto const& included = m_options.includedPurposes;
    if (included.empty()) return purpose == pxr::UsdGeomTokens->render;
    return std::find(included.begin(), included.end(), purpose) != included.end();
}

bool USDMesh::isShadowCatcher(PlacementIds const& ids, pxr::UsdPrim const& prim,
                              std::vector<InstanceLevel> const& chain)
{
    for (pxr::SdfPath const& root : m_options.shadowCatchers)
        if (ids.path.HasPrefix(root) || std::any_of(ids.instancers.begin(), ids.instancers.end(),
                                                    [&](pxr::SdfPath const& path) { return path.HasPrefix(root); }))
            return true;
    auto valueOf = [&](pxr::UsdPrim const& owner, size_t instance) {
        auto [it, added] = m_catcherValues.try_emplace(owner.GetPath());
        if (added)
            if (pxr::UsdGeomPrimvar primvar = pxr::UsdGeomPrimvarsAPI(owner).FindPrimvarWithInheritance(
                    prism::usd::ShadowCatcherPrimvar()))
                primvar.ComputeFlattened(&it->second, m_options.time);
        return prism::usd::ShadowCatcherValue(it->second, instance);
    };
    if (const std::optional<bool> own = valueOf(prim, 0)) {
        if (prism::usd::HasUnusedShadowCatcherValues(m_catcherValues[prim.GetPath()])) {
            static std::once_flag warned;
            std::call_once(warned, [&] {
                const pxr::UsdAttribute array = pxr::UsdGeomPrimvarsAPI(prim).FindPrimvarWithInheritance(
                    prism::usd::ShadowCatcherPrimvar()).GetAttr();
                std::cerr << "[USDMesh] " << prism::usd::ShadowCatcherArrayWarning(array.GetPrimPath()) << '\n';
            });
        }
        return *own;
    }
    for (auto level = chain.rbegin(); level != chain.rend(); ++level)
        if (level->instancer)
            if (const std::optional<bool> value = valueOf(level->instancer, size_t(std::max(level->sourceIndex, 0))))
                return *value;
    return false;
}

int USDMesh::instancerChain(int outer, pxr::SdfPath const& instancer)
{
    auto [it, added] = m_instancerChains.try_emplace({outer, instancer}, int(m_instancerChains.size()));
    return it->second;
}

int USDMesh::primId(pxr::SdfPath const& path, int instancers)
{
    auto [it, added] = m_primIds.try_emplace({path, instancers}, int(m_primIds.size()));
    return it->second;
}

size_t USDMesh::shapeFor(pxr::UsdPrim const& prim, bool instanced)
{
    if (instanced) {
        auto found = m_shapeIndex.find(prim.GetPath());
        if (found != m_shapeIndex.end()) return found->second;
        m_shapeIndex.emplace(prim.GetPath(), m_shapes.size());
    }
    auto shape = std::make_unique<Shape>();
    shape->prim = prim;
    shape->instanced = instanced;
    m_shapes.push_back(std::move(shape));
    return m_shapes.size() - 1;
}

// The mesh source and face slots of a shape; shapes are read in parallel (collectGeometry).
void USDMesh::readShape(Shape& shape)
{
    pxr::UsdPrim const& prim = shape.prim;
    std::optional<prism::usd::UsdMeshSource> source;
    if (prim.IsA<pxr::UsdGeomMesh>()) {
        source = prism::usd_detail::MeshSourceFromUsd(pxr::UsdGeomMesh(prim), m_options.time, skinnedMesh(prim));
    } else {
        source = prism::usd_detail::ImplicitMeshSource(prim, m_options.time);
    }
    if (source) {
        const std::vector<pxr::UsdGeomSubset> subsets = faceSubsets(prim);
        if (!subsets.empty()) {
            // The subsets covering each face, then a slot per distinct cover.
            std::vector<std::vector<int>> covers(source->faceVertexCounts.size());
            for (size_t k = 0; k < subsets.size(); ++k) {
                pxr::VtIntArray indices;
                subsets[k].GetIndicesAttr().Get(&indices, m_options.time);
                for (int face : indices)
                    if (face >= 0 && size_t(face) < covers.size() &&
                        (covers[size_t(face)].empty() || covers[size_t(face)].back() != int(k)))
                        covers[size_t(face)].push_back(int(k));
            }
            std::map<std::vector<int>, int32_t> slots;
            shape.faceSlots.assign(covers.size(), 0);
            for (size_t face = 0; face < covers.size(); ++face) {
                if (covers[face].empty()) continue;
                auto [slot, added] = slots.try_emplace(covers[face], int32_t(shape.coverSets.size() + 1));
                if (added) shape.coverSets.push_back(covers[face]);
                shape.faceSlots[face] = slot->second;
            }
        }
        shape.source = std::make_shared<const prism::usd::UsdMeshSource>(std::move(*source));
    }
}

prism::MeshDesc USDMesh::MeshDescOf(Shape const& shape, std::vector<double> const& motionTimes)
{
    auto const& source = shape.source;
    auto viewOf = [&](pxr::VtValue const& value) {
        const prism::mesh::PrimvarView view = prism::usd::View(value);
        prism::BufferView result;
        using Type = prism::mesh::PrimvarView::Type;
        if (view.type != Type::Float && view.type != Type::Double && view.type != Type::Int) return result;
        result.data = view.data;
        result.count = view.size;
        result.components = uint32_t(view.components);
        result.type = view.type == Type::Float ? prism::DataType::Float32
            : view.type == Type::Double ? prism::DataType::Float64 : prism::DataType::Int32;
        result.owner = std::shared_ptr<const void>(source, view.data);
        return result;
    };
    // Points, normals and uvs as the conversions read them: arrays of 3
    // (2) floats or doubles.
    auto vectors = [&](pxr::VtValue const& value, int components) {
        const prism::mesh::PrimvarView view = prism::usd::View(value);
        return view.floatArray(components) || view.doubleArray(components) ? viewOf(value) : prism::BufferView{};
    };
    auto ints = [&](pxr::VtIntArray const& array) {
        prism::BufferView result;
        if (array.empty()) return result;
        result.data = array.cdata();
        result.count = array.size();
        result.type = prism::DataType::Int32;
        result.owner = std::shared_ptr<const void>(source, array.cdata());
        return result;
    };
    auto floats = [&](pxr::VtFloatArray const& array) {
        prism::BufferView result;
        if (array.empty()) return result;
        result.data = array.cdata();
        result.count = array.size();
        result.owner = std::shared_ptr<const void>(source, array.cdata());
        return result;
    };
    auto interpolation = [](pxr::TfToken const& token) {
        if (token == pxr::UsdGeomTokens->constant) return prism::Interpolation::Constant;
        if (token == pxr::UsdGeomTokens->uniform) return prism::Interpolation::Uniform;
        if (token == pxr::UsdGeomTokens->varying) return prism::Interpolation::Varying;
        if (token == pxr::UsdGeomTokens->faceVarying) return prism::Interpolation::FaceVarying;
        if (token == pxr::TfToken("instance")) return prism::Interpolation::Instance;
        return prism::Interpolation::Vertex;
    };
    prism::MeshDesc desc;
    desc.points = prism::Constant(vectors(source->points.value, 3));
    auto samplesOf = [&](std::shared_ptr<const std::vector<pxr::VtVec3fArray>> const& arrays) {
        prism::Sampled<prism::BufferView> samples;
        for (size_t k = 0; k < motionTimes.size(); ++k) {
            pxr::VtVec3fArray const& array = (*arrays)[k];
            prism::BufferView view;
            view.data = array.cdata();
            view.count = array.size();
            view.components = 3;
            view.type = prism::DataType::Float32;
            view.owner = std::shared_ptr<const void>(arrays, array.cdata());
            samples.push_back({motionTimes[k], std::move(view)});
        }
        return samples;
    };
    if (shape.pointSamples && shape.pointSamples->size() == motionTimes.size()) {
        // Deforming: the points, and a skinned mesh's normals, at each motion time.
        desc.points = samplesOf(shape.pointSamples);
        if (shape.normalSamples) desc.normalSamples = samplesOf(shape.normalSamples);
    }
    desc.faceVertexCounts = ints(source->faceVertexCounts);
    desc.faceVertexIndices = ints(source->faceVertexIndices);
    desc.normals = vectors(source->normals.value, 3);
    desc.normalsInterpolation = interpolation(source->normals.interpolation);
    desc.uvs = vectors(source->uvs.value, 2);
    desc.uvsInterpolation = interpolation(source->uvs.interpolation);
    for (auto const& [name, data] : source->primvars) {
        prism::BufferView view = viewOf(data.value);
        if (view.empty()) continue;
        desc.primvars.push_back({name.GetString(), interpolation(data.interpolation), std::move(view)});
    }
    auto& subdivision = desc.subdivision;
    const pxr::TfToken& scheme = source->subdivisionScheme;
    subdivision.scheme = scheme == pxr::UsdGeomTokens->catmullClark ? prism::SubdivisionDesc::Scheme::CatmullClark
        : scheme == pxr::UsdGeomTokens->loop ? prism::SubdivisionDesc::Scheme::Loop
        : scheme == pxr::UsdGeomTokens->bilinear ? prism::SubdivisionDesc::Scheme::Bilinear
        : prism::SubdivisionDesc::Scheme::None;
    subdivision.creaseIndices = ints(source->creaseIndices);
    subdivision.creaseLengths = ints(source->creaseLengths);
    subdivision.creaseSharpness = floats(source->creaseSharpnesses);
    subdivision.cornerIndices = ints(source->cornerIndices);
    subdivision.cornerSharpness = floats(source->cornerSharpnesses);
    subdivision.holeIndices = ints(source->holeIndices);
    subdivision.interpolateBoundary = source->interpolateBoundary.GetString();
    subdivision.faceVaryingLinearInterpolation = source->faceVaryingLinearInterpolation.GetString();
    subdivision.triangleSubdivisionRule = source->triangleSubdivisionRule.GetString();
    desc.leftHanded = source->orientation == pxr::UsdGeomTokens->leftHanded;
    desc.doubleSided = source->doubleSided.value_or(false);
    desc.instanced = shape.instanced;
    if (!shape.faceSlots.empty()) {
        auto slots = std::make_shared<const std::vector<int32_t>>(shape.faceSlots);
        desc.faceMaterialSlots = prism::BufferView::Of(slots, 1, prism::DataType::Int32);
    }
    return desc;
}

prism::usd_detail::SkinnedMesh const* USDMesh::skinnedMesh(pxr::UsdPrim const& prim)
{
    auto found = m_skinnedMeshes.find(prim.GetPath());
    return found == m_skinnedMeshes.end() ? nullptr : &found->second;
}

void USDMesh::skinMeshes(pxr::UsdStageRefPtr const& stage)
{
    skinMeshesAt(stage, m_options.time, *m_xformCache, &m_skinnedMeshes);
}

namespace {

pxr::GfMatrix3d NormalMatrix(pxr::GfMatrix4d const& transform)
{
    return transform.ExtractRotationMatrix().GetInverse().GetTranspose();
}

// Skins a mesh's authored normals with UsdSkel, as UsdSkelBakeSkinning does. UsdSkel skins one normal per
// point or face corner; with constant influences (a rigid binding) every normal moves alike, whatever its
// interpolation. False: it cannot skin them.
bool SkinNormals(pxr::UsdSkelSkinningQuery const& query, pxr::VtMatrix4dArray const& transforms,
                 pxr::GfMatrix4d const& skeletonToMesh, pxr::UsdTimeCode time, size_t pointCount,
                 pxr::TfToken const& interpolation, pxr::VtVec3fArray* normals)
{
    const bool perPoint = interpolation == pxr::UsdGeomTokens->vertex || interpolation == pxr::UsdGeomTokens->varying;
    if (perPoint || query.IsRigidlyDeformed()) {
        if (!query.ComputeSkinnedNormals(transforms, normals, time)) return false;
    } else if (interpolation == pxr::UsdGeomTokens->faceVarying) {
        pxr::VtIntArray corners, joints;
        pxr::VtFloatArray weights;
        pxr::VtMatrix4dArray ordered = transforms;
        if (!pxr::UsdGeomMesh(query.GetPrim()).GetFaceVertexIndicesAttr().Get(&corners, time) ||
            !query.ComputeVaryingJointInfluences(pointCount, &joints, &weights, time) ||
            (query.GetJointMapper() && !query.GetJointMapper()->RemapTransforms(transforms, &ordered)))
            return false;
        pxr::VtMatrix3dArray rotations;
        for (pxr::GfMatrix4d const& transform : ordered) rotations.push_back(NormalMatrix(transform));
        if (!pxr::UsdSkelSkinFaceVaryingNormals(query.GetSkinningMethod(),
                NormalMatrix(query.GetGeomBindTransform(time)), rotations, joints, weights,
                query.GetNumInfluencesPerComponent(), corners, *normals))
            return false;
    } else {
        return false;
    }
    const pxr::GfMatrix3d toMesh = NormalMatrix(skeletonToMesh);
    for (auto& normal : *normals) normal = pxr::GfVec3f(normal * toMesh);
    return true;
}

} // namespace

void USDMesh::skinMeshesAt(pxr::UsdStageRefPtr const& stage, pxr::UsdTimeCode time, pxr::UsdGeomXformCache& xformCache,
                  prism::usd_detail::SkinnedMeshes* skinned)
{
    pxr::UsdSkelCache cache;
    bool warnedBlendShapes = false, warnedNormals = false;
    const auto predicate = pxr::UsdTraverseInstanceProxies(prism::usd_detail::LoadedPrims());
    for (pxr::UsdPrim const& prim : pxr::UsdPrimRange(stage->GetPseudoRoot(), predicate)) {
        if (!prim.IsA<pxr::UsdSkelRoot>()) continue;
        const pxr::UsdSkelRoot root(prim);
        cache.Populate(root, predicate);
        std::vector<pxr::UsdSkelBinding> bindings;
        cache.ComputeSkelBindings(root, &bindings, predicate);
        for (auto const& binding : bindings) {
            const pxr::UsdSkelSkeletonQuery skeleton = cache.GetSkelQuery(binding.GetSkeleton());
            pxr::VtMatrix4dArray transforms;
            if (!skeleton || !skeleton.ComputeSkinningTransforms(&transforms, time)) continue;
            const pxr::GfMatrix4d skeletonToWorld =
                xformCache.GetLocalToWorldTransform(binding.GetSkeleton().GetPrim());
            for (pxr::UsdSkelSkinningQuery const& query : binding.GetSkinningTargets()) {
                const pxr::UsdPrim target = query.GetPrim();
                if (!target.IsA<pxr::UsdGeomMesh>() || !query.HasJointInfluences()) continue;
                if (query.HasBlendShapes() && !warnedBlendShapes && !m_motionPass) {
                    std::cerr << "[USDMesh] UsdSkel blend shapes are not applied (first at "
                              << target.GetPath() << ")\n";
                    warnedBlendShapes = true;
                }
                prism::usd_detail::SkinnedMesh mesh;
                pxr::VtVec3fArray& points = mesh.points;
                if (!pxr::UsdGeomMesh(target).GetPointsAttr().Get(&points, time) ||
                    !query.ComputeSkinnedPoints(transforms, &points, time)) continue;
                const pxr::GfMatrix4d skeletonToMesh =
                    skeletonToWorld * xformCache.GetLocalToWorldTransform(target).GetInverse();
                for (auto& point : points) point = pxr::GfVec3f(skeletonToMesh.Transform(pxr::GfVec3d(point)));
                mesh.normals = prism::usd_detail::ReadNormals(pxr::UsdGeomMesh(target), time);
                pxr::VtValue& normals = mesh.normals.value;
                if (normals.Cast<pxr::VtVec3fArray>().IsHolding<pxr::VtVec3fArray>()) {
                    auto values = normals.UncheckedRemove<pxr::VtVec3fArray>();
                    if (SkinNormals(query, transforms, skeletonToMesh, time, points.size(), mesh.normals.interpolation,
                                    &values)) {
                        normals = pxr::VtValue::Take(values);
                    } else if (!warnedNormals && !m_motionPass) {
                        std::cerr << "[USDMesh] UsdSkel cannot skin the " << mesh.normals.interpolation << " normals of "
                                  << target.GetPath() << "; computed normals replace them (reported once)\n";
                        warnedNormals = true;
                    }
                }
                // Instances share their prototype's shape (shapeFor): an instance
                // proxy's points are keyed by its prototype prim, from the first
                // instance (the mesh-local points agree when the skeleton is inside
                // the prototype).
                if (target.IsInstanceProxy()) skinned->try_emplace(target.GetPrimInPrototype().GetPath(), std::move(mesh));
                else (*skinned)[target.GetPath()] = std::move(mesh);
            }
        }
    }
}

void USDMesh::addGprim(pxr::UsdPrim const& prim)
{
    const bool isMesh = prim.IsA<pxr::UsdGeomMesh>();
    const bool isSphere = prim.IsA<pxr::UsdGeomSphere>();
    const bool isCurves = prim.IsA<pxr::UsdGeomBasisCurves>();
    if (prim.IsA<pxr::UsdGeomNurbsCurves>()) {
        static std::once_flag warned;
        std::call_once(warned, [] { std::cerr << "[USDMesh] NurbsCurves are not supported and are skipped\n"; });
        return;
    }
    if (!isMesh && !isSphere && !isCurves && !prism::usd_detail::IsImplicitSurface(prim)) return;
    bool instanced = false;
    std::vector<Instance> placements = placementsOf(prim, &instanced);
    if (!instanced) {
        Instance world;
        world.toWorld = m_xformCache->GetLocalToWorldTransform(prim);
        placements = {world};
    }
    for (Instance const& placement : placements) {
        // Native instances resolve bindings, visibility and purpose
        // through the instance proxy of the prototype prim.
        pxr::UsdPrim proxy = placement.prototypeRoot.IsEmpty() ? prim
            : prim.GetStage()->GetPrimAtPath(placement.proxyOf(prim.GetPath()));
        if (!proxy) proxy = prim;
        PlacementIds ids;
        ids.primId = primId(prim.GetPath(), placement.instancers);
        ids.instanceId = placement.instanceId;
        ids.path = proxy.GetPath();
        for (auto level = placement.chain.rbegin(); level != placement.chain.rend(); ++level)
            if (!level->native && !(ids.instancers.empty() ? ids.path : ids.instancers.back()).HasPrefix(level->path))
                ids.instancers.push_back(level->path);
        // Hidden placements keep their prim id (the delegate numbers them
        // too) but are not converted.
        if (!eligible(proxy, placement.chain)) continue;
        ids.shadowCatcher = isShadowCatcher(ids, proxy, placement.chain);
        m_shadowCatchers = m_shadowCatchers || ids.shadowCatcher;
        const bool enabled = true;
        Material* material = boundMaterial(proxy);
        if (!material) material = fallbackMaterial(prim);
        if (isSphere) {
            captureSphere(pxr::UsdGeomSphere(prim), placement.toWorld, material, enabled, ids,
                          instancePrimvars(placement.chain));
            continue;
        }
        if (isCurves) {
            const size_t curves = curvesFor(prim);
            if (curves != SIZE_MAX)
                m_curvePlacements.push_back({curves, placement.toWorld, material, ids,
                                             instancePrimvars(placement.chain), {}, prim.GetPath()});
            continue;
        }
        MeshPlacement mesh;
        mesh.shape = shapeFor(prim, instanced);
        mesh.world = placement.toWorld;
        mesh.material = material;
        mesh.subsetMaterials = subsetMaterials(proxy);
        mesh.gprim = prim.GetPath();
        mesh.enabled = enabled;
        mesh.ids = ids;
        mesh.instancePrimvars = instancePrimvars(placement.chain);
        m_meshPlacements.push_back(std::move(mesh));
    }
}

namespace {

// The stage's native instancing prototypes by their first instance's path. The stage numbers
// them (/__Prototype_<n>) in the order its parallel composition finds them, which changes from
// one load to the next: placed in that order, their meshes would put the materials, and so the
// programs of the GPU kernel, in another order on each load. An instance inside another
// prototype is named by that prototype's key.
std::vector<pxr::UsdPrim> StablePrototypeOrder(pxr::UsdStage const& stage)
{
    std::vector<pxr::UsdPrim> prototypes = stage.GetPrototypes();
    std::map<pxr::SdfPath, std::string> keys;
    std::function<std::string const&(pxr::UsdPrim const&)> keyOf = [&](pxr::UsdPrim const& prototype)
        -> std::string const& {
        if (auto found = keys.find(prototype.GetPath()); found != keys.end()) return found->second;
        std::string key;
        bool first = true;
        for (pxr::UsdPrim const& instance : prototype.GetInstances()) {
            std::string name = instance.GetPath().GetString();
            pxr::UsdPrim outer = instance.GetParent();
            while (outer && !outer.IsPrototype()) outer = outer.GetParent();
            if (outer && outer != prototype)
                name = keyOf(outer) + name.substr(outer.GetPath().GetString().size());
            if (first || name < key) key = std::move(name);
            first = false;
        }
        return keys.emplace(prototype.GetPath(), std::move(key)).first->second;
    };
    std::vector<std::pair<std::string, pxr::UsdPrim>> keyed;
    for (pxr::UsdPrim const& prototype : prototypes) keyed.emplace_back(keyOf(prototype), prototype);
    std::sort(keyed.begin(), keyed.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
    for (size_t i = 0; i < keyed.size(); ++i) prototypes[i] = keyed[i].second;
    return prototypes;
}

} // namespace

std::vector<pxr::UsdPrim> USDMesh::collectPrototypeRoots(pxr::UsdStageRefPtr const& stage)
{
    // PointInstancer prototype roots and the instancers listing them,
    // including instancers inside native prototypes.
    std::vector<pxr::UsdPrim> roots{stage->GetPseudoRoot()};
    for (pxr::UsdPrim const& prototype : StablePrototypeOrder(*stage)) roots.push_back(prototype);
    for (pxr::UsdPrim const& root : roots) {
        for (pxr::UsdPrim const& prim : pxr::UsdPrimRange(root, prism::usd_detail::LoadedPrims())) {
            if (!prim.IsA<pxr::UsdGeomPointInstancer>()) continue;
            pxr::SdfPathVector targets;
            pxr::UsdGeomPointInstancer(prim).GetPrototypesRel().GetForwardedTargets(&targets);
            for (size_t i = 0; i < targets.size(); ++i)
                m_prototypeRoots[targets[i]].emplace_back(prim, int(i));
        }
    }
    return roots;
}

void USDMesh::collectGeometry(pxr::UsdStageRefPtr const& stage)
{
    m_xformCache = std::make_unique<pxr::UsdGeomXformCache>(m_options.time);
    skinMeshes(stage);
    const std::vector<pxr::UsdPrim> roots = collectPrototypeRoots(stage);
    // Gprims in traversal order (the delegate numbers prims so), then the
    // prims of native prototypes.
    for (pxr::UsdPrim const& root : roots)
        for (pxr::UsdPrim const& prim : pxr::UsdPrimRange(root, prism::usd_detail::LoadedPrims())) addGprim(prim);
    tbb::parallel_for(size_t(0), m_shapes.size(), [&](size_t i) { readShape(*m_shapes[i]); });
    for (auto const& shape : m_shapes)
        if (!shape->source && shape->prim.IsA<pxr::UsdGeomMesh>())
            std::cerr << "[USDMesh] Missing required attributes on " << shape->prim.GetPath() << "\n";
    if (prism::motion::Open(m_options.shutter) && m_options.time.IsNumeric()) collectMotion(stage, roots);
}

std::vector<USDMesh::PlacedLight> USDMesh::placeLights(pxr::UsdStageRefPtr const& stage, pxr::UsdTimeCode time,
                                                       std::vector<double> const& motionTimes)
{
    auto instancesOf = [](USDMesh& placer, pxr::UsdPrim const& prim) {
        bool instanced = false;
        std::vector<Instance> instances = placer.placementsOf(prim, &instanced);
        if (!instanced) {
            Instance world;
            world.toWorld = placer.m_xformCache->GetLocalToWorldTransform(prim);
            instances = {world};
        }
        return instances;
    };
    std::vector<PlacedLight> lights;
    std::vector<std::vector<size_t>> sources;  // the instance of each placement, by light
    USDMesh frame(time);
    for (pxr::UsdPrim const& root : frame.collectPrototypeRoots(stage))
        for (pxr::UsdPrim const& prim : pxr::UsdPrimRange(root, prism::usd_detail::LoadedPrims())) {
            if (!prim.HasAPI<pxr::UsdLuxLightAPI>()) continue;
            PlacedLight light;
            light.prim = prim;
            std::vector<size_t> used;
            const std::vector<Instance> instances = instancesOf(frame, prim);
            for (size_t i = 0; i < instances.size(); ++i) {
                Instance const& instance = instances[i];
                pxr::UsdPrim proxy = instance.prototypeRoot.IsEmpty() ? prim
                    : stage->GetPrimAtPath(instance.proxyOf(prim.GetPath()));
                if (!proxy) proxy = prim;
                if (!frame.visible(proxy, instance.chain)) continue;
                if (!instance.chain.empty() && prism::usd::HiddenByScale(instance.toWorld)) continue;
                // The authored place goes first: a dome, which lights once, uses it.
                const bool first = instance.chain.empty() || used.empty();
                if (first) light.path = proxy.GetPath();
                light.placements.insert(first ? light.placements.begin() : light.placements.end(),
                                        LightPlacement{instance.toWorld, {}});
                used.insert(first ? used.begin() : used.end(), i);
            }
            if (light.placements.empty()) continue;
            lights.push_back(std::move(light));
            sources.push_back(std::move(used));
        }
    for (double offset : motionTimes) {
        // The instances of the frame time in the same order, as in transformPass.
        USDMesh pass(pxr::UsdTimeCode(time.GetValue() + offset));
        pass.m_prototypeRoots = frame.m_prototypeRoots;
        pass.m_motionPass = true;
        pass.m_motionBase = time;
        for (size_t l = 0; l < lights.size(); ++l) {
            const std::vector<Instance> instances = instancesOf(pass, lights[l].prim);
            for (size_t p = 0; p < lights[l].placements.size(); ++p) {
                LightPlacement& placement = lights[l].placements[p];
                placement.worldSamples.push_back(sources[l][p] < instances.size() ? instances[sources[l][p]].toWorld
                                                                                  : placement.world);
            }
        }
    }
    return lights;
}

void USDMesh::transformPass(pxr::UsdTimeCode time, std::vector<pxr::UsdPrim> const& roots,
                   std::map<PlacementKey, pxr::GfMatrix4d>* worlds)
{
    const pxr::UsdTimeCode saved = m_options.time;
    auto savedCache = std::move(m_xformCache);
    auto savedInstancers = std::move(m_instancerData);
    auto savedPlacements = std::move(m_placementCache);
    m_instancerData.clear();
    m_placementCache.clear();
    m_options.time = time;
    m_xformCache = std::make_unique<pxr::UsdGeomXformCache>(time);
    m_motionPass = true;
    for (pxr::UsdPrim const& root : roots)
        for (pxr::UsdPrim const& prim : pxr::UsdPrimRange(root, prism::usd_detail::LoadedPrims())) {
            if (!prim.IsA<pxr::UsdGeomMesh>() && !prim.IsA<pxr::UsdGeomSphere>() &&
                !prim.IsA<pxr::UsdGeomBasisCurves>() && !prism::usd_detail::IsImplicitSurface(prim))
                continue;
            bool instanced = false;
            std::vector<Instance> placements = placementsOf(prim, &instanced);
            if (!instanced) {
                Instance world;
                world.toWorld = m_xformCache->GetLocalToWorldTransform(prim);
                placements = {world};
            }
            for (Instance const& placement : placements) {
                auto id = m_primIds.find({prim.GetPath(), placement.instancers});
                if (id == m_primIds.end()) continue;
                (*worlds)[{id->second, placement.instanceId}] = placement.toWorld;
            }
        }
    m_motionPass = false;
    m_options.time = saved;
    m_xformCache = std::move(savedCache);
    m_instancerData = std::move(savedInstancers);
    m_placementCache = std::move(savedPlacements);
}

void USDMesh::collectMotion(pxr::UsdStageRefPtr const& stage, std::vector<pxr::UsdPrim> const& roots)
{
    m_motionTimes = prism::usd::MotionSampleTimes(stage, m_options.time, m_options.shutter);
    if (m_motionTimes.empty()) return;
    const double frame = m_options.time.GetValue();
    m_motionBase = m_options.time;
    const size_t steps = m_motionTimes.size();
    std::vector<std::map<PlacementKey, pxr::GfMatrix4d>> worlds(steps);
    for (size_t k = 0; k < steps; ++k)
        transformPass(pxr::UsdTimeCode(frame + m_motionTimes[k]), roots, &worlds[k]);
    auto samplesOf = [&](PlacementIds const& ids, pxr::GfMatrix4d const& world) {
        std::vector<pxr::GfMatrix4d> samples(steps, world);
        bool moves = false;
        for (size_t k = 0; k < steps; ++k) {
            auto found = worlds[k].find({ids.primId, ids.instanceId});
            if (found != worlds[k].end()) samples[k] = found->second;
            if (k > 0 && samples[k] != samples[0]) moves = true;
        }
        if (!moves) samples.clear();
        return samples;
    };
    size_t moving = 0, deforming = 0;
    for (auto& placement : m_meshPlacements) {
        placement.worldSamples = samplesOf(placement.ids, placement.world);
        moving += !placement.worldSamples.empty();
    }
    for (auto& placement : m_spherePlacements) {
        placement.worldSamples = samplesOf(placement.ids, placement.world);
        moving += !placement.worldSamples.empty();
    }
    for (auto& placement : m_curvePlacements) {
        placement.worldSamples = samplesOf(placement.ids, placement.world);
        moving += !placement.worldSamples.empty();
    }
    // Points: skinned meshes by UsdSkel at each time, the others by
    // ComputePointsAtTimes.
    std::vector<prism::usd_detail::SkinnedMeshes> skinned;
    if (!m_skinnedMeshes.empty()) {
        skinned.resize(steps);
        m_motionPass = true;
        for (size_t k = 0; k < steps; ++k) {
            const pxr::UsdTimeCode time(frame + m_motionTimes[k]);
            pxr::UsdGeomXformCache cache(time);
            skinMeshesAt(stage, time, cache, &skinned[k]);
        }
        m_motionPass = false;
    }
    std::vector<pxr::UsdTimeCode> times;
    for (double offset : m_motionTimes) times.emplace_back(frame + offset);
    for (auto& shape : m_shapes) {
        if (!shape->source || !shape->prim.IsA<pxr::UsdGeomMesh>()) continue;
        pxr::VtValue const& base = shape->source->points.value;
        if (!base.IsHolding<pxr::VtVec3fArray>()) continue;
        const size_t count = base.UncheckedGet<pxr::VtVec3fArray>().size();
        const pxr::UsdGeomMesh mesh(shape->prim);
        std::vector<pxr::VtVec3fArray> samples, normals;
        if (m_skinnedMeshes.contains(shape->prim.GetPath())) {
            for (size_t k = 0; k < steps; ++k) {
                auto found = skinned[k].find(shape->prim.GetPath());
                if (found == skinned[k].end()) break;
                samples.push_back(found->second.points);
                pxr::VtValue const& skinnedNormals = found->second.normals.value;
                if (skinnedNormals.IsHolding<pxr::VtVec3fArray>())
                    normals.push_back(skinnedNormals.UncheckedGet<pxr::VtVec3fArray>());
            }
        } else if (mesh.GetPointsAttr().ValueMightBeTimeVarying() ||
                   mesh.GetVelocitiesAttr().HasAuthoredValue()) {
            if (!mesh.ComputePointsAtTimes(&samples, times, m_options.time)) samples.clear();
        }
        if (samples.size() != steps) continue;
        bool moves = false, consistent = true;
        for (auto const& points : samples) {
            if (points.size() != count) consistent = false;
            else if (points != samples.front()) moves = true;
        }
        if (!consistent || !moves) continue;
        shape->pointSamples = std::make_shared<const std::vector<pxr::VtVec3fArray>>(std::move(samples));
        const size_t normalCount = prism::usd::View(shape->source->normals).size;
        if (normals.size() == steps && std::all_of(normals.begin(), normals.end(), [&](auto const& n) { return n.size() == normalCount; }))
            shape->normalSamples = std::make_shared<const std::vector<pxr::VtVec3fArray>>(std::move(normals));
        ++deforming;
    }
    // Curves keep their points at the frame time.
    for (auto const& [path, index] : m_curvesOfPrim) {
        if (index == SIZE_MAX) continue;
        const pxr::UsdGeomPointBased curves(stage->GetPrimAtPath(path));
        if (!curves.GetPointsAttr().ValueMightBeTimeVarying() && !curves.GetVelocitiesAttr().HasAuthoredValue()) continue;
        std::vector<pxr::VtVec3fArray> samples;
        if (!curves.ComputePointsAtTimes(&samples, times, m_options.time)) continue;
        if (std::any_of(samples.begin(), samples.end(), [&](auto const& points) { return points != samples.front(); })) {
            prism::motion::WarnDeformingCurves(path.GetString());
            break;
        }
    }
    std::cout << "[USDMesh] motion blur: " << steps << " sample times over the shutter [" << m_options.shutter.open
              << ", " << m_options.shutter.close << "]; " << moving << " moving placement(s), " << deforming
              << " deforming mesh(es)\n";
}

void USDMesh::captureSphere(const pxr::UsdGeomSphere& sphere, const pxr::GfMatrix4d& transform, Material* material,
                   bool enabled, PlacementIds ids, std::shared_ptr<const InstancePrimvars> primvars) {
    double radius = 1;
    sphere.GetRadiusAttr().Get(&radius, m_options.time);
    if (!(radius > 0) || !std::isfinite(radius) ||
        !std::isfinite(float(radius)) || std::abs(transform.GetDeterminant()) < 1e-15) {
        std::cerr << "[USDMesh] Invalid analytic sphere: " << sphere.GetPath() << '\n';
        return;
    }
    m_spherePlacements.push_back({float(radius), transform, material, enabled, std::move(ids),
                                  std::move(primvars), {}, sphere.GetPath()});
}
