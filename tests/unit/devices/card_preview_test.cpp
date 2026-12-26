// Previews that stay on the graphics card (device/card_picture.h) against those through host memory.
// prism_card_preview_test <scene.usd> [lost], with PRISM_GPU_SIMULATE_DEVICE_LOST.
#include "camera/camera_projection.h"
#include "device/card_picture.h"
#include "device/device.h"
#include "session/progressive_target.h"
#include "../scene_api_test_util.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include <windows.h>

namespace {

using namespace prism::device;
using Picture = std::shared_ptr<CardPicture>;

constexpr int kSkipped = 77;
int failures = 0;
void check(bool condition, std::string const& message)
{
    if (condition) return;
    std::cerr << "FAILED: " << message << '\n';
    ++failures;
}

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
    using namespace std::chrono_literals;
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

    void *memory = nullptr, *semaphore = nullptr;
    std::string error;
    check(held[0]->ExportHandles(&memory, &semaphore, &error) && memory && semaphore, "the handles: " + error);
    if (memory) CloseHandle(memory);
    if (semaphore) CloseHandle(semaphore);
    check(held[0]->TakeSignal() && !held[0]->TakeSignal(), "one caller takes the signal");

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

void CheckLimits(Previews& previews)
{
    using namespace std::chrono_literals;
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
    _putenv_s("PRISM_GPU_FREE_MEMORY_MIB", "1");
    check(!previews.Card(false, &reason) && reason == "too little device memory is free",
          "without free memory a preview is refused: " + reason);
    _putenv_s("PRISM_GPU_FREE_MEMORY_MIB", "");
    check(bool(previews.Card()), "with free memory again it is kept");
    check(previews.device.KeepsPreviews(), "the device keeps previews to the end");
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) return 2;
    const bool lost = argc > 2 && std::string(argv[2]) == "lost";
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
            CreateDevice(DevicePreference::Vulkan, renderer.context()->deviceOptions(), &note);
        if (device->Info().kind != DeviceKind::Vulkan) throw std::runtime_error("no Vulkan device: " + note);
        device->SceneChanged(manager);
        device->Prepare(manager);
        if (!device->KeepsPreviews()) {
            std::cout << "this Vulkan device does not share its memory\n";
            return kSkipped;
        }
        Previews previews{*device, manager, prism::camera::RayParameters(camera, framing)};
        std::string error;
        if (lost) {
            std::vector<Picture> held;
            for (int i = 0; i < 16; ++i) {
                Picture picture = previews.Card(false, &error);
                if (!picture) break;
                held.push_back(std::move(picture));
                if (held.size() > 1) held.erase(held.begin());
            }
            check(!device->KeepsPreviews() && held.size() == 1, "the device is lost while a picture is held");
            for (Picture const& picture : held)
                check(!picture->Read(&error) && !error.empty(), "a lost device gives no pixels");
            check(device->TrimPreviews(std::chrono::milliseconds(0)), "a lost device has nothing to give back");
            check(!previews.Host().colour.empty(), "the previews go on through host memory");
        } else {
            device->RequireDevice();
            ComparePixels(previews);
            CheckMemory(previews);
            CheckLimits(previews);
            const Picture kept = previews.Card();
            device.reset();
            void *memory = nullptr, *semaphore = nullptr;
            check(kept && !kept->Read(&error) && !kept->TakeSignal() && !kept->ExportHandles(&memory, &semaphore, &error),
                  "a picture outlives its device");
        }
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    if (failures == 0) std::cout << "previews on the card: all checks passed\n";
    return failures ? 1 : 0;
}
