#!/usr/bin/env bash
# Builds oneTBB on macOS (Apple silicon) from the source archive tools/deps.json
# pins (onetbb: repository, tag, source_sha512) into a versioned prefix:
#
#   <root>/onetbb-<version>
#
# Shared, Release, no tests or examples, for PrismRT's deployment target
# (CMAKE_OSX_DEPLOYMENT_TARGET in CMakeLists.txt), which the wheel's platform
# tag names. The licence and the third-party notices are copied to the prefix's
# top level, where the wheel and the packages collect them. Windows uses the
# binary release instead (tools/build_deps_local.ps1).
#
# Afterwards point the dependent builds at it: TBB_DIR=<prefix>/lib/cmake/TBB
# (PrismRT, Embree, OIDN) and --tbb-root <prefix> (tools/ci/build_usd_stack_macos.sh).
#
#   tools/build_onetbb_macos.sh <work dir> <root> [jobs]
set -euo pipefail

if [ $# -lt 2 ]; then
    echo "usage: $0 <work dir> <root> [jobs]" >&2
    exit 2
fi
[ "$(uname)" = "Darwin" ] || { echo "error: build_onetbb_macos.sh builds on macOS" >&2; exit 1; }
repo=$(cd "$(dirname "$0")/.." && pwd)
work=$(mkdir -p "$1" && cd "$1" && pwd)
root=$(mkdir -p "$2" && cd "$2" && pwd)
cpus=$(sysctl -n hw.ncpu)
jobs=${3:-$(( cpus > 2 ? cpus - 2 : 1 ))}
export MACOSX_DEPLOYMENT_TARGET=14.0

read -r version tag repository sha512 < <(python3 -I - "$repo/tools/deps.json" <<'EOF'
import json, sys
t = json.load(open(sys.argv[1]))["onetbb"]
print(t["version"], t["tag"], t["repository"], t["source_sha512"])
EOF
)
prefix="$root/onetbb-$version"
[ ! -e "$prefix" ] || { echo "error: $prefix exists" >&2; exit 1; }
# The work tree's and the prefixes' paths in the binaries (__FILE__, debug information) as "src"
# and "deps", not the build machine's directories. CMake takes CFLAGS and CXXFLAGS at configure.
export CFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CFLAGS:+ $CFLAGS}"
export CXXFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CXXFLAGS:+ $CXXFLAGS}"

archive="$work/downloads/onetbb-$tag.tar.gz"
mkdir -p "$work/downloads"
if [ ! -f "$archive" ]; then
    curl -fsSL --retry 5 -o "$archive.part" "https://github.com/$repository/archive/$tag.tar.gz"
    mv "$archive.part" "$archive"
fi
echo "$sha512  $archive" | shasum -a 512 -c --status ||
    { echo "error: $archive does not match its SHA-512 in tools/deps.json" >&2; exit 1; }
src="$work/src/oneTBB-$version"
rm -rf "$src" "$src.part"
mkdir -p "$src.part"
tar -xzf "$archive" -C "$src.part" --strip-components=1
mv "$src.part" "$src"

echo "== oneTBB $version -> $prefix"
build="$work/build/onetbb"
rm -rf "$build"
cmake -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=$prefix" \
    -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DTBB_TEST=OFF -DTBB_EXAMPLES=OFF -DTBB_STRICT=OFF > "$work/onetbb.configure.log" 2>&1 ||
    { tail -40 "$work/onetbb.configure.log"; exit 1; }
cmake --build "$build" -j "$jobs" > "$work/onetbb.build.log" 2>&1 || { tail -40 "$work/onetbb.build.log"; exit 1; }
cmake --install "$build" > "$work/onetbb.install.log" 2>&1
cp "$src/LICENSE.txt" "$src/third-party-programs.txt" "$prefix/"

minos=$(vtool -show-build "$prefix/lib/libtbb.12.dylib" | awk '/minos/ { print $2; exit }')
[ "$minos" = "$MACOSX_DEPLOYMENT_TARGET" ] ||
    { echo "error: libtbb.12.dylib is built for macOS $minos, not $MACOSX_DEPLOYMENT_TARGET" >&2; exit 1; }
echo "built $prefix"
