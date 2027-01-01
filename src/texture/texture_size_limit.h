#pragma once

// The texture size limit (prism:materials:textureSizeLimit): which mip level a
// texture starts from. One rule for every device, so that they render alike.

#include "core/internal_export.h"

#include <algorithm>

namespace prism {

// The finest mip level of a width x height image (levels halve, rounded down)
// whose larger side is at most `limit` texels; 0, the whole image, where it
// fits and with no limit (0 or less).
constexpr int FinestLevelWithin(int width, int height, int limit)
{
    if (limit <= 0) return 0;
    const int side = std::max(width, height);
    int level = 0;
    while ((side >> level) > limit) ++level;
    return level;
}

// The limit of the texture lookups of the materials the calling thread
// evaluates; 0: none. A CPU render sets it around its samples, so what reads
// textures outside of them (displacement, the domes) has none.
PRISM_INTERNAL_API void SetThreadTextureSizeLimit(int limit);
PRISM_INTERNAL_API int ThreadTextureSizeLimit();

// Sets the thread's limit while it lives.
class TextureSizeLimitScope {
public:
    explicit TextureSizeLimitScope(int limit) : m_previous(ThreadTextureSizeLimit())
    {
        if (limit != m_previous) SetThreadTextureSizeLimit(limit);
    }
    ~TextureSizeLimitScope() { SetThreadTextureSizeLimit(m_previous); }
    TextureSizeLimitScope(TextureSizeLimitScope const&) = delete;
    TextureSizeLimitScope& operator=(TextureSizeLimitScope const&) = delete;

private:
    int m_previous;
};

} // namespace prism
