// The channel bands of shaders/integrator/dispersion.h: each is a density that
// follows its clamped ACEScg colour matching function, integrates to 1, has no
// step a prism would show as a line in its spectrum and fades out at both ends;
// the wavelengths drawn have that density; and the channel weights average to 1
// with no more noise than the overlap of the bands leaves.
#include "integrator/cpp/hlsl_math.h"
#include "integrator/dispersion.h"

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

double Lobe(double l, double mu, double below, double above)
{
    const double t = (l - mu) / (l < mu ? below : above);
    return std::exp(-0.5 * t * t);
}

// The curves of tools/dispersion_bands.py at l (nm), not normalised.
double Curve(int channel, double l)
{
    static constexpr double kToAp1[3][3] = {{1.6410233797, -0.3248032942, -0.2364246952},
                                            {-0.6636628587, 1.6153315917, 0.0167563477},
                                            {0.0117218943, -0.0082844420, 0.9883948585}};
    const double x = 1.056 * Lobe(l, 599.8, 37.9, 31.0) + 0.362 * Lobe(l, 442.0, 16.0, 26.7) -
                     0.065 * Lobe(l, 501.1, 20.4, 26.2);
    const double y = 0.821 * Lobe(l, 568.8, 46.9, 40.5) + 0.286 * Lobe(l, 530.9, 16.3, 31.1);
    const double z = 1.217 * Lobe(l, 437.0, 11.8, 36.0) + 0.681 * Lobe(l, 459.0, 26.0, 13.8);
    return std::max(0.0, kToAp1[channel][0] * x + kToAp1[channel][1] * y + kToAp1[channel][2] * z);
}

// The band's density per nm at l (nm).
double Density(int channel, double l) { return dispersionBandPdf(uint(channel), float(l / 1000.0)) / 1000.0; }

void Band(int channel)
{
    const std::string name = std::string("channel ") + "RGB"[channel];
    constexpr int kFirst = 380, kLast = 780, kFine = 100; // nm, steps per nm
    double area = 0.0, peak = 0.0;
    for (int nm = kFirst; nm < kLast; ++nm) {
        area += Curve(channel, nm + 0.5);
        peak = std::max(peak, Curve(channel, nm));
    }
    peak /= area;

    // Against the curve, and between neighbouring nanometres. The curves
    // themselves change by up to 0.043 of their peak in one.
    double error = 0.0, jump = 0.0;
    int errorAt = 0, jumpAt = 0;
    for (int nm = kFirst; nm < kLast; ++nm) {
        const double here = Density(channel, nm);
        const double off = std::abs(here - Curve(channel, nm) / area) / peak;
        const double step = std::abs(Density(channel, nm + 1) - here) / peak;
        if (off > error) error = off, errorAt = nm;
        if (step > jump) jump = step, jumpAt = nm;
    }
    // The distribution at every fine step, by the midpoint rule.
    std::vector<double> below(1, 0.0);
    for (int i = 0; i < (kLast - kFirst) * kFine; ++i)
        below.push_back(below.back() + Density(channel, kFirst + (i + 0.5) / kFine) / kFine);
    const double integral = below.back();

    // The share of the density below the wavelength drawn at u is u.
    double worst = 0.0, former = 0.0;
    bool inside = true, ordered = true;
    constexpr int kDraws = 100000;
    for (int i = 0; i < kDraws; ++i) {
        const float u = (float(i) + 0.5f) / float(kDraws);
        const double l = 1000.0 * dispersionWavelength(uint(channel), u);
        inside = inside && Density(channel, l) > 0.0;
        ordered = ordered && l >= former;
        former = l;
        const double at = std::clamp((l - kFirst) * kFine, 0.0, double(below.size() - 2));
        const size_t cell = size_t(at);
        const double share = below[cell] + (below[cell + 1] - below[cell]) * (at - double(cell));
        worst = std::max(worst, std::abs(share - double(u)));
    }
    std::printf("%s: integral %.6f, largest error %.4f of the peak at %d nm, largest change in 1 nm %.4f at %d nm, "
                "drawn against density %.1e\n",
                name.c_str(), integral, error, errorAt, jump, jumpAt, worst);
    Check(std::abs(integral - 1.0) <= 1e-5, name + ": the density does not integrate to 1");
    Check(error <= 0.04, name + ": the density is off its colour matching function");
    Check(jump <= 0.05, name + ": the density jumps between neighbouring nanometres");
    Check(Density(channel, 400.5) <= 0.01 * peak && Density(channel, 699.5) <= 0.01 * peak,
          name + ": the band does not fade out at its ends");
    Check(inside, name + ": a wavelength drawn where the density is 0");
    Check(ordered, name + ": the wavelengths drawn do not grow with u");
    Check(worst <= 2e-5, name + ": the wavelengths drawn do not have the density");
    Check(Density(channel, 390.0) == 0.0 && Density(channel, 710.0) == 0.0, name + ": a density outside the band");
    for (const float u : {0.0f, 0x1.fffffep-1f}) {
        const float l = dispersionWavelength(uint(channel), u);
        const float3 w = dispersionWeights(uint(channel), l);
        Check(l >= 0.4f && l <= 0.7f, name + ": the first or last number draws no wavelength of the band");
        Check(std::abs(w.x + w.y + w.z - 3.0f) <= 1e-5f, name + ": the first or last number's weights");
    }
}

// The weights' mean and mean square over the paths' wavelengths.
void Weights()
{
    double mean[3] = {}, square[3] = {};
    constexpr int kDraws = 100000;
    for (uint channel = 0u; channel < 3u; ++channel) {
        for (int i = 0; i < kDraws; ++i) {
            const float l = dispersionWavelength(channel, (float(i) + 0.5f) / float(kDraws));
            const float3 w = dispersionWeights(channel, l);
            const double values[3] = {w.x, w.y, w.z};
            for (int k = 0; k < 3; ++k) {
                mean[k] += values[k] / (3.0 * kDraws);
                square[k] += values[k] * values[k] / (3.0 * kDraws);
            }
        }
    }
    for (int k = 0; k < 3; ++k) {
        const std::string name = std::string("channel ") + "RGB"[k];
        std::printf("%s: mean weight %.6f, mean square %.4f\n", name.c_str(), mean[k], square[k]);
        Check(std::abs(mean[k] - 1.0) <= 1e-4, name + ": the weights do not average to 1");
        Check(square[k] <= 2.65, name + ": the weights are noisier than the bands' overlap allows");
    }
}

} // namespace

int main()
{
    for (int channel = 0; channel < 3; ++channel) Band(channel);
    Weights();
    if (failures) return 1;
    std::printf("dispersion ok\n");
    return 0;
}
