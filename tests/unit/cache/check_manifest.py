"""Checks that Windows executables carry the application manifest of
resources/windows/prism.manifest: long paths, and UTF-8 as the code page. The
manifest is embedded as XML text in the executable's resources, so a byte
search finds it. Usage: check_manifest.py exe..."""
import sys

SETTINGS = {b"longPathAware": b"true", b"activeCodePage": b"UTF-8"}


def main(paths):
    failed = False
    for path in paths:
        with open(path, "rb") as f:
            data = f.read()
        ok = all(name in data and value in data[data.index(name):][:64] for name, value in SETTINGS.items())
        print(("ok   " if ok else "FAIL ") + path)
        failed |= not ok
    return 1 if failed or not paths else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
