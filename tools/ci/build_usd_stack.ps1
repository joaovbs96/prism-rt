<#
.SYNOPSIS
  Builds OpenSubdiv, MaterialX and OpenUSD for the Windows CI, the way the
  development machine builds them (separate prefixes, RelWithDebInfo, oneTBB).

.DESCRIPTION
  Expects oneTBB's binary release already extracted (-TbbRoot), the image
  libraries' prefix (-OcioRoot, PRISM_IMAGE_DEPS_PREFIX: the OpenColorIO
  PrismRT itself links, for usdview's OCIO colour correction) and the Python from tools/deps.json on PATH (actions/setup-python). Installs into
  <Prefix>\osd, <Prefix>\mtlx and <Prefix>\usd (or the explicit -OsdPrefix,
  -MaterialXPrefix and -UsdPrefix), and removes the .pdb files so the result is
  small enough to cache. The tags and pip versions come from tools/deps.json;
  tools/build_deps_local.ps1 runs this same script on a development machine;
  -UsdOnly rebuilds OpenUSD alone against existing OpenSubdiv and MaterialX
  prefixes. OpenUSD is built unmodified.

  -NoGpu -NoPython build the OpenUSD the wheels ship, as the Linux wheels'
  (tools/build_usd_linux.sh --no-gpu --no-python): no Storm, GL, hgi, usdview,
  OpenColorIO plugin or Python bindings, so no library links a
  version-specific Python and the stable-ABI wheels load on every CPython.
#>
param(
    [string] $Prefix = "",
    [Parameter(Mandatory)] [string] $TbbRoot,
    # The image libraries' prefix holding OpenColorIO (tools/deps.json image_deps).
    [Parameter(Mandatory)] [string] $OcioRoot,
    # Clones and build trees. A short folder of its own, not under a user profile.
    [string] $SourceDir = (Join-Path ([IO.Path]::GetTempPath()) "prism-usd-stack"),
    [string] $OsdPrefix = "",
    [string] $MaterialXPrefix = "",
    [string] $UsdPrefix = "",
    [string] $Configuration = "RelWithDebInfo",
    # The Python install to build OpenUSD against (default: python on PATH, which must be
    # deps.json's version). Any version is accepted when given.
    [string] $PythonRoot = "",
    # Parallel build jobs; 0 lets MSBuild use every core.
    [int] $Jobs = 0,
    # Use the already-installed pip modules instead of installing the pinned
    # ones (a developer's own Python); the script still checks that they import.
    [switch] $SkipPipInstall,
    [switch] $KeepPdb,
    # Build OpenUSD only; OpenSubdiv and MaterialX must already be installed in
    # their prefixes.
    [switch] $UsdOnly,
    # No Storm, GL, hgi, usdview, OpenColorIO plugin, execution system or
    # command-line tools: the imaging libraries PrismRT uses (hd, hio,
    # usdImaging, hdMtlx) only.
    [switch] $NoGpu,
    # No Python bindings (and no usdview): the libraries link no Python.
    [switch] $NoPython
)
$ErrorActionPreference = "Stop"
Import-Module (Join-Path (Split-Path -Parent $PSScriptRoot) "deps.psm1") -Force
$deps = Get-PrismDeps
$OpenSubdivTag = $deps.opensubdiv.tag
$MaterialXTag = $deps.materialx.tag
$UsdTag = $deps.openusd.tag

function Run([string] $what, [scriptblock] $block) {
    Write-Host "::group::$what"
    $sw = [Diagnostics.Stopwatch]::StartNew()
    # Windows PowerShell turns redirected native stderr (CMake warnings) into
    # terminating errors under "Stop"; the exit code is the real verdict.
    $saved = $ErrorActionPreference; $ErrorActionPreference = "Continue"
    $global:LASTEXITCODE = 0
    try { & $block } finally { $ErrorActionPreference = $saved }
    if ($LASTEXITCODE) { throw "$what failed: $LASTEXITCODE" }
    Write-Host ("{0} took {1:N0} s" -f $what, $sw.Elapsed.TotalSeconds)
    Write-Host "::endgroup::"
}
function Clone([string] $url, [string] $tag, [string] $dest) {
    # A checkout of this tag left by an earlier attempt of the same step is kept,
    # with its build tree, so a retried build continues instead of starting over.
    if ((Test-Path -LiteralPath (Join-Path $dest ".git")) -and ((git -C $dest describe --tags --exact-match 2>$null) -eq $tag)) {
        Write-Host "reusing $dest at $tag"
        return
    }
    if (Test-Path -LiteralPath $dest) { Remove-Item -LiteralPath $dest -Recurse -Force }
    # core.autocrlf=false: the checkout matches the repository byte for byte, so
    # sources match upstream on any Git configuration.
    Run "clone $url $tag" {
        Invoke-PrismRetry "git clone of $url" {
            if (Test-Path -LiteralPath $dest) { Remove-Item -LiteralPath $dest -Recurse -Force }
            git clone --quiet --depth 1 --config core.autocrlf=false --branch $tag $url $dest
            if ($LASTEXITCODE) { throw "git clone exited with $LASTEXITCODE" }
        }
    }
}
function Fwd([string] $path) { return $path.Replace('\', '/') }

if (-not $Prefix -and -not ($OsdPrefix -and $MaterialXPrefix -and $UsdPrefix)) {
    throw "Pass -Prefix, or all of -OsdPrefix, -MaterialXPrefix and -UsdPrefix."
}
$osdPrefix = if ($OsdPrefix) { $OsdPrefix } else { Join-Path $Prefix "osd" }
$mtlxPrefix = if ($MaterialXPrefix) { $MaterialXPrefix } else { Join-Path $Prefix "mtlx" }
$usdPrefix = if ($UsdPrefix) { $UsdPrefix } else { Join-Path $Prefix "usd" }
New-Item -ItemType Directory -Force -Path $osdPrefix, $mtlxPrefix, $usdPrefix, $SourceDir | Out-Null
# The work tree's path in the binaries (__FILE__) and the PDB paths trimmed; also the oneTBB and
# OpenColorIO prefixes, whose headers OpenUSD's macros name.
Set-PrismBuildPathTrim -WorkDir $SourceDir
Set-PrismParallelCompile -Jobs $Jobs
foreach ($headerRoot in @($TbbRoot, $OcioRoot)) {
    $env:CL = ("/d1trimfile:{0}\ {1}" -f [IO.Path]::GetFullPath($headerRoot).TrimEnd('\'), $env:CL).Trim()
}
if ($NoPython) {
    $python = ""; $pyVersion = "none"
} elseif ($PythonRoot) {
    # An explicit interpreter may be another version than deps.json's; its
    # modules (usdview's PySide6 and PyOpenGL) must be installed in it.
    $pythonRoot = [IO.Path]::GetFullPath($PythonRoot)
    $python = Get-PrismPythonExe $pythonRoot
    $env:PATH = "$pythonRoot;$(Join-Path $pythonRoot 'Scripts');$env:PATH"
} else {
    $python = (Get-Command python).Source
    $pythonRoot = Split-Path -Parent $python
}
if ($python) { $pyVersion = (& $python -c "import sys; print('%d.%d' % sys.version_info[:2])").Trim() }
if ($python -and -not $PythonRoot -and $pyVersion -ne $deps.python.version) {
    throw "Python $($deps.python.version) expected (tools/deps.json), found $pyVersion at $python (or pass -PythonRoot)"
}
$tbbDir = Fwd (Join-Path $TbbRoot "lib\cmake\tbb")
if (-not (Test-Path -LiteralPath (Join-Path $TbbRoot "lib\cmake\tbb"))) { throw "No oneTBB CMake package under $TbbRoot" }
$ocioAbi = Join-Path $OcioRoot "include\OpenColorIO\OpenColorABI.h"
$ocioLib = Join-Path $OcioRoot "lib\OpenColorIO.lib"
if (-not ((Test-Path -LiteralPath $ocioAbi) -and (Test-Path -LiteralPath $ocioLib))) {
    throw "No OpenColorIO under $OcioRoot (the image libraries' prefix)"
}
$expectedOcio = Get-PrismImageDepVersion opencolorio
$ocioVersion = (Select-String -LiteralPath $ocioAbi -Pattern '#define OCIO_VERSION_FULL_STR\s+"([0-9.]+)"').Matches[0].Groups[1].Value
if ($ocioVersion -ne $expectedOcio) {
    throw "OpenColorIO $expectedOcio expected (tools/deps.json), $OcioRoot has $ocioVersion"
}
if ($UsdOnly) {
    foreach ($config in @("$osdPrefix\lib\cmake\OpenSubdiv", "$mtlxPrefix\lib\cmake\MaterialX")) {
        if (-not (Test-Path -LiteralPath $config)) { throw "-UsdOnly: $config does not exist" }
    }
}
# A user-wide `vcpkg integrate install` on the machine makes every MSBuild
# project prepend that vcpkg's include directory and auto-link its libraries:
# an OpenColorIO there would silently replace -OcioRoot's in Hdx. Keep it out
# of these builds.
$env:VCPkgLocalAppDataDisabled = "1"
$generator = @("-G", "Visual Studio 17 2022", "-A", "x64")
# @() outside the if: a one-element array returned from it unwraps to a string,
# and splatting a string passes it one character at a time.
$parallel = @(if ($Jobs -gt 0) { "--parallel", "$Jobs" } else { "--parallel" })
Write-Host "OpenSubdiv $OpenSubdivTag -> $osdPrefix"
Write-Host "MaterialX $MaterialXTag -> $mtlxPrefix"
Write-Host "OpenUSD $UsdTag -> $usdPrefix"
Write-Host "oneTBB $TbbRoot, Python $pyVersion $python"
Write-Host "OpenColorIO $ocioVersion $OcioRoot"

# usdview is only built when its Python modules are importable; it needs Storm
# and the bindings.
$usdview = -not ($NoGpu -or $NoPython)
if ($usdview -and -not $SkipPipInstall) {
    $requirements = Get-PrismPipRequirements
    Run "pip modules for the usdview build" {
        Invoke-PrismRetry "pip install" {
            python -m pip install --disable-pip-version-check @requirements
            if ($LASTEXITCODE) { throw "pip install exited with $LASTEXITCODE" }
        }
    }
}
if ($usdview) {
    Run "check the usdview Python modules" {
        python -c "import PySide6, OpenGL; print('PySide6', PySide6.__version__, 'PyOpenGL', OpenGL.__version__)"
    }
}

if (-not $UsdOnly) {
# OpenSubdiv
$osdSrc = Join-Path $SourceDir "OpenSubdiv"
Clone "https://github.com/PixarAnimationStudios/OpenSubdiv" $OpenSubdivTag $osdSrc
Run "configure OpenSubdiv" {
    cmake -S $osdSrc -B "$osdSrc\build" @generator "-DCMAKE_INSTALL_PREFIX=$(Fwd $osdPrefix)" `
        -DBUILD_SHARED_LIBS=ON -DNO_TUTORIALS=1 -DNO_EXAMPLES=1 -DNO_REGRESSION=1 -DNO_TESTS=1 `
        -DNO_DOC=1 -DNO_CLEW=1 -DNO_CUDA=1 -DNO_OPENCL=1 -DNO_DX=1 -DNO_PTEX=1 -DNO_GLFW=1 -DNO_TBB=1
}
Run "build OpenSubdiv" { cmake --build "$osdSrc\build" --target install --config $Configuration @parallel }

# MaterialX
$mtlxSrc = Join-Path $SourceDir "MaterialX"
Clone "https://github.com/AcademySoftwareFoundation/MaterialX" $MaterialXTag $mtlxSrc
Run "configure MaterialX" {
    cmake -S $mtlxSrc -B "$mtlxSrc\build" @generator "-DCMAKE_INSTALL_PREFIX=$(Fwd $mtlxPrefix)" `
        -DMATERIALX_BUILD_SHARED_LIBS=ON -DMATERIALX_BUILD_GEN_MDL=ON -DMATERIALX_BUILD_GEN_GLSL=ON -DMATERIALX_BUILD_GEN_OSL=ON `
        -DMATERIALX_BUILD_GEN_ESSL=ON -DMATERIALX_BUILD_GEN_MSL=ON -DMATERIALX_BUILD_PYTHON=OFF `
        -DMATERIALX_BUILD_VIEWER=OFF -DMATERIALX_BUILD_GRAPH_EDITOR=OFF -DMATERIALX_BUILD_RENDER=ON `
        -DMATERIALX_BUILD_TESTS=OFF -DMATERIALX_INSTALL_PYTHON=OFF -DMATERIALX_BUILD_DOCS=OFF
}
Run "build MaterialX" { cmake --build "$mtlxSrc\build" --target install --config $Configuration @parallel }
}

# OpenUSD. Since 26.08 the Python modules default to Lib\site-packages on
# Windows; PXR_PYTHON_INSTALL_DIR keeps the lib\python layout that
# prism_env.ps1, the package and the tests expect.
# OpenColorIO gives Hdx's colour correction task its openColorIO mode (usdview,
# usdrecord); OCIO_LOCATION makes OpenUSD's FindOpenColorIO module find -OcioRoot's.
$usdSrc = Join-Path $SourceDir "OpenUSD"
Clone "https://github.com/PixarAnimationStudios/OpenUSD" $UsdTag $usdSrc
$gpu = if ($NoGpu) { "OFF" } else { "ON" }
$pythonOptions = @(if ($NoPython) { "-DPXR_ENABLE_PYTHON_SUPPORT=OFF" } else {
    "-DPXR_ENABLE_PYTHON_SUPPORT=ON", "-DPython3_EXECUTABLE=$(Fwd $python)", "-DPython3_ROOT_DIR=$(Fwd $pythonRoot)",
    "-DPXR_PYTHON_INSTALL_DIR=lib/python" })
Run "configure OpenUSD" {
    cmake -S $usdSrc -B "$usdSrc\build" @generator "-DCMAKE_INSTALL_PREFIX=$(Fwd $usdPrefix)" @pythonOptions `
        "-DTBB_DIR=$tbbDir" -DPXR_FIND_TBB_IN_CONFIG=ON `
        "-DOpenSubdiv_DIR=$(Fwd $osdPrefix)/lib/cmake/OpenSubdiv" `
        "-DOPENSUBDIV_INCLUDE_DIR=$(Fwd $osdPrefix)/include/opensubdiv" `
        "-DMaterialX_DIR=$(Fwd $mtlxPrefix)/lib/cmake/MaterialX" `
        -DPXR_BUILD_TESTS=OFF -DPXR_BUILD_EXAMPLES=OFF -DPXR_BUILD_TUTORIALS=OFF `
        -DPXR_BUILD_DOCUMENTATION=OFF -DPXR_BUILD_HTML_DOCUMENTATION=OFF `
        -DPXR_BUILD_IMAGING=ON -DPXR_BUILD_USD_IMAGING=ON "-DPXR_BUILD_USDVIEW=$(if ($usdview) { 'ON' } else { 'OFF' })" `
        "-DPXR_BUILD_GPU_SUPPORT=$gpu" "-DPXR_ENABLE_GL_SUPPORT=$gpu" `
        -DPXR_ENABLE_MATERIALX_SUPPORT=ON "-DPXR_BUILD_USD_TOOLS=$gpu" "-DPXR_BUILD_EXEC=$gpu" `
        "-DPXR_BUILD_OPENCOLORIO_PLUGIN=$gpu" "-DOCIO_LOCATION=$(Fwd $OcioRoot)"
}
# usdzip includes usdUtilsValidators' validatorTokens.h, which that project copies
# into the build tree, but the usdzip project does not depend on it. MSBuild
# (--parallel) can compile usdzip before the copy and stop with C1083. Building
# the project that owns the header first fixes the order; OpenUSD is unchanged.
if (Test-Path -LiteralPath (Join-Path $usdSrc "build\pxr\usdValidation\usdUtilsValidators\usdUtilsValidators.vcxproj")) {
    Run "build usdUtilsValidators (owner of generated headers other projects include)" {
        cmake --build "$usdSrc\build" --target usdUtilsValidators --config $Configuration @parallel
    }
}
Run "build OpenUSD" { cmake --build "$usdSrc\build" --target install --config $Configuration @parallel }

$ocioDll = "OpenColorIO_{0}_{1}.dll" -f $ocioVersion.Split('.')[0], $ocioVersion.Split('.')[1]
if (-not $NoGpu) {
    $hdx = [IO.File]::ReadAllBytes((Join-Path $usdPrefix "lib\usd_hdx.dll"))
    if (-not [Text.Encoding]::ASCII.GetString($hdx).Contains($ocioDll)) {
        throw "usd_hdx.dll does not import ${ocioDll}: OpenUSD was built without OpenColorIO"
    }
}
if ($NoPython) {
    # The point of the build: no library may name a version-specific Python DLL.
    $linked = Get-ChildItem $usdPrefix -Recurse -File -Include *.dll, *.exe |
        Where-Object { [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($_.FullName)) -match 'python3\d+\.dll' }
    if ($linked) { throw "OpenUSD built without Python links Python: $($linked.Name -join ', ')" }
}
if (Get-ChildItem $usdPrefix -Recurse -Filter "OpenColorIO*.dll" -File) {
    throw "The OpenUSD install contains an OpenColorIO DLL; PrismRT's one (the image libraries') must be the only one."
}

# The package script needs the usdview entry point, which the install only
# provides as an extensionless wrapper.
if ($usdview) {
    Copy-Item (Join-Path $usdSrc "pxr\usdImaging\bin\usdview\usdview.py") (Join-Path $usdPrefix "lib\python\usdview.py")
}
Copy-Item (Join-Path $usdSrc "LICENSE.txt") (Join-Path $usdPrefix "LICENSE.txt")
Copy-Item (Join-Path $usdSrc "NOTICE.txt") (Join-Path $usdPrefix "NOTICE.txt") -ErrorAction SilentlyContinue

if (Test-Path -LiteralPath (Join-Path $usdPrefix "include\tbb")) {
    throw "The OpenUSD install contains legacy TBB headers; it was built against the wrong TBB."
}
if ($usdview -and -not (Test-Path -LiteralPath (Join-Path $usdPrefix "lib\python\pxr\Usdviewq"))) {
    throw "The OpenUSD install has no usdview (pxr.Usdviewq); were PySide6 and PyOpenGL importable?"
}
foreach ($dir in @(if ($UsdOnly) { $usdPrefix } else { $osdPrefix; $mtlxPrefix; $usdPrefix })) {
    if (-not $KeepPdb) { Get-ChildItem $dir -Recurse -Filter *.pdb -File | Remove-Item -Force }
    "{0}: {1:N0} MiB" -f $dir, ((Get-ChildItem $dir -Recurse -File | Measure-Object Length -Sum).Sum / 1MB)
}
