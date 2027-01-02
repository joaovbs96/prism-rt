// The shared volume tracking (shaders/integrator/volumes.h) compiled as C++
// over grids made by the scene's volume grid code (src/scene/volume_grid.h),
// read through the CPU backend's tables (src/device/cpu/cpu_volumes.h):
//   - the majorant bounds every lookup: at random index points, and at points
//     along random rays in the cell the DDA visits there;
//   - a constant-density box with chromatic coefficients: ratio tracking's mean
//     and delta tracking's survival weight against exp(-sigma_t L), and the
//     scattering weight per distance bin against sigma_s exp(-sigma_t t) dt;
//   - the same under unequal path weights, one of them 0 (the hero choice);
//   - the hero choice of equal weights is the uniform one, and the summed weight
//     of a path through white volumes stays what it was at every scattering;
//   - two overlapping volumes of half the density each track as the full one;
//   - coefficients read from a table of the field: the same box, and a squared
//     ramp's transmittance;
//   - emission along the box: alone, through the box's own extinction and
//     inside an absorbing or a scattering medium, against its integral.
#include "integrator/cpp/hlsl_math.h"
#include "integrator/types.h"
#include "integrator/media.h"
#include "integrator/volume_grid.h"
#include "integrator/volumes.h"
#include "device/cpu/cpu_volumes.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <random>
#include <vector>

namespace {

int failures = 0;

void Check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAILED: %s\n", what);
        ++failures;
    }
}

using prism::device::CpuVolumes;

struct TestBackend {
    std::shared_ptr<const CpuVolumes> volumes;
    mutable uint64_t caps = 0, misses = 0;
    uint volumeCount() const { return volumes->volumeCount; }
    uint volumeEmissionCount() const { return uint(volumes->records.size()) - volumes->volumeCount; }
    float3 volumeTable(uint i, uint node, uint column) const
    {
        float const* entry = volumes->tables[i] + size_t(node) * 6u + size_t(column) * 3u;
        return float3(entry[0], entry[1], entry[2]);
    }
    VolumeRecord volume(uint i) const { return volumes->records[i]; }
    float volumeDensity(uint i, float3 index) const
    {
        return max(0.0f, volumeGridSampleIndex(volumes->buffers[i], 0u, index));
    }
    float volumeMajorant(uint i, uint cell) const { return volumes->majorants[i][cell]; }
    bool volumeStepsLeft(uint steps) const { return steps <= kVolumeMaxSteps; }
    void volumeStepCap() const { ++caps; }
    void volumeMajorantMiss() const { ++misses; }
};

prism::Matrix4d Scaled(double s, double tx, double ty, double tz)
{
    prism::Matrix4d m;
    m[0][0] = m[1][1] = m[2][2] = s;
    m[3][0] = tx;
    m[3][1] = ty;
    m[3][2] = tz;
    return m;
}

std::shared_ptr<const CpuVolumes> Volumes(std::vector<std::shared_ptr<const prism::volume::Grid>> const& grids,
                                          std::vector<prism::Matrix4d> const& placements, float3 sigmaA, float3 sigmaS)
{
    auto set = std::make_shared<prism::volume::VolumeSet>();
    for (size_t i = 0; i < grids.size(); ++i) {
        prism::volume::Placed placed;
        placed.grid = grids[i];
        placed.worldToIndex = prism::volume::WorldToIndex(*grids[i], placements[i]);
        placed.sigmaA = {sigmaA.x, sigmaA.y, sigmaA.z};
        placed.sigmaS = {sigmaS.x, sigmaS.y, sigmaS.z};
        set->volumes.push_back(placed);
    }
    return CpuVolumes::Build(set);
}

void MajorantBounds()
{
    // Random values, some negative, in a 37 x 23 x 29 grid (cells of
    // fractional size), placed with a rotation about z and a scale.
    std::mt19937 random(7);
    std::uniform_real_distribution<float> value(-0.5f, 2.0f);
    const std::array<int, 3> dims{37, 23, 29};
    std::vector<float> values(size_t(dims[0]) * dims[1] * dims[2]);
    for (float& v : values) v = random() % 4 == 0 ? 0.0f : value(random);
    prism::Matrix4d indexToObject = Scaled(0.05, 0.3, -0.2, 0.1);
    const double c = std::cos(0.7), s = std::sin(0.7);
    prism::Matrix4d rotation;
    rotation[0][0] = c;
    rotation[0][1] = s;
    rotation[1][0] = -s;
    rotation[1][1] = c;
    auto grid = prism::volume::DenseGrid(dims, values.data(), indexToObject);
    const TestBackend backend{Volumes({grid}, {rotation}, float3(0.5f, 1.0f, 2.0f), float3(0.25f))};
    const VolumeRecord v = backend.volume(0);
    // The box spans the active voxels and one more on each side; cells of at least 8 voxels.
    auto cellsFor = [](float lo, float hi) { return uint(std::ceil((hi - lo) / 8.0f)); };
    Check(v.cellsX == cellsFor(v.boxMin.x, v.boxMax.x) && v.cellsY == cellsFor(v.boxMin.y, v.boxMax.y) &&
              v.cellsZ == cellsFor(v.boxMin.z, v.boxMax.z) && v.cellsY == 3u,
          "majorant cells per axis");

    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    size_t over = 0, points = 0;
    for (int i = 0; i < 200000; ++i) {
        const float3 p(v.boxMin.x + (v.boxMax.x - v.boxMin.x) * unit(random),
                       v.boxMin.y + (v.boxMax.y - v.boxMin.y) * unit(random),
                       v.boxMin.z + (v.boxMax.z - v.boxMin.z) * unit(random));
        const int x = std::clamp(int(std::floor((p.x - v.boxMin.x) / v.cellSize.x)), 0, int(v.cellsX) - 1);
        const int y = std::clamp(int(std::floor((p.y - v.boxMin.y) / v.cellSize.y)), 0, int(v.cellsY) - 1);
        const int z = std::clamp(int(std::floor((p.z - v.boxMin.z) / v.cellSize.z)), 0, int(v.cellsZ) - 1);
        const uint cell = (uint(z) * v.cellsY + uint(y)) * v.cellsX + uint(x);
        ++points;
        if (backend.volumeDensity(0, p) > backend.volumeMajorant(0, cell)) ++over;
    }
    // Along rays: every point of a DDA cell's part of the segment.
    size_t rayOver = 0, rayPoints = 0, cellsVisited = 0;
    std::normal_distribution<float> normal(0.0f, 1.0f);
    for (int i = 0; i < 2000; ++i) {
        const float3 origin(unit(random) * 3.0f - 1.5f, unit(random) * 3.0f - 1.5f, unit(random) * 3.0f - 1.5f);
        const float3 direction = normalize(float3(normal(random), normal(random), normal(random)));
        const VolumeSegment seg = volumeSegment(v, origin, direction, 0.0f, 100.0f);
        if (!seg.overlaps) continue;
        VolumeDda dda = volumeDda(v, seg, 100.0f);
        while (!dda.done) {
            ++cellsVisited;
            const float majorant = backend.volumeMajorant(0, volumeDdaCell(v, dda));
            const float end = volumeDdaCellEnd(dda);
            for (int k = 0; k <= 16; ++k) {
                const float t = dda.t + (end - dda.t) * (float(k) / 16.0f);
                ++rayPoints;
                if (backend.volumeDensity(0, seg.origin + seg.direction * t) > majorant) ++rayOver;
            }
            volumeDdaAdvance(v, dda);
        }
    }
    std::printf("majorant: %zu of %zu random points above, %zu of %zu ray points above (%zu cells)\n", over, points,
                rayOver, rayPoints, cellsVisited);
    Check(over == 0, "the majorant bounds lookups at random points");
    Check(rayOver == 0 && cellsVisited > 1000, "the majorant bounds lookups in the cells the DDA visits");
}

// A box of constant density, 64 voxels along x (0.05 apart), 9 x 9 across:
// the density is constant between voxel centres 0 and 63, so a ray along x
// at the box's centre from x = 0.5 to 3.0 crosses 2.5 units of it.
std::shared_ptr<const prism::volume::Grid> ConstantBox(float density)
{
    const std::array<int, 3> dims{64, 9, 9};
    std::vector<float> values(size_t(dims[0]) * dims[1] * dims[2], density);
    return prism::volume::DenseGrid(dims, values.data(), Scaled(0.05, 0.0, -0.2, -0.2));
}

struct Moments {
    double sum[3] = {0, 0, 0}, squares[3] = {0, 0, 0};
    void add(float3 v)
    {
        const float c[3] = {v.x, v.y, v.z};
        for (int i = 0; i < 3; ++i) {
            sum[i] += c[i];
            squares[i] += double(c[i]) * c[i];
        }
    }
    // Whether the mean is within 4 standard errors (and 0.2%) of `expected`.
    bool near(int i, double expected, int n) const
    {
        const double mean = sum[i] / n;
        const double error = std::sqrt(std::max(0.0, squares[i] / n - mean * mean) / n);
        return std::abs(mean - expected) <= 4.0 * error + 2e-3 * std::abs(expected) + 1e-6;
    }
    double mean(int i, int n) const { return sum[i] / n; }
};

void Homogeneous(TestBackend const& backend, const char* name, float3 pathWeight = float3(1.0f))
{
    const float3 sigmaA(0.2f, 0.1f, 0.05f), sigmaS(0.3f, 0.6f, 1.2f);
    const float3 sigmaT = sigmaA + sigmaS;
    const float3 origin(0.5f, 0.0f, 0.0f);
    // An unnormalised direction: the ray parameter is not the distance.
    const float3 direction(2.0f, 0.0f, 0.0f);
    const float tmin = 0.0f, tmax = 1.25f, length = 2.5f;
    const int n = 400000;
    const int bins = 5;
    Moments ratio, survival, scatter[bins];
    for (int i = 0; i < n; ++i) {
        const uint seed = hashUint(uint(i) * 2654435761u + 17u);
        bool capped = false;
        ratio.add(volumeTransmittance(backend, origin, direction, tmin, tmax, seed, capped));
        const VolumeFlight flight = volumeFlight(backend, origin, direction, tmin, tmax, hashUint(seed ^ 0xabcdefu),
                                                 pathWeight);
        survival.add(flight.collided ? float3(0.0f) : flight.weight);
        for (int b = 0; b < bins; ++b) {
            const float a = tmax * float(b) / bins, e = tmax * float(b + 1) / bins;
            scatter[b].add(flight.collided && flight.t >= a && flight.t < e ? flight.weight : float3(0.0f));
        }
    }
    bool ratioOk = true, survivalOk = true, scatterOk = true;
    for (int c = 0; c < 3; ++c) {
        if (!(volumeChannel(pathWeight, uint(c)) > 0.0f)) continue; // carries nothing
        const double st = volumeChannel(sigmaT, uint(c)), ss = volumeChannel(sigmaS, uint(c));
        const double expected = std::exp(-st * length);
        std::printf("%s channel %d: T %.5f ratio %.5f delta %.5f\n", name, c, expected, ratio.mean(c, n),
                    survival.mean(c, n));
        ratioOk = ratioOk && ratio.near(c, expected, n);
        survivalOk = survivalOk && survival.near(c, expected, n);
        for (int b = 0; b < bins; ++b) {
            const double a = length * b / bins, e = length * (b + 1) / bins;
            const double want = ss / st * (std::exp(-st * a) - std::exp(-st * e));
            scatterOk = scatterOk && scatter[b].near(c, want, n);
            if (!scatter[b].near(c, want, n))
                std::printf("  bin %d: scattering %.5f, expected %.5f\n", b, scatter[b].mean(c, n), want);
        }
    }
    Check(ratioOk, "ratio tracking's mean is the transmittance");
    Check(survivalOk, "delta tracking's survival weight is the transmittance");
    Check(scatterOk, "delta tracking's scattering weight per distance bin");
    Check(backend.caps == 0, "no walk reached the step limit");
    Check(backend.misses == 0, "no lookup above the majorant");
}

// The volumes of `placed`, each at its grid's own place.
TestBackend PlacedVolumes(std::vector<prism::volume::Placed> placed)
{
    auto set = std::make_shared<prism::volume::VolumeSet>();
    for (prism::volume::Placed& volume : placed) {
        volume.worldToIndex = prism::volume::WorldToIndex(*volume.grid, prism::Matrix4d());
        set->volumes.push_back(std::move(volume));
    }
    return TestBackend{CpuVolumes::Build(set)};
}

// sigma(value) = (sigmaA, sigmaS) * value^2 over [0, 1], one bound for all cells.
std::shared_ptr<const prism::volume::CoefficientTable> SquareTable(prism::volume::Grid const& grid, float3 sigmaA,
                                                                   float3 sigmaS)
{
    auto table = std::make_shared<prism::volume::CoefficientTable>();
    table->intervals = 1024;
    table->scale = 1024.0f;
    for (uint32_t i = 0; i <= table->intervals; ++i) {
        const float w = float(i) / table->scale * (float(i) / table->scale);
        for (float3 const& s : {sigmaA, sigmaS}) table->values.insert(table->values.end(), {s.x * w, s.y * w, s.z * w});
    }
    table->majorant.assign(grid.majorant.size(), maxComponent(sigmaA + sigmaS) * 1.000001f);
    return table;
}

void SquaredRamp()
{
    // Density x / 3.15 across the box: the squared field integrates to
    // (3^3 - 0.5^3) / (3 * 3.15^2) from x = 0.5 to 3.
    const std::array<int, 3> dims{64, 9, 9};
    std::vector<float> values;
    for (int i = 0; i < dims[0] * dims[1] * dims[2]; ++i) values.push_back(float(i % dims[0]) / 63.0f);
    prism::volume::Placed placed;
    placed.grid = prism::volume::DenseGrid(dims, values.data(), Scaled(0.05, 0.0, -0.2, -0.2));
    const float3 sigmaT(0.5f, 1.0f, 2.0f);
    placed.table = SquareTable(*placed.grid, sigmaT * 0.25f, sigmaT * 0.75f);
    const TestBackend backend = PlacedVolumes({placed});
    const int n = 200000;
    Moments ratio, survival;
    for (int i = 0; i < n; ++i) {
        const uint seed = hashUint(uint(i) * 2654435761u + 5u);
        bool capped = false;
        const float3 origin(0.5f, 0.0f, 0.0f), direction(1.0f, 0.0f, 0.0f);
        ratio.add(volumeTransmittance(backend, origin, direction, 0.0f, 2.5f, seed, capped));
        const VolumeFlight flight = volumeFlight(backend, origin, direction, 0.0f, 2.5f, hashUint(seed ^ 0xabcdefu),
                                                 float3(1.0f));
        survival.add(flight.collided ? float3(0.0f) : flight.weight);
    }
    const double depth = (27.0 - 0.125) / (3.0 * 3.15 * 3.15);
    bool ok = true;
    for (int c = 0; c < 3; ++c) {
        const double expected = std::exp(-double(volumeChannel(sigmaT, uint(c))) * depth);
        std::printf("squared ramp channel %d: T %.5f ratio %.5f delta %.5f\n", c, expected, ratio.mean(c, n),
                    survival.mean(c, n));
        ok = ok && ratio.near(c, expected, n) && survival.near(c, expected, n);
    }
    Check(ok, "the transmittance of a tabulated curve");
    Check(backend.misses == 0, "no lookup above the majorant (table)");
}

void Emission()
{
    const float3 radiance(0.5f, 1.0f, 2.0f), sigmaA(0.4f, 0.8f, 1.6f), medium(1.2f, 0.6f, 0.3f);
    const float3 origin(0.5f, 0.0f, 0.0f), direction(1.0f, 0.0f, 0.0f);
    const float length = 2.5f;
    prism::volume::Placed emitter;
    emitter.grid = ConstantBox(1.0f);
    emitter.sigmaA = {radiance.x, radiance.y, radiance.z};
    emitter.emission = true;
    prism::volume::Placed curve = emitter;
    curve.sigmaA = {};
    curve.table = SquareTable(*curve.grid, radiance, float3(0.0f));
    prism::volume::Placed absorber;
    absorber.grid = emitter.grid;
    absorber.sigmaA = {sigmaA.x, sigmaA.y, sigmaA.z};
    enum class Medium { None, Absorbing, Scattering };
    auto check = [&](char const* name, TestBackend const& backend, float3 sigma, Medium kind) {
        const int n = 200000;
        std::mt19937 random(11);
        std::uniform_real_distribution<float> unit(0.0f, 1.0f);
        const float3 around = kind == Medium::None ? float3(0.0f) : medium;
        const float3 shares = kind == Medium::Scattering ? float3(1.0f, 0.6f, 0.3f) : float3(0.0f);
        Moments emitted;
        for (int i = 0; i < n; ++i) {
            float end = length;
            if (kind == Medium::Scattering)
                end = min(end, -std::log(1.0f - unit(random)) / volumeChannel(medium, volumeHero(shares, unit(random))));
            bool capped = false;
            emitted.add(volumeEmission(backend, origin, direction, 0.0f, end, hashUint(uint(i) * 2654435761u + 3u), around,
                                       shares, capped));
        }
        bool ok = true;
        for (int c = 0; c < 3; ++c) {
            const double s = double(volumeChannel(sigma, uint(c))) + volumeChannel(around, uint(c));
            const double expected =
                volumeChannel(radiance, uint(c)) * (s > 0.0 ? (1.0 - std::exp(-s * length)) / s : double(length));
            std::printf("%s channel %d: %.5f, expected %.5f\n", name, c, emitted.mean(c, n), expected);
            ok = ok && emitted.near(c, expected, n);
        }
        Check(ok, name);
        Check(backend.misses == 0, "no lookup above the majorant (emission)");
    };
    const TestBackend alone = PlacedVolumes({emitter}), both = PlacedVolumes({emitter, absorber});
    Check(alone.volumeCount() == 0u && alone.volumeEmissionCount() == 1u && both.volumeCount() == 1u,
          "emission records follow the volumes'");
    check("emission alone", alone, float3(0.0f), Medium::None);
    check("emission of a table", PlacedVolumes({curve}), float3(0.0f), Medium::None);
    check("emission through absorption", both, sigmaA, Medium::None);
    check("emission in an absorbing medium", both, sigmaA, Medium::Absorbing);
    check("emission in a scattering medium", both, sigmaA, Medium::Scattering);
}

void HeroChoice()
{
    std::mt19937 random(5);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    bool uniform = true, supported = true;
    for (int i = 0; i < 100000; ++i) {
        const float u = unit(random) * 0.99999994f;
        const float3 f(unit(random), unit(random), unit(random)), density(unit(random), unit(random), unit(random));
        const float3 equal = volumeSelection(float3(unit(random) + 0.01f));
        const float3 a = volumeBalanced(f, density, equal), b = f / ((density.x + density.y + density.z) * (1.0f / 3.0f));
        uniform = uniform && volumeHero(equal, u) == min(uint(u * 3.0f), 2u) && a.x == b.x && a.y == b.y && a.z == b.z;
        const float3 weight(i & 1 ? unit(random) : 0.0f, i & 2 ? unit(random) : 0.0f, i & 4 ? unit(random) : 0.0f);
        if (maxComponent(weight) > 0.0f)
            supported = supported && volumeChannel(weight, volumeHero(volumeSelection(weight), u)) > 0.0f;
    }
    Check(uniform, "equal path weights give the uniform hero choice, exactly");
    Check(supported, "no hero channel of path weight 0");
}

// Paths scattering through white volumes from random weights: volumes neither
// raise nor lower the summed weight, over all their scatterings.
void SummedWeight()
{
    const std::array<int, 3> dims{24, 24, 24};
    std::vector<float> values;
    for (int i = 0; i < dims[0] * dims[1] * dims[2]; ++i) values.push_back(0.3f + 0.7f * float((i * 7919) % 101) / 100.0f);
    prism::volume::Placed dense, thin;
    dense.grid = prism::volume::DenseGrid(dims, values.data(), Scaled(0.1, 0.0, 0.0, 0.0));
    dense.sigmaS = {1.0f, 2.5f, 5.0f};
    thin.grid = dense.grid;
    thin.sigmaS = {4.0f, 1.0f, 0.2f};
    prism::volume::Placed curve;
    curve.grid = dense.grid;
    curve.table = SquareTable(*curve.grid, float3(0.0f), float3(1.0f, 2.5f, 5.0f));
    auto walk = [](char const* name, TestBackend const& backend) {
        std::mt19937 random(3);
        std::uniform_real_distribution<float> unit(0.0f, 1.0f);
        double worst = 0.0, largest = 0.0;
        int scatterings = 0, longest = 0;
        for (int i = 0; i < 50000; ++i) {
            float3 weight(1.0f);
            if (i % 2) weight = float3(unit(random), i % 4 == 1 ? 0.0f : unit(random), unit(random));
            const double start = double(weight.x) + weight.y + weight.z;
            if (!(start > 0.01)) continue;
            float3 position(1.15f), direction(0.0f, 0.0f, -1.0f);
            for (int n = 0; n < 1024; ++n) {
                const VolumeFlight flight = volumeFlight(backend, position, direction, 0.0f, 100.0f, uint(random()), weight);
                weight *= flight.weight;
                const double sum = double(weight.x) + weight.y + weight.z;
                worst = std::max(worst, std::abs(sum / start - 1.0));
                largest = std::max(largest, double(maxComponent(weight)) / start);
                if (!flight.collided) break;
                ++scatterings;
                longest = std::max(longest, n + 1);
                position = position + direction * flight.t;
                direction = sampleHenyeyGreenstein(direction, 0.5f, float2(unit(random), unit(random)));
            }
        }
        std::printf("summed weight, %s: %d scatterings, at most %d on a path, off by %.2g, largest channel %.4f of it\n",
                    name, scatterings, longest, worst, largest);
        Check(worst < 1e-4 && largest < 1.0001 && longest > 20, "the summed path weight through white volumes is constant");
        Check(backend.caps == 0 && backend.misses == 0, "no step limit or majorant miss (summed weight)");
    };
    walk("one volume", PlacedVolumes({dense}));
    walk("a table", PlacedVolumes({curve}));
    walk("two overlapping volumes", PlacedVolumes({dense, thin}));
}

} // namespace

int main()
{
    MajorantBounds();
    HeroChoice();
    SummedWeight();
    SquaredRamp();
    Emission();
    const float3 sigmaA(0.2f, 0.1f, 0.05f), sigmaS(0.3f, 0.6f, 1.2f);
    const TestBackend single{Volumes({ConstantBox(1.0f)}, {prism::Matrix4d()}, sigmaA, sigmaS)};
    Homogeneous(single, "one volume");
    Homogeneous(single, "one volume, unequal path weights", float3(0.05f, 1.0f, 0.3f));
    Homogeneous(single, "one volume, a path weight of 0", float3(1.0f, 0.0f, 0.2f));
    {
        prism::volume::Placed placed;
        placed.grid = ConstantBox(1.0f);
        placed.table = SquareTable(*placed.grid, sigmaA, sigmaS);
        Homogeneous(PlacedVolumes({placed}), "one volume with a table");
    }
    // Two volumes of half the density over the same box, the second through
    // a placement that moves its grid onto the first (another index space).
    const TestBackend overlapping{Volumes({ConstantBox(0.5f), ConstantBox(0.5f)},
                                          {prism::Matrix4d(), prism::Matrix4d()}, sigmaA, sigmaS)};
    Homogeneous(overlapping, "two half volumes");
    Homogeneous(overlapping, "two half volumes, unequal path weights", float3(1.0f, 0.3f, 0.05f));
    // A grid twice as fine (dx 0.025), scaled by 2 into the same place.
    {
        const std::array<int, 3> dims{64, 9, 9};
        std::vector<float> values(size_t(dims[0]) * dims[1] * dims[2], 0.5f);
        auto fine = prism::volume::DenseGrid(dims, values.data(), Scaled(0.025, 0.0, -0.1, -0.1));
        const TestBackend mixed{Volumes({ConstantBox(0.5f), fine}, {prism::Matrix4d(), Scaled(2.0, 0.0, 0.0, 0.0)},
                                        sigmaA, sigmaS)};
        Homogeneous(mixed, "half volume and a scaled half volume");
    }
    if (failures) return 1;
    std::printf("volume tracking: ok\n");
    return 0;
}
