// The Vulkan compute kernel compiled in the background of a progressive render (VulkanDevice::Impl::KernelJob).
// Usage: prism_background_kernel_test [cold | raygen]; exit code 77 without a Vulkan device.
// The checks without an argument expect the raygen shaders of `raygen` in PRISM_CACHE_DIR, and no kernels.
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <iostream>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (condition) return;
    std::cerr << "FAILED: " << message << '\n';
    ++failures;
}

void SetEnvironment(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

prism::Matrix4d Translate(double x, double y, double z)
{
    prism::Matrix4d m;
    m[3][0] = x;
    m[3][1] = y;
    m[3][2] = z;
    return m;
}

// Surfaces of distinct structure: each is an MDL program of its own.
prism::MaterialDesc Material(int kind)
{
    static const char* const kSurfaces[] = {
        "<open_pbr_surface name=\"S\" type=\"surfaceshader\">"
        "<input name=\"base_color\" type=\"color3\" value=\"0.8, 0.3, 0.2\" />"
        "<input name=\"specular_roughness\" type=\"float\" value=\"0.4\" /></open_pbr_surface>",
        "<standard_surface name=\"S\" type=\"surfaceshader\">"
        "<input name=\"base_color\" type=\"color3\" value=\"0.2, 0.7, 0.3\" />"
        "<input name=\"metalness\" type=\"float\" value=\"1\" />"
        "<input name=\"specular_roughness\" type=\"float\" value=\"0.3\" /></standard_surface>",
        "<gltf_pbr name=\"S\" type=\"surfaceshader\">"
        "<input name=\"base_color\" type=\"color3\" value=\"0.2, 0.3, 0.8\" />"
        "<input name=\"roughness\" type=\"float\" value=\"0.6\" />"
        "<input name=\"metallic\" type=\"float\" value=\"0\" /></gltf_pbr>",
        "<open_pbr_surface name=\"S\" type=\"surfaceshader\">"
        "<input name=\"transmission_weight\" type=\"float\" value=\"1\" />"
        "<input name=\"specular_roughness\" type=\"float\" value=\"0.3\" /></open_pbr_surface>",
        "<open_pbr_surface name=\"S\" type=\"surfaceshader\">"
        "<input name=\"base_color\" type=\"color3\" value=\"0.7, 0.6, 0.2\" />"
        "<input name=\"base_metalness\" type=\"float\" value=\"0.5\" />"
        "<input name=\"coat_weight\" type=\"float\" value=\"1\" /></open_pbr_surface>",
    };
    prism::MaterialDesc desc;
    desc.kind = prism::MaterialDesc::Kind::MaterialXString;
    desc.name = std::format("program{}", kind);
    desc.document = std::string("<?xml version=\"1.0\"?><materialx version=\"1.39\">") + kSurfaces[kind] +
        "<surfacematerial name=\"M\" type=\"material\">"
        "<input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"S\" /></surfacematerial></materialx>";
    return desc;
}

prism::LightDesc Light(float intensity = 20.0f)
{
    prism::LightDesc light;
    light.transform = prism::Constant(Translate(0, 3, 4));
    light.intensity = intensity;
    return light;
}

struct TestScene {
    prism::Scene scene;
    prism::CameraId camera;
    prism::MaterialId material;
    prism::InstanceId instance;
};

// A unit sphere of Material(kind) under a constant environment, with a sphere light or not.
TestScene Build(prism::Renderer const& renderer, int kind, bool light)
{
    static const std::vector<float> centers{0, 0, 0}, radii{1};
    TestScene t{renderer.createScene(), {}, {}, {}};
    prism::SpheresDesc spheres;
    spheres.centers = prism::Constant(prism::BufferView::Of(centers, 3, prism::DataType::Float32));
    spheres.radii = prism::BufferView::Of(radii, 1, prism::DataType::Float32);
    prism::InstanceDesc ball;
    ball.prototype = t.scene.addSpheres(spheres);
    t.material = t.scene.addMaterial(Material(kind));
    ball.materials = {t.material};
    t.instance = t.scene.addInstance(ball);
    prism::EnvironmentDesc environment;
    environment.kind = prism::EnvironmentDesc::Kind::Constant;
    environment.color = prism::Color3(0.6f, 0.65f, 0.7f);
    t.scene.addEnvironment(environment);
    if (light) t.scene.addLight(Light());
    prism::CameraDesc camera;
    camera.cameraToWorld = prism::Constant(Translate(0, 0, 5));
    camera.focalLength = 30;
    camera.nearClip = 0.1f;
    camera.farClip = 100.0f;
    t.camera = t.scene.addCamera(camera);
    t.scene.commit();
    return t;
}

// `interim`: the GPU may start before its kernel is built.
prism::SessionOptions Options(TestScene const& t, bool interim = true)
{
    prism::SessionOptions options;
    options.device = prism::DevicePreference::Vulkan;
    options.width = 64;
    options.height = 48;
    options.camera = t.camera;
    options.settings.samples = 32;
    options.settings.adaptiveThreshold = 0.0f;
    options.settings.seed = 1;
    options.progressive.previewEnabled = false;
    options.progressive.gpuPreparationPreview = interim;
    return options;
}

std::vector<float> Pixels(prism::Image const& image)
{
    return image.empty() ? std::vector<float>() : std::vector<float>(image.floats(), image.floats() + image.valueCount());
}

std::string Layout(prism::Session const& session) { return session.status().materialPlan.layout; }

// The colour of the running accumulation once it converged.
std::vector<float> Finish(prism::Session const& session, std::string const& what)
{
    const prism::SessionStatus status = session.wait(300.0);
    check(status.state == prism::SessionState::Converged, what + ": the render did not converge (" + status.error + ")");
    return Pixels(session.aov(prism::Aov::Color));
}

// Restarts the accumulation until the compute kernel took over; the image of the next one, all of the kernel.
std::vector<float> AfterSwap(prism::Session& session, std::string const& what)
{
    const auto deadline = Clock::now() + std::chrono::seconds(400);
    while (Clock::now() < deadline) {
        session.restart();
        Finish(session, what);
        if (Layout(session) == "kernel") {
            session.restart();
            return Finish(session, what);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    check(false, what + ": the kernel never replaced the callables");
    return {};
}

bool Same(std::vector<float> const& a, std::vector<float> const& b)
{
    return !a.empty() && a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

// Root mean square difference over the mean of `b`.
double Difference(std::vector<float> const& a, std::vector<float> const& b)
{
    if (a.empty() || a.size() != b.size()) return 1e30;
    double squares = 0, sum = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        squares += (double(a[i]) - b[i]) * (double(a[i]) - b[i]);
        sum += b[i];
    }
    return std::sqrt(squares / double(a.size())) / std::max(sum / double(a.size()), 1e-6);
}

// A fresh session that waits for its kernel, progressive.
std::vector<float> Waited(prism::Renderer const& renderer, int kind, bool light)
{
    TestScene t = Build(renderer, kind, light);
    prism::Session session = renderer.createSession(t.scene, Options(t, false));
    session.start();
    std::vector<float> image = Finish(session, "reference");
    check(Layout(session) == "kernel", "a session that waits for its kernel rendered with " + Layout(session));
    return image;
}

// The two layouts may round differently: far below the noise of 32 samples.
constexpr double kRounding = 0.01;

// Of a material and light no other check combines: their kernels must not be in the cache yet.
void TestCold(prism::Renderer const& renderer)
{
    TestScene t = Build(renderer, 2, false);
    prism::Session session = renderer.createSession(t.scene, Options(t));
    session.start();
    const std::vector<float> first = Finish(session, "cold");
    std::cout << "the first image is of the " << Layout(session) << std::endl;
    check(Difference(first, Waited(renderer, 2, false)) < kRounding, "the first image differs from the kernel's");
}

void TestSwap(prism::Renderer const& renderer)
{
    TestScene t = Build(renderer, 0, false);
    prism::Session session = renderer.createSession(t.scene, Options(t));
    session.start();
    const std::vector<float> first = Finish(session, "first accumulation");
    check(Layout(session) == "callables", "the first accumulation rendered with " + Layout(session));
    const std::vector<float> after = AfterSwap(session, "swap");
    const std::vector<float> waited = Waited(renderer, 0, false);
    std::cout << "callables against the kernel: " << Difference(first, waited) << std::endl;
    check(Difference(first, waited) < kRounding, "the callables' image differs from the kernel's");
    check(Same(after, waited), "the image after the swap differs from a session's that waited for the kernel");

    // A first light needs another kernel: callables again until it is ready.
    t.scene.addLight(Light());
    t.scene.commit();
    session.restart();
    Finish(session, "light added");
    check(Layout(session) == "callables", "adding a light waited for a kernel");
    check(Same(AfterSwap(session, "light added"), Waited(renderer, 0, true)), "the image with an added light differs from a fresh session's");

    // Light AOVs, asked for once the kernel is in use.
    session.setAovs({prism::Aov::Color, prism::Aov::Albedo});
    const uint64_t accumulations = session.status().accumulations;
    session.restart();
    bool preparing = false;
    // The state is the last accumulation's until the render thread takes the restart.
    const auto start = Clock::now();
    for (prism::SessionStatus status = session.status();
         (status.accumulations == accumulations || status.state == prism::SessionState::Running) &&
         Clock::now() - start < std::chrono::seconds(300);
         status = session.status()) {
        preparing |= status.preparing;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(preparing, "the kernel of the light AOVs was not reported as preparation");
    Finish(session, "light AOVs");
    const std::vector<float> albedo = Pixels(session.aov(prism::Aov::Albedo));
    check(std::any_of(albedo.begin(), albedo.end(), [](float v) { return v > 0.0f; }), "the albedo is black");
}

// The material sets whose kernel is built: the device leaves a marker for each in PRISM_CACHE_DIR.
size_t BuiltKernels()
{
    const char* cache = std::getenv("PRISM_CACHE_DIR");
    size_t count = 0;
    std::error_code failed;
    for (std::filesystem::recursive_directory_iterator it(cache ? cache : "", failed), end; !failed && it != end;
         it.increment(failed))
        count += it->path().extension() == ".kernel-set";
    return count;
}

// The kernel takes over in the middle of an accumulation, which continues.
void TestSwapWhileAccumulating(prism::Renderer const& renderer, int kind, bool light)
{
    const std::string what = std::format("swap while accumulating (material {}, light {})", kind, light);
    constexpr uint64_t kSamples = 4096;
    // Then the passes wait for the kernel: one long glass path may round differently in the two layouts.
    constexpr uint64_t kCallableSamples = 50;
    TestScene t = Build(renderer, kind, light);
    prism::SessionOptions options = Options(t);
    options.settings.samples = int(kSamples);
    std::vector<float> image;
    uint64_t swapped = 0;
    {
        prism::Session session = renderer.createSession(t.scene, options);
        const size_t kernels = BuiltKernels();
        session.start();
        // A few passes at a time until the kernel is there, so that samples are left for it.
        const auto start = Clock::now();
        auto inTime = [&] { return Clock::now() - start < std::chrono::seconds(400); };
        while (swapped == 0 && inTime()) {
            const uint64_t before = session.status().samples;
            while (session.status().samples == before && session.status().state != prism::SessionState::Converged)
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            session.pause();
            session.wait();
            const prism::SessionStatus status = session.status();
            if (before == 0) check(status.materialPlan.layout == "callables", what + ": it began with the kernel");
            if (status.materialPlan.layout == "kernel") swapped = status.samples;
            while (swapped == 0 && status.samples >= kCallableSamples && BuiltKernels() <= kernels && inTime())
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (swapped == 0) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            session.resume();
        }
        image = Finish(session, what);
        check(session.status().samples == kSamples, what + ": the sample count differs");
    }
    check(swapped > 1 && swapped < kSamples, what + ": the kernel did not take over in between");
    options.progressive.gpuPreparationPreview = false;
    prism::Session session = renderer.createSession(t.scene, options);
    session.start();
    const std::vector<float> reference = Finish(session, what + ", reference");
    check(Layout(session) == "kernel", what + ": the reference used " + Layout(session));
    size_t differing = 0;
    float largest = 0.0f;
    for (size_t i = 0; i < std::min(image.size(), reference.size()); ++i) {
        differing += image[i] != reference[i];
        largest = std::max(largest, std::abs(image[i] - reference[i]));
    }
    std::cout << what << ": by sample " << swapped << " of " << kSamples << ", " << differing << " of " << image.size()
              << " values differ, largest " << largest << ", RMSE " << Difference(image, reference) << std::endl;
    // The two layouts round differently: measured up to 1.5e-6 relative RMSE and 7.2e-5 per value (glass).
    check(Difference(image, reference) < 1e-5 && largest < 1e-3f, what + ": the image differs from the kernel's");
}

void TestEditsAndBatch(prism::Renderer const& renderer)
{
    TestScene t = Build(renderer, 1, false);
    prism::Session session = renderer.createSession(t.scene, Options(t));
    session.start();
    Finish(session, "before the edits");
    check(Layout(session) == "callables", "a new material rendered with " + Layout(session));
    // A light while the kernel compiles, then another material: its kernel is another one.
    const prism::LightId light = t.scene.addLight(Light());
    t.scene.commit();
    session.restart();
    const std::vector<float> lit = Finish(session, "light edit");
    check(Layout(session) == "callables", "the light edit waited for the kernel");
    // A value alone keeps the callables, and the plan says so.
    t.scene.updateLight(light, Light(25.0f));
    t.scene.commit();
    session.restart();
    check(!Same(Finish(session, "intensity edit"), lit), "the intensity edit changed nothing");
    check(Layout(session) == "callables", "an intensity edit reports the " + Layout(session) + " over callables");
    t.scene.updateLight(light, Light());
    t.scene.updateMaterial(t.material, Material(2));
    t.scene.commit();
    session.restart();
    const std::vector<float> edited = Finish(session, "material edit");
    check(Layout(session) == "callables", "the material edit waited for a kernel");

    // The device holds callables and compiles their kernel: render() waits for it, so it never mixes layouts.
    session.cancel();
    session.wait();
    const std::vector<float> batch = Pixels(session.render().aov(prism::Aov::Color));
    check(Layout(session) == "kernel", "render() used " + Layout(session));
    {
        TestScene fresh = Build(renderer, 2, true);
        prism::Session warm = renderer.createSession(fresh.scene, Options(fresh));
        check(Same(batch, Pixels(warm.render().aov(prism::Aov::Color))),
              "render() after interim callables differs from a warm session's");
    }
    session.start();
    const std::vector<float> after = AfterSwap(session, "after the edits");
    const std::vector<float> waited = Waited(renderer, 2, true);
    check(Same(after, waited), "the image after the edits differs from a fresh session's");
    check(Difference(edited, waited) < kRounding, "the edited material's callables differ from its kernel");
    check(Difference(lit, Waited(renderer, 1, true)) < kRounding, "the light edit's image differs from a fresh session's");
}

// prepare() after an instance move over interim callables leaves the kernel in place.
void TestMoveAndPrepare(prism::Renderer const& renderer)
{
    TestScene t = Build(renderer, 4, false);
    prism::Session session = renderer.createSession(t.scene, Options(t));
    session.start();
    Finish(session, "before the move");
    check(Layout(session) == "callables", "the scene to move rendered with " + Layout(session));
    session.cancel();
    session.wait();
    t.scene.setTransform(t.instance, prism::Constant(Translate(0.5, 0, 0)));
    t.scene.commit();
    session.prepare();
    check(Layout(session) == "kernel", "prepare() after a move left the " + Layout(session));
}

void TestTeardown(prism::Renderer const& renderer)
{
    TestScene t = Build(renderer, 0, false);
    t.scene.updateMaterial(t.material, Material(1));
    // The two surfaces together: a set no test before compiled.
    t.scene.addMaterial(Material(2));
    prism::InstanceDesc second;
    static const std::vector<float> centers{1.5f, 0, 0}, radii{0.5f};
    prism::SpheresDesc spheres;
    spheres.centers = prism::Constant(prism::BufferView::Of(centers, 3, prism::DataType::Float32));
    spheres.radii = prism::BufferView::Of(radii, 1, prism::DataType::Float32);
    second.prototype = t.scene.addSpheres(spheres);
    second.materials = {t.scene.addMaterial(Material(0))};
    t.scene.addInstance(second);
    t.scene.commit();
    Clock::time_point start;
    {
        prism::Session session = renderer.createSession(t.scene, Options(t));
        session.start();
        Finish(session, "teardown");
        check(Layout(session) == "callables", "the scene torn down rendered with " + Layout(session));
        start = Clock::now();
    }
    const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
    std::cout << "destroyed while the kernel compiled in " << seconds << " s" << std::endl;
    check(seconds < 5.0, "destroying the session waited for the kernel");

    // A kernel that does not compile (PRISM_TEST_BROKEN_SHADER): the callables stay.
    SetEnvironment("PRISM_TEST_BROKEN_SHADER", "3");
    SetEnvironment("PRISM_GPU_STRICT", "0");
    {
        prism::Session session = renderer.createSession(t.scene, Options(t));
        session.start();
        const std::vector<float> first = Finish(session, "broken kernel");
        for (int i = 0; i < 20; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            session.restart();
            check(Same(first, Finish(session, "broken kernel restart")), "a failed kernel changed the image");
        }
        check(Layout(session) == "callables", "a failed kernel took over");
    }
    SetEnvironment("PRISM_TEST_BROKEN_SHADER", "");
}

} // namespace

int main(int argc, char** argv)
{
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "raygen") SetEnvironment("PRISM_VULKAN_CALLABLES", "1");
    // No CPU preview: every sample comes from the GPU.
    SetEnvironment("PRISM_GPU_PREPARATION_PREVIEW_DELAY_MS", "600000");
    try {
        prism::Renderer renderer;
        auto const devices = renderer.devices();
        if (std::none_of(devices.begin(), devices.end(),
                         [](prism::DeviceInfo const& d) { return d.kind == prism::DeviceKind::Vulkan; })) {
            std::cout << "skipped: no Vulkan device\n";
            return 77;
        }
        if (mode == "cold") {
            TestCold(renderer);
        } else if (mode == "raygen") {
            for (auto const& [kind, light] : {std::pair(0, false), {0, true}, {3, false}, {4, true}}) {
                TestScene t = Build(renderer, kind, light);
                renderer.createSession(t.scene, Options(t)).render();
            }
        } else {
            TestSwap(renderer);
            TestSwapWhileAccumulating(renderer, 3, false);
            TestSwapWhileAccumulating(renderer, 4, true);
            TestEditsAndBatch(renderer);
            TestMoveAndPrepare(renderer);
            TestTeardown(renderer);
        }
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "Background kernel checks passed\n";
    return 0;
}
