#!/usr/bin/env bash
# Builds OpenSubdiv, MaterialX and OpenUSD (with usdview and its OpenColorIO
# colour correction) on macOS (Apple silicon) into separate prefixes, from the
# upstream tags tools/deps.json names, without source patches. The macOS twin
# of tools/ci/build_usd_stack.ps1 (docs/building.md, docs/deployment.md).
#
# Usage:
#   tools/ci/build_usd_stack_macos.sh --source-dir DIR --prefix DIR \
#       --tbb-root DIR --ocio-root DIR [--python PYTHON] [--jobs N] \
#       [--usd-only] [--skip-pip-install] [--allow-python-version]
# --prefix DIR installs into DIR/osd, DIR/mtlx and DIR/usd; or pass
#   --osd-prefix, --materialx-prefix and --usd-prefix.
# --tbb-root: the oneTBB PrismRT links (its lib/cmake/TBB).
# --ocio-root: the image libraries' prefix (PRISM_IMAGE_DEPS_PREFIX, built by
#   tools/build_image_deps_macos.sh) holding PrismRT's OpenColorIO, with its CMake package.
# --python: the Python of tools/deps.json (default: python3 on PATH), a venv
#   is fine; the pinned PySide6 and PyOpenGL are installed into it unless
#   --skip-pip-install (usdview is only built when they import).
# --usd-only: OpenUSD alone, against existing OpenSubdiv and MaterialX prefixes.
# --allow-python-version: build with another Python minor version than
#   tools/deps.json names (usdview and OpenUSD's Python modules then need it).
# --no-python: OpenUSD for the Python wheels, as tools/build_usd_linux.sh
#   --no-gpu --no-python builds it on Linux: no Python bindings, usdview, GPU
#   imaging (Storm, GL, Metal, Hgi) or OpenColorIO plug-in. Its libraries
#   reference no Python symbols, so the wheels load in every CPython the
#   stable ABI covers. --python then only reads tools/deps.json, in any
#   version.
set -euo pipefail

source_dir="" prefix="" osd_prefix="" mtlx_prefix="" usd_prefix="" tbb_root="" ocio_root=""
python="python3" jobs="" usd_only=0 skip_pip=0 allow_python=0 no_python=0
while [ $# -gt 0 ]; do
    case "$1" in
        --source-dir) source_dir="$2"; shift 2 ;;
        --prefix) prefix="$2"; shift 2 ;;
        --osd-prefix) osd_prefix="$2"; shift 2 ;;
        --materialx-prefix) mtlx_prefix="$2"; shift 2 ;;
        --usd-prefix) usd_prefix="$2"; shift 2 ;;
        --tbb-root) tbb_root="$2"; shift 2 ;;
        --ocio-root) ocio_root="$2"; shift 2 ;;
        --python) python="$2"; shift 2 ;;
        --jobs) jobs="$2"; shift 2 ;;
        --usd-only) usd_only=1; shift ;;
        --skip-pip-install) skip_pip=1; shift ;;
        --allow-python-version) allow_python=1; shift ;;
        --no-python) no_python=1; shift ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done
fail() { echo "error: $*" >&2; exit 1; }
[ "$(uname)" = "Darwin" ] || fail "build_usd_stack_macos.sh builds on macOS"
[ -n "$source_dir" ] && [ -n "$tbb_root" ] && [ -n "$ocio_root" ] ||
    fail "usage: $0 --source-dir DIR (--prefix DIR | --osd-prefix DIR --materialx-prefix DIR --usd-prefix DIR) --tbb-root DIR --ocio-root DIR [--python PYTHON] [--jobs N] [--usd-only] [--skip-pip-install] [--allow-python-version] [--no-python]"
if [ -z "$prefix" ] && { [ -z "$osd_prefix" ] || [ -z "$mtlx_prefix" ] || [ -z "$usd_prefix" ]; }; then
    fail "pass --prefix, or all of --osd-prefix, --materialx-prefix and --usd-prefix"
fi
osd_prefix="${osd_prefix:-$prefix/osd}"; mtlx_prefix="${mtlx_prefix:-$prefix/mtlx}"; usd_prefix="${usd_prefix:-$prefix/usd}"
mkdir -p "$source_dir" "$osd_prefix" "$mtlx_prefix" "$usd_prefix"
abs() { (cd "$1" && pwd -P); }
source_dir=$(abs "$source_dir"); osd_prefix=$(abs "$osd_prefix"); mtlx_prefix=$(abs "$mtlx_prefix")
usd_prefix=$(abs "$usd_prefix"); tbb_root=$(abs "$tbb_root"); ocio_root=$(abs "$ocio_root")
parallel=(--parallel); [ -n "$jobs" ] && parallel=(--parallel "$jobs")

repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)
dep() { "$python" -I - "$repo/tools/deps.json" "$@" <<'EOF'
import json, sys
value = json.load(open(sys.argv[1]))
for key in sys.argv[2:]:
    # A list (image_deps packages) is indexed by its entries' names.
    value = next(v for v in value if v["name"] == key) if isinstance(value, list) else value[key]
print(value)
EOF
}
osd_tag=$(dep opensubdiv tag); mtlx_tag=$(dep materialx tag); usd_tag=$(dep openusd tag)
ocio_version=$(dep image_deps packages opencolorio version); python_version=$(dep python version)

python=$(command -v "$python") || fail "no Python $python"
found_python=$("$python" -c 'import sys; print("%d.%d" % sys.version_info[:2])')
if [ "$found_python" != "$python_version" ] && [ "$no_python" = 0 ]; then
    [ "$allow_python" = 1 ] || fail "Python $python_version expected (tools/deps.json), found $found_python at $python (--allow-python-version builds with it anyway)"
    echo "warning: Python $found_python instead of $python_version (tools/deps.json)" >&2
fi
python_bin=$(dirname "$python")
python_root=$("$python" -c 'import sys; print(sys.base_prefix)')
[ -d "$tbb_root/lib/cmake/TBB" ] || fail "no oneTBB CMake package under $tbb_root (lib/cmake/TBB)"
ocio_abi="$ocio_root/include/OpenColorIO/OpenColorABI.h"
[ -f "$ocio_abi" ] || fail "no OpenColorIO under $ocio_root"
found_ocio=$(sed -n 's/^#define OCIO_VERSION_FULL_STR[[:space:]]*"\([0-9.]*\)".*/\1/p' "$ocio_abi")
[ "$found_ocio" = "$ocio_version" ] || fail "OpenColorIO $ocio_version expected (tools/deps.json), $ocio_root has $found_ocio"
if [ "$usd_only" = 1 ]; then
    for config in "$osd_prefix/lib/cmake/OpenSubdiv" "$mtlx_prefix/lib/cmake/MaterialX"; do
        [ -d "$config" ] || fail "--usd-only: $config does not exist"
    done
fi
export CMAKE_OSX_ARCHITECTURES=arm64
# PrismRT's deployment target (CMAKE_OSX_DEPLOYMENT_TARGET in CMakeLists.txt),
# which the wheel's platform tag names; CMake reads it from the environment.
export MACOSX_DEPLOYMENT_TARGET=14.0
# The source tree's and the prefixes' paths in the binaries (__FILE__, debug information) as "src"
# and "deps/<name>", not the build machine's directories. CMake takes CFLAGS and CXXFLAGS at configure.
prefix_map="-ffile-prefix-map=$source_dir=src -ffile-prefix-map=$osd_prefix=deps/osd"
prefix_map+=" -ffile-prefix-map=$mtlx_prefix=deps/mtlx -ffile-prefix-map=$usd_prefix=deps/usd"
prefix_map+=" -ffile-prefix-map=$tbb_root=deps/onetbb -ffile-prefix-map=$ocio_root=deps/image-deps"
export CFLAGS="$prefix_map${CFLAGS:+ $CFLAGS}"
export CXXFLAGS="$prefix_map${CXXFLAGS:+ $CXXFLAGS}"
echo "OpenSubdiv $osd_tag -> $osd_prefix"
echo "MaterialX $mtlx_tag -> $mtlx_prefix"
echo "OpenUSD $usd_tag -> $usd_prefix (no source patches)"
echo "oneTBB $tbb_root, Python $found_python $python, OpenColorIO $found_ocio $ocio_root"

clone() { # url tag dest
    local attempt
    # A checkout of this tag left by an earlier attempt of the same step is kept, with its
    # build tree, so a retried build continues instead of starting over.
    if [ -d "$3/.git" ] && [ "$(git -C "$3" describe --tags --exact-match 2>/dev/null)" = "$2" ]; then
        echo "reusing $3 at $2"
        return 0
    fi
    for attempt in 1 2 3 4; do  # the network fails now and then: backoff 10, 20, 30 s
        rm -rf "$3"
        # core.autocrlf=false: the checkout matches the repository byte for byte.
        git clone --quiet --depth 1 --config core.autocrlf=false --branch "$2" "$1" "$3" && return 0
        [ "$attempt" = 4 ] || sleep $((attempt * 10))
    done
    return 1
}

# usdview is only built when its Python modules import; pyside6-uic generates
# its forms.
if [ "$no_python" = 0 ]; then
    if [ "$skip_pip" = 0 ]; then
        "$python" "$repo/tools/ci/retry.py" -- "$python" -m pip install --disable-pip-version-check \
            "PySide6==$(dep python packages PySide6)" "PyOpenGL==$(dep python packages PyOpenGL)"
    fi
    "$python" -c "import PySide6, OpenGL; print('PySide6', PySide6.__version__, 'PyOpenGL', OpenGL.__version__)"
    uic="$python_bin/pyside6-uic"
    [ -x "$uic" ] || fail "no pyside6-uic beside $python"
fi

if [ "$usd_only" = 0 ]; then
    osd_src="$source_dir/OpenSubdiv"
    clone https://github.com/PixarAnimationStudios/OpenSubdiv "$osd_tag" "$osd_src"
    cmake -S "$osd_src" -B "$osd_src/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$osd_prefix" \
        -DBUILD_SHARED_LIBS=ON -DNO_TUTORIALS=1 -DNO_EXAMPLES=1 -DNO_REGRESSION=1 -DNO_TESTS=1 \
        -DNO_DOC=1 -DNO_CLEW=1 -DNO_CUDA=1 -DNO_OPENCL=1 -DNO_DX=1 -DNO_PTEX=1 -DNO_GLFW=1 -DNO_TBB=1
    cmake --build "$osd_src/build" --target install "${parallel[@]}"

    mtlx_src="$source_dir/MaterialX"
    clone https://github.com/AcademySoftwareFoundation/MaterialX "$mtlx_tag" "$mtlx_src"
    cmake -S "$mtlx_src" -B "$mtlx_src/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$mtlx_prefix" -DMATERIALX_BUILD_SHARED_LIBS=ON \
        -DMATERIALX_BUILD_GEN_MDL=ON -DMATERIALX_BUILD_GEN_GLSL=ON -DMATERIALX_BUILD_GEN_OSL=ON \
        -DMATERIALX_BUILD_GEN_ESSL=ON -DMATERIALX_BUILD_GEN_MSL=ON -DMATERIALX_BUILD_PYTHON=OFF \
        -DMATERIALX_BUILD_VIEWER=OFF -DMATERIALX_BUILD_GRAPH_EDITOR=OFF -DMATERIALX_BUILD_RENDER=ON \
        -DMATERIALX_BUILD_TESTS=OFF -DMATERIALX_INSTALL_PYTHON=OFF -DMATERIALX_BUILD_DOCS=OFF
    cmake --build "$mtlx_src/build" --target install "${parallel[@]}"
fi

# OpenColorIO as hdx links it. The image libraries' OpenColorIO is shared; a
# static one from another prefix needs more: OpenUSD's FindOpenColorIO module
# links only libOpenColorIO.a, not the static libraries OpenColorIO itself
# needs (yaml-cpp, pystring, expat, minizip-ng, Imath, zlib...): built with undefined dynamic lookup for
# Python, libusd_hdx then loads with those symbols unresolved and aborts at
# run time. The full link closure comes from OpenColorIO's own CMake package,
# resolved by a probe project. Each static archive is loaded hidden
# (-load_hidden): hdx keeps a private copy instead of exporting OpenColorIO's
# symbols, which other libraries in the process (a static OpenColorIO
# PrismRT links) would otherwise bind to.
ocio_libraries=""
if [ "$no_python" = 1 ]; then
    : # no hdx: OpenUSD needs no OpenColorIO
elif ls "$ocio_root"/lib/libOpenColorIO*.dylib >/dev/null 2>&1; then
    ocio_libraries=$(ls "$ocio_root"/lib/libOpenColorIO.dylib)
else
    probe="$source_dir/ocio_link_probe"
    rm -rf "$probe"; mkdir -p "$probe"
    cat > "$probe/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.24)
project(ocio_link_probe C CXX)
find_package(OpenColorIO REQUIRED CONFIG)
file(WRITE "${CMAKE_BINARY_DIR}/probe.cpp" "int ocio_link_probe() { return 0; }\n")
add_library(probe SHARED "${CMAKE_BINARY_DIR}/probe.cpp")
target_link_libraries(probe PRIVATE OpenColorIO::OpenColorIO)
EOF
    cmake -S "$probe" -B "$probe/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_PREFIX_PATH="$ocio_root" >/dev/null
    link=$(sed -n '/^build [^:]*libprobe\.dylib:/,/^$/s/^[[:space:]]*LINK_LIBRARIES = //p' "$probe/build/build.ninja")
    [ -n "$link" ] || fail "could not read OpenColorIO's link closure from $probe/build/build.ninja"
    for item in $link; do
        case "$item" in
            *.a) ocio_libraries="$ocio_libraries${ocio_libraries:+;}-Wl,-load_hidden,$item" ;;
            -framework) framework=1 ;;
            *) if [ "${framework:-0}" = 1 ]; then
                   ocio_libraries="$ocio_libraries${ocio_libraries:+;}-Wl,-framework,$item"; framework=0
               else
                   ocio_libraries="$ocio_libraries${ocio_libraries:+;}$item"
               fi ;;
        esac
    done
    case "$ocio_libraries" in *libOpenColorIO.a*) ;; *) fail "OpenColorIO's link closure has no libOpenColorIO.a: $link" ;; esac
fi
[ "$no_python" = 1 ] || echo "OpenColorIO for hdx: $ocio_libraries"

# OpenUSD: Python modules in lib/python (prism_env.sh, the package and the
# tests expect that layout); undefined dynamic lookup so the modules load in
# any Python of that version. With --no-python, the imaging libraries the
# wheels carry (Hydra, usdImaging, Hio) and no GPU imaging: OpenUSD derives
# PXR_BUILD_GPU_SUPPORT from GL, Metal and Vulkan support, and Metal is on by
# default on macOS.
if [ "$no_python" = 1 ]; then
    usd_options=(-DPXR_ENABLE_PYTHON_SUPPORT=OFF -DPXR_BUILD_USDVIEW=OFF -DPXR_BUILD_USD_TOOLS=ON
        -DPXR_BUILD_GPU_SUPPORT=OFF -DPXR_ENABLE_GL_SUPPORT=OFF -DPXR_ENABLE_METAL_SUPPORT=OFF
        -DPXR_BUILD_OPENCOLORIO_PLUGIN=OFF)
else
    usd_options=(-DPython3_EXECUTABLE="$python" -DPython3_ROOT_DIR="$python_root"
        -DPXR_PY_UNDEFINED_DYNAMIC_LOOKUP=ON -DPXR_PYTHON_SHEBANG="$python" -DPYSIDEUICBINARY="$uic"
        -DPXR_PYTHON_INSTALL_DIR=lib/python
        -DPXR_ENABLE_PYTHON_SUPPORT=ON -DPXR_BUILD_USDVIEW=ON -DPXR_BUILD_USD_TOOLS=ON -DPXR_BUILD_GPU_SUPPORT=ON
        -DPXR_BUILD_OPENCOLORIO_PLUGIN=ON -DOCIO_LOCATION="$ocio_root" "-DOCIO_LIBRARY=$ocio_libraries")
fi
usd_src="$source_dir/OpenUSD"
clone https://github.com/PixarAnimationStudios/OpenUSD "$usd_tag" "$usd_src"
cmake -S "$usd_src" -B "$usd_src/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$usd_prefix" \
    -DTBB_DIR="$tbb_root/lib/cmake/TBB" -DPXR_FIND_TBB_IN_CONFIG=ON \
    -DOpenSubdiv_DIR="$osd_prefix/lib/cmake/OpenSubdiv" \
    -DOPENSUBDIV_INCLUDE_DIR="$osd_prefix/include/opensubdiv" \
    -DMaterialX_DIR="$mtlx_prefix/lib/cmake/MaterialX" \
    -DPXR_BUILD_TESTS=OFF -DPXR_BUILD_EXAMPLES=OFF -DPXR_BUILD_TUTORIALS=OFF \
    -DPXR_BUILD_DOCUMENTATION=OFF -DPXR_BUILD_HTML_DOCUMENTATION=OFF \
    -DPXR_BUILD_IMAGING=ON -DPXR_BUILD_USD_IMAGING=ON -DPXR_ENABLE_MATERIALX_SUPPORT=ON \
    "${usd_options[@]}"
# usdzip includes usdUtilsValidators' validatorTokens.h, copied into the build tree by that
# project, without depending on it: build the owner first so the order does not depend on
# the scheduler.
if [ -d "$usd_src/build/pxr/usdValidation/usdUtilsValidators" ]; then
    cmake --build "$usd_src/build" --target usdUtilsValidators "${parallel[@]}"
fi
cmake --build "$usd_src/build" --target install "${parallel[@]}"

[ ! -d "$usd_prefix/include/tbb" ] || fail "the OpenUSD install has legacy TBB headers: built against the wrong TBB"
if [ "$no_python" = 1 ]; then
    # Checks: no library or plug-in of the install references a Python symbol
    # or library.
    for library in "$usd_prefix"/lib/*.dylib "$usd_prefix"/plugin/usd/*.dylib; do
        [ -f "$library" ] || continue
        symbols=$(nm -u "$library")
        if grep -q -E '^[[:space:]]*_+Py' <<<"$symbols"; then
            fail "$(basename "$library") references Python symbols"
        fi
        if grep -q -i -E 'python' <<<"$(otool -L "$library")"; then
            fail "$(basename "$library") links a Python library"
        fi
    done
else
    # Checks: hdx has OpenColorIO, resolves its dependencies inside itself and
    # exports none of OpenColorIO's symbols; usdview built.
    hdx="$usd_prefix/lib/libusd_hdx.dylib"
    # (Symbol tables read once: grep -q in a pipe would fail it under pipefail.)
    hdx_defined=$(nm -gU "$hdx"); hdx_undefined=$(nm -u "$hdx")
    grep -q 'OpenColorIO_v' <<<"$(nm "$hdx" 2>/dev/null)" ||
        fail "libusd_hdx contains no OpenColorIO: OpenUSD was built without it"
    if [ -z "${ocio_libraries##*load_hidden*}" ]; then
        if grep -q -E ' __ZN[KS]?[0-9]+OpenColorIO_v' <<<"$hdx_defined"; then
            fail "libusd_hdx exports OpenColorIO's symbols"
        fi
        if grep -q -E 'OpenColorIO_v|YAML|pystring' <<<"$hdx_undefined"; then
            fail "libusd_hdx leaves OpenColorIO or its dependencies unresolved"
        fi
    fi
    [ -d "$usd_prefix/lib/python/pxr/Usdviewq" ] || fail "usdview was not built (PySide6 or PyOpenGL missing?)"
    # The package script needs usdview's entry point as a module.
    cp "$usd_src/pxr/usdImaging/bin/usdview/usdview.py" "$usd_prefix/lib/python/usdview.py"
fi

# The packages and wheels ship OpenUSD's licence and notice, which the install does not copy.
cp "$usd_src/LICENSE.txt" "$usd_prefix/LICENSE.txt"
[ ! -f "$usd_src/NOTICE.txt" ] || cp "$usd_src/NOTICE.txt" "$usd_prefix/NOTICE.txt"
echo "OpenUSD $usd_tag installed in $usd_prefix"
