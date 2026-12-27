#!/bin/bash
# The package's Python with prismrt and USD's pxr importable.
. "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/env_setup.sh"
exec "$PRISM_PKG/python/bin/python3" "$@"
