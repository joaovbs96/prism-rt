#include "cache_commands.h"

#include "clear_cache.h"

#include "cache/policy.h"
#include "core/utf8_path.h"
#include "renderer/runtime.h"

#include <chrono>
#include <cmath>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace cli {

namespace {

using prism::cache::SettingName;

double parseSize(std::string const& flag, std::string const& text) {
    size_t used = 0;
    double value = 0.0;
    try {
        value = std::stod(text, &used);
    } catch (...) {
        used = 0;
    }
    if (used != text.size() || !std::isfinite(value) || value < 0.0)
        throw std::runtime_error(flag + " takes a number of GiB, at least 0");
    return value;
}

int parseCount(std::string const& flag, std::string const& text) {
    size_t used = 0;
    long value = -1;
    try {
        value = std::stol(text, &used);
    } catch (...) {
        used = 0;
    }
    if (used != text.size() || value < 0 || value > 36500)
        throw std::runtime_error(flag + " takes a whole number, at least 0 (0: none)");
    return int(value);
}

std::string localTime(int64_t seconds) {
    if (seconds <= 0) return "never";
    const std::time_t time = std::time_t(seconds);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &time);
#else
    localtime_r(&time, &local);
#endif
    std::ostringstream text;
    text << std::put_time(&local, "%Y-%m-%d %H:%M");
    return text.str();
}

std::string days(int count) {
    return count == 0 ? "no age limit" : std::to_string(count) + (count == 1 ? " day" : " days");
}

int printInfo() {
    const prism::CacheInfo info = prism::GetCacheInfo();
    std::cout << "Cache folder:  " << prism::Utf8(info.cacheRoot) << '\n'
              << "Shader folder: " << prism::Utf8(info.shaderRoot) << '\n'
              << "Free space:    " << formatBytes(info.freeBytes) << " (the caches leave "
              << formatBytes(info.minFreeBytes) << ")\n";
    for (auto const& pool : info.pools) {
        std::cout << pool.name << " pool: " << formatBytes(pool.bytes) << " in " << pool.files << " files, budget "
                  << formatBytes(pool.budgetBytes) << ", maximum age " << days(pool.maxAgeDays);
        if (pool.lockedBytes) std::cout << ", " << formatBytes(pool.lockedBytes) << " used by running processes";
        if (pool.files) std::cout << ", least recent use " << localTime(pool.oldestUseSeconds);
        std::cout << '\n';
    }
    if (info.sessions.empty()) std::cout << "No PrismRT process is using the caches.\n";
    for (auto const& session : info.sessions)
        std::cout << "In use by process " << session.processId << " since " << localTime(session.startedSeconds)
                  << " (" << prism::Utf8(session.store) << ")\n";
    if (info.legacyBytes)
        std::cout << "Files of an older cache layout: " << formatBytes(info.legacyBytes)
                  << " (removed once no older PrismRT process uses them)\n";
    return 0;
}

int runTrim() {
    const prism::CacheTrimResult result = prism::TrimCache();
    if (result.skipped) {
        std::cout << "PrismRT: another process is trimming the caches; nothing done\n";
        return 0;
    }
    std::cout << "PrismRT: trimmed the caches: " << result.filesRemoved << " files, "
              << formatBytes(result.bytesRemoved) << " removed (" << formatBytes(result.bytesBefore) << " before, "
              << formatBytes(result.bytesAfter) << " after";
    if (result.lockedBytes) std::cout << "; " << formatBytes(result.lockedBytes) << " used by running processes";
    std::cout << ")\n";
    return 0;
}

} // namespace

std::string formatBytes(uint64_t bytes) {
    std::ostringstream text;
    text << std::fixed << std::setprecision(1);
    const double value = double(bytes);
    if (bytes >= (uint64_t(1) << 30)) text << value / double(uint64_t(1) << 30) << " GiB";
    else if (bytes >= (uint64_t(1) << 20)) text << value / double(uint64_t(1) << 20) << " MiB";
    else text << bytes << " B";
    return text.str();
}

bool CacheFlags::parse(std::string const& flag, std::string const& value) {
    if (flag == "--cache-dir") {
        if (value.empty()) throw std::runtime_error("--cache-dir takes a folder");
        directory = prism::Utf8Path(value);
        given.insert(flag);
        return true;
    }
    namespace cache = prism::cache;
    for (SettingName const* setting : cache::kPolicySettings) {
        if (flag != setting->cli) continue;
        if (setting == &cache::kSceneBudgetSetting) limits.diskCacheGiB = parseSize(flag, value);
        else if (setting == &cache::kInstallationBudgetSetting) limits.shaderCacheGiB = parseSize(flag, value);
        else if (setting == &cache::kSessionCapSetting) limits.sessionCacheGiB = parseSize(flag, value);
        else if (setting == &cache::kMinFreeSetting) limits.cacheMinFreeGiB = parseSize(flag, value);
        else if (setting == &cache::kSceneMaxAgeSetting) limits.cacheMaxAgeDays = parseCount(flag, value);
        else if (setting == &cache::kInstallationMaxAgeSetting) limits.shaderCacheMaxAgeDays = parseCount(flag, value);
        else limits.cacheRecentUseHours = parseCount(flag, value);
        given.insert(flag);
        return true;
    }
    return false;
}

void CacheFlags::applyTo(prism::RendererOptions& options) const {
    namespace cache = prism::cache;
    if (given.count("--cache-dir")) options.cacheDirectory = directory;
    auto has = [&](SettingName const& setting) { return given.count(setting.cli) != 0; };
    if (has(cache::kSceneBudgetSetting)) options.limits.diskCacheGiB = limits.diskCacheGiB;
    if (has(cache::kInstallationBudgetSetting)) options.limits.shaderCacheGiB = limits.shaderCacheGiB;
    if (has(cache::kSessionCapSetting)) options.limits.sessionCacheGiB = limits.sessionCacheGiB;
    if (has(cache::kMinFreeSetting)) options.limits.cacheMinFreeGiB = limits.cacheMinFreeGiB;
    if (has(cache::kSceneMaxAgeSetting)) options.limits.cacheMaxAgeDays = limits.cacheMaxAgeDays;
    if (has(cache::kInstallationMaxAgeSetting)) options.limits.shaderCacheMaxAgeDays = limits.shaderCacheMaxAgeDays;
    if (has(cache::kRecentUseSetting)) options.limits.cacheRecentUseHours = limits.cacheRecentUseHours;
}

CacheCommand parseCacheCommand(int argc, char** argv) {
    CacheCommand command;
    std::string commandFlag;
    auto isCommand = [](std::string const& argument) {
        return argument == "--clear-cache" || argument == "--cache-trim" || argument == "--cache-info";
    };
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (!isCommand(argument)) continue;
        if (!commandFlag.empty()) throw std::runtime_error(argument + " cannot run together with " + commandFlag);
        commandFlag = argument;
        command.action = argument == "--clear-cache" ? CacheCommand::Action::Clear
                         : argument == "--cache-trim" ? CacheCommand::Action::Trim
                                                      : CacheCommand::Action::Info;
    }
    if (command.action == CacheCommand::Action::None) return command;
    const std::string usage = commandFlag + " takes no other options than --cache-dir and the cache settings "
                              "(PrismRT --clear-cache [textures|materials|shaders|all] [--cache-dir DIR])";
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == commandFlag) {
            if (command.action == CacheCommand::Action::Clear && i + 1 < argc &&
                std::string(argv[i + 1]).rfind("--", 0) != 0)
                command.clearKind = argv[++i];
        } else if (i + 1 < argc && command.flags.parse(argument, argv[i + 1])) {
            ++i;
        } else {
            throw std::runtime_error(usage);
        }
    }
    return command;
}

int runCacheCommand(CacheCommand const& command, prism::RendererOptions options) {
    command.flags.applyTo(options);
    // The roots and the policy of this process.
    prism::Runtime::Instance().Configure(options);
    switch (command.action) {
    case CacheCommand::Action::Info: return printInfo();
    case CacheCommand::Action::Trim: return runTrim();
    case CacheCommand::Action::Clear: return RunClearCache(command.clearKind);
    default: return 0;
    }
}

} // namespace cli
