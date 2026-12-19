// The approximate preview's upsamples: guided by the view's primary hits
// (UpsamplePreview) or by the preview's own (UpsamplePreviewSurfaces).

#include "preview_upsample.h"

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace prism::session {

namespace {

struct Guide {
    float position[3];
    float normal[3];
    uint32_t id;
};

Guide Decode(device::PrimaryGuide const &g)
{
    Guide d;
    for (int c = 0; c < 3; ++c) d.position[c] = g.position[c];
    d.id = g.id;
    float u = float(g.normal[0]) / 32767.0f, v = float(g.normal[1]) / 32767.0f;
    const float z = 1.0f - std::abs(u) - std::abs(v);
    if (z < 0.0f) {
        const float fu = (1.0f - std::abs(v)) * (u >= 0.0f ? 1.0f : -1.0f);
        const float fv = (1.0f - std::abs(u)) * (v >= 0.0f ? 1.0f : -1.0f);
        u = fu; v = fv;
    }
    const float length = std::sqrt(u * u + v * v + z * z);
    const float scale = length > 0.0f ? 1.0f / length : 0.0f;
    d.normal[0] = u * scale; d.normal[1] = v * scale; d.normal[2] = z * scale;
    return d;
}

// How far a preview pixel's guide agrees with an output pixel's, in [0, 1].
float GuideWeight(Guide const &p, Guide const &q)
{
    if (p.id != q.id) return 0.0f;
    if (p.id == ~0u) return 1.0f; // both see the background
    const float c = std::max(0.0f, p.normal[0] * q.normal[0] + p.normal[1] * q.normal[1] +
                                       p.normal[2] * q.normal[2]);
    if (c <= 0.0f) return 0.0f;
    const float c2 = c * c, c4 = c2 * c2;
    // The preview pixel's distance from the output pixel's tangent plane
    // against their distance: zero on a plane however steeply it is seen, and
    // large across a step (a fold or an overlap of the same object).
    const float d[3] = {q.position[0] - p.position[0], q.position[1] - p.position[1],
                        q.position[2] - p.position[2]};
    const float length2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
    float plane = 0.0f;
    if (length2 > 0.0f)
        plane = std::abs(p.normal[0] * d[0] + p.normal[1] * d[1] + p.normal[2] * d[2]) / std::sqrt(length2);
    constexpr float kPlaneSigma = 0.25f;
    const float r = plane / kPlaneSigma;
    return c4 * c4 * std::exp(-r * r); // cos^8
}

// The guide agreement above which a preview pixel shows the output pixel's
// surface (GuideWeight: cos^8 of 15 degrees is about 0.76).
constexpr float kAgree = 0.7f;

} // namespace

void UpsamplePreview(float const *preview, unsigned previewWidth, unsigned previewHeight,
                     device::PrimaryGuide const *guides, unsigned width, unsigned height, float *output)
{
    if (previewWidth == 0 || previewHeight == 0 || width == 0 || height == 0) return;
    const int pw = int(previewWidth), ph = int(previewHeight);
    // The view pixel of each preview column and row (rows top first).
    std::vector<unsigned> columns(previewWidth), rows(previewHeight);
    for (unsigned p = 0; p < previewWidth; ++p) columns[p] = PreviewSamplePixel(p, previewWidth, width);
    for (unsigned p = 0; p < previewHeight; ++p) rows[p] = PreviewSamplePixel(p, previewHeight, height);
    std::vector<Guide> sampled(size_t(previewWidth) * previewHeight);
    tbb::parallel_for(0, ph, [&](int py) {
        for (int px = 0; px < pw; ++px)
            sampled[size_t(py) * pw + px] = Decode(guides[size_t(rows[py]) * width + columns[px]]);
    });
    const float sx = float(previewWidth) / float(width), sy = float(previewHeight) / float(height);
    tbb::parallel_for(tbb::blocked_range<unsigned>(0u, height, 8u), [&](tbb::blocked_range<unsigned> const &range) {
        for (unsigned y = range.begin(); y != range.end(); ++y) {
            const int cy = int(std::floor((float(y) + 0.5f) * sy - 0.5f));
            float *dst = output + size_t(height - 1 - y) * width * 4;
            for (unsigned x = 0; x < width; ++x, dst += 4) {
                const Guide g = Decode(guides[size_t(y) * width + x]);
                const int cx = int(std::floor((float(x) + 0.5f) * sx - 0.5f));
                // radius 1: the 4x4 window (a bilinear footprint and its
                // ring); radius 3, sigma 1.5: the wider window.
                auto blend = [&](int lo, int hi, float sigma, float *sum) {
                    // The spatial Gaussian, separable: one weight per row and column.
                    const float inv = 1.0f / (2.0f * sigma * sigma);
                    float wx[8], wy[8];
                    const int x0 = std::max(cx + lo, 0), x1 = std::min(cx + hi, pw - 1);
                    const int y0 = std::max(cy + lo, 0), y1 = std::min(cy + hi, ph - 1);
                    for (int px = x0; px <= x1; ++px) {
                        const float dx = (float(x) - float(columns[px])) * sx;
                        wx[px - x0] = std::exp(-dx * dx * inv);
                    }
                    for (int py = y0; py <= y1; ++py) {
                        const float dy = (float(y) - float(rows[py])) * sy;
                        wy[py - y0] = std::exp(-dy * dy * inv);
                    }
                    float total = 0.0f;
                    for (int c = 0; c < 4; ++c) sum[c] = 0.0f;
                    for (int py = y0; py <= y1; ++py) {
                        float const *row = preview + size_t(ph - 1 - py) * pw * 4;
                        for (int px = x0; px <= x1; ++px) {
                            const float weight =
                                wx[px - x0] * wy[py - y0] * GuideWeight(g, sampled[size_t(py) * pw + px]);
                            if (!(weight > 0.0f)) continue;
                            float const *c = row + size_t(px) * 4;
                            for (int k = 0; k < 4; ++k) sum[k] += weight * c[k];
                            total += weight;
                        }
                    }
                    return total;
                };
                // Where the four nearest preview pixels all share the output
                // pixel's surface, plain bilinear: on a flat receiver the
                // guides agree on both sides of a shadow edge, and the wider
                // Gaussian would only blur it.
                {
                    const float fx = (float(x) + 0.5f) * sx - 0.5f, fy = (float(y) + 0.5f) * sy - 0.5f;
                    const float ax = std::clamp(fx - float(cx), 0.0f, 1.0f), ay = std::clamp(fy - float(cy), 0.0f, 1.0f);
                    float bilinear[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                    bool agree = true;
                    for (int j = 0; j <= 1 && agree; ++j)
                        for (int i = 0; i <= 1 && agree; ++i) {
                            const int px = std::clamp(cx + i, 0, pw - 1), py = std::clamp(cy + j, 0, ph - 1);
                            if (GuideWeight(g, sampled[size_t(py) * pw + px]) < kAgree) {
                                agree = false;
                                break;
                            }
                            const float weight = (i ? ax : 1.0f - ax) * (j ? ay : 1.0f - ay);
                            float const *c = preview + (size_t(ph - 1 - py) * pw + px) * 4;
                            for (int k = 0; k < 4; ++k) bilinear[k] += weight * c[k];
                        }
                    if (agree) {
                        std::copy_n(bilinear, 4, dst);
                        continue;
                    }
                }
                float sum[4];
                constexpr float kEnough = 1e-4f;
                float total = blend(-1, 2, 0.6f, sum);
                if (total < kEnough) total = blend(-3, 4, 1.5f, sum);
                if (!(total >= kEnough)) {
                    // The nearest preview pixel.
                    const int px = std::clamp(int(float(x) * sx), 0, pw - 1);
                    const int py = std::clamp(int(float(y) * sy), 0, ph - 1);
                    std::copy_n(preview + (size_t(ph - 1 - py) * pw + px) * 4, 4, dst);
                    continue;
                }
                for (int k = 0; k < 4; ++k) dst[k] = sum[k] / total;
            }
        }
    });
}

namespace {

// A preview pixel's primary hit as the surface upsample compares them.
struct SurfaceGuide {
    float position[3];
    float normal[3];
    uint32_t id;
};

// Two preview pixels show one surface: the same placement, normals less
// than a right angle apart, and each lying on the other's tangent plane
// within half their distance. Neighbouring samples of a curved surface pass
// up to normals 60 degrees apart; an overlap of one placement, a depth step
// or a 90 degree crease does not.
bool SameSurface(SurfaceGuide const &a, SurfaceGuide const &b)
{
    if (a.id != b.id) return false;
    if (a.id == ~0u) return true; // both see the background
    const float cosine = a.normal[0] * b.normal[0] + a.normal[1] * b.normal[1] + a.normal[2] * b.normal[2];
    if (!(cosine > 0.0f)) return false;
    const float d[3] = {b.position[0] - a.position[0], b.position[1] - a.position[1],
                        b.position[2] - a.position[2]};
    const float length2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
    if (!(length2 > 0.0f)) return true;
    const float pa = a.normal[0] * d[0] + a.normal[1] * d[1] + a.normal[2] * d[2];
    const float pb = b.normal[0] * d[0] + b.normal[1] * d[1] + b.normal[2] * d[2];
    constexpr float kPlane2 = 0.25f; // sin(30 degrees)^2
    return pa * pa <= kPlane2 * length2 && pb * pb <= kPlane2 * length2;
}

// The cell between preview pixels (cx, cy) and (cx + 1, cy + 1) has one
// surface when its four corners agree; else it has details.
struct SurfaceCell {
    uint8_t count = 1;      // the corners' surfaces
    uint32_t detail = 0;    // its SurfaceDetail when count > 1
};

// The 6x6 preview pixels around a cell with more than one surface (offsets
// -2 to 3 from its first corner, rows then columns): the corner surface each
// shows (kNoSurface: none of them), and the structure tensor of the
// surfaces' boundaries (xx, xy, yy) at the inner 4x4.
constexpr uint8_t kNoSurface = 4;
constexpr int kWindow = 6;
struct SurfaceDetail {
    uint8_t labels[kWindow * kWindow];
    float tensor[16][3];
    // A straight boundary between two surfaces (SurfaceLine): signed
    // distance nx * x + ny * y + offset from the first corner, positive on
    // the side of surface 0.
    bool straight = false;
    float line[3] = {};
};

// The window pixels of the cell's corners.
constexpr int kCornerTaps[4] = {2 * kWindow + 2, 2 * kWindow + 3, 3 * kWindow + 2, 3 * kWindow + 3};

// An output column's (or row's) place in the preview: its cell, the
// fraction across it, and the cubic B-spline weights of the inner window's
// four columns (which spread the tensor smoothly between output pixels).
struct SurfaceAxis {
    int cell = 0;
    int next = 0;
    float t = 0.0f;
    float w[4] = {};
};

std::vector<SurfaceAxis> SurfaceAxes(unsigned size, unsigned previewSize)
{
    std::vector<SurfaceAxis> axes(size);
    const float scale = float(previewSize) / float(size);
    const int last = int(previewSize) - 1;
    for (unsigned i = 0; i < size; ++i) {
        SurfaceAxis &a = axes[i];
        const float f = (float(i) + 0.5f) * scale - 0.5f;
        a.cell = std::clamp(int(std::floor(f)), 0, std::max(last - 1, 0));
        a.next = std::min(a.cell + 1, last);
        a.t = last > 0 ? std::clamp(f - float(a.cell), 0.0f, 1.0f) : 0.0f;
        const float t = a.t, t2 = t * t, t3 = t2 * t, u = 1.0f - t;
        a.w[0] = u * u * u / 6.0f;
        a.w[1] = (3.0f * t3 - 6.0f * t2 + 4.0f) / 6.0f;
        a.w[2] = (-3.0f * t3 + 3.0f * t2 + 3.0f * t + 1.0f) / 6.0f;
        a.w[3] = t3 / 6.0f;
    }
    return axes;
}

// The membership kernel's widths, in preview pixels: across a boundary
// narrow (a one-pixel-wide feature keeps the majority at its centre), along
// it wide where the boundary has one direction (the preview's stair steps
// average out into the line or curve they sample).
constexpr float kAcross = 0.55f;
constexpr float kAlong = 1.6f;

// A boundary between two surfaces that runs straight for a few preview
// pixels (the edge of a box, a wall, a horizon) is a line: its stair steps
// in the preview are fitted by total least squares through the midpoints of
// the neighbouring pixel pairs that straddle it, weighted by their distance
// from the cell. A shallow edge's steps are long, so a wide window is tried
// first, then a narrow one (near a corner, or along a curve). A fit is kept
// when the midpoints lie close to the line and the cell's corners fall on
// their own sides.
constexpr int kLineRadius = 12;
constexpr float kLineSigmas[2] = {6.0f, 2.5f};
constexpr int kLineRadii[2] = {12, 6};
constexpr float kLineResidual = 0.3f; // RMS distance of the midpoints, preview pixels

template <class At>
void FitSurfaceLine(At const &at, int cx, int cy, SurfaceGuide const &first, SurfaceGuide const &second,
                    uint8_t const *corner, SurfaceDetail &detail)
{
    constexpr int size = 2 * kLineRadius + 2;
    uint8_t side[size * size];
    for (int j = 0; j < size; ++j)
        for (int i = 0; i < size; ++i) {
            SurfaceGuide const &q = at(cx - kLineRadius + i, cy - kLineRadius + j);
            side[j * size + i] = &q == &first || SameSurface(q, first)     ? 0
                                 : &q == &second || SameSurface(q, second) ? 1
                                                                           : 2;
        }
    static constexpr float kCorner[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    for (int scale = 0; scale < 2; ++scale) {
        const int radius = kLineRadii[scale];
        const float inverse = 1.0f / (2.0f * kLineSigmas[scale] * kLineSigmas[scale]);
        double sw = 0.0, sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0, syy = 0.0;
        auto add = [&](float x, float y) {
            const float dx = x - 0.5f, dy = y - 0.5f;
            const double w = std::exp(-(dx * dx + dy * dy) * inverse);
            sw += w; sx += w * x; sy += w * y;
            sxx += w * x * x; sxy += w * x * y; syy += w * y * y;
        };
        for (int j = kLineRadius - radius; j <= kLineRadius + radius + 1; ++j)
            for (int i = kLineRadius - radius; i <= kLineRadius + radius + 1; ++i) {
                const uint8_t s = side[j * size + i];
                if (s == 2) continue;
                const float x = float(i - kLineRadius), y = float(j - kLineRadius);
                if (i + 1 <= kLineRadius + radius + 1 && side[j * size + i + 1] == 1 - s) add(x + 0.5f, y);
                if (j + 1 <= kLineRadius + radius + 1 && side[(j + 1) * size + i] == 1 - s) add(x, y + 0.5f);
            }
        if (sw < 2.0) continue;
        const double mx = sx / sw, my = sy / sw;
        const double cxx = sxx / sw - mx * mx, cxy = sxy / sw - mx * my, cyy = syy / sw - my * my;
        const double half = 0.5 * (cxx - cyy), root = std::sqrt(half * half + cxy * cxy);
        const double minor = 0.5 * (cxx + cyy) - root;
        if (!(minor < double(kLineResidual) * kLineResidual)) continue;
        // The normal: the eigenvector of the smaller eigenvalue.
        double nx, ny;
        if (cxx <= cyy) { nx = cyy - minor; ny = -cxy; } else { nx = -cxy; ny = cxx - minor; }
        const double length = std::sqrt(nx * nx + ny * ny);
        if (!(length > 0.0)) continue;
        nx /= length; ny /= length;
        double offset = -(nx * mx + ny * my);
        double balance = 0.0;
        for (int k = 0; k < 4; ++k) {
            const double d = nx * kCorner[k][0] + ny * kCorner[k][1] + offset;
            balance += corner[k] == 0 ? d : -d;
        }
        if (balance < 0.0) { nx = -nx; ny = -ny; offset = -offset; }
        bool sides = true;
        for (int k = 0; k < 4; ++k) {
            const double d = nx * kCorner[k][0] + ny * kCorner[k][1] + offset;
            if (corner[k] == 0 ? d < 0.0 : d > 0.0) sides = false;
        }
        if (!sides) continue;
        detail.straight = true;
        detail.line[0] = float(nx);
        detail.line[1] = float(ny);
        detail.line[2] = float(offset);
        return;
    }
}
} // namespace

void UpsamplePreviewSurfaces(float const *preview, ApproximateGuidePixel const *guides, unsigned previewWidth,
                             unsigned previewHeight, unsigned width, unsigned height, float *output)
{
    if (previewWidth == 0 || previewHeight == 0 || width == 0 || height == 0) return;
    const int pw = int(previewWidth), ph = int(previewHeight);
    std::vector<SurfaceGuide> surfaces(size_t(pw) * ph);
    tbb::parallel_for(0, ph, [&](int y) {
        for (int x = 0; x < pw; ++x) {
            ApproximateGuidePixel const &from = guides[size_t(y) * pw + x];
            SurfaceGuide &to = surfaces[size_t(y) * pw + x];
            for (int c = 0; c < 3; ++c) {
                to.position[c] = from.position[c];
                to.normal[c] = from.primaryNormal[c];
            }
            to.id = from.primaryInstance;
        }
    });
    auto at = [&](int x, int y) -> SurfaceGuide const & {
        return surfaces[size_t(std::clamp(y, 0, ph - 1)) * pw + std::clamp(x, 0, pw - 1)];
    };
    // The corners' surfaces: the first corner's is 0, each other corner
    // takes the surface of the first earlier corner it agrees with, else a
    // new one.
    const int cw = std::max(pw - 1, 1), ch = std::max(ph - 1, 1);
    std::vector<SurfaceCell> cells(size_t(cw) * ch);
    std::vector<uint8_t> cornerLabels(size_t(cw) * ch * 4, 0);
    tbb::parallel_for(0, ch, [&](int cy) {
        for (int cx = 0; cx < cw; ++cx) {
            SurfaceGuide const *corners[4] = {&at(cx, cy), &at(cx + 1, cy), &at(cx, cy + 1), &at(cx + 1, cy + 1)};
            uint8_t *labels = cornerLabels.data() + (size_t(cy) * cw + cx) * 4;
            uint8_t count = 1;
            for (int k = 1; k < 4; ++k) {
                labels[k] = kNoSurface;
                for (int m = 0; m < k; ++m)
                    if (SameSurface(*corners[k], *corners[m])) {
                        labels[k] = labels[m];
                        break;
                    }
                if (labels[k] == kNoSurface) labels[k] = count++;
            }
            cells[size_t(cy) * cw + cx].count = count;
        }
    });
    uint32_t detailCount = 0;
    for (SurfaceCell &cell : cells)
        if (cell.count > 1) cell.detail = detailCount++;
    std::vector<SurfaceDetail> details(detailCount);
    tbb::parallel_for(0, ch, [&](int cy) {
        for (int cx = 0; cx < cw; ++cx) {
            SurfaceCell const &cell = cells[size_t(cy) * cw + cx];
            if (cell.count == 1) continue;
            SurfaceDetail &detail = details[cell.detail];
            uint8_t const *corner = cornerLabels.data() + (size_t(cy) * cw + cx) * 4;
            SurfaceGuide const *corners[4] = {&at(cx, cy), &at(cx + 1, cy), &at(cx, cy + 1), &at(cx + 1, cy + 1)};
            bool none = false;
            for (int j = 0; j < kWindow; ++j)
                for (int i = 0; i < kWindow; ++i) {
                    uint8_t &label = detail.labels[j * kWindow + i];
                    label = kNoSurface;
                    SurfaceGuide const &q = at(cx - 2 + i, cy - 2 + j);
                    for (int m = 0; m < 4; ++m)
                        if (&q == corners[m] || SameSurface(q, *corners[m])) {
                            label = corner[m];
                            break;
                        }
                    none = none || label == kNoSurface;
                }
            for (int k = 0; k < 4; ++k) detail.labels[kCornerTaps[k]] = corner[k];
            // The structure tensor at the inner 4x4: the sum over the
            // surfaces (and the pixels of none) of the outer product of the
            // Sobel gradient of the surface's indicator.
            for (int j = 1; j <= 4; ++j)
                for (int i = 1; i <= 4; ++i) {
                    float *tensor = detail.tensor[(j - 1) * 4 + (i - 1)];
                    tensor[0] = tensor[1] = tensor[2] = 0.0f;
                    for (int k = 0; k <= int(kNoSurface); ++k) {
                        if (k >= cell.count && !(k == kNoSurface && none)) continue;
                        auto is = [&](int x, int y) {
                            return detail.labels[y * kWindow + x] == k ? 1.0f : 0.0f;
                        };
                        const float gx = (is(i + 1, j - 1) + 2.0f * is(i + 1, j) + is(i + 1, j + 1)) -
                                         (is(i - 1, j - 1) + 2.0f * is(i - 1, j) + is(i - 1, j + 1));
                        const float gy = (is(i - 1, j + 1) + 2.0f * is(i, j + 1) + is(i + 1, j + 1)) -
                                         (is(i - 1, j - 1) + 2.0f * is(i, j - 1) + is(i + 1, j - 1));
                        tensor[0] += gx * gx;
                        tensor[1] += gx * gy;
                        tensor[2] += gy * gy;
                    }
                }
            if (cell.count == 2) {
                SurfaceGuide const *other = nullptr;
                for (int k = 1; k < 4 && !other; ++k)
                    if (corner[k] == 1) other = corners[k];
                FitSurfaceLine(at, cx, cy, *corners[0], *other, corner, detail);
            }
        }
    });
    const std::vector<SurfaceAxis> columns = SurfaceAxes(width, previewWidth);
    const std::vector<SurfaceAxis> rows = SurfaceAxes(height, previewHeight);
    // The boundary between two surfaces is blended over one output pixel:
    // the membership's change per output pixel is its gradient (per preview
    // pixel) times the preview pixels per output pixel.
    const float stepX = float(previewWidth) / float(width), stepY = float(previewHeight) / float(height);
    tbb::parallel_for(tbb::blocked_range<unsigned>(0u, height, 4u), [&](tbb::blocked_range<unsigned> const &range) {
        for (unsigned y = range.begin(); y != range.end(); ++y) {
            SurfaceAxis const &ay = rows[y];
            float const *row0 = preview + size_t(ay.cell) * pw * 4;
            float const *row1 = preview + size_t(ay.next) * pw * 4;
            SurfaceCell const *cellRow = cells.data() + size_t(std::min(ay.cell, ch - 1)) * cw;
            float *dst = output + size_t(y) * width * 4;
            for (unsigned x = 0; x < width; ++x, dst += 4) {
                SurfaceAxis const &ax = columns[x];
                float const *p[4] = {row0 + size_t(ax.cell) * 4, row0 + size_t(ax.next) * 4,
                                     row1 + size_t(ax.cell) * 4, row1 + size_t(ax.next) * 4};
                const float b[4] = {(1.0f - ax.t) * (1.0f - ay.t), ax.t * (1.0f - ay.t), (1.0f - ax.t) * ay.t,
                                    ax.t * ay.t};
                SurfaceCell const &cell = cellRow[std::min(ax.cell, cw - 1)];
                if (cell.count <= 1) {
                    for (int c = 0; c < 4; ++c) dst[c] = b[0] * p[0][c] + b[1] * p[1][c] + b[2] * p[2][c] + b[3] * p[3][c];
                    continue;
                }
                SurfaceDetail const &detail = details[cell.detail];
                // A surface's colour: the bilinear weights of its corners
                // (a little more than zero, so a corner weighs in even on the
                // far edge of the cell).
                auto colour = [&](int label, float *out) {
                    float sum = 0.0f;
                    for (int c = 0; c < 4; ++c) out[c] = 0.0f;
                    for (int k = 0; k < 4; ++k) {
                        if (detail.labels[kCornerTaps[k]] != label) continue;
                        const float w = b[k] + 1e-4f;
                        for (int c = 0; c < 4; ++c) out[c] += w * p[k][c];
                        sum += w;
                    }
                    const float inverse = 1.0f / sum;
                    for (int c = 0; c < 4; ++c) out[c] *= inverse;
                };
                if (detail.straight) {
                    // The line's signed distance, in output pixels.
                    const float d = detail.line[0] * ax.t + detail.line[1] * ay.t + detail.line[2];
                    const float gxl = detail.line[0] * stepX, gyl = detail.line[1] * stepY;
                    const float alpha = std::clamp(0.5f + d / std::sqrt(gxl * gxl + gyl * gyl), 0.0f, 1.0f);
                    float first[4], other[4];
                    colour(0, first);
                    colour(1, other);
                    for (int c = 0; c < 4; ++c) dst[c] = alpha * first[c] + (1.0f - alpha) * other[c];
                    continue;
                }                // The boundary's direction: the principal axis of the
                // structure tensor, interpolated at the output pixel; its
                // coherence (0 at a corner, 1 along a line) sets how far the
                // kernel stretches along it.
                float txx = 0.0f, txy = 0.0f, tyy = 0.0f;
                for (int j = 0; j < 4; ++j)
                    for (int i = 0; i < 4; ++i) {
                        const float w = ax.w[i] * ay.w[j];
                        float const *tensor = detail.tensor[j * 4 + i];
                        txx += w * tensor[0];
                        txy += w * tensor[1];
                        tyy += w * tensor[2];
                    }
                const float half = 0.5f * (txx - tyy);
                const float root = std::sqrt(half * half + txy * txy);
                const float trace = txx + tyy;
                float nx = 1.0f, ny = 0.0f;
                if (root > 1e-6f) {
                    const float major = 0.5f * trace + root;
                    if (txx >= tyy) {
                        nx = major - tyy;
                        ny = txy;
                    } else {
                        nx = txy;
                        ny = major - txx;
                    }
                    const float inverse = 1.0f / std::sqrt(nx * nx + ny * ny);
                    nx *= inverse;
                    ny *= inverse;
                }
                const float coherence = trace > 0.0f ? 2.0f * root / trace : 0.0f;
                const float along = kAcross + (kAlong - kAcross) * coherence;
                const float inverseAlong = 1.0f / (along * along), inverseAcross = 1.0f / (kAcross * kAcross);
                // Each surface's membership: its share of the kernel's
                // weight, (1 - r^2 / 9)^3 of the Mahalanobis distance r, with
                // its gradient at the output pixel.
                float member[5] = {}, gx[5] = {}, gy[5] = {}, total = 0.0f;
                const float px = 2.0f + ax.t, py = 2.0f + ay.t;
                for (int j = 0; j < kWindow; ++j) {
                    const float dy = float(j) - py;
                    for (int i = 0; i < kWindow; ++i) {
                        const float dx = float(i) - px;
                        const float a = dx * -ny + dy * nx, c = dx * nx + dy * ny;
                        const float r2 = a * a * inverseAlong + c * c * inverseAcross;
                        if (r2 >= 9.0f) continue;
                        const float u = 1.0f - r2 * (1.0f / 9.0f);
                        const float w = u * u * u;
                        total += w;
                        const uint8_t label = detail.labels[j * kWindow + i];
                        if (label == kNoSurface) continue;
                        member[label] += w;
                        const float g = (2.0f / 3.0f) * u * u;
                        const float ga = g * a * inverseAlong, gc = g * c * inverseAcross;
                        gx[label] += ga * -ny + gc * nx;
                        gy[label] += ga * nx + gc * ny;
                    }
                }
                int best = 0, second = 1;
                if (member[1] > member[0]) std::swap(best, second);
                for (int k = 2; k < cell.count; ++k) {
                    if (member[k] > member[best]) {
                        second = best;
                        best = k;
                    } else if (member[k] > member[second]) {
                        second = k;
                    }
                }
                float first[4], other[4];
                colour(best, first);
                const float inverseTotal = total > 0.0f ? 1.0f / total : 0.0f;
                const float difference = (member[best] - member[second]) * inverseTotal;
                const float dx = (gx[best] - gx[second]) * inverseTotal * stepX;
                const float dy = (gy[best] - gy[second]) * inverseTotal * stepY;
                const float gradient = std::sqrt(dx * dx + dy * dy);
                const float alpha = gradient > 0.0f ? std::min(1.0f, 0.5f + difference / gradient) : 1.0f;
                if (alpha >= 1.0f) {
                    std::copy_n(first, 4, dst);
                    continue;
                }
                colour(second, other);
                for (int c = 0; c < 4; ++c) dst[c] = alpha * first[c] + (1.0f - alpha) * other[c];
            }
        }
    });
}

PreviewUpscale TmpPreviewUpscale()
{
    char const *value = std::getenv("PRISM_TMP_PREVIEW_UPSCALE");
    if (value && *value) {
        if (!std::strcmp(value, "guided")) return PreviewUpscale::Guided;
        if (!std::strcmp(value, "lowres")) return PreviewUpscale::LowRes;
        return PreviewUpscale::Bilinear;
    }
    // PRISM_TMP_PREVIEW_UPSAMPLE=1: the guided upsample, as before.
    char const *upsample = std::getenv("PRISM_TMP_PREVIEW_UPSAMPLE");
    if (upsample && *upsample && std::atoi(upsample) != 0) return PreviewUpscale::Guided;
    return PreviewUpscale::Bilinear;
}

void UpscalePreview(PreviewUpscale method, float const *preview, ApproximateGuidePixel const *guides,
                    unsigned previewWidth, unsigned previewHeight, unsigned width, unsigned height, float *output)
{
    auto const start = std::chrono::steady_clock::now();
    if (method == PreviewUpscale::LowRes)
        UpsamplePreviewSurfaces(preview, guides, previewWidth, previewHeight, width, height, output);
    // PRISM_TMP: PRISM_TMP_UPSCALE_TIMING=1 prints each upscale's cost.
    if (char const *timing = std::getenv("PRISM_TMP_UPSCALE_TIMING"); timing && *timing && *timing != '0') {
        const double total = 1000.0 * std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::fprintf(stderr, "TMPUPSCALE %d %ux%u view %ux%u total %.2f ms\n", int(method), previewWidth,
                     previewHeight, width, height, total);
    }
}

} // namespace prism::session
