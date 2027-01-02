<#
.SYNOPSIS
  Downloads the prebuilt dependencies for the Windows CI into <Prefix>:
  oneTBB (tbb), Embree (embree) and the MDL SDK (mdl; headers and DLLs only).
  The versions and the SHA-512 of the oneTBB and Embree archives come from
  tools/deps.json; a mismatch stops the script. The MDL SDK binary release imports
  nvcuda.dll; CI builds the SDK instead (build_mdl_sdk.ps1).
#>
param(
    [Parameter(Mandatory)] [string] $Prefix,
    [string[]] $Components = @("tbb", "embree", "mdl")
)
$ErrorActionPreference = "Stop"
Import-Module (Join-Path (Split-Path -Parent $PSScriptRoot) "deps.psm1") -Force
$deps = Get-PrismDeps
$TbbVersion = $deps.onetbb.version
$EmbreeVersion = $deps.embree.version
$MdlRelease = $deps.mdl_sdk.tag
$MdlBuild = $deps.mdl_sdk.build
$ProgressPreference = "SilentlyContinue"
New-Item -ItemType Directory -Force -Path $Prefix | Out-Null
$tmp = Join-Path $Prefix "_download"
New-Item -ItemType Directory -Force -Path $tmp | Out-Null

function Get-Zip([string] $url, [string] $name, [string] $sha512 = "") {
    $file = Join-Path $tmp $name
    Write-Host "Downloading $url"
    Save-PrismDownload $url $file
    if ($sha512) {
        $hash = (Get-FileHash -LiteralPath $file -Algorithm SHA512).Hash.ToLowerInvariant()
        if ($hash -ne $sha512) { throw "$file has SHA-512 $hash, tools/deps.json says $sha512" }
    }
    return $file
}

# oneTBB: <Prefix>\tbb\oneapi-tbb-<version>\{include,lib,redist}
if ($Components -contains "tbb") {
    $zip = Get-Zip "https://github.com/uxlfoundation/oneTBB/releases/download/v$TbbVersion/oneapi-tbb-$TbbVersion-win.zip" "tbb.zip" $deps.onetbb.windows_sha512
    Expand-Archive -LiteralPath $zip -DestinationPath (Join-Path $Prefix "tbb") -Force
}

# Embree: the zip has no top-level folder.
if ($Components -contains "embree") {
    $zip = Get-Zip "https://github.com/embree/embree/releases/download/v$EmbreeVersion/embree-$EmbreeVersion.x64.windows.zip" "embree.zip" $deps.embree.windows_sha512
    Expand-Archive -LiteralPath $zip -DestinationPath (Join-Path $Prefix "embree") -Force
}

# MDL SDK: keep only what PrismRT compiles and runs against.
if ($Components -contains "mdl") {
$zip = Get-Zip "https://github.com/NVIDIA/MDL-SDK/releases/download/$MdlRelease/MDL-SDK-$MdlRelease-$MdlBuild-nt-x86-64.zip" "mdl.zip"
$mdlTmp = Join-Path $tmp "mdl"
Expand-Archive -LiteralPath $zip -DestinationPath $mdlTmp -Force
$inner = Get-ChildItem $mdlTmp -Directory | Select-Object -First 1
$mdl = Join-Path $Prefix "mdl"
New-Item -ItemType Directory -Force -Path $mdl | Out-Null
foreach ($item in @("include", "bin", "LICENSE.md", "LICENSE_THIRDPARTY.md")) {
    Copy-Item -LiteralPath (Join-Path $inner.FullName $item) -Destination $mdl -Recurse -Force
}
}
Remove-Item -LiteralPath $tmp -Recurse -Force
Get-ChildItem $Prefix -Directory | ForEach-Object { Write-Host "$($_.Name): $((Get-ChildItem $_.FullName -Name | Select-Object -First 8) -join ', ')" }
