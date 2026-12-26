#pragma once

#include "core/internal_export.h"
#include <memory>
#include <cstdint>
#include <string>
#include <vector>
#include <functional>
#include <thread>

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/imaging/hd/dataSourceTypeDefs.h>

#include "renderer/material_settings.h"
#include "renderer/renderer_options.h"
#include "material/materialx/shared_mdl_context.h"

#include <prism/material.h>

class Material;
namespace mdl { class Context; }
namespace prism { class MaterialOutputs; }

namespace prism::materials {

struct VolumeMaterial;

// The problem of a surface output that leads to a node without a shader PrismRT can use: the
// node's `id` is in no MaterialX library, or it has none.
std::string UnknownSurfaceNode(std::string const& node, std::string const& id);

// SharedMdlContext(), the process-lifetime MDL runtime, is the core's
// (shared_mdl_context.h).

// Converts scene-index material data sources to PrismRT MDL materials. The
// service owns the resulting materials. Prefetch captures Hydra data on the
// calling sync thread, then compiles immutable MaterialX inputs in parallel.
// Both front ends use it: the Hydra delegate with its scene index's material
// prims, the standalone CLI (src/usd/usd_material_bindings.cpp) with data sources it builds
// from the composed UsdShade networks.
class PRISM_USD_INTERNAL_API MaterialService {
public:
    struct Request {
        pxr::HdContainerDataSourceHandle dataSource;
        pxr::SdfPath path;
    };
    struct MaterialStats {
        uint64_t cacheAccountedBytes = 0; // Known code, argument and XML bytes; SDK overhead excluded.
        uint64_t unusedCacheBytes = 0;
        uint64_t cacheEvictions = 0;
        uint64_t preparationPeakReservedBytes = 0;
        uint64_t requests = 0;
        uint64_t pathCacheHits = 0;
        uint64_t contentCacheHits = 0;
        uint64_t earlyCacheHits = 0;
        uint64_t conversionCalls = 0;
        uint64_t generationCalls = 0;
        uint64_t templateCacheHits = 0;
        uint64_t compilations = 0;
        // Compilations whose program has class parameters folded to constants.
        uint64_t foldedCompilations = 0;
        uint64_t nativeJits = 0;
        uint64_t sdkTranslationCalls = 0;
        uint64_t programCacheHits = 0;
        uint64_t bindingCreations = 0;
        uint64_t fallbackTranslations = 0;
        uint64_t persistentGenerationCacheHits = 0;
        uint64_t sdkTextureFallbacks = 0;
        uint64_t customTextureTargets = 0;
        uint64_t jobs = 0;
        uint64_t failures = 0;
        uint64_t textureBytes = 0;
        double conversionSeconds = 0.0;
        double compilationSeconds = 0.0;
        double generationSeconds = 0.0;
        double classCompilationSeconds = 0.0;
        double nativeJitSeconds = 0.0;
        double programWaitSeconds = 0.0;
        double resourceReadSeconds = 0.0;
        double batchWallSeconds = 0.0;
        double workerCpuSeconds = 0.0;
        // Duration of the finished pre-warm of this service's key, and time
        // Prefetch/Resolve of this service spent waiting for a running one.
        double prewarmSeconds = 0.0;
        double prewarmWaitSeconds = 0.0;
        // Pre-warm jobs started in this process, for every key.
        uint64_t prewarmJobs = 0;
    };
    // The MaterialX library and MDL paths, the cache directory, the compile
    // policy and the worker counts come from `options` (the renderer's;
    // an empty MDL path is <libraries>/mdl); `materials` holds the colour
    // management every material compiles in (the renderer's current one).
    // An association scope with this bit set is private: the service reuses
    // no early-cache entry, template or compiled material that services of
    // other scopes recorded, so that its materials compile the same whatever
    // was loaded before in the process (programs compiled the same way are
    // still shared).
    static constexpr uint64_t kPrivateScope = uint64_t(1) << 63;
    MaterialService(mdl::Context* context,
                    prism::RendererOptions const& options,
                    prism::MaterialSettings materials,
                    uint64_t associationScope = 0);
    ~MaterialService();

    MaterialService(const MaterialService&) = delete;
    MaterialService& operator=(const MaterialService&) = delete;

    // materialPrimDataSource is the data source of an HdMaterial prim, as
    // returned by HdSceneIndexBase::GetPrim(materialPath).dataSource.
    // Returns nullptr when no supported network or MDL context is available.
    // Records are cached by path until Invalidate/InvalidateAll. Callers must
    // forward material dirty notices. InvalidateAll is the explicit reload
    // boundary for resolver-backed resources; ordinary filesystem textures are
    // guarded by size and modification time across service recreation.
    // Data-source pointer identity is not a reliable change notification.
    std::shared_ptr<Material> Resolve(
        const pxr::HdContainerDataSourceHandle& materialPrimDataSource,
        const pxr::SdfPath& materialPath);

    // The volume material of a material prim (volume_material.h), compiled
    // once per document. Null when it has no volume output; one that cannot
    // be used has a problem and no shader.
    std::shared_ptr<const VolumeMaterial> ResolveVolume(
        const pxr::HdContainerDataSourceHandle& materialPrimDataSource,
        const pxr::SdfPath& materialPath);

    // Starts, on a std::async thread, the scene-independent initialization the
    // first material would otherwise pay: the MaterialX libraries of USD's
    // converter and of the generator, idle worker generators, MDL search
    // paths and the MaterialX MDL support modules. Runs at most once per
    // process for this context and MaterialX library/MDL paths; thread-safe.
    // Prefetch and Resolve wait for a running pre-warm of the same key, and
    // the destructor waits for one this service started. A failure is logged
    // and materials then initialize on first use. MaterialOptions::prewarm
    // (PRISM_MATERIAL_PREWARM=0) disables it.
    void Prewarm();
    // Blocks until the pre-warm of this service's key, if any, has finished.
    void WaitForPrewarm();

    // Whether a material prim can displace geometry: only a network with a
    // connected displacement terminal can, unless UsdPreviewSurface feeds it.
    // Reads the network; compiles nothing.
    static bool MayDisplace(const pxr::HdContainerDataSourceHandle& materialPrimDataSource);

    // A digest of what the material prim's displacement terminal reads (nodes, values and
    // connections), 0 without one: edits of the surface alone leave it as it was. Reads the
    // network only.
    static size_t DisplacementDigest(const pxr::HdContainerDataSourceHandle& materialPrimDataSource,
                                     const pxr::SdfPath& materialPath);

    // Whether the material prim's network is free of the tangent frame (what
    // Resolve records on the compiled material; src/material/materialx/tangent_frame.h).
    // Reads the network only, so it answers while the material still compiles.
    // False for anything unknown.
    static bool TangentFrameFree(const pxr::HdContainerDataSourceHandle& materialPrimDataSource,
                                 const pxr::SdfPath& materialPath);

    // Back faces of double-sided geometry (USD doubleSided) shade like their
    // front faces, as a double-sided glTF material does. MDL emits from the
    // front side of a closed surface only, so the back of a double-sided
    // emitter would stay black: geometry with doubleSided bound to a material
    // whose surface is an emissive gltf_pbr (emissive connected or not
    // black) that is not a solid (thickness unconnected and 0) binds the
    // material's back-surface variant instead, the same network converted
    // with the surface also as its backsurfaceshader, which DocumentLoader
    // makes thin-walled (gltf-pbr-thin-walled). The front ends request it
    // through BackSurfaceVariant at BackSurfaceVariantPath (a property path of
    // the material, so the material's dirty notices and subtree invalidations
    // reach it). Null when the material needs no variant. Reads the network
    // only; compiles nothing.
    static pxr::HdContainerDataSourceHandle BackSurfaceVariant(
        const pxr::HdContainerDataSourceHandle& materialPrimDataSource, const pxr::SdfPath& materialPath);
    static pxr::SdfPath BackSurfaceVariantPath(const pxr::SdfPath& materialPath);

    // Captures a batch on the calling Hydra sync thread, then resolves it with
    // a bounded worker pool, converting on the workers. Do not call this from
    // multiple sync threads.
    void Prefetch(const std::vector<Request>& requests,
                  const std::function<bool()>& cancelled = {});
    // Material outputs (material AOVs) declared for every material
    // (SceneOptions::materialOutputs), for the materials of `requests` (each
    // resolved before through Prefetch/Resolve): from each material's own
    // converted document (a template binding's too), each output that its
    // document has the source of, compiled into programs of their own on the
    // service's worker pool. The render materials, their programs, the
    // template sharing and every cache record stay as they are: the
    // documents are converted again where needed, and nothing is published.
    // Null where no output applies and for the materials left when
    // `cancelled` ends it; FailedMaterialOutputs where the compile failed.
    std::vector<std::shared_ptr<prism::MaterialOutputs>> ResolveOutputs(
        const std::vector<Request>& requests, const std::vector<prism::MaterialOutputDesc>& outputs,
        const std::function<bool()>& cancelled = {});
    // Partitions process-wide records by the caller's resource generation.
    void SetResourceRevision(uint64_t revision);
    // The compile policy of later Prefetch batches (initially the options').
    void SetCompileMode(prism::MaterialOptions::CompileMode mode);
    // Edited materials (compile modes that fold). An edit of a folded value
    // compiles its material folded with the values edited so far kept as
    // arguments, which the association scope remembers, so that later edits
    // of those values bind arguments and an edit of another value compiles
    // once more. Off for builds whose values may have changed with the time
    // rather than by an edit.
    void SetPromoteEdits(bool promote);
    // The scope's materials compiled so.
    std::vector<pxr::SdfPath> PromotedMaterials() const;
    // This service compiles them folded again, each alone, and leaves the
    // scope's record as it is until CommitRefold.
    void SetRefold(const std::vector<pxr::SdfPath>& paths);
    void CommitRefold();
    void SetParallelTexturePreparation(bool parallel);
    // These also invalidate matching process-wide conversion records.
    void Invalidate(const pxr::SdfPath& path, bool subtree = false);
    // Drops only path-to-result shortcuts. Immutable exact graph/content
    // records remain eligible when a recapture proves that they still match.
    // An empty path drops every association owned by this service.
    void InvalidateAssociations(const pxr::SdfPath& path,
                                bool subtree = false);
    // Marks matching material paths dirty and removes their process-wide
    // early associations. Canonical content/program caches remain immutable.
    void InvalidateResources(const pxr::SdfPath& path,
                             bool subtree = false);
    // Explicitly reload a resolved filesystem resource, including edits that
    // preserve size/mtime. Call on the synchronization thread. The returned
    // dependent paths must be scheduled for snapshot replacement by the caller.
    // Existing bindings remain valid; compatible programs are retained.
    std::vector<pxr::SdfPath> ReloadResource(const std::string& resolvedPath);
    // The key ReloadResource matches files by: the weakly canonical generic
    // path, lower case on Windows, so any spelling of one file agrees.
    static std::string ResourceKey(const std::string& path);
    // The resolved paths of the textures this service's materials read that
    // a resolver serves from memory (neither local files nor package members;
    // the Hydra delegate checks their modification stamps between frames),
    // and the generation of the resource records they were read at.
    std::vector<std::string> MemoryResources(uint64_t* generation = nullptr) const;
    // Changes whenever the materials' resource records may have changed.
    uint64_t ResourceGeneration() const;
    // Takes over `previous`'s file dependencies of the materials this service
    // has not resolved itself, so ReloadResource still finds them after an
    // incremental build that resolved only some materials.
    void InheritResourceDependencies(const MaterialService& previous);
    void InvalidateAll();
    MaterialStats GetStats() const;

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

// Starts, on a thread of its own, what the first material waits for and
// nothing in the scene decides: the shared MDL context (SharedMdlContext), then
// the pre-warm of a service with these options and the default colour
// management. A front end calls it before it opens its scene, so both overlap
// the stage open and the plug-in and delegate loading; its service's Prewarm
// then joins this pre-warm (same key) or finds it done. Returns the thread,
// which the caller joins before it exits; an empty thread when the pre-warm
// is off or there are no MaterialX libraries. Failures are logged by the
// pre-warm and repeated by the service that next needs the context.
PRISM_USD_INTERNAL_API std::thread StartEarlyPrewarm(prism::RendererOptions options);

// Waits for pre-warms still loading MDL modules. Hosts call it before exit: on
// macOS and Linux exit() destroys the SDK under that thread, and an exit
// handler would run too late.
PRISM_USD_INTERNAL_API void WaitForPrewarms();

} // namespace prism::materials

