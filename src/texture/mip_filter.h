#pragma once

// The filter of MIP levels: a texel is the average of the area it covers in
// the level above. That is two texels per axis for an even size, and three for
// an odd one (halved with floor), the outer two weighted by the part covered.
// The other channels of an image whose alpha cuts a surface out are weighted by
// that alpha too, so that the texels it removes do not colour the rest.

#include <cstdint>
#include <vector>

namespace prism::mip_filter {

// The texels [first, first + count) of the level above that a texel covers
// along one axis, and the weights of the outer and the middle one of three.
struct Span {
    uint32_t first = 0, count = 1;
    float left = 0.0f, middle = 0.0f, right = 0.0f;

    float weight(uint32_t i) const
    {
        if (count < 3) return count == 2 ? 0.5f : 1.0f;
        return i == 0 ? left : i == 1 ? middle : right;
    }
};

// The channel that a material's lookup returns as alpha, or -1.
constexpr int AlphaChannel(int channels) { return channels == 2 ? 1 : channels >= 4 ? 3 : -1; }

// `destination` is max(1, source / 2).
inline std::vector<Span> Spans(uint32_t source, uint32_t destination)
{
    std::vector<Span> spans(destination);
    for (uint32_t x = 0; x < destination; ++x) {
        Span &span = spans[x];
        if (source == destination) continue;
        span.first = 2 * x;
        span.count = source - 2 * destination + 2;
        if (span.count < 3) continue;
        span.left = float(destination - x) / float(source);
        span.right = float(x + 1) / float(source);
        // Exact in float (the outer sum is above a half), so constant images
        // of 0 and 1 keep their value.
        span.middle = 1.0f - (span.left + span.right);
    }
    return spans;
}

// The average of texel(i) over `span`.
template <typename Texel>
inline float Average(Span const &span, Texel const &texel)
{
    if (span.count == 1) return texel(span.first);
    if (span.count == 2) return texel(span.first) * 0.5f + texel(span.first + 1) * 0.5f;
    return (texel(span.first) * span.left + texel(span.first + 2) * span.right) + texel(span.first + 1) * span.middle;
}

// The average of texel(row, column) over the area of `rows` x `columns`.
template <typename Texel>
inline float Average(Span const &rows, Span const &columns, Texel const &texel)
{
    const uint32_t y = rows.first, x = columns.first;
    if (rows.count == 2 && columns.count == 2)
        return (texel(y, x) * 0.5f + texel(y, x + 1) * 0.5f) * 0.5f +
            (texel(y + 1, x) * 0.5f + texel(y + 1, x + 1) * 0.5f) * 0.5f;
    return Average(rows, [&](uint32_t row) {
        return Average(columns, [&](uint32_t column) { return texel(row, column); });
    });
}

} // namespace prism::mip_filter
