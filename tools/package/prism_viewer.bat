@echo off
setlocal EnableExtensions DisableDelayedExpansion
rem PrismRT Viewer sets up this package's environment itself; "start" lets this window close.
set "PRISM_PKG_DIR="
set "PRISM_BUILD_DIR="
set "PRISM_VIEWER_HOST="
start "" "%~dp0bin\prismrt-viewer.exe" %*
