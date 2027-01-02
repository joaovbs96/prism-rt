// The self-test's report: its content, the removal of personal data and the
// file (readable text followed by the same content as JSON).
#pragma once

#include "core/internal_export.h"

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace prism::selftest {

// Removes what names a person or a machine from a text: absolute paths, the
// given names (user, host, domain) and e-mail addresses.
class PRISM_INTERNAL_API Redactor {
public:
    // `names` are removed as whole words, whatever their case; `folders` (home,
    // temporary and working folders) as path prefixes, with either separator.
    Redactor(std::vector<std::string> names, std::vector<std::string> folders);
    // The names and folders of this process and machine.
    static Redactor ForThisMachine();
    std::string operator()(std::string const& text) const;

private:
    std::vector<std::string> m_names, m_folders;
};

struct Section {
    std::string title;
    std::vector<std::pair<std::string, std::string>> entries;
};

enum class Status { Running, Passed, Warning, Failed, Skipped };

struct TestResult {
    std::string name, device;
    Status status = Status::Running;
    double seconds = 0.0;
    std::vector<std::pair<std::string, double>> numbers;
    std::string message;
    std::vector<std::string> log;  // the renderer's warnings and errors
};

struct Report {
    bool complete = false;
    bool gpuTested = false;
    bool timedOut = false;  // the run's time limit left steps out
    std::string noGpu;  // why no graphics card was tested
    std::vector<Section> sections;
    std::vector<TestResult> tests;
};

PRISM_INTERNAL_API char const* StatusName(Status status);
// "passed", "failed" or "incomplete".
PRISM_INTERNAL_API std::string Verdict(Report const& report);
// The verdict, and whether a graphics card was tested.
PRISM_INTERNAL_API std::string ResultLine(Report const& report);
// The file's text. Every string of the report passes through `redact`.
PRISM_INTERNAL_API std::string Format(Report const& report, Redactor const& redact);
// Whether `file` may be replaced: it does not exist, is empty or is a report.
PRISM_INTERNAL_API bool MayReplace(std::filesystem::path const& file);
// Replaces the file's content, on disk when it returns; false when it cannot be written.
PRISM_INTERNAL_API bool Write(std::filesystem::path const& file, std::string const& text);

} // namespace prism::selftest
