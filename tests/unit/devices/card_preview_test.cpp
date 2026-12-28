// Previews that stay on the graphics card (device/card_picture.h) against those through host memory,
// and their copies into OpenGL textures (hydra/vulkan_to_gl.h) in a window that is never
// shown (Windows) or without one (EGL). On macOS the Metal device's, without copies.
// prism_card_preview_test <scene.usd> [kept|opengl|lost], lost with PRISM_GPU_SIMULATE_DEVICE_LOST.
#include "camera/camera_projection.h"
#include "device/card_picture.h"
#include "device/device.h"
#include "device/device_teardown.h"
#include "session/progressive_target.h"
#include "../scene_api_test_util.h"
#if !defined(__APPLE__)
#include "hydra/vulkan_to_gl.h"
#include "../../gl_context.h"

#include <pxr/imaging/garch/glApi.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/tokens.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace prism::device;
using Picture = std::shared_ptr<CardPicture>;

using namespace std::chrono_literals;

#if defined(__APPLE__)
constexpr bool kMetal = true;
#else
constexpr bool kMetal = false;
using prism::hydra::CardImporter;
#endif
constexpr int kSkipped = 77;
int failures = 0;
void check(bool condition, std::string const& message)
{
    if (condition) return;
    std::cerr << "FAILED: " << message << '\n';
    ++failures;
}

void SetVariable(const char* name, const char* value)
{
#if defined(_WIN32)
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

// The files or, on Windows, the handles this process has open: each handle of shared memory is one.
[[maybe_unused]] long OpenFiles()
{
#if defined(__linux__)
    return long(std::distance(std::filesystem::directory_iterator("/proc/self/fd"), {}));
#elif defined(_WIN32)
    DWORD handles = 0;
    if (!GetProcessHandleCount(GetCurrentProcess(), &handles)) throw std::runtime_error("cannot count the handles");
    return long(handles);
#else
    return 0;
#endif
}

// What this machine lacks for the test.
struct Skip : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// A projection's depth, and a colour matrix.
CardPreview Finish(bool transform)
{
    CardPreview how;
    const float z[4] = {0.0002f, 0.0003f, 0.0004f, 0.1f}, w[4] = {0.0f, 0.0f, 0.001f, 2.0f};
    std::copy_n(z, 4, how.depthZ);
    std::copy_n(w, 4, how.depthW);
    how.depthBias = 0.25f;
    how.transform = transform;
    const float matrix[9] = {0.5f, 0.25f, 0.25f, 0.0f, 1.0f, 0.0f, 0.125f, 0.0f, 0.875f};
    std::copy_n(matrix, 9, how.matrix);
    how.filterPasses = prism::session::kApproximatePasses;
    return how;
}

struct Previews {
    RenderDevice& device;
    SceneManager& scene;
    prism::CameraRayParameters camera;
    unsigned width = 320, height = 200, previewWidth = 320, previewHeight = 200;

    // Each picture then differs from the ones before in colour and depth.
    void Move() { camera.cameraToWorld[3][2] += 5.0; }
    PreviewRequest Request() const
    {
        PreviewRequest request;
        request.camera = camera;
        request.width = width;
        request.height = height;
        request.previewWidth = previewWidth;
        request.previewHeight = previewHeight;
        request.shading.pixelCenters = true;
        request.approximate = request.tracePrimary = true;
        return request;
    }
    Picture Card(bool transform = false, std::string* reason = nullptr)
    {
        CardPreview how = Finish(transform);
        PreviewRequest request = Request();
        request.card = &how;
        const bool rendered = device.RenderPreview(scene, request);
        check(rendered == bool(how.picture) && how.refused != rendered, "a preview is kept or refused");
        if (reason) *reason = how.reason;
        return how.picture;
    }
    // The same preview traced on the card and finished as the session finishes it in host memory.
    CardPixels Host()
    {
        const CardPreview how = Finish(false);
        const size_t count = size_t(previewWidth) * previewHeight;
        CardPixels pixels;
        pixels.colour.resize(4 * count);
        pixels.depth.assign(count, 1.0f);
        pixels.hits.assign(2 * count, ~0u);
        std::vector<prism::session::ApproximateGuidePixel> guides(count);
        PreviewRequest request = Request();
        request.writePixel = [&](unsigned x, unsigned y, Color3 const& color, float coverage, RayHit const* hit) {
            const size_t i = size_t(previewHeight - 1 - y) * previewWidth + x;
            for (int c = 0; c < 3; ++c) pixels.colour[4 * i + size_t(c)] = color[c];
            pixels.colour[4 * i + 3] = std::clamp(coverage, 0.0f, 1.0f);
            if (!hit || hit->geomid == int(RTC_INVALID_GEOMETRY_ID)) return;
            guides[i] = {{hit->n.x(), hit->n.y(), hit->n.z()}, hit->t};
            auto dot = [&](float const* row) {
                return double(row[0]) * hit->p.x() + double(row[1]) * hit->p.y() + double(row[2]) * hit->p.z() + row[3];
            };
            pixels.depth[i] = float(how.depthBias + dot(how.depthZ) / dot(how.depthW));
            pixels.hits[2 * i] = uint32_t(hit->geomid);
            pixels.hits[2 * i + 1] = uint32_t(hit->primid);
        };
        if (!device.RenderPreview(scene, request)) throw std::runtime_error("the preview through host memory failed");
        prism::session::ApproximateFilterScratch scratch;
        prism::session::FilterApproximatePreview(pixels.colour.data(), guides.data(), previewWidth, previewHeight, scratch);
        return pixels;
    }
};

float Largest(std::vector<float> const& a, std::vector<float> const& b)
{
    if (a.size() != b.size() || a.empty()) return INFINITY;
    float largest = 0.0f;
    for (size_t i = 0; i < a.size(); ++i)
        largest = std::max(largest, std::abs(a[i] - b[i]) / std::max(1.0f, std::abs(b[i])));
    return largest;
}

void ComparePixels(Previews& previews)
{
    for (const unsigned size : {320u, 160u}) {
        previews.previewWidth = size;
        previews.previewHeight = size * 5 / 8;
        const std::string name = std::to_string(size) + " wide: ";
        const CardPixels host = previews.Host();
        std::string error;
        const Picture picture = previews.Card(false, &error);
        const auto card = picture ? picture->Read(&error) : nullptr;
        check(bool(card), name + "the card gives the preview back: " + error);
        if (!card) continue;
        const float colour = Largest(card->colour, host.colour), depth = Largest(card->depth, host.depth);
        std::cout << name << "largest difference " << colour << " colour, " << depth << " depth\n";
        check(colour <= 1e-3f, name + "the colour is that of the host's way");
        check(depth <= 1e-4f, name + "the depth is that of the host's way");
        check(card->hits == host.hits, name + "the hits are those of the host's way");
        check(std::set<float>(host.depth.begin(), host.depth.end()).size() > 100, name + "the depth varies");
        check(picture->Read(&error) == card, name + "a second read copies nothing");
        const auto held = picture->Geometry();
        const auto geometry = held ? held->Read() : nullptr;
        check(geometry && geometry->width == card->width && geometry->height == card->height &&
                  geometry->colour.empty() && geometry->depth == card->depth && geometry->hits == card->hits,
              name + "the depth and the hits are there without a read");
        check(held && held->Read() == geometry, name + "a second look at the hits copies nothing");
    }
    // At the view's size the finished picture is the preview, in the output space.
    previews.previewWidth = previews.width;
    previews.previewHeight = previews.height;
    for (const bool transform : {false, true}) {
        std::string error;
        const Picture picture = previews.Card(transform, &error);
        const auto card = picture ? picture->Read(&error) : nullptr;
        if (!card) throw std::runtime_error("no preview on the card: " + error);
        const CardPreview how = Finish(transform);
        std::vector<float> colour, depth;
        for (unsigned y = 0; y < CardSamples::kSide; ++y)
            for (unsigned x = 0; x < CardSamples::kSide; ++x) {
                const size_t pixel = size_t(CardSamples::Place(y, previews.height)) * previews.width +
                    CardSamples::Place(x, previews.width);
                float const* const rgba = card->colour.data() + 4 * pixel;
                for (int c = 0; c < 3; ++c) {
                    float const* const row = how.matrix + 3 * c;
                    colour.push_back(transform ? row[0] * rgba[0] + row[1] * rgba[1] + row[2] * rgba[2] : rgba[c]);
                }
                colour.push_back(rgba[3]);
                depth.push_back(card->depth[pixel]);
            }
        CardSamples const& samples = picture->Samples();
        check(Largest({samples.colour.begin(), samples.colour.end()}, colour) <= 1e-5f, "the samples have the colour");
        check(Largest({samples.depth.begin(), samples.depth.end()}, depth) <= 1e-5f, "the samples have the depth");
    }
}

void CheckMemory(Previews& previews)
{
    RenderDevice& device = previews.device;
    check(device.TrimPreviews(0ms), "unused memory is given back");
    std::string reason;
    std::vector<Picture> held;
    std::set<uint64_t> ids;
    for (int i = 0; i < 3; ++i) {
        held.push_back(previews.Card());
        if (!held.back()) throw std::runtime_error("no preview on the card");
        ids.insert(held.back()->SharedMemory().id);
    }
    check(ids.size() == 3, "pictures that are held do not share memory");
    check(!previews.Card(false, &reason) && reason == "every picture is still in use",
          "a fourth picture is refused: " + reason);
    CardPicture::Memory const shared = held[0]->SharedMemory();
    check(shared.width == previews.width && shared.height == previews.height &&
              shared.bytes == uint64_t(shared.width) * shared.height * 20 && shared.allocationBytes >= shared.bytes,
          "the memory has the view's size");

    SharedHandle memory, semaphore;
    std::string error;
    if (kMetal) {
        check(held[0]->MetalBuffer() && !held[0]->ExportHandles(&memory, &semaphore, &error), "the memory is Metal's own");
        check(held[0]->TakeSignal() && held[0]->TakeSignal(), "every caller may copy the picture");
    } else {
        check(held[0]->ExportHandles(&memory, &semaphore, &error) && memory && semaphore, "the handles: " + error);
        check(held[0]->TakeSignal() && !held[0]->TakeSignal(), "one caller takes the signal");
    }

    // Memory that a picture uses stays, whoever asks.
    check(!device.TrimPreviews(1h), "memory in recent use stays");
    check(!device.TrimPreviews(0ms) && !shared.alive.expired(), "the memory of held pictures stays");
    held.erase(held.begin());
    const Picture again = previews.Card();
    check(again && again->SharedMemory().id == shared.id, "a picture nobody holds gives its memory to the next");
    // The importer let go before its copy was done: another picture gets other memory.
    if (again) again->Retire();
    check(again && !again->TakeSignal(), "a retired picture has no signal");
    held.clear();
    check(!device.TrimPreviews(0ms), "a held picture's memory stays after the others went");
}

struct Kept {
    std::shared_ptr<const CardGeometry> geometry;
    std::shared_ptr<const CardPixels> expected;
    bool Same() const
    {
        const auto pixels = geometry ? geometry->Read() : nullptr;
        return pixels && expected && pixels->width == expected->width && pixels->depth == expected->depth &&
            pixels->hits == expected->hits;
    }
};
// A preview's hits and depth, not looked at yet, and what they have to be.
Kept KeepGeometry(Previews& previews)
{
    previews.Move();
    std::string error;
    const Picture picture = previews.Card(false, &error);
    if (!picture) throw std::runtime_error("no preview on the card: " + error);
    return {picture->Geometry(), picture->Read(&error)};
}

// Whoever keeps the hits and the depth of previews keeps no picture from being made.
void CheckGeometry(Previews previews)
{
    std::vector<Kept> kept;
    for (int i = 0; i < 6; ++i) kept.push_back(KeepGeometry(previews));
    // Another size of the preview, and of the view.
    previews.previewWidth = 160;
    previews.previewHeight = 100;
    kept.push_back(KeepGeometry(previews));
    previews.width = 640;
    previews.height = 400;
    kept.push_back(KeepGeometry(previews));
    // Metal's memory for them belongs to whoever keeps them, not to the device.
    check(previews.device.TrimPreviews(0ms) == kMetal, "hits that nobody has read yet stay");
    bool same = true, differ = true;
    for (size_t i = 0; i < kept.size(); ++i) {
        same = same && kept[i].Same();
        differ = differ && (i == 0 || kept[i].expected->depth != kept[i - 1].expected->depth);
    }
    check(same && differ, "each preview's hits and depth are its own, however many followed");
    check(previews.device.TrimPreviews(0ms), "hits that were read keep no memory of the device");
    check(kept.front().Same(), "they stay the same after that");
    // Read on other threads while the card writes the next previews: into memory that nobody reads.
    std::mutex mutex;
    std::deque<Kept> queue;
    std::atomic<int> right{0}, wrong{0};
    std::atomic<bool> done{false};
    std::vector<std::thread> readers;
    for (int i = 0; i < 3; ++i)
        readers.emplace_back([&] {
            for (;;) {
                const bool last = done.load();
                Kept next;
                {
                    std::lock_guard lock(mutex);
                    if (!queue.empty()) {
                        next = std::move(queue.front());
                        queue.pop_front();
                    }
                }
                if (next.geometry) ++(next.Same() ? right : wrong);
                else if (last) return;
                else std::this_thread::yield();
            }
        });
    try {
        for (int i = 0; i < 100; ++i) {
            Kept next = KeepGeometry(previews);
            std::lock_guard lock(mutex);
            queue.push_back(std::move(next));
        }
    } catch (std::exception const& error) {
        check(false, error.what());
    }
    done.store(true);
    for (std::thread& reader : readers) reader.join();
    check(right == 100 && wrong == 0, "previews that follow leave the hits alone while another thread reads them: " +
                                          std::to_string(wrong) + " differ");
}

void CheckLimits(Previews& previews)
{
    // A large view takes two pictures.
    const Previews before = previews;
    previews.width = 2600;
    previews.height = 1625;
    std::string reason;
    {
        const Picture first = previews.Card(), second = previews.Card();
        check(first && second && !previews.Card(false, &reason), "a large view has two pictures: " + reason);
        check(first && first->SharedMemory().width == 2600, "another size gets other memory");
    }
    check(previews.device.TrimPreviews(0ms), "the memory of a large view is given back");
    previews.width = before.width;
    previews.height = before.height;
    SetVariable("PRISM_GPU_FREE_MEMORY_MIB", "1");
    check(!previews.Card(false, &reason) && (kMetal ? !reason.empty() : reason == "too little device memory is free"),
          "without free memory a preview is refused: " + reason);
    SetVariable("PRISM_GPU_FREE_MEMORY_MIB", "");
    check(bool(previews.Card()), "with free memory again it is kept");
    check(previews.device.KeepsPreviews(), "the device keeps previews to the end");
}

#if !defined(__APPLE__)
// Such a context with OpenUSD's functions for it.
class Context {
public:
    explicit Context(CardPicture::Memory const& picture)
        : m_gl([&](unsigned char const* device) { return std::memcmp(device, picture.deviceId, sizeof(picture.deviceId)) == 0; })
    {
        if (!m_gl.Current(true)) throw Skip("no EGL device is the graphics card of the Vulkan device");
        if (!GarchGLApiLoad()) throw std::runtime_error("no OpenGL functions");
        m_hgi = pxr::Hgi::CreateNamedHgi(pxr::HgiTokens->OpenGL);
    }
    ~Context()
    {
        Current(true);
        m_hgi.reset();
    }
    void Current(bool on) { m_gl.Current(on); }
    pxr::Hgi* operator->() { return m_hgi.get(); }
    pxr::Hgi* Get() { return m_hgi.get(); }

private:
    GlContext m_gl;
    pxr::HgiUniquePtr m_hgi;
};

CardPicture::Memory MemoryOf(Previews& previews)
{
    std::string error;
    const Picture picture = previews.Card(false, &error);
    if (!picture) throw std::runtime_error("no preview on the card: " + error);
    return picture->SharedMemory();
}

// A viewport's textures and importer. Copies run with pixel transfer state that none expects.
class Viewport {
public:
    Viewport(Context& context, unsigned width, unsigned height) : m_context(context)
    {
        pxr::HgiTextureDesc desc;
        desc.dimensions = pxr::GfVec3i(int(width), int(height), 1);
        desc.format = pxr::HgiFormatFloat32Vec4;
        desc.usage = pxr::HgiTextureUsageBitsColorTarget | pxr::HgiTextureUsageBitsShaderRead;
        m_colour = context->CreateTexture(desc);
        desc.format = pxr::HgiFormatFloat32;
        desc.usage = pxr::HgiTextureUsageBitsDepthTarget | pxr::HgiTextureUsageBitsShaderRead;
        m_depth = context->CreateTexture(desc);
        glGenBuffers(2, m_buffers);
        Reset();
    }
    ~Viewport()
    {
        importer.reset();
        glDeleteBuffers(2, m_buffers);
        m_context->DestroyTexture(&m_colour);
        m_context->DestroyTexture(&m_depth);
    }
    void Reset()
    {
        reason.clear();
        importer = CardImporter::Create(m_context.Get(), &reason);
        if (!importer) throw std::runtime_error("no importer: " + reason);
    }
    CardImporter::Result Copy(Picture const& picture, bool depth = true)
    {
        for (int i = 0; i < kStates; ++i) glPixelStorei(kNames[i], kValues[i]);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, m_buffers[0]);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, m_buffers[1]);
        const auto result = importer->Copy(picture, m_colour, depth ? m_depth : pxr::HgiTextureHandle(), &reason);
        bool same = glGetError() == GL_NO_ERROR && Get(GL_PIXEL_PACK_BUFFER_BINDING) == GLint(m_buffers[0]) &&
            Get(GL_PIXEL_UNPACK_BUFFER_BINDING) == GLint(m_buffers[1]);
        for (int i = 0; i < kStates; ++i) {
            same = same && Get(kNames[i]) == kValues[i];
            glPixelStorei(kNames[i], kNames[i] == GL_PACK_ALIGNMENT || kNames[i] == GL_UNPACK_ALIGNMENT ? 4 : 0);
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        check(same, "the host's OpenGL state is as before a copy");
        return result;
    }
    // Whether the textures hold the picture, which has the preview's size.
    bool Holds(Picture const& picture)
    {
        const auto pixels = picture->Read(&reason);
        std::vector<float> colour, depth;
        importer->ReadBack(m_colour, m_depth, &colour, &depth);
        if (!pixels) return false;
        std::vector<float> clamped = pixels->depth;
        for (float& z : clamped) z = std::clamp(z, 0.0f, 1.0f);
        return Largest(colour, pixels->colour) <= 1e-5f && Largest(depth, clamped) <= 1e-5f;
    }

    std::unique_ptr<CardImporter> importer;
    std::string reason;

private:
    static constexpr int kStates = 8;
    static constexpr GLenum kNames[kStates] = {
        GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS,
        GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS, GL_UNPACK_SKIP_PIXELS};
    static constexpr GLint kValues[kStates] = {8, 5000, 2, 3, 1, 777, 5, 7};
    static GLint Get(GLenum name)
    {
        GLint value = 0;
        glGetIntegerv(name, &value);
        return value;
    }
    Context& m_context;
    pxr::HgiTextureHandle m_colour, m_depth;
    GLuint m_buffers[2] = {};
};

void CheckOpenGl(Previews& previews)
{
    using Result = CardImporter::Result;
    Context context(MemoryOf(previews));
    Viewport viewport(context, previews.width, previews.height);
    auto next = [&](bool move = true) {
        if (move) previews.Move();
        std::string error;
        Picture picture = previews.Card(false, &error);
        if (!picture) throw std::runtime_error("no preview on the card: " + error);
        return picture;
    };
    // More pictures than there is memory: each is used again, after the checks too.
    int right = 0;
    std::deque<Picture> held; // two, as a host and the render thread: the memory takes turns
    for (int i = 0; i < 24; ++i) {
        const Picture picture = next();
        held.push_back(picture);
        if (held.size() > 2) held.pop_front();
        right += viewport.Copy(picture) == Result::Copied && viewport.Holds(picture);
        check(viewport.Copy(picture) == Result::Taken, "a second copy of a picture is refused");
        viewport.importer->Release();
    }
    held.clear();
    check(right == 24, std::to_string(right) + " of 24 pictures are copied as they are; " + viewport.reason);
    {
        const Picture picture = next();
        check(viewport.Copy(picture, false) == Result::Copied, "a view without depth takes a picture");
    }
    // The memory goes back on both sides, and comes again.
    glFinish();
    viewport.importer->Trim();
    check(previews.device.TrimPreviews(0ms), "a view at rest holds no memory: the device frees it");
    Picture after = next();
    check(viewport.Copy(after) == Result::Copied && viewport.Holds(after), "a move after a rest is copied again");
    {
        // Memory that only the device gave back.
        const Picture held = next();
        check(viewport.Copy(held) == Result::Copied, "the picture before the device frees its memory");
    }
    glFinish();
    viewport.importer->Release();
    (void)previews.device.TrimPreviews(0ms);
    viewport.importer->Release();
    {
        const Picture later = next();
        check(viewport.Copy(later) == Result::Copied && viewport.Holds(later), "a copy after the device freed its memory");
    }

    // At rest a viewport and the device hold no handle, however many sizes and faults came before.
    auto rest = [&] {
        glFinish();
        viewport.importer->Trim();
        check(previews.device.TrimPreviews(0ms), "a view at rest holds no memory");
        return OpenFiles();
    };
    after.reset();
    const long filesBefore = rest();
    const unsigned height = previews.height;
    for (int i = 1; i <= 100; ++i) {
        previews.height = previews.previewHeight = height + unsigned(i % 25);
        Viewport resized(context, previews.width, previews.height);
        const Picture picture = next();
        check(resized.Copy(picture) == Result::Copied && resized.Holds(picture), "a copy after a resize: " + resized.reason);
    }
    previews.height = previews.previewHeight = height;
    const long filesResized = rest();
    // On Windows threads and the driver have handles too; a size that keeps its own would leave 200.
#if defined(_WIN32)
    constexpr long kOthers = 50;
#else
    constexpr long kOthers = 0;
#endif
    check(filesResized <= filesBefore + kOthers, "100 sizes leave files open: " + std::to_string(filesBefore) + " before, " +
          std::to_string(filesResized) + " after");

    // Each fault of a driver is found, before anything is shown.
    for (std::string const fault : {"colour", "depth", "stale"}) {
        SetVariable("PRISM_TEST_GPU_PRESENTATION_FAULT", fault.c_str());
        viewport.Reset();
        int copied = 0;
        auto result = Result::Copied;
        for (; copied < 16 && result == Result::Copied; ++copied) {
            const Picture picture = next();
            result = viewport.Copy(picture);
            if (result == Result::Copied) check(viewport.Holds(picture), fault + ": a picture shown is right");
            viewport.importer->Release();
        }
        check(result == Result::Wrong && (fault == "stale") == (copied > 1), fault + ": is found at the first use: " +
              std::to_string(copied) + ", " + viewport.reason);
        const char* const names = fault == "colour" ? "colour" : "depth";
        check(viewport.reason.find(names) != std::string::npos, fault + ": the reason: " + viewport.reason);
    }
    {
        // A card that is busy for a moment is no fault: only the third late copy in a row ends them.
        viewport.Reset();
        auto copy = [&](bool late) {
            SetVariable("PRISM_TEST_GPU_PRESENTATION_FAULT", late ? "late" : "");
            const Picture picture = next();
            const auto result = viewport.Copy(picture);
            check(picture->Read(&viewport.reason) != nullptr, "a late picture is still there for the host");
            viewport.importer->Release();
            return result;
        };
        check(copy(true) == Result::Late && copy(true) == Result::Late && copy(false) == Result::Copied,
              "copies go on after two late ones: " + viewport.reason);
        check(copy(true) == Result::Late && copy(true) == Result::Late && copy(true) == Result::Failed &&
              viewport.reason.find("late") != std::string::npos, "the third late copy ends them: " + viewport.reason);
    }
    {
        // A driver that keeps the depth shows no fault before the camera moves.
        SetVariable("PRISM_TEST_GPU_PRESENTATION_FAULT", "stale");
        viewport.Reset();
        int copied = 0;
        for (int i = 0; i < 12; ++i) copied += viewport.Copy(next(false)) == Result::Copied;
        check(copied == 12 && viewport.Copy(next()) == Result::Wrong, "a fault is found after a still view: " +
              std::to_string(copied) + ", " + viewport.reason);
    }
    SetVariable("PRISM_TEST_GPU_PRESENTATION_FAULT", "");
    viewport.Reset();
    const long filesFaults = rest();
    check(filesFaults <= filesBefore, "faults leave files open: " + std::to_string(filesBefore) + " before, " +
          std::to_string(filesFaults) + " after");

    // Without its context a viewport touches nothing, and what it held is not written again.
    viewport.Reset();
    const Picture last = next();
    check(viewport.Copy(last) == Result::Copied, "a copy before the context goes");
    context.Current(false);
    viewport.importer.reset();
    check(bool(next()), "previews go on after a viewport without its context ended");
    context.Current(true);
    viewport.Reset();
    const Picture again = next();
    check(viewport.Copy(again) == Result::Copied && viewport.Holds(again), "the next viewport copies");
    check(glGetError() == GL_NO_ERROR, "no OpenGL error is left");
}

// The device ends while the viewport holds its pictures.
void CheckLost(Previews& previews)
{
    std::string error;
    Picture picture = previews.Card(false, &error);
    if (!picture) throw std::runtime_error("no preview on the card: " + error);
    Context context(picture->SharedMemory());
    Viewport viewport(context, previews.width, previews.height);
    Picture held;
    int copied = 0;
    for (int i = 0; i < 16 && picture; ++i) {
        copied += viewport.Copy(picture) == CardImporter::Result::Copied;
        held = std::move(picture);
        previews.Move();
        picture = previews.Card(false, &error);
    }
    check(!previews.device.KeepsPreviews() && copied > 0, "the device is lost after " + std::to_string(copied) + " copies");
    check(held && !held->Read(&error) && !error.empty(), "a lost device gives no pixels");
    const auto geometry = held ? held->Geometry() : nullptr;
    const auto pixels = geometry ? geometry->Read() : nullptr;
    check(pixels && pixels->depth.size() == size_t(previews.previewWidth) * previews.previewHeight &&
              std::set<float>(pixels->depth.begin(), pixels->depth.end()).size() > 100,
          "a lost device leaves the hits and the depth of its last picture");
    check(previews.device.TrimPreviews(0ms), "a lost device has nothing to give back");
    check(!previews.Host().colour.empty(), "the previews go on through host memory");
    held.reset();
    viewport.importer->Trim();
    check(glGetError() == GL_NO_ERROR, "no OpenGL error is left");
}
#else
void CheckOpenGl(Previews&) { throw Skip("no copies into OpenGL textures"); }

// The device ends while a host holds its pictures, whose memory is the program's.
void CheckLost(Previews& previews)
{
    std::string error;
    Picture held;
    int kept = 0;
    for (Picture picture = previews.Card(false, &error); picture && kept < 16; picture = previews.Card(false, &error)) {
        held = std::move(picture);
        ++kept;
        previews.Move();
    }
    check(!previews.device.KeepsPreviews() && kept > 0 && kept < 16, "the device is lost after " + std::to_string(kept) + " pictures");
    const auto geometry = held ? held->Geometry()->Read() : nullptr;
    const auto pixels = held ? held->Read(&error) : nullptr;
    check(geometry && pixels && geometry->depth == pixels->depth && geometry->hits == pixels->hits &&
              std::set<float>(geometry->depth.begin(), geometry->depth.end()).size() > 100,
          "a lost device leaves its last picture");
    held.reset();
    check(previews.device.TrimPreviews(0ms), "a lost device has nothing to give back");
    check(!previews.Host().colour.empty(), "the previews go on through host memory");
}
#endif

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) return 2;
    const std::string part = argc > 2 ? argv[2] : "kept";
    try {
        prism::Renderer renderer(prism::test::TestRendererOptions());
        prism::Scene scene = renderer.createScene();
        SceneManager& manager = prism::test::LoadUsd(scene, argv[1]);
        const prism::CameraDesc camera =
            prism::usd::LoadCamera(pxr::UsdStage::Open(argv[1]), pxr::SdfPath("/World/Camera"));
        prism::camera::Framing framing;
        framing.width = framing.dataWidth = 320;
        framing.height = framing.dataHeight = 200;
        std::string note;
        std::unique_ptr<RenderDevice> device =
            CreateDevice(kMetal ? DevicePreference::Metal : DevicePreference::Vulkan, renderer.context()->deviceOptions(), &note);
        if (device->Info().kind != (kMetal ? DeviceKind::Metal : DeviceKind::Vulkan))
            throw std::runtime_error("no graphics device: " + note);
        device->SceneChanged(manager);
        device->Prepare(manager);
        if (!device->KeepsPreviews()) {
            std::cout << "this device does not share its memory\n";
            return kSkipped;
        }
        Previews previews{*device, manager, prism::camera::RayParameters(camera, framing)};
        std::string error;
        // Metal keeps the first previews in host memory, while the shaders for them compile.
        const auto limit = std::chrono::steady_clock::now() + 2min;
        while (kMetal && !previews.Card(false, &error) && error.find("compiled") != std::string::npos &&
               std::chrono::steady_clock::now() < limit)
            std::this_thread::sleep_for(5ms);
        if (part == "lost") {
            CheckLost(previews);
        } else if (part == "opengl") {
            device->RequireDevice();
            CheckOpenGl(previews);
        } else {
            device->RequireDevice();
            ComparePixels(previews);
            CheckMemory(previews);
            CheckGeometry(previews);
            CheckLimits(previews);
            const Kept read = KeepGeometry(previews), unread = KeepGeometry(previews);
            check(read.Same(), "the hits and the depth are read before the device ends");
            const Picture kept = previews.Card();
            device.reset();
            // The device ends on a thread of its own.
            check(prism::device::WaitForReleasedMemory(30s), "the device gives its memory back");
            SharedHandle memory, semaphore;
            check(kept && bool(kept->Read(&error)) == kMetal && kept->TakeSignal() == kMetal &&
                      !kept->ExportHandles(&memory, &semaphore, &error),
                  "a picture outlives its device");
            check(read.Same() && unread.Same(), "hits and depth outlive their device, read before or not");
            const auto geometry = kept ? kept->Geometry()->Read() : nullptr;
            check(geometry && geometry->depth.size() == size_t(previews.previewWidth) * previews.previewHeight,
                  "a picture that outlives its device still gives them");
        }
    } catch (Skip const& skip) {
        std::cout << "skipped: " << skip.what() << '\n';
        return kSkipped;
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    if (failures == 0) std::cout << "previews on the card: all checks passed\n";
    return failures ? 1 : 0;
}
