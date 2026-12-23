#!/usr/bin/env bash
# Installs the clang the MDL SDK's build compiles its LLVM 12 bitcode
# libraries with (tools/deps.json mdl_sdk.clang; tools/build_mdl_sdk.sh), on
# Linux x86_64, from LLVM's release archive mdl_sdk.clang_linux names,
# checked against its SHA-512, into a versioned prefix:
#
#   <root>/clang-<version>/bin/clang
#
# Only the clang executable and its resource headers (lib/clang) are kept. It
# is not the host compiler. The release binary needs libtinfo.so.5 (on RHEL
# and its rebuilds the ncurses-compat-libs package).
#
#   tools/fetch_clang_linux.sh <work dir> <root>
set -euo pipefail

if [ $# -lt 2 ]; then
    echo "usage: $0 <work dir> <root>" >&2
    exit 2
fi
repo=$(cd "$(dirname "$0")/.." && pwd)
work=$(mkdir -p "$1" && cd "$1" && pwd)
root=$(mkdir -p "$2" && cd "$2" && pwd)

read -r version archive_name sha512 < <(python3 -I - "$repo/tools/deps.json" <<'EOF'
import json, sys
m = json.load(open(sys.argv[1]))["mdl_sdk"]
print(m["clang"], m["clang_linux"]["archive"], m["clang_linux"]["sha512"])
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
echo "$sha512  $archive" | sha512sum -c --status ||
    { echo "error: $archive does not match its SHA-512 in tools/deps.json" >&2; exit 1; }
unpacked="$work/src/clang-$version"
rm -rf "$unpacked"
mkdir -p "$unpacked"
# The archive's top directory name is truncated; only bin/clang-<major> and lib/clang are needed.
major=${version%%.*}
tar -xJf "$archive" -C "$unpacked" --strip-components=1 --wildcards "*/bin/clang-$major" "*/lib/clang/*"
mkdir -p "$prefix.part/bin" "$prefix.part/lib"
mv "$unpacked/bin/clang-$major" "$prefix.part/bin/"
ln -s "clang-$major" "$prefix.part/bin/clang"
mv "$unpacked/lib/clang" "$prefix.part/lib/"
rm -rf "$unpacked"
mv "$prefix.part" "$prefix"
"$prefix/bin/clang" --version | grep -qF "clang version $version" ||
    { "$prefix/bin/clang" --version >&2 || true; echo "error: $prefix/bin/clang does not run (libtinfo.so.5?)" >&2; exit 1; }
echo "installed $prefix"
