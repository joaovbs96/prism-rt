#!/usr/bin/env bash
# Builds the four split prismrt wheels for manylinux_2_28 (x86_64; prismrt
# cp312-abi3 for CPython 3.12 and later, its companions py3-none) in the
# manylinux image, with podman or docker (docs/python_build.md,
# "manylinux"):
#
#   tools/build_wheels_manylinux.sh [--engine podman|docker] [--jobs N] [--logs DIR] [--package]
#       [--ref REF] [--until STAGE] [--cache-from REPO] [--cache-to REPO] [--bundle | --bundle-assets DIR]
#       --pbrt-source DIR --mitsuba-source DIR --core-source DIR <out dir>
#   with --package also [--viewer-source DIR --viewer-host-source DIR | --skip-viewer]
#
# The scene plugins build from local checkouts of usd-pbrt, usd-mitsuba and
# usd-scene-import-core (their core) at the commits tools/deps.json pins
# ("scene_plugins"); a checkout at another commit or with uncommitted changes
# stops the build.
# The wheels of the committed HEAD (a shallow clone, with the submodules'
# files) go to <out dir>/wheelhouse; each stage of tools/ci/manylinux/
# Containerfile is built in turn (--target), its output in <logs>/<stage>.log
# and the dependency builds' own logs in <logs>/inner/<stage>/ (default
# <out dir>/logs). The image layers are the cache: run again, only a stage
# whose inputs changed and the stages after it are rebuilt. Images are
# tagged prismrt-manylinux:<stage>. The last stage, test, installs the
# wheels in a clean manylinux image and tests them
# (tools/ci/manylinux/test_wheels.sh) on each CPython 3.12 or later of the
# image; its failure fails the build and no
# wheelhouse is written.
#
# --package builds the package with usdview and the Hydra delegate, and from it
# PrismRT Viewer's package, instead of the wheels (docs/deployment.md, "Linux
# package"): the stages up to plugins, then cpython, usd-gl, plugins-gl,
# file-formats-gl, prism-usdview, package-usdview (tools/package_linux.py and
# tools/package_viewer.py, with their own render checks) and
# package-usdview-test, which tests the package's command line in the clean
# manylinux image without OpenGL, X11 or a Vulkan loader
# (tools/ci/package_no_gpu_test.sh); its failure fails the build. The archives
# go to <out dir>/package-usdview; they are then extracted and their files
# checked for the build machine's paths and the container's source folders.
# --until package-usdview stops before the test.
# A container of the prism-usdview image builds PrismRT Viewer and its Hydra
# host (tools/ci/manylinux/build_viewer.sh, log <logs>/viewer.log), so that no
# layer holds Rust and the viewer's crates. It clones both at the commits of
# tools/deps.json ("viewer"); --viewer-source and --viewer-host-source name
# clones of your own at these commits (.git a folder). --skip-viewer leaves out
# the viewer's package. The package needs the larger sample scenes (tools/fetch_samples.py).
# The archives are named prismrt-<version>-linux-x86_64 and
# prismrt-viewer-<version>-linux-x86_64, their top-level folders
# prismrt-<version> and prismrt-viewer-<version>; tools/ci/package_version.py
# gives the version on this machine, since the container's clone has no tags: --ref REF
# (a CI run's github.ref) names a build of main or of the tag v<version> by
# the version and any other by <version>-dev-g<commit>; without it, the
# commit's tags decide.
#
# --until STAGE stops after that stage of the chosen chain (no wheelhouse or
# package is written): a long chain can then be built in several runs, each
# starting from the layers of the one before. --cache-from REPO and --cache-to
# REPO (podman only) read and write the layer cache in an image repository,
# such as a registry, so that machines without the local layers share them.
#
# --bundle takes the dependencies from the bundles of prism-rt-deps that
# tools/deps.lock.json names (docs/dependency_bundle.md) instead of building
# them: the stages deps-bundle and, for the package, usdview-bundle replace
# the dependency stages. --bundle-assets DIR takes an unreleased stack from
# DIR, a folder with its manifest.json and archives.
set -euo pipefail

viewer="" viewer_host="" skip_viewer=0
engine="" jobs=$(( $(nproc) > 2 ? $(nproc) - 2 : 1 )) logs="" pbrt="" mitsuba="" core="" package=0
until="" cache_from="" cache_to="" ref="" bundle="" bundle_assets=""
while [ $# -gt 0 ]; do
    case $1 in
        --engine) engine=$2; shift 2 ;;
        --jobs) jobs=$2; shift 2 ;;
        --logs) logs=$2; shift 2 ;;
        --pbrt-source) pbrt=$2; shift 2 ;;
        --mitsuba-source) mitsuba=$2; shift 2 ;;
        --core-source) core=$2; shift 2 ;;
        --viewer-source) viewer=$2; shift 2 ;;
        --viewer-host-source) viewer_host=$2; shift 2 ;;
        --skip-viewer) skip_viewer=1; shift ;;
        --package) package=1; shift ;;
        --until) until=$2; shift 2 ;;
        --ref) ref=$2; shift 2 ;;
        --cache-from) cache_from=$2; shift 2 ;;
        --cache-to) cache_to=$2; shift 2 ;;
        --bundle) bundle=1; shift ;;
        --bundle-assets) bundle=1 bundle_assets=$2; shift 2 ;;
        -*) echo "unknown option $1" >&2; exit 2 ;;
        *) break ;;
    esac
done
if [ $# -ne 1 ] || [ -z "$pbrt" ] || [ -z "$mitsuba" ] || [ -z "$core" ]; then
    echo "usage: $0 [--engine podman|docker] [--jobs N] [--logs DIR] [--package]" \
         "[--ref REF] [--until STAGE] [--cache-from REPO] [--cache-to REPO] [--bundle | --bundle-assets DIR]" \
         "--pbrt-source DIR --mitsuba-source DIR --core-source DIR <out dir>" >&2
    echo "with --package also: [--viewer-source DIR --viewer-host-source DIR | --skip-viewer]" >&2
    exit 2
fi
if [ -n "$viewer$viewer_host" ] &&
        { [ -z "$viewer" ] || [ -z "$viewer_host" ] || [ $package = 0 ] || [ $skip_viewer = 1 ]; }; then
    echo "error: --viewer-source and --viewer-host-source go together, with --package and without --skip-viewer" >&2
    exit 2
fi
if [ -z "$engine" ]; then
    engine=podman
    command -v podman > /dev/null 2>&1 || engine=docker
fi
command -v "$engine" > /dev/null 2>&1 || { echo "error: $engine not found" >&2; exit 1; }
# The layer cache of an image repository: podman build's --cache-from and --cache-to.
cache_args=()
if [ -n "$cache_from$cache_to" ]; then
    [ "$(basename "$engine")" = podman ] || { echo "error: --cache-from and --cache-to need podman" >&2; exit 2; }
    cache_args=(--layers)
    [ -z "$cache_from" ] || cache_args+=(--cache-from "$cache_from")
    [ -z "$cache_to" ] || cache_args+=(--cache-to "$cache_to")
fi
repo=$(cd "$(dirname "$0")/.." && pwd)
out=$(mkdir -p "$1" && cd "$1" && pwd)
logs=$(mkdir -p "${logs:-$out/logs}" && cd "${logs:-$out/logs}" && pwd)
mkdir -p "$logs/inner"
# The source carries the submodules' files, so they must be checked out.
if git -C "$repo" submodule status --recursive | grep -q '^-'; then
    echo "error: submodules not checked out in $repo (git submodule update --init --recursive)" >&2
    exit 1
fi
[ -z "$(git -C "$repo" status --porcelain --untracked-files=no)" ] ||
    echo "warning: uncommitted changes in $repo are not built (HEAD is)" >&2

# The larger sample scenes go into the package, not into the wheels.
samples=0
case "$package:$until" in
1: | 1:prism-usdview | 1:package-usdview*)
    python3 -I "$repo/tools/fetch_samples.py" --check
    samples=1 ;;
esac

# The build context: the deps.json part of each stage, the scripts, the source. Files are
# rewritten only when they change, so an unchanged context keeps the layer cache.
context="$out/context"
mkdir -p "$context/deps" "$context/tools"
python3 -I - "$repo/tools/deps.json" "$context/deps" <<'EOF'
import json, sys
from pathlib import Path
deps = json.load(open(sys.argv[1]))
# Only the fields each stage's script reads (a path per field; "[]" is each
# element of a list, a trailing "?" an optional field), so comments and other
# platforms' fields (windows_sha512, say) do not rebuild a stage.
image_versions = ["image_deps.packages[].name", "image_deps.packages[].version"]
stages = {
    "image": ["image_deps.packages[].name", "image_deps.packages[].version", "image_deps.packages[].repository",
              "image_deps.packages[].ref", "image_deps.packages[].sha512", "image_deps.packages[].subdir?",
              "image_deps.packages[].host?"],
    "cpu": ["onetbb.version", "onetbb.tag", "onetbb.repository", "onetbb.source_sha512",
            "embree.version", "embree.tag", "embree.repository", "embree.source_sha512",
            "oidn.version", "oidn.tag", "oidn.source_sha256", "oidn.ispc", "oidn.ispc_linux_sha256"],
    "osd-materialx": ["opensubdiv.version", "opensubdiv.tag", "materialx.version", "materialx.tag"],
    "usd": ["openusd.version", "openusd.tag", "onetbb.version", "opensubdiv.version", "materialx.version",
            "python.version"] + image_versions,
    "mdl": ["mdl_sdk.version", "mdl_sdk.tag", "mdl_sdk.clang", "mdl_sdk.clang_linux.archive",
            "mdl_sdk.clang_linux.sha512", "mdl_sdk.boost.version", "mdl_sdk.boost.release",
            "mdl_sdk.boost.sha512"] + image_versions,
    "dxc": ["vulkan_sdk.version", "dxc.repository", "dxc.commit"],
    "python": ["nanobind.version", "python.packages.numpy"],
    "openvdb": ["openvdb.version", "openvdb.tag", "openvdb.repository", "openvdb.sha512"],
    "cpython": ["python.version", "python.linux_package.cpython.version", "python.linux_package.cpython.archive",
                "python.linux_package.cpython.sha256", "python.linux_package.wheels[].name",
                "python.linux_package.wheels[].version", "python.linux_package.wheels[].file",
                "python.linux_package.wheels[].sha256"],
    "usd-gl": ["opensubdiv.version", "opensubdiv.tag", "materialx.version", "materialx.tag",
               "openusd.version", "openusd.tag", "onetbb.version", "python.version"] + image_versions,
    "wheel-checks": ["python.wheel_checks.abi3audit", "python.wheel_checks.numpy"],
    "plugins": ["scene_plugins.usd_pbrt.version", "scene_plugins.usd_pbrt.commit",
                "scene_plugins.usd_mitsuba.version", "scene_plugins.usd_mitsuba.commit",
                "scene_plugins.core_commit"],
    "file-formats": ["usd_fileformats.repository", "usd_fileformats.version", "usd_fileformats.commit",
                     "usd_fileformats.licences", "usd_fileformats.cpm"],
}

def pick(source, keys, target):
    """Copies the field at keys (a path split at the dots) from source into target."""
    key, rest = keys[0], keys[1:]
    optional = not rest and key.endswith("?")
    key = key.rstrip("?")
    if key.endswith("[]"):
        items = source[key[:-2]]
        into = target.setdefault(key[:-2], [{} for _ in items])
        for item, item_target in zip(items, into):
            pick(item, rest, item_target)
    elif key not in source:
        if not optional:
            raise SystemExit(f"error: tools/deps.json has no {key}")
    elif rest:
        pick(source[key], rest, target.setdefault(key, {}))
    else:
        target[key] = source[key]

for stage, fields in stages.items():
    part = {}
    for field in fields:
        pick(deps, field.split("."), part)
    text = json.dumps(part, indent=1, sort_keys=True) + "\n"
    path = Path(sys.argv[2], f"{stage}.json")
    if not path.is_file() or path.read_text() != text:
        path.write_text(text)
EOF
for script in build_image_deps_linux.sh build_tbb_embree_oidn_linux.sh build_osd_materialx_linux.sh \
              build_usd_linux.sh fetch_clang_linux.sh build_mdl_sdk.sh build_dxc_linux.sh build_scene_plugins.py \
              build_usd_fileformats.py build_wheel.py build_python_linux.sh build_openvdb.sh; do
    cmp -s "$repo/tools/$script" "$context/tools/$script" || cp "$repo/tools/$script" "$context/tools/"
done
# What the bundle stages read, with fixed times so that the layers stay valid.
rm -rf "$context/bundle"
if [ -n "$bundle" ]; then
    mkdir -p "$context/bundle"
    cp "$repo/tools/deps.lock.json" "$repo/external/prism-rt-deps/pins.json" \
        "$repo/external/prism-rt-deps/consume/fetch_deps.py" "$repo/tools/ci/manylinux/bundle_prefix.sh" "$context/bundle/"
    [ -z "$bundle_assets" ] || cp -r "$bundle_assets" "$context/bundle/assets"
    find "$context/bundle" -exec touch -d @0 {} +
fi
commit=$(git -C "$repo" rev-parse HEAD)
package_version=$(python3 -I "$repo/tools/ci/package_version.py" --commit "$commit" ${ref:+--ref "$ref"})
if [ "$(git -C "$context/source" rev-parse HEAD 2>/dev/null)" != "$commit" ]; then
    rm -rf "$context/source"
    git init --quiet "$context/source"
    git -C "$context/source" fetch --quiet --depth 1 "file://$repo" "$commit"
    git -C "$context/source" -c advice.detachedHead=false checkout --quiet FETCH_HEAD
    git -C "$repo" submodule --quiet foreach 'echo "$sm_path"' | while read -r path; do
        mkdir -p "$context/source/$path"
        git -C "$repo/$path" archive HEAD | tar -x -C "$context/source/$path"
    done
fi
[ $samples = 0 ] || PRISM_SAMPLES_URL="file://$repo/external/samples" \
    python3 -I "$context/source/tools/fetch_samples.py"
# The scene plugin checkouts: each at its pinned commit and clean, the
# plugins' core submodule at the pinned core commit. Each is staged as an
# export of that commit (git archive), the core inside each plugin's
# external/core, without git metadata: a clone's index and logs differ from
# one staging to the next, so every fresh output folder (each CI job) would
# miss the plugins layer and rebuild every stage after it. The exported files
# get the modes and times of the commit on every machine (the umask and the
# time of staging do not reach the layer). Restaged only when a commit
# changes; the staged commits are in <context>/plugin-commits.
pin() { python3 -I -c "import json, sys; d = json.load(open(sys.argv[1]))['scene_plugins']
print(d[sys.argv[2]]['commit'] if sys.argv[2] != 'core_commit' else d['core_commit'])" "$repo/tools/deps.json" "$1"; }
checkout() {  # checkout <dir> <pinned commit> <name>
    local head
    head=$(git -C "$1" rev-parse HEAD 2>/dev/null) || { echo "error: $3: $1 is not a git checkout" >&2; exit 1; }
    [ "$head" = "$2" ] || { echo "error: $3: $1 is at $head; tools/deps.json pins $2" >&2; exit 1; }
    [ -z "$(git -C "$1" status --porcelain --untracked-files=no --ignore-submodules=all)" ] ||
        { echo "error: $3: $1 has uncommitted changes" >&2; exit 1; }
}
export_tree() {  # export_tree <checkout> <commit> <destination>
    mkdir -p "$3"
    git -C "$1" archive --format=tar "$2" | tar -x -C "$3"
}
core_pin=$(pin core_commit)
checkout "$core" "$core_pin" usd-scene-import-core
mkdir -p "$context/plugin-commits"
for plugin in usd_pbrt:usd-pbrt:"$pbrt" usd_mitsuba:usd-mitsuba:"$mitsuba"; do
    key=${plugin%%:*} rest=${plugin#*:}
    name=${rest%%:*} dir=${rest#*:}
    plugin_commit=$(pin "$key")
    checkout "$dir" "$plugin_commit" "$name"
    link=$(git -C "$dir" ls-tree HEAD external/core | awk '{print $3}')
    [ "$link" = "$core_pin" ] ||
        { echo "error: $name at $plugin_commit records core ${link:-none}; tools/deps.json pins $core_pin" >&2; exit 1; }
    target="$context/plugins/$name" staged="$context/plugin-commits/$name"
    if [ ! -d "$target" ] || [ "$(cat "$staged" 2>/dev/null)" != "$plugin_commit $core_pin" ]; then
        rm -rf "$target" "$staged"
        export_tree "$dir" "$plugin_commit" "$target"
        rm -rf "$target/external/core"
        export_tree "$core" "$core_pin" "$target/external/core"
        chmod -R u+rw,go-w,a+rX "$target"
        find "$target" -exec touch -h -d "@$(git -C "$dir" log -1 --format=%ct "$plugin_commit")" {} +
        echo "$plugin_commit $core_pin" > "$staged"
    fi
done
touch -d "@$(git -C "$core" log -1 --format=%ct "$core_pin")" "$context/plugins"
# The viewer. Its built prefix joins the context before the package stage.
mkdir -p "$context/viewer"
viewer_pin() { python3 -I -c "import json, sys
print(json.load(open(sys.argv[1]))['viewer'][sys.argv[2]])" "$repo/tools/deps.json" "$1"; }
viewer_mounts=()
if [ -n "$viewer" ]; then
    checkout "$viewer" "$(viewer_pin commit)" "the viewer"
    checkout "$viewer_host" "$(viewer_pin host_commit)" "the viewer's host"
    viewer=$(cd "$viewer" && pwd) viewer_host=$(cd "$viewer_host" && pwd)
    viewer_mounts=(-v "$viewer:/src/viewer:ro" -v "$viewer_host:/src/host:ro")
fi
build_viewer() {
    rm -rf "$context/viewer"
    mkdir -p "$context/viewer" "$out/viewer"
    # A file in any case: COPY of an empty folder is not portable.
    if [ $skip_viewer = 1 ]; then
        echo "No PrismRT Viewer (--skip-viewer)" | tee "$context/viewer/README"
        return
    fi
    echo "PrismRT Viewer: $(viewer_pin commit)" > "$context/viewer/README"
    echo "== viewer (log $logs/viewer.log)"
    if ! "$engine" run --rm ${viewer_mounts[@]+"${viewer_mounts[@]}"} -v "$out/viewer:/viewer" \
        prismrt-manylinux:prism-usdview \
        bash /src/prismrt/tools/ci/manylinux/build_viewer.sh "$jobs" > "$logs/viewer.log" 2>&1; then
        echo "error: the viewer failed; last lines of $logs/viewer.log:" >&2
        tail -30 "$logs/viewer.log" >&2
        exit 1
    fi
    # The steps that had to be tried again.
    grep '^::warning::' "$logs/viewer.log" || true
    cp -r "$out"/viewer/prism-viewer-* "$context/viewer/"
}
epoch=$(git -C "$repo" log -1 --format=%ct)
# The test stage fails when an installed library names one of these.
build_paths="$repo:$out"
[ -z "${HOME:-}" ] || build_paths="$build_paths:$HOME"

# A failed build leaves no wheelhouse or package, not even an earlier run's.
deps_stages="image cpu osd-materialx usd mdl dxc" openvdb_stage=openvdb usdview_stages="plugins cpython usd-gl"
# The glTF and OBJ plugins, where tools/deps.json ships them (else their stages are empty).
deps_arg=(--build-arg "FILE_FORMATS=$(python3 -I -c "import json, sys
print('built' if json.load(open(sys.argv[1]))['usd_fileformats']['ship'] else 'none')" "$repo/tools/deps.json")")
if [ -n "$bundle" ]; then
    deps_stages=deps-bundle openvdb_stage="" usdview_stages=usdview-bundle
    deps_arg+=(--build-arg DEPS=bundle)
fi
stages="$deps_stages python $openvdb_stage plugins file-formats prism wheels test"
package_dir="$out/package-usdview" package_target=package-usdview-archive
packages=("prismrt-$package_version")
[ $skip_viewer = 1 ] || packages+=("prismrt-viewer-$package_version")
if [ $package = 1 ]; then
    stages="$deps_stages python $openvdb_stage $usdview_stages plugins-gl file-formats-gl"
    stages="$stages prism-usdview package-usdview package-usdview-test"
    rm -rf "$package_dir"
else
    rm -rf "$out/wheelhouse"
fi
if [ -n "$until" ]; then
    case " $stages " in
    *" $until "*) ;;
    *) echo "error: --until $until is not a stage of this build ($stages)" >&2; exit 2 ;;
    esac
fi
# Only the package stages read the version, so the other stages' layers stay
# valid from one commit to the next.
version_arg=()
[ $package = 0 ] || version_arg=(--build-arg "PACKAGE_VERSION=$package_version")
start=$(date +%s)
for stage in $stages; do
    [ "$stage" != package-usdview ] || build_viewer
    echo "== $stage (log $logs/$stage.log)"
    stage_start=$(date +%s)
    mkdir -p "$logs/inner/$stage"
    if ! "$engine" build ${cache_args[@]+"${cache_args[@]}"} --target "$stage" -t "prismrt-manylinux:$stage" \
        -f "$repo/tools/ci/manylinux/Containerfile" \
        --build-arg "JOBS=$jobs" --build-arg "SOURCE_DATE_EPOCH=$epoch" --build-arg "BUILD_PATHS=$build_paths" \
        ${deps_arg[@]+"${deps_arg[@]}"} ${version_arg[@]+"${version_arg[@]}"} \
        -v "$logs/inner:/logs" "$context" > "$logs/$stage.log" 2>&1; then
        echo "error: stage $stage failed; last lines of $logs/$stage.log:" >&2
        tail -30 "$logs/$stage.log" >&2
        exit 1
    fi
    echo "   $(( $(date +%s) - stage_start )) s"
    if [ "$stage" = "$until" ]; then
        echo "stopped after stage $until of $commit in $(( $(date +%s) - start )) s"
        exit 0
    fi
done
if [ $package = 1 ]; then
    "$engine" build ${cache_args[@]+"${cache_args[@]}"} --target "$package_target" -f "$repo/tools/ci/manylinux/Containerfile" \
        --build-arg "JOBS=$jobs" --build-arg "SOURCE_DATE_EPOCH=$epoch" ${deps_arg[@]+"${deps_arg[@]}"} \
        "${version_arg[@]}" -v "$logs/inner:/logs" \
        --output "type=local,dest=$package_dir" "$context" > "$logs/$package_target.log" 2>&1 ||
        { tail -30 "$logs/$package_target.log" >&2; exit 1; }
    check=$(mktemp -d "$out/package-check.XXXXXX")
    bad=0
    # VERSION.txt: the commit, then the version without a dev suffix.
    expected=$(printf '%s\nversion %s' "$(git -C "$repo" rev-parse --short=7 "$commit")" \
        "$(python3 -I "$repo/tools/ci/package_version.py" --commit "$commit" --version-only)")
    for name in "${packages[@]}"; do
        archive="$package_dir/$name-linux-x86_64.tar.gz"
        [ -f "$archive" ] || { echo "error: no $(basename "$archive") in $package_dir: $(ls "$package_dir")" >&2; exit 1; }
        tar -xzf "$archive" -C "$check"
        if [ "$(cat "$check/$name/VERSION.txt")" != "$expected" ]; then
            echo "error: VERSION.txt of $name is not '$expected':" >&2
            cat "$check/$name/VERSION.txt" >&2
            bad=1
        fi
    done
    # No file of the packages may name the build machine's folders or the
    # container's source folders, as whole path components (as
    # check_no_local_paths does): Qt's third-party notices name
    # qtbase/src/plugins, which is not /src/plugins.
    IFS=: read -ra paths <<< "$build_paths:/src/prismrt:/src/plugins:/src/viewer:/src/host"
    for path in "${paths[@]}"; do
        [ "${#path}" -gt 1 ] || continue   # never "/" or ""
        if found=$(LC_ALL=C.UTF-8 grep -rlaP "(?<![\w.-])\Q$path\E(?![\w.-])" "$check"); then
            echo "error: files of the packages name $path:" >&2
            echo "$found" | sed "s|^$check/||" >&2
            bad=1
        fi
    done
    rm -rf "$check"
    [ $bad = 0 ] || { rm -rf "$package_dir"; exit 1; }
    ls -l "$package_dir"
    echo "built the packages of $commit in $(( $(date +%s) - start )) s"
    exit 0
fi
"$engine" build ${cache_args[@]+"${cache_args[@]}"} --target wheelhouse -f "$repo/tools/ci/manylinux/Containerfile" \
    --build-arg "JOBS=$jobs" --build-arg "SOURCE_DATE_EPOCH=$epoch" ${deps_arg[@]+"${deps_arg[@]}"} -v "$logs/inner:/logs" \
    --output "type=local,dest=$out/wheelhouse" "$context" > "$logs/wheelhouse.log" 2>&1 ||
    { tail -30 "$logs/wheelhouse.log" >&2; exit 1; }
cat "$logs/inner/wheels/auditwheel.log" 2>/dev/null | grep -E '^prismrt.*MiB$' || true
ls -l "$out/wheelhouse"
echo "built the wheels of $commit in $(( $(date +%s) - start )) s"
