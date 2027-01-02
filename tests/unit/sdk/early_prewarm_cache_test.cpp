// The early material pre-warm (StartEarlyPrewarm) uses the cache folder of the options it was given,
// not the environment's: its thread asks for the folder before a renderer with those options exists,
// and the first to ask settles it for the process.

#include "renderer/runtime.h"
#include "usd/material_service/material_service.h"

#include "../scoped_cache_dir.h"

#include <cstdio>
#include <thread>

int main()
{
    const ScopedCacheDir environment("early-prewarm-environment");
    const ScopedCacheDir asked("early-prewarm-options", false);
    prism::RendererOptions options = prism::RendererOptions::FromEnvironment();
    options.cacheDirectory = asked.path();
    options.materials.prewarm = true;
    if (options.materials.materialxLibraries.empty()) {
        std::printf("no MaterialX libraries, test not run\n");
        return 77;
    }
    if (std::thread early = prism::materials::StartEarlyPrewarm(options); early.joinable()) early.join();
    prism::materials::WaitForPrewarms();
    if (prism::Runtime::Instance().settings().CacheRoot() != asked.path()) {
        std::fprintf(stderr, "the pre-warm settled the environment's cache folder\n");
        return 1;
    }
    std::printf("early pre-warm cache: ok\n");
    return 0;
}
