// A Hydra host that moves the camera at a fixed input rate, rests, and records the frame timeline
// (docs/hydra_internals.md). An input counts from the time it is due, so a late host shows in it.
#include "core/frame_timeline.h"
#include "hgi_objects.h"
#include "viewport_highlight.h"

#include <OpenImageIO/imageio.h>

#include <pxr/base/gf/camera.h>
#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/range1d.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/bboxCache.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#if !defined(__APPLE__)
#include <pxr/imaging/garch/glApi.h>
#include <pxr/imaging/garch/glDebugWindow.h>
#define PRISM_TIMELINE_WINDOW 1
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

PXR_NAMESPACE_USING_DIRECTIVE
namespace timeline = prism::frame_timeline;

namespace {

constexpr double kNanoseconds = 1e9;

struct Options {
    std::string scene, camera, output, selected;
    int width = 1280, height = 720, spp = 4096, repeats = 3, idle = 0;
    double move = 8.0, rest = 8.0, rate = 60.0, warmup = 5.0, degrees = 15.0;
    bool present = false, converge = false, early = false;
    std::vector<std::pair<std::string, std::string>> settings;
    struct Change {
        int64_t input;
        std::string name, value;
    };
    std::vector<Change> changes; // in the order of their inputs

    // The last input of a movement returns to the scene's view.
    int64_t InputsPerMovement() const { return int64_t(std::lround(move * rate)) + 1; }
};

VtValue ParseSetting(std::string const& text)
{
    if (text == "true" || text == "false") return VtValue(text == "true");
    if (!text.empty() && text.find_first_not_of("-0123456789") == std::string::npos) return VtValue(std::stoi(text));
    if (!text.empty() && text.find_first_not_of("-0123456789.e") == std::string::npos) return VtValue(std::stof(text));
    return VtValue(TfToken(text));
}

class Host {
public:
    explicit Host(Options const& options) : m_options(options), m_stage(UsdStage::Open(options.scene))
    {
        if (!m_stage) throw std::runtime_error("cannot open the scene");
        const UsdGeomCamera camera(m_stage->GetPrimAtPath(SdfPath(options.camera)));
        if (!camera) throw std::runtime_error("no camera " + options.camera);
        const GfCamera view = camera.GetCamera(UsdTimeCode::EarliestTime());
        m_transform = view.GetTransform();
        m_up = UsdGeomGetStageUpAxis(m_stage) == UsdGeomTokens->z ? GfVec3d::ZAxis() : GfVec3d::YAxis();
        // The orbit's centre: the point of the view's axis nearest to the scene's centre.
        UsdGeomBBoxCache boxes(UsdTimeCode::EarliestTime(), {UsdGeomTokens->default_, UsdGeomTokens->render});
        const GfRange3d scene = boxes.ComputeWorldBound(m_stage->GetPseudoRoot()).ComputeAlignedRange();
        const GfVec3d eye = m_transform.ExtractTranslation();
        const GfVec3d axis = m_transform.TransformDir(GfVec3d(0, 0, -1)).GetNormalized();
        const double reach = scene.IsEmpty() ? 1.0 : GfDot(scene.GetMidpoint() - eye, axis);
        m_target = eye + axis * std::max(reach, 1e-3);
        // Near and far planes about the scene, as a viewer sets them: a camera's own may be so far
        // apart that every depth is 1.
        m_frustum = view.GetFrustum();
        if (!scene.IsEmpty()) {
            const double distance = (scene.GetMidpoint() - eye).GetLength(), size = scene.GetSize().GetLength();
            m_frustum.SetNearFar(GfRange1d(std::max(distance - size, 1e-3 * (distance + size)), distance + size));
        }
        m_projection = m_frustum.ComputeProjectionMatrix();

        UsdImagingGLEngine::Parameters parameters;
        parameters.gpuEnabled = options.present;
        parameters.rendererPluginId = TfToken("HdPrismRendererPlugin");
        m_engine = std::make_unique<UsdImagingGLEngine>(parameters);
        if (m_engine->GetCurrentRendererId() != parameters.rendererPluginId)
            throw std::runtime_error("PrismRT plugin not loaded");
        m_engine->SetRenderViewport(GfVec4d(0, 0, options.width, options.height));
        auto set = [&](const char* name, VtValue value) { m_engine->SetRendererSetting(TfToken(name), value); };
        set("prism:sampling:samples", VtValue(options.spp));
        set("prism:sampling:seed", VtValue(1));
        for (auto const& [name, text] : options.settings) set(name.c_str(), ParseSetting(text));
        m_engine->SetRendererAovs({HdAovTokens->color});
#if defined(__APPLE__)
        m_engine->SetEnablePresentation(false);
#else
        m_engine->SetEnablePresentation(options.present);
#endif
        m_params.enableSceneMaterials = true;
        m_params.enableSceneLights = true;
        m_params.colorCorrectionMode = TfToken("sRGB");
        SetView(0.0);
    }

    // Applies the newest input that is due and draws. False once the schedule is over.
    bool Draw()
    {
        const int64_t now = timeline::Now();
        if (!m_start) {
            if (!m_ready) m_ready = FirstSampleShown() ? now : 0;
            if (m_ready && now - m_ready >= int64_t(m_options.warmup * kNanoseconds)) {
                m_start = now;
                Select();
            }
        }
        if (m_start && now >= Movement(m_options.repeats) && (!m_options.converge || m_engine->IsConverged()))
            return false;
        const int64_t due = m_start ? InputsDue(now) : 0;
        for (; m_recorded < due; ++m_recorded) {
            const int64_t time = InputTime(m_recorded);
            if (timeline::Enabled()) timeline::Record(timeline::Event::Input, time, time, uint64_t(m_recorded + 1), {});
        }
        if (due != m_applied) {
            m_applied = due;
            for (; m_changed < m_options.changes.size() && m_options.changes[m_changed].input <= due; ++m_changed) {
                Options::Change const& change = m_options.changes[m_changed];
                std::cerr << "input " << due << ": " << change.name << ' ' << change.value << '\n';
                m_engine->SetRendererSetting(TfToken(change.name), ParseSetting(change.value));
            }
            if (m_options.early) {
                const std::string device = Statistic(m_engine->GetRenderStats(), "prismDevice");
                if (device != m_device) std::cerr << "input " << due << ": device " << device << '\n';
                m_device = device;
            }
            const int64_t inputs = m_options.InputsPerMovement(), step = (due - 1) % inputs + 1;
            const double turn = 2.0 * std::numbers::pi * double(step) / double(inputs);
            SetView(step == inputs ? 0.0 : m_options.degrees * std::sin(turn));
        }
        const timeline::Scope span(timeline::Event::Draw, uint64_t(m_applied));
        m_engine->Render(m_stage->GetPseudoRoot(), m_params);
        if (!m_options.present) CopyPicture();
        return true;
    }
    void Shown() { timeline::Mark(timeline::Event::Shown, uint64_t(m_applied), {}); }

    // Looks at the last picture, which the viewport still shows.
    void Check()
    {
        auto draw = [&](int count) {
            for (int i = 0; i < count; ++i) m_engine->Render(m_stage->GetPseudoRoot(), m_params);
        };
        if (m_options.idle) {
            draw(3);
            m_idleObjects = HgiObjectsMade(m_engine->GetHgi(), [&] { draw(m_options.idle); });
        }
        if (m_options.selected.empty()) return;
        m_params.colorCorrectionMode = TfToken("disabled");
        auto shown = [&](bool highlight, bool outline) {
            m_params.highlight = highlight;
            m_engine->SetRendererSetting(TfToken("prism:selection:outline"), VtValue(outline));
            draw(1);
            return ShownPicture(*m_engine, m_options.width, m_options.height);
        };
        const std::vector<float> plain = shown(false, false), filled = shown(true, false), outlined = shown(true, true);
        if (plain.empty() || filled.empty() || outlined.empty())
            throw std::runtime_error("the viewport shows no float colour");
        m_highlight = CompareHighlight(*m_engine, m_stage->GetPseudoRoot(), m_params, m_frustum, m_options.width,
                                       m_options.height, SdfPath(m_options.selected), plain, filled);
        m_highlight.wrong += WrongOutlinePixels(plain, filled, outlined, m_options.width, m_options.height, 2);
    }

    void WritePicture()
    {
        CopyPicture();
        if (m_options.output.empty()) return;
        const int width = m_options.width, height = m_options.height;
        auto file = OIIO::ImageOutput::create(m_options.output);
        const OIIO::ImageSpec spec(width, height, 4, OIIO::TypeDesc::FLOAT);
        // Hydra's rows go up, the file's down.
        const OIIO::stride_t row = OIIO::stride_t(width) * 4 * sizeof(float);
        if (!file || !file->open(m_options.output, spec) ||
            !file->write_image(OIIO::TypeDesc::FLOAT, m_picture.data() + size_t(height - 1) * width * 4,
                               OIIO::AutoStride, -row) ||
            !file->close())
            throw std::runtime_error("cannot write " + m_options.output);
    }
    void PrintSchedule() const
    {
        const VtDictionary stats = m_engine->GetRenderStats();
        if (const std::string error = Statistic(stats, "renderError"); !error.empty()) throw std::runtime_error(error);
        std::printf("device %s\n", Statistic(stats, "prismDevice").c_str());
        std::printf("presentation %s %s %s %s\n", Statistic(stats, "presentationPath").c_str(),
                    Statistic(stats, "presentationCardPreviews").c_str(),
                    Statistic(stats, "presentationCardCopies").c_str(),
                    Statistic(stats, "presentationFallbackReason").c_str());
        if (m_options.idle)
            std::printf("idle %d draws, %llu objects\n", m_options.idle,
                        static_cast<unsigned long long>(m_idleObjects));
        if (m_options.present && !m_options.selected.empty())
            std::printf("highlight %d pixels, %d wrong\n", m_highlight.selected, m_highlight.wrong);
        std::printf("schedule %lld %g %g %lld %d %d %d\n", static_cast<long long>(m_start), m_options.move,
                    m_options.rest, static_cast<long long>(m_options.InputsPerMovement()), m_options.repeats,
                    m_options.width, m_options.height);
        std::fflush(stdout);
    }

private:
    int64_t Movement(int64_t index) const
    {
        return m_start + int64_t((m_options.move + m_options.rest) * double(index) * kNanoseconds);
    }
    int64_t InputTime(int64_t input) const
    {
        const int64_t inputs = m_options.InputsPerMovement();
        return Movement(input / inputs) + int64_t(double(input % inputs) / m_options.rate * kNanoseconds);
    }
    int64_t InputsDue(int64_t now) const
    {
        const int64_t last = m_options.repeats * m_options.InputsPerMovement();
        int64_t due = m_recorded;
        while (due < last && InputTime(due) <= now) ++due;
        return due;
    }
    // Once the scene is shown: the engine drops a selection of prims that it does not have yet.
    void Select()
    {
        if (m_options.selected.empty()) return;
        m_engine->SetSelectionColor(GfVec4f(1, 1, 0, 0.5f));
        m_engine->SetSelected({SdfPath(m_options.selected)});
        m_params.highlight = true;
    }
    // The view turned by `degrees` about the target.
    void SetView(double degrees)
    {
        GfMatrix4d transform = m_transform;
        if (degrees != 0.0)
            transform *= GfMatrix4d().SetTranslate(-m_target) * GfMatrix4d().SetRotate(GfRotation(m_up, degrees)) *
                GfMatrix4d().SetTranslate(m_target);
        m_engine->SetCameraState(transform.GetInverse(), m_projection);
    }
    // Not while the CPU renders for a graphics card that still prepares.
    bool FirstSampleShown() const
    {
        const VtDictionary stats = m_engine->GetRenderStats();
        for (const char* busy : {"preparationPending", "devicePreparing", "prismGpuPreview"})
            if (const auto state = stats.find(busy);
                !m_options.early && state != stats.end() && state->second == VtValue(true)) return false;
        const std::string samples = Statistic(stats, "completedSamples");
        return !samples.empty() && samples != "0";
    }
    static std::string Statistic(VtDictionary const& stats, const char* name)
    {
        const auto found = stats.find(name);
        return found == stats.end() ? std::string() : TfStringify(found->second);
    }
    void CopyPicture()
    {
        HdRenderBuffer* buffer = m_engine->GetAovRenderBuffer(HdAovTokens->color);
        const size_t floats = size_t(m_options.width) * m_options.height * 4;
        if (!buffer || buffer->GetFormat() != HdFormatFloat32Vec4 ||
            size_t(buffer->GetWidth()) * buffer->GetHeight() * 4 != floats)
            throw std::runtime_error("no float colour of the picture's size");
        const auto* pixels = static_cast<const float*>(buffer->Map());
        if (pixels) m_picture.assign(pixels, pixels + floats);
        buffer->Unmap();
    }

    Options m_options;
    UsdStageRefPtr m_stage;
    std::unique_ptr<UsdImagingGLEngine> m_engine;
    UsdImagingGLRenderParams m_params;
    GfFrustum m_frustum;
    GfMatrix4d m_transform, m_projection;
    GfVec3d m_up, m_target;
    std::vector<float> m_picture;
    int64_t m_ready = 0, m_start = 0;
    int64_t m_recorded = 0, m_applied = 0; // inputs
    size_t m_changed = 0;
    uint64_t m_idleObjects = 0;
    HighlightedPixels m_highlight;
    std::string m_device;
};

#if defined(PRISM_TIMELINE_WINDOW)
// The draws' time on the card, from OpenGL timestamps placed on the timeline's clock.
class DrawClock {
public:
    DrawClock() { glGenQueries(2 * kDraws, m_queries); }
    ~DrawClock() { glDeleteQueries(2 * kDraws, m_queries); }
    void Begin()
    {
        Collect(m_begun - m_collected == kDraws);
        glQueryCounter(m_queries[2 * (m_begun % kDraws)], GL_TIMESTAMP);
    }
    void End() { glQueryCounter(m_queries[2 * (m_begun++ % kDraws) + 1], GL_TIMESTAMP); }
    void Collect(bool wait)
    {
        while (m_collected < m_begun) {
            GLuint const* pair = m_queries + 2 * (m_collected % kDraws);
            GLint available = 0;
            glGetQueryObjectiv(pair[1], GL_QUERY_RESULT_AVAILABLE, &available);
            if (!available && !wait) return;
            wait = false;
            GLuint64 begin = 0, end = 0;
            glGetQueryObjectui64v(pair[0], GL_QUERY_RESULT, &begin);
            glGetQueryObjectui64v(pair[1], GL_QUERY_RESULT, &end);
            Calibrate();
            timeline::RecordCard(timeline::Event::Draw, int64_t(begin) + m_offset, int64_t(end - begin), m_error);
            ++m_collected;
        }
    }

private:
    static constexpr int kDraws = 8;

    // The two clocks read together, the best of a few, once a second.
    void Calibrate()
    {
        if (m_calibrated && timeline::Now() - m_calibrated < int64_t(kNanoseconds)) return;
        m_error = INT64_MAX;
        for (int attempt = 0; attempt < 10; ++attempt) {
            GLint64 card = 0;
            const int64_t before = timeline::Now();
            glGetInteger64v(GL_TIMESTAMP, &card);
            const int64_t after = timeline::Now();
            if ((after - before) / 2 >= m_error) continue;
            m_error = (after - before) / 2;
            m_offset = before + m_error - card;
            m_calibrated = after;
        }
    }

    GLuint m_queries[2 * kDraws] = {};
    int64_t m_begun = 0, m_collected = 0;
    int64_t m_calibrated = 0, m_offset = 0, m_error = 0;
};

class Window final : public GarchGLDebugWindow {
public:
    explicit Window(Options const& options)
        : GarchGLDebugWindow("PrismRT view timeline", options.width, options.height), m_options(options) {}

    void OnInitializeGL() override
    {
        GarchGLApiLoad();
#if defined(_WIN32)
        // Without a frame, so that its inside has the picture's size in real pixels.
        const HWND window = WindowFromDC(wglGetCurrentDC());
        SetWindowLongPtrW(window, GWL_STYLE, WS_POPUP | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN);
        SetWindowPos(window, nullptr, 0, 0, m_options.width, m_options.height,
                     SWP_NOZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        RECT inside = {};
        GetClientRect(window, &inside);
        if (inside.right != m_options.width || inside.bottom != m_options.height)
            throw std::runtime_error("the window has " + std::to_string(inside.right) + " x " +
                                     std::to_string(inside.bottom) + " pixels");
#endif
        m_host = std::make_unique<Host>(m_options);
        m_clock = std::make_unique<DrawClock>();
    }
    // Called after each swap, before the next draw.
    void OnIdle() override
    {
        if (m_drawn) m_host->Shown();
        m_clock->Collect(false);
    }
    void OnPaintGL() override
    {
        m_clock->Begin();
        m_drawn = m_host->Draw();
        m_clock->End();
        if (m_drawn) return;
        m_host->Check();
        ExitApp();
    }
    void OnUninitializeGL() override
    {
        m_clock.reset();
        m_host->WritePicture();
        m_host->PrintSchedule();
        m_host.reset();
    }

private:
    Options m_options;
    std::unique_ptr<Host> m_host;
    std::unique_ptr<DrawClock> m_clock;
    bool m_drawn = false;
};
#endif

void DrawWithoutWindow(Options const& options)
{
    Host host(options);
    // As a 60 Hz screen would ask for draws. Another input rate keeps the two from running in step.
    const auto step = std::chrono::nanoseconds(int64_t(kNanoseconds / 60.0));
    auto next = std::chrono::steady_clock::now();
    while (host.Draw()) {
        host.Shown();
        next = std::max(next + step, std::chrono::steady_clock::now() - step);
        std::this_thread::sleep_until(next);
    }
    if (options.present) host.Check();
    host.WritePicture();
    host.PrintSchedule();
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::cerr << "usage: prism_hydra_view_timeline <scene> <camera> [--size W H] [--spp N] [--move S] [--rest S] "
                     "[--repeats N] [--rate HZ] [--warmup S] [--degrees A] [--present] [--converge] [--early] "
                     "[--output FILE] [--select PRIM] [--idle N] [--setting NAME VALUE]... "
                     "[--during INPUT NAME VALUE]...\n"
                     "--early: moves although the graphics card still prepares; --select: with --present, compares the "
                     "prim's highlight with what clicks select; --idle: with --present, draws the last picture N times "
                     "more and counts the Hgi objects made; --during: a setting that changes with that input of the "
                     "movement\n";
        return 2;
    }
    try {
        Options options;
        options.scene = argv[1];
        options.camera = argv[2];
        for (int i = 3; i < argc; ++i) {
            const std::string option = argv[i];
            auto next = [&] {
                if (++i >= argc) throw std::runtime_error(option + " needs a value");
                return std::string(argv[i]);
            };
            if (option == "--size") {
                options.width = std::stoi(next());
                options.height = std::stoi(next());
            } else if (option == "--spp") options.spp = std::stoi(next());
            else if (option == "--move") options.move = std::stod(next());
            else if (option == "--rest") options.rest = std::stod(next());
            else if (option == "--repeats") options.repeats = std::max(1, std::stoi(next()));
            else if (option == "--rate") options.rate = std::stod(next());
            else if (option == "--warmup") options.warmup = std::stod(next());
            else if (option == "--degrees") options.degrees = std::stod(next());
            else if (option == "--present") options.present = true;
            else if (option == "--converge") options.converge = true;
            else if (option == "--early") options.early = true;
            else if (option == "--output") options.output = next();
            else if (option == "--select") options.selected = next();
            else if (option == "--idle") options.idle = std::stoi(next());
            else if (option == "--setting") {
                std::string name = next();
                options.settings.emplace_back(name, next());
            } else if (option == "--during") {
                const int64_t input = std::stoll(next());
                std::string name = next();
                options.changes.push_back({input, name, next()});
            } else throw std::runtime_error("unknown option " + option);
        }
        if (options.idle && !options.present) throw std::runtime_error("--idle needs --present");
#if defined(PRISM_TIMELINE_WINDOW)
        if (options.present) {
#if defined(_WIN32)
            // Sizes are real pixels at every display scale.
            SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#endif
            Window window(options);
            window.Init();
            window.Run();
            return 0;
        }
#endif
        DrawWithoutWindow(options);
        return 0;
    } catch (std::exception const& error) {
        std::cerr << "prism_hydra_view_timeline: " << error.what() << '\n';
        return 1;
    }
}
