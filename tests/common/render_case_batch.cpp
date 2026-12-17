#include "render_case_batch.h"

#include "json.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <random>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <io.h>
#define PRISM_DUP _dup
#define PRISM_DUP2 _dup2
#define PRISM_CLOSE _close
#define PRISM_FILENO _fileno
#else
#include <unistd.h>
#define PRISM_DUP dup
#define PRISM_DUP2 dup2
#define PRISM_CLOSE close
#define PRISM_FILENO fileno
#endif

namespace prism::testing {
namespace {

namespace fs = std::filesystem;

struct RenderCase {
    std::string name;
    std::vector<std::string> args;
    std::vector<std::string> failPatterns;
};

enum class Outcome { NotRun, Running, Passed, Failed, Skipped };

struct CaseResult {
    Outcome outcome = Outcome::NotRun;
    double seconds = 0.0;
    std::string message;
    std::string output;
};

void flushAll()
{
    std::cout.flush();
    std::cerr.flush();
    std::clog.flush();
    std::fflush(nullptr);
}

// Points file descriptors 1 and 2 at a file until restored.
class OutputCapture {
public:
    explicit OutputCapture(const fs::path& path)
    {
        flushAll();
        FILE* file = std::fopen(path.string().c_str(), "wb");
        if (!file) throw std::runtime_error("Cannot write " + path.string());
        savedOut_ = PRISM_DUP(1);
        savedErr_ = PRISM_DUP(2);
        const int fd = PRISM_FILENO(file);
        PRISM_DUP2(fd, 1);
        PRISM_DUP2(fd, 2);
        std::fclose(file);
    }
    ~OutputCapture() { restore(); }
    void restore()
    {
        if (savedOut_ < 0) return;
        flushAll();
        PRISM_DUP2(savedOut_, 1);
        PRISM_DUP2(savedErr_, 2);
        PRISM_CLOSE(savedOut_);
        PRISM_CLOSE(savedErr_);
        savedOut_ = savedErr_ = -1;
    }
    OutputCapture(const OutputCapture&) = delete;
    OutputCapture& operator=(const OutputCapture&) = delete;

private:
    int savedOut_ = -1;
    int savedErr_ = -1;
};

std::string readFile(const fs::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    std::ostringstream text;
    text << stream.rdbuf();
    return text.str();
}

// Text safe for XML 1.0: markup escaped, control characters and bytes outside
// ASCII (output need not be UTF-8) replaced.
std::string xmlText(const std::string& text)
{
    std::string result;
    result.reserve(text.size());
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        switch (c) {
        case '&': result += "&amp;"; break;
        case '<': result += "&lt;"; break;
        case '>': result += "&gt;"; break;
        case '"': result += "&quot;"; break;
        default:
            if (byte == '\n' || byte == '\t') result += c;
            else if (byte == '\r') continue;
            else if (byte < 0x20 || byte >= 0x7f) result += '?';
            else result += c;
        }
    }
    return result;
}

std::string tail(const std::string& text, size_t bytes)
{
    return text.size() <= bytes ? text : "..." + text.substr(text.size() - bytes);
}

std::string quoted(const std::string& argument)
{
    if (!argument.empty() && argument.find_first_of(" \t\"") == std::string::npos) return argument;
    std::string result = "\"";
    for (const char c : argument) {
        if (c == '"') result += '\\';
        result += c;
    }
    return result + "\"";
}

void writeJunit(const fs::path& path, const std::string& batch, const std::vector<RenderCase>& cases,
                const std::vector<CaseResult>& results)
{
    if (path.empty()) return;
    int failures = 0, errors = 0, skipped = 0, tests = 0;
    double total = 0.0;
    std::ostringstream body;
    body << std::fixed << std::setprecision(3);
    for (size_t i = 0; i < cases.size(); ++i) {
        const CaseResult& result = results[i];
        if (result.outcome == Outcome::NotRun) continue;
        ++tests;
        total += result.seconds;
        body << "    <testcase name=\"" << xmlText(cases[i].name) << "\" time=\"" << result.seconds << "\"";
        switch (result.outcome) {
        case Outcome::Passed:
            body << "/>\n";
            break;
        case Outcome::Skipped:
            ++skipped;
            body << ">\n      <skipped message=\"" << xmlText(result.message) << "\"/>\n    </testcase>\n";
            break;
        case Outcome::Running:
            ++errors;
            body << ">\n      <error message=\"did not finish (the process crashed or was stopped while "
                    "this case ran)\"/>\n    </testcase>\n";
            break;
        case Outcome::Failed:
            ++failures;
            body << ">\n      <failure message=\"" << xmlText(result.message) << "\">"
                 << xmlText(tail(result.output, 8000)) << "</failure>\n    </testcase>\n";
            break;
        case Outcome::NotRun:
            break;
        }
    }
    std::ostringstream xml;
    xml << std::fixed << std::setprecision(3);
    xml << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<testsuites>\n  <testsuite name=\"" << xmlText(batch)
        << "\" tests=\"" << tests << "\" failures=\"" << failures << "\" errors=\"" << errors
        << "\" skipped=\"" << skipped << "\" time=\"" << total << "\">\n"
        << body.str() << "  </testsuite>\n</testsuites>\n";
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    // Written beside and renamed: a reader never sees half a file.
    const fs::path partial = path.string() + ".partial";
    {
        std::ofstream stream(partial, std::ios::binary | std::ios::trunc);
        stream << xml.str();
    }
    fs::rename(partial, path, error);
}

std::vector<RenderCase> readManifest(const fs::path& path, std::string& batch)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("Cannot read the manifest " + path.string());
    const nlohmann::json manifest = nlohmann::json::parse(stream);
    batch = manifest.value("batch", path.stem().string());
    std::vector<RenderCase> cases;
    for (const auto& entry : manifest.at("cases")) {
        RenderCase renderCase;
        renderCase.name = entry.at("name").get<std::string>();
        renderCase.args = entry.value("args", std::vector<std::string>{});
        renderCase.failPatterns = entry.value("fail", std::vector<std::string>{});
        cases.push_back(std::move(renderCase));
    }
    return cases;
}

} // namespace

int RunRenderCaseBatch(int argc, char** argv, const char* tool, const RenderCaseEntry& entry)
{
    fs::path manifestPath, junitPath, logDir;
    bool list = false;
    std::optional<uint32_t> shuffleSeed;
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--list") { list = true; continue; }
        if (i + 1 >= argc) {
            std::cerr << "render batch: " << option << " needs a value\n";
            return 2;
        }
        const std::string value = argv[++i];
        if (option == "--manifest") manifestPath = value;
        else if (option == "--junit") junitPath = value;
        else if (option == "--log-dir") logDir = value;
        else if (option == "--shuffle") shuffleSeed = static_cast<uint32_t>(std::stoul(value));
        else {
            std::cerr << "render batch: unknown option " << option << "\n"
                      << "usage: " << tool << " --manifest FILE [--junit FILE] [--log-dir DIR] [--list] "
                         "[--shuffle SEED]\n";
            return 2;
        }
    }
    if (manifestPath.empty()) {
        std::cerr << "render batch: --manifest is required\n";
        return 2;
    }
    std::string batch;
    std::vector<RenderCase> cases;
    try {
        cases = readManifest(manifestPath, batch);
    } catch (const std::exception& error) {
        std::cerr << "render batch: " << manifestPath.string() << ": " << error.what() << '\n';
        return 2;
    }
    if (list) {
        for (const auto& renderCase : cases) std::cout << renderCase.name << '\n';
        return 0;
    }
    if (shuffleSeed) {
        std::mt19937 random(*shuffleSeed);
        std::shuffle(cases.begin(), cases.end(), random);
        std::cout << "render batch: shuffled with seed " << *shuffleSeed << '\n';
    }
    if (logDir.empty()) logDir = manifestPath.parent_path() / (batch + "_logs");
    std::error_code ignored;
    fs::create_directories(logDir, ignored);

    std::vector<CaseResult> results(cases.size());
    size_t selected = cases.size();
    if (const char* pattern = std::getenv("PRISM_TEST_CASES"); pattern && *pattern) {
        std::regex selection;
        try {
            selection = std::regex(pattern);
        } catch (const std::regex_error& error) {
            std::cerr << "render batch: PRISM_TEST_CASES is not a valid regular expression: " << error.what() << '\n';
            return 2;
        }
        selected = 0;
        for (size_t i = 0; i < cases.size(); ++i) {
            if (std::regex_search(cases[i].name, selection)) ++selected;
            else results[i] = {Outcome::Skipped, 0.0, "not selected by PRISM_TEST_CASES", {}};
        }
        std::cout << "render batch: PRISM_TEST_CASES selected " << selected << " of " << cases.size()
                  << " cases\n";
    }

    std::vector<std::string> failed;
    for (size_t i = 0; i < cases.size(); ++i) {
        if (results[i].outcome == Outcome::Skipped) continue;
        const RenderCase& renderCase = cases[i];
        const fs::path logPath = logDir / (renderCase.name + ".log");
        std::string command = tool;
        for (const auto& argument : renderCase.args) command += " " + quoted(argument);
        std::cout << "=== case " << renderCase.name << ": start (" << i + 1 << " of " << cases.size()
                  << ", output in " << logPath.string() << ")\n"
                  << "=== command: " << command << '\n'
                  << std::flush;
        results[i].outcome = Outcome::Running;
        writeJunit(junitPath, batch, cases, results);

        std::vector<std::string> storage;
        storage.reserve(renderCase.args.size() + 1);
        storage.emplace_back(tool);
        storage.insert(storage.end(), renderCase.args.begin(), renderCase.args.end());
        std::vector<char*> arguments;
        for (auto& argument : storage) arguments.push_back(argument.data());
        arguments.push_back(nullptr);

        const auto start = std::chrono::steady_clock::now();
        int status = 0;
        std::string message;
        try {
            OutputCapture capture(logPath);
            try {
                status = entry(static_cast<int>(storage.size()), arguments.data());
            } catch (const std::exception& error) {
                status = -1;
                message = std::string("exception: ") + error.what();
            } catch (...) {
                status = -1;
                message = "unknown exception";
            }
        } catch (const std::exception& error) {
            status = -1;
            message = error.what();
        }
        CaseResult& result = results[i];
        result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        result.output = readFile(logPath);
        std::fwrite(result.output.data(), 1, result.output.size(), stdout);
        if (!result.output.empty() && result.output.back() != '\n') std::fputc('\n', stdout);
        if (message.empty() && status != 0) message = "exit status " + std::to_string(status);
        if (message.empty()) {
            for (const auto& pattern : renderCase.failPatterns) {
                try {
                    if (std::regex_search(result.output, std::regex(pattern))) {
                        message = "output matches the fail pattern \"" + pattern + "\"";
                        break;
                    }
                } catch (const std::regex_error&) {
                    // CMake's regular expressions are close to ECMAScript's; a pattern this
                    // library cannot read is left to CTest, which checks the whole output.
                }
            }
        }
        result.outcome = message.empty() ? Outcome::Passed : Outcome::Failed;
        result.message = message;
        if (!message.empty()) failed.push_back(renderCase.name);
        std::cout << "=== case " << renderCase.name << ": " << (message.empty() ? "passed" : "failed: " + message)
                  << " (" << std::fixed << std::setprecision(2) << result.seconds << " s)\n"
                  << std::defaultfloat << std::flush;
        writeJunit(junitPath, batch, cases, results);
    }
    std::cout << "=== " << batch << ": " << selected - failed.size() << " of " << selected << " cases passed";
    if (!failed.empty()) {
        std::cout << "; failed:";
        for (const auto& name : failed) std::cout << ' ' << name;
    }
    std::cout << '\n' << std::flush;
    return failed.empty() ? 0 : 1;
}

} // namespace prism::testing
