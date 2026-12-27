// Edit latency of one open Hydra session on a loaded stage, on the CPU device: for each edit
// (topology, points, transform, material value, mesh added and removed), the wall time from the
// authored change to the edited scene's first preview, its first full-resolution pass and
// convergence, with the delegate's statistics before and after. Prints one line per edit. With
// PRISM_LOAD_PROFILE=1 each edit's start is marked in the load timeline ("edit.<name>").
//
// --check makes it a test of the edit path (no timing): every edit after the first render updates a
// scene bank instead of rebuilding the whole scene, a transform, material value or visibility edit
// right after a points edit converts no mesh (its bank replays the points edit with the other bank's
// conversion), and an unchanged stage renders nothing again.
//
// --first KIND makes the session's first edit (right after the initial render) one of: topology (the
// first face's indices rotated), faces (the face count changes: the first quad split, or a triangle
// added), primvar (a new vertex displayColor), uv (a new texture coordinate set), material (a new
// MaterialX material bound to the mesh) or scheme (the subdivision scheme switched); --first-only
// stops after it.
//   prism_hydra_edit_latency <scene> <camera> [--size W H] [--spp N] [--repeats N] [--mesh PATH|largest]
//       [--input SHADER.inputs:NAME] [--subdiv] [--early] [--setting NAME VALUE]... [--check]
//       [--first KIND] [--first-only]
//
// --dome-burst N edits the first dome light N times, one edit every --dome-interval MS (33), as a
// slider drag does (--dome-edit rotation|intensity|exposure), rendering in between, and prints each
// edit's latency: the time from the edit to the first displayed image of its scene (a preview or a
// pass), or "skipped" when a later edit's image came first. With --check it fails when an edit
// discards a finished snapshot (an edit that only lights the scene does not cancel the build of the
// previous one, and that build is shown), when a rotation rebuilds the dome's importance tables, or
// when edits convert the whole scene instead of updating a bank: any spare bank cancelled by the
// next edit, or more than one full conversion per ten edits (a bank still held by the previous
// image past the delegate's bounded wait). On a GPU device (--setting prism:device:type vulkan) it
// also fails when the edits' preparations rebuild the device's scene: a top level built, the
// geometry or any scene buffer other than the lights and domes uploaded, or (a rotation) the
// dome's importance tables, beyond what the whole-scene conversions allowed above may cost;
// --expect-device fails when no GPU device prepared the edited scenes. --output FILE writes the
// last edit's converged colour buffer (raw render-buffer bytes) for exact comparisons.
// --first-scene N edits the first dome light with every frame, as a host's light that follows the camera is, from the
// session's start until N frames after the first image. It fails when no image comes meanwhile, when an edit discards a
// build, or when the last edit's converged image is not the one of a new session.
#include "core/load_profile.h"

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/editContext.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdLux/domeLight.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

using Clock = std::chrono::steady_clock;

double Stat(VtDictionary const& stats, const char* name)
{
    auto found = stats.find(name);
    if (found == stats.end()) return 0.0;
    VtValue const& v = found->second;
    if (v.IsHolding<double>()) return v.UncheckedGet<double>();
    if (v.IsHolding<float>()) return v.UncheckedGet<float>();
    if (v.IsHolding<int>()) return v.UncheckedGet<int>();
    if (v.IsHolding<int64_t>()) return double(v.UncheckedGet<int64_t>());
    if (v.IsHolding<uint64_t>()) return double(v.UncheckedGet<uint64_t>());
    if (v.IsHolding<bool>()) return v.UncheckedGet<bool>() ? 1.0 : 0.0;
    return 0.0;
}

std::string Text(VtDictionary const& stats, const char* name)
{
    auto found = stats.find(name);
    return found == stats.end() ? std::string() : TfStringify(found->second);
}

struct Options {
    bool early = false; // the next edit starts at the first full-resolution pass, not at convergence
    bool check = false;
    bool devicePreparations = false; // --expect-device: --check also fails when no GPU device prepared the scene
    std::string output;              // --output: the dome burst's converged colour buffer, raw
};

struct Timing {
    double preview = -1.0, firstPass = -1.0, converged = -1.0;
};

// Renders until the edited scene shows (a preview or a pass), has a full-resolution pass and has
// converged. The edited scene is current once the displayed generation is the requested one.
Timing Render(UsdImagingGLEngine& engine, UsdStageRefPtr const& stage, Clock::time_point start,
              Options const& options)
{
    UsdImagingGLRenderParams params;
    params.enableSceneMaterials = true;
    params.enableSceneLights = true;
    Timing timing;
    const double previews = Stat(engine.GetRenderStats(), "previewPublishes");
    for (;;) {
        engine.Render(stage->GetPseudoRoot(), params);
        const VtDictionary stats = engine.GetRenderStats();
        const double now = std::chrono::duration<double>(Clock::now() - start).count();
        if (now > 600) throw std::runtime_error("no convergence within 10 minutes");
        const bool current = Stat(stats, "displayedGeneration") >= Stat(stats, "preparationGeneration") &&
            Stat(stats, "preparationPending") == 0.0;
        const bool sampled = Stat(stats, "completedSamples") >= 1;
        if (timing.preview < 0 && current && (Stat(stats, "previewPublishes") > previews || sampled))
            timing.preview = now;
        if (timing.firstPass < 0 && current && sampled) {
            timing.firstPass = now;
            prism::load_profile::Mark("edit.first_pass");
            if (options.early) return timing;
        }
        if (current && engine.IsConverged()) {
            if (timing.firstPass < 0) timing.firstPass = now;
            if (timing.preview < 0) timing.preview = now;
            timing.converged = now;
            prism::load_profile::Mark("edit.converged");
            return timing;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

// Each value is printed as before/after the edit.
const char* const kKeys[] = {
    "snapshotBuilds", "reusedSnapshotBuilds", "snapshotBuildSeconds", "prototypeBuildCount",
    "meshConversionSeconds", "editMeshConversionReuses", "embreeSceneCommitSeconds", "embreeGeometryCommitSeconds", "captureMilliseconds",
    "structuralLeafUpdates", "structuralFallbacks", "conservativeRebuilds", "materialCompilations",
    "materialCompilationSeconds", "materialNativeJitSeconds", "environmentDistributionBuilds",
    "devicePreparationSeconds", "previewPublishes", "previewMilliseconds", "lastPassTraceMilliseconds",
    "completedSamples", "denoises", "denoiseMilliseconds"};

struct Measurement {
    Timing timing;
    VtDictionary before, after;
    double Delta(const char* key) const { return Stat(after, key) - Stat(before, key); }
};

template <class Edit>
Measurement Measure(UsdImagingGLEngine& engine, UsdStageRefPtr const& stage, std::string const& name,
                    Options const& options, Edit edit)
{
    Measurement m;
    m.before = engine.GetRenderStats();
    prism::load_profile::Mark("edit." + name);
    const auto start = Clock::now();
    edit();
    m.timing = Render(engine, stage, start, options);
    m.after = engine.GetRenderStats();
    std::printf("EDIT %-20s preview=%.3f first_pass=%.3f converged=%.3f", name.c_str(), m.timing.preview,
                m.timing.firstPass, m.timing.converged);
    for (const char* key : kKeys) std::printf(" %s=%g/%g", key, Stat(m.before, key), Stat(m.after, key));
    std::printf(" denoiser=\"%s\" reason=\"%s\"\n", Text(m.after, "denoiser").c_str(),
                Text(m.after, "lastRebuildReason").c_str());
    std::fflush(stdout);
    return m;
}

void Expect(bool condition, std::string const& what)
{
    if (!condition) throw std::runtime_error("check failed: " + what);
}

UsdGeomMesh FindMesh(UsdStageRefPtr const& stage, std::string const& path)
{
    const bool largest = path == "largest";
    if (!path.empty() && !largest) return UsdGeomMesh(stage->GetPrimAtPath(SdfPath(path)));
    // The mesh with the fewest points (an edit's own conversion stays small), or the most.
    UsdGeomMesh best;
    size_t bestCount = 0;
    for (UsdPrim prim : stage->Traverse()) {
        if (!prim.IsA<UsdGeomMesh>() || prim.IsInstanceProxy()) continue;
        VtVec3fArray points;
        UsdGeomMesh(prim).GetPointsAttr().Get(&points);
        if (points.size() < 3) continue;
        if (!best || (largest ? points.size() > bestCount : points.size() < bestCount)) {
            best = UsdGeomMesh(prim);
            bestCount = points.size();
        }
    }
    return best;
}

// A float or colour input on the mesh's bound material's network.
UsdShadeInput FindInput(UsdStageRefPtr const& stage, UsdGeomMesh const& mesh, std::string const& given)
{
    if (!given.empty()) {
        const SdfPath path(given);
        UsdShadeShader shader(stage->GetPrimAtPath(path.GetPrimPath()));
        return shader.GetInput(TfToken(path.GetName().substr(std::string("inputs:").size())));
    }
    UsdShadeMaterial material = UsdShadeMaterialBindingAPI(mesh.GetPrim()).ComputeBoundMaterial();
    if (!material) return {};
    for (UsdPrim prim : UsdPrimRange(material.GetPrim())) {
        UsdShadeShader shader(prim);
        if (!shader) continue;
        for (UsdShadeInput input : shader.GetInputs()) {
            if (input.HasConnectedSource()) continue;
            const SdfValueTypeName type = input.GetTypeName();
            VtValue value;
            if (!input.Get(&value)) continue;
            if (type == SdfValueTypeNames->Color3f || type == SdfValueTypeNames->Float) return input;
        }
    }
    return {};
}

VtValue ParseSetting(std::string const& text)
{
    if (text == "true" || text == "false") return VtValue(text == "true");
    if (!text.empty() && text.find_first_not_of("-0123456789") == std::string::npos) return VtValue(std::stoi(text));
    if (!text.empty() && text.find_first_not_of("-0123456789.e") == std::string::npos) return VtValue(std::stof(text));
    return VtValue(TfToken(text));
}

UsdLuxDomeLight FirstDome(UsdStageRefPtr const& stage)
{
    for (UsdPrim prim : stage->Traverse())
        if (prim.IsA<UsdLuxDomeLight>()) return UsdLuxDomeLight(prim);
    throw std::runtime_error("no dome light to edit");
}

std::vector<unsigned char> Pixels(UsdImagingGLEngine& engine)
{
    HdRenderBuffer* buffer = engine.GetAovRenderBuffer(HdAovTokens->color);
    if (!buffer) throw std::runtime_error("no colour buffer");
    const size_t bytes = size_t(buffer->GetWidth()) * buffer->GetHeight() * HdDataSizeOfFormat(buffer->GetFormat());
    auto const* pixels = static_cast<unsigned char const*>(buffer->Map());
    std::vector<unsigned char> copy;
    if (pixels) copy.assign(pixels, pixels + bytes);
    buffer->Unmap();
    if (copy.empty()) throw std::runtime_error("cannot map the colour buffer");
    return copy;
}

// The edits while the first scene is prepared (--first-scene): returns the process status. "fresh" makes a session
// like the one under test.
int FirstScene(UsdImagingGLEngine& engine, UsdStageRefPtr const& stage, int frames, Options const& options,
               std::function<std::unique_ptr<UsdImagingGLEngine>()> const& fresh)
{
    UsdGeomXformable xformable(FirstDome(stage).GetPrim());
    xformable.ClearXformOpOrder();
    UsdGeomXformOp rotate = xformable.AddRotateYOp(UsdGeomXformOp::PrecisionFloat, TfToken("firstScene"));
    UsdImagingGLRenderParams params;
    params.enableSceneMaterials = true;
    params.enableSceneLights = true;
    const auto start = Clock::now();
    int edits = 0, shown = 0;
    while (shown < frames) {
        rotate.Set(float(++edits) * 3.0f);
        engine.Render(stage->GetPseudoRoot(), params);
        const VtDictionary stats = engine.GetRenderStats();
        if (Stat(stats, "displayedGeneration") > 0 &&
            (Stat(stats, "previewPublishes") > 0 || Stat(stats, "completedSamples") >= 1)) ++shown;
        const double discarded = Stat(stats, "discardedSnapshotBuilds");
        if (discarded > 0 || std::chrono::duration<double>(Clock::now() - start).count() > 300) {
            std::fprintf(stderr, "check failed: %d edits of a light, %d frames with an image, %g builds discarded\n",
                         edits, shown, discarded);
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Render(engine, stage, Clock::now(), options);
    const std::vector<unsigned char> edited = Pixels(engine);
    std::unique_ptr<UsdImagingGLEngine> other = fresh();
    Render(*other, stage, Clock::now(), options);
    const bool same = Pixels(*other) == edited;
    std::printf("FIRSTSCENE edits=%d same_as_new_session=%d\n", edits, int(same));
    if (!same) std::fprintf(stderr, "check failed: the last edit's image is not the one of a new session\n");
    return same ? 0 : 1;
}

// The dome burst (--dome-burst): returns the process status.
int DomeBurst(UsdImagingGLEngine& engine, UsdStageRefPtr const& stage, int count, int intervalMs,
              std::string const& kind, Options const& options)
{
    // The results reach a redirected stdout even if the process ends without
    // flushing it (a device's teardown).
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    UsdLuxDomeLight dome = FirstDome(stage);
    UsdImagingGLRenderParams params;
    params.enableSceneMaterials = true;
    params.enableSceneLights = true;
    Measure(engine, stage, "initial", options, [] {});
    UsdGeomXformable xformable(dome.GetPrim());
    xformable.ClearXformOpOrder();
    UsdGeomXformOp rotate = xformable.AddRotateYOp(UsdGeomXformOp::PrecisionFloat, TfToken("domeBurst"));
    float intensity = 1.0f;
    dome.GetIntensityAttr().Get(&intensity);
    const VtDictionary before = engine.GetRenderStats();
    struct Edit {
        double at = 0;          // seconds since the burst's start
        double generation = 0;  // the scene generation the edit made
        double shown = -1;      // when an image of it (or of a later edit) was first displayed
        bool exact = false;     // the image shown was of this edit
    };
    std::vector<Edit> edits;
    const auto start = Clock::now();
    auto seconds = [&] { return std::chrono::duration<double>(Clock::now() - start).count(); };
    auto observe = [&](VtDictionary const& stats) {
        const double displayed = Stat(stats, "displayedGeneration");
        for (Edit& e : edits)
            if (e.shown < 0 && e.generation > 0 && displayed >= e.generation) {
                e.shown = seconds();
                e.exact = displayed == e.generation;
            }
    };
    for (int i = 0; i < count + 1; ++i) {
        const bool last = i == count;
        if (!last) {
            Edit e;
            e.at = seconds();
            if (kind == "rotation") rotate.Set(float(i + 1) * 3.0f);
            else if (kind == "intensity") dome.GetIntensityAttr().Set(intensity * (1.0f + 0.02f * float(i + 1)));
            else if (kind == "exposure") dome.GetExposureAttr().Set(0.02f * float(i + 1));
            else throw std::runtime_error("unknown --dome-edit " + kind);
            engine.Render(stage->GetPseudoRoot(), params);
            const VtDictionary stats = engine.GetRenderStats();
            e.generation = Stat(stats, "preparationGeneration");
            edits.push_back(e);
            observe(stats);
        }
        // Render until the next edit, or after the last until its image shows.
        const double until = last ? 1e30 : edits.back().at + intervalMs / 1000.0;
        while (seconds() < until) {
            engine.Render(stage->GetPseudoRoot(), params);
            observe(engine.GetRenderStats());
            if (last && edits.back().shown >= 0) break;
            if (seconds() > 120) throw std::runtime_error("the last dome edit never showed");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    const VtDictionary after = engine.GetRenderStats();
    if (!options.output.empty()) {
        // The last edit's converged colour, as the render buffer holds it.
        Render(engine, stage, Clock::now(), options);
        HdRenderBuffer* buffer = engine.GetAovRenderBuffer(HdAovTokens->color);
        if (!buffer) throw std::runtime_error("no colour buffer to write");
        const size_t bytes = size_t(buffer->GetWidth()) * buffer->GetHeight() * HdDataSizeOfFormat(buffer->GetFormat());
        const void* pixels = buffer->Map();
        FILE* file = std::fopen(options.output.c_str(), "wb");
        const bool written = file && pixels && std::fwrite(pixels, 1, bytes, file) == bytes;
        if (file) std::fclose(file);
        buffer->Unmap();
        if (!written) throw std::runtime_error("cannot write " + options.output);
        std::printf("DOMEBURST wrote %s (%u x %u, %zu bytes)\n", options.output.c_str(), buffer->GetWidth(),
                    buffer->GetHeight(), bytes);
    }
    std::vector<double> latencies;
    int skipped = 0;
    for (size_t i = 0; i < edits.size(); ++i) {
        Edit const& e = edits[i];
        const double latency = e.shown - e.at;
        if (e.exact) latencies.push_back(latency);
        else ++skipped;
        std::printf("DOME %zu generation=%g latency_ms=%.1f%s\n", i, e.generation, 1000.0 * latency,
                    e.exact ? "" : " skipped");
    }
    std::sort(latencies.begin(), latencies.end());
    const double median = latencies.empty() ? -1.0 : latencies[latencies.size() / 2];
    const double worst = latencies.empty() ? -1.0 : latencies.back();
    const double builds = Stat(after, "environmentDistributionBuilds") - Stat(before, "environmentDistributionBuilds");
    std::printf("DOMEBURST edits=%d shown=%zu skipped=%d median_ms=%.1f max_ms=%.1f distribution_builds=%g "
                "snapshot_builds=%g previews=%g\n",
                count, latencies.size(), skipped, 1000.0 * median, 1000.0 * worst, builds,
                Stat(after, "snapshotBuilds") + Stat(after, "reusedSnapshotBuilds") - Stat(before, "snapshotBuilds") -
                    Stat(before, "reusedSnapshotBuilds"),
                Stat(after, "previewPublishes") - Stat(before, "previewPublishes"));
    const double discarded = Stat(after, "discardedSnapshotBuilds") - Stat(before, "discardedSnapshotBuilds");
    const double fullBuilds = Stat(after, "snapshotBuilds") - Stat(before, "snapshotBuilds");
    const double sparesDropped = Stat(after, "spareSnapshotsDiscarded") - Stat(before, "spareSnapshotsDiscarded");
    std::printf("DOMEBURST discarded_builds=%g pinned_fallbacks=%g full_builds=%g spares_discarded=%g "
                "held_bank_waits=%g\n", discarded,
                Stat(after, "pinnedSnapshotFallbacks") - Stat(before, "pinnedSnapshotFallbacks"), fullBuilds,
                sparesDropped, Stat(after, "heldBankWaits") - Stat(before, "heldBankWaits"));
    if (options.check && kind == "rotation" && builds != 0) {
        std::fprintf(stderr, "check failed: a dome rotation rebuilt the importance tables %g times\n", builds);
        return 1;
    }
    if (options.check && discarded != 0) {
        std::fprintf(stderr, "check failed: dome edits discarded %g finished snapshots\n", discarded);
        return 1;
    }
    if (options.check && (sparesDropped != 0 || fullBuilds * 10 > count)) {
        std::fprintf(stderr, "check failed: dome edits converted the whole scene %g times (%g spare banks "
                     "discarded)\n", fullBuilds, sparesDropped);
        return 1;
    }
    // A GPU device's preparations of the edited scenes: lighting edits upload only the lights and the
    // domes (and, for a rotation, not the dome's importance tables), keep the geometry, the other
    // scene buffers and the top level. A whole-scene conversion (above, at most one per ten edits)
    // may rebuild them once.
    auto delta = [&](const char* key) { return Stat(after, key) - Stat(before, key); };
    const double preparations = delta("prismScenePreparations");
    const double topLevels = delta("prismTopLevelBuilt"), geometry = delta("prismGeometryUploads");
    const double sceneBuffers = delta("prismSceneBufferUploads"), tables = delta("prismEnvironmentTableUploads");
    std::printf("DOMEBURST device_preparations=%g top_level_built=%g top_level_kept=%g geometry_uploads=%g "
                "scene_buffer_uploads=%g lighting_uploads=%g table_uploads=%g buffers_kept=%g\n",
                preparations, topLevels, delta("prismTopLevelKept"), geometry, sceneBuffers,
                delta("prismLightingBufferUploads"), tables, delta("prismSceneBuffersKept"));
    if (options.check && options.devicePreparations && preparations == 0) {
        std::fprintf(stderr, "check failed: no GPU device prepared the edited scenes\n");
        return 1;
    }
    // Each conversion may upload every scene buffer and the three tables once.
    const bool rebuilt = topLevels > fullBuilds || geometry > fullBuilds || (sceneBuffers > 0 && fullBuilds == 0) ||
        (kind == "rotation" && tables > 3 * fullBuilds);
    if (options.check && preparations > 0 && rebuilt) {
        std::fprintf(stderr, "check failed: lighting edits rebuilt the device's scene: %g top levels, %g "
                     "geometry uploads, %g scene buffers, %g environment tables (%g whole-scene conversions)\n",
                     topLevels, geometry, sceneBuffers, tables, fullBuilds);
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::cerr << "usage: prism_hydra_edit_latency <scene> <camera> [--size W H] [--spp N] [--repeats N] "
                     "[--mesh PATH|largest] [--input SHADER.inputs:NAME] [--subdiv] [--early] "
                     "[--setting NAME VALUE]... [--check] [--first KIND] [--first-only]\n";
        return 2;
    }
    try {
        int width = 640, height = 360, spp = 4, repeats = 2;
        std::string meshPath, inputPath, first;
        bool subdiv = false, firstOnly = false;
        int domeBurst = 0, domeInterval = 33, firstScene = 0;
        std::string domeEdit = "rotation";
        Options options;
        std::vector<std::pair<std::string, std::string>> settings;
        for (int i = 3; i < argc; ++i) {
            const std::string option = argv[i];
            auto next = [&] {
                if (++i >= argc) throw std::runtime_error(option + " needs a value");
                return std::string(argv[i]);
            };
            if (option == "--size") {
                width = std::stoi(next());
                height = std::stoi(next());
            } else if (option == "--spp") spp = std::stoi(next());
            else if (option == "--repeats") repeats = std::max(1, std::stoi(next()));
            else if (option == "--mesh") meshPath = next();
            else if (option == "--input") inputPath = next();
            else if (option == "--subdiv") subdiv = true;
            else if (option == "--early") options.early = true;
            else if (option == "--check") options.check = true;
            else if (option == "--expect-device") options.devicePreparations = true;
            else if (option == "--output") options.output = next();
            else if (option == "--first") first = next();
            else if (option == "--first-only") firstOnly = true;
            else if (option == "--dome-burst") domeBurst = std::stoi(next());
            else if (option == "--dome-interval") domeInterval = std::stoi(next());
            else if (option == "--dome-edit") domeEdit = next();
            else if (option == "--first-scene") firstScene = std::stoi(next());
            else if (option == "--setting") {
                std::string name = next();
                settings.emplace_back(name, next());
            } else throw std::runtime_error("unknown option " + option);
        }
        UsdStageRefPtr stage = UsdStage::Open(argv[1]);
        if (!stage) throw std::runtime_error("cannot open the scene");
        UsdImagingGLEngine::Parameters parameters;
        parameters.gpuEnabled = false;
        parameters.rendererPluginId = TfToken("HdPrismRendererPlugin");
        auto makeEngine = [&] {
            auto made = std::make_unique<UsdImagingGLEngine>(parameters);
            if (made->GetCurrentRendererId() != parameters.rendererPluginId)
                throw std::runtime_error("PrismRT plugin not loaded");
            made->SetCameraPath(SdfPath(argv[2]));
            made->SetRenderViewport(GfVec4d(0, 0, width, height));
            auto set = [&](std::string const& name, VtValue value) { made->SetRendererSetting(TfToken(name), value); };
            set("prism:device:type", VtValue(TfToken("cpu")));
            set("prism:sampling:samples", VtValue(spp));
            set("prism:sampling:seed", VtValue(1));
            set("prism:sampling:adaptiveThreshold", VtValue(0.0f));
            for (auto const& [name, text] : settings) set(name, ParseSetting(text));
            made->SetEnablePresentation(false);
            made->SetRendererAovs({HdAovTokens->color});
            return made;
        };
        const std::unique_ptr<UsdImagingGLEngine> owned = makeEngine();
        UsdImagingGLEngine& engine = *owned;
        UsdEditContext session(stage, stage->GetSessionLayer());
        if (firstScene > 0) return FirstScene(engine, stage, firstScene, options, makeEngine);
        if (domeBurst > 0) return DomeBurst(engine, stage, domeBurst, domeInterval, domeEdit, options);

        UsdGeomMesh mesh = FindMesh(stage, meshPath);
        if (!mesh) throw std::runtime_error("no mesh to edit");
        // A Catmull-Clark surface: its edits convert through OpenSubdiv.
        if (subdiv) mesh.GetSubdivisionSchemeAttr().Set(UsdGeomTokens->catmullClark);
        VtIntArray indices, counts;
        mesh.GetFaceVertexIndicesAttr().Get(&indices);
        mesh.GetFaceVertexCountsAttr().Get(&counts);
        VtVec3fArray points;
        mesh.GetPointsAttr().Get(&points);
        TfToken scheme;
        mesh.GetSubdivisionSchemeAttr().Get(&scheme);
        std::printf("mesh %s points=%zu scheme=%s\n", mesh.GetPath().GetText(), points.size(), scheme.GetText());
        UsdShadeInput input = FindInput(stage, mesh, inputPath);
        std::printf("input %s\n", input ? input.GetAttr().GetPath().GetText() : "(none)");
        UsdGeomXformable xformable(mesh.GetPrim());
        GfMatrix4d local(1.0);
        bool resets = false;
        xformable.GetLocalTransformation(&local, &resets);

        Measure(engine, stage, "initial", options, [] {});
        const Measurement unchanged = Measure(engine, stage, "unchanged", options, [] {});
        if (options.check)
            Expect(unchanged.Delta("completedSamples") == 0 && unchanged.Delta("snapshotBuilds") == 0 &&
                       unchanged.Delta("reusedSnapshotBuilds") == 0,
                   "an unchanged stage renders or builds again");

        if (!first.empty()) {
            Measure(engine, stage, "first." + first, options, [&] {
                if (first == "topology") {
                    VtIntArray rotated = indices;
                    const int n = counts.empty() ? 3 : counts[0];
                    std::rotate(rotated.begin(), rotated.begin() + 1, rotated.begin() + n);
                    mesh.GetFaceVertexIndicesAttr().Set(rotated);
                } else if (first == "faces") {
                    VtIntArray newCounts = counts, newIndices = indices;
                    if (!counts.empty() && counts[0] == 4) {
                        newCounts[0] = 3;
                        newCounts.insert(newCounts.begin() + 1, 3);
                        const int a = indices[0], c = indices[2], d = indices[3];
                        newIndices.erase(newIndices.begin() + 3);
                        newIndices.insert(newIndices.begin() + 3, {a, c, d});
                    } else {
                        newCounts.push_back(3);
                        for (int i = 0; i < 3; ++i) newIndices.push_back(indices[i]);
                    }
                    mesh.GetFaceVertexCountsAttr().Set(newCounts);
                    mesh.GetFaceVertexIndicesAttr().Set(newIndices);
                } else if (first == "primvar") {
                    VtVec3fArray colors(points.size(), GfVec3f(0.8f, 0.3f, 0.2f));
                    UsdGeomPrimvarsAPI(mesh.GetPrim())
                        .CreatePrimvar(TfToken("displayColor"), SdfValueTypeNames->Color3fArray, UsdGeomTokens->vertex)
                        .Set(colors);
                } else if (first == "uv") {
                    UsdGeomPrimvarsAPI primvars(mesh.GetPrim());
                    const TfToken name(primvars.HasPrimvar(TfToken("st")) ? "st_edit" : "st");
                    VtVec2fArray uvs(points.size());
                    for (size_t i = 0; i < points.size(); ++i) uvs[i] = GfVec2f(points[i][0], points[i][2]);
                    primvars.CreatePrimvar(name, SdfValueTypeNames->TexCoord2fArray, UsdGeomTokens->vertex).Set(uvs);
                } else if (first == "material") {
                    const SdfPath path("/EditLatencyLooks/Material");
                    UsdShadeMaterial material = UsdShadeMaterial::Define(stage, path);
                    UsdShadeShader shader = UsdShadeShader::Define(stage, path.AppendChild(TfToken("Surface")));
                    shader.CreateIdAttr(VtValue(TfToken("ND_open_pbr_surface_surfaceshader")));
                    shader.CreateInput(TfToken("base_color"), SdfValueTypeNames->Color3f).Set(GfVec3f(0.2f, 0.5f, 0.8f));
                    shader.CreateInput(TfToken("coat_weight"), SdfValueTypeNames->Float).Set(0.7f);
                    shader.CreateInput(TfToken("fuzz_weight"), SdfValueTypeNames->Float).Set(0.3f);
                    UsdShadeOutput out = shader.CreateOutput(TfToken("out"), SdfValueTypeNames->Token);
                    material.CreateSurfaceOutput(TfToken("mtlx")).ConnectToSource(out);
                    UsdShadeMaterialBindingAPI::Apply(mesh.GetPrim()).Bind(material);
                } else if (first == "scheme") {
                    mesh.GetSubdivisionSchemeAttr().Set(scheme == UsdGeomTokens->none ? UsdGeomTokens->catmullClark
                                                                                    : UsdGeomTokens->none);
                } else {
                    throw std::runtime_error("unknown first edit " + first);
                }
            });
            if (firstOnly) return 0;
        }

        for (int r = 0; r < repeats; ++r) {
            const std::string tag = "r" + std::to_string(r) + ".";
            std::vector<std::pair<std::string, Measurement>> edits;
            // Topology: the first face's indices rotated (same counts, new faceVertexIndices).
            edits.emplace_back("topology", Measure(engine, stage, tag + "topology", options, [&] {
                VtIntArray rotated = indices;
                const int n = counts.empty() ? 3 : counts[0];
                std::rotate(rotated.begin(), rotated.begin() + 1 + (r % std::max(1, n - 1)), rotated.begin() + n);
                mesh.GetFaceVertexIndicesAttr().Set(rotated);
            }));
            int pointEdits = 0;
            auto scalePoints = [&] {
                VtVec3fArray moved = points;
                const float scale = 1.0f + 0.01f * float(r * 8 + ++pointEdits);
                for (auto& p : moved) p *= scale;
                mesh.GetPointsAttr().Set(moved);
            };
            // The scene banks alternate: a bank that converted no mesh keeps the conversion time it had
            // after its previous build, two edits earlier.
            auto convertedNoMesh = [&](Measurement const& m) {
                const Measurement& previous = edits[edits.size() - 2].second;
                return Stat(m.after, "meshConversionSeconds") == Stat(previous.after, "meshConversionSeconds") &&
                    m.Delta("prototypeBuildCount") == 0;
            };
            // A non-geometry edit right after a geometry edit: its bank replays the geometry edit, and
            // takes the conversion the other bank made of the same mesh.
            auto expectNoConversion = [&](std::string const& name, Measurement const& m) {
                if (options.check) Expect(convertedNoMesh(m), "the " + name + " edit converted a mesh");
                edits.emplace_back(name, m);
            };
            edits.emplace_back("points", Measure(engine, stage, tag + "points", options, scalePoints));
            auto move = [&](double x) {
                GfMatrix4d m = local;
                m.SetTranslateOnly(local.ExtractTranslation() + GfVec3d(x, 0, 0));
                xformable.ClearXformOpOrder();
                xformable.AddTransformOp().Set(m);
            };
            expectNoConversion("transform", Measure(engine, stage, tag + "transform", options,
                                                     [&] { move(0.01 * (r + 1)); }));
            expectNoConversion("transform_again", Measure(engine, stage, tag + "transform_again", options,
                                                           [&] { move(0.02 * (r + 1)); }));
            if (input) {
                edits.emplace_back("points_2", Measure(engine, stage, tag + "points_2", options, scalePoints));
                expectNoConversion("material", Measure(engine, stage, tag + "material", options, [&] {
                    if (input.GetTypeName() == SdfValueTypeNames->Float) {
                        float v = 0;
                        input.Get(&v);
                        input.Set(v * 0.9f + 0.01f);
                    } else {
                        GfVec3f v;
                        input.Get(&v);
                        input.Set(GfVec3f(v[0] * 0.9f, v[1], v[2]));
                    }
                }));
            }
            edits.emplace_back("points_3", Measure(engine, stage, tag + "points_3", options, scalePoints));
            UsdGeomImageable imageable(mesh.GetPrim());
            expectNoConversion("hide", Measure(engine, stage, tag + "hide", options, [&] { imageable.MakeInvisible(); }));
            expectNoConversion("show", Measure(engine, stage, tag + "show", options, [&] { imageable.MakeVisible(); }));
            const SdfPath added =
                mesh.GetPath().GetParentPath().AppendChild(TfToken("EditLatencyAdded" + std::to_string(r)));
            edits.emplace_back("add_mesh", Measure(engine, stage, tag + "add_mesh", options, [&] {
                UsdGeomMesh copy = UsdGeomMesh::Define(stage, added);
                copy.GetPointsAttr().Set(points);
                copy.GetFaceVertexCountsAttr().Set(counts);
                copy.GetFaceVertexIndicesAttr().Set(indices);
                copy.GetSubdivisionSchemeAttr().Set(scheme);
                GfMatrix4d m = local;
                m.SetTranslateOnly(local.ExtractTranslation() + GfVec3d(0, 0.05, 0));
                copy.AddTransformOp().Set(m);
            }));
            edits.emplace_back("remove_mesh", Measure(engine, stage, tag + "remove_mesh", options,
                                                       [&] { stage->RemovePrim(added); }));
            if (options.check)
                for (auto const& [name, m] : edits)
                    Expect(m.Delta("snapshotBuilds") == 0 && m.Delta("reusedSnapshotBuilds") > 0,
                           "the " + name + " edit rebuilt the whole scene instead of updating a bank");
        }
        if (options.check) std::printf("edit path checks passed\n");
    } catch (std::exception const& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
