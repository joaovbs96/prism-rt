#!/bin/sh
# Extracts a profile of the dependency bundle in the manylinux image (tools/ci/manylinux/Containerfile):
#
#   bundle_prefix.sh <profile> <root> <link folder> <component>...
#
# into <root>, and links the prefix as <link folder>/<component>-bundle, where the stages look for a
# component's own prefix, and as /deps/bundle. The archives come from the release deps.lock.json names or,
# when the driver staged them, from the folder assets beside this script (an unreleased stack).
set -eu
profile=$1 root=$2 links=$3
shift 3
here=$(cd "$(dirname "$0")" && pwd)
source="--lock $here/deps.lock.json"
[ ! -f "$here/assets/manifest.json" ] ||
    source="--no-lock --manifest $here/assets/manifest.json --assets-dir $here/assets"
# shellcheck disable=SC2086
output=$(python3 "$here/fetch_deps.py" --repo-root "$here" --cache-dir "$root" --profile "$profile" $source)
prefix=$(printf '%s\n' "$output" | tail -n 1)
[ -f "$prefix/.complete" ] || { echo "error: no prefix: $output" >&2; exit 1; }
rm -rf "$root/downloads"
for component in "$@"; do ln -sfn "$prefix" "$links/$component-bundle"; done
ln -sfn "$prefix" /deps/bundle
echo "$profile profile in $prefix"
