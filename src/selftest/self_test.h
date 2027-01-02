// The self-test (PrismRT --self-test, python -m prismrt.self_test): small scenes
// on the CPU and GPU and a report to attach to an issue (docs/self_test.md).
#pragma once

#include "core/internal_export.h"

#include <filesystem>
#include <iosfwd>

namespace prism::selftest {

struct Result {
    // 0: no test failed; 1: a test failed, or no report could be written.
    int exitCode = 1;
    std::filesystem::path report;  // where it was written
};

// `report` empty: a dated name in the current folder, or the temporary one. A
// file that is not a self-test report is not replaced.
// Progress and the closing instructions go to `out`.
PRISM_INTERNAL_API Result RunSelfTest(std::filesystem::path const& report, std::ostream& out);

} // namespace prism::selftest
