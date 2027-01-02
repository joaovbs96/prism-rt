#!/bin/sh
# The CPU tests of the build tree in the prism-usdview image (the Linux
# workflow's package-usdview job), started as root in a throwaway container:
#
#   test_build.sh <log dir> [<jobs>]
#
# CTest runs as an unprivileged user: root ignores file modes, so the tests of
# read-only folders (the texture cache's) would see them writable. The user
# owns the build tree's folders (its files stay root's and readable; tests
# that replace one do so within its folder) and has a home of its own.
# pytest, which the Python tests need and the private CPython of the package
# leaves out, is installed into that CPython at the version tools/deps.json
# pins: downloaded from PyPI by the image's CPython 3.12 (the private one has
# no ssl module), then installed from those files. No Vulkan driver is reachable, so the tests run as on a
# machine without a GPU; the GPU tests are left out (tools/run_ci_tests.py).
# The logs go to <log dir>, with the tests that passed only when repeated in
# flaky.txt.
set -u
logs=$1 jobs=${2:-1}
build=/build source=/src/prismrt
user=prism-test home=/var/lib/prism-test
python=$(echo /deps/usdview/python-*/bin/python3)
[ -x "$python" ] || { echo "error: no private CPython in /deps/usdview" >&2; exit 1; }

pytest=$("$python" -I -c "import json, sys; print(json.load(open(sys.argv[1]))['python']['packages']['pytest'])" \
    "$source/tools/deps.json") || exit 1
wheels=$(mktemp -d)
{ /opt/python/cp312-cp312/bin/python3 -I "$source/tools/ci/retry.py" -- \
      /opt/python/cp312-cp312/bin/python3 -m pip download --no-cache-dir --disable-pip-version-check --only-binary :all: \
      --dest "$wheels" "pytest==$pytest" &&
  "$python" -m pip install --no-cache-dir --disable-pip-version-check --root-user-action=ignore --no-index \
      --find-links "$wheels" "pytest==$pytest"; } > "$logs/pytest_install.log" 2>&1 ||
    { cat "$logs/pytest_install.log"; exit 1; }
rm -rf "$wheels"

useradd --create-home --home-dir "$home" "$user" || exit 1
find "$build" -type d -exec chown "$user:" {} + || exit 1
# The checkouts belong to another user, whose repositories git reads only when told to (the samples' test does).
runuser -u "$user" -- env HOME="$home" git config --global --add safe.directory '*' || exit 1
runuser -u "$user" -- env HOME="$home" PATH="$(dirname "$python"):$PATH" \
    VK_DRIVER_FILES=/nonexistent.json VK_ICD_FILENAMES=/nonexistent.json \
    "$python" -I "$source/tools/run_ci_tests.py" --build-dir "$build" --tier full --jobs "$jobs" --retry-failed \
    --durations "$build/ci-test-durations.json" --flaky "$build/flaky.txt" > "$build/ctest.log" 2>&1
status=$?
cp "$build/ctest.log" "$logs/"
cp "$build/ci-test-durations.json" "$build/flaky.txt" "$logs/" 2>/dev/null
cp "$build"/Testing/Temporary/LastTest*.log "$logs/" 2>/dev/null
tail -n 40 "$logs/ctest.log"
exit $status
