#!/usr/bin/env bash
# Builds Embree on macOS (Apple silicon) from the source archive tools/deps.json
# pins (embree: repository, tag, source_sha512) into a versioned prefix:
#
#   <root>/embree-<version>
#
# Shared, Release, oneTBB tasking against PrismRT's oneTBB (the prefix
# tools/build_onetbb_macos.sh builds: the process loads one oneTBB), no ISPC,
# no tutorials, for PrismRT's deployment target (CMAKE_OSX_DEPLOYMENT_TARGET
# in CMakeLists.txt), which the wheel's platform tag names. The licence and
# the third-party notices are copied to the prefix's top level, where the
# wheel and the packages collect them. Windows uses the binary release
# (tools/ci/fetch_prebuilt.ps1).
#
# Afterwards point PrismRT at it: embree_DIR=<prefix>/lib/cmake/embree-<version>.
#
#   tools/build_embree_macos.sh <work dir> <root> <oneTBB prefix> [jobs]
set -euo pipefail

if [ $# -lt 3 ]; then
    echo "usage: $0 <work dir> <root> <oneTBB prefix> [jobs]" >&2
    exit 2
fi
[ "$(uname)" = "Darwin" ] || { echo "error: build_embree_macos.sh builds on macOS" >&2; exit 1; }
repo=$(cd "$(dirname "$0")/.." && pwd)
work=$(mkdir -p "$1" && cd "$1" && pwd)
root=$(mkdir -p "$2" && cd "$2" && pwd)
tbb=$(cd "$3" && pwd)
cpus=$(sysctl -n hw.ncpu)
jobs=${4:-$(( cpus > 2 ? cpus - 2 : 1 ))}
export MACOSX_DEPLOYMENT_TARGET=14.0
[ -d "$tbb/lib/cmake/TBB" ] || { echo "error: no oneTBB CMake package under $tbb (lib/cmake/TBB)" >&2; exit 1; }

read -r version tag repository sha512 < <(python3 -I - "$repo/tools/deps.json" <<'EOF'
import json, sys
e = json.load(open(sys.argv[1]))["embree"]
print(e["version"], e["tag"], e["repository"], e["source_sha512"])
EOF
)
prefix="$root/embree-$version"
[ ! -e "$prefix" ] || { echo "error: $prefix exists" >&2; exit 1; }
# The work tree's and the prefixes' paths in the binaries (__FILE__, debug information) as "src"
# and "deps", not the build machine's directories. CMake takes CFLAGS and CXXFLAGS at configure.
export CFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CFLAGS:+ $CFLAGS}"
export CXXFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CXXFLAGS:+ $CXXFLAGS}"

archive="$work/downloads/embree-$tag.tar.gz"
mkdir -p "$work/downloads"
if [ ! -f "$archive" ]; then
    curl -fsSL --retry 5 -o "$archive.part" "https://github.com/$repository/archive/$tag.tar.gz"
    mv "$archive.part" "$archive"
fi
echo "$sha512  $archive" | shasum -a 512 -c --status ||
    { echo "error: $archive does not match its SHA-512 in tools/deps.json" >&2; exit 1; }
src="$work/src/embree-$version"
rm -rf "$src" "$src.part"
mkdir -p "$src.part"
tar -xzf "$archive" -C "$src.part" --strip-components=1
mv "$src.part" "$src"

echo "== Embree $version -> $prefix (oneTBB $tbb)"
build="$work/build/embree"
rm -rf "$build"
cmake -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=$prefix" \
    -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_OSX_ARCHITECTURES=arm64 \
    "-DCMAKE_OSX_DEPLOYMENT_TARGET=$MACOSX_DEPLOYMENT_TARGET" \
    -DEMBREE_TASKING_SYSTEM=TBB "-DTBB_DIR=$tbb/lib/cmake/TBB" "-DEMBREE_TBB_ROOT=$tbb" \
    -DEMBREE_ISPC_SUPPORT=OFF -DEMBREE_TUTORIALS=OFF -DEMBREE_INSTALL_DEPENDENCIES=OFF \
    > "$work/embree.configure.log" 2>&1 || { tail -40 "$work/embree.configure.log"; exit 1; }
cmake --build "$build" -j "$jobs" > "$work/embree.build.log" 2>&1 || { tail -40 "$work/embree.build.log"; exit 1; }
cmake --install "$build" > "$work/embree.install.log" 2>&1
cp "$src/LICENSE.txt" "$src"/third-party-programs*.txt "$prefix/"

library="$prefix/lib/libembree4.4.dylib"
minos=$(vtool -show-build "$library" | awk '/minos/ { print $2; exit }')
[ "$minos" = "$MACOSX_DEPLOYMENT_TARGET" ] ||
    { echo "error: $(basename "$library") is built for macOS $minos, not $MACOSX_DEPLOYMENT_TARGET" >&2; exit 1; }
# The process loads one oneTBB: Embree links it through @rpath and installs none.
otool -L "$library" | grep -q '@rpath/libtbb\.12\.dylib' ||
    { echo "error: $(basename "$library") does not link oneTBB through @rpath" >&2; exit 1; }
if ls "$prefix/lib" | grep -q '^libtbb'; then
    echo "error: $prefix/lib contains a oneTBB library" >&2
    exit 1
fi
echo "built $prefix"
