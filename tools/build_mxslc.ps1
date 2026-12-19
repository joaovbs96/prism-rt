<#
.SYNOPSIS
  Builds ShadingLanguageX's compiler library (mxslc++) from its tagged source
  against the pinned MaterialX, into <Root>\mxslc-<version>.

.DESCRIPTION
  Version, tag and commit come from tools/deps.json (mxslc). The sources are
  built unmodified through tools/mxslc/CMakeLists.txt (upstream has no install
  rules). Point mxslc_DIR (cmake/PrismLocalDependencies.cmake) at
  <prefix>\lib\cmake\mxslc; PRISM_ENABLE_SLX then defaults to ON.

.EXAMPLE
  ./tools/build_mxslc.ps1 -Root <deps> -WorkDir <deps>\src -MaterialXDir <deps>\materialx-<version>-shared\lib\cmake\MaterialX
#>
param(
    [Parameter(Mandatory)] [string] $Root,
    [Parameter(Mandatory)] [string] $WorkDir,
    [Parameter(Mandatory)] [string] $MaterialXDir
)
$ErrorActionPreference = "Stop"
$deps = (Get-Content (Join-Path $PSScriptRoot "deps.json") -Raw | ConvertFrom-Json).mxslc
$src = Join-Path $WorkDir "mxslc-$($deps.version)-src"
$build = Join-Path $WorkDir "mxslc-$($deps.version)-build"
$prefix = Join-Path $Root "mxslc-$($deps.version)"
if (-not (Test-Path $src)) { git clone https://github.com/jakethorn/ShadingLanguageX $src; if ($LASTEXITCODE) { throw "clone failed" } }
git -C $src checkout $deps.commit
if ($LASTEXITCODE) { throw "checkout failed" }
cmake -S (Join-Path $PSScriptRoot "mxslc") -B $build "-DMXSLC_SOURCE_DIR=$src/mxslc++" "-DMXSLC_VERSION=$($deps.version)" `
    "-DMaterialX_DIR=$MaterialXDir" "-DCMAKE_INSTALL_PREFIX=$prefix"
if ($LASTEXITCODE) { throw "configure failed" }
cmake --build $build --config RelWithDebInfo --parallel
if ($LASTEXITCODE) { throw "build failed" }
cmake --install $build --config RelWithDebInfo
if ($LASTEXITCODE) { throw "install failed" }
Write-Host "mxslc: $prefix"
