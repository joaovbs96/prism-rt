// The previews of interactive hosts (prism:preview:mode). The approximate
// one is the default of an interactive host; it is reported (previewMode),
// full size, the same image for every seed, and leaves no trace in the
// accumulation after it. The direct one:
// - is reported (previewDirect);
// - reaches the viewport's resolution, between prism:preview:minScale and
//   the full view;
// - averaged over seeds, it matches a full-resolution accumulation with a
//   depth limit of 2 (direct light only) within noise;
// - it leaves the accumulation after it bit-identical to one without a
//   preview;
// - prism:preview:holdSamples keeps it on display for the first passes;
// - prism:preview:denoise denoises it.
// `preview-mode cpu|vulkan|metal`; with a GPU device the averaged direct
// preview and the approximate one are also compared with the CPU's.
#include "integration_fixture.h"

#include "device/denoiser.h"

#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace pxr;
using namespace prism::hydra;
using namespace prism::hydra::test;

bool BoolStat(VtDictionary const &stats, const char *name)
{
    auto it = stats.find(name);
    Require(it != stats.end() && it->second.IsHolding<bool>(), (std::string("no bool statistic ") + name).c_str());
    return it->second.UncheckedGet<bool>();
}

void Move(Fixture &fixture, double z) { fixture.camera.worldToView.SetTranslate(GfVec3d(0, 0, z)); }

// One preview of the current settings, shown during a long refinement delay.
std::vector<float> PreviewImage(Fixture &fixture)
{
    auto settings = fixture.bridge->GetSettings();
    settings.refinementDelayMs = 2000;
    fixture.bridge->SetSettings(settings);
    fixture.bridge->RestartAccumulation();
    fixture.Prepare();
    const int64_t before = Stat(fixture.bridge->GetStats(), "previewPublishes");
    fixture.thread.StartRender();
    Wait([&] { return Stat(fixture.bridge->GetStats(), "previewPublishes") > before; }, "no preview was published");
    auto image = Read<float>(fixture.color);
    fixture.thread.StopRender();
    return image;
}

// The mean of `count` direct previews of different seeds.
std::vector<float> AveragedPreview(Fixture &fixture, int count)
{
    std::vector<float> sum;
    auto settings = fixture.bridge->GetSettings();
    for (int i = 0; i < count; ++i) {
        settings.seed = 1000 + i;
        fixture.bridge->SetSettings(settings);
        const auto image = PreviewImage(fixture);
        Require(image.size() == size_t(Fixture::Size) * Fixture::Size * 4, "a preview has the wrong size");
        if (sum.empty()) sum.assign(image.size(), 0.0f);
        for (size_t j = 0; j < image.size(); ++j) sum[j] += image[j] / float(count);
    }
    settings.seed = 0;
    fixture.bridge->SetSettings(settings);
    return sum;
}

std::vector<float> Converged(Fixture &fixture)
{
    fixture.bridge->RestartAccumulation();
    fixture.Render();
    return Read<float>(fixture.color);
}

// Mean colour difference relative to the mean, and the RMS pixel difference
// relative to the mean (RGB).
struct Difference {
    double mean = 0.0, rms = 0.0;
};
Difference Compare(std::vector<float> const &a, std::vector<float> const &b)
{
    Require(a.size() == b.size() && !a.empty(), "images of different sizes");
    double sumA = 0.0, sumB = 0.0, squares = 0.0;
    size_t n = 0;
    for (size_t i = 0; i < a.size(); i += 4)
        for (int c = 0; c < 3; ++c) {
            sumA += a[i + c];
            sumB += b[i + c];
            squares += (a[i + c] - b[i + c]) * (a[i + c] - b[i + c]);
            ++n;
        }
    const double mean = std::max(sumB / double(n), 1e-6);
    return {std::abs(sumA - sumB) / double(n) / mean, std::sqrt(squares / double(n)) / mean};
}

void Setup(Fixture &fixture, prism::device::DevicePreference device)
{
    auto settings = fixture.bridge->GetSettings();
    settings.device = device;
    settings.samples = 4;
    settings.maxDepth = 8;
    settings.mnee = prism::MneeMode::Off;
    settings.previewMaxDimension = 0;
    settings.adaptivePreview = false;
    // An interactive host's default is the approximate preview
    // (ApproximatePreviewChecks); these checks are of the direct one.
    Require(settings.previewMode == RenderSettings::PreviewMode::Approximate,
            "the approximate preview is not the default");
    settings.previewMode = RenderSettings::PreviewMode::Direct;
    fixture.bridge->SetSettings(settings);
    fixture.scene->AddPrims({{SdfPath("/Plane"), HdPrimTypeTokens->mesh, Plane()},
                             {SdfPath("/Back"), HdPrimTypeTokens->mesh, Plane(0.9f)},
                             {SdfPath("/Dome"), HdPrimTypeTokens->domeLight, Dome()}});
    fixture.Render();
}

std::vector<float> DirectPreviewChecks(Fixture &fixture, bool gpu)
{
    // A direct preview is at the full view without adaptive sizing.
    Move(fixture, -3.1);
    PreviewImage(fixture);
    auto stats = fixture.bridge->GetStats();
    Require(BoolStat(stats, "previewDirect"), "the preview was not direct");
    Require(Stat(stats, "previewWidth") == Fixture::Size && Stat(stats, "previewHeight") == Fixture::Size,
            ("the direct preview is not full resolution: " + std::to_string(Stat(stats, "previewWidth")) + "x" +
             std::to_string(Stat(stats, "previewHeight"))).c_str());

    // Adaptive sizing between minScale of the view and the view: the first
    // preview is the full view on a GPU and the floor on the CPU.
    auto settings = fixture.bridge->GetSettings();
    settings.adaptivePreview = true;
    settings.previewMinScale = 0.5f;
    fixture.bridge->SetSettings(settings);
    Move(fixture, -3.0);
    PreviewImage(fixture);
    stats = fixture.bridge->GetStats();
    const int64_t width = Stat(stats, "previewWidth");
    Require(width >= Fixture::Size / 2 && width <= Fixture::Size, "an adaptive direct preview left its range");
    // prism:preview:maxDimension caps it.
    settings.previewMaxDimension = 16;
    settings.previewMinScale = 1.0f;
    fixture.bridge->SetSettings(settings);
    Move(fixture, -3.1);
    PreviewImage(fixture);
    Require(Stat(fixture.bridge->GetStats(), "previewWidth") == 16, "prism:preview:maxDimension does not cap");
    settings.previewMaxDimension = 0;
    settings.adaptivePreview = false;
    fixture.bridge->SetSettings(settings);

    // pathTraced: the reduced-resolution path-traced preview.
    settings.previewMode = RenderSettings::PreviewMode::PathTraced;
    settings.previewMaxDimension = 16;
    fixture.bridge->SetSettings(settings);
    Move(fixture, -3.0);
    PreviewImage(fixture);
    stats = fixture.bridge->GetStats();
    Require(!BoolStat(stats, "previewDirect"), "a pathTraced preview was reported direct");
    Require(Stat(stats, "previewWidth") == 16, "the pathTraced preview's size changed");
    settings.previewMode = RenderSettings::PreviewMode::Direct;
    settings.previewMaxDimension = 0;
    fixture.bridge->SetSettings(settings);

    // Averaged over seeds, the direct preview is the full-resolution render
    // of direct light (a depth limit of 2) within noise.
    Move(fixture, -2.6);
    const std::vector<float> averaged = AveragedPreview(fixture, 48);
    settings.maxDepth = 2;
    settings.samples = 256;
    settings.previewEnabled = false;
    fixture.bridge->SetSettings(settings);
    const std::vector<float> reference = Converged(fixture);
    settings.maxDepth = 8;
    settings.samples = 4;
    settings.previewEnabled = true;
    fixture.bridge->SetSettings(settings);
    const Difference direct = Compare(averaged, reference);
    std::cout << "preview-mode (" << (gpu ? "gpu" : "cpu") << "): averaged direct preview vs depth-2 render: mean "
              << direct.mean << ", rms " << direct.rms << '\n';
    Require(direct.mean < 0.02 && direct.rms < 0.12, "the direct preview differs from the direct-light render");

    // The accumulation after a direct preview is the one without a preview.
    settings.refinementDelayMs = 0;
    fixture.bridge->SetSettings(settings);
    Move(fixture, -2.8);
    const auto withPreview = Converged(fixture);
    settings.previewEnabled = false;
    fixture.bridge->SetSettings(settings);
    Move(fixture, -3.0);
    Converged(fixture);
    Move(fixture, -2.8);
    const auto withoutPreview = Converged(fixture);
    settings.previewEnabled = true;
    fixture.bridge->SetSettings(settings);
    Require(withPreview.size() == withoutPreview.size() &&
                std::memcmp(withPreview.data(), withoutPreview.data(), withPreview.size() * sizeof(float)) == 0,
            "a direct preview changed the accumulation after it");

    // prism:preview:holdSamples: the first passes are not shown.
    const int64_t held = Stat(fixture.bridge->GetStats(), "previewHeldPasses");
    settings.previewHoldSamples = 3;
    fixture.bridge->SetSettings(settings);
    Move(fixture, -2.9);
    Converged(fixture);
    Require(Stat(fixture.bridge->GetStats(), "previewHeldPasses") > held, "no pass was held after a direct preview");
    // A render that ends (here at its time limit) while its passes are still
    // held: the accumulation is shown at the end all the same, not the
    // preview.
    settings.previewHoldSamples = 64;
    settings.samples = 64;
    settings.timeLimitSeconds = 1e-4;
    fixture.bridge->SetSettings(settings);
    Move(fixture, -2.9);
    const int64_t heldBefore = Stat(fixture.bridge->GetStats(), "previewHeldPasses");
    const auto heldThenEnded = Converged(fixture);
    Require(Stat(fixture.bridge->GetStats(), "previewHeldPasses") > heldBefore &&
                Stat(fixture.bridge->GetStats(), "completedSamples") < 64,
            "the time limit did not end the render during its held passes");
    settings.previewEnabled = false;
    fixture.bridge->SetSettings(settings);
    Move(fixture, -3.0);
    Converged(fixture);
    Move(fixture, -2.9);
    const auto convergedWithout = Converged(fixture);
    Require(heldThenEnded.size() == convergedWithout.size() &&
                std::memcmp(heldThenEnded.data(), convergedWithout.data(),
                            heldThenEnded.size() * sizeof(float)) == 0,
            "a render that ended during previewHoldSamples left the preview on display");
    settings.previewEnabled = true;
    settings.samples = 4;
    settings.timeLimitSeconds = 0.0;
    settings.previewHoldSamples = 0;
    fixture.bridge->SetSettings(settings);

    // prism:preview:denoise.
    if (prism::device::DenoisingAvailable()) {
        settings.previewDenoise = true;
        fixture.bridge->SetSettings(settings);
        bool denoised = false;
        // A GPU device may still build the guides' kernel: the preview is raw
        // until then.
        for (int i = 0; i < 40 && !denoised; ++i) {
            Move(fixture, -3.0 + 0.01 * i);
            const auto image = PreviewImage(fixture);
            for (float v : image) Require(std::isfinite(v), "a denoised preview is not finite");
            denoised = BoolStat(fixture.bridge->GetStats(), "previewDenoised");
            if (!denoised) std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        Require(denoised, "prism:preview:denoise did not denoise the preview");
        settings.previewDenoise = false;
        fixture.bridge->SetSettings(settings);
    }
    Move(fixture, -2.6);
    return averaged;
}

// The approximate preview: full resolution, the same image whatever the
// seed (deterministic), reported as mode 2, and no trace of it in the
// accumulation after it. Returns its image.
std::vector<float> ApproximatePreviewChecks(Fixture &fixture)
{
    auto settings = fixture.bridge->GetSettings();
    settings.previewMode = RenderSettings::PreviewMode::Approximate;
    settings.refinementDelayMs = 100;
    fixture.bridge->SetSettings(settings);
    Move(fixture, -2.7);
    const std::vector<float> first = PreviewImage(fixture);
    auto stats = fixture.bridge->GetStats();
    Require(Stat(stats, "previewMode") == 2, "the preview was not approximate");
    Require(Stat(stats, "previewWidth") == Fixture::Size && Stat(stats, "previewHeight") == Fixture::Size,
            "the approximate preview is not full resolution");
    settings = fixture.bridge->GetSettings();
    settings.seed = 77;
    fixture.bridge->SetSettings(settings);
    Move(fixture, -2.6);
    Move(fixture, -2.7);
    const std::vector<float> second = PreviewImage(fixture);
    Require(first.size() == second.size() &&
                std::memcmp(first.data(), second.data(), first.size() * sizeof(float)) == 0,
            "the approximate preview depends on the seed");
    double sum = 0.0;
    for (size_t i = 0; i < first.size(); i += 4) sum += first[i] + first[i + 1] + first[i + 2];
    Require(sum > 0.0, "the approximate preview is black");
    settings.seed = 0;
    settings.refinementDelayMs = 0;
    fixture.bridge->SetSettings(settings);
    Move(fixture, -2.8);
    const auto withPreview = Converged(fixture);
    settings.previewEnabled = false;
    fixture.bridge->SetSettings(settings);
    Move(fixture, -3.0);
    Converged(fixture);
    Move(fixture, -2.8);
    const auto withoutPreview = Converged(fixture);
    settings.previewEnabled = true;
    settings.previewMode = RenderSettings::PreviewMode::Direct;
    fixture.bridge->SetSettings(settings);
    Require(withPreview.size() == withoutPreview.size() &&
                std::memcmp(withPreview.data(), withoutPreview.data(), withPreview.size() * sizeof(float)) == 0,
            "an approximate preview changed the accumulation after it");
    return first;
}

} // namespace

int RunPreviewModeTests(prism::device::DevicePreference device)
{
    try {
        std::vector<float> averaged, approximate;
        {
            Fixture fixture;
            Setup(fixture, device);
            averaged = DirectPreviewChecks(fixture, device != prism::device::DevicePreference::Cpu);
            approximate = ApproximatePreviewChecks(fixture);
        }
        if (device != prism::device::DevicePreference::Cpu) {
            // The CPU's averaged direct preview of the same view.
            Fixture fixture;
            Setup(fixture, prism::device::DevicePreference::Cpu);
            Move(fixture, -2.6);
            const Difference parity = Compare(averaged, AveragedPreview(fixture, 48));
            std::cout << "preview-mode: GPU vs CPU averaged direct preview: mean " << parity.mean << ", rms "
                      << parity.rms << '\n';
            Require(parity.mean < 0.02 && parity.rms < 0.15, "the GPU's direct preview differs from the CPU's");
            // Deterministic on both: the approximate previews agree closely.
            const Difference same = Compare(approximate, ApproximatePreviewChecks(fixture));
            std::cout << "preview-mode: GPU vs CPU approximate preview: mean " << same.mean << ", rms " << same.rms
                      << '\n';
            Require(same.mean < 0.005 && same.rms < 0.02, "the GPU's approximate preview differs from the CPU's");
        }
    } catch (std::exception const &error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    std::cout << "preview mode tests passed\n";
    return 0;
}
