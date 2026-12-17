// The render case batch runner (tests/common/render_case_batch.h) with a fake
// entry function: passing, failing, throwing and fail-pattern cases, output
// capture, the JUnit file, PRISM_TEST_CASES and --list.

#include "render_case_batch.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

int failures = 0;

void check(bool condition, const std::string& what)
{
    if (!condition) {
        std::cerr << "FAILED: " << what << '\n';
        ++failures;
    }
}

std::string readFile(const fs::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    std::ostringstream text;
    text << stream.rdbuf();
    return text.str();
}

void setVariable(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

size_t count(const std::string& text, const std::string& part)
{
    size_t found = 0;
    for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) ++found;
    return found;
}

fs::path junitPath;
bool sawRunningMarker = false;

int fakeEntry(int argc, char** argv)
{
    if (argc < 2) return 9;
    const std::string mode = argv[1];
    if (mode == "pass") {
        // The JUnit file names this case as unfinished while it runs.
        const std::string junit = readFile(junitPath);
        sawRunningMarker = junit.find("name=\"pass_case\"") != std::string::npos &&
                           junit.find("did not finish") != std::string::npos;
        std::cout << "pass output " << (argc > 2 ? argv[2] : "") << '\n';
        return 0;
    }
    if (mode == "streams") {
        std::cerr << "to std::cerr\n";
        std::printf("to printf\n");
        std::fprintf(stderr, "to stderr\n");
        return 0;
    }
    if (mode == "fail") return 3;
    if (mode == "throw") throw std::runtime_error("boom");
    if (mode == "pattern") {
        std::cout << "a magenta error material was used\n";
        return 0;
    }
    return 9;
}

int run(const std::vector<std::string>& options)
{
    std::vector<std::string> storage{"fake"};
    storage.insert(storage.end(), options.begin(), options.end());
    std::vector<char*> argv;
    for (auto& argument : storage) argv.push_back(argument.data());
    argv.push_back(nullptr);
    return prism::testing::RunRenderCaseBatch(static_cast<int>(storage.size()), argv.data(), "fake", fakeEntry);
}

} // namespace

int main(int argc, char** argv)
{
    // A work folder of its own (the build tree's, from the test).
    const fs::path root = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path() / "prism_render_case_batch_test";
    fs::remove_all(root);
    fs::create_directories(root);
    const fs::path manifest = root / "batch.json";
    {
        std::ofstream stream(manifest, std::ios::binary);
        stream << R"({"batch": "fake_batch", "tool": "cli", "cases": [
            {"name": "pass_case", "args": ["pass", "with space"], "fail": ["magenta error material"]},
            {"name": "streams_case", "args": ["streams"], "fail": []},
            {"name": "fail_case", "args": ["fail"], "fail": []},
            {"name": "throw_case", "args": ["throw"]},
            {"name": "pattern_case", "args": ["pattern"], "fail": ["unrelated", "magenta error material"]}
        ]})";
    }
    junitPath = root / "junit" / "fake_batch.xml";
    const fs::path logs = root / "logs";
    const std::vector<std::string> options{"--manifest", manifest.string(), "--junit", junitPath.string(),
                                           "--log-dir", logs.string()};

    setVariable("PRISM_TEST_CASES", nullptr);
    check(run(options) == 1, "a batch with failed cases returns 1");
    check(sawRunningMarker, "the JUnit file names the running case before it ends");
    const std::string junit = readFile(junitPath);
    check(count(junit, "<testcase ") == 5, "one testcase per case");
    check(junit.find("failures=\"3\"") != std::string::npos, "three failures: " + junit);
    check(junit.find("errors=\"0\"") != std::string::npos, "no unfinished case after the run");
    check(junit.find("exit status 3") != std::string::npos, "the exit status is reported");
    check(junit.find("exception: boom") != std::string::npos, "the exception is reported");
    check(junit.find("fail pattern") != std::string::npos, "the fail pattern is reported");
    check(readFile(logs / "pass_case.log").find("pass output with space") != std::string::npos,
          "the case's stdout is captured with its arguments");
    const std::string streams = readFile(logs / "streams_case.log");
    check(streams.find("to std::cerr") != std::string::npos && streams.find("to printf") != std::string::npos &&
              streams.find("to stderr") != std::string::npos,
          "std::cerr, printf and stderr are captured: " + streams);

    setVariable("PRISM_TEST_CASES", "^(pass|streams)_case$");
    check(run(options) == 0, "the selected passing cases return 0");
    const std::string selected = readFile(junitPath);
    check(count(selected, "<skipped ") == 3, "the cases not selected are skipped: " + selected);
    check(selected.find("failures=\"0\"") != std::string::npos, "no failure among the selected cases");
    setVariable("PRISM_TEST_CASES", "(");
    check(run(options) == 2, "an invalid selection is an error");
    setVariable("PRISM_TEST_CASES", nullptr);

    check(run({"--manifest", manifest.string(), "--list"}) == 0, "--list");
    check(run({"--manifest", (root / "missing.json").string()}) == 2, "a missing manifest is an error");
    check(run({"--junit", junitPath.string()}) == 2, "--manifest is required");
    check(run({"--manifest", manifest.string(), "--bogus", "1"}) == 2, "an unknown option is an error");

    std::error_code ignored;
    fs::remove_all(root, ignored);
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "render case batch: ok\n";
    return 0;
}
