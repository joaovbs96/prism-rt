// Limits::threads (PRISM_THREADS, docs/hydra_settings.md "Thread
// count"): a renderer with a thread limit holds a tbb::global_control, so
// the work of its loads and renders runs on at most that many threads, the
// limit lifts with the renderer, and a fixed-sample render is bit-identical
// to the unlimited one.
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include <tbb/parallel_for.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#endif

namespace {

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

// CPU seconds the process has used (all threads).
double cpuSeconds()
{
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    auto seconds = [](FILETIME t) { return double((uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime) * 1e-7; };
    return seconds(kernel) + seconds(user);
#else
    rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    return double(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) +
           double(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) * 1e-6;
#endif
}

// The most tasks of a parallel_for that run at once.
int observedConcurrency()
{
    std::atomic<int> active{0}, peak{0};
    tbb::parallel_for(0, 4000, [&](int) {
        const int now = ++active;
        int seen = peak.load();
        while (now > seen && !peak.compare_exchange_weak(seen, now)) {}
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(100);
        while (std::chrono::steady_clock::now() < until) {}
        --active;
    });
    return peak.load();
}

prism::RendererOptions options(unsigned threads)
{
    prism::RendererOptions result = prism::RendererOptions::FromEnvironment();
    result.color = {};
    result.color.workingSpace = "lin_rec709";
    result.limits.threads = threads;
    return result;
}

prism::Matrix4d translate(double x, double y, double z)
{
    prism::Matrix4d m;
    m[3][0] = x; m[3][1] = y; m[3][2] = z;
    return m;
}

struct Rendered {
    prism::Image color;
    double wall = 0, cpu = 0;
};

// A quad, a constant environment and a light, 192x128 at 128 samples, CPU.
Rendered render(prism::Renderer const& renderer)
{
    static const std::vector<float> points{-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0};
    static const std::vector<int32_t> counts{4}, indices{0, 1, 2, 3};
    prism::Scene scene = renderer.createScene();
    prism::MaterialDesc red;
    red.color = prism::Color3(0.8f, 0.1f, 0.1f);
    prism::MeshDesc mesh;
    mesh.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
    mesh.faceVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
    mesh.faceVertexIndices = prism::BufferView::Of(indices, 1, prism::DataType::Int32);
    prism::InstanceDesc instance;
    instance.prototype = scene.addMesh(mesh);
    instance.materials = {scene.addMaterial(red)};
    scene.addInstance(instance);
    prism::EnvironmentDesc environment;
    environment.kind = prism::EnvironmentDesc::Kind::Constant;
    environment.color = prism::Color3(0.25f, 0.5f, 0.75f);
    scene.addEnvironment(environment);
    prism::LightDesc light;
    light.transform = prism::Constant(translate(0, 0, 3));
    light.intensity = 10;
    scene.addLight(light);
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(translate(0, 0, 4));
    camera.focalLength = 20;
    camera.nearClip = 0.1f;
    camera.farClip = 100.0f;
    prism::CameraId cameraId = scene.addCamera(camera);
    scene.commit();
    prism::SessionOptions sessionOptions;
    sessionOptions.device = prism::DevicePreference::Cpu;
    sessionOptions.width = 192;
    sessionOptions.height = 128;
    sessionOptions.camera = cameraId;
    sessionOptions.aovs = {prism::Aov::Color};
    sessionOptions.settings.samples = 128;
    sessionOptions.settings.adaptiveThreshold = 0.0f;
    sessionOptions.settings.seed = 1;
    prism::Session session = renderer.createSession(scene, sessionOptions);
    Rendered result;
    const double cpu0 = cpuSeconds();
    const auto t0 = std::chrono::steady_clock::now();
    result.color = session.render().aov(prism::Aov::Color);
    result.wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    result.cpu = cpuSeconds() - cpu0;
    return result;
}

bool same(prism::Image const& a, prism::Image const& b)
{
    if (a.empty() || a.valueCount() != b.valueCount()) return false;
    for (size_t i = 0; i < a.valueCount(); ++i)
        if (a.floats()[i] != b.floats()[i]) return false;
    return true;
}

} // namespace

int main()
{
    const unsigned hardware = std::max(1u, std::thread::hardware_concurrency());
    prism::Image reference;
    {
        prism::Renderer renderer(options(0));
        reference = render(renderer).color;
        check(!reference.empty(), "the default render produced an image");
    }
    for (unsigned limit : {1u, 2u}) {
        if (limit > hardware) continue;
        prism::Renderer renderer(options(limit));
        const int peak = observedConcurrency();
        std::cout << "threads " << limit << ": observed concurrency " << peak << '\n';
        check(peak >= 1 && peak <= int(limit),
              "threads=" + std::to_string(limit) + " limits parallel_for to " + std::to_string(limit) +
              " tasks at once (saw " + std::to_string(peak) + ")");
        const Rendered limited = render(renderer);
        std::cout << "threads " << limit << ": render wall " << limited.wall << " s, cpu " << limited.cpu << " s\n";
        check(same(reference, limited.color),
              "the render at threads=" + std::to_string(limit) + " is bit-identical to the default's");
        // The render's CPU time is within `limit` threads' worth of its wall time
        // (a margin for the main thread's waiting and the allocator).
        check(limited.cpu <= limited.wall * (double(limit) + 0.5) + 0.2,
              "the render at threads=" + std::to_string(limit) + " used " + std::to_string(limited.cpu) +
              " cpu s in " + std::to_string(limited.wall) + " s");
    }
    if (hardware >= 4) {
        // The limit ends with its renderer: the machine's threads work again.
        int peak = 0;
        for (int attempt = 0; attempt < 5 && peak <= 2; ++attempt) peak = observedConcurrency();
        std::cout << "after the renderers: observed concurrency " << peak << " of " << hardware << " threads\n";
        check(peak > 2, "the thread limit lifts when its renderer is destroyed (saw " + std::to_string(peak) + ")");
    }
    if (failures) return 1;
    std::cout << "Thread limit checks passed\n";
    return 0;
}
