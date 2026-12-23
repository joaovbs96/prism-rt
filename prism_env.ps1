# Load this script before running PrismRT or usdview from a configured build.
# Optional per-machine overrides belong in ignored prism_local_env.ps1 or the
# PRISM_* environment variables documented in docs/hydra_settings.md.
# -LocalEnv (or the PRISM_LOCAL_ENV variable, which run_usdview.ps1 and
# tools/package_windows.ps1 also read) names another local environment file,
# for example one for a different Python; default: prism_local_env.ps1.
# -BuildDir (or PRISM_BUILD_DIR) names the build directory whose plugin, binaries
# and resources are used, relative to this script or absolute; default: build.
# An installed copy, with prism-runtime.json beside it, ignores PRISM_BUILD_DIR.
param([string] $LocalEnv = "", [string] $BuildDir = "")
$projectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$runtimeConfig = Join-Path $projectRoot "prism-runtime.json"
if (-not $BuildDir -and -not (Test-Path -LiteralPath $runtimeConfig)) { $BuildDir = $env:PRISM_BUILD_DIR }
if (-not $BuildDir) { $BuildDir = "build" }
$buildRoot = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $projectRoot $BuildDir }
if (-not $LocalEnv) { $LocalEnv = $env:PRISM_LOCAL_ENV }
if ($LocalEnv) {
    if (-not [IO.Path]::IsPathRooted($LocalEnv) -and -not (Test-Path -LiteralPath $LocalEnv)) {
        $LocalEnv = Join-Path $projectRoot $LocalEnv
    }
    if (-not (Test-Path -LiteralPath $LocalEnv)) { throw "Local environment file not found: $LocalEnv" }
    $localEnv = (Resolve-Path -LiteralPath $LocalEnv).Path
    $env:PRISM_LOCAL_ENV = $localEnv
} else {
    $localEnv = Join-Path $projectRoot "prism_local_env.ps1"
}
if (Test-Path -LiteralPath $localEnv) { . $localEnv }

if (-not (Test-Path -LiteralPath $runtimeConfig)) {
    $runtimeConfig = Join-Path $buildRoot "prism-runtime.json"
}
if (Test-Path -LiteralPath $runtimeConfig) {
    $runtime = Get-Content -LiteralPath $runtimeConfig -Raw | ConvertFrom-Json
    foreach ($setting in @(
        @{ Name = "PRISM_USD_ROOT"; Value = $runtime.usdRoot },
        @{ Name = "PRISM_OPENSUBDIV_ROOT"; Value = $runtime.openSubdivRoot },
        @{ Name = "PRISM_MATERIALX_ROOT"; Value = $runtime.materialXRoot },
        @{ Name = "PRISM_MATERIALX_LIBRARY_PATH"; Value = $runtime.materialXLibraries },
        @{ Name = "PRISM_MATERIALX_MDL"; Value = $runtime.materialXMdl },
        @{ Name = "PRISM_MDL_SDK_ROOT"; Value = $runtime.mdlSdkRoot },
        @{ Name = "PRISM_TBB_REDIST"; Value = $runtime.tbbRuntime },
        @{ Name = "PRISM_EMBREE_RUNTIME_DIR"; Value = $runtime.embreeRuntime },
        @{ Name = "PRISM_EMBREE_BUILD_RUNTIME"; Value = $runtime.embreeBuildRuntime },
        @{ Name = "PRISM_IMAGE_DEPS_BIN"; Value = $runtime.imageDepsRuntime },
        @{ Name = "PRISM_PYTHON_ROOT"; Value = $runtime.pythonRoot },
        @{ Name = "PRISM_OIDN_RUNTIME"; Value = $runtime.oidnRuntime },
        @{ Name = "PRISM_OPENVDB_RUNTIME"; Value = $runtime.openvdbRuntime }
    )) {
        if (-not [Environment]::GetEnvironmentVariable($setting.Name) -and $setting.Value) {
            # An installed prism-runtime.json names its roots relative to its own directory.
            $value = $setting.Value
            if (-not [IO.Path]::IsPathRooted($value)) {
                $value = [IO.Path]::GetFullPath((Join-Path (Split-Path -Parent $runtimeConfig) $value))
            }
            [Environment]::SetEnvironmentVariable($setting.Name, $value, "Process")
        }
    }
}

function Get-PrismSubPath([string] $root, [string] $child) {
    if ($root) { return Join-Path $root $child }
    return $null
}

$usdRoot = $env:PRISM_USD_ROOT
$mtlxRoot = $env:PRISM_MATERIALX_ROOT
$mdlRoot = $env:PRISM_MDL_SDK_ROOT
$pythonRoot = $env:PRISM_PYTHON_ROOT
# An installed copy sits in bin beside prism.dll (cmake --install): bin goes on PATH first, for
# programs built against the SDK elsewhere.
$prismInstalledBin = if (Test-Path -LiteralPath (Join-Path $projectRoot "prism.dll")) { $projectRoot }
$runtimeRoots = @(
    $prismInstalledBin,
    (Get-PrismSubPath $usdRoot "bin"), (Get-PrismSubPath $usdRoot "lib"),
    (Get-PrismSubPath $env:PRISM_OPENSUBDIV_ROOT "bin"),
    $pythonRoot, (Get-PrismSubPath $pythonRoot "DLLs"),
    (Get-PrismSubPath $pythonRoot "Scripts"),
    (Get-PrismSubPath $pythonRoot "Lib\site-packages\PySide6"),
    $env:PRISM_IMAGE_DEPS_BIN,
    (Join-Path $buildRoot "hydra\plugin"),
    (Join-Path $buildRoot "RelWithDebInfo"),
    (Get-PrismSubPath $mtlxRoot "bin"), (Get-PrismSubPath $mtlxRoot "lib"),
    $env:PRISM_TBB_REDIST, $env:PRISM_EMBREE_BUILD_RUNTIME,
    $env:PRISM_EMBREE_RUNTIME_DIR, $env:PRISM_OIDN_RUNTIME, $env:PRISM_OPENVDB_RUNTIME,
    (Get-PrismSubPath $mdlRoot "bin"), (Get-PrismSubPath $mdlRoot "nt-x86-64\lib")
) | Where-Object { $_ -and (Test-Path -LiteralPath $_) }
$env:PATH = (($runtimeRoots + @($env:PATH)) -join ";")

if ($usdRoot) {
    $env:PYTHONPATH = @((Get-PrismSubPath $usdRoot "lib\python"),
        (Get-PrismSubPath $usdRoot "lib"), $env:PYTHONPATH) -join ";"
}
if (-not $env:PXR_USD_WINDOWS_DLL_PATH) {
    $usdDllRoots = @((Get-PrismSubPath $usdRoot "bin"),
        (Get-PrismSubPath $usdRoot "lib"),
        (Get-PrismSubPath $env:PRISM_OPENSUBDIV_ROOT "bin"), $pythonRoot,
        (Get-PrismSubPath $pythonRoot "DLLs"), $env:PRISM_TBB_REDIST,
        $env:PRISM_IMAGE_DEPS_BIN, (Get-PrismSubPath $mtlxRoot "bin"),
        (Get-PrismSubPath $mtlxRoot "lib"), $env:PRISM_EMBREE_BUILD_RUNTIME,
        $env:PRISM_EMBREE_RUNTIME_DIR, $env:PRISM_OIDN_RUNTIME, (Get-PrismSubPath $mdlRoot "bin"),
        (Get-PrismSubPath $mdlRoot "nt-x86-64\lib"))
    $env:PXR_USD_WINDOWS_DLL_PATH = ($usdDllRoots | Where-Object {
        $_ -and (Test-Path -LiteralPath $_)
    }) -join ";"
}
if ($pythonRoot) {
    $site = Get-PrismSubPath $pythonRoot "Lib\site-packages"
    $qtPlugins = Get-PrismSubPath $site "PySide6\Qt\plugins"
    if (Test-Path -LiteralPath $qtPlugins) { $env:QT_PLUGIN_PATH = $qtPlugins }
    $env:PYTHONPATH = @((Get-PrismSubPath $site "PySide6"), $env:PYTHONPATH) -join ";"
}
# Python runs the sitecustomize.py found here when it starts.
$pythonSite = Join-Path $projectRoot "tools\python_site"
if (Test-Path -LiteralPath $pythonSite) { $env:PYTHONPATH = @($pythonSite, $env:PYTHONPATH) -join ";" }
$sourceUsdviewPlugins = Join-Path $projectRoot "tools\usdview_plugins"
$installedPluginRoot = Join-Path (Split-Path -Parent $projectRoot) "lib\usd\plugins\prism"
$pluginRoots = @()
if (Test-Path -LiteralPath (Join-Path $buildRoot "hydra\resources")) {
    $pluginRoots += Join-Path $buildRoot "hydra\resources"
}
$hasInstalledPlugin = Test-Path -LiteralPath (Join-Path $installedPluginRoot "resources\plugInfo.json")
if (Test-Path -LiteralPath $sourceUsdviewPlugins) {
    $env:PYTHONPATH = @($sourceUsdviewPlugins, $env:PYTHONPATH) -join ";"
    # usdview discovers the extension through its plugInfo.json, not PYTHONPATH.
    if (-not $hasInstalledPlugin) {
        $pluginRoots += Join-Path $sourceUsdviewPlugins "prismUsdview"
    }
}
if ($hasInstalledPlugin) {
    $pluginRoots += Join-Path $installedPluginRoot "resources"
    $pluginRoots += Join-Path $installedPluginRoot "usdview_plugins\prismUsdview"
    $env:PYTHONPATH = @((Join-Path $installedPluginRoot "usdview_plugins"), $env:PYTHONPATH) -join ";"
    $runtimeRoots += Join-Path $installedPluginRoot "plugin"
    $env:PATH = (($runtimeRoots + @($env:PATH)) -join ";")
}
# OpenUSD's MaterialX plugin (usdMtlx): the same standard libraries as the renderer.
if ($env:PRISM_MATERIALX_LIBRARY_PATH -and -not $env:PXR_MTLX_STDLIB_SEARCH_PATHS) {
    $env:PXR_MTLX_STDLIB_SEARCH_PATHS = $env:PRISM_MATERIALX_LIBRARY_PATH
}
if ($env:PRISM_MATERIALX_LIBRARY_PATH) {
    $env:PRISM_MATERIALX_MDL = if ($env:PRISM_MATERIALX_MDL) {
        $env:PRISM_MATERIALX_MDL
    } else { Join-Path $env:PRISM_MATERIALX_LIBRARY_PATH "mdl" }
}
if ($mdlRoot) {
    $env:MDL_SDK_ROOT = $mdlRoot
    if ($env:PRISM_MATERIALX_MDL) { $env:PRISM_MATERIALX_MDL_LIBRARIES = $env:PRISM_MATERIALX_MDL }
}
if (-not $env:PYOPENGL_USE_ACCELERATE) { $env:PYOPENGL_USE_ACCELERATE = "0" }
# PrismRT's default config, made explicit so that usdview's OpenColorIO colour
# correction (Hdx) shows the colour AOV through the same config. usdview then
# starts on the Un-tone-mapped view: Hdx cannot apply the studio config's
# default ACES 2.0 views (they need LUT textures it does not create) and shows a
# black viewport. PRISM_USDVIEW_OCIO_VIEW=default keeps the config's view.
if (-not $env:OCIO) {
    $env:OCIO = "ocio://studio-config-latest"
    if (-not $env:PRISM_USDVIEW_OCIO_VIEW) { $env:PRISM_USDVIEW_OCIO_VIEW = "Un-tone-mapped" }
}

# Optional pbrt-v4 and Mitsuba 3 scene plugins (tools/build_scene_plugins.ps1,
# docs/scene_plugins.md): each prefix named by PRISM_USD_PBRT_ROOT or
# PRISM_USD_MITSUBA_ROOT adds its plugin folders. Without them nothing changes.
foreach ($scenePrefix in @($env:PRISM_USD_PBRT_ROOT, $env:PRISM_USD_MITSUBA_ROOT)) {
    $sceneResources = if ($scenePrefix) { Get-ChildItem -LiteralPath (Join-Path $scenePrefix "plugin\usd") `
        -Directory -ErrorAction SilentlyContinue }
    foreach ($folder in $sceneResources) {
        $resources = Join-Path $folder.FullName "resources"
        if (Test-Path -LiteralPath (Join-Path $resources "plugInfo.json")) { $pluginRoots += $resources }
    }
}

if ($pluginRoots.Count -gt 0) {
    $pluginPaths = $pluginRoots
    if ($env:PXR_PLUGINPATH_NAME) { $pluginPaths += $env:PXR_PLUGINPATH_NAME.Split(";") }
    $env:PXR_PLUGINPATH_NAME = ($pluginPaths -join ";")
}
