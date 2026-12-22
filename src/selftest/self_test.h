// The self-test (PrismRT --self-test, python -m prismrt.self_test): small scenes
// on the CPU and GPU and a report to attach to an issue (docs/self_test.md).
#pragma once

#include "core/internal_export.h"

#include <filesystem>
#include <iosfwd>

namespace prism::selftest {

inline constexpr char const* kDefaultReportName = "prismrt-self-test.txt";

struct Result {
    // 0: no test failed; 1: a test failed; 2: the report could not be written.
    int exitCode = 2;
    std::filesystem::path report;  // where it was written
};

// `report` empty: kDefaultReportName in the current folder, or the temporary one.
// Progress and the closing instructions go to `out`.
PRISM_INTERNAL_API Result RunSelfTest(std::filesystem::path const& report, std::ostream& out);

} // namespace prism::selftest
