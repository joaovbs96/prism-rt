#!/bin/sh
# Verifies the build provenance of the packages and wheels a release ships.
#
#     verify_attestations.sh <owner/repo> <commit> <source ref> <directory>...
#
# Every file of the directories must carry an attestation made by the
# platform workflow that built it (windows.yml, linux.yml or macos.yml: they
# are reusable workflows, so the signer is the called workflow, not ci.yml or
# pypi-release.yml), on that commit and that ref, on a GitHub-hosted runner.
# The platform comes from the file name. Needs GH_TOKEN. The attestation
# binds the file's SHA-256, so renaming a file does not change the result.
set -eu

[ $# -ge 4 ] || { echo "usage: $0 <owner/repo> <commit> <source ref> <directory>..." >&2; exit 2; }
repo=$1
sha=$2
ref=$3
shift 3

failed=0
count=0
for dir in "$@"; do
  [ -d "$dir" ] || { echo "error: $dir is not a directory" >&2; failed=1; continue; }
  for file in "$dir"/*; do
    [ -f "$file" ] || continue
    case $(basename "$file") in
    *win_amd64.whl | prismrt-*-windows-x86_64.zip | prismrt-viewer-*-windows-x86_64-setup.exe) workflow=windows.yml ;;
    *manylinux*.whl | prismrt-*-linux-x86_64.tar.gz) workflow=linux.yml ;;
    *macosx*.whl | prismrt-*-macos-arm64.tar.gz | prismrt-viewer-*-macos-arm64.dmg) workflow=macos.yml ;;
    *) echo "error: $file: no platform workflow builds this file" >&2; failed=1; continue ;;
    esac
    count=$((count + 1))
    if gh attestation verify "$file" --repo "$repo" \
      --signer-workflow "$repo/.github/workflows/$workflow" --signer-digest "$sha" \
      --source-ref "$ref" --source-digest "$sha" --deny-self-hosted-runners > /dev/null; then
      echo "attested by $workflow: $(basename "$file")"
    else
      echo "error: $file: no valid attestation by $workflow on $ref at $sha" >&2
      failed=1
    fi
  done
done
[ "$count" -gt 0 ] || { echo "error: no files to verify" >&2; failed=1; }
exit $failed
