// Random edits of a stage with many instances, some of which hold a light, and linked lights:
// transforms, lights, link collections, visibility, and instances that are added, removed or
// change their prototype. After every update the Hydra delegate's image equals, bit for bit, a new
// delegate's of the same stage.
//   prism_hydra_instanced_edit_fuzz <cpu|vulkan|metal> [instances] [updates] [seed]
#include <pxr/base/vt/dictionary.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/xformCommonAPI.h>
#include <pxr/usd/usdLux/lightAPI.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

constexpr int kWidth = 64, kHeight = 48, kSamples = 8;
constexpr int kColumns = 40;      // instances per row; the rows run away from the camera
constexpr int kNear = 400;        // the instances that fill the image
constexpr int kMaxLamps = 24;     // every ray tests every light
constexpr int kPost = 0, kLamp = 1;

std::string g_device;

// SplitMix64: the same sequence on every platform and standard library.
struct Random {
    uint64_t state;
    uint64_t next()
    {
        uint64_t z = state += 0x9e3779b97f4a7c15ull;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
    int below(int n) { return int(next() % uint64_t(n)); }
    float between(float a, float b) { return a + (b - a) * float(next() >> 40) / float(1 << 24); }
};

const char* const kStage = R"usda(#usda 1.0
(
    metersPerUnit = 1
    upAxis = "Y"
)

def Xform "World"
{
    def Camera "Camera"
    {
        float focalLength = 18
        float2 clippingRange = (0.1, 10000)
        double3 xformOp:translate = (0, 4, 7.5)
        float3 xformOp:rotateXYZ = (-28, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]
    }

    def Mesh "Floor"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-9, 0, 5), (9, 0, 5), (9, 0, -20), (-9, 0, -20)]
        color3f[] primvars:displayColor = [(0.7, 0.7, 0.7)]
        uniform token subdivisionScheme = "none"
    }

    def DistantLight "Key" (
        prepend apiSchemas = ["CollectionAPI:lightLink"]
    )
    {
        float inputs:angle = 2
        float inputs:intensity = 2
        bool inputs:normalize = 1
        float3 xformOp:rotateXYZ = (-50, 20, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
        uniform bool collection:lightLink:includeRoot = 0
        rel collection:lightLink:includes = [</World/Floor>, </World/Field>]
    }

    def SphereLight "Fill" (
        prepend apiSchemas = ["CollectionAPI:shadowLink"]
    )
    {
        float inputs:radius = 0.3
        float inputs:intensity = 30
        double3 xformOp:translate = (-2, 3, 3)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def PointInstancer "Field"
    {
        rel prototypes = [</World/Field/Post>, </World/Field/Lamp>]

        def Mesh "Post"
        {
            int[] faceVertexCounts = [4, 4]
            int[] faceVertexIndices = [0, 1, 2, 3, 3, 2, 4, 5]
            point3f[] points = [(-0.08, 0, 0.08), (0.08, 0, 0.08), (0.08, 0.4, 0.08), (-0.08, 0.4, 0.08), (0.08, 0.4, -0.08), (-0.08, 0.4, -0.08)]
            color3f[] primvars:displayColor = [(0.8, 0.5, 0.3)]
            uniform token subdivisionScheme = "none"
        }

        def Xform "Lamp"
        {
            def Mesh "Shade"
            {
                int[] faceVertexCounts = [4]
                int[] faceVertexIndices = [0, 1, 2, 3]
                point3f[] points = [(-0.12, 0.45, 0.12), (0.12, 0.45, 0.12), (0.12, 0.45, -0.12), (-0.12, 0.45, -0.12)]
                uniform token subdivisionScheme = "none"
            }

            def SphereLight "Bulb" (
                prepend apiSchemas = ["CollectionAPI:lightLink"]
            )
            {
                float inputs:radius = 0.05
                float inputs:intensity = 40
                double3 xformOp:translate = (0, 0.6, 0)
                uniform token[] xformOpOrder = ["xformOp:translate"]
                rel collection:lightLink:excludes = </World/Field/Lamp/Shade>
            }
        }
    }

    def Xform "SignA" (
        instanceable = true
        prepend references = </Sign>
    )
    {
        double3 xformOp:translate = (-3, 0.8, 2)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Xform "SignB" (
        instanceable = true
        prepend references = </Sign>
    )
    {
        double3 xformOp:translate = (3, 0.8, 2)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}

class Xform "Sign"
{
    def Mesh "Plate"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-0.4, -0.3, 0), (0.4, -0.3, 0), (0.4, 0.3, 0), (-0.4, 0.3, 0)]
        uniform token subdivisionScheme = "none"
    }

    def RectLight "Panel"
    {
        float inputs:width = 0.4
        float inputs:height = 0.4
        float inputs:intensity = 8
        color3f inputs:color = (0.3, 0.6, 1)
        double3 xformOp:translate = (0, 0.6, 0)
        float3 xformOp:rotateXYZ = (-90, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]
    }
}
)usda";

double Stat(VtDictionary const& stats, const char* name)
{
    auto found = stats.find(name);
    if (found == stats.end()) return 0.0;
    const VtValue number = VtValue::Cast<double>(found->second);
    return number.IsHolding<double>() ? number.UncheckedGet<double>() : 0.0;
}

std::unique_ptr<UsdImagingGLEngine> MakeEngine()
{
    UsdImagingGLEngine::Parameters parameters;
    parameters.gpuEnabled = false;
    parameters.rendererPluginId = TfToken("HdPrismRendererPlugin");
    auto engine = std::make_unique<UsdImagingGLEngine>(parameters);
    if (engine->GetCurrentRendererId() != parameters.rendererPluginId)
        throw std::runtime_error("PrismRT plugin not loaded; check PXR_PLUGINPATH_NAME and DLL paths");
    engine->SetCameraPath(SdfPath("/World/Camera"));
    engine->SetRenderViewport(GfVec4d(0, 0, kWidth, kHeight));
    auto set = [&](const char* name, VtValue value) { engine->SetRendererSetting(TfToken(name), value); };
    set("prism:device:type", VtValue(TfToken(g_device)));
    set("prism:sampling:samples", VtValue(kSamples));
    set("prism:paths:maxDepth", VtValue(3));
    set("prism:sampling:seed", VtValue(7));
    set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
    set("prism:denoise:enabled", VtValue(false));
    engine->SetEnablePresentation(false);
    engine->SetRendererAovs({HdAovTokens->color});
    return engine;
}

// The colour (RGBA) once the edited scene has converged.
std::vector<float> Render(UsdImagingGLEngine& engine, UsdStageRefPtr const& stage)
{
    UsdImagingGLRenderParams params;
    params.enableSceneLights = true;
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        engine.Render(stage->GetPseudoRoot(), params);
        const VtDictionary stats = engine.GetRenderStats();
        const bool current = Stat(stats, "displayedGeneration") >= Stat(stats, "preparationGeneration") &&
            Stat(stats, "preparationPending") == 0.0;
        if (current && engine.IsConverged()) break;
        if (std::chrono::steady_clock::now() - start > std::chrono::minutes(5))
            throw std::runtime_error("the delegate did not converge within 5 minutes");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    HdRenderBuffer* buffer = engine.GetAovRenderBuffer(HdAovTokens->color);
    if (!buffer || buffer->GetFormat() != HdFormatFloat32Vec4 || buffer->GetWidth() != unsigned(kWidth) ||
        buffer->GetHeight() != unsigned(kHeight))
        throw std::runtime_error("missing or invalid colour AOV");
    buffer->Resolve();
    auto const* data = static_cast<float const*>(buffer->Map());
    std::vector<float> rgba(data, data + size_t(kWidth) * kHeight * 4);
    buffer->Unmap();
    return rgba;
}

// The stage and its random edits. Each edit appends its name to `done`.
class Edits
{
public:
    Edits(UsdStageRefPtr stage, int instances, uint64_t seed)
        : m_stage(std::move(stage)), m_field(prim("/World/Field")), m_random{seed}
    {
        for (int i = 0; i < instances; ++i) add(i, i % 17 == 8 && m_lamps < kMaxLamps / 2 ? kLamp : kPost);
        writeInstances();
    }

    // Whether the update may rebuild the scene: a changed link collection dirties the categories of all prims.
    bool update(std::string& done)
    {
        bool links = false;
        const int edits = 1 + m_random.below(3);
        SdfChangeBlock block;
        for (int i = 0; i < edits; ++i) {
            const int kind = m_random.below(9);
            if (i) done += ", ";
            if (kind < 2) editTransforms(done);
            else if (kind < 4) editLights(done);
            else if (kind < 5) links = true, editLinks(done);
            else if (kind < 7) editVisibility(done);
            else editInstances(done);
        }
        return links;
    }

private:
    UsdPrim prim(const char* path) const { return m_stage->GetPrimAtPath(SdfPath(path)); }
    // Mostly the instances that the camera sees.
    size_t pick() { return size_t(m_random.below(m_random.below(8) ? std::min(kNear, int(m_ids.size())) : int(m_ids.size()))); }
    const char* sign() { return m_random.below(2) ? "/World/SignA" : "/World/SignB"; }

    void add(int cell, int prototype)
    {
        m_ids.push_back(m_nextId++);
        m_prototypes.push_back(prototype);
        m_positions.push_back(GfVec3f(0.4f * (float(cell % kColumns) - 0.5f * (kColumns - 1)), 0.0f,
                                      3.0f - 0.4f * float(cell / kColumns)));
        m_lamps += prototype == kLamp;
    }
    void writeInstances()
    {
        m_field.GetIdsAttr().Set(m_ids);
        m_field.GetProtoIndicesAttr().Set(m_prototypes);
        m_field.GetPositionsAttr().Set(m_positions);
    }

    void editTransforms(std::string& done)
    {
        const GfVec3f step(m_random.between(-0.15f, 0.15f), m_random.between(0.0f, 0.2f), m_random.between(-0.15f, 0.15f));
        const int what = m_random.below(5);
        if (what < 3) {
            const int count = 1 + m_random.below(200);
            for (int i = 0; i < count; ++i) m_positions[pick()] += step;
            m_field.GetPositionsAttr().Set(m_positions);
            done += "move instances";
        } else if (what == 3) {
            UsdGeomXformCommonAPI(m_field).SetTranslate(GfVec3d(step));
            done += "move the instancer";
        } else {
            UsdGeomXformCommonAPI(prim(sign())).SetTranslate(GfVec3d(m_random.between(-3, 3), 0.8, 2) + GfVec3d(step));
            done += "move a native instance";
        }
    }

    void editLights(std::string& done)
    {
        static const char* const lights[] = {"/World/Key", "/World/Fill", "/World/Field/Lamp/Bulb", "/Sign/Panel"};
        static const float intensities[] = {2, 30, 40, 8};
        const int what = m_random.below(6);
        if (what < 4) {
            UsdLuxLightAPI(prim(lights[what])).GetIntensityAttr().Set(intensities[what] * m_random.between(0.5f, 1.5f));
            done += "dim a light";
        } else if (what == 4) {
            UsdGeomXformCommonAPI(prim("/World/Fill")).SetTranslate(GfVec3d(m_random.between(-3, 3), 3, 3));
            done += "move a light";
        } else {
            UsdGeomXformCommonAPI(prim("/World/Field/Lamp/Bulb")).SetTranslate(GfVec3d(0, m_random.between(0.55f, 0.9f), 0));
            done += "move the light in its prototype";
        }
    }

    void toggle(UsdRelationship const& targets, const char* path)
    {
        SdfPathVector paths;
        targets.GetTargets(&paths);
        auto found = std::find(paths.begin(), paths.end(), SdfPath(path));
        if (found != paths.end()) paths.erase(found);
        else paths.push_back(SdfPath(path));
        targets.SetTargets(paths);
    }
    void editLinks(std::string& done)
    {
        static const char* const lit[] = {"/World/Floor", "/World/Field", "/World/Field/Post", "/World/SignA", "/World/SignB"};
        static const char* const casters[] = {"/World/Field/Post", "/World/Field/Lamp", "/World/SignA"};
        const int what = m_random.below(3);
        if (what == 0)
            toggle(UsdLuxLightAPI(prim("/World/Key")).GetLightLinkCollectionAPI().CreateIncludesRel(), lit[m_random.below(5)]);
        else if (what == 1)
            toggle(UsdLuxLightAPI(prim("/World/Fill")).GetShadowLinkCollectionAPI().CreateExcludesRel(),
                   casters[m_random.below(3)]);
        else
            toggle(UsdLuxLightAPI(prim("/World/Field/Lamp/Bulb")).GetLightLinkCollectionAPI().CreateExcludesRel(),
                   m_random.below(2) ? "/World/Field/Lamp/Shade" : "/World/Field/Post");
        done += "change links";
    }

    void editVisibility(std::string& done)
    {
        const int what = m_random.below(6);
        if (what < 4) {
            const int count = 1 + m_random.below(100);
            for (int i = 0; i < count; ++i) {
                const int64_t id = m_ids[pick()];
                if (!m_hidden.erase(id)) m_hidden.insert(id);
            }
            m_field.GetInvisibleIdsAttr().Set(VtInt64Array(m_hidden.begin(), m_hidden.end()));
            done += "hide or show instances";
            return;
        }
        // The instancer is mostly visible: an image without it tests little.
        const UsdGeomImageable shown(what == 4 ? m_field.GetPrim() : prim(m_random.below(3) ? sign() : "/World/Fill"));
        const bool hidden = shown.ComputeVisibility() == UsdGeomTokens->invisible;
        if (hidden) shown.MakeVisible();
        else if (what != 4 || m_random.below(3) == 0) shown.MakeInvisible();
        done += what == 4 ? "hide or show the instancer" : "hide or show a prim";
    }

    void editInstances(std::string& done)
    {
        const int what = m_random.below(3);
        if (what == 0 && m_ids.size() > size_t(kNear)) {
            const int count = 1 + m_random.below(50);
            for (int i = 0; i < count; ++i) {
                const size_t gone = pick(), last = m_ids.size() - 1;
                m_lamps -= m_prototypes[gone] == kLamp;
                m_hidden.erase(m_ids[gone]);
                m_ids[gone] = m_ids[last];
                m_prototypes[gone] = m_prototypes[last];
                m_positions[gone] = m_positions[last];
                m_ids.pop_back();
                m_prototypes.pop_back();
                m_positions.pop_back();
            }
            m_field.GetInvisibleIdsAttr().Set(VtInt64Array(m_hidden.begin(), m_hidden.end()));
            done += "remove instances";
        } else if (what == 1) {
            const int count = 1 + m_random.below(50);
            for (int i = 0; i < count; ++i) add(m_random.below(kNear), i == 0 && m_lamps < kMaxLamps ? kLamp : kPost);
            done += "add instances";
        } else {
            const size_t changed = pick();
            if (m_prototypes[changed] == kLamp) --m_lamps, m_prototypes[changed] = kPost;
            else if (m_lamps < kMaxLamps) ++m_lamps, m_prototypes[changed] = kLamp;
            done += "change an instance's prototype";
        }
        writeInstances();
    }

    UsdStageRefPtr m_stage;
    UsdGeomPointInstancer m_field;
    Random m_random;
    VtInt64Array m_ids;
    VtIntArray m_prototypes;
    VtVec3fArray m_positions;
    std::set<int64_t> m_hidden;
    int64_t m_nextId = 1;
    int m_lamps = 0;
};

} // namespace

int main(int argc, char** argv)
{
    const int instances = argc > 2 ? std::atoi(argv[2]) : 1000;
    const int updates = argc > 3 ? std::atoi(argv[3]) : 40;
    const int seed = argc > 4 ? std::atoi(argv[4]) : 1;
    if (argc < 2 || argc > 5 || instances < 1 || updates < 1) {
        std::cerr << "usage: prism_hydra_instanced_edit_fuzz <cpu|vulkan|metal> [instances] [updates] [seed]\n";
        return 2;
    }
    g_device = argv[1];
    int failures = 0, changed = 0, rebuilds = 0;
    try {
        UsdStageRefPtr stage = UsdStage::CreateInMemory();
        if (!stage->GetRootLayer()->ImportFromString(kStage)) throw std::runtime_error("invalid test stage");
        Edits edits(stage, instances, uint64_t(seed));
        auto engine = MakeEngine();
        std::vector<float> previous = Render(*engine, stage);
        for (int update = 1; update <= updates; ++update) {
            const VtDictionary before = engine->GetRenderStats();
            std::string done;
            const bool links = edits.update(done);
            std::vector<float> updated = Render(*engine, stage);
            const VtDictionary after = engine->GetRenderStats();
            // A published frame may still hold the bank to update: the scene is then rebuilt on purpose.
            const bool rebuilt = Stat(after, "snapshotBuilds") != Stat(before, "snapshotBuilds") &&
                Stat(after, "pinnedSnapshotFallbacks") == Stat(before, "pinnedSnapshotFallbacks");
            const std::vector<float> fresh = Render(*MakeEngine(), stage);
            size_t differing = 0;
            for (size_t i = 0; i < fresh.size(); ++i) differing += updated[i] != fresh[i];
            changed += updated != previous;
            rebuilds += rebuilt && !links;
            previous = std::move(updated);
            std::printf("%s: update %d (%s)%s", differing ? "FAILED" : "ok", update, done.c_str(), rebuilt ? ", rebuilt" : "");
            if (differing) std::printf(": %zu values differ from a new delegate's", differing);
            std::printf("\n");
            failures += differing != 0;
        }
    } catch (std::exception const& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
    std::printf("%d instances, %d updates, seed %d: %d failed, %d changed the image, %d rebuilt the scene without a link edit\n",
                instances, updates, seed, failures, changed, rebuilds);
    // Most updates must be seen, and must go through the incremental path.
    if (failures || changed * 2 < updates || rebuilds * 4 > updates) return 1;
    return 0;
}
