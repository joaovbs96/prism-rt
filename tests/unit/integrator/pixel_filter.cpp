// The pixel filter (shaders/integrator/pixel_filter.h): the positions the
// camera samples are drawn at follow Blackman-Harris (mean, variance, range,
// density) and stay stratified, the box filter's are the plain position in the
// pixel, and the caustic pass's choice of a pixel for a film position is the
// other way round of the camera's: the same densities, whose sum is its weight.
#include "integrator/cpp/hlsl_math.h"
#include "integrator/pixel_filter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int failures = 0;

void Check(bool ok, std::string const& what)
{
    if (ok) return;
    std::printf("FAILED: %s\n", what.c_str());
    ++failures;
}

void Near(double value, double expected, double tolerance, std::string const& what)
{
    Check(std::abs(value - expected) <= tolerance,
          what + ": " + std::to_string(value) + ", expected " + std::to_string(expected));
}

constexpr double kWidth = kBlackmanHarrisWidth;
constexpr double kTwoPi = 6.283185307179586;
// The window's coefficients as published.
constexpr double kA[4] = {0.35875, 0.48829, 0.14128, 0.01168};

double Density(double x)
{
    double sum = 0.0;
    for (int i = 0; i < 4; ++i) sum += kA[i] * std::cos(kTwoPi * i * x / kWidth);
    return sum / (kA[0] * kWidth);
}

// The share of the filter below x.
double Share(double x)
{
    double sum = kA[0] * (x + 0.5 * kWidth);
    for (int i = 1; i < 4; ++i) sum += kA[i] * kWidth / (kTwoPi * i) * std::sin(kTwoPi * i * x / kWidth);
    return sum / (kA[0] * kWidth);
}

// Evenly spaced u: the middles of kCount strata.
constexpr int kCount = 1 << 22;
float Stratum(int i, int count) { return (float(i) + 0.5f) / float(count); }

void Positions()
{
    double mean = 0.0, variance = 0.0, worst = 0.0;
    float previous = -2.0f, largestStepBack = 0.0f;
    // Shares of the samples in bins of 1/32 pixel.
    constexpr int kBins = 96;
    std::vector<double> bins(kBins);
    for (int i = 0; i < kCount; ++i) {
        const float u = Stratum(i, kCount);
        const float x = sampleBlackmanHarris(u);
        largestStepBack = std::max(largestStepBack, previous - x);
        previous = x;
        mean += x;
        variance += double(x) * x;
        worst = std::max(worst, std::abs(Share(x) - u));
        bins[size_t(std::clamp(int((x + 1.5f) * 32.0f), 0, kBins - 1))] += 1.0;
    }
    Near(mean / kCount, 0.0, 1e-5, "the mean position is the pixel's centre");
    double expected = 0.0;
    for (int i = 0; i < 3000; ++i) {
        const double x = -1.5 + (i + 0.5) / 1000.0;
        expected += Density(x) * x * x / 1000.0;
    }
    Near(variance / kCount, expected, 1e-4, "the variance is the filter's");
    Check(worst < 2e-5, "the share of the filter below a position is its u, largest error " + std::to_string(worst));
    // The strides of u are near a float's here: only rounding may step back.
    Check(largestStepBack < 1e-6f, "positions grow with u, largest step back " + std::to_string(largestStepBack));
    // The largest u below 1.
    Near(sampleBlackmanHarris(0.0f), -1.5, 1e-6, "the first position");
    Near(sampleBlackmanHarris(0.99999994f), 1.5, 0.05, "the last position");
    Check(sampleBlackmanHarris(0.99999994f) <= 1.5f, "no position outside the filter");
    Near(sampleBlackmanHarris(0.5f), 0.0, 1e-6, "the median is the pixel's centre");
    double density = 0.0;
    for (int bin = 0; bin < kBins; ++bin) {
        const double low = -1.5 + bin / 32.0;
        density = std::max(density, std::abs(bins[size_t(bin)] / kCount - (Share(low + 1.0 / 32.0) - Share(low))) * 32.0);
    }
    Check(density < 5e-4, "the density of the positions is the filter's, largest error " + std::to_string(density));
    for (float x = -1.5f; x <= 1.5f; x += 0.01f)
        if (std::abs(blackmanHarris(x) - Density(x)) > 1e-6) {
            Check(false, "blackmanHarris at " + std::to_string(x));
            break;
        }
}

// One u in each of n equal parts gives one position in each part of the
// filter's area, so that stratified numbers give stratified positions.
void Strata()
{
    for (int n : {4, 16, 256, 1024}) {
        bool kept = true;
        for (int i = 0; i < n; ++i)
            for (float inside : {0.05f, 0.5f, 0.95f}) {
                const double share = Share(sampleBlackmanHarris((float(i) + inside) / float(n))) * n;
                kept &= share > i && share < i + 1;
            }
        Check(kept, "strata of 1/" + std::to_string(n));
    }
}

void Box()
{
    bool same = true;
    for (uint x : {0u, 1u, 7u, 1919u, 16383u})
        for (int i = 0; i < 1000; ++i) {
            const float u = Stratum(i, 1000);
            same &= pixelSamplePosition(kPixelFilterBox, x, u) == float(x) + u;
        }
    Check(same, "a box sample is the pixel plus u");
    Near(pixelSamplePosition(kPixelFilterBlackmanHarris, 7u, 0.5f), 7.5, 1e-6, "a filtered sample around the centre");
}

void PickedPixels()
{
    constexpr int kSteps = 1 << 16;
    double mean = 0.0;
    constexpr int kPositions = 64;
    for (int p = 0; p < kPositions; ++p) {
        const float position = 10.0f + Stratum(p, kPositions);
        const float middle = 10.5f;
        double sum = 0.0;
        for (int k = -1; k <= 1; ++k) sum += Density(position - (middle + k));
        int count[3] = {};
        bool known = true, weights = true;
        for (int i = 0; i < kSteps; ++i) {
            const FilteredPixel r = pickFilteredPixel(position, Stratum(i, kSteps));
            const int k = int(std::lround(r.centre - middle));
            known &= k >= -1 && k <= 1 && r.centre == middle + float(k);
            weights &= std::abs(r.weight - sum) < 2e-6;
            if (known) ++count[k + 1];
        }
        const std::string at = " at " + std::to_string(position);
        Check(known, "one of the three pixels around" + at);
        Check(weights, "the weight is the sum of the densities" + at);
        for (int k = -1; k <= 1; ++k)
            Near(double(count[k + 1]) / kSteps, Density(position - (middle + k)) / sum, 1e-3,
                 "how often pixel " + std::to_string(k) + " is picked" + at);
        mean += sum / kPositions;
    }
    // The pass neither brightens nor darkens an even area.
    Near(mean, 1.0, 1e-9, "the mean weight over a pixel");
    // At the border the neighbour outside the image is picked too, and its
    // light is dropped by the caller, as no camera sample stands for it.
    Check(pickFilteredPixel(0.1f, 0.999f).centre == -0.5f, "a neighbour outside the image");
}

// The density of all pixels' camera samples at a film position, measured from
// the positions, is the weight of the caustic pass there: the two estimate
// the same image without a step between them.
void CameraAndCausticAgree()
{
    constexpr int kBins = 32;
    std::vector<double> bins(kBins);
    for (int i = 0; i < kCount; ++i) {
        const float x = sampleBlackmanHarris(Stratum(i, kCount)) + 0.5f;
        bins[size_t(std::clamp(int((x - std::floor(x)) * kBins), 0, kBins - 1))] += double(kBins) / kCount;
    }
    double worst = 0.0;
    for (int bin = 0; bin < kBins; ++bin) {
        double weight = 0.0;
        for (int i = 0; i < 64; ++i)
            weight += pickFilteredPixel(float((bin + Stratum(i, 64)) / kBins), 0.5f).weight / 64.0;
        worst = std::max(worst, std::abs(bins[size_t(bin)] - weight));
    }
    std::printf("camera density against caustic weight: largest difference %.6f\n", worst);
    Check(worst < 5e-4, "the camera's density is the caustic pass's weight, largest difference " + std::to_string(worst));
}

} // namespace

int main()
{
    Positions();
    Strata();
    Box();
    PickedPixels();
    CameraAndCausticAgree();
    if (failures == 0) std::printf("pixel filter: ok\n");
    return failures == 0 ? 0 : 1;
}
