#include "logger.h"

#include "renderer_options.h"

#include "core/utf8_path.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <utility>

namespace prism {

Logger::Logger(LogSink sink, LogLevel level, std::vector<std::string> debugCategories)
    : m_sink(std::move(sink)), m_level(level), m_debugCategories(std::move(debugCategories))
{
}

bool Logger::enabled(LogLevel level, std::string_view category) const
{
    if (level == LogLevel::Debug)
        return m_level == LogLevel::Debug ||
            std::find(m_debugCategories.begin(), m_debugCategories.end(), category) != m_debugCategories.end();
    return level >= m_level;
}

void Logger::log(LogLevel level, std::string_view category, std::string_view message) const
{
    if (!enabled(level, category)) return;
    if (m_sink) m_sink(level, category, message);
    else StandardSink(level, category, message);
}

bool Logger::once(std::string_view key) const
{
    std::lock_guard lock(m_mutex);
    if (m_seen.find(key) != m_seen.end()) return false;
    m_seen.emplace(key);
    return true;
}

void Logger::warnOnce(std::string_view category, std::string_view key, std::string_view message) const
{
    if (!enabled(LogLevel::Warning, category)) return;
    if (once(std::string(category) + "\n" + std::string(key))) warning(category, message);
}

void Logger::reportProblem(MaterialProblem problem) const
{
    std::lock_guard lock(m_mutex);
    if (const auto found = m_aliases.find(Utf8(Utf8Path(problem.file).filename())); found != m_aliases.end())
        problem.file = found->second;
    // A file is reported once per material, whoever finds it first.
    const std::string key = problem.material + "\n" + problem.file + (problem.file.empty() ? "\n" + problem.reason : std::string());
    if (!m_problemKeys.insert(key).second) return;
    m_problems.push_back(std::move(problem));
}

std::vector<MaterialProblem> Logger::takeProblems() const
{
    std::lock_guard lock(m_mutex);
    m_problemKeys.clear();
    return std::exchange(m_problems, {});
}

void Logger::aliasFile(std::string published, std::string authored) const
{
    std::lock_guard lock(m_mutex);
    m_aliases[std::move(published)] = std::move(authored);
}

std::string Logger::authoredFile(std::string const& published) const
{
    std::lock_guard lock(m_mutex);
    const auto found = m_aliases.find(Utf8(Utf8Path(published).filename()));
    return found == m_aliases.end() ? published : found->second;
}

void Logger::StandardSink(LogLevel level, std::string_view, std::string_view message)
{
    if (level == LogLevel::Debug) std::cout << message << std::flush;
    else std::cerr << "PrismRT: " << Utf8Text(message) << '\n';
}

namespace logging {

namespace {
thread_local Logger const* tCurrent = nullptr;
thread_local std::string tProblemLabel;
thread_local bool tProblemActive = false;
} // namespace

Logger const& Default()
{
    // Leaked: messages may come from worker threads at exit.
    static Logger* logger = [] {
        const auto options = RendererOptions::FromEnvironment();
        return new Logger({}, options.logLevel, options.debugCategories);
    }();
    return *logger;
}

Logger const& Current()
{
    return tCurrent ? *tCurrent : Default();
}

Bind::Bind(Logger const* logger) : m_previous(tCurrent) { tCurrent = logger; }
Bind::~Bind() { tCurrent = m_previous; }

ProblemScope::ProblemScope(std::string label) : m_previous(std::move(tProblemLabel)), m_previousActive(tProblemActive)
{
    tProblemLabel = std::move(label);
    tProblemActive = true;
}
ProblemScope::~ProblemScope()
{
    tProblemLabel = std::move(m_previous);
    tProblemActive = m_previousActive;
}
std::string const& ProblemScope::Label() { return tProblemLabel; }
bool ProblemScope::Active() { return tProblemActive; }

void ReportProblem(std::string file, std::string reason, bool strictOnly)
{
    Current().reportProblem({tProblemLabel, std::move(file), std::move(reason), strictOnly});
}

} // namespace logging
} // namespace prism
