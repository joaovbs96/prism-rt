// prism_cli_batch: runs several of the CLI's render test cases in one process
// (tests/common/render_case_batch.h). Each case runs runStandaloneCli, the
// same compiled function PrismRT's main runs; the process teardown below,
// the same as src/cli/main.cpp's, runs once after the last case.

#include "standalone_cli.h"
#include "render_case_batch.h"

#include <prism/renderer.h>
#include "core/exit_guard.h"
#include "core/process_exit.h"

#include <cstdio>
#include <iostream>

int main(int argc, char** argv)
{
    const int result = prism::testing::RunRenderCaseBatch(argc, argv, "PrismRT", runStandaloneCli);
    prism::finishDeviceTeardowns();
    prism::finishLibraryTeardown();
    std::cout.flush();
    std::fflush(stdout);
    prism::exit_guard::SetExitStatus(result);
    return result;
}
