// The sizes of an image's mip levels (src/device/gpu/texture_streaming.h), the
// texture size limit (texture/texture_size_limit.h) and the texture budget
// (texture_budget.h). No GPU needed.

#include "device/gpu/texture_budget.h"
#include "device/gpu/texture_streaming.h"
#include "texture/texture_size_limit.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace prism::device::gpu;

namespace {

int failures = 0;

void check(bool condition, std::string const& what)
{
    if (condition) return;
    std::cerr << "FAILED: " << what << '\n';
    ++failures;
}

// A square RGBA8 image with the full chain and a 128-texel tail.
StreamedImage Square(uint32_t size)
{
    StreamedImage image;
    image.width = image.height = size;
    image.levels = 1;
    for (uint32_t s = size; s > 1; s /= 2) ++image.levels;
    image.texelBytes = 4;
    image.tailLevel = TailLevel(size, size, image.levels, 128);
    return image;
}

} // namespace

int main()
{
    // Tails and level sizes.
    check(TailLevel(4096, 4096, 13, 128) == 5, "tail of a 4K image");
    check(TailLevel(4096, 1024, 13, 128) == 5, "tail of a wide image (larger side)");
    check(TailLevel(100, 50, 7, 128) == 0, "small images are their own tail");
    const StreamedImage k1 = Square(1024); // levels 11, tail 3 (128)
    check(k1.levels == 11 && k1.tailLevel == 3, "1K image levels and tail");
    check(StreamedLevelBytes(k1, 0) == 1024ull * 1024 * 4 && StreamedLevelBytes(k1, 10) == 4, "level bytes");
    check(StreamedBytes(k1, 3) == StreamedBytes(k1, 4) + StreamedLevelBytes(k1, 3), "range bytes");
    check(LoadedSize(4096, 1024, 0) == 0 && LoadedSize(4096, 1024, 2) == (1024u | 256u << 16), "the loaded size");
    check(LoadedSize(4096, 2, 3) == (512u | 1u << 16), "a loaded side is at least 1");
    check(LoadedSize(65536, 131071, 1) == (32768u | 65535u << 16), "the largest sides");

    // Scene buffers share the device-local budget with the textures: they go
    // there only when the remaining texture budget still fits after them.
    {
        constexpr uint64_t MiB = 1ull << 20;
        check(SceneBuffersFit(10000 * MiB, 5000 * MiB, 0, 1500 * MiB, 1500 * MiB), "buffers that leave the texture budget");
        check(!SceneBuffersFit(10000 * MiB, 5000 * MiB, 0, 3000 * MiB, 2500 * MiB), "buffers that would squeeze textures");
        check(SceneBuffersFit(10000 * MiB, 5000 * MiB, 4000 * MiB, 4000 * MiB, 4000 * MiB),
              "resident textures count in the usage, not twice");
        check(SceneBuffersFit(1000 * MiB, 512 * MiB, 0, 400 * MiB, 0), "an explicit texture budget reserves only itself");
        check(!SceneBuffersFit(1000 * MiB, 512 * MiB, 0, 400 * MiB, 100 * MiB), "the structures count too");
        check(RemainingTextureBudget(512 * MiB, 200 * MiB) == 312 * MiB && RemainingTextureBudget(512 * MiB, 600 * MiB) == 0,
              "the texture budget less what is resident");
    }

    // Loads that run out of memory are made again within less.
    {
        struct Card {
            uint64_t free, wants; // bytes it can give, and that the scene's images take whole
            TextureLoad otherwise = TextureLoad::Done;
            std::vector<uint64_t> budgets{}, announced{};
            TextureLoad load(TextureBudgetLimit& limit, void const* scene, uint64_t budget, uint64_t state = 1)
            {
                budgets.clear();
                announced.clear();
                return limit.run(scene, state, budget, [&](uint64_t within, uint64_t* planned) {
                    budgets.push_back(within);
                    *planned = std::min(within, wants);
                    return *planned > free ? TextureLoad::NoMemory : otherwise;
                }, [&](uint64_t within) { announced.push_back(within); });
            }
        };
        using Budgets = std::vector<uint64_t>;
        const int first = 0, second = 0;
        {
            TextureBudgetLimit limit;
            Card card{1000, 5000};
            check(card.load(limit, &first, 800) == TextureLoad::Done && card.budgets == Budgets({800}) &&
                  card.announced.empty(), "a load that fits is made once");
            check(card.load(limit, &first, 1600) == TextureLoad::Done && card.budgets == Budgets({1600, 800}) &&
                  card.announced == Budgets({800}), "one that does not, again within half the budget");
            check(card.load(limit, &first, 1600) == TextureLoad::Done && card.budgets == Budgets({800}),
                  "the smaller budget holds for the scene's next view");
            card.free = 300;
            check(card.load(limit, &first, 1600) == TextureLoad::Done && card.budgets == Budgets({800, 400, 200}),
                  "... and shrinks further");
            card.free = 1000;
            check(card.load(limit, &second, 1600) == TextureLoad::Done && card.budgets == Budgets({1600, 800}),
                  "another scene gets the whole budget");
            check(card.load(limit, &first, 1600) == TextureLoad::Done && card.budgets == Budgets({200}) &&
                  card.load(limit, &second, 1600) == TextureLoad::Done && card.budgets == Budgets({800}),
                  "two scenes in turn keep their smaller budgets");
            check(card.load(limit, &first, 1600, 2) == TextureLoad::Done && card.budgets == Budgets({1600, 800}),
                  "an edited scene gets the whole budget again");
            check(card.load(limit, &second, 1000) == TextureLoad::Done && card.budgets == Budgets({1000}),
                  "so does another budget");
        }
        {
            TextureBudgetLimit limit;
            Card card{100, 1000};
            check(card.load(limit, &first, 8000) == TextureLoad::NoMemory && card.budgets == Budgets({8000, 500, 250, 125}),
                  "half of what was planned, three times at most");
            card.free = 1000;
            check(card.load(limit, &first, 8000) == TextureLoad::Done && card.budgets == Budgets({8000}),
                  "after a failure the next load starts from the whole budget");
            card.otherwise = TextureLoad::Failed;
            check(card.load(limit, &first, 8000) == TextureLoad::Failed && card.budgets == Budgets({8000}),
                  "only a full memory is tried again");
            card = {0, 0};
            check(card.load(limit, &first, 8000) == TextureLoad::Done, "a scene without images");
        }
    }

    // The texture size limit: the finest level whose larger side fits.
    {
        using prism::FinestLevelWithin;
        static_assert(FinestLevelWithin(1024, 1024, 0) == 0 && FinestLevelWithin(1024, 1024, -1) == 0);
        static_assert(FinestLevelWithin(1024, 1024, 1024) == 0 && FinestLevelWithin(1024, 1024, 1023) == 1);
        static_assert(FinestLevelWithin(1024, 1024, 256) == 2 && FinestLevelWithin(16384, 16384, 8192) == 1);
        static_assert(FinestLevelWithin(1024, 16, 256) == 2 && FinestLevelWithin(16, 1024, 256) == 2);
        static_assert(FinestLevelWithin(1023, 7, 255) == 2 && FinestLevelWithin(1025, 1, 512) == 1);
        static_assert(FinestLevelWithin(300, 200, 256) == 1 && FinestLevelWithin(200, 200, 256) == 0);
        static_assert(FinestLevelWithin(1024, 1024, 1) == 10 && FinestLevelWithin(1, 1, 1) == 0);
        check(prism::ThreadTextureSizeLimit() == 0, "no limit outside a render");
        {
            const prism::TextureSizeLimitScope outer(256);
            const prism::TextureSizeLimitScope inner(64);
            check(prism::ThreadTextureSizeLimit() == 64, "the innermost scope's limit");
        }
        check(prism::ThreadTextureSizeLimit() == 0, "the scopes restore the limit");
    }

    // Uploads before the scene is complete: none until the limit is known, and
    // none of an image that the limit of the scene to come, or of the last one, lowers.
    {
        check(!WholeForEarlyUpload(64, 64, std::nullopt, std::nullopt), "an unknown limit waits for the scene");
        check(WholeForEarlyUpload(4096, 64, 0, std::nullopt) && WholeForEarlyUpload(4096, 64, std::nullopt, 0),
              "no limit uploads early");
        check(WholeForEarlyUpload(1024, 512, 1024, 0) && !WholeForEarlyUpload(2048, 512, 1024, 0),
              "the front end's limit");
        check(!WholeForEarlyUpload(2048, 512, 0, 1024) && WholeForEarlyUpload(1024, 512, std::nullopt, 1024),
              "the last scene's limit");
    }

    if (failures) {
        std::cerr << failures << " texture level check(s) failed\n";
        return 1;
    }
    std::cout << "texture level checks passed\n";
    return 0;
}
