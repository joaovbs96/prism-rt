#!/bin/bash
# PrismRT Viewer. The arguments, such as a file to open, go to the viewer. Settings that name another package are cleared.
unset PRISM_PKG_DIR PRISM_BUILD_DIR PRISM_VIEWER_HOST
exec "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/bin/prismrt-viewer" "$@"
