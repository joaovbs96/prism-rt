#include "policy.h"

#include "core/utf8_path.h"
#include "prism/options.h"

#include <cctype>
#include <cmath>
#include <system_error>

namespace prism::cache {

namespace {

constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;

bool EndsWith(std::string_view text, std::string_view suffix)
{
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

bool IsHex(std::string_view text)
{
    if (text.empty()) return false;
    for (char c : text)
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    return true;
}

// The digest that starts a published file's name.
constexpr size_t kDigestLength = 40;

bool StartsWithDigest(std::string_view name)
{
    return name.size() > kDigestLength && name[kDigestLength] == '.' && IsHex(name.substr(0, kDigestLength));
}

uint64_t Bytes(double gib)
{
    return gib > 0.0 && std::isfinite(gib) ? static_cast<uint64_t>(gib * kGiB) : 0;
}

} // namespace

const char* PoolName(Pool pool)
{
    return pool == Pool::Scene ? "scene" : "installation";
}

EntryInfo Classify(std::filesystem::path const& relative)
{
    EntryInfo info;
    const std::string generic = Utf8Generic(relative);
    if (generic.empty()) return info;
    const size_t slash = generic.find('/');
    const std::string_view top = std::string_view(generic).substr(0, slash);
    const std::string_view name = std::string_view(generic).substr(generic.rfind('/') + 1);

    if (top == ".sessions" || generic == ".lock" || generic == ".trim.lock" || generic == "usage.idx") {
        info.cls = EntryClass::Housekeeping;
        return info;
    }
    if (EndsWith(name, ".tmp")) {
        info.cls = EntryClass::Temporary;
        return info;
    }
    if (slash == std::string::npos) {
        // Prepared textures sit at the top of the store.
        if (EndsWith(name, ".tx.exr") || EndsWith(name, ".tx")) {
            info.cls = EntryClass::Entry;
            info.pool = Pool::Scene;
        } else if (EndsWith(name, ".gpu")) {
            info.cls = EntryClass::Entry;
            info.pool = Pool::Scene;
            info.gpuCopy = true;
        }
        return info;
    }
    if (top == "materials" || top == "fingerprints") {
        info.cls = EntryClass::Entry;
        info.pool = Pool::Scene;
        info.fingerprint = top == "fingerprints";
        info.cutout = top == "materials" && name.find(std::string(kCutoutMark) + ".") != std::string_view::npos;
        return info;
    }
    if (top == "vulkan" || top == "metal" || top == "report" || top == "gpu-programs" || top == "gpu-structure" ||
        top == "gpu-link-units" || top == "generated-mdl") {
        info.cls = EntryClass::Entry;
        info.pool = Pool::Installation;
        info.pipelineCache = EndsWith(name, ".vkpc");
        return info;
    }
    return info;
}

bool IsCutoutFile(std::string_view file)
{
    const size_t slash = file.find_last_of("/\\");
    if (slash != std::string_view::npos) file.remove_prefix(slash + 1);
    return StartsWithDigest(file) && file.substr(kDigestLength).starts_with(std::string(kCutoutMark) + ".");
}

std::string CutoutFileName(std::string_view name)
{
    const size_t begin = name.find_last_of('/') + 1; // npos + 1 is 0
    if (!StartsWithDigest(name.substr(begin)) || IsCutoutFile(name)) return {};
    return std::string(name).insert(begin + kDigestLength, kCutoutMark);
}

uint64_t CountedBytes(EntryInfo const& info, std::filesystem::path const& file, uint64_t bytes)
{
    if (!info.cutout) return bytes;
    std::error_code error;
    return std::filesystem::hard_link_count(file, error) > 1 && !error ? 0 : bytes;
}

std::string PipelineCacheTag(std::string_view filename)
{
    if (!EndsWith(filename, ".vkpc")) return {};
    std::string_view stem = filename.substr(0, filename.size() - 5);
    if (EndsWith(stem, "-stats")) stem = stem.substr(0, stem.size() - 6);
    // The last four dash-separated fields: uuid, vendor, device, driver.
    size_t start = stem.size();
    for (int field = 0; field < 4; ++field) {
        const size_t dash = start == 0 ? std::string_view::npos : stem.rfind('-', start - 1);
        const size_t begin = dash == std::string_view::npos ? 0 : dash + 1;
        if (!IsHex(stem.substr(begin, start - begin))) return {};
        if (field == 3) {
            if (start - begin != 32) return {};
            return std::string(stem.substr(begin));
        }
        if (dash == std::string_view::npos) return {};
        start = dash;
    }
    return {};
}

PolicySettings ResolvePolicy(Limits const& limits, uint64_t volumeBytes)
{
    using namespace prism::defaults;
    const double volumeGiB = static_cast<double>(volumeBytes) / kGiB;
    PolicySettings settings;
    settings.budgetBytes[size_t(Pool::Scene)] = Bytes(
        limits.diskCacheGiB > 0.0
            ? limits.diskCacheGiB
            : VolumeScaledGiB(volumeGiB, kCacheBudgetMaxGiB, kCacheBudgetVolumeShare, kCacheBudgetMinGiB));
    settings.budgetBytes[size_t(Pool::Installation)] =
        Bytes(limits.shaderCacheGiB > 0.0 ? limits.shaderCacheGiB
                                          : VolumeScaledGiB(volumeGiB, kShaderCacheBudgetMaxGiB,
                                                            kShaderCacheBudgetVolumeShare, kShaderCacheBudgetMinGiB));
    settings.maxAgeDays[size_t(Pool::Scene)] = limits.cacheMaxAgeDays >= 0 ? limits.cacheMaxAgeDays : kCacheMaxAgeDays;
    settings.maxAgeDays[size_t(Pool::Installation)] =
        limits.shaderCacheMaxAgeDays >= 0 ? limits.shaderCacheMaxAgeDays : kShaderCacheMaxAgeDays;
    settings.recentUseHours = limits.cacheRecentUseHours >= 0 ? limits.cacheRecentUseHours : kCacheRecentUseHours;
    settings.sessionCapBytes = Bytes(limits.sessionCacheGiB > 0.0 ? limits.sessionCacheGiB : kSessionCacheGiB);
    settings.minFreeBytes = Bytes(limits.cacheMinFreeGiB > 0.0
                                      ? limits.cacheMinFreeGiB
                                      : VolumeScaledGiB(volumeGiB, kCacheMinFreeMaxGiB, kCacheMinFreeVolumeShare,
                                                        kCacheMinFreeMinGiB));
    settings.hardMinFreeBytes = Bytes(kCacheHardMinFreeGiB);
    settings.driverTagUnseenDays = kDriverTagUnseenDays;
    return settings;
}

uint64_t VolumeTotalBytes(std::filesystem::path const& path)
{
    std::error_code error;
    std::filesystem::path probe = path;
    while (!probe.empty() && !std::filesystem::exists(probe, error)) {
        const auto parent = probe.parent_path();
        if (parent == probe) break;
        probe = parent;
    }
    if (probe.empty()) return 0;
    const auto space = std::filesystem::space(probe, error);
    if (error || space.capacity == static_cast<std::uintmax_t>(-1)) return 0;
    return static_cast<uint64_t>(space.capacity);
}

} // namespace prism::cache
