// The approximate preview's filter on the Vulkan device
// (RenderDevice::FilterPreview) gives the host filter's values
// (FilterApproximatePreview) bit for bit: synthetic colours and guides
// (fireflies, non-finite and negative values, zeros of both signs, subnormal
// values, pixels without a surface, several placements) at several sizes and
// with every filter option. Exit code 77: no Vulkan device.

#include "device/device.h"
#include "session/progressive_target.h"

#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

using namespace prism::device;
using prism::session::ApproximateFilterOptions;
using prism::session::ApproximateFilterScratch;
using prism::session::ApproximateGuidePixel;

namespace {

// A small deterministic generator (the inputs are the same on every run).
struct Random {
    uint64_t state;
    explicit Random(uint64_t seed) : state(seed * 0x9E3779B97F4A7C15ull + 1) {}
    uint32_t next()
    {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return uint32_t(state >> 33);
    }
    float uniform() { return float(next() >> 8) * (1.0f / 16777216.0f); }
};

struct Inputs {
    std::vector<float> colour;
    std::vector<ApproximateGuidePixel> guides;
};

// Three objects at different depths and orientations over a background with
// no surface, one noisy sample per pixel.
Inputs MakeInputs(unsigned w, unsigned h, uint64_t seed)
{
    Random random(seed);
    Inputs in;
    in.colour.resize(size_t(w) * h * 4);
    in.guides.resize(size_t(w) * h);
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x) {
            const size_t i = size_t(y) * w + x;
            float *c = in.colour.data() + i * 4;
            ApproximateGuidePixel &g = in.guides[i];
            const float u = (float(x) + 0.5f) / float(w), v = (float(y) + 0.5f) / float(h);
            const unsigned object = u < 0.3f ? 0u : (v < 0.5f ? 1u : (u + v < 1.4f ? 2u : 3u));
            const float base = 0.2f + 0.6f * float(object % 3) / 2.0f;
            for (int k = 0; k < 3; ++k) {
                c[k] = base * (0.5f + random.uniform()) * (1.0f + 0.3f * float(k));
                g.direct[k] = c[k] * random.uniform() * 1.2f; // sometimes above the total
            }
            c[3] = random.uniform() < 0.1f ? 0.5f : 1.0f;
            const uint32_t r = random.next() % 400;
            if (r == 0) c[0] = std::numeric_limits<float>::quiet_NaN();
            else if (r == 1) c[1] = std::numeric_limits<float>::infinity();
            else if (r == 2) c[2] = -1.5f;
            else if (r == 3) c[0] = -0.0f;
            else if (r == 4) c[1] = 1e-40f; // subnormal
            else if (r == 14) c[0] = 1e-30f; // tiny: subnormal products
            else if (r == 15) g.direct[1] = -1e-39f;
            else if (r == 5) c[2] = 0.0f;
            else if (r < 12) for (int k = 0; k < 3; ++k) c[k] *= 500.0f; // fireflies
            else if (r == 12) g.direct[0] = std::numeric_limits<float>::quiet_NaN();
            if (object == 3) {
                // No surface: zero normals.
                g.distance = 0.0f;
                g.instance = ~0u;
                g.primaryInstance = ~0u;
                continue;
            }
            const float nx = object == 1 ? 0.3f : (object == 2 ? -0.6f : 0.0f);
            const float nz = 1.0f;
            const float jitter = 0.02f * (random.uniform() - 0.5f);
            g.normal[0] = nx + jitter;
            g.normal[1] = 0.1f * float(object);
            g.normal[2] = nz;
            if (r == 13) g.normal[0] = g.normal[1] = g.normal[2] = 1e-4f; // degenerate
            g.distance = 2.0f + float(object) + 0.5f * u + 0.01f * random.uniform();
            g.instance = object;
            g.position[0] = u * 4.0f;
            g.position[1] = v * 3.0f;
            g.position[2] = -g.distance + nx * u;
            g.primaryNormal[0] = g.normal[1];
            g.primaryNormal[1] = g.normal[0];
            g.primaryNormal[2] = 2.0f;
            g.primaryDistance = g.distance * (random.uniform() < 0.05f ? 0.5f : 1.0f);
            g.primaryInstance = object + (random.uniform() < 0.02f ? 1u : 0u);
            if (r == 16) g.position[0] = 1e-39f; // subnormal guides
            else if (r == 17) g.normal[1] = -1e-41f;
            else if (r == 18) g.distance = 1e-40f;
        }
    return in;
}

struct Case {
    char const *name;
    ApproximateFilterOptions options;
};

std::vector<Case> Cases()
{
    std::vector<Case> cases;
    ApproximateFilterOptions o;
    o.passes = 0;
    cases.push_back({"no passes", o});
    o.firefly = false;
    cases.push_back({"no passes, no firefly clamp", o});
    o = {};
    cases.push_back({"default", o});
    o.passes = 1;
    cases.push_back({"one pass", o});
    o = {};
    o.firefly = false;
    cases.push_back({"no firefly clamp", o});
    o = {};
    o.split = true;
    cases.push_back({"split", o});
    o.indirectStops = true;
    cases.push_back({"split, indirect stops", o});
    o = {};
    o.vertexGuides = true;
    cases.push_back({"vertex guides", o});
    o = {};
    o.plane = true;
    cases.push_back({"plane", o});
    o.placement = true;
    cases.push_back({"plane, placement", o});
    o = {};
    o.split = true;
    o.vertexGuides = true;
    o.placement = true;
    o.directPasses = 4;
    o.indirectPasses = 2;
    cases.push_back({"split, vertex guides, placement", o});
    return cases;
}

} // namespace

// A dumped preview input (width, height, colour, guides).
bool ReadInput(char const *path, uint32_t size[2], Inputs &in)
{
    FILE *file = std::fopen(path, "rb");
    if (!file) return false;
    bool ok = std::fread(size, sizeof(uint32_t) * 2, 1, file) == 1;
    in.colour.resize(size_t(size[0]) * size[1] * 4);
    in.guides.resize(size_t(size[0]) * size[1]);
    ok = ok && std::fread(in.colour.data(), sizeof(float), in.colour.size(), file) == in.colour.size() &&
         std::fread(in.guides.data(), sizeof(ApproximateGuidePixel), in.guides.size(), file) == in.guides.size();
    std::fclose(file);
    return ok;
}

int main(int argc, char **argv)
{
    // --host FILE OUT: the host filter of a dumped input, written raw (RGBA).
    if (argc == 4 && std::string(argv[1]) == "--host") {
        uint32_t size[2] = {0, 0};
        Inputs in;
        if (!ReadInput(argv[2], size, in)) return 2;
        ApproximateFilterScratch scratch;
        std::vector<float> first = in.colour;
        prism::session::FilterApproximatePreview(first.data(), in.guides.data(), size[0], size[1], scratch);
        const auto start = std::chrono::steady_clock::now();
        prism::session::FilterApproximatePreview(in.colour.data(), in.guides.data(), size[0], size[1], scratch);
        std::printf("%ux%u host filter %.2f ms\n", size[0], size[1],
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        FILE *out = std::fopen(argv[3], "wb");
        if (!out) return 2;
        std::fwrite(in.colour.data(), sizeof(float), in.colour.size(), out);
        std::fclose(out);
        return 0;
    }
    std::string note;
    const auto device = CreateDevice(DevicePreference::Vulkan, prism::RendererOptions::FromEnvironment().devices, &note);
    if (!device || device->Info().kind != DeviceKind::Vulkan) {
        std::cout << "No Vulkan device (" << note << "): skipped\n";
        return 77;
    }
    // --replay FILE [PASSES]: a dumped preview input (width, height, colour,
    // guides), filtered with the default options both ways.
    if (argc >= 3 && std::string(argv[1]) == "--replay") {
        uint32_t size[2] = {0, 0};
        Inputs in;
        if (!ReadInput(argv[2], size, in)) return 2;
        std::vector<float> host = in.colour, gpu = in.colour;
        ApproximateFilterScratch scratch;
        ApproximateFilterOptions options;
        options.passes = argc > 3 ? std::atoi(argv[3]) : options.passes;
        prism::session::FilterApproximatePreview(host.data(), in.guides.data(), size[0], size[1], scratch, options);
        PreviewFilterRequest request;
        request.colour = gpu.data();
        request.guides = in.guides.data();
        request.width = size[0];
        request.height = size[1];
        request.directPasses = options.passes;
        if (!device->FilterPreview(request)) return 1;
        size_t mismatches = 0;
        for (size_t i = 0; i < host.size(); ++i)
            if (std::bit_cast<uint32_t>(host[i]) != std::bit_cast<uint32_t>(gpu[i]) && mismatches++ < 8)
                std::printf("pixel %zu (%zu, %zu) channel %zu: host %.9g (%08x) Vulkan %.9g (%08x)\n", i / 4,
                            (i / 4) % size[0], (i / 4) / size[0], i % 4, host[i], std::bit_cast<uint32_t>(host[i]),
                            gpu[i], std::bit_cast<uint32_t>(gpu[i]));
        std::printf("%ux%u: %zu values differ\n", size[0], size[1], mismatches);
        return mismatches ? 1 : 0;
    }
    struct Size {
        unsigned w, h;
    };
    const Size sizes[] = {{1, 1}, {2, 3}, {7, 5}, {64, 48}, {257, 131}, {1000, 3}, {3, 700}};
    int failures = 0;
    uint64_t seed = 1;
    for (Size const size : sizes)
        for (Case const &c : Cases()) {
            const Inputs in = MakeInputs(size.w, size.h, seed++);
            std::vector<float> host = in.colour, gpu = in.colour;
            ApproximateFilterScratch scratch;
            prism::session::FilterApproximatePreview(host.data(), in.guides.data(), size.w, size.h, scratch,
                                                     c.options);
            PreviewFilterRequest request;
            request.colour = gpu.data();
            request.guides = in.guides.data();
            request.width = size.w;
            request.height = size.h;
            request.split = c.options.split;
            request.firefly = c.options.firefly;
            request.vertexGuides = c.options.vertexGuides;
            request.plane = c.options.plane;
            request.placement = c.options.placement;
            request.indirectStops = c.options.indirectStops;
            request.directPasses = c.options.split ? c.options.directPasses : c.options.passes;
            request.indirectPasses = c.options.indirectPasses;
            if (!device->FilterPreview(request)) {
                std::cerr << "FAIL: the Vulkan device did not filter (" << c.name << ")\n";
                return 1;
            }
            size_t mismatches = 0, first = 0;
            float worst = 0.0f;
            for (size_t i = 0; i < host.size(); ++i) {
                if (std::bit_cast<uint32_t>(host[i]) == std::bit_cast<uint32_t>(gpu[i])) continue;
                if (mismatches++ == 0) first = i;
                const float d = std::abs(host[i] - gpu[i]);
                if (!(d <= worst)) worst = d;
            }
            if (mismatches) {
                ++failures;
                std::cerr << "FAIL: " << size.w << 'x' << size.h << ' ' << c.name << ": " << mismatches
                          << " values differ (max " << worst << "; first at pixel " << first / 4 << " channel "
                          << first % 4 << ": host " << host[first] << ", Vulkan " << gpu[first] << ")\n";
            }
        }
    if (failures) return 1;
    std::cout << "The Vulkan preview filter matches the host filter bit for bit\n";
    return 0;
}
