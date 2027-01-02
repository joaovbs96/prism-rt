#pragma once

// The command-line program: runStandaloneCli, then the teardown and exit
// status handling its process needs. The PrismRT executable's main and the
// `prismrt` command of the Python package (prismrt._prism_usd._cli_main) both
// run it, so the two give the same output and exit status.
int RunCliProgram(int argc, char** argv);
