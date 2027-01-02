"""Answers platform.uname() without WMI on the Windows Pythons whose _wmi module is unsafe.

In Python 3.12, and in 3.13 before 3.13.4, a WMI query that times out leaves a
thread behind that closes an arbitrary handle of the process, which can crash
it later. ``import pxr`` asks platform.system(). This module fills platform's
cache first, from the sources Python uses when WMI does not answer.
"""

import sys


def fill_cache() -> None:
    if sys.platform != "win32" or not (3, 12) <= sys.version_info < (3, 13, 4):
        return
    try:
        import platform
        query = platform._wmi_query

        def no_wmi(*_):
            raise OSError("not supported")

        platform._wmi_query = no_wmi
        try:
            platform.uname().processor  # cached apart from the other fields
        finally:
            platform._wmi_query = query
    except Exception:  # an unknown platform module stays as it is
        pass


fill_cache()
