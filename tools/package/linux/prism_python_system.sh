#!/bin/bash
# A Python of this system with the package's prismrt importable (the
# command-line package has no Python of its own). prismrt's extension modules
# use the stable ABI of CPython 3.12, so any CPython 3.12 or later (not a
# free-threaded build) with NumPy works: PRISM_PYTHON names it, otherwise
# python3 on PATH when it is 3.12 or later, else the first of python3.15 ...
# python3.12 on PATH. env_setup.sh clears inherited PRISM_* settings, so
# PRISM_PYTHON is read first.
_prism_python_choice="${PRISM_PYTHON:-}"
. "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/env_setup.sh"
# The system Python's own packages (NumPy among them) may be in the user's
# site-packages.
unset PYTHONNOUSERSITE
export PYTHONPATH="$PRISM_PKG/lib/python"
_prism_python=""
for _prism_candidate in ${_prism_python_choice:+"$_prism_python_choice"} python3 python3.15 python3.14 python3.13 python3.12; do
    if command -v "$_prism_candidate" > /dev/null 2>&1 &&
        "$_prism_candidate" -c 'import sys; sys.exit(sys.version_info < (3, 12))' > /dev/null 2>&1; then
        _prism_python="$_prism_candidate"
        break
    fi
    if [ -n "$_prism_python_choice" ] && [ "$_prism_candidate" = "$_prism_python_choice" ]; then
        echo "error: PRISM_PYTHON=$_prism_python_choice is not a Python 3.12 or later" >&2
        exit 1
    fi
done
if [ -z "$_prism_python" ]; then
    echo "error: no Python 3.12 or later found (python3 or python3.12 ... python3.15 on PATH);" \
         "install one with NumPy, or set PRISM_PYTHON to its interpreter" >&2
    exit 1
fi
exec "$_prism_python" "$@"
