#!/usr/bin/env bash
# Builds oneTBB, Embree and Open Image Denoise (CPU device) on Linux (x86_64)
# from the source archives tools/deps.json pins, into versioned prefixes:
#
#   <root>/onetbb-<version>, <root>/embree-<version>, <root>/oidn-<version>
#
# Shared, Release. Embree uses oneTBB tasking against this oneTBB, without
# ISPC or tutorials; OIDN builds its CPU device (with the ISPC release
# deps.json pins, oidn.ispc_linux_sha256) against this oneTBB, with the RT
# filter only, and its device module finds this oneTBB through its run path.
# The process loads one oneTBB: neither Embree's nor OIDN's prefix holds one.
# The licences and third-party notices are copied to each prefix's top
# level, where the wheel and the packages collect them. The macOS builds are
# tools/build_onetbb_macos.sh, tools/build_embree_macos.sh and
# tools/ci/build_oidn_macos.sh.
#
#   tools/build_tbb_embree_oidn_linux.sh <work dir> <root> [jobs]
set -euo pipefail

if [ $# -lt 2 ]; then
    echo "usage: $0 <work dir> <root> [jobs]" >&2
    exit 2
fi
[ "$(uname)" = "Linux" ] || { echo "error: build_tbb_embree_oidn_linux.sh builds on Linux" >&2; exit 1; }
repo=$(cd "$(dirname "$0")/.." && pwd)
work=$(mkdir -p "$1" && cd "$1" && pwd)
root=$(mkdir -p "$2" && cd "$2" && pwd)
jobs=${3:-$(( $(nproc) > 2 ? $(nproc) - 2 : 1 ))}

read -r tbb_version tbb_tag tbb_repository tbb_sha512 embree_version embree_tag embree_repository embree_sha512 \
    oidn_version oidn_tag oidn_sha256 ispc_version ispc_sha256 < <(python3 -I - "$repo/tools/deps.json" <<'EOF'
import json, sys
d = json.load(open(sys.argv[1]))
t, e, o = d["onetbb"], d["embree"], d["oidn"]
print(t["version"], t["tag"], t["repository"], t["source_sha512"], e["version"], e["tag"], e["repository"],
      e["source_sha512"], o["version"], o["tag"], o["source_sha256"].lower(), o["ispc"],
      o["ispc_linux_sha256"].lower())
EOF
)
tbb="$root/onetbb-$tbb_version"
embree="$root/embree-$embree_version"
oidn="$root/oidn-$oidn_version"
for prefix in "$tbb" "$embree" "$oidn"; do
    [ ! -e "$prefix" ] || { echo "error: $prefix exists" >&2; exit 1; }
done
# The work tree's and the prefixes' paths in the binaries (__FILE__, debug information) as "src"
# and "deps", not the build machine's directories. CMake takes CFLAGS and CXXFLAGS at configure.
export CFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CFLAGS:+ $CFLAGS}"
export CXXFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CXXFLAGS:+ $CXXFLAGS}"
mkdir -p "$work/downloads"

# fetch <url> <file> <algorithm> <digest>: downloaded once, checked every time.
fetch() {
    if [ ! -f "$2" ]; then
        curl -fsSL --retry 5 -o "$2.part" "$1"
        mv "$2.part" "$2"
    fi
    echo "$4  $2" | "${3}sum" -c --status ||
        { echo "error: $2 does not match its ${3^^} digest in tools/deps.json" >&2; exit 1; }
}
# unpack <archive> <dir>: into a new directory of its own, without the top directory.
unpack() {
    rm -rf "$2" "$2.part"
    mkdir -p "$2.part"
    tar -xzf "$1" -C "$2.part" --strip-components=1
    mv "$2.part" "$2"
}
# build <name> <source> <prefix> <cmake options...>
build() {
    local name=$1 src=$2 prefix=$3 build="$work/build/$1"
    shift 3
    echo "== $name -> $prefix"
    rm -rf "$build"
    cmake -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=$prefix" \
        -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_POLICY_VERSION_MINIMUM=3.5 "$@" > "$work/$name.configure.log" 2>&1 ||
        { tail -40 "$work/$name.configure.log"; exit 1; }
    cmake --build "$build" -j "$jobs" > "$work/$name.build.log" 2>&1 || { tail -40 "$work/$name.build.log"; exit 1; }
    cmake --install "$build" > "$work/$name.install.log" 2>&1
}
no_tbb_copy() {
    if ls "$1/lib" | grep -q '^libtbb'; then
        echo "error: $1/lib contains a oneTBB library" >&2
        exit 1
    fi
}

start=$(date +%s)
archive="$work/downloads/onetbb-$tbb_tag.tar.gz"
fetch "https://github.com/$tbb_repository/archive/$tbb_tag.tar.gz" "$archive" sha512 "$tbb_sha512"
unpack "$archive" "$work/src/oneTBB-$tbb_version"
build onetbb "$work/src/oneTBB-$tbb_version" "$tbb" -DTBB_TEST=OFF -DTBB_EXAMPLES=OFF -DTBB_STRICT=OFF
cp "$work/src/oneTBB-$tbb_version/LICENSE.txt" "$work/src/oneTBB-$tbb_version/third-party-programs.txt" "$tbb/"

archive="$work/downloads/embree-$embree_tag.tar.gz"
fetch "https://github.com/$embree_repository/archive/$embree_tag.tar.gz" "$archive" sha512 "$embree_sha512"
unpack "$archive" "$work/src/embree-$embree_version"
build embree "$work/src/embree-$embree_version" "$embree" \
    -DEMBREE_TASKING_SYSTEM=TBB "-DTBB_DIR=$tbb/lib/cmake/TBB" "-DEMBREE_TBB_ROOT=$tbb" \
    -DEMBREE_ISPC_SUPPORT=OFF -DEMBREE_TUTORIALS=OFF -DEMBREE_TESTING_INSTALL_TESTS=OFF \
    -DEMBREE_SYCL_SUPPORT=OFF -DEMBREE_INSTALL_DEPENDENCIES=OFF
cp "$work/src/embree-$embree_version/LICENSE.txt" "$work/src/embree-$embree_version"/third-party-programs*.txt "$embree/"
no_tbb_copy "$embree"

archive="$work/downloads/ispc-v$ispc_version-linux.tar.gz"
fetch "https://github.com/ispc/ispc/releases/download/v$ispc_version/ispc-v$ispc_version-linux.tar.gz" \
    "$archive" sha256 "$ispc_sha256"
unpack "$archive" "$work/src/ispc-$ispc_version"
archive="$work/downloads/oidn-$oidn_version.src.tar.gz"
fetch "https://github.com/RenderKit/oidn/releases/download/$oidn_tag/oidn-$oidn_version.src.tar.gz" \
    "$archive" sha256 "$oidn_sha256"
unpack "$archive" "$work/src/oidn-$oidn_version"
# The device module is loaded by OIDN at run time; its run path names this oneTBB, not a system one.
build oidn "$work/src/oidn-$oidn_version" "$oidn" \
    "-DISPC_EXECUTABLE=$work/src/ispc-$ispc_version/bin/ispc" "-DTBB_ROOT=$tbb" \
    -DOIDN_DEVICE_CPU=ON -DOIDN_DEVICE_CUDA=OFF -DOIDN_DEVICE_HIP=OFF -DOIDN_DEVICE_SYCL=OFF \
    -DOIDN_FILTER_RT=ON -DOIDN_FILTER_RTLIGHTMAP=OFF -DOIDN_APPS=OFF -DOIDN_INSTALL_DEPENDENCIES=OFF \
    -DCMAKE_INSTALL_RPATH_USE_LINK_PATH=ON
cp "$work/src/oidn-$oidn_version/LICENSE.txt" "$oidn/"
cp "$work/src/oidn-$oidn_version"/third-party-programs*.txt "$oidn/" 2>/dev/null || true
no_tbb_copy "$oidn"
ls "$oidn/lib" | grep -q '^libOpenImageDenoise_device_cpu' ||
    { echo "error: $oidn/lib has no CPU device module" >&2; exit 1; }
echo "built $tbb, $embree and $oidn in $(( $(date +%s) - start )) s"
