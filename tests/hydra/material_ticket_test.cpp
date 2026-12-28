// The material service shares one MaterialX conversion among identical
// networks through a conversion ticket: the first request converts, the
// others wait for its result. A preparation that ends without publishing
// (a network that cannot convert, or a document the compiled-material cache
// already holds) must release the ticket, or every later request for the same
// network waits for ever.
//
//   --cyclic     two materials with one network that feeds itself, prefetched
//                in one batch: the second waits on the first's ticket on the
//                calling thread.
//   --cache-hit  identical networks prefetched on parallel workers after
//                InvalidateAll, their document already compiled: the owner
//                returns the cached material without publishing.
//
// A watchdog ends the process with a failure if the batch does not return.
#include "usd/material_service/material_service.h"
#include "material/mdl/context.h"
#include "material/mdl/mdl_material.h"
#include "renderer/renderer_options.h"

#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/utils.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

PXR_NAMESPACE_USING_DIRECTIVE
using prism::materials::MaterialService;

namespace {

void require(bool condition, std::string const& message)
{
    if (!condition) throw std::runtime_error(message);
}

// Ends the process if the test has not finished in time. The workers of a
// hung batch never return, so the process is terminated, not exited.
class Watchdog {
public:
    explicit Watchdog(std::chrono::seconds limit)
        : m_thread([this, limit] {
              std::unique_lock lock(m_mutex);
              if (m_done.wait_for(lock, limit, [this] { return m_finished; })) return;
              std::cerr << "material ticket: no result after " << limit.count()
                        << " s; a conversion ticket was never released\n";
              std::cerr.flush();
#ifdef _WIN32
              TerminateProcess(GetCurrentProcess(), 2);
#else
              std::_Exit(2);
#endif
          })
    {}
    ~Watchdog()
    {
        {
            std::lock_guard lock(m_mutex);
            m_finished = true;
        }
        m_done.notify_all();
        m_thread.join();
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_done;
    bool m_finished = false;
    std::thread m_thread;
};

HdContainerDataSourceHandle Wrap(HdMaterialNetwork const& network)
{
    HdMaterialNetworkMap networkMap;
    networkMap.map[TfToken("surface")] = network;
    HdDataSourceBaseHandle networkDs = HdUtils::ConvertHdMaterialNetworkToHdMaterialNetworkSchema(networkMap);
    const TfToken context("mtlx");
    return HdRetainedContainerDataSource::New(
        HdMaterialSchemaTokens->material, HdMaterialSchema::BuildRetained(1, &context, &networkDs));
}

void Connect(HdMaterialNetwork& network, SdfPath const& from, SdfPath const& to, char const* input)
{
    HdMaterialRelationship relationship;
    relationship.inputId = from;
    relationship.inputName = TfToken("out");
    relationship.outputId = to;
    relationship.outputName = TfToken(input);
    network.relationships.push_back(relationship);
}

// Two add nodes feed each other and the surface's diffuse colour.
HdContainerDataSourceHandle MakeCyclicMaterial(SdfPath const& path)
{
    HdMaterialNode surface;
    surface.path = path.AppendChild(TfToken("Surface"));
    surface.identifier = TfToken("ND_UsdPreviewSurface_surfaceshader");
    HdMaterialNode first;
    first.path = path.AppendChild(TfToken("AddA"));
    first.identifier = TfToken("ND_add_color3");
    first.parameters[TfToken("in2")] = VtValue(GfVec3f(0.1f));
    HdMaterialNode second = first;
    second.path = path.AppendChild(TfToken("AddB"));
    HdMaterialNetwork network;
    network.nodes = {first, second, surface};
    Connect(network, first.path, second.path, "in1");
    Connect(network, second.path, first.path, "in1");
    Connect(network, first.path, surface.path, "diffuseColor");
    return Wrap(network);
}

// A surface with no authored values: no compatible template groups such
// materials, so each one of a batch prepares on its own worker.
HdContainerDataSourceHandle MakePlainMaterial(SdfPath const& path)
{
    HdMaterialNode surface;
    surface.path = path.AppendChild(TfToken("Surface"));
    surface.identifier = TfToken("ND_open_pbr_surface_surfaceshader");
    HdMaterialNetwork network;
    network.nodes = {surface};
    return Wrap(network);
}

bool Compiled(std::shared_ptr<Material> const& material)
{
    auto mdl = std::dynamic_pointer_cast<MDLMaterial>(material);
    return mdl && mdl->is_valid();
}

void Cyclic(MaterialService& service)
{
    const SdfPath a("/Looks/CyclicA"), b("/Looks/CyclicB");
    const auto aSource = MakeCyclicMaterial(a), bSource = MakeCyclicMaterial(b);
    service.Prefetch({{aSource, a}, {bSource, b}});
    // A failed conversion stays a failure for every material that has it,
    // also when asked again.
    for (int round = 0; round < 2; ++round) {
        require(!Compiled(service.Resolve(aSource, a)), "a cyclic network compiled: " + a.GetString());
        require(!Compiled(service.Resolve(bSource, b)), "a cyclic network compiled: " + b.GetString());
    }
    std::cout << "cyclic: both materials failed and the batch returned\n";
}

void CacheHit(MaterialService& service)
{
    constexpr int kMaterials = 8;
    std::vector<MaterialService::Request> batch;
    for (int i = 0; i < kMaterials; ++i) {
        const SdfPath path("/Looks/Plain" + std::to_string(i));
        batch.push_back({MakePlainMaterial(path), path});
    }
    const auto first = service.Resolve(batch.front().dataSource, batch.front().path);
    require(Compiled(first), "the plain material did not compile");
    for (int round = 0; round < 4; ++round) {
        service.InvalidateAll();
        service.Prefetch(batch);
        for (auto const& request : batch)
            require(service.Resolve(request.dataSource, request.path) == first,
                    "a prefetched material is not the compiled one: " + request.path.GetString());
    }
    const auto stats = service.GetStats();
    std::cout << "cache hit: content cache hits " << stats.contentCacheHits << ", early cache hits "
              << stats.earlyCacheHits << ", conversions " << stats.conversionCalls << '\n';
    require(stats.contentCacheHits > 0, "the compiled-material cache answered no preparation");
}

} // namespace

int main(int argc, char** argv)
{
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode != "--cyclic" && mode != "--cache-hit") {
        std::cerr << "usage: prism_material_ticket_test --cyclic|--cache-hit\n";
        return 1;
    }
    Watchdog watchdog(std::chrono::seconds(30));
    try {
        const char* root = std::getenv("PRISM_MATERIALX_LIBRARY_PATH");
        if (!root || !*root) return 77;
        // A cold cache of its own: nothing compiled by another test answers.
        const auto cache = std::filesystem::temp_directory_path() /
            ("prism-material-ticket-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(cache);
#ifdef _WIN32
        _putenv_s("PRISM_CACHE_DIR", cache.string().c_str());
#else
        setenv("PRISM_CACHE_DIR", cache.string().c_str(), 1);
#endif
        mdl::Context& context = prism::materials::SharedMdlContext();
        if (!context.is_valid()) throw std::runtime_error(context.get_error());
        auto options = prism::RendererOptions::FromEnvironment();
        options.materials.materialxLibraries = root;
        options.materials.materialxMdlPath = (std::filesystem::path(root) / "mdl").string();
        prism::MaterialSettings settings{prism::color::ColorManagement::Create({}), prism::PersistentCacheRoot()};
        {
            MaterialService service(&context, options, settings);
            if (mode == "--cyclic") Cyclic(service);
            else CacheHit(service);
        }
        std::error_code ignored;
        std::filesystem::remove_all(cache, ignored);
        std::cout << "material ticket: every batch returned\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << "material ticket: " << error.what() << '\n';
        return 1;
    }
}
