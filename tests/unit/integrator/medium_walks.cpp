// The channel choice and the Russian roulette of random walks in media
// (shaders/integrator/media.h): channels are picked in proportion to the
// path's weights, the balanced weights keep the expected light of each channel
// and never let the sum of the weights grow, and the survival thins long walks
// out without raising the weights before kLongWalkEvents.
#include "integrator/cpp/hlsl_math.h"
#include "integrator/path_tracer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <string>

namespace {

int failures = 0;

void Check(bool ok, std::string const& what)
{
    if (ok) return;
    std::printf("FAILED: %s\n", what.c_str());
    ++failures;
}

float Sum(float3 v) { return std::abs(v.x) + std::abs(v.y) + std::abs(v.z); }

bool Finite(float3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// How often each channel is picked over an even grid of u.
void Choice()
{
    const float3 weights[] = {float3(1, 1, 1), float3(0, 0, 0), float3(3, 1, 0), float3(0, 2, 5), float3(0, 0, 0.1f),
                              float3(0, 7, 0), float3(1e-20f, 1e-20f, 3e-20f), float3(-1, 2, 1), float3(0.7f, 0.2f, 1e-3f)};
    for (float3 const& w : weights) {
        const float3 shares = channelShares(w);
        const std::string name = std::to_string(w.x) + " " + std::to_string(w.y) + " " + std::to_string(w.z);
        const int n = 1 << 20;
        int count[3] = {};
        for (int i = 0; i < n; ++i) ++count[pickChannel(shares, (float(i) + 0.5f) / float(n))];
        for (uint c = 0; c < 3; ++c) {
            const float share = component(shares, c) / Sum(shares);
            const float weight = Sum(w) > 0.0f ? std::abs(component(w, c)) / Sum(w) : 1.0f / 3.0f;
            Check(std::abs(share - weight) < 1e-5f, "share of channel " + std::to_string(c) + " for " + name);
            Check(std::abs(double(count[c]) / n - weight) < 1e-5, "picks of channel " + std::to_string(c) + " for " + name);
        }
        for (float u : {0.0f, 1.0f - std::ldexp(1.0f, -24)})
            Check(component(shares, pickChannel(shares, u)) > 0.0f, "a channel of share 0 at an end of u for " + name);
    }
}

// One flight of a random medium from a random weight: scattering or reaching a boundary.
void Weights()
{
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    auto power = [&](float low, float high) { return std::pow(10.0f, low + (high - low) * unit(rng)); };
    float largestScatter = 0.0f, largestReach = 0.0f, smallestReach = 2.0f;
    for (int i = 0; i < 2000000; ++i) {
        float3 weight, sigmaT, sigmaS;
        for (float3* v : {&weight, &sigmaT}) {
            const bool isWeight = v == &weight;
            *v = float3(power(isWeight ? -35.0f : -3.0f, 2.0f), power(isWeight ? -8.0f : -3.0f, 2.0f), power(-3.0f, 2.0f));
        }
        if (unit(rng) < 0.2f) weight.y = 0.0f;
        if (unit(rng) < 0.1f) sigmaT.z = 0.0f;
        const float3 albedo = float3(1.0f, unit(rng) < 0.3f ? 0.0f : unit(rng), unit(rng));
        sigmaS = sigmaT * albedo;
        const float3 shares = channelShares(weight);
        const float u = i % 16 == 0 ? 0.0f : std::min(unit(rng), 1.0f - std::ldexp(1.0f, -24));
        const float extinction = component(sigmaT, pickChannel(shares, u));
        const float distance = extinction > 0.0f ? -std::log(1.0f - std::min(unit(rng), 1.0f - std::ldexp(1.0f, -24))) / extinction : 10.0f;
        const float3 transmittance = exp(-sigmaT * distance);
        const float scatter = channelMean(sigmaT * transmittance, shares), reach = channelMean(transmittance, shares);
        if (scatter > 0.0f) {
            const float3 after = weight * (sigmaS * transmittance / scatter);
            Check(Finite(after), "a scattering weight is not finite");
            largestScatter = std::max(largestScatter, Sum(after) / Sum(weight));
        }
        if (reach > 0.0f) {
            const float3 after = weight * (transmittance / reach);
            Check(Finite(after), "a boundary weight is not finite");
            largestReach = std::max(largestReach, Sum(after) / Sum(weight));
            smallestReach = std::min(smallestReach, Sum(after) / Sum(weight));
        }
        if (failures > 20) return;
    }
    std::printf("sum of the weights after a flight over before: scattering at most %.6f, boundary %.6f to %.6f\n",
                largestScatter, smallestReach, largestReach);
    Check(largestScatter < 1.00001f, "a scattering event raised the sum of the weights");
    Check(largestReach < 1.00001f && smallestReach > 0.99999f, "a boundary changed the sum of the weights");
}

// The flight's expected weight in each channel, over the pick and the distance.
void Expectation()
{
    const float3 weight(0.2f, 1.0f, 3.0f), sigmaT(0.5f, 2.0f, 9.0f), sigmaS(0.5f, 1.0f, 0.0f);
    const float3 shares = channelShares(weight);
    const float boundary = 0.6f;
    const int n = 200000;
    double light[3] = {};
    for (uint k = 0; k < 3; ++k) {
        const double pick = component(shares, k) / Sum(shares), rate = component(sigmaT, k);
        for (int i = 0; i <= n; ++i) {
            const bool end = i == n;
            const float s = end ? boundary : float((i + 0.5) / n * boundary);
            const double p = pick * std::exp(-rate * s) * (end ? 1.0 : rate * boundary / n);
            const float3 transmittance = exp(-sigmaT * s);
            const float3 factor = end ? transmittance / channelMean(transmittance, shares)
                                      : sigmaS * transmittance / channelMean(sigmaT * transmittance, shares);
            for (uint c = 0; c < 3; ++c) light[c] += p * component(weight * factor, c);
        }
    }
    for (uint c = 0; c < 3; ++c) {
        const double through = std::exp(-double(component(sigmaT, c)) * boundary);
        const double expected = component(weight, c) *
                                (through + component(sigmaS, c) / component(sigmaT, c) * (1.0 - through));
        Check(std::abs(light[c] - expected) < 1e-4 * expected, "expected light of channel " + std::to_string(c));
    }
}

void Roulette()
{
    Check(walkSurvival(float3(1, 0.5f, 0), 9) == 1.0f, "a weight of 1 is ended");
    Check(walkSurvival(float3(0.1f, 3, 0), kLongWalkEvents) == 1.0f, "a weight above 1 is ended");
    Check(walkSurvival(float3(0.2f, 0.5f, 0.3f), 9) == 0.5f, "the survival is not the largest weight");
    Check(walkSurvival(float3(0, 0, 0), 9) == 0.05f, "the survival's lower bound");
    double alive = 1.0;
    for (int event = kLongWalkEvents + 1; event <= kMaxVolumeEvents; ++event) {
        alive *= walkSurvival(float3(1, 1, 1), event);
        if (event % 1000 == 0 || event == kMaxVolumeEvents)
            Check(std::abs(alive * event / kLongWalkEvents - 1.0) < 1e-3, "walks left after event " + std::to_string(event));
    }
}

} // namespace

int main()
{
    Choice();
    Weights();
    Expectation();
    Roulette();
    if (!failures) std::printf("medium walks: ok\n");
    return failures ? 1 : 0;
}
