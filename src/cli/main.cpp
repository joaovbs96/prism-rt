#include "cli_program.h"
#include "usd_messages.h"

int main(int argc, char** argv)
{
    prism::cli::ShowUsdMessages();
    return RunCliProgram(argc, argv);
}
