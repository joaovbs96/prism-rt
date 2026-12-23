<#
.SYNOPSIS
  Exports tools/deps.json to a GitHub Actions job: the cache keys and the
  versions as environment variables (GITHUB_ENV) and step outputs
  (GITHUB_OUTPUT), so the workflow holds no version literals.

.DESCRIPTION
  Environment and outputs:
    IMAGES_KEY    / images_key  image libraries cache key
    USD_STACK_KEY / usd_key   OpenSubdiv + MaterialX + OpenUSD cache key
    USD_WHEEL_KEY / usd_wheel_key  the wheels' OpenUSD (no GPU, no Python) cache key
    MDL_SDK_KEY   / mdl_key   MDL SDK cache key
    OIDN_KEY      / oidn_key  Open Image Denoise cache key
    OPENVDB_KEY   / openvdb_key  OpenVDB cache key
    PRISM_DEP_<NAME>          one per version (ONETBB, EMBREE, PYTHON, NANOBIND, ...)
    PRISM_DEP_VULKAN_SDK_SHA256, PRISM_DEP_VULKAN_RT_SHA256  of the Vulkan SDK's installer and runtime
    python                    for actions/setup-python
  Outside Actions (no GITHUB_ENV) it prints them, as a dry run.
#>
$ErrorActionPreference = "Stop"
Import-Module (Join-Path (Split-Path -Parent $PSScriptRoot) "deps.psm1") -Force
$d = Get-PrismDeps
$values = [ordered]@{
    IMAGES_KEY                = Get-PrismCacheKey -Stack images
    USD_STACK_KEY             = Get-PrismCacheKey -Stack usd
    USD_WHEEL_KEY             = Get-PrismCacheKey -Stack usd-wheel
    MDL_SDK_KEY               = Get-PrismCacheKey -Stack mdl
    OIDN_KEY                  = Get-PrismCacheKey -Stack oidn
    OPENVDB_KEY               = Get-PrismCacheKey -Stack openvdb
    PRISM_DEP_OPENIMAGEIO     = Get-PrismImageDepVersion openimageio
    PRISM_DEP_OPENCOLORIO     = Get-PrismImageDepVersion opencolorio
    PRISM_DEP_OPENUSD         = $d.openusd.version
    PRISM_DEP_MATERIALX       = $d.materialx.version
    PRISM_DEP_OPENSUBDIV      = $d.opensubdiv.version
    PRISM_DEP_ONETBB          = $d.onetbb.version
    PRISM_DEP_EMBREE          = $d.embree.version
    PRISM_DEP_OIDN            = $d.oidn.version
    PRISM_DEP_OPENVDB         = $d.openvdb.version
    PRISM_DEP_MDL_SDK         = $d.mdl_sdk.version
    PRISM_DEP_PYTHON          = $d.python.version
    PRISM_DEP_VULKAN_SDK      = $d.vulkan_sdk.version
    PRISM_DEP_VULKAN_SDK_SHA256 = $d.vulkan_sdk.sha256.windows
    PRISM_DEP_VULKAN_RT_SHA256  = $d.vulkan_sdk.sha256.windows_runtime
    PRISM_DEP_NANOBIND        = $d.nanobind.version
}
$outputs = [ordered]@{
    images_key = $values.IMAGES_KEY
    usd_key = $values.USD_STACK_KEY
    usd_wheel_key = $values.USD_WHEEL_KEY
    mdl_key = $values.MDL_SDK_KEY
    oidn_key = $values.OIDN_KEY
    openvdb_key = $values.OPENVDB_KEY
    python  = $d.python.version
}
if ($env:GITHUB_ENV) {
    foreach ($k in $values.Keys) { "$k=$($values[$k])" | Out-File -FilePath $env:GITHUB_ENV -Append -Encoding utf8 }
    foreach ($k in $outputs.Keys) { "$k=$($outputs[$k])" | Out-File -FilePath $env:GITHUB_OUTPUT -Append -Encoding utf8 }
}
foreach ($k in $values.Keys) { Write-Host "$k=$($values[$k])" }
foreach ($k in $outputs.Keys) { Write-Host "output $k=$($outputs[$k])" }
