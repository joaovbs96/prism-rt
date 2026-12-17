#pragma once

#include <functional>

namespace prism::testing {

// The body of a render tool's main: argv[0] is the tool's name, argv[1..]
// one case's arguments.
using RenderCaseEntry = std::function<int(int argc, char** argv)>;

// Runs the render cases of a batch manifest one after the other in this
// process (cmake/PrismRenderBatches.cmake writes the manifests), each through
// `entry`, the same function the tool's single-case main calls.
//
//     <tool> --manifest FILE [--junit FILE] [--log-dir DIR] [--list] [--shuffle SEED]
//
// The manifest is JSON: {"batch": NAME, "cases": [{"name": ..., "args":
// [...], "fail": [regex...], "labels": [...]}, ...]}.
//
// Per case, a "=== case NAME: start" line names the case and the equivalent
// single-process command line; the case's stdout and stderr go to
// <log dir>/NAME.log (file descriptors 1 and 2, so native writes and
// libraries' output are caught too), which is echoed after the case, then
// "=== case NAME: passed|failed (S s)". A case fails when the entry returns
// non-zero, throws, or its output matches one of its fail patterns. The
// remaining cases still run. The JUnit file (one testcase per case) is
// rewritten before and after each case: a case that never finishes (a crash,
// a timeout) is left in it as an error naming that case.
//
// PRISM_TEST_CASES=<regex> runs only the cases whose names match (searched,
// ECMAScript syntax). --list prints the case names. --shuffle runs the cases
// in a random order (seeded), to find cases that depend on an earlier one.
//
// Returns 0 when every selected case passed, 1 when one failed, 2 for a usage
// or manifest error.
int RunRenderCaseBatch(int argc, char** argv, const char* tool, const RenderCaseEntry& entry);

} // namespace prism::testing
