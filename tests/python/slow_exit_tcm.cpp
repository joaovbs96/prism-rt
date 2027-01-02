// A stand-in for libtcm.so.1, the thread composability manager that oneTBB
// opens by name where a system has it. It refuses every connection, so oneTBB
// schedules as without it, and its exit handler takes long: a process that
// closes the library meanwhile crashes on return to the handler.

#include <cstdio>
#include <unistd.h>

namespace {

struct SlowExit {
    ~SlowExit()
    {
        std::fputs("tcm exit handler starts\n", stderr);
        usleep(300 * 1000);
        std::fputs("tcm exit handler ends\n", stderr);
    }
} slowExit;

constexpr int kRefused = 1;  // any tcm_result_t but TCM_RESULT_SUCCESS (0)

} // namespace

#define PRISM_TCM_FUNCTION(name) \
    extern "C" __attribute__((visibility("default"))) int name() { return kRefused; }

PRISM_TCM_FUNCTION(tcmConnect)
PRISM_TCM_FUNCTION(tcmDisconnect)
PRISM_TCM_FUNCTION(tcmRequestPermit)
PRISM_TCM_FUNCTION(tcmGetPermitData)
PRISM_TCM_FUNCTION(tcmReleasePermit)
PRISM_TCM_FUNCTION(tcmIdlePermit)
PRISM_TCM_FUNCTION(tcmDeactivatePermit)
PRISM_TCM_FUNCTION(tcmActivatePermit)
PRISM_TCM_FUNCTION(tcmRegisterThread)
PRISM_TCM_FUNCTION(tcmUnregisterThread)
PRISM_TCM_FUNCTION(tcmGetVersionInfo)
