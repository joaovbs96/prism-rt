#!/usr/bin/env bash
# Builds OpenSubdiv, MaterialX and OpenUSD on Linux, the way build_usd_stack.ps1 builds them on
# Windows: separate prefixes, oneTBB through its CMake package, OpenColorIO for usdview's colour
# correction (hdx), usdview with the pinned Python modules.
#
#   tools/ci/build_usd_stack_linux.sh --prefix DIR --tbb DIR --ocio DIR --source DIR [options]
#     --prefix DIR   installs into DIR/osd, DIR/mtlx and DIR/usd
#     --tbb DIR      a oneTBB install (lib/cmake/TBB)
#     --ocio DIR     an OpenColorIO install (the image libraries' prefix, PRISM_IMAGE_DEPS_PREFIX:
#                    a shared one, so usd_hdx and PrismRT load the same library)
#     --source DIR   where the sources are cloned (replaced)
#     --python EXE   the Python of tools/deps.json (default: python3 on PATH)
#     --jobs N       parallel jobs (default: cores - 2)
#     --usd-only     OpenUSD alone, against existing DIR/osd and DIR/mtlx
#     --skip-pip     use the Python's installed PySide6/PyOpenGL (still checked)
#
# The tags and pip versions come from tools/deps.json; OpenUSD is built as released, without
# source changes.
set -euo pipefail

repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
prefix="" tbb="" ocio="" src="" python=python3 jobs=$(( $(nproc) - 2 )) usd_only=0 skip_pip=0
while [[ $# -gt 0 ]]; do
    case $1 in
        --prefix) prefix=$2; shift 2 ;;
        --tbb) tbb=$2; shift 2 ;;
        --ocio) ocio=$2; shift 2 ;;
        --source) src=$2; shift 2 ;;
        --python) python=$2; shift 2 ;;
        --jobs) jobs=$2; shift 2 ;;
        --usd-only) usd_only=1; shift ;;
        --skip-pip) skip_pip=1; shift ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
[[ -n $prefix && -n $tbb && -n $ocio && -n $src ]] || { echo "--prefix, --tbb, --ocio and --source are required" >&2; exit 2; }
[[ -d $tbb/lib/cmake/TBB ]] || { echo "no oneTBB CMake package under $tbb" >&2; exit 1; }
(( jobs > 0 )) || jobs=1

dep() { "$python" -c "import json, sys; d = json.load(open('$repo/tools/deps.json')); print(d['$1']['$2'])"; }
osd_tag=$(dep opensubdiv tag); mtlx_tag=$(dep materialx tag); usd_tag=$(dep openusd tag)
osd=$prefix/osd mtlx=$prefix/mtlx usd=$prefix/usd
mkdir -p "$src"

run() { echo "== $1"; shift; "$@"; }
clone() {  # clone <url> <tag> <dest>: core.autocrlf=false, the repository byte for byte
    local attempt
    for attempt in 1 2 3 4; do  # the network fails now and then: backoff 10, 20, 30 s
        if [ -d "$3/.git" ] && [ "$(git -C "$3" describe --tags --exact-match 2>/dev/null)" = "$2" ]; then
            echo "reusing $3 at $2"
            return 0
        fi
        rm -rf "$3"
        run "clone $1 $2" git clone --quiet --depth 1 --config core.autocrlf=false --branch "$2" "$1" "$3" && return 0
        (( attempt == 4 )) || sleep $((attempt * 10))
    done
    return 1
}
common=(-G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5)

# usdview is only built when its Python modules are importable.
if (( ! skip_pip )); then
    mapfile -t requirements < <("$python" -c "import json; d = json.load(open('$repo/tools/deps.json'))
packages = d['python']['packages']
for name in sorted(packages): print(f'{name}=={packages[name]}')")
    (( ${#requirements[@]} == 0 )) || run "pip modules for usdview" "$python" "$repo/tools/ci/retry.py" -- "$python" -m pip install --disable-pip-version-check "${requirements[@]}"
fi
run "check the usdview Python modules" "$python" -c "import PySide6, OpenGL; print('PySide6', PySide6.__version__, 'PyOpenGL', OpenGL.__version__)"

if (( ! usd_only )); then
    clone https://github.com/PixarAnimationStudios/OpenSubdiv "$osd_tag" "$src/opensubdiv"
    run "configure OpenSubdiv" cmake -S "$src/opensubdiv" -B "$src/opensubdiv/build" "${common[@]}" \
        -DCMAKE_INSTALL_PREFIX="$osd" -DBUILD_SHARED_LIBS=ON -DNO_TUTORIALS=1 -DNO_EXAMPLES=1 \
        -DNO_REGRESSION=1 -DNO_TESTS=1 -DNO_DOC=1 -DNO_CLEW=1 -DNO_CUDA=1 -DNO_OPENCL=1 -DNO_DX=1 \
        -DNO_PTEX=1 -DNO_GLFW=1 -DNO_TBB=1
    run "build OpenSubdiv" cmake --build "$src/opensubdiv/build" --target install -j"$jobs"

    clone https://github.com/AcademySoftwareFoundation/MaterialX "$mtlx_tag" "$src/materialx"
    run "configure MaterialX" cmake -S "$src/materialx" -B "$src/materialx/build" "${common[@]}" \
        -DCMAKE_INSTALL_PREFIX="$mtlx" -DMATERIALX_BUILD_SHARED_LIBS=ON \
        -DMATERIALX_BUILD_GEN_MDL=ON -DMATERIALX_BUILD_GEN_GLSL=ON -DMATERIALX_BUILD_GEN_OSL=ON \
        -DMATERIALX_BUILD_GEN_ESSL=ON -DMATERIALX_BUILD_GEN_MSL=ON -DMATERIALX_BUILD_PYTHON=OFF \
        -DMATERIALX_BUILD_VIEWER=OFF -DMATERIALX_BUILD_GRAPH_EDITOR=OFF -DMATERIALX_BUILD_RENDER=ON \
        -DMATERIALX_BUILD_TESTS=OFF -DMATERIALX_INSTALL_PYTHON=OFF -DMATERIALX_BUILD_DOCS=OFF
    run "build MaterialX" cmake --build "$src/materialx/build" --target install -j"$jobs"
fi
for config in "$osd/lib/cmake/OpenSubdiv" "$mtlx/lib/cmake/MaterialX"; do
    [[ -d $config ]] || { echo "missing $config" >&2; exit 1; }
done

clone https://github.com/PixarAnimationStudios/OpenUSD "$usd_tag" "$src/openusd"
python_root=$("$python" -c "import sys; print(sys.prefix)")
run "configure OpenUSD" cmake -S "$src/openusd" -B "$src/openusd/build" "${common[@]}" \
    -DCMAKE_INSTALL_PREFIX="$usd" -DPython3_EXECUTABLE="$(command -v "$python")" -DPython3_ROOT_DIR="$python_root" \
    -DTBB_DIR="$tbb/lib/cmake/TBB" -DPXR_FIND_TBB_IN_CONFIG=ON -DPXR_PYTHON_INSTALL_DIR=lib/python \
    -DOpenSubdiv_DIR="$osd/lib/cmake/OpenSubdiv" -DOPENSUBDIV_INCLUDE_DIR="$osd/include/opensubdiv" \
    -DMaterialX_DIR="$mtlx/lib/cmake/MaterialX" \
    -DPXR_BUILD_TESTS=OFF -DPXR_BUILD_EXAMPLES=OFF -DPXR_BUILD_TUTORIALS=OFF \
    -DPXR_BUILD_DOCUMENTATION=OFF -DPXR_BUILD_HTML_DOCUMENTATION=OFF \
    -DPXR_BUILD_IMAGING=ON -DPXR_BUILD_USD_IMAGING=ON -DPXR_BUILD_USDVIEW=ON \
    -DPXR_BUILD_GPU_SUPPORT=ON -DPXR_ENABLE_PYTHON_SUPPORT=ON \
    -DPXR_ENABLE_MATERIALX_SUPPORT=ON -DPXR_BUILD_USD_TOOLS=ON \
    -DPXR_BUILD_OPENCOLORIO_PLUGIN=ON -DOCIO_LOCATION="$ocio"
# usdzip includes usdUtilsValidators' validatorTokens.h, copied into the build tree by that
# project, without depending on it: build the owner first so the order does not depend on
# the scheduler.
if [ -d "$src/openusd/build/pxr/usdValidation/usdUtilsValidators" ]; then
    run "build usdUtilsValidators" cmake --build "$src/openusd/build" --target usdUtilsValidators -j"$jobs"
fi
run "build OpenUSD" cmake --build "$src/openusd/build" --target install -j"$jobs"

# usd_hdx links the OpenColorIO of --ocio (not a copy in the install), and no legacy TBB headers.
ldd "$usd/lib/libusd_hdx.so" | grep -q "libOpenColorIO" || { echo "usd_hdx does not link OpenColorIO" >&2; exit 1; }
[[ -z $(find "$usd" -name 'libOpenColorIO*' -print -quit) ]] || { echo "the OpenUSD install contains OpenColorIO" >&2; exit 1; }
[[ ! -d $usd/include/tbb ]] || { echo "legacy TBB headers in the OpenUSD install" >&2; exit 1; }

# The package script needs usdview's entry point, which the install provides as a wrapper only.
cp "$src/openusd/pxr/usdImaging/bin/usdview/usdview.py" "$usd/lib/python/usdview.py"
cp "$src/openusd/LICENSE.txt" "$usd/"
cp "$src/openusd/NOTICE.txt" "$usd/" 2>/dev/null || true
rm -rf "$usd/patches"
echo "OpenSubdiv $osd, MaterialX $mtlx, OpenUSD $usd"
