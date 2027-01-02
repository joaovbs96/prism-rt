#!/bin/sh
# Makes the assets of a release and, with --publish, attaches them to the draft
# GitHub release of the tag. The release workflow's publishing job and its
# rehearsal (the dists job) both run this script, so the rehearsal exercises
# the same asset code; only --publish (the gh calls) differs. A published
# release is never changed: it must have these assets already.
#
# --require-published, for a run that goes on to PyPI: the release must be
# published with these assets. A missing release or a draft stops the run, and
# nothing is attached.
#
#   attach_release.sh --version <version> --tag <tag> --packages <dir> --wheels <dir>
#                     [--publish [--require-published]]
#
# The assets are written to a fresh folder under RUNNER_TEMP (or the system
# temporary folder): never into the checkout, whose tracked assets/ folder is
# not empty. GH_TOKEN and GH_REPO must be set with --publish.
set -eu

version= tag= packages= wheels= publish= required=
while [ $# -gt 0 ]; do
  case $1 in
  --version) version=$2; shift 2 ;;
  --tag) tag=$2; shift 2 ;;
  --packages) packages=$2; shift 2 ;;
  --wheels) wheels=$2; shift 2 ;;
  --publish) publish=1; shift ;;
  --require-published) required=1; shift ;;
  *) echo "attach_release.sh: unknown argument $1" >&2; exit 2 ;;
  esac
done
for value in "$version" "$tag" "$packages" "$wheels"; do
  [ -n "$value" ] || { echo "attach_release.sh: --version, --tag, --packages and --wheels are required" >&2; exit 2; }
done
[ -z "$required" ] || [ -n "$publish" ] || { echo "attach_release.sh: --require-published needs --publish" >&2; exit 2; }

here=$(dirname "$0")
out=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/release-assets.XXXXXX")
python3 -I "$here/release_assets.py" --version "$version" --packages "$packages" --wheels "$wheels" --out "$out"

if [ -z "$publish" ]; then
  echo "Rehearsal: would attach $(ls "$out" | wc -l) assets to the draft release of $tag"
  exit 0
fi

sums=prismrt-$version-SHA256SUMS.txt
unpublished() {
  echo "::error::the release of $tag is $1: run with github-release alone, compare its files and publish it, then run with publish-pypi" >&2
  exit 1
}
attach() {
  if draft=$(gh release view "$tag" --json isDraft --jq .isDraft 2> "$out.error"); then
    if [ "$draft" = true ]; then
      [ -z "$required" ] || unpublished "still a draft"
      gh release upload "$tag" "$out"/* --clobber
    else
      gh release download "$tag" --pattern "$sums" --output - > "$out.sums" || return 1
      cmp "$out.sums" "$out/$sums" ||
        { echo "::error::the release of $tag is published with other files; it is not changed" >&2; exit 1; }
      echo "The release of $tag is published with these files: nothing to attach" | tee -a "${GITHUB_STEP_SUMMARY:-/dev/null}"
      exit 0
    fi
  elif grep -qx 'release not found' "$out.error"; then
    [ -z "$required" ] || unpublished missing
    gh release create "$tag" "$out"/* --draft --verify-tag --title "PrismRT ${tag#v}" --notes ""
  else
    cat "$out.error" >&2
    return 1
  fi
}

# Retry the GitHub calls: an upload of a large asset can fail on the network.
attempt=1
until attach; do
  [ "$attempt" -lt 3 ] || { echo "::error::attaching the assets to the release of $tag failed" >&2; exit 1; }
  echo "::warning::attaching the assets failed (attempt $attempt of 3); retrying" >&2
  sleep $((attempt * 20))
  attempt=$((attempt + 1))
done
echo "Draft release of $tag: $(ls "$out" | wc -l) assets" >> "${GITHUB_STEP_SUMMARY:-/dev/null}"
