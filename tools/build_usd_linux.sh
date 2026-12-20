#!/usr/bin/env bash
# Builds stock OpenUSD (no patches) with imaging, usdview, MaterialX and the
# OpenColorIO plugin against the OpenColorIO of the stock image libraries
# (tools/build_image_deps_linux.sh), into a versioned prefix of its own:
#
#   <root>/openusd-<version>-ocio<version>-stock[-nogpu][-nopython]
#
# Versions come from tools/deps.json. The other prefixes are expected under
# <root> by their versioned names (onetbb-<v>, opensubdiv-<v>,
# materialx-<v>, image-deps-oiio<v>-ocio<v>); PRISM_PYTHON_ROOT is a Python
# of deps.json's version (python.version) with its headers and libraries.
# OpenUSD's sources are cloned at the tag from GitHub, or from
# OPENUSD_SOURCE (a local clone) when it is set.
#
#   [PRISM_PYTHON_ROOT=<python prefix>] tools/build_usd_linux.sh [options] <work dir> <root> [jobs]
#     --no-gpu      no Storm, GL, hgi, usdview or OpenColorIO plugin: the
#                   imaging libraries PrismRT uses (hd, hio, usdImaging,
#                   hdMtlx) only, without OpenGL or X11
#     --no-python   no Python bindings (and no usdview): the libraries link
#                   no libpython, and PRISM_PYTHON_ROOT is not needed
# The prefix names the parts left out.
set -euo pipefail

gpu=ON with_python=ON
while [ $# -gt 0 ]; do
    case $1 in
        --no-gpu) gpu=OFF; shift ;;
        --no-python) with_python=OFF; shift ;;
        -*) echo "unknown option $1" >&2; exit 2 ;;
        *) break ;;
    esac
done
if [ $# -lt 2 ] || { [ $with_python = ON ] && [ -z "${PRISM_PYTHON_ROOT:-}" ]; }; then
    echo "usage: [PRISM_PYTHON_ROOT=<python prefix>] $0 [--no-gpu] [--no-python] <work dir> <root> [jobs]" >&2
    exit 2
fi
repo=$(cd "$(dirname "$0")/.." && pwd)
work=$(mkdir -p "$1" && cd "$1" && pwd)
root=$(cd "$2" && pwd)
jobs=${3:-$(( $(nproc) > 2 ? $(nproc) - 2 : 1 ))}

read -r usd_version usd_tag tbb osd mtlx python oiio ocio < <(python3 -I - "$repo/tools/deps.json" <<'EOF'
import json, sys
d = json.load(open(sys.argv[1]))
v = {p["name"]: p["version"] for p in d["image_deps"]["packages"]}
print(d["openusd"]["version"], d["openusd"]["tag"], d["onetbb"]["version"], d["opensubdiv"]["version"],
      d["materialx"]["version"], d["python"]["version"], v["openimageio"], v["opencolorio"])
EOF
)
images="$root/image-deps-oiio$oiio-ocio$ocio"
prefix="$root/openusd-$usd_version-ocio$ocio-stock"
[ $gpu = ON ] || prefix="$prefix-nogpu"
[ $with_python = ON ] || prefix="$prefix-nopython"
for dir in "$root/onetbb-$tbb" "$root/opensubdiv-$osd" "$root/materialx-$mtlx" "$images"; do
    [ -d "$dir" ] || { echo "error: missing prefix $dir" >&2; exit 1; }
done
python_options=(-DPXR_ENABLE_PYTHON_SUPPORT=OFF)
if [ $with_python = ON ]; then
    py="$PRISM_PYTHON_ROOT/bin/python$python"
    [ -x "$py" ] || { echo "error: no Python $python at $py" >&2; exit 1; }
    export PATH="$PRISM_PYTHON_ROOT/bin:$PATH"
    python_options=(-DPXR_ENABLE_PYTHON_SUPPORT=ON "-DPython3_EXECUTABLE=$py" "-DPython3_ROOT_DIR=$PRISM_PYTHON_ROOT"
                    -DPXR_PYTHON_INSTALL_DIR=lib/python)
fi
# usdview needs Storm and the bindings.
usdview=OFF
[ $gpu = ON ] && [ $with_python = ON ] && usdview=ON

src="$work/openusd-$usd_version"
for attempt in 1 2 3 4; do  # the network fails now and then: backoff 10, 20, 30 s
    rm -rf "${src:?}"
    git clone --quiet --depth 1 --config core.autocrlf=false --branch "$usd_tag" \
        "${OPENUSD_SOURCE:-https://github.com/PixarAnimationStudios/OpenUSD}" "$src" && break
    [ "$attempt" -lt 4 ] || { echo "error: git clone of OpenUSD failed" >&2; exit 1; }
    sleep $((attempt * 10))
done

start=$(date +%s)
# The work tree's and the prefixes' paths in the binaries (__FILE__, debug information) as "src"
# and "deps", not the build machine's directories. CMake takes CFLAGS and CXXFLAGS at configure.
export CFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CFLAGS:+ $CFLAGS}"
export CXXFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CXXFLAGS:+ $CXXFLAGS}"
cmake -S "$src" -B "$src/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    "-DCMAKE_INSTALL_PREFIX=$prefix" -DCMAKE_INSTALL_LIBDIR=lib "${python_options[@]}" \
    "-DTBB_DIR=$root/onetbb-$tbb/lib/cmake/TBB" -DPXR_FIND_TBB_IN_CONFIG=ON \
    "-DOpenSubdiv_DIR=$root/opensubdiv-$osd/lib/cmake/OpenSubdiv" \
    "-DOPENSUBDIV_INCLUDE_DIR=$root/opensubdiv-$osd/include/opensubdiv" \
    "-DMaterialX_DIR=$root/materialx-$mtlx/lib/cmake/MaterialX" \
    -DPXR_BUILD_TESTS=OFF -DPXR_BUILD_EXAMPLES=OFF -DPXR_BUILD_TUTORIALS=OFF -DPXR_BUILD_DOCUMENTATION=OFF \
    -DPXR_BUILD_HTML_DOCUMENTATION=OFF -DPXR_BUILD_IMAGING=ON -DPXR_BUILD_USD_IMAGING=ON "-DPXR_BUILD_USDVIEW=$usdview" \
    "-DPXR_BUILD_GPU_SUPPORT=$gpu" -DPXR_ENABLE_GL_SUPPORT=$gpu -DPXR_ENABLE_MATERIALX_SUPPORT=ON \
    -DPXR_BUILD_USD_TOOLS=ON "-DPXR_BUILD_OPENCOLORIO_PLUGIN=$gpu" "-DOCIO_LOCATION=$images" \
    > "$work/openusd.configure.log" 2>&1 || { tail -40 "$work/openusd.configure.log"; exit 1; }
# usdzip includes usdUtilsValidators' validatorTokens.h, copied into the build tree by that
# project, without depending on it: build the owner first so the order does not depend on
# the scheduler.
if [ -d "$src/build/pxr/usdValidation/usdUtilsValidators" ]; then
    cmake --build "$src/build" --target usdUtilsValidators -j "$jobs" > "$work/openusd.validators.log" 2>&1 ||
        { grep -E 'error:|FAILED' "$work/openusd.validators.log" | head -20; exit 1; }
fi
cmake --build "$src/build" --target install -j "$jobs" > "$work/openusd.build.log" 2>&1 ||
    { grep -E 'error:|FAILED' "$work/openusd.build.log" | head -20; exit 1; }
[ $usdview = OFF ] || cp "$src/pxr/usdImaging/bin/usdview/usdview.py" "$prefix/lib/python/usdview.py"
cp "$src/LICENSE.txt" "$src/NOTICE.txt" "$prefix/"
[ ! -d "$prefix/include/tbb" ] || { echo "error: legacy TBB headers in the OpenUSD install" >&2; exit 1; }
echo "built $prefix in $(( $(date +%s) - start )) s"
