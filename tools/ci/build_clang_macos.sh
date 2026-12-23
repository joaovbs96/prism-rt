#!/usr/bin/env bash
# Builds the clang the MDL SDK's build compiles its LLVM 12 bitcode
# libraries with (tools/deps.json mdl_sdk.clang; tools/build_mdl_sdk.sh), on
# macOS, from LLVM's source archive mdl_sdk.clang_macos names, checked
# against its SHA-256, into a versioned prefix:
#
#   <root>/clang-<version>/bin/clang
#
# Only the clang executable and its resource headers (lib/clang) are kept. It
# is not the host compiler: LLVM 12 has no arm64 macOS archive, so it is built
# natively, with the NVPTX target only (the bitcode's target). The Linux twin
# is tools/fetch_clang_linux.sh.
#
#   tools/ci/build_clang_macos.sh <work dir> <root> [jobs]
set -euo pipefail

if [ $# -lt 2 ]; then
    echo "usage: $0 <work dir> <root> [jobs]" >&2
    exit 2
fi
repo=$(cd "$(dirname "$0")/../.." && pwd)
work=$(mkdir -p "$1" && cd "$1" && pwd)
root=$(mkdir -p "$2" && cd "$2" && pwd)
jobs=${3:-$(sysctl -n hw.ncpu)}

read -r version archive_name sha256 < <(python3 -I - "$repo/tools/deps.json" <<'EOF'
import json, sys
m = json.load(open(sys.argv[1]))["mdl_sdk"]
print(m["clang"], m["clang_macos"]["archive"], m["clang_macos"]["sha256"])
EOF
)
prefix="$root/clang-$version"
[ ! -e "$prefix" ] || { echo "error: $prefix exists" >&2; exit 1; }

archive="$work/downloads/$archive_name"
mkdir -p "$work/downloads"
if [ ! -f "$archive" ]; then
    curl -fsSL --retry 5 -o "$archive.part" \
        "https://github.com/llvm/llvm-project/releases/download/llvmorg-$version/$archive_name"
    mv "$archive.part" "$archive"
fi
echo "$sha256  $archive" | shasum -a 256 -c --status ||
    { echo "error: $archive does not match its SHA-256 in tools/deps.json" >&2; exit 1; }
src="$work/src/llvm-project-$version"
build="$work/build"
rm -rf "$src" "$build"
mkdir -p "$src"
tar -xJf "$archive" -C "$src" --strip-components=1
cmake -S "$src/llvm" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DLLVM_ENABLE_PROJECTS=clang -DLLVM_TARGETS_TO_BUILD=NVPTX \
    -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_DOCS=OFF \
    -DCLANG_INCLUDE_TESTS=OFF -DCLANG_INCLUDE_DOCS=OFF -DCLANG_ENABLE_ARCMT=OFF -DCLANG_ENABLE_STATIC_ANALYZER=OFF \
    -DLLVM_ENABLE_BINDINGS=OFF -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_LIBXML2=OFF -DLLVM_ENABLE_TERMINFO=OFF \
    -DLLVM_ENABLE_LIBEDIT=OFF > "$work/clang.configure.log" 2>&1 || { tail -40 "$work/clang.configure.log"; exit 1; }
cmake --build "$build" --target clang -j "$jobs" > "$work/clang.build.log" 2>&1 || { tail -40 "$work/clang.build.log"; exit 1; }
major=${version%%.*}
mkdir -p "$prefix.part/bin" "$prefix.part/lib"
cp "$build/bin/clang-$major" "$prefix.part/bin/"
ln -s "clang-$major" "$prefix.part/bin/clang"
cp -R "$build/lib/clang" "$prefix.part/lib/"
rm -rf "$src" "$build"
mv "$prefix.part" "$prefix"
{ "$prefix/bin/clang" --version > "$work/clang-version.txt" 2>&1 && grep -qF "clang version $version" "$work/clang-version.txt"; } ||
    { cat "$work/clang-version.txt" >&2; echo "error: $prefix/bin/clang does not run" >&2; exit 1; }
echo "installed $prefix"
