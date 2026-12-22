#include "cli_program.h"
#include "standalone_cli.h"

#include <prism/renderer.h>
#include "core/exit_guard.h"
#include "core/process_exit.h"

#include <cstdio>
#include <iostream>

int RunCliProgram(int argc, char** argv)
{
    const int result = runStandaloneCli(argc, argv);
    // A GPU device still being destroyed on its own thread ends before the
    // process does.
    prism::finishDeviceTeardowns();
    // The stage was released inside runStandaloneCli; see the header.
    prism::finishLibraryTeardown();
    // Redirected stdout is fully buffered: flush it here, not in the process
    // exit path (static destructors, DLL detach, the GPU driver's among
    // them), where the last lines ("Rendered", [PrismProfile] when requested) were
    // sometimes lost on Vulkan runs that still exited with 0.
    std::cout.flush();
    std::fflush(stdout);
    prism::exit_guard::SetExitStatus(result);
    return result;
}
