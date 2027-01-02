<#
.SYNOPSIS
  Builds stock OpenUSD (no patches) with imaging, usdview, MaterialX and the
  OpenColorIO plugin against the OpenColorIO of the stock image libraries
  (tools/build_image_deps_windows.ps1), into a versioned prefix of its own:

    <Root>\openusd-<version>-ocio<version>-stock

  With -PythonRoot of another Python than deps.json's, the prefix and the work
  folder carry a -py<version> suffix (...-stock-py312).

.DESCRIPTION
  Versions come from tools/deps.json. The other prefixes are expected under
  <Root> by their versioned names (opensubdiv-<v>, materialx-<v>,
  image-deps-oiio<v>-ocio<v>), the way tools/build_deps_local.ps1 installs them;
  -TbbRoot is oneTBB's binary release (with lib\cmake\tbb) and -PythonRoot a
  Python of deps.json's version with PySide6 and PyOpenGL (usdview). Like the
  other Windows builds: Visual Studio 2022, RelWithDebInfo, the .pdb files kept,
  the Python modules under lib\python, and vcpkg's MSBuild integration disabled.
  OpenUSD's sources are cloned at the tag from GitHub, or from -Source (a local
  clone) when it is given.

.EXAMPLE
  ./tools/build_usd_windows.ps1 -WorkDir <work dir> -Root <deps root> -TbbRoot <oneTBB root>
#>
param(
    # A short folder of its own, not under a user profile (see build_image_deps_windows.ps1).
    [string] $WorkDir = "C:\b\openusd",
    [Parameter(Mandatory)] [string] $Root,
    [Parameter(Mandatory)] [string] $TbbRoot,
    [string] $PythonRoot = "",
    [string] $Source = "",
    [string] $Configuration = "RelWithDebInfo",
    [int] $Jobs = 6
)
$ErrorActionPreference = "Stop"
Import-Module (Join-Path $PSScriptRoot "deps.psm1") -Force
$deps = Get-PrismDeps
function Fwd([string] $path) { return $path.Replace('\', '/') }
$versions = @{}
foreach ($p in $deps.image_deps.packages) { $versions[$p.name] = $p.version }
$ocio = $versions["opencolorio"]
$Root = [IO.Path]::GetFullPath($Root)
$images = Join-Path $Root ("image-deps-oiio{0}-ocio{1}" -f $versions["openimageio"], $ocio)
$osd = Join-Path $Root "opensubdiv-$($deps.opensubdiv.version)"
$mtlx = Join-Path $Root "materialx-$($deps.materialx.version)"
$prefix = Join-Path $Root "openusd-$($deps.openusd.version)-ocio$ocio-stock"
foreach ($dir in @($osd, $mtlx, $images, (Join-Path $TbbRoot "lib\cmake\tbb"))) {
    if (-not (Test-Path -LiteralPath $dir)) { throw "missing $dir" }
}
if (-not $PythonRoot) {
    $PythonRoot = Join-Path $env:LOCALAPPDATA ("Programs\Python\Python" + $deps.python.version.Replace(".", ""))
}
$python = Get-PrismPythonExe $PythonRoot
# A Python other than deps.json's gets a prefix and a work folder of its own.
$pySuffix = (Get-PrismPythonInfo $python).Suffix
$prefix = "$prefix$pySuffix"
$WorkDir = "$($WorkDir.TrimEnd('\'))$pySuffix"
$env:PATH = "$PythonRoot;$(Join-Path $PythonRoot 'Scripts');" + `
    ((($env:PATH -split ';') | Where-Object { $_ -and $_ -notmatch 'vcpkg' -and -not $_.StartsWith($Root, [StringComparison]::OrdinalIgnoreCase) }) -join ';')
& $python -c "import PySide6, OpenGL"
if ($LASTEXITCODE) { throw "PySide6 and PyOpenGL are needed for the usdview build" }

# Keep a user-wide vcpkg out of the MSBuild projects; files compile in
# parallel within each project, up to -Jobs at a time.
$env:VCPkgLocalAppDataDisabled = "1"
Set-PrismParallelCompile -Jobs $Jobs
New-Item -ItemType Directory -Force -Path $WorkDir, $prefix | Out-Null
$src = Join-Path (Resolve-Path -LiteralPath $WorkDir).Path "OpenUSD"
# The work tree's path in the binaries (__FILE__) and the PDB paths trimmed.
Set-PrismBuildPathTrim -WorkDir (Resolve-Path -LiteralPath $WorkDir).Path
if (Test-Path -LiteralPath $src) { Remove-Item -LiteralPath $src -Recurse -Force }
$remote = if ($Source) { $Source } else { "https://github.com/PixarAnimationStudios/OpenUSD" }
git clone --quiet --depth 1 --config core.autocrlf=false --branch $deps.openusd.tag $remote $src
if ($LASTEXITCODE) { throw "git clone of OpenUSD failed" }

# Windows PowerShell turns redirected native stderr (CMake warnings) into terminating errors under
# "Stop"; the exit codes are checked below.
$ErrorActionPreference = "Continue"
$sw = [Diagnostics.Stopwatch]::StartNew()
# Since 26.08 the Python modules default to Lib\site-packages on Windows;
# PXR_PYTHON_INSTALL_DIR keeps the lib\python layout the environment scripts expect.
cmake -S $src -B "$src\build" -G "Visual Studio 17 2022" -A x64 "-DCMAKE_INSTALL_PREFIX=$(Fwd $prefix)" `
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 "-DPython3_EXECUTABLE=$(Fwd $python)" "-DPython3_ROOT_DIR=$(Fwd $PythonRoot)" `
    "-DTBB_DIR=$(Fwd $TbbRoot)/lib/cmake/tbb" -DPXR_FIND_TBB_IN_CONFIG=ON -DPXR_PYTHON_INSTALL_DIR=lib/python `
    "-DOpenSubdiv_DIR=$(Fwd $osd)/lib/cmake/OpenSubdiv" "-DOPENSUBDIV_INCLUDE_DIR=$(Fwd $osd)/include/opensubdiv" `
    "-DMaterialX_DIR=$(Fwd $mtlx)/lib/cmake/MaterialX" `
    -DPXR_BUILD_TESTS=OFF -DPXR_BUILD_EXAMPLES=OFF -DPXR_BUILD_TUTORIALS=OFF -DPXR_BUILD_DOCUMENTATION=OFF `
    -DPXR_BUILD_HTML_DOCUMENTATION=OFF -DPXR_BUILD_IMAGING=ON -DPXR_BUILD_USD_IMAGING=ON -DPXR_BUILD_USDVIEW=ON `
    -DPXR_BUILD_GPU_SUPPORT=ON -DPXR_ENABLE_PYTHON_SUPPORT=ON -DPXR_ENABLE_MATERIALX_SUPPORT=ON `
    -DPXR_BUILD_USD_TOOLS=ON -DPXR_BUILD_OPENCOLORIO_PLUGIN=ON `
    "-DOpenColorIO_DIR=$(Fwd $images)/lib/cmake/OpenColorIO" `
    > "$WorkDir\openusd.configure.log" 2>&1
if ($LASTEXITCODE) { Get-Content "$WorkDir\openusd.configure.log" -Tail 40; throw "configure failed" }
cmake --build "$src\build" --target install --config $Configuration --parallel $Jobs > "$WorkDir\openusd.build.log" 2>&1
if ($LASTEXITCODE) {
    Select-String -Path "$WorkDir\openusd.build.log" -Pattern ' error |FAILED' | Select-Object -First 20
    throw "build failed"
}

$ocioDll = "OpenColorIO_{0}_{1}.dll" -f $ocio.Split('.')[0], $ocio.Split('.')[1]
$hdx = [IO.File]::ReadAllBytes((Join-Path $prefix "lib\usd_hdx.dll"))
if (-not [Text.Encoding]::ASCII.GetString($hdx).Contains($ocioDll)) {
    throw "usd_hdx.dll does not import ${ocioDll}: OpenUSD was built without OpenColorIO"
}
if (Get-ChildItem $prefix -Recurse -Filter "OpenColorIO*.dll" -File) {
    throw "The OpenUSD install contains an OpenColorIO DLL; the image prefix's must be the only one."
}
if (Get-ChildItem $prefix -Recurse -File -Include *.cmake | Select-String -Pattern 'vcpkg' -List) {
    throw "The OpenUSD install refers to a vcpkg tree"
}
Copy-Item (Join-Path $src "pxr\usdImaging\bin\usdview\usdview.py") (Join-Path $prefix "lib\python\usdview.py")
Copy-Item (Join-Path $src "LICENSE.txt") (Join-Path $prefix "LICENSE.txt")
Copy-Item (Join-Path $src "NOTICE.txt") (Join-Path $prefix "NOTICE.txt") -ErrorAction SilentlyContinue
if (Test-Path -LiteralPath (Join-Path $prefix "include\tbb")) {
    throw "The OpenUSD install contains legacy TBB headers; it was built against the wrong TBB."
}
if (-not (Test-Path -LiteralPath (Join-Path $prefix "lib\python\pxr\Usdviewq"))) {
    throw "The OpenUSD install has no usdview (pxr.Usdviewq)"
}
"built {0} in {1:N1} min" -f $prefix, $sw.Elapsed.TotalMinutes
