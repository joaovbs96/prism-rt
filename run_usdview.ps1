param(
    [string] $BuildDir = "",
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]] $UsdviewArgs
)

$ErrorActionPreference = "Stop"
$projectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
if ($BuildDir) { $env:PRISM_BUILD_DIR = $BuildDir }
. (Join-Path $projectRoot "prism_env.ps1")
# usdview's Hydra Settings dialog has no scroll bar: list the everyday settings there.
if (-not $env:PRISM_HYDRA_SETTINGS) { $env:PRISM_HYDRA_SETTINGS = "basic" }
# usdview's own selection highlight needs PrismRT's tasks (docs/hydra_settings.md): the
# stock task cannot highlight a single instance.
if (-not $env:PRISM_HYDRA_NATIVE_TASKS) { $env:PRISM_HYDRA_NATIVE_TASKS = "1" }
# prismUsdview keeps usdview's saved colour correction and default dome light
# unless these name a start-up state: this launcher starts in openColorIO (the
# OCIO config prism_env.ps1 sets) with the default dome light on, so a stage
# without lights is not black. "saved" keeps usdview's own state.
if (-not $env:PRISM_USDVIEW_COLOR_CORRECTION) { $env:PRISM_USDVIEW_COLOR_CORRECTION = "openColorIO" }
if (-not $env:PRISM_USDVIEW_DEFAULT_DOME_LIGHT) { $env:PRISM_USDVIEW_DEFAULT_DOME_LIGHT = "on" }

$usdview = $env:PRISM_USDVIEW
if ($usdview -and -not (Test-Path -LiteralPath $usdview)) { $usdview = $null }
# Prefer the Python entry point when available. Some Windows USD builds
# install a batch wrapper as the extensionless script that usdview.cmd feeds
# to Python. Running the actual entry point avoids that broken wrapper chain.
$pythonEntries = @()
if ($env:PRISM_USD_ROOT) {
    $pythonEntries += Join-Path $env:PRISM_USD_ROOT "lib\python\usdview.py"
}
if ($env:PRISM_USD_SOURCE_ROOT) {
    $pythonEntries += Join-Path $env:PRISM_USD_SOURCE_ROOT "pxr\usdImaging\bin\usdview\usdview.py"
} elseif ($env:PRISM_USD_ROOT) {
    # Conventional source/install layout; no assumption about its machine path.
    $pythonEntries += Join-Path (Split-Path -Parent $env:PRISM_USD_ROOT) "pxr\usdImaging\bin\usdview\usdview.py"
}
if (-not $usdview) {
    $usdview = $pythonEntries | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
}
if (-not $usdview) {
    $command = Get-Command usdview -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) { $usdview = $command.Source }
}
if (-not $usdview -and $env:PRISM_USD_ROOT) {
    foreach ($candidate in @("bin\usdview.exe", "bin\usdview.cmd", "bin\usdview.bat",
                             "lib\python\usdview.py")) {
        $path = Join-Path $env:PRISM_USD_ROOT $candidate
        if (Test-Path -LiteralPath $path) { $usdview = $path; break }
    }
}
if (-not $usdview) {
    throw "usdview was not found. Put it on PATH or set PRISM_USDVIEW to its launcher."
}
if ($usdview -match '\.py$') {
    $python = if ($env:PRISM_PYTHON_ROOT) { Join-Path $env:PRISM_PYTHON_ROOT "python.exe" } else { "python" }
    & $python $usdview @UsdviewArgs
} else {
    & $usdview @UsdviewArgs
}
exit $LASTEXITCODE
