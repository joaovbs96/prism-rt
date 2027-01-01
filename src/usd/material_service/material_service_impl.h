#pragma once

// Shared by the material service's sources: the process-wide records
// (material_service_cache.cpp), the texture work of a network
// (texture_assets.cpp), the pre-warms (prewarm.cpp) and MaterialService::Impl,
// whose conversion is in material_service.cpp and its compile in the cache's.
#include "material_service.h"
#include "volume_material.h"

#include "material/mdl/context.h"
#include "material/materialx/usd_network.h"
#include "material/materialx/captured_material.h"
#include "material/materialx/resolved_resource.h"
#include "material/materialx/prepared_template.h"
#include "material/materialx/preview_surface.h"
#include "material/materialx/tangent_frame.h"
#include "material/materialx/ordered_network_interface.h"
#include "material/materialx/support_modules.h"
#include "usd/mtlx_color_space.h"
#include "material/mdl/mdl_material.h"
#include "material/class_sharing.h"
#include "material/material_pipeline.h"
#include "cache/cache_formats.h"
#include "core/resource_limits.h"
#include "core/utf8_path.h"
#include "core/load_profile.h"
#include "color/color_management.h"
#include "core/progress.h"

#include <pxr/base/tf/stringUtils.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/ar/resolverContextBinder.h>
#include <pxr/usd/ar/asset.h>
#include <pxr/usd/ar/resolverContext.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/base/vt/value.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/imaging/hd/dataSourceMaterialNetworkInterface.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/imaging/hd/materialNetworkSchema.h>
#include <pxr/imaging/hd/materialConnectionSchema.h>
#include <pxr/imaging/hd/materialNodeSchema.h>
#include <pxr/imaging/hd/materialNodeParameterSchema.h>
#include <pxr/imaging/hdMtlx/hdMtlx.h>

#include <MaterialXCore/Document.h>
#include <MaterialXCore/Node.h>
#include <MaterialXFormat/XmlIo.h>
#include <OpenImageIO/hash.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <set>
#include <optional>
#include <numeric>
#include <functional>
#include <sstream>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <tbb/task_arena.h>
#include <tbb/task_group.h>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

PXR_NAMESPACE_USING_DIRECTIVE
namespace mx = MaterialX;

namespace prism::materials::service_detail {

using NetworkSnapshot = prism::materialx::CapturedMaterialGraph;
using FileDependency = prism::materialx::CapturedFileDependency;

using CompatibleTemplate = prism::materialx::CompatibleMaterialTemplate;
using CompatibleBinding = prism::materialx::CompatibleBinding;

using TemplateValueKey = std::pair<TfToken, TfToken>;

// Material conversions run on several workers. They read hdMtlx's shared
// standard library (HdMtlxStdLibraries), which hdMtlx extends itself when a
// network uses a node definition the library lacks (an Sdr-registered
// asset implementation, or a v1.38 swizzle). Readers share this lock; a
// network that may extend the library converts alone.
inline std::shared_mutex& HdMtlxLibraryMutex()
{
    static std::shared_mutex mutex;
    return mutex;
}

// Whether a node feeds itself through its connections, from any terminal. Both
// conversions (NetworkDocument, hdMtlx's) walk upstream connections
// recursively and would not end on a cycle.
bool HasConnectionCycle(HdMaterialNetworkInterface const& net);

struct SharedCacheEntry {
    std::string xml;
    std::shared_ptr<Material> material;
    uint64_t bytes = 0;
    uint64_t lastUse = 0;
};

struct EarlyCacheEntry {
    SdfPath path;
    std::string libraries, mdlPath;
    // MaterialSettings::Identity of the service that compiled the material.
    std::string materialIdentity;
    uint64_t resourceRevision = 0;
    ArResolverContext resolverContext;
    NetworkSnapshot network;
    std::vector<FileDependency> dependencies;
    std::weak_ptr<Material> material;
    // Compiled for edits (EditedMaterials::promoted).
    bool editable = false;
    // The record scope of the service that compiled it (MaterialService::Impl::recordScope).
    uint64_t scope = 0;
};

struct ConversionArtifact {
    std::string libraries, mdlPath;
    uint64_t resourceRevision = 0;
    ArResolverContext resolverContext;
    NetworkSnapshot network;
    std::vector<FileDependency> dependencies;
    std::string xml, artifactKey, materialName;
    std::filesystem::path mtlxPath;
};
constexpr size_t kConversionArtifactLimit = 2048;

// One texture file as ResolveTextureAssets materializes it, owned so that
// worker threads never touch a captured graph or a Hydra data source.
struct TextureWork {
    std::string authored, preResolved;
    ArResolverContext resolverContext;
    std::string sourceVersion, extension;
    // An srgb_texture file of a colour image node, which the texture runtime
    // prepares decoded (MDLGenerator::predecodeSrgbImages).
    bool srgb = false;
    // Its alpha is the material's cutout: read under its marked name
    // (materialx::MarkCutoutTextures).
    bool cutout = false;
    // No lobe reads it: the document names it, but nothing samples it.
    bool unread = false;
};

struct PrewarmResult {
    double seconds = 0.0;
    std::string error;
};

// The process-wide records (material_service_cache.cpp).
bool TemplateDebug();
extern std::mutex gMaterialCacheMutex;
extern std::condition_variable gMaterialCacheCondition;
extern std::unordered_set<std::string> gMaterialCompiling;
extern std::unordered_map<std::string, SharedCacheEntry>& gMaterialCache;
// gMaterialCache holds a document's programs by compile recipe
// (MaterialService::Impl::RecipeKey); this maps the document's key to its
// latest program's, per association scope (MaterialService::Impl::LatestKey).
extern std::unordered_map<std::string, std::string>& gMaterialCacheLatest;
extern uint64_t gCacheClock;
extern uint64_t gCacheEvictions;
void TrimUnusedMaterialsLocked();
extern std::vector<EarlyCacheEntry>& gEarlyMaterialCache;
extern std::atomic<uint64_t> gEarlyCacheReloadGeneration;
extern std::unordered_map<uint64_t, uint64_t> gAssociationReloadGenerations;
extern std::unordered_map<uint64_t,
    std::unordered_map<SdfPath, uint64_t, SdfPath::Hash>> gAssociationGenerations;
extern std::unordered_map<uint64_t, uint64_t> gAssociationScopeUsers;
// The materials of one association scope (a render delegate) whose values
// were edited. Services come and go with the delegate's builds; this record
// stays with the scope (gMaterialCacheMutex).
struct EditedMaterials {
    // Resolved in this scope: a later rejection of a template over folded
    // values is an edit, not a first load.
    std::unordered_set<SdfPath, SdfPath::Hash> resolved;
    // Edited: they compile folded with the values edited so far kept as
    // arguments (values), so that later edits of those values bind.
    std::unordered_set<SdfPath, SdfPath::Hash> promoted;
    std::unordered_map<SdfPath, std::vector<TemplateValueKey>, SdfPath::Hash> values;
};
extern std::unordered_map<uint64_t, EditedMaterials>& gEditedMaterials;
extern std::vector<ConversionArtifact>& gConversionArtifacts;
bool TemplateStructure(NetworkSnapshot graph, NetworkSnapshot* structure);
std::string HashText(const std::string& text);
PRISM_USD_INTERNAL_API bool PublishImmutableText(const std::filesystem::path& cacheDir,
                                                 const std::string& key, const std::string& text,
                                                 std::filesystem::path* published);

// The image that stands in for a RenderMan texture, which cannot be read
// (texture_assets.cpp). Empty when none is needed or found.
std::string ReadableImageSubstitute(const std::string& path);

// A network's textures (texture_assets.cpp). `dropped` is set when one cannot
// be found or read: its image node then uses its default.
std::string ResolveTextureAssets(HdMaterialNetworkInterface& net,
                                 const std::filesystem::path& cacheDir,
                                 const ArResolverContext& resolverContext,
                                 const std::string& sourceVersion,
                                 uint64_t* bytesRead,
                                 bool* dropped);
void CollectTextureWork(const NetworkSnapshot& network,
                        const ArResolverContext& resolverContext,
                        const std::string& sourceVersion,
                        std::unordered_set<std::string>* seen,
                        std::vector<TextureWork>* result);

// The pre-warms (prewarm.cpp).
extern std::mutex gPrewarmMutex;
extern std::map<std::string, std::shared_future<PrewarmResult>>& gPrewarms;
extern std::atomic<uint64_t> gPrewarmJobs;
std::string PrewarmContextPrefix(const mdl::Context* context);
// hdMtlx's standard library (HdMtlxStdLibraries), read from `libraries` where
// hdMtlx cannot: on Windows it lists folders in the code page of the process.
const mx::DocumentPtr& StandardLibrary(const std::string& libraries);

} // namespace prism::materials::service_detail

namespace prism::materials {

class MaterialService::Impl {
public:
    struct Prepared {
        HdContainerDataSourceHandle source;
        SdfPath path;
        std::string xml, key, materialName;
        std::filesystem::path mtlxPath;
        std::shared_ptr<Material> cached;
        std::shared_ptr<MDLMaterial> templatePrototype;
        std::vector<service_detail::CompatibleBinding> templateBindings;
        service_detail::NetworkSnapshot network;
        // Provenance graph for the converted document. It can differ only in
        // source node names when a canonical graph reused another frontend's
        // conversion artifact.
        service_detail::NetworkSnapshot conversionNetwork;
        ArResolverContext resolverContext;
        std::vector<service_detail::FileDependency> dependencies;
        bool earlyCacheEligible = false;
        bool capturedOnly = false;
        // Prefetch compile policy: fold every class parameter except resources
        // and the captured template values in keptValues. A shared folded
        // program serves a template group; an unshared one a single material.
        bool foldParameters = false;
        bool shareFoldedProgram = false;
        // The material's values were edited (PromoteEdited): it compiles as a
        // class, with nothing folded or pruned.
        bool editable = false;
        std::vector<service_detail::TemplateValueKey> keptValues;
        // Class sharing (prism::material::SharedClasses): the further
        // uniforms that stay arguments and the inputs pruning leaves.
        prism::material::SharedClasses::Kept keptClass;
        uint64_t resourceRevision = 0;
        uint64_t reloadGeneration = 0;
        uint64_t associationReloadGeneration = 0;
        uint64_t associationGeneration = 0;
        bool valid = false;
    };
    // Edited materials. An edit that a folded template rejects adds the
    // differing values to the material's edited values; it compiles folded
    // with all of them kept as arguments, so that later edits of those values
    // bind and an edit of another value compiles once more. False: the
    // material has not been resolved in this scope before (a first load
    // folds), or nothing folds.
    bool PromoteEdited(const SdfPath& path, std::vector<service_detail::TemplateValueKey> const& values);
    // The values a promoted material keeps as arguments (none otherwise, or
    // while it folds again).
    std::vector<service_detail::TemplateValueKey> EditedValues(const SdfPath& path) const;
    void NoteResolved(const SdfPath& path);
    // MaterialService::SetPromoteEdits, SetRefold (set before its requests).
    bool promoteEdits = true;
    std::unordered_set<SdfPath, SdfPath::Hash> refold;
    // The key of a compiled document in gMaterialCache.
    std::string CompiledKey(const std::string& artifactKey, bool editable) const;
    // How a prepared material compiles (fold policy, kept values, class
    // sharing): one document compiled two ways gives two programs that do not
    // render bit-identically, so gMaterialCache keys carry it.
    static std::string RecipeKey(const Prepared& prepared);
    // gMaterialCacheLatest's key of a document's key in this scope.
    std::string LatestKey(const std::string& key) const { return std::to_string(recordScope) + ":" + key; }
    // Publishes `material`'s template (CompatibleTemplateRegistry) for the
    // variants of its batch.
    void PublishTemplate(const Prepared& prepared, const std::shared_ptr<MDLMaterial>& material);
    void PublishEarlyLocked(const Prepared& prepared, const std::shared_ptr<Material>& material);
    Impl(mdl::Context* context, prism::RendererOptions const& options,
         prism::MaterialSettings settings, uint64_t requestedAssociationScope);

    // documentOnly: only the material's converted document (xml, mtlxPath,
    // materialName) for its outputs (ResolveOutputs): no path, early or
    // content cache and no template answers instead, nothing is published to
    // the process-wide records (a conversion artifact published here would
    // make a later capture compile instead of binding its template), and the
    // path's dependencies stay as the render material's preparation left them.
    Prepared Prepare(
        const HdContainerDataSourceHandle& primDataSource,
        const SdfPath& materialPath,
        bool allowTemplate = true,
        bool captureOnly = false,
        bool documentOnly = false);

    // needsFallback: a template bind was rejected. grownKeepSet: when folded
    // values caused that, the template's kept values plus the differing ones.
    // Compiles or binds the material, and records on it whether its network is free of the
    // tangent frame (tangent_frame.h) on it.
    std::shared_ptr<Material> Compile(Prepared const& prepared,
                                      bool* needsFallback = nullptr,
                                      std::vector<service_detail::TemplateValueKey>* grownKeepSet = nullptr);
    std::shared_ptr<Material> CompileImpl(Prepared const& prepared,
                                      bool* needsFallback = nullptr,
                                      std::vector<service_detail::TemplateValueKey>* grownKeepSet = nullptr);

    std::shared_future<service_detail::PrewarmResult> FindPrewarm() const;

    // Compiling alongside a running pre-warm would repeat its work and could
    // use the libraries it is still loading.
    void AwaitPrewarm();

    std::shared_ptr<Material> Resolve(
        const HdContainerDataSourceHandle& source, const SdfPath& path);

    mdl::Context* context = nullptr;
    // The colour management materials compile in, and its identity (the
    // shared caches' key).
    prism::MaterialSettings materials;
    std::string materialIdentity;
    // Its hash: compiled materials are shared by (context, document,
    // identity) through gMaterialCache.
    std::string identityKey;
    std::string libraries;
    std::string mdlPath;
    // MaterialEnvironmentProblem(libraries, mdlPath), checked once at the first
    // material: empty when materials can compile.
    std::once_flag environmentChecked;
    std::string environmentProblem;
    // The published sources and converted documents: below the cache root
    // now, which is the temporary folder while the caches are off.
    std::filesystem::path CacheDir() const { return prism::cache::Root() / "materials"; }
    uint64_t resourceRevision = 0;
    uint64_t associationScope = 0;
    // The scope that tags this service's early-cache entries, templates and
    // latest programs, which it alone then finds: its association scope when
    // that is a private one (kPrivateScope, a standalone scene load, whose
    // materials must not depend on what rendered before them in the
    // process); 0, shared by all such services, otherwise (render delegates,
    // whose sessions share compiled materials).
    uint64_t recordScope = 0;
    // Prefetch compile policy (MaterialOptions::compileMode): fold every class
    // parameter that no material of the batch needs to rebind (Auto), or keep
    // all but strings runtime arguments (Class), which is how Resolve and the
    // standalone loader always compile.
    std::atomic<bool> foldParameters{true};
    // MaterialOptions::CompileMode::Shared: materials of one MDL class share a
    // program (Prefetch). Implies foldParameters.
    std::atomic<bool> shareClasses{false};
    prism::material::SharedClasses sharedClasses;
    // The network signatures of the batches so far (shareClasses).
    std::mutex classSignatureMutex;
    std::set<std::string> classSignatures;
    bool prewarmEnabled = true;
    std::atomic<bool> parallelTexturePreparation{true};
    unsigned materialWorkers = 1;
    unsigned textureThreads = 1;
    std::mutex mutex;
    // The compiled volume materials by document (ResolveVolume).
    std::mutex volumeMutex;
    std::unordered_map<std::string, std::shared_ptr<const material::VolumeShader>> volumeShaders;
    struct PathEntry {
        HdContainerDataSourceHandle source;
        std::shared_ptr<Material> material;
        uint64_t reloadGeneration = 0;
        uint64_t associationReloadGeneration = 0;
        uint64_t associationGeneration = 0;
    };
    std::unordered_map<SdfPath, PathEntry, SdfPath::Hash> pathCache;
    std::unordered_map<SdfPath, std::unordered_set<std::string>, SdfPath::Hash> pathDependencies;
    std::unordered_map<std::string, std::unordered_set<SdfPath, SdfPath::Hash>> resourceDependents;
    std::unordered_map<std::string,std::filesystem::path> resourceSourcePaths;
    // Keys of resourceSourcePaths served from memory (ServedFromMemory), and
    // a count of the changes to these maps (MemoryResources).
    std::unordered_set<std::string> memoryResourceKeys;
    uint64_t resourceGeneration = 0;
    std::atomic<uint64_t> requests{0}, pathCacheHits{0}, contentCacheHits{0}, earlyCacheHits{0};
    std::atomic<uint64_t> conversionCalls{0};
    std::atomic<uint64_t> compilations{0}, foldedCompilations{0}, nativeJits{0}, jobs{0};
    std::atomic<uint64_t> sdkTranslationCalls{0}, programCacheHits{0};
    std::atomic<uint64_t> bindingCreations{0}, fallbackTranslations{0};
    std::atomic<uint64_t> sdkTextureFallbacks{0}, customTextureTargets{0};
    std::atomic<uint64_t> failures{0}, textureBytes{0};
    std::atomic<int64_t> conversionNanoseconds{0}, compilationNanoseconds{0};
    std::atomic<int64_t> generationNanoseconds{0}, classCompilationNanoseconds{0};
    std::atomic<uint64_t> persistentGenerationCacheHits{0};
    std::atomic<uint64_t> generationCalls{0}, templateCacheHits{0};
    std::atomic<int64_t> nativeJitNanoseconds{0};
    std::atomic<int64_t> programWaitNanoseconds{0};
    std::atomic<int64_t> resourceNanoseconds{0}, batchWallNanoseconds{0};
    std::atomic<int64_t> workerCpuNanoseconds{0};
    std::string prewarmKey;
    // Pre-warm this service started or joined. Its context must outlive it,
    // so the destructor waits for one on a scoped context, which may die
    // right after; the shared context lives as long as the process.
    std::shared_future<service_detail::PrewarmResult> prewarm;
    std::atomic<int64_t> prewarmWaitNanoseconds{0};
};

} // namespace prism::materials
