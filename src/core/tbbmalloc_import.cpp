// Process start-up: oneTBB (tbb12.dll) loads tbbmalloc.dll while it
// initializes, before main. A tbbmalloc that is not yet in the process gets
// an Authenticode check first (WinVerifyTrust with a revocation check of the
// whole chain): a delay on every start that grows on a slow network.
// tbb12 takes an already loaded tbbmalloc as is (GetModuleHandleEx), so
// prism.dll imports it: the loader then maps it with prism.dll's other
// imports, before any DLL initializer runs. TBB uses the same allocator
// either way.
#if defined(_WIN32)
#if __has_include(<oneapi/tbb/scalable_allocator.h>)
#include <oneapi/tbb/scalable_allocator.h>
#else
// Classic TBB (2020.x; cmake/compat/classic-tbb): the same function in the old
// header location.
#include <tbb/scalable_allocator.h>
#endif

// A use of an import keeps it in the import table. Nothing else refers to the
// variable, so the link names it (/INCLUDE in cmake/PrismCore.cmake) to keep
// it from /OPT:REF.
extern "C" void* volatile g_prismTbbmallocImport;
void* volatile g_prismTbbmallocImport = reinterpret_cast<void*>(&scalable_msize);
#endif
