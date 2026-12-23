#!/bin/bash
# Builds PrismRT Viewer and its Hydra host (tools/build_viewer.py) against the build tree in the
# prism-usdview image, started as root in a throwaway container by tools/build_wheels_manylinux.sh:
#
#   build_viewer.sh <jobs>
#
# /src/viewer and /src/viewer-host are the two checkouts, read-only. Their sources are not public,
# so no image layer and no log may hold them: the compilers' output goes to /viewer/output.log only.
# /viewer is the output folder, which also gets the prefix prism-viewer-<commit>-<commit>. Rust comes
# from rustup at the version of tools/deps.json.
set -euo pipefail
jobs=$1
source=/src/prismrt
# rustup-init, with the SHA-256 that rust-lang.org lists beside it.
rustup=1.29.0
rustup_sha256=4acc9acc76d5079515b46346a485974457b5a79893cfb01112423c89aeb5aa10

find /viewer -mindepth 1 -delete
trap 'cp /work/viewer/output.log /viewer/ 2>/dev/null || true' EXIT

retry() { python3 -I "$source/tools/ci/retry.py" -- "$@"; }
# The host's EGL context.
retry dnf install -y --setopt=install_weak_deps=False mesa-libEGL-devel
mkdir -p /work
retry curl -fsSL -o /work/rustup-init \
    "https://static.rust-lang.org/rustup/archive/$rustup/x86_64-unknown-linux-gnu/rustup-init"
echo "$rustup_sha256  /work/rustup-init" | sha256sum -c --status ||
    { echo "error: rustup-init $rustup does not match its SHA-256" >&2; exit 1; }
chmod +x /work/rustup-init
rust=$(python3 -I -c "import json, sys; print(json.load(open(sys.argv[1]))['viewer']['rust'])" "$source/tools/deps.json")
retry /work/rustup-init -y --no-modify-path --profile minimal --default-toolchain "$rust"

# The private CPython first, as in the prism-usdview stage: FindPython takes its python3.12-config.
PATH=$(echo /deps/usdview/python-*/bin):$HOME/.cargo/bin:$PATH
export PATH
# The checkouts belong to the user who mounted them.
git config --global --add safe.directory '*'
python3 "$source/tools/build_viewer.py" --prism-build /build --root /viewer --work-dir /work/viewer \
    --viewer-source /src/viewer --host-source /src/viewer-host --jobs "$jobs"
# Debug information names the private source files.
strip --strip-unneeded /viewer/prism-viewer-*/bin/*
