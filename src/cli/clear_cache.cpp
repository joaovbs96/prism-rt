#include "clear_cache.h"

#include "cache_commands.h"

#include "cache/cache.h"
#include "core/utf8_path.h"

#include <prism/options.h>

#include <iostream>
#include <stdexcept>

// PrismRT --clear-cache [kind], alone on the command line (with --cache-dir
// and the cache settings). Files running processes use stay and are listed.
int RunClearCache(std::string const& kind) {
    prism::cache::Kind parsed = prism::cache::Kind::All;
    if (!kind.empty() && !prism::cache::ParseKind(kind, &parsed))
        throw std::runtime_error("--clear-cache takes textures, materials, shaders or all");
    const auto root = prism::cache::PersistentRoot();
    const auto result = prism::ClearCache(prism::cache::KindName(parsed));
    std::cout << "PrismRT: cleared " << prism::cache::KindName(parsed) << " in " << prism::Utf8(root) << ": "
              << result.filesRemoved << " files, " << cli::formatBytes(result.bytesRemoved) << '\n';
    if (result.skippedInUse)
        std::cout << "PrismRT: kept " << result.skippedInUse << " files this process still uses\n";
    if (result.skippedLocked) {
        std::cout << "PrismRT: kept " << result.skippedLocked << " files that running PrismRT processes use";
        if (!result.lockingProcesses.empty()) {
            std::cout << " (process";
            for (uint64_t pid : result.lockingProcesses) std::cout << ' ' << pid;
            std::cout << ')';
        }
        std::cout << "; clear again once they have closed\n";
    }
    return 0;
}
