#pragma once

// Adaptive sampling: a pixel stops receiving samples once its estimated error
// falls below a threshold. The error is a two-buffer estimate: the difference
// between the mean of all samples and the mean of the even-numbered ones, relative to the square root of the mean. A pixel stays
// active while it or a neighbor in its 3x3 window is not converged, and a
// converged pixel never becomes active again, so every active pixel has the
// same sample count (and sampler index).

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_reduce.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <vector>

namespace prism::device {

struct AdaptiveSettings {
    float threshold = 0.0f; // 0 disables adaptive sampling
    int minSamples = 16;    // samples before the first convergence check
    int step = 8;           // samples between checks

    bool Enabled() const { return threshold > 0.0f; }
    // Whether to check convergence once `samples` samples are accumulated.
    bool CheckAfter(int samples) const
    {
        return Enabled() && samples >= minSamples && (samples - minSamples) % step == 0;
    }
};

// Error of a pixel from the RGB sums of all its samples and of its
// even-numbered samples (0, 2, 4, ...), after `samples` samples. Values are
// measured relative to `scale`, the image's brightness (ImageScale), so a
// threshold means the same at any exposure.
inline float AdaptiveError(const float sum[3], const float evenSum[3], int samples, float scale = 1.0f)
{
    const float inverse = 1.0f / (float(samples) * scale);
    const float halfInverse = 1.0f / (float((samples + 1) / 2) * scale);
    float difference = 0.0f, mean = 0.0f;
    for (int c = 0; c < 3; ++c) {
        difference += std::abs(sum[c] * inverse - evenSum[c] * halfInverse);
        mean += sum[c] * inverse;
    }
    return difference / (0.0001f + std::sqrt(std::max(0.0f, mean)));
}

// The same with the shadows of shadow catchers in the coverage: of the pixel
// over a background of the image's brightness. The sums are RGBA,
// premultiplied.
inline float AdaptiveErrorOver(const float sum[4], const float evenSum[4], int samples, float scale)
{
    const float behind = (float(samples) - sum[3]) * scale;
    const float evenBehind = (float((samples + 1) / 2) - evenSum[3]) * scale;
    const float over[3] = {sum[0] + behind, sum[1] + behind, sum[2] + behind};
    const float evenOver[3] = {evenSum[0] + evenBehind, evenSum[1] + evenBehind, evenSum[2] + evenBehind};
    return AdaptiveError(over, evenOver, samples, scale);
}

// The image's brightness for AdaptiveError: the mean over all pixels of
// meanRgbSum(pixel), the sum of a pixel's mean RGB components.
template <typename MeanRgbSum>
float ImageScale(size_t pixels, MeanRgbSum&& meanRgbSum)
{
    double total = 0.0;
    for (size_t p = 0; p < pixels; ++p) total += meanRgbSum(p);
    const double scale = pixels ? total / double(pixels) / 3.0 : 0.0;
    return scale > 0.0 && std::isfinite(scale) ? float(scale) : 1.0f;
}

// Per-pixel active flags of a width x height image, top row first.
class ActivePixels {
public:
    void Reset(unsigned width, unsigned height)
    {
        m_width = width;
        m_height = height;
        m_active.assign(size_t(width) * height, 1);
        m_count = m_active.size();
    }

    bool Active(size_t pixel) const { return m_active.empty() || m_active[pixel] != 0; }
    size_t Count() const { return m_count; }
    uint8_t const* Mask() const { return m_active.data(); }

    // Deactivates converged pixels; error(pixel) is evaluated for active
    // pixels only (from several threads: it must only read). Returns the
    // number of pixels still active. Rows run in parallel: the first pass
    // reads only the flags before the update, the second only the first's
    // results and each pixel's own flag, so the flags and the (integer)
    // count are those of a serial scan.
    template <typename Error>
    size_t Update(float threshold, Error&& error)
    {
        std::vector<uint8_t> unconverged(m_active.size(), 0);
        const tbb::blocked_range<unsigned> rows(0, m_height);
        tbb::parallel_for(rows, [&](tbb::blocked_range<unsigned> const& range) {
            for (unsigned y = range.begin(); y != range.end(); ++y)
                for (size_t p = size_t(y) * m_width, end = p + m_width; p < end; ++p)
                    unconverged[p] = m_active[p] && !(error(p) < threshold);
        });
        m_count = tbb::parallel_reduce(rows, size_t(0),
            [&](tbb::blocked_range<unsigned> const& range, size_t count) {
                for (unsigned y = range.begin(); y != range.end(); ++y)
                    for (unsigned x = 0; x < m_width; ++x) {
                        const size_t p = size_t(y) * m_width + x;
                        if (!m_active[p]) continue;
                        bool keep = false;
                        for (unsigned ny = y > 0 ? y - 1 : 0; !keep && ny <= std::min(y + 1, m_height - 1); ++ny)
                            for (unsigned nx = x > 0 ? x - 1 : 0; !keep && nx <= std::min(x + 1, m_width - 1); ++nx)
                                keep = unconverged[size_t(ny) * m_width + nx] != 0;
                        m_active[p] = keep;
                        count += keep;
                    }
                return count;
            },
            [](size_t a, size_t b) { return a + b; });
        return m_count;
    }

private:
    unsigned m_width = 0, m_height = 0;
    std::vector<uint8_t> m_active;
    size_t m_count = 0;
};

} // namespace prism::device
