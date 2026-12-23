#include "vulkan_cost_profile.h"

#include "core/utf8_path.h"
#include "integrator/cpp/hlsl_math.h"
#include "shared/cost_profile.h"

#include <OpenImageIO/imageio.h>

#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <vector>

namespace prism::device::vulkan {

namespace {

// EXR channel names: the stages' ticks per sample (and "other", the total
// minus the stages), then the counts per sample (the sample count itself).
constexpr const char* kStageNames[kCostStages] = {"total",           "trace",          "cutout_trace", "shadow_trace",
                                                  "prepare",         "sample",         "evaluate",
                                                  "cutout_material", "cutout_opacity", "light",
                                                  "environment",     "medium",         "warp_wait",      "reorder"};
constexpr const char* kCountNames[kCostCounts] = {"samples",       "traces",         "cutout_crossings",
                                                  "shadow_rays",   "shadow_traces",  "material_calls",
                                                  "cutout_calls",  "surface_hits",   "clock_skips"};

std::atomic<bool> g_supported{false};

} // namespace

std::string const& CostProfilePath()
{
    static const std::string path = [] {
        const char* value = Utf8Getenv("PRISM_GPU_COST_PROFILE");
        if (!value || !*value || std::strcmp(value, "0") == 0) return std::string();
        if (std::strcmp(value, "1") == 0) return std::string("prism_cost_profile.exr");
        return std::string(value);
    }();
    return path;
}

bool CostProfileActive() { return !CostProfilePath().empty() && g_supported.load(std::memory_order_relaxed); }

void SetCostProfileSupported(bool supported) { g_supported.store(supported, std::memory_order_relaxed); }

std::string WriteCostProfile(std::string const& path, unsigned width, unsigned height, uint32_t const* sums,
                             std::string* error)
{
    const size_t pixels = size_t(width) * height;
    // Stages, "other", counts.
    const size_t channels = kCostStages + 1 + kCostCounts;
    std::vector<float> image(pixels * channels, 0.0f);
    std::array<double, kCostStages + 1> ticks{};
    std::array<uint64_t, kCostCounts> counts{};
    for (size_t p = 0; p < pixels; ++p) {
        uint32_t const* entry = sums + p * kCostEntries;
        const uint32_t samples = entry[2 * kCostStages + kCountSamples];
        const double scale = samples ? 1.0 / double(samples) : 0.0;
        float* out = image.data() + p * channels;
        double parts = 0.0;
        for (uint32_t s = 0; s < kCostStages; ++s) {
            const double value = double(uint64_t(entry[2 * s]) | uint64_t(entry[2 * s + 1]) << 32);
            ticks[s] += value;
            if (s != kCostTotal) parts += value;
            out[s] = float(value * scale);
        }
        const double total = double(uint64_t(entry[0]) | uint64_t(entry[1]) << 32);
        ticks[kCostStages] += total - parts;
        out[kCostStages] = float((total - parts) * scale);
        for (uint32_t c = 0; c < kCostCounts; ++c) {
            const uint32_t value = entry[2 * kCostStages + c];
            counts[c] += value;
            out[kCostStages + 1 + c] = c == kCountSamples ? float(value) : float(double(value) * scale);
        }
    }
    std::vector<std::string> names;
    for (const char* name : kStageNames) names.push_back(std::string("ticks.") + name);
    names.push_back("ticks.other");
    for (const char* name : kCountNames) names.push_back(std::string("count.") + name);
    OIIO::ImageSpec spec(int(width), int(height), int(channels), OIIO::TypeDesc::FLOAT);
    spec.channelnames = names;
    spec.attribute("compression", "zip");
    const auto parent = Utf8Path(path).parent_path();
    if (!parent.empty()) {
        std::error_code ignored;
        std::filesystem::create_directories(parent, ignored);
    }
    auto output = OIIO::ImageOutput::create(path);
    if (!output || !output->open(path, spec) || !output->write_image(OIIO::TypeDesc::FLOAT, image.data()) ||
        !output->close()) {
        if (error) *error = "cannot write " + path + ": " + (output ? output->geterror() : OIIO::geterror());
        return {};
    }
    // The summary: shares of the total, then events per sample.
    const double samples = double(std::max<uint64_t>(1, counts[kCountSamples]));
    const double total = ticks[kCostTotal] > 0.0 ? ticks[kCostTotal] : 1.0;
    std::string line = std::format("{:.0f} ticks/sample;", ticks[kCostTotal] / samples);
    for (uint32_t s = 1; s <= kCostStages; ++s)
        line += std::format(" {} {:.1f}%", s < kCostStages ? kStageNames[s] : "other", 100.0 * ticks[s] / total);
    line += "; per sample:";
    for (uint32_t c = 1; c < kCostCounts; ++c)
        line += std::format(" {} {:.3g}", kCountNames[c], double(counts[c]) / samples);
    return std::format("{}x{}, {} samples, {} ({})", width, height, counts[kCountSamples], line, path);
}

} // namespace prism::device::vulkan
