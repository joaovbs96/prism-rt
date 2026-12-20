#!/usr/bin/env bash
# Installs the clang the MDL SDK's build compiles its LLVM 12 bitcode
# libraries with (tools/deps.json mdl_sdk.clang; tools/build_mdl_sdk.sh), on
# macOS, from LLVM's release archive mdl_sdk.clang_macos names, checked
# against its SHA-512, into a versioned prefix:
#
#   <root>/clang-<version>/bin/clang
#
# Only the clang executable and its resource headers (lib/clang) are kept. It
# is not the host compiler. LLVM 12 has no arm64 macOS archive: the x86_64
# one runs under Rosetta 2, which must be installed on Apple silicon
# (softwareupdate --install-rosetta --agree-to-license). The Linux twin is
# tools/fetch_clang_linux.sh.
#
#   tools/ci/fetch_clang_macos.sh <work dir> <root>
set -euo pipefail

if [ $# -lt 2 ]; then
    echo "usage: $0 <work dir> <root>" >&2
    exit 2
fi
repo=$(cd "$(dirname "$0")/../.." && pwd)
work=$(mkdir -p "$1" && cd "$1" && pwd)
root=$(mkdir -p "$2" && cd "$2" && pwd)

read -r version archive_name sha512 < <(python3 -I - "$repo/tools/deps.json" <<'EOF'
import json, sys
m = json.load(open(sys.argv[1]))["mdl_sdk"]["clang_macos"]
print(m["version"], m["archive"], m["sha512"])
EOF
)
prefix="$root/clang-$version"
[ ! -e "$prefix" ] || { echo "error: $prefix exists" >&2; exit 1; }

archive="$work/downloads/$archive_name"
mkdir -p "$work/downloads"
if [ ! -f "$archive" ]; then
    curl -fsSL --retry 5 -o "$archive.part" \
        "https://github.com/llvm/llvm-project/releases/download/llvmorg-$version/${archive_name//+/%2B}"
    mv "$archive.part" "$archive"
fi
echo "$sha512  $archive" | shasum -a 512 -c --status ||
    { echo "error: $archive does not match its SHA-512 in tools/deps.json" >&2; exit 1; }
unpacked="$work/src/clang-$version"
rm -rf "$unpacked"
mkdir -p "$unpacked"
major=${version%%.*}
tar -xJf "$archive" -C "$unpacked" --strip-components=1 "*/bin/clang-$major" "*/lib/clang/*"
mkdir -p "$prefix.part/bin" "$prefix.part/lib"
mv "$unpacked/bin/clang-$major" "$prefix.part/bin/"
ln -s "clang-$major" "$prefix.part/bin/clang"
mv "$unpacked/lib/clang" "$prefix.part/lib/"
rm -rf "$unpacked"
mv "$prefix.part" "$prefix"
{ "$prefix/bin/clang" --version > "$work/clang-version.txt" 2>&1 && grep -qF "clang version $version" "$work/clang-version.txt"; } ||
    { cat "$work/clang-version.txt" >&2; echo "error: $prefix/bin/clang does not run (Rosetta 2?)" >&2; exit 1; }
echo "installed $prefix"
