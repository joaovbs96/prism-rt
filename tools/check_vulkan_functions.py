"""Every core Vulkan function the Vulkan device calls by name is in
src/device/vulkan/vulkan_functions.inc.

Builds that open the Vulkan loader at run time (VK_NO_PROTOTYPES, every
platform but Windows) see only the functions of that table: a call missing
from it compiles on Windows and fails elsewhere. Calls through a member or a
pointer (extension functions from vkGetDeviceProcAddr) are not counted.

usage: check_vulkan_functions.py [SOURCE_DIR]
"""

import pathlib
import re
import sys


def main() -> int:
    root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else pathlib.Path(__file__).resolve().parents[1])
    directory = root / "src" / "device" / "vulkan"
    table = set(re.findall(r"PRISM_VULKAN_FUNCTION\((vk\w+)\)", (directory / "vulkan_functions.inc").read_text()))
    if not table:
        print("no functions found in vulkan_functions.inc")
        return 1
    missing = {}
    for path in sorted(directory.iterdir()):
        if path.suffix not in (".cpp", ".h", ".mm", ".hpp"):
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
        text = re.sub(r"//[^\n]*", "", text)
        for match in re.finditer(r"(?<![\w.>:])(vk[A-Z]\w*)\s*\(", text):
            if match.group(1) not in table:
                missing.setdefault(match.group(1), set()).add(path.name)
    for name in sorted(missing):
        print(f"{name} is called ({', '.join(sorted(missing[name]))}) but missing from vulkan_functions.inc")
    if missing:
        return 1
    print(f"{len(table)} functions; every call is in the table")
    return 0


if __name__ == "__main__":
    sys.exit(main())
