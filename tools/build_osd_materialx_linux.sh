#!/usr/bin/env bash
# Builds OpenSubdiv and MaterialX on Linux, the libraries OpenUSD and PrismRT
# need, from their release tags (tools/deps.json) into versioned prefixes:
#
#   <root>/opensubdiv-<version>, <root>/materialx-<version>
#
# Shared, Release, with the options of tools/ci/build_usd_stack_linux.sh:
# OpenSubdiv without GPU back ends, tutorials or tests; MaterialX with its
# shader generators (MDL among them) and data libraries, without Python,
# viewers or tests. tools/build_usd_linux.sh finds both prefixes by these
# names.
#
#   tools/build_osd_materialx_linux.sh [--no-render] <work dir> <root> [jobs]
#     --no-render   no MaterialXRender libraries (they need OpenGL and X11
#                   headers; PrismRT and an OpenUSD without Storm do not use
#                   them)
set -euo pipefail

render=ON
while [ $# -gt 0 ]; do
    case $1 in
        --no-render) render=OFF; shift ;;
        -*) echo "unknown option $1" >&2; exit 2 ;;
        *) break ;;
    esac
done
if [ $# -lt 2 ]; then
    echo "usage: $0 [--no-render] <work dir> <root> [jobs]" >&2
    exit 2
fi
repo=$(cd "$(dirname "$0")/.." && pwd)
work=$(mkdir -p "$1" && cd "$1" && pwd)
root=$(mkdir -p "$2" && cd "$2" && pwd)
jobs=${3:-$(( $(nproc) > 2 ? $(nproc) - 2 : 1 ))}

read -r osd_version osd_tag mtlx_version mtlx_tag < <(python3 -I - "$repo/tools/deps.json" <<'EOF'
import json, sys
d = json.load(open(sys.argv[1]))
print(d["opensubdiv"]["version"], d["opensubdiv"]["tag"], d["materialx"]["version"], d["materialx"]["tag"])
EOF
)
osd="$root/opensubdiv-$osd_version"
mtlx="$root/materialx-$mtlx_version"
for prefix in "$osd" "$mtlx"; do
    [ ! -e "$prefix" ] || { echo "error: $prefix exists" >&2; exit 1; }
done
# The work tree's and the prefixes' paths in the binaries (__FILE__, debug information) as "src"
# and "deps", not the build machine's directories. CMake takes CFLAGS and CXXFLAGS at configure.
export CFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CFLAGS:+ $CFLAGS}"
export CXXFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CXXFLAGS:+ $CXXFLAGS}"

# build <name> <repository> <tag> <prefix> <cmake options...>
build() {
    local name=$1 url=$2 tag=$3 prefix=$4 src="$work/src/$1"
    shift 4
    for attempt in 1 2 3 4; do  # the network fails now and then: backoff 10, 20, 30 s
        rm -rf "$src"
        git clone --quiet --depth 1 --config core.autocrlf=false --branch "$tag" "$url" "$src" && break
        [ "$attempt" -lt 4 ] || { echo "error: git clone of $url failed" >&2; exit 1; }
        sleep $((attempt * 10))
    done
    echo "== $name $tag -> $prefix"
    cmake -S "$src" -B "$src/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
        "-DCMAKE_INSTALL_PREFIX=$prefix" -DCMAKE_INSTALL_LIBDIR=lib "$@" > "$work/$name.configure.log" 2>&1 ||
        { tail -40 "$work/$name.configure.log"; exit 1; }
    cmake --build "$src/build" --target install -j "$jobs" > "$work/$name.build.log" 2>&1 ||
        { grep -E 'error:|FAILED' "$work/$name.build.log" | head -20; exit 1; }
}

start=$(date +%s)
build opensubdiv https://github.com/PixarAnimationStudios/OpenSubdiv "$osd_tag" "$osd" \
    -DBUILD_SHARED_LIBS=ON -DNO_TUTORIALS=1 -DNO_EXAMPLES=1 -DNO_REGRESSION=1 -DNO_TESTS=1 -DNO_DOC=1 \
    -DNO_CLEW=1 -DNO_CUDA=1 -DNO_OPENCL=1 -DNO_DX=1 -DNO_PTEX=1 -DNO_GLFW=1 -DNO_TBB=1
cp "$work/src/opensubdiv/LICENSE.txt" "$osd/"
build materialx https://github.com/AcademySoftwareFoundation/MaterialX "$mtlx_tag" "$mtlx" \
    -DMATERIALX_BUILD_SHARED_LIBS=ON \
    -DMATERIALX_BUILD_GEN_MDL=ON -DMATERIALX_BUILD_GEN_GLSL=ON -DMATERIALX_BUILD_GEN_OSL=ON \
    -DMATERIALX_BUILD_GEN_ESSL=ON -DMATERIALX_BUILD_GEN_MSL=ON -DMATERIALX_BUILD_PYTHON=OFF \
    -DMATERIALX_BUILD_VIEWER=OFF -DMATERIALX_BUILD_GRAPH_EDITOR=OFF "-DMATERIALX_BUILD_RENDER=$render" \
    -DMATERIALX_BUILD_TESTS=OFF -DMATERIALX_INSTALL_PYTHON=OFF -DMATERIALX_BUILD_DOCS=OFF
for config in "$osd/lib/cmake/OpenSubdiv" "$mtlx/lib/cmake/MaterialX" "$mtlx/libraries"; do
    [ -d "$config" ] || { echo "error: missing $config" >&2; exit 1; }
done
echo "built $osd and $mtlx in $(( $(date +%s) - start )) s"
