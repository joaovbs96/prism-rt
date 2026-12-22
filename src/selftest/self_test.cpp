#include "selftest/self_test.h"

#include "selftest/report.h"
#include "selftest/system_info.h"

#include <prism/renderer.h>
#include <prism/version.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <ostream>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#ifdef __APPLE__
#include <crt_externs.h>
#else
extern char** environ;
#endif
#endif

namespace prism::selftest {

namespace {

constexpr unsigned kWidth = 128, kHeight = 96;
constexpr int kSamples = 48;
// A step that takes longer than this is taken to hang.
constexpr auto kStepLimit = std::chrono::seconds(600);
// A GPU image is compared with the CPU's of the same seed against the CPU's noise
// floor (two seeds), as normalised RMSE without the pixels that differ most.
constexpr double kPassFraction = 0.25, kPassMean = 0.01, kWarningMean = 0.02, kNrmseFloor = 0.002;
constexpr size_t kOutliers = 8;

// ── Crashes and hangs ──────────────────────────────────────────────────

// Written by the crash handler; prepared ahead, as a handler cannot allocate.
char gCrashMessage[1024] = "";

void printCrashMessage()
{
#ifdef _WIN32
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), gCrashMessage, DWORD(std::strlen(gCrashMessage)), &written, nullptr);
#else
    [[maybe_unused]] const auto written = write(2, gCrashMessage, std::strlen(gCrashMessage));
#endif
}

#ifdef _WIN32
LPTOP_LEVEL_EXCEPTION_FILTER gPreviousFilter = nullptr;
LONG WINAPI onException(EXCEPTION_POINTERS* info)
{
    printCrashMessage();
    return gPreviousFilter ? gPreviousFilter(info) : EXCEPTION_CONTINUE_SEARCH;
}
constexpr int kSignals[] = {SIGABRT};
#else
constexpr int kSignals[] = {SIGABRT, SIGSEGV, SIGBUS, SIGILL, SIGFPE};
#endif

using Handler = void (*)(int);
void onSignal(int signal)
{
    printCrashMessage();
    std::signal(signal, SIG_DFL);
    std::raise(signal);
}

// Prints gCrashMessage when the process crashes while this lives.
struct CrashMessage {
    Handler previous[std::size(kSignals)] = {};
    CrashMessage()
    {
#ifdef _WIN32
        gPreviousFilter = SetUnhandledExceptionFilter(&onException);
#endif
        for (size_t i = 0; i < std::size(kSignals); ++i) previous[i] = std::signal(kSignals[i], &onSignal);
    }
    ~CrashMessage()
    {
        for (size_t i = 0; i < std::size(kSignals); ++i)
            if (previous[i] != SIG_ERR) std::signal(kSignals[i], previous[i]);
#ifdef _WIN32
        SetUnhandledExceptionFilter(gPreviousFilter);
#endif
    }
};

// ── Images ─────────────────────────────────────────────────────────────

using Pixels = std::vector<float>;  // RGB

Pixels rgb(Image const& image)
{
    Pixels out;
    float const* p = image.floats();
    out.reserve(image.pixelCount() * 3);
    for (size_t i = 0; i < image.pixelCount(); ++i)
        for (unsigned c = 0; c < 3; ++c) out.push_back(p[i * image.channels() + c]);
    return out;
}

double meanLuminance(Pixels const& a)
{
    double sum = 0;
    for (size_t i = 0; i + 2 < a.size(); i += 3) sum += 0.2126 * a[i] + 0.7152 * a[i + 1] + 0.0722 * a[i + 2];
    return a.empty() ? 0 : sum / double(a.size() / 3);
}

bool finite(Pixels const& a)
{
    return std::all_of(a.begin(), a.end(), [](float v) { return std::isfinite(v); });
}

struct Difference {
    double nrmse = 0, mean = 0;
};

Difference difference(Pixels const& reference, Pixels const& other)
{
    std::vector<std::pair<double, size_t>> errors;
    for (size_t i = 0; i + 2 < reference.size(); i += 3) {
        double e = 0;
        for (size_t c = 0; c < 3; ++c) e += std::pow(double(reference[i + c]) - other[i + c], 2);
        errors.push_back({e, i});
    }
    std::sort(errors.begin(), errors.end());
    errors.resize(errors.size() - std::min(errors.size(), kOutliers));
    double error = 0, energy = 0;
    Pixels a, b;
    for (auto const& [e, i] : errors) {
        error += e;
        for (size_t c = 0; c < 3; ++c) {
            energy += double(reference[i + c]) * reference[i + c];
            a.push_back(reference[i + c]);
            b.push_back(other[i + c]);
        }
    }
    const double la = meanLuminance(a), lb = meanLuminance(b);
    return {std::sqrt(error / std::max(energy, 1e-20)), std::abs(lb - la) / std::max(std::abs(la), 1e-20)};
}

// ── Scenes ─────────────────────────────────────────────────────────────

Matrix4d place(double x, double y, double z, double scale = 1.0)
{
    Matrix4d m;
    m.setScale(scale);
    m[3][0] = x;
    m[3][1] = y;
    m[3][2] = z;
    return m;
}

CameraDesc camera()
{
    const Vec3d eye(0.0, 2.2, 6.0), target(0.0, 0.7, 0.0);
    const Vec3d back = (eye - target).normalized(), right = cross(Vec3d(0, 1, 0), back).normalized(),
                up = cross(back, right);
    CameraDesc desc;
    desc.cameraToWorld = Constant(Matrix4d(right[0], right[1], right[2], 0, up[0], up[1], up[2], 0,
                                           back[0], back[1], back[2], 0, eye[0], eye[1], eye[2], 1));
    desc.focalLength = 35;
    return desc;
}

MeshId addQuad(Scene& scene, float half)
{
    const std::vector<float> points{-half, 0, half, half, 0, half, half, 0, -half, -half, 0, -half};
    const std::vector<float> uvs{0, 0, 1, 0, 1, 1, 0, 1};
    const std::vector<int32_t> indices{0, 1, 2, 0, 2, 3};
    MeshDesc mesh;
    mesh.points = Constant(BufferView::Of(points, 3, DataType::Float32));
    mesh.uvs = BufferView::Of(uvs, 2, DataType::Float32);
    mesh.uvsInterpolation = Interpolation::Vertex;
    mesh.faceVertexIndices = BufferView::Of(indices, 1, DataType::Int32);
    return scene.addMesh(mesh);
}

MeshId addBall(Scene& scene, bool instanced = false)
{
    constexpr int kAround = 32, kDown = 16;
    std::vector<float> points, uvs;
    std::vector<int32_t> indices;
    for (int j = 0; j <= kDown; ++j)
        for (int i = 0; i <= kAround; ++i) {
            const float u = float(i) / kAround, v = float(j) / kDown;
            const float theta = 3.14159265f * v, phi = 6.2831853f * u;
            points.insert(points.end(), {std::sin(theta) * std::cos(phi), std::cos(theta),
                                         -std::sin(theta) * std::sin(phi)});
            uvs.insert(uvs.end(), {u, 1 - v});
        }
    for (int j = 0; j < kDown; ++j)
        for (int i = 0; i < kAround; ++i) {
            const int32_t a = j * (kAround + 1) + i, b = a + kAround + 1;
            indices.insert(indices.end(), {a, b, b + 1, a, b + 1, a + 1});
        }
    MeshDesc mesh;
    mesh.points = Constant(BufferView::Of(points, 3, DataType::Float32));
    mesh.normals = BufferView::Of(points, 3, DataType::Float32);  // a unit sphere's
    mesh.uvs = BufferView::Of(uvs, 2, DataType::Float32);
    mesh.uvsInterpolation = Interpolation::Vertex;
    mesh.faceVertexIndices = BufferView::Of(indices, 1, DataType::Int32);
    mesh.instanced = instanced;
    return scene.addMesh(mesh);
}

MaterialId addColor(Scene& scene, float r, float g, float b)
{
    MaterialDesc material;
    material.color = Color3(r, g, b);
    return scene.addMaterial(material);
}

MaterialId addStandardSurface(Scene& scene, std::string const& nodes, std::string const& inputs)
{
    MaterialDesc material;
    material.kind = MaterialDesc::Kind::MaterialXString;
    material.document = "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n" + nodes +
                        "<standard_surface name=\"surface\" type=\"surfaceshader\">" + inputs +
                        "</standard_surface>\n<surfacematerial name=\"material\" type=\"material\">"
                        "<input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"surface\"/>"
                        "</surfacematerial>\n</materialx>\n";
    material.name = "self-test";
    return scene.addMaterial(material);
}

InstanceId add(Scene& scene, PrototypeId prototype, MaterialId material, Matrix4d const& transform)
{
    InstanceDesc instance;
    instance.prototype = prototype;
    instance.materials = {material};
    instance.transform = Constant(transform);
    return scene.addInstance(instance);
}

void addLamp(Scene& scene)
{
    LightDesc light;
    light.shape = LightDesc::Shape::Sphere;
    light.radius = 0.5f;
    light.intensity = 60;
    light.transform = Constant(place(2.5, 4.0, 2.5));
    scene.addLight(light);
}

// A 64 x 32 Radiance HDR: a dim sky and ground and one bright patch.
void writeSky(std::filesystem::path const& file)
{
    std::ofstream out(file, std::ios::binary);
    out << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 32 +X 64\n";
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 64; ++x) {
            const bool sun = y >= 6 && y < 11 && x >= 20 && x < 27;
            const unsigned char sky[4] = {90, 120, 180, 128}, ground[4] = {110, 90, 70, 127},
                                bright[4] = {255, 230, 200, 132};
            out.write(reinterpret_cast<char const*>(sun ? bright : y < 16 ? sky : ground), 4);
        }
    if (!out) throw std::runtime_error("the temporary sky texture could not be written");
}

struct SceneSetup {
    InstanceId ball;
    Shutter shutter;
};

struct Case {
    std::string name;
    std::function<SceneSetup(Scene&)> build;
    // An edit made after a first render of the same session; the image after
    // it is compared.
    std::function<void(Scene&, SceneSetup const&)> edit;
};

std::vector<Case> cases(std::filesystem::path const& sky)
{
    // Floor, ball and lamp.
    auto stage = [](Scene& scene, MaterialId ballMaterial, MaterialId floorMaterial = {}) {
        SceneSetup setup;
        add(scene, addQuad(scene, 4), floorMaterial ? floorMaterial : addColor(scene, 0.5f, 0.5f, 0.5f), Matrix4d());
        setup.ball = add(scene, addBall(scene), ballMaterial, place(0, 1, 0));
        addLamp(scene);
        return setup;
    };
    auto diffuse = [stage](Scene& scene) { return stage(scene, addColor(scene, 0.7f, 0.2f, 0.1f)); };
    auto checker = [](Scene& scene) {
        std::vector<uint8_t> texels;
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x) {
                const bool dark = ((x / 16) + (y / 16)) % 2 != 0;
                texels.insert(texels.end(), {uint8_t(dark ? 30 : 220), uint8_t(dark ? 60 : 180), uint8_t(dark ? 120 : 40)});
            }
        ImageDesc image;
        image.width = image.height = 64;
        image.channels = 3;
        image.format = ImageFormat::UInt8;
        image.data = texels.data();
        image.colorSpace = "lin_rec709";
        scene.setImage("self_test_checker", image);
        return addStandardSurface(
            scene,
            "<image name=\"checker\" type=\"color3\"><input name=\"file\" type=\"filename\" "
            "value=\"self_test_checker\"/></image>\n",
            "<input name=\"base\" type=\"float\" value=\"1\"/>"
            "<input name=\"base_color\" type=\"color3\" nodename=\"checker\"/>"
            "<input name=\"specular\" type=\"float\" value=\"0\"/>");
    };

    std::vector<Case> out;
    out.push_back({"diffuse", diffuse, {}});
    out.push_back({"textured_materialx", [stage, checker](Scene& scene) {
                       const MaterialId material = checker(scene);
                       return stage(scene, material, material);
                   }, {}});
    out.push_back({"glass", [stage, checker](Scene& scene) {
                       const MaterialId glass = addStandardSurface(
                           scene, "",
                           "<input name=\"base\" type=\"float\" value=\"0\"/>"
                           "<input name=\"specular_roughness\" type=\"float\" value=\"0\"/>"
                           "<input name=\"specular_IOR\" type=\"float\" value=\"1.5\"/>"
                           "<input name=\"transmission\" type=\"float\" value=\"1\"/>");
                       return stage(scene, glass, checker(scene));
                   }, {}});
    out.push_back({"curves", [](Scene& scene) {
                       add(scene, addQuad(scene, 4), addColor(scene, 0.5f, 0.5f, 0.5f), Matrix4d());
                       std::vector<float> points, widths;
                       std::vector<int32_t> counts;
                       for (int i = 0; i < 24; ++i)
                           for (int j = 0; j < 12; ++j) {
                               const float x = -2.0f + 4.0f * i / 23, z = -1.5f + 3.0f * j / 11;
                               const float lean = 0.3f * std::sin(float(i * 7 + j * 3));
                               points.insert(points.end(), {x, 0, z, x + lean, 0.7f, z, x + 2 * lean, 1.3f, z + lean});
                               widths.insert(widths.end(), {0.08f, 0.06f, 0.03f});
                               counts.push_back(3);
                           }
                       CurvesDesc curves;
                       curves.type = CurvesDesc::Type::Linear;
                       curves.curveVertexCounts = BufferView::Of(counts, 1, DataType::Int32);
                       curves.points = Constant(BufferView::Of(points, 3, DataType::Float32));
                       curves.widths = BufferView::Of(widths, 1, DataType::Float32);
                       add(scene, scene.addCurves(curves), addColor(scene, 0.6f, 0.4f, 0.15f), Matrix4d());
                       addLamp(scene);
                       return SceneSetup{};
                   }, {}});
    out.push_back({"instances", [](Scene& scene) {
                       add(scene, addQuad(scene, 4), addColor(scene, 0.5f, 0.5f, 0.5f), Matrix4d());
                       const MeshId ball = addBall(scene, true);
                       const MaterialId colors[] = {addColor(scene, 0.7f, 0.2f, 0.1f), addColor(scene, 0.1f, 0.5f, 0.2f),
                                                    addColor(scene, 0.15f, 0.25f, 0.7f)};
                       for (int i = 0; i < 20; ++i)
                           for (int j = 0; j < 20; ++j)
                               add(scene, ball, colors[(i + j) % 3],
                                   place(-2.4 + 0.25 * i, 0.12 + 0.05 * ((i * j) % 7), -2.4 + 0.25 * j, 0.1));
                       addLamp(scene);
                       return SceneSetup{};
                   }, {}});
    out.push_back({"motion_blur", [diffuse](Scene& scene) {
                       SceneSetup setup = diffuse(scene);
                       scene.setTransform(setup.ball, Sampled<Matrix4d>{{-0.5, place(-1, 1, 0)}, {0.5, place(1, 1, 0)}});
                       setup.shutter = {-0.5, 0.5};
                       return setup;
                   }, {}});
    out.push_back({"dome", [sky](Scene& scene) {
                       add(scene, addQuad(scene, 4), addColor(scene, 0.5f, 0.5f, 0.5f), Matrix4d());
                       SceneSetup setup;
                       setup.ball = add(scene, addBall(scene), addColor(scene, 0.8f, 0.8f, 0.8f), place(0, 1, 0));
                       EnvironmentDesc dome;
                       const auto path = sky.u8string();
                       dome.texture = std::string(path.begin(), path.end());
                       scene.addEnvironment(dome);
                       return setup;
                   }, {}});
    out.push_back({"edit", diffuse, [](Scene& scene, SceneSetup const& setup) {
                       scene.setTransform(setup.ball, Constant(place(1.2, 1.4, 0.5)));
                   }});
    return out;
}

// ── The run ────────────────────────────────────────────────────────────

// The renderer's warnings and errors of the running step. Shared with the log
// sink: a device that is destroyed on its own thread may log after the run.
struct Log {
    std::mutex mutex;
    std::vector<std::string> lines;
    bool error = false;

    void add(LogLevel level, std::string_view category, std::string_view message)
    {
        if (level < LogLevel::Warning) return;
        std::lock_guard lock(mutex);
        error = error || level == LogLevel::Error;
        if (lines.size() < 20) lines.push_back(std::string(category) + ": " + std::string(message.substr(0, 2000)));
    }
    void clear()
    {
        std::lock_guard lock(mutex);
        lines.clear();
        error = false;
    }
};

struct Run {
    std::ostream& out;
    std::filesystem::path file;
    Redactor redact = Redactor::ForThisMachine();
    Report report;
    std::mutex mutex;  // the report and the watchdog's state
    std::shared_ptr<Log> log = std::make_shared<Log>();
    bool writeFailed = false;

    std::condition_variable wake;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
    bool finished = false;

    // Caller holds the mutex.
    void save() { writeFailed = !Write(file, Format(report, redact)); }

    // Writes the step as running first, so that a crash or a hang leaves what was
    // done. An exception fails the step only.
    Status step(std::string name, std::string device, std::function<void(TestResult&)> const& body,
                std::string* error = nullptr, ErrorCode* code = nullptr)
    {
        const size_t index = report.tests.size();
        TestResult result;
        result.name = std::move(name);
        result.device = std::move(device);
        const auto start = std::chrono::steady_clock::now();
        log->clear();
        {
            std::lock_guard lock(mutex);
            report.tests.push_back(result);
            save();
            const auto path = file.u8string();
            std::snprintf(gCrashMessage, sizeof gCrashMessage,
                          "\nPrismRT self-test: the process crashed during \"%s %s\".\nThe report holds what was done "
                          "until then; please attach it to a GitHub issue:\n%s\n",
                          result.device.c_str(), result.name.c_str(), reinterpret_cast<char const*>(path.c_str()));
            deadline = start + kStepLimit;
        }
        wake.notify_all();
        out << "  " << result.device << ' ' << result.name << " ... " << std::flush;
        result.status = Status::Passed;
        try {
            body(result);
        } catch (Error const& e) {
            result.status = Status::Failed;
            result.message = e.what();
            if (code) *code = e.code();
        } catch (std::exception const& e) {
            result.status = Status::Failed;
            result.message = e.what();
        } catch (...) {
            result.status = Status::Failed;
            result.message = "an unknown exception";
        }
        result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (error && result.status == Status::Failed) *error = result.message;
        {
            std::lock_guard logged(log->mutex);
            result.log = log->lines;
        }
        {
            std::lock_guard lock(mutex);
            report.tests[index] = result;
            deadline = std::chrono::steady_clock::time_point::max();
            save();
        }
        out << StatusName(result.status) << '\n' << std::flush;
        if (result.status == Status::Failed) out << "    " << redact(result.message) << '\n';
        return result.status;
    }

    // Ends the process when a step does not come back: a hung GPU driver
    // cannot be interrupted.
    void watch()
    {
        std::unique_lock lock(mutex);
        while (!finished) {
            if (deadline == std::chrono::steady_clock::time_point::max()) wake.wait(lock);
            else if (wake.wait_until(lock, deadline) == std::cv_status::timeout &&
                     std::chrono::steady_clock::now() >= deadline) {
                report.tests.back().status = Status::Failed;
                report.tests.back().message = "no result within the time limit: the process was ended";
                save();
                out << "hung\nThe step did not come back; the process ends. Please attach the report to a GitHub issue."
                    << std::endl;
                std::_Exit(1);
            }
        }
    }
};

struct View {
    Scene scene;
    SceneSetup setup;
};

View build(Renderer const& renderer, Case const& test)
{
    SceneOptions options = SceneOptions::BuiltIn();
    options.defaultDome = false;
    Scene scene = renderer.createScene(options);
    SceneSetup setup = test.build(scene);
    scene.commit();
    for (auto const& diagnostic : scene.diagnostics())
        if (diagnostic.level == DiagnosticLevel::Error) throw std::runtime_error(diagnostic.message);
    return {scene, setup};
}

SessionOptions sessionOptions(DevicePreference device, uint32_t seed, Shutter shutter)
{
    SessionOptions options = SessionOptions::BuiltIn();
    options.device = device;
    options.width = kWidth;
    options.height = kHeight;
    options.cameraDesc = camera();
    options.settings = RenderSettings::BuiltIn();
    options.settings.samples = kSamples;
    options.settings.adaptiveThreshold = 0;
    options.settings.maxDepth = 6;
    options.settings.seed = seed;
    options.settings.shutter = shutter;
    return options;
}

// Renders the test (with its edit) on the device; throws when a GPU device
// left the work to the CPU.
Pixels renderCase(Renderer const& renderer, Case const& test, DevicePreference device, uint32_t seed)
{
    View view = build(renderer, test);
    Session session = renderer.createSession(view.scene, sessionOptions(device, seed, view.setup.shutter));
    auto render = [&] {
        Pixels pixels = rgb(session.render().aov(Aov::Color));
        if (const std::string note = session.deviceNote(); !note.empty()) throw std::runtime_error(note);
        if (!finite(pixels)) throw std::runtime_error("the image has non-finite pixels");
        return pixels;
    };
    Pixels pixels = render();
    if (test.edit) {
        test.edit(view.scene, view.setup);
        view.scene.commit();
        const Pixels before = std::move(pixels);
        pixels = render();
        if (difference(before, pixels).nrmse < 0.01) throw std::runtime_error("the edit did not change the image");
    }
    if (meanLuminance(pixels) < 1e-4) throw std::runtime_error("the image is black");
    return pixels;
}

bool deviceGone(std::string const& message, ErrorCode code)
{
    return code == ErrorCode::DeviceLost || message.find("device lost") != std::string::npos ||
           message.find("timed out") != std::string::npos;
}

void denoise(Renderer const& renderer, Case const& test, DevicePreference device, TestResult& result)
{
    if (!renderer.capabilities().denoising) {
        result.status = Status::Skipped;
        result.message = renderer.capabilities().denoisingNote;
        return;
    }
    View view = build(renderer, test);
    SessionOptions options = sessionOptions(device, 0, {});
    options.settings.samples = 8;
    options.denoise = DenoiseSettings{};
    options.aovs = {Aov::Color, Aov::Denoised};
    Session session = renderer.createSession(view.scene, options);
    const RenderResult image = session.render();
    if (const std::string note = session.deviceNote(); !note.empty()) throw std::runtime_error(note);
    const Pixels noisy = rgb(image.aov(Aov::Color)), denoised = rgb(image.aov(Aov::Denoised));
    if (!finite(denoised)) throw std::runtime_error("the denoised image has non-finite pixels");
    const Difference d = difference(noisy, denoised);
    result.numbers = {{"mean_difference", d.mean}};
    result.message = image.denoiser;
    if (d.mean > 0.1) throw std::runtime_error("the denoised image's mean differs from the render's");
}

void compare(Pixels const& reference, Pixels const& other, Pixels const& image, TestResult& result)
{
    const Difference floor = difference(reference, other), d = difference(reference, image);
    result.numbers = {{"nrmse", d.nrmse}, {"noise_floor_nrmse", floor.nrmse}, {"mean_difference", d.mean}};
    if (d.nrmse <= std::max(kPassFraction * floor.nrmse, kNrmseFloor) && d.mean <= kPassMean) return;
    if (d.nrmse <= std::max(floor.nrmse, kNrmseFloor) && d.mean <= kWarningMean) {
        result.status = Status::Warning;
        result.message = "differs from the CPU image by more than usual, within its noise";
        return;
    }
    result.status = Status::Failed;
    result.message = "differs from the CPU image by more than its noise";
}

std::string environmentNames()
{
#ifdef _WIN32
    char** variables = _environ;
#elif defined(__APPLE__)
    char** variables = *_NSGetEnviron();
#else
    char** variables = environ;
#endif
    std::vector<std::string> names;
    for (char** v = variables; v && *v; ++v) {
        const std::string entry = *v, name = entry.substr(0, entry.find('='));
        if (name.rfind("PRISM_", 0) == 0 || name == "OCIO" || name.rfind("VK_", 0) == 0) names.push_back(name);
    }
    std::sort(names.begin(), names.end());
    std::string out;
    for (auto const& name : names) out += (out.empty() ? "" : " ") + name;
    return out.empty() ? "none" : out;
}

Section prismSection()
{
    const BuildDescription info = BuildInfo();
    Section section{"PrismRT",
                    {{"version", info.version},
                     {"commit", info.gitHash + (info.gitDirty ? " (modified)" : "")},
                     {"build", info.buildType + ", " + info.compiler + ", " + info.platform + " " + info.architecture}}};
    std::string devices;
    for (auto const& device : info.devices) devices += (devices.empty() ? "" : ", ") + device;
    section.entries.push_back({"devices in this build", devices});
    section.entries.push_back({"dependencies", DependencyLine()});
    section.entries.push_back({"environment variables set (names)", environmentNames()});
    return section;
}

bool compiledIn(char const* device)
{
    const auto devices = BuildInfo().devices;
    return std::find(devices.begin(), devices.end(), device) != devices.end();
}

void runTests(Run& run, std::filesystem::path const& sky)
{
    RendererOptions options = RendererOptions::FromEnvironment();
    options.log = [log = run.log](LogLevel level, std::string_view category, std::string_view message) {
        log->add(level, category, message);
    };
    options.logLevel = LogLevel::Warning;

    std::unique_ptr<Renderer> renderer;
    if (run.step("start", "cpu", [&](TestResult&) {
            if (std::string problem = CheckInstallPathLength(); !problem.empty()) throw std::runtime_error(problem);
            renderer = std::make_unique<Renderer>(options);
        }) == Status::Failed)
        return;

    // The GPUs as the driver describes them, before PrismRT creates a device.
    run.step("describe GPUs", "vulkan", [&](TestResult&) {
        auto sections = VulkanSections(options.devices.disableVulkan);
        std::lock_guard lock(run.mutex);
        for (auto& section : sections) run.report.sections.push_back(std::move(section));
    });

    const auto tests = cases(sky);
    std::map<std::string, std::pair<Pixels, Pixels>> cpu;  // seed 0, seed 1
    for (auto const& test : tests)
        run.step(test.name, "cpu", [&](TestResult& result) {
            Pixels first = renderCase(*renderer, test, DevicePreference::Cpu, 0);
            Pixels second = renderCase(*renderer, test, DevicePreference::Cpu, 1);
            result.numbers = {{"mean", meanLuminance(first)}, {"noise_floor_nrmse", difference(first, second).nrmse}};
            cpu[test.name] = {std::move(first), std::move(second)};
        });
    run.step("denoise", "cpu", [&](TestResult& result) {
        denoise(*renderer, tests.front(), DevicePreference::Cpu, result);
    });

    struct Gpu {
        char const* name;
        DevicePreference preference;
        bool disabled;
    };
    for (Gpu const gpu : {Gpu{"vulkan", DevicePreference::Vulkan, options.devices.disableVulkan},
                          Gpu{"metal", DevicePreference::Metal, options.devices.disableMetal}}) {
        if (!compiledIn(gpu.name)) continue;
        std::string gone;  // why the rest of this device's tests do not run
        ErrorCode code = ErrorCode::Internal;
        std::string error;
        run.step("device", gpu.name, [&](TestResult& result) {
            if (gpu.disabled) {
                result.status = Status::Skipped;
                result.message = "disabled by the environment";
                gone = result.message;
                return;
            }
            View view = build(*renderer, tests.front());
            try {
                Session session = renderer->createSession(view.scene, sessionOptions(gpu.preference, 0, {}));
                const DeviceInfo info = session.device();
                result.message = info.name + (info.hardwareRayTracing ? " (hardware ray tracing)" : "");
            } catch (Error const& e) {
                // A machine without a GPU that can run the device is a result,
                // not a failure; a device that exists and cannot be created is.
                const std::string message = e.what();
                const bool absent = message.find("no Vulkan") != std::string::npos ||
                                    message.find("no Metal device") != std::string::npos;
                result.status = absent ? Status::Skipped : Status::Failed;
                result.message = message;
                gone = "no usable device";
            }
        });
        if (!gone.empty()) continue;
        std::vector<Case const*> todo;
        for (auto const& test : tests) todo.push_back(&test);
        todo.push_back(nullptr);  // the denoiser
        for (Case const* test : todo) {
            const std::string name = test ? test->name : "denoise";
            code = ErrorCode::Internal;
            error.clear();
            run.step(name, gpu.name, [&](TestResult& result) {
                if (!gone.empty()) {
                    result.status = Status::Skipped;
                    result.message = gone;
                    return;
                }
                if (!test) {
                    denoise(*renderer, tests.front(), gpu.preference, result);
                } else {
                    const auto reference = cpu.find(test->name);
                    if (reference == cpu.end()) {
                        result.status = Status::Skipped;
                        result.message = "no CPU image to compare with";
                        return;
                    }
                    const Pixels image = renderCase(*renderer, *test, gpu.preference, 0);
                    compare(reference->second.first, reference->second.second, image, result);
                }
                bool logged;
                {
                    std::lock_guard lock(run.log->mutex);
                    logged = run.log->error;
                }
                if (logged && result.status != Status::Failed) {
                    result.status = Status::Failed;
                    result.message = "the renderer reported an error (see the log)";
                }
            }, &error, &code);
            // A lost or hung device takes no more work.
            if (gone.empty() && deviceGone(error, code))
                gone = "the GPU device was lost or hung in an earlier test; restart before using it again";
        }
    }
}

struct TemporaryFolder {
    std::filesystem::path path;
    TemporaryFolder()
    {
        std::error_code error;
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path(error) / ("prismrt-self-test-" + std::to_string(stamp));
        std::filesystem::create_directories(path, error);
    }
    ~TemporaryFolder()
    {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

} // namespace

Result RunSelfTest(std::filesystem::path const& report, std::ostream& out)
{
    Run run{out};
    run.report.sections = {prismSection(), SystemSection()};
    std::error_code error;
    run.file = std::filesystem::absolute(report.empty() ? std::filesystem::path(kDefaultReportName) : report, error);
    if (!Write(run.file, Format(run.report, run.redact))) {
        if (!report.empty()) {
            out << "PrismRT self-test: cannot write " << report.string() << '\n';
            return {2, run.file};
        }
        run.file = std::filesystem::temp_directory_path(error) / kDefaultReportName;
        if (!Write(run.file, Format(run.report, run.redact))) {
            out << "PrismRT self-test: cannot write a report in this folder or the temporary one\n";
            return {2, run.file};
        }
    }

    const auto path = run.file.u8string();
    const std::string shown(path.begin(), path.end());
    out << "PrismRT self-test. It takes a few minutes at most and sends nothing anywhere.\nReport: " << shown << "\n\n";
    {
        CrashMessage crash;
        std::thread watchdog([&run] { run.watch(); });
        try {
            const TemporaryFolder folder;
            const std::filesystem::path sky = folder.path / "sky.hdr";
            writeSky(sky);
            runTests(run, sky);
        } catch (std::exception const& e) {
            std::lock_guard lock(run.mutex);
            run.report.tests.push_back({"self-test", "cpu", Status::Failed, 0, {}, e.what(), {}});
        }
        {
            std::lock_guard lock(run.mutex);
            run.finished = true;
        }
        run.wake.notify_all();
        watchdog.join();
    }
    run.report.complete = true;
    run.save();

    const std::string verdict = Verdict(run.report);
    out << "\nResult: " << verdict << "\nThe report is in " << shown
        << "\nIt holds the PrismRT version, the operating system, the CPU, the memory size, the GPUs with their "
           "drivers and limits,\nand each test's result, numbers and error messages. User and host names and folder "
           "paths are removed; read it before you share it.\nNothing has been sent. To share it, open "
           "https://github.com/joaovbs96/prism-rt/issues/new?template=bug_report.yml\nand drag the file into the "
           "\"Self-test report\" field. Results from AMD and Intel GPUs are welcome, also when everything passes.\n"
        << std::flush;
    if (run.writeFailed) return {2, run.file};
    return {verdict == "passed" ? 0 : 1, run.file};
}

} // namespace prism::selftest
