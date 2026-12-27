#!/bin/bash
# Runs the package's Python with prismrt (and USD's pxr) importable, e.g.
#   ./python.sh -c "import prismrt"
#   ./python.sh my_script.py
. "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/env_setup.sh"
exec "$PRISM_PKG/python/bin/python3" "$@"
