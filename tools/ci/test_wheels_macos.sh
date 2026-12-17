#!/bin/sh
# The macOS wheels on every given CPython 3.12 or later (the macOS twin of
# tools/ci/manylinux/test_wheels.sh):
#
#   test_wheels_macos.sh <wheel dir> <work dir> <python>...
#
# <python> is the interpreter of each CPython to test (prismrt is cp312-abi3;
# free-threaded builds, which cannot load the stable ABI, are refused). Run from
# the repository: the wheel test reads tests/python/ and assets/.
#
# For each interpreter, in <work dir>/cp3XY:
# 1. A venv of that CPython with NumPy (tools/deps.json's wheel_checks
#    version, from PyPI) runs tests/python/wheel_install_test.py --wheel-dir:
#    a fresh venv, the wheels and NumPy installed with --no-index, the CPU
#    renders (fixed seed and sample count, no adaptive sampling: finite, not
#    black, the same on a second run), the denoised render, every loaded
#    module inside the venv, the base Python or the system, and each
#    companion's removal failing with its pip hint.
# Then, once:
# 2. Every version's renders are bit-identical to the first version's.
# 3. No installed Mach-O file of the wheels loads a Python library
#    (LC_LOAD_DYLIB), none but the prismrt extension modules (_prism*.so)
#    references a Python symbol (OpenUSD built without Python), and no OpenUSD
#    Python library or pxr package is installed.
# 4. Every run path (LC_RPATH) of the installed libraries is relative
#    (@loader_path or @executable_path).
set -eu

if [ $# -lt 3 ]; then
    echo "usage: $0 <wheel dir> <work dir> <python>..." >&2
    exit 2
fi
wheels=$(cd "$1" && pwd -P) work=$2
shift 2
mkdir -p "$work"
work=$(cd "$work" && pwd -P)
source=$(cd "$(dirname "$0")/../.." && pwd -P)
numpy=$(python3 -I -c "import json, sys; print(json.load(open(sys.argv[1]))['python']['wheel_checks']['numpy'])" \
    "$source/tools/deps.json")

versions=""
for python in "$@"; do
    tag=$("$python" -I -c 'import sys, sysconfig
if sys.version_info < (3, 12): sys.exit("CPython 3.12 or later needed, not %d.%d" % sys.version_info[:2])
if sysconfig.get_config_var("Py_GIL_DISABLED"): sys.exit("a free-threaded build cannot load the stable ABI")
print("cp%d%d" % sys.version_info[:2])')
    case " $versions " in *" $tag "*) echo "error: $tag given twice" >&2; exit 2 ;; esac
    versions="$versions $tag"
    echo "== $tag ($("$python" -V)): 1. install and CPU renders"
    runner=$work/$tag/runner
    rm -rf "$runner"
    "$python" -m venv "$runner"
    "$runner/bin/python" -m pip install --quiet --disable-pip-version-check "numpy==$numpy"
    (cd "$source" && "$runner/bin/python" -I tests/python/wheel_install_test.py --wheel-dir "$wheels" \
        --work-dir "$work/$tag")
done
versions=${versions# }
echo "CPython versions: $versions"

first=${versions%% *}
venv=$work/$first/venv
echo "== 2. the same pixels on every version"
renders=""
for version in $versions; do renders="$renders $version=$work/$version/out_wheel"; done
# shellcheck disable=SC2086
"$venv/bin/python" -I "$source/tools/ci/compare_wheel_renders.py" $renders

site=$("$venv/bin/python" -I -c "import sysconfig; print(sysconfig.get_paths()['platlib'])")
echo "== 3. Python libraries and symbols"
machos=0 bad=0
for file in $(find "$site"/prismrt* -type f); do
    case $(file -b "$file") in *Mach-O*) ;; *) continue ;; esac
    machos=$((machos + 1))
    if otool -L "$file" | tail -n +2 | grep -i -E 'python'; then
        echo "error: $file loads a Python library" >&2
        bad=1
    fi
    case ${file##*/} in _prism*.so) continue ;; esac
    symbols=$(nm -u "$file" 2>/dev/null | grep -c -E '^[[:space:]]*_+Py' || true)
    if [ "$symbols" -gt 0 ]; then
        echo "error: $file references $symbols Python symbols" >&2
        bad=1
    fi
done
python_files=$(find "$site"/prismrt* \( -name 'libusd_python*' -o -name 'libboost_python*' -o -name pxr \) -print)
if [ -n "$python_files" ]; then
    echo "error: OpenUSD's Python parts are installed: $python_files" >&2
    bad=1
fi
[ "$machos" -gt 0 ] || { echo "error: no Mach-O files under $site/prismrt*" >&2; exit 1; }
[ "$bad" -eq 0 ] || exit 1
echo "$machos Mach-O files: none loads a Python library, only _prism*.so reference Python symbols"

echo "== 4. run paths"
count=0
for file in $(find "$site"/prismrt* -type f \( -name '*.dylib' -o -name '*.so' \)); do
    count=$((count + 1))
    for entry in $(otool -l "$file" | awk '/cmd LC_RPATH/ { getline; getline; print $2 }'); do
        case $entry in
            @loader_path*|@executable_path*) ;;
            *) echo "error: $file has the run path $entry" >&2; bad=1 ;;
        esac
    done
done
[ "$bad" -eq 0 ] || exit 1
echo "$count libraries: every run path relative"
echo "OK"
