// prism_python.exe, the Python of the Windows package's launchers: python.exe's
// program with PrismRT's application manifest. OpenUSD and MaterialX use narrow
// file names and environment variables, which its UTF-8 code page makes valid
// for a package or a scene in any folder.
#define Py_LIMITED_API 0x030C0000
#include <Python.h>

int wmain(int argc, wchar_t** argv)
{
    return Py_Main(argc, argv);
}
