#include "selftest/self_test.h"

#include "device/cpu/cpu_device.h"
#include "device/denoiser.h"
#include "material/material_environment.h"
#include "selftest/report.h"
#include "selftest/system_info.h"
#include "session/progressive_target.h"

#include <prism/renderer.h>
#include <prism/version.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <functional>
#include <iostream>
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
// After this no further step starts.
constexpr auto kRunLimit = std::chrono::minutes(30);
// A GPU image is compared with the CPU's of the same seed against the CPU's noise
// floor (two seeds), as normalised RMSE without the pixels that differ most.
constexpr double kPassFraction = 0.25, kPassMean = 0.01, kWarningMean = 0.02, kNrmseFloor = 0.002;
// A noisy scene's floor would let a wrong region pass.
constexpr double kPassLimit = 0.03;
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

// Whether a message says that the GPU was lost or hung (as the GPU devices word it).
bool deviceGone(std::string_view message)
{
    for (char const* said : {"device lost", "device was lost", "did not finish a submission"})
        if (message.find(said) != std::string_view::npos) return true;
    return false;
}

// The renderer's warnings and errors of the running step. Shared with the log
// sink: a device that is destroyed on its own thread may log after the run.
struct Log {
    std::mutex mutex;
    std::vector<std::string> lines;
    bool error = false;
    bool gone = false;  // a GPU was lost or hung; stays set

    void add(LogLevel level, std::string_view category, std::string_view message)
    {
        if (level < LogLevel::Warning) return;
        std::lock_guard lock(mutex);
        error = error || level == LogLevel::Error;
        keep(std::string(category) + ": " + std::string(message));
    }
    // A line of standard output or error, where most device messages go.
    void addPrinted(std::string_view line)
    {
        if (line.empty()) return;
        std::lock_guard lock(mutex);
        keep(std::string(line));
    }
    void clear()
    {
        std::lock_guard lock(mutex);
        lines.clear();
        error = false;
    }

private:
    void keep(std::string const& line)
    {
        gone = gone || deviceGone(line);
        if (lines.size() < 30) lines.push_back(line.substr(0, 2000));
    }
};

// Takes what a stream (std::cout, std::cerr) prints into the log while installed: the list of
// tests stays readable, and the report has the messages. The buffer is never freed, as another
// thread may still be writing through it.
class StreamCapture : public std::streambuf {
public:
    StreamCapture(std::ostream& stream, std::shared_ptr<Log> log)
        : m_stream(stream), m_log(std::move(log)), m_target(stream.rdbuf()) {}
    void install() { m_stream.rdbuf(this); }
    void remove()
    {
        m_stream.rdbuf(m_target);
        std::lock_guard lock(m_mutex);
        if (m_log) m_log->addPrinted(m_line);
        m_log.reset();
    }

protected:
    int overflow(int c) override
    {
        if (c == traits_type::eof()) return traits_type::not_eof(c);
        std::lock_guard lock(m_mutex);
        take(char(c));
        return c;
    }
    std::streamsize xsputn(char const* text, std::streamsize size) override
    {
        std::lock_guard lock(m_mutex);
        for (std::streamsize i = 0; i < size; ++i) take(text[i]);
        return size;
    }

private:
    void take(char c)
    {
        if (c != '\n') {
            if (m_line.size() < 2000) m_line += c;
            return;
        }
        if (m_log) m_log->addPrinted(m_line);
        m_line.clear();
    }
    std::mutex m_mutex;
    std::ostream& m_stream;
    std::shared_ptr<Log> m_log;
    std::streambuf* m_target;
    std::string m_line;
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
    std::chrono::steady_clock::time_point const started = std::chrono::steady_clock::now();

    std::chrono::steady_clock::time_point stepStarted;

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
        // Test hook: "<step>,<delay s>,<limit s>" delays one step and gives it that time limit.
        std::chrono::seconds limit = kStepLimit, delay{0};
        if (char const* hook = std::getenv("PRISM_TEST_SELF_TEST_SLOW_STEP")) {
            const std::string text = hook;
            const size_t first = text.find(','), second = text.find(',', first + 1);
            if (second != std::string::npos && text.compare(0, first, result.name) == 0) {
                delay = std::chrono::seconds(std::atoi(text.c_str() + first + 1));
                limit = std::chrono::seconds(std::atoi(text.c_str() + second + 1));
            }
        }
        {
            std::lock_guard lock(mutex);
            report.tests.push_back(result);
            save();
            const auto path = file.u8string();
            std::snprintf(gCrashMessage, sizeof gCrashMessage,
                          "\nPrismRT self-test: the process crashed during \"%s %s\".\nThe report holds what was done "
                          "until then; please attach it to a GitHub issue:\n%s\n",
                          result.device.c_str(), result.name.c_str(), reinterpret_cast<char const*>(path.c_str()));
            stepStarted = start;
            deadline = start + limit;
        }
        wake.notify_all();
        out << "  " << result.device << ' ' << result.name << " ... " << std::flush;
        result.status = Status::Passed;
        if (start - started > kRunLimit) {
            result.status = Status::Skipped;
            result.message = "the run's time limit was reached";
            std::lock_guard lock(mutex);
            report.timedOut = true;
        } else try {
            std::this_thread::sleep_for(delay);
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
                // The status stays "did not finish", as after a crash.
                report.tests.back().message = "no result within the time limit: the process was ended";
                report.tests.back().seconds =
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - stepStarted).count();
                {
                    std::lock_guard logged(log->mutex);
                    report.tests.back().log = log->lines;
                }
                save();
                out << "hung\nThe step did not come back; the process ends. Please attach the report to a GitHub issue."
                    << std::endl;
#ifdef _WIN32
                // ExitProcess can wait for the stuck threads.
                TerminateProcess(GetCurrentProcess(), 1);
#endif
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

void compare(Pixels const& reference, double floor, Pixels const& image, TestResult& result)
{
    const Difference d = difference(reference, image);
    result.numbers = {{"nrmse", d.nrmse}, {"noise_floor_nrmse", floor}, {"mean_difference", d.mean}};
    if (d.nrmse <= std::max(std::min(kPassFraction * floor, kPassLimit), kNrmseFloor) && d.mean <= kPassMean) return;
    if (d.nrmse <= std::max(floor, kNrmseFloor) && d.mean <= kWarningMean) {
        result.status = Status::Warning;
        result.message = "differs from the CPU image by more than usual, within its noise";
        return;
    }
    result.status = Status::Failed;
    result.message = "differs from the CPU image by more than its noise";
}

// The CPU run fills `reference` with its denoised image; a GPU run is compared
// with it, against `floor` (the scene's noise floor).
void denoise(Renderer const& renderer, Case const& test, DevicePreference device, Log& log, Pixels& reference,
             double floor, TestResult& result)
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
    if (d.mean > 0.1) throw std::runtime_error("the denoised image's mean differs from the render's");
    result.message = image.denoiser;
    if (device == DevicePreference::Cpu) {
        result.numbers = {{"mean_difference", d.mean}};
        reference = denoised;
        return;
    }
    if (!reference.empty()) {
        compare(reference, floor, denoised, result);
        result.message = image.denoiser + (result.status == Status::Passed ? "" : "; " + result.message);
        if (result.status == Status::Failed) return;
    }
    if (!device::HasGpuDenoiser(session.device().kind)) {
        result.message += "; this build denoises on the CPU";
        return;
    }
    // A GPU denoiser that fails hands the image to the CPU's, whose name says so.
    if (image.denoiser.find("CPU") == std::string::npos) return;
    result.status = Status::Warning;
    result.message = "the denoiser ran on the CPU, not on the GPU";
    std::lock_guard lock(log.mutex);
    // The last line about it says why; earlier ones announce the device.
    const auto why = std::find_if(log.lines.rbegin(), log.lines.rend(),
                                  [](std::string const& line) { return line.find("denois") != std::string::npos; });
    if (why != log.lines.rend()) result.message += ": " + *why;
}

// The filter of a filtered preview on the device, compared with the CPU's: `image` over two surfaces and an
// empty part. An application's camera moves use it, no render does.
void filterPreview(DevicePreference preference, DeviceOptions const& options, Pixels const& image,
                   TestResult& result)
{
    std::string note;
    const auto gpu = device::CreateDevice(preference, options, &note);
    if (!gpu || gpu->Info().kind == DeviceKind::Cpu) throw std::runtime_error(note);
    std::vector<float> cpu;
    std::vector<session::PreviewGuidePixel> guides(size_t(kWidth) * kHeight);
    for (size_t i = 0; i < guides.size(); ++i) {
        cpu.insert(cpu.end(), {image[i * 3], image[i * 3 + 1], image[i * 3 + 2], 1.0f});
        const size_t x = i % kWidth, y = i / kWidth;
        if (y < kHeight / 4) continue;
        guides[i].normal[x < kWidth / 2 ? 1 : 2] = 1.0f;
        guides[i].distance = 4.0f + 0.01f * float(y);
    }
    std::vector<float> filtered = cpu;
    session::PreviewFilterScratch scratch;
    session::FilterPreviewOnHost(cpu.data(), guides.data(), kWidth, kHeight, scratch);
    device::PreviewFilterRequest request;
    request.colour = filtered.data();
    request.guides = guides.data();
    request.width = kWidth;
    request.height = kHeight;
    request.passes = session::kPreviewFilterPasses;
    if (!gpu->FilterPreview(request)) {
        result.status = Status::Warning;
        result.message = "the preview's filter ran on the CPU, not on the GPU";
        return;
    }
    double largest = 0;
    for (size_t i = 0; i < cpu.size(); ++i)
        largest = std::max(largest, double(std::abs(filtered[i] - cpu[i])) / std::max(std::abs(cpu[i]), 1e-3f));
    result.numbers = {{"largest_difference", largest}};
    if (!finite(filtered) || largest > 1e-3) throw std::runtime_error("the filtered preview differs from the CPU's");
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

// Whether the renderer can write its caches, tried in the nearest folder that exists.
std::string cacheFolder(std::filesystem::path root)
{
    std::error_code error;
    while (!std::filesystem::exists(root, error) && root.has_relative_path()) root = root.parent_path();
    if (!std::filesystem::is_directory(root, error)) return "not writable (not a folder)";
    const std::filesystem::path probe =
        root / ("prismrt-probe-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    bool written = false;
    {
        std::ofstream stream(probe, std::ios::binary);
        stream << "probe";
        stream.flush();
        written = bool(stream);
    }
    std::filesystem::remove(probe, error);
    const auto space = std::filesystem::space(root, error);
    return std::string(written ? "writable" : "not writable") +
           (error ? std::string() : ", " + std::to_string(space.available >> 20) + " MiB free");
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
    // A temporary cache folder, so that a cached shader cannot hide a broken compiler.
    options.cacheEnabled = false;
    // The launchers of the packages keep PRISM_DEVICE and clear PRISM_DISABLE_*.
    std::string requested = std::getenv("PRISM_DEVICE") ? std::getenv("PRISM_DEVICE") : "";
    for (char& c : requested) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (requested == "cpu") options.devices.disableVulkan = options.devices.disableMetal = true;
    // The GPU devices take one shutter instant per pass; the CPU reference must too.
    const device::MotionTimePerPass motionTime;

    std::unique_ptr<Renderer> renderer;
    if (run.step("start", "cpu", [&](TestResult&) {
            if (std::string problem = CheckInstallPathLength(); !problem.empty()) throw std::runtime_error(problem);
            renderer = std::make_unique<Renderer>(options);
        }) == Status::Failed)
        return;

    run.step("libraries", "cpu", [&](TestResult&) {
        const MdlSdkDescription sdk = MdlSdk();
        const std::string cache = cacheFolder(RendererOptions::FromEnvironment().CacheRoot());
        std::lock_guard lock(run.mutex);
        auto& entries = run.report.sections.front().entries;
        entries.push_back({"mdl sdk", !sdk.found          ? "not loaded (" + sdk.error + ")"
                                      : sdk.version.empty() ? "unknown version"
                                                            : sdk.version});
        for (auto const& warning : sdk.warnings) entries.push_back({"mdl sdk warning", warning});
        entries.push_back({"cache folder", cache});
    });
    run.step("materials", "cpu", [&](TestResult&) {
        const std::string problem = materials::MaterialEnvironmentProblem(options.materials.materialxLibraries,
                                                                          options.materials.materialxMdlPath);
        if (!problem.empty()) throw std::runtime_error("materials cannot be compiled: " + problem);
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
    Pixels denoised;  // the CPU's
    run.step("denoise", "cpu", [&](TestResult& result) {
        denoise(*renderer, tests.front(), DevicePreference::Cpu, *run.log, denoised, 0, result);
    });

    constexpr char const* kGone = "the GPU was lost or hung in an earlier test; restart before using it again";
    struct Gpu {
        char const* name;
        DevicePreference preference;
        DeviceKind kind;
        bool disabled;
    };
    std::string gone;                    // set once a GPU is lost or hung: no more GPU work
    std::vector<std::string> untested;  // why a device did not render
    bool compiled = false;
    for (Gpu const gpu :
         {Gpu{"vulkan", DevicePreference::Vulkan, DeviceKind::Vulkan, options.devices.disableVulkan},
          Gpu{"metal", DevicePreference::Metal, DeviceKind::Metal, options.devices.disableMetal}}) {
        if (!compiledIn(gpu.name)) continue;
        compiled = true;
        if (!gone.empty()) {
            run.step("device", gpu.name, [&](TestResult& result) {
                result.status = Status::Skipped;
                result.message = gone;
            });
            continue;
        }
        // The graphics cards as the system describes them, before PrismRT creates a device.
        GpuList list;
        bool listed = false;
        run.step("list GPUs", gpu.name, [&](TestResult&) {
#ifdef PRISM_HAS_METAL
            list = gpu.kind == DeviceKind::Metal ? MetalDevices(gpu.disabled) : VulkanDevices(gpu.disabled);
#else
            list = VulkanDevices(gpu.disabled);
#endif
            std::lock_guard lock(run.mutex);
            for (auto const& section : list.sections) run.report.sections.push_back(section);
            listed = true;
        });
        std::string why;  // why this device's tests do not run
        run.step("device", gpu.name, [&](TestResult& result) {
            if (gpu.disabled) {
                result.status = Status::Skipped;
                result.message = why = "disabled by the environment";
                return;
            }
            // The list decides: without a card that has what the device needs,
            // that is the machine; with one, the device has to work.
            if (list.broken) {
                result.status = Status::Failed;
                result.message = why = list.why;
                return;
            }
            if (listed && !list.usable) {
#ifdef __APPLE__
                const bool warn = list.cards > 0 && gpu.kind == DeviceKind::Metal;
#else
                const bool warn = list.cards > 0;
#endif
                result.status = warn ? Status::Warning : Status::Skipped;
                result.message = why = list.why;
                return;
            }
            why = "the device could not be created";
            View view = build(*renderer, tests.front());
            Session session = renderer->createSession(view.scene, sessionOptions(gpu.preference, 0, {}));
            const DeviceInfo info = session.device();
            if (const std::string note = session.deviceNote(); !note.empty()) throw std::runtime_error(note);
            if (info.kind != gpu.kind) throw std::runtime_error("another device was created: " + info.name);
            result.message = info.name + (info.hardwareRayTracing ? " (hardware ray tracing)" : "");
            why.clear();
        });
        {
            std::lock_guard lock(run.log->mutex);
            if (run.log->gone) gone = why = kGone;
        }
        if (!why.empty()) {
            untested.push_back(std::string(gpu.name) + ": " + why);
            continue;
        }
        std::vector<Case const*> todo;
        for (auto const& test : tests) todo.push_back(&test);
        todo.push_back(nullptr);  // the denoiser
        static const Case kPreview{"preview_filter", {}, {}};
        todo.push_back(&kPreview);
        for (Case const* test : todo) {
            const std::string name = test ? test->name : "denoise";
            ErrorCode code = ErrorCode::Internal;
            std::string error;
            run.step(name, gpu.name, [&](TestResult& result) {
                if (!gone.empty()) {
                    result.status = Status::Skipped;
                    result.message = gone;
                    return;
                }
                const auto reference = cpu.find(test && test != &kPreview ? test->name : tests.front().name);
                if (reference == cpu.end()) {
                    result.status = Status::Skipped;
                    result.message = "no CPU image to compare with";
                    return;
                }
                {
                    std::lock_guard lock(run.mutex);
                    run.report.gpuTested = true;
                }
                if (!test) {
                    const auto& [first, second] = reference->second;
                    denoise(*renderer, tests.front(), gpu.preference, *run.log, denoised,
                            difference(first, second).nrmse, result);
                } else if (test == &kPreview) {
                    filterPreview(gpu.preference, options.devices, reference->second.first, result);
                } else {
                    const Pixels image = renderCase(*renderer, *test, gpu.preference, 0);
                    const auto& [first, second] = reference->second;
                    compare(first, difference(first, second).nrmse, image, result);
                }
                std::lock_guard lock(run.log->mutex);
                if (run.log->gone) {
                    result.status = Status::Failed;
                    result.message = "the GPU device was lost or hung (see the log)";
                } else if (run.log->error && result.status != Status::Failed) {
                    result.status = Status::Failed;
                    result.message = "the renderer reported an error (see the log)";
                }
            }, &error, &code);
            // A lost or hung device takes no more work.
            std::lock_guard lock(run.log->mutex);
            if (gone.empty() && (run.log->gone || code == ErrorCode::DeviceLost || deviceGone(error))) gone = kGone;
        }
    }
    std::lock_guard lock(run.mutex);
    if (run.report.gpuTested) return;
    if (!compiled) untested.push_back("this build has no GPU device");
    for (auto const& reason : untested) run.report.noGpu += (run.report.noGpu.empty() ? "" : "; ") + reason;
}

// Dated, so that a second run keeps the first report.
std::string DefaultReportName()
{
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char name[64];
    std::strftime(name, sizeof name, "prismrt-self-test-%Y%m%d-%H%M%S.txt", &local);
    return name;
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

Result RunSelfTest(std::filesystem::path const& report, std::ostream& shownOn)
{
    // On the stream's own buffer: it may be the captured std::cout.
    std::ostream out(shownOn.rdbuf());
    Run run{out};
    run.report.sections = {prismSection(), SystemSection()};
    std::error_code error;
    const std::filesystem::path named = report.empty() ? std::filesystem::path(DefaultReportName()) : report;
    run.file = std::filesystem::absolute(named, error);
    if (!MayReplace(run.file)) {
        const auto file = run.file.u8string();
        out << "PrismRT self-test: " << std::string(file.begin(), file.end())
            << " exists and is not a self-test report; it is left as it is\n";
        return {1, run.file};
    }
    if (!Write(run.file, Format(run.report, run.redact))) {
        if (report.empty()) run.file = std::filesystem::temp_directory_path(error) / named;
        if (!report.empty() || !Write(run.file, Format(run.report, run.redact))) {
            out << "PrismRT self-test: cannot write the report\n";
            return {1, run.file};
        }
    }

    const auto path = run.file.u8string();
    const std::string shown(path.begin(), path.end());
    out << "PrismRT self-test. It takes a few minutes at most and sends nothing anywhere.\nReport: " << shown << "\n\n";
    {
        CrashMessage crash;
        auto* printed = new StreamCapture(std::cout, run.log);
        auto* errors = new StreamCapture(std::cerr, run.log);
        printed->install();
        errors->install();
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
        errors->remove();
        printed->remove();
    }
    run.report.complete = !run.report.timedOut;
    run.save();
    if (run.writeFailed)
        out << "\nPrismRT self-test: the report could not be written completely (is the disk full?).\n";

    out << "\nResult: " << run.redact(ResultLine(run.report)) << "\nThe report is in " << shown
        << "\nIt holds the PrismRT version, the operating system, the CPU, the memory size, the GPUs with their "
           "drivers and limits,\nand each test's result, numbers and error messages. User and host names and folder "
           "paths are removed; read it before you share it.\nNothing has been sent. To share it, open "
           "https://github.com/joaovbs96/prism-rt/issues/new?template=bug_report.yml\nand drag the file into the "
           "\"Self-test report\" field. Results from AMD and Intel GPUs are welcome, also when everything passes.\n"
        << std::flush;
    return {!run.writeFailed && Verdict(run.report) == "passed" ? 0 : 1, run.file};
}

} // namespace prism::selftest
