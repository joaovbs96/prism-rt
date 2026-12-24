// The order of a commit's material compiles (Scene::Impl::compileAll) and of
// the class observer (the GPU devices' HLSL translation) beside the native
// code generation, on the CPU:
// - ClassObserverCall: beside the caller on its own thread, which carries the
//   caller's logger and material label and a main thread's stack; the
//   destructor waits for it; a
//   failure there is caught; inline on the calling thread otherwise;
// - EnsureSupportModules: concurrent callers of one key get one load's result;
// - the GPU devices' early translation (HLSL backend) beside the native code
//   generation of the same class: every class translated, native programs
//   intact;
// - a commit starts its materials together (the default order): no material
//   compiles alone before the others (the observer calls of different
//   materials overlap);
// - a material that waits for another's program (the same class) lets the
//   next material start: with two workers and materials A, A, B, B starts
//   while the first A still generates its program;
// - every material reaches the observer with an open transaction, and every
//   material still gets its native program (a strict commit fails otherwise,
//   and a CPU render of each material is finite);
// - an observer call that outlasts the native code generation still reads
//   its whole class (the generation stores the class only after it), with
//   several scenes committing at once.
//   prism_material_compile_order_test
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include "color/color_management.h"
#include "device/gpu/program_set_code.h"
#include "material/materialx/shared_mdl_context.h"
#include "material/materialx/support_modules.h"
#include "material/mdl/backend_compiler.h"
#include "material/program/program_events.h"
#include "renderer/renderer_context.h"
#include "renderer/logger.h"

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace {

// The calling thread's stack size in bytes (0 where unknown).
size_t ThreadStackBytes()
{
#if defined(_WIN32)
    ULONG_PTR low = 0, high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    return size_t(high - low);
#elif defined(__APPLE__)
    return pthread_get_stacksize_np(pthread_self());
#else
    pthread_attr_t attributes;
    if (pthread_getattr_np(pthread_self(), &attributes) != 0) return 0;
    size_t bytes = 0;
    pthread_attr_getstacksize(&attributes, &bytes);
    pthread_attr_destroy(&attributes);
    return bytes;
#endif
}

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

using Clock = std::chrono::steady_clock;

void ObserverCall()
{
    // Beside: another thread, the caller's label, waited for by the destructor.
    {
        std::atomic<bool> done{false};
        std::thread::id ran;
        std::string label;
        size_t stack = 0;
        {
            prism::logging::ProblemScope scope("material X");
            mdl::ClassObserverCall call(
                [&] {
                    ran = std::this_thread::get_id();
                    stack = ThreadStackBytes();
                    label = prism::logging::ProblemScope::Label();
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    done = true;
                },
                true);
        }
        check(done.load(), "a call beside the caller has returned when its destructor has");
        check(ran != std::this_thread::get_id(), "a call beside the caller runs on its own thread");
        check(label == "material X", "a call beside the caller carries its material label (" + label + ")");
        check(stack >= prism::SizedThread::kWorkerStackBytes,
              "a call beside the caller has a main thread's stack (" + std::to_string(stack) + " bytes)");
    }
    // Beside: a failure is caught (and logged), not thrown.
    {
        bool threw = false;
        try {
            mdl::ClassObserverCall call([] { throw std::runtime_error("expected test failure"); }, true);
            call.wait();
        } catch (...) {
            threw = true;
        }
        check(!threw, "a failure beside the caller is not thrown to it");
    }
    // Inline: the calling thread, before the constructor returns; a failure propagates.
    {
        std::thread::id ran;
        bool returned = false;
        {
            mdl::ClassObserverCall call([&] { ran = std::this_thread::get_id(); }, false);
            returned = ran == std::this_thread::get_id();
        }
        check(returned, "an inline call runs on the calling thread before the constructor returns");
        bool threw = false;
        try {
            mdl::ClassObserverCall call([] { throw std::runtime_error("expected"); }, false);
        } catch (std::runtime_error const&) {
            threw = true;
        }
        check(threw, "an inline call's failure reaches the caller");
    }
}

prism::RendererOptions Options()
{
    prism::RendererOptions result = prism::RendererOptions::FromEnvironment();
    result.color = {};
    result.color.workingSpace = "lin_rec709";
    return result;
}

void SupportModules(prism::RendererOptions const& options)
{
    mdl::Context& context = prism::materials::SharedMdlContext();
    check(context.is_valid(), "the MDL context is valid");
    const std::string libraries = options.materials.materialxLibraries;
    const std::string mdlPath = libraries + "/mdl";
    const auto color = prism::color::ColorManagement::CreateOrFallback(
        options.color, false, [](std::string const& warning) { std::cerr << warning << '\n'; });
    const std::filesystem::path cache = std::filesystem::temp_directory_path() / "prism_compile_order_test";
    std::vector<std::future<std::string>> calls;
    for (int i = 0; i < 4; ++i)
        calls.push_back(std::async(std::launch::async, [&] {
            return prism::materials::EnsureSupportModules(context, libraries, mdlPath, cache, *color);
        }));
    for (auto& call : calls) {
        const std::string error = call.get();
        check(error.empty(), "the support modules load (" + error + ")");
    }
    check(prism::materials::EnsureSupportModules(context, libraries, mdlPath, cache, *color).empty(),
          "a later call returns the first load's result");
}

std::string Document(std::string const& surface)
{
    return R"(<?xml version="1.0"?>
<materialx version="1.39" colorspace="lin_rec709">
)" + surface + R"(
  <surfacematerial name="mat" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="surface" />
  </surfacematerial>
</materialx>
)";
}

// Four materials of four classes.
std::vector<std::string> Documents()
{
    return {
        Document(R"(  <standard_surface name="surface" type="surfaceshader">
    <input name="base_color" type="color3" value="0.8, 0.2, 0.1" />
  </standard_surface>)"),
        Document(R"(  <ramplr name="ramp" type="color3">
    <input name="valuel" type="color3" value="0, 0, 0" />
    <input name="valuer" type="color3" value="1, 0.5, 0.25" />
  </ramplr>
  <standard_surface name="surface" type="surfaceshader">
    <input name="base_color" type="color3" nodename="ramp" />
  </standard_surface>)"),
        Document(R"(  <open_pbr_surface name="surface" type="surfaceshader">
    <input name="base_color" type="color3" value="0.2, 0.6, 0.3" />
  </open_pbr_surface>)"),
        Document(R"(  <ramptb name="ramp" type="color3">
    <input name="valuet" type="color3" value="0, 0, 1" />
    <input name="valueb" type="color3" value="1, 1, 0" />
  </ramptb>
  <standard_surface name="surface" type="surfaceshader">
    <input name="base_color" type="color3" nodename="ramp" />
    <input name="specular_roughness" type="float" value="0.6" />
  </standard_surface>)"),
    };
}

prism::Matrix4d Translate(double x, double y, double z)
{
    prism::Matrix4d m;
    m[3][0] = x;
    m[3][1] = y;
    m[3][2] = z;
    return m;
}

// The GPU devices' early translation (the renderer's ProgramEvents, the HLSL
// backend) beside the native code generation, in the same transaction: every
// class reaches the listener translated, and the commit's native programs
// are intact (strict commit).
void EarlyTranslation(prism::Renderer const& renderer)
{
    std::mutex mutex;
    std::vector<std::shared_ptr<const prism::device::gpu::MdlProgramCode>> programs;
    auto const& events = renderer.context()->programEvents();
    prism::material::ProgramEvents::Listener listener;
    listener.ready = [&](std::shared_ptr<const prism::device::gpu::MdlProgramCode> const& code) {
        std::lock_guard lock(mutex);
        programs.push_back(code);
    };
    const int token = events->subscribe(std::move(listener));
    prism::SceneOptions sceneOptions;
    sceneOptions.strict = true;
    prism::Scene scene = renderer.createScene(sceneOptions);
    const std::vector<std::string> documents = Documents();
    for (size_t i = 0; i < documents.size(); ++i) {
        prism::MaterialDesc desc;
        desc.kind = prism::MaterialDesc::Kind::MaterialXString;
        desc.name = "E" + std::to_string(i);
        desc.document = documents[i];
        (void)scene.addMaterial(desc);
    }
    bool committed = false;
    try {
        scene.commit();
        committed = true;
    } catch (std::exception const& error) {
        check(false, std::string("the strict commit with early translation succeeds: ") + error.what());
    }
    events->unsubscribe(token);
    check(committed, "every material compiled its native program beside its translation");
    std::lock_guard lock(mutex);
    check(programs.size() == documents.size(),
          "every class was translated early (" + std::to_string(programs.size()) + " programs)");
    bool translated = true, fresh = false, hlsl = true;
    for (auto const& program : programs) {
        translated = translated && program && program->success && !program->code.empty();
        hlsl = hlsl && program && program->form == prism::material::ProgramForm::HlslSource;
        fresh = fresh || (program && !program->fromDisk);
        if (program) std::cout << "early program " << program->digest.substr(0, 12) << " " << (program->code.size() >> 10)
                               << " KB" << (program->fromDisk ? " (disk)" : "") << '\n';
    }
    check(translated, "every early translation succeeded");
    // Translated now or read from gpu-programs, an MDL program compiles through DXC.
    check(hlsl, "every early translation is HLSL source");
    check(fresh, "at least one class was translated in this run (not read from the disk cache)");
}

// A GPU device subscribes only at the end of its creation, while the scene's
// materials compile meanwhile: the front end's hold (ProgramEvents::Hold)
// turns early translation on before any listener and keeps what it
// announces, which the listener then hears when it subscribes (the classes
// compiled before it), once each; with the last hold the kept programs go.
void HeldEarlyTranslation(prism::Renderer const& renderer)
{
    auto const& events = renderer.context()->programEvents();
    check(!prism::material::ProgramEvents::AnyListening(), "no listener before the hold");
    auto hold = prism::material::ProgramEvents::Hold(events);
    check(prism::material::ProgramEvents::AnyListening(), "a hold counts as a listener (early translation on)");
    // Classes of their own (other node graphs than Documents()'s): each is
    // translated early once per process.
    const std::vector<std::string> documents{
        Document(R"(  <ramplr name="ramp" type="color3">
    <input name="valuel" type="color3" value="0.2, 0.2, 0.2" />
    <input name="valuer" type="color3" value="1, 1, 1" />
  </ramplr>
  <standard_surface name="surface" type="surfaceshader">
    <input name="specular_color" type="color3" nodename="ramp" />
  </standard_surface>)"),
        Document(R"(  <ramptb name="ramp" type="color3">
    <input name="valuet" type="color3" value="0.9, 0.1, 0.1" />
    <input name="valueb" type="color3" value="0.1, 0.1, 0.9" />
  </ramptb>
  <open_pbr_surface name="surface" type="surfaceshader">
    <input name="base_color" type="color3" nodename="ramp" />
  </open_pbr_surface>)"),
    };
    {
        prism::Scene scene = renderer.createScene();
        for (size_t i = 0; i < documents.size(); ++i) {
            prism::MaterialDesc desc;
            desc.kind = prism::MaterialDesc::Kind::MaterialXString;
            desc.name = "H" + std::to_string(i);
            desc.document = documents[i];
            (void)scene.addMaterial(desc);
        }
        scene.commit();
    }
    std::mutex mutex;
    std::vector<std::string> heard;
    prism::material::ProgramEvents::Listener listener;
    listener.ready = [&](std::shared_ptr<const prism::device::gpu::MdlProgramCode> const& code) {
        std::lock_guard lock(mutex);
        heard.push_back(code ? code->digest : std::string());
    };
    const int token = events->subscribe(listener);
    {
        std::lock_guard lock(mutex);
        check(heard.size() == documents.size(),
              "the listener hears the classes compiled before it subscribed (" + std::to_string(heard.size()) +
                  " programs)");
        std::vector<std::string> unique = heard;
        std::sort(unique.begin(), unique.end());
        check(std::unique(unique.begin(), unique.end()) == unique.end() && !unique.front().empty(),
              "each kept program is heard once");
    }
    hold.reset();
    check(prism::material::ProgramEvents::AnyListening(), "the listener keeps early translation on");
    events->unsubscribe(token);
    // Nothing is kept without a hold: a later listener hears no earlier program.
    size_t later = 0;
    prism::material::ProgramEvents::Listener counter;
    counter.ready = [&](std::shared_ptr<const prism::device::gpu::MdlProgramCode> const&) { ++later; };
    const int second = events->subscribe(counter);
    events->unsubscribe(second);
    check(later == 0, "the kept programs go with the last hold");
    check(!prism::material::ProgramEvents::AnyListening(), "no listener after the hold and the listener left");
}

// Holds the first observer call until another one starts (of another class with
// `otherClass`) or a minute passes, so calls that may overlap do.
class FirstCallHold {
public:
    explicit FirstCallHold(bool otherClass) : m_otherClass(otherClass) {}
    // Returns the call's start. It is taken under the lock, so that the starts have the order of the calls.
    Clock::time_point Enter(std::string const& key)
    {
        std::unique_lock lock(m_mutex);
        const Clock::time_point start = Clock::now();
        m_started.push_back(key);
        m_changed.notify_all();
        if (m_started.size() != 1) return start;
        m_changed.wait_for(lock, std::chrono::seconds(60), [&] {
            for (size_t i = 1; i < m_started.size(); ++i)
                if (!m_otherClass || m_started[i] != m_started.front()) return true;
            return false;
        });
        return start;
    }

private:
    const bool m_otherClass;
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::vector<std::string> m_started;
};

void CommitOrder()
{
    // Two workers: the default, half the hardware threads, is one on a
    // two-core machine, where the materials can only compile one by one.
    prism::RendererOptions rendererOptions = Options();
    rendererOptions.limits.materialThreads = 2;
    const prism::Renderer renderer(rendererOptions);
    struct Call {
        Clock::time_point start, end;
        std::string key;
        bool open = false;
        mi::Size parameters = 0;
    };
    std::mutex mutex;
    std::vector<Call> calls;
    FirstCallHold hold(false);
    mdl::SetClassObserver([&](mdl::Context const&, std::string const& key, mi::neuraylib::ITransaction* transaction,
                              mi::neuraylib::ICompiled_material const* material, prism::material::ProgramEvents*) {
        Call call;
        call.key = key;
        call.open = transaction && transaction->is_open();
        call.parameters = material ? material->get_parameter_count() + 1 : 0;
        call.start = hold.Enter(key);
        call.end = Clock::now();
        std::lock_guard lock(mutex);
        calls.push_back(call);
    });
    prism::SceneOptions sceneOptions;
    sceneOptions.strict = true; // a material without its program fails the commit
    prism::Scene scene = renderer.createScene(sceneOptions);
    std::vector<prism::MaterialId> materials;
    const std::vector<std::string> documents = Documents();
    for (size_t i = 0; i < documents.size(); ++i) {
        prism::MaterialDesc desc;
        desc.kind = prism::MaterialDesc::Kind::MaterialXString;
        desc.name = "M" + std::to_string(i);
        desc.document = documents[i];
        materials.push_back(scene.addMaterial(desc));
    }
    // One quad per material, side by side.
    std::vector<std::vector<float>> points(materials.size());
    std::vector<int32_t> counts{4}, indices{0, 1, 2, 3};
    for (size_t i = 0; i < materials.size(); ++i) {
        const float x0 = -2.0f + float(i), x1 = x0 + 1.0f;
        points[i] = {x0, -0.5f, 0, x1, -0.5f, 0, x1, 0.5f, 0, x0, 0.5f, 0};
        prism::MeshDesc mesh;
        mesh.points = prism::Constant(prism::BufferView::Of(points[i], 3, prism::DataType::Float32));
        mesh.faceVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
        mesh.faceVertexIndices = prism::BufferView::Of(indices, 1, prism::DataType::Int32);
        prism::InstanceDesc instance;
        instance.prototype = scene.addMesh(mesh);
        instance.materials = {materials[i]};
        scene.addInstance(instance);
    }
    prism::EnvironmentDesc environment;
    environment.kind = prism::EnvironmentDesc::Kind::Constant;
    scene.addEnvironment(environment);
    bool committed = false;
    try {
        scene.commit();
        committed = true;
    } catch (std::exception const& error) {
        check(false, std::string("the strict commit succeeds: ") + error.what());
    }
    mdl::SetClassObserver(nullptr);
    check(committed, "every material compiled with its native program");
    check(calls.size() == materials.size(),
          "the observer saw every material (" + std::to_string(calls.size()) + " calls)");
    bool open = true, parameters = true;
    for (Call const& call : calls) {
        open = open && call.open;
        parameters = parameters && call.parameters > 0;
    }
    check(open && parameters, "the observer reads each class in its open transaction");
    if (calls.size() >= 2) {
        // The first call to start: another starts before it ends (the first
        // material no longer compiles alone).
        auto first = calls.begin();
        for (auto it = calls.begin(); it != calls.end(); ++it)
            if (it->start < first->start) first = it;
        bool overlap = false;
        for (auto it = calls.begin(); it != calls.end(); ++it)
            if (it != first && it->start < first->end) overlap = true;
        check(overlap, "the first material does not compile alone (its observer call overlaps another's)");
    }
    if (!committed) return;
    // The native programs render: one CPU sample per pixel, all finite.
    prism::SessionOptions options;
    options.device = prism::DevicePreference::Cpu;
    options.allowFallback = false;
    options.width = 32;
    options.height = 8;
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(Translate(0, 0, 5));
    camera.projection = prism::CameraDesc::Projection::Orthographic;
    camera.horizontalAperture = 40.0f;
    camera.verticalAperture = 10.0f;
    options.cameraDesc = camera;
    options.aovs = {prism::Aov::Color};
    options.settings.samples = 1;
    options.settings.adaptiveThreshold = 0.0f;
    prism::Session session = renderer.createSession(scene, options);
    prism::Image image = session.render().aov(prism::Aov::Color);
    bool finite = image.valueCount() > 0;
    for (size_t i = 0; i < image.valueCount(); ++i) finite = finite && std::isfinite(image.floats()[i]);
    check(finite, "the CPU render of the materials is finite");
}

// Two workers, materials A, A (one class: equal documents), B: the second A
// waits for the first's program, and B starts meanwhile instead of waiting
// for a worker. The observer runs inside the program's generation (the
// generation waits for it), so a long observer call keeps the first A's
// program pending until B starts.
void WaitingLetsOthersStart()
{
    prism::RendererOptions options = Options();
    options.limits.materialThreads = 2;
    const prism::Renderer renderer(options);
    struct Call {
        Clock::time_point start, end;
        std::string key;
    };
    std::mutex mutex;
    std::vector<Call> calls;
    FirstCallHold hold(true);
    mdl::SetClassObserver([&](mdl::Context const&, std::string const& key, mi::neuraylib::ITransaction*,
                              mi::neuraylib::ICompiled_material const*, prism::material::ProgramEvents*) {
        Call call;
        call.key = key;
        call.start = hold.Enter(key);
        call.end = Clock::now();
        std::lock_guard lock(mutex);
        calls.push_back(call);
    });
    prism::SceneOptions sceneOptions;
    sceneOptions.strict = true;
    prism::Scene scene = renderer.createScene(sceneOptions);
    // Node graphs not compiled by the earlier checks: their classes are new
    // (values alone would only be arguments of a class compiled before).
    const std::string a = Document(R"(  <splitlr name="split" type="color3">
    <input name="valuel" type="color3" value="0.3, 0.3, 0.9" />
    <input name="valuer" type="color3" value="0.9, 0.3, 0.3" />
  </splitlr>
  <open_pbr_surface name="surface" type="surfaceshader">
    <input name="base_color" type="color3" nodename="split" />
  </open_pbr_surface>)");
    const std::string b = Document(R"(  <splittb name="split" type="color3">
    <input name="valuet" type="color3" value="0.9, 0.9, 0.2" />
    <input name="valueb" type="color3" value="0.2, 0.9, 0.9" />
  </splittb>
  <open_pbr_surface name="surface" type="surfaceshader">
    <input name="specular_color" type="color3" nodename="split" />
  </open_pbr_surface>)");
    for (auto const& [name, document] : {std::pair{"A1", a}, std::pair{"A2", a}, std::pair{"B", b}}) {
        prism::MaterialDesc desc;
        desc.kind = prism::MaterialDesc::Kind::MaterialXString;
        desc.name = name;
        desc.document = document;
        (void)scene.addMaterial(desc);
    }
    bool committed = false;
    try {
        scene.commit();
        committed = true;
    } catch (std::exception const& error) {
        check(false, std::string("the strict commit of A, A, B succeeds: ") + error.what());
    }
    mdl::SetClassObserver(nullptr);
    check(committed, "materials A, A and B compiled with their native programs");
    std::lock_guard lock(mutex);
    // The first call of each class.
    std::map<std::string, Call> firsts;
    for (Call const& call : calls) {
        auto [it, inserted] = firsts.emplace(call.key, call);
        if (!inserted && call.start < it->second.start) it->second = call;
    }
    check(firsts.size() == 2, "A and B are two classes (" + std::to_string(firsts.size()) + ")");
    if (firsts.size() != 2) return;
    auto first = firsts.begin(), second = std::next(first);
    if (second->second.start < first->second.start) std::swap(first, second);
    check(second->second.start < first->second.end,
          "B starts while the first A generates its program (the waiting A lets it start)");
}

// Walks a compiled class's body and temporaries: what the HLSL translation
// reads (mdl::SetsNormals, the link unit). Returns the expressions visited.
size_t ReadClass(mi::neuraylib::ICompiled_material const* material)
{
    using E = mi::neuraylib::IExpression;
    if (!material) return 0;
    size_t visited = 0;
    std::vector<mi::base::Handle<const E>> stack;
    mi::base::Handle<const mi::neuraylib::IExpression_direct_call> body(material->get_body());
    if (!body) return 0;
    stack.emplace_back(body->get_interface<const E>());
    for (mi::Size i = 0; i < material->get_temporary_count(); ++i)
        stack.emplace_back(material->get_temporary(i));
    while (!stack.empty()) {
        auto expression = stack.back();
        stack.pop_back();
        if (!expression) continue;
        ++visited;
        if (expression->get_kind() != E::EK_DIRECT_CALL) continue;
        mi::base::Handle<const mi::neuraylib::IExpression_direct_call> call(
            expression->get_interface<mi::neuraylib::IExpression_direct_call>());
        mi::base::Handle<const mi::neuraylib::IExpression_list> arguments(call->get_arguments());
        for (mi::Size i = 0; arguments && i < arguments->get_size(); ++i)
            stack.emplace_back(arguments->get_expression(i));
    }
    return visited;
}

// The class observer may still read its class when the native code
// generation is done: the generation stores the class in the database (for
// the GPU devices), which ends the use of the observer's handle, so it waits
// for the observer first. Each observer call here outlasts the native code
// generation, then reads its whole class; several scenes commit at once, as
// several sessions translate early together.
void ObserverOutlastsNativeGeneration()
{
    const prism::Renderer renderer(Options());
    std::atomic<int> calls{0}, read{0};
    mdl::SetClassObserver([&](mdl::Context const&, std::string const&, mi::neuraylib::ITransaction*,
                              mi::neuraylib::ICompiled_material const* material, prism::material::ProgramEvents*) {
        ++calls;
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        if (ReadClass(material) > 0) ++read;
    });
    // Node graphs of their own: classes not compiled by the earlier checks.
    const std::vector<std::string> documents{
        Document(R"(  <splitlr name="split" type="color3">
    <input name="valuel" type="color3" value="0.1, 0.8, 0.1" />
    <input name="valuer" type="color3" value="0.8, 0.1, 0.8" />
  </splitlr>
  <standard_surface name="surface" type="surfaceshader">
    <input name="base_color" type="color3" nodename="split" />
  </standard_surface>)"),
        Document(R"(  <splittb name="split" type="color3">
    <input name="valuet" type="color3" value="0.1, 0.1, 0.8" />
    <input name="valueb" type="color3" value="0.8, 0.8, 0.1" />
  </splittb>
  <standard_surface name="surface" type="surfaceshader">
    <input name="specular_color" type="color3" nodename="split" />
  </standard_surface>)"),
        Document(R"(  <open_pbr_surface name="surface" type="surfaceshader">
    <input name="transmission_weight" type="float" value="1" />
    <input name="geometry_opacity" type="float" value="0.5" />
    <input name="transmission_depth" type="float" value="100" />
  </open_pbr_surface>)"),
        Document(R"(  <ramp4 name="ramp" type="color3">
    <input name="valuetl" type="color3" value="1, 0, 0" />
    <input name="valuetr" type="color3" value="0, 1, 0" />
    <input name="valuebl" type="color3" value="0, 0, 1" />
    <input name="valuebr" type="color3" value="1, 1, 1" />
  </ramp4>
  <open_pbr_surface name="surface" type="surfaceshader">
    <input name="base_color" type="color3" nodename="ramp" />
  </open_pbr_surface>)"),
    };
    std::vector<std::future<std::string>> commits;
    for (size_t i = 0; i < documents.size(); ++i)
        commits.push_back(std::async(std::launch::async, [&, i]() -> std::string {
            try {
                prism::SceneOptions sceneOptions;
                sceneOptions.strict = true;
                prism::Scene scene = renderer.createScene(sceneOptions);
                prism::MaterialDesc desc;
                desc.kind = prism::MaterialDesc::Kind::MaterialXString;
                desc.name = "S" + std::to_string(i);
                desc.document = documents[i];
                (void)scene.addMaterial(desc);
                scene.commit();
                return {};
            } catch (std::exception const& error) {
                return error.what();
            }
        }));
    for (auto& commit : commits) {
        const std::string error = commit.get();
        check(error.empty(), "a concurrent strict commit succeeds (" + error + ")");
    }
    mdl::SetClassObserver(nullptr);
    check(calls.load() == int(documents.size()),
          "the observer saw every class (" + std::to_string(calls.load()) + " calls)");
    check(read.load() == calls.load(), "every observer call read its whole class after the native generation (" +
                                           std::to_string(read.load()) + " of " + std::to_string(calls.load()) + ")");
}

} // namespace

void SetEnv(char const* name, std::string const& value)
{
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

int ProcessId()
{
#ifdef _WIN32
    return _getpid();
#else
    return getpid();
#endif
}

int main()
{
    // A cache of its own: the early translations must not come from the disk.
    const std::filesystem::path cache = std::filesystem::temp_directory_path() /
                                        ("prism_compile_order_" + std::to_string(ProcessId()));
    SetEnv("PRISM_CACHE_DIR", cache.string());
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup()
        {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } cleanup{cache};
    try {
        ObserverCall();
        const prism::RendererOptions options = Options();
        if (options.materials.materialxLibraries.empty()) {
            std::cout << "material compile order checks skipped (no PRISM_MATERIALX_LIBRARY_PATH)\n";
            return failures ? 1 : 77;
        }
        const prism::Renderer renderer(options);
        SupportModules(options);
        HeldEarlyTranslation(renderer);
        EarlyTranslation(renderer);
        CommitOrder();
        WaitingLetsOthersStart();
        ObserverOutlastsNativeGeneration();
    } catch (std::exception const& error) {
        std::cerr << "FAILED with an exception: " << error.what() << '\n';
        return 1;
    }
    if (failures) return 1;
    std::cout << "material compile order: all checks passed\n";
    return 0;
}
