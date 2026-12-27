<#
.SYNOPSIS
  Builds the relocatable PrismRT Windows package (a folder plus a zip).

.DESCRIPTION
  Installs PrismRT from an existing build, copies the runtime dependencies
  (OpenUSD with the pbrt-v4 and Mitsuba 3 scene plugins, and the glTF and OBJ
  plugins where tools/deps.json ships them, MaterialX libraries, oneTBB, Embree,
  Open Image Denoise, MDL SDK, the image libraries' DLLs, DXC, the MSVC runtime) and PrismRT Viewer
  (tools/build_viewer.py), bundles a private Python with PySide6, PyOpenGL and
  numpy (versions from tools/deps.json), writes the launcher .bat files and
  README, and zips the result.

  Dependency locations default from the PRISM_* variables used by
  prism_env.ps1, then from an ignored prism_local_env.ps1, then from the
  prism-runtime.json written into the build directory. For a build on the
  dependency bundle (tools/fetch_deps.py) they come from the bundle.
#>
param(
    [string] $BuildDir = "",
    [string] $Configuration = "RelWithDebInfo",
    [string] $OutputDir = "",
    [string] $UsdRoot = "",
    [string] $UsdviewScript = "",
    [string] $MaterialXRoot = "",
    [string] $OpenSubdivRoot = "",
    [string] $TbbRuntime = "",
    [string] $EmbreeRuntime = "",
    # Open Image Denoise's bin (the denoiser); required when the build has it.
    [string] $OidnRuntime = "",
    # OpenVDB's bin (volumes); required when the build has it.
    [string] $OpenVdbRuntime = "",
    # vk_oidn's install (the Vulkan denoiser, linked statically: its licenses ship; its
    # prefilter weights come with the install rules, in bin\vk_oidn).
    [string] $VkOidnRoot = "",
    [string] $MdlSdkRoot = "",
    [string] $ImageDepsBin = "",
    [string] $PythonRoot = "",
    [string] $DxcDir = "",
    [string] $VulkanLoader = "",
    # The pbrt-v4 and Mitsuba 3 scene plugins' install prefixes
    # (tools/build_scene_plugins.ps1 or .py); both are required.
    [string] $UsdPbrtRoot = "",
    [string] $UsdMitsubaRoot = "",
    # The glTF and OBJ plugins' prefix (tools/build_usd_fileformats.py), read where tools/deps.json
    # ships them; -SkipFileFormats then makes a test package without them.
    [string] $UsdFileformatsRoot = "",
    [switch] $SkipFileFormats,
    # PrismRT Viewer's prefix (tools/build_viewer.py); -SkipViewer makes a test package without it.
    [string] $ViewerRoot = "",
    [switch] $SkipViewer,
    # The commit the zip and VERSION.txt name (any revision git rev-parse
    # accepts); default HEAD. The package is always built from the working tree
    # and the existing build: pass the commit that build corresponds to, e.g.
    # the last commit that touched code when HEAD only changed docs.
    [string] $Commit = "HEAD",
    # The version in the zip's name and its top-level folder (prismrt-<version>): <version> for a
    # release build, else <version>-dev-g<sha> (tools/ci/package_version.py).
    # CI passes it, from the workflow's ref; by default it comes from the
    # commit's tags.
    [string] $PackageVersion = "",
    [switch] $SkipPip,
    [switch] $SkipZip
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$templates = Join-Path $PSScriptRoot "package"
Import-Module (Join-Path $PSScriptRoot "deps.psm1") -Force
$deps = Get-PrismDeps
$shipFileFormats = $deps.usd_fileformats.ship -and -not $SkipFileFormats
$PySideVersion = $deps.python.packages.PySide6
$PipPackages = Get-PrismPipRequirements -Only numpy, PyOpenGL, opencolorio
# DLL names follow the ABI: oneTBB's binary interface 12, Embree's major version.
$tbbDll = "tbb12.dll"
$embreeDll = "embree$($deps.embree.version.Split('.')[0]).dll"

# Machine-local defaults, then the build's runtime description.
$localEnv = if ($env:PRISM_LOCAL_ENV) { $env:PRISM_LOCAL_ENV } else { Join-Path $root "prism_local_env.ps1" }
if (Test-Path -LiteralPath $localEnv) { . $localEnv }
if (-not $BuildDir) { $BuildDir = Join-Path $root "build" }
$BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
$runtimeJson = Join-Path $BuildDir "prism-runtime.json"
$runtime = if (Test-Path -LiteralPath $runtimeJson) {
    Get-Content -LiteralPath $runtimeJson -Raw | ConvertFrom-Json
} else { [pscustomobject]@{} }

function Cache-Value([string] $name) {
    $match = Select-String -LiteralPath (Join-Path $BuildDir "CMakeCache.txt") -Pattern "^${name}:[A-Z]+=(.+)$" |
        Select-Object -First 1 -ExpandProperty Matches
    if ($match) { return $match.Groups[1].Value }
    return ""
}
# A build on the dependency bundle (PRISM_DEPS_PREFIX) takes its dependencies from the folders the
# bundle's description names; they replace this machine's PRISM_* settings.
$bundleManifest = "share\prism-rt-deps\manifest.json"
$bundle = Cache-Value "PRISM_DEPS_PREFIX"
if ($bundle) {
    $settings = & (Join-Path $bundle "python\python.exe") -I (Join-Path $PSScriptRoot "bundle_env.py") $bundle
    if ($LASTEXITCODE -or -not $settings) { throw "cannot read the description of the dependency bundle $bundle" }
    foreach ($setting in $settings) {
        $name, $value = $setting -split "=", 2
        Set-Item -LiteralPath "env:$name" -Value $value
    }
}

function Pick([string] $explicit, [string[]] $envNames, $fromJson) {
    if ($explicit) { return $explicit }
    foreach ($name in $envNames) {
        $value = [Environment]::GetEnvironmentVariable($name)
        if ($value) { return $value }
    }
    if ($fromJson) { return [string] $fromJson }
    return ""
}
$UsdRoot = Pick $UsdRoot @("PRISM_USD_ROOT", "PRISM_OPENUSD_ROOT") $runtime.usdRoot
$MaterialXRoot = Pick $MaterialXRoot @("PRISM_MATERIALX_ROOT") $runtime.materialXRoot
$OpenSubdivRoot = Pick $OpenSubdivRoot @("PRISM_OPENSUBDIV_ROOT") $runtime.openSubdivRoot
$TbbRuntime = Pick $TbbRuntime @("PRISM_TBB_REDIST") $runtime.tbbRuntime
$EmbreeRuntime = Pick $EmbreeRuntime @("PRISM_EMBREE_RUNTIME_DIR", "PRISM_EMBREE_BUILD_RUNTIME") `
    $(if ($runtime.embreeRuntime) { $runtime.embreeRuntime } else { $runtime.embreeBuildRuntime })
$MdlSdkRoot = Pick $MdlSdkRoot @("PRISM_MDL_SDK_ROOT") $runtime.mdlSdkRoot
$OidnRuntime = Pick $OidnRuntime @("PRISM_OIDN_RUNTIME") $runtime.oidnRuntime
# The build links OIDN when its runtime description names it.
$buildHasOidn = [bool] $runtime.oidnRuntime
$OpenVdbRuntime = Pick $OpenVdbRuntime @("PRISM_OPENVDB_RUNTIME") $runtime.openvdbRuntime
$buildHasOpenVdb = [bool] $runtime.openvdbRuntime
$VkOidnRoot = Pick $VkOidnRoot @("PRISM_VK_OIDN_ROOT") $runtime.vkOidnRoot
$buildHasVkOidn = [bool] $runtime.vkOidnRoot
$ImageDepsBin = Pick $ImageDepsBin @("PRISM_IMAGE_DEPS_BIN") $runtime.imageDepsRuntime
$PythonRoot = Pick $PythonRoot @("PRISM_PYTHON_ROOT") $runtime.pythonRoot
# The scene plugins: parameters, the environment, then the build's CMake cache.
$UsdPbrtRoot = Pick $UsdPbrtRoot @("PRISM_USD_PBRT_ROOT") (Cache-Value "PRISM_USD_PBRT_ROOT")
$UsdMitsubaRoot = Pick $UsdMitsubaRoot @("PRISM_USD_MITSUBA_ROOT") (Cache-Value "PRISM_USD_MITSUBA_ROOT")
$UsdFileformatsRoot = Pick $UsdFileformatsRoot @("PRISM_USD_FILEFORMATS_ROOT") (Cache-Value "PRISM_USD_FILEFORMATS_ROOT")
$ViewerRoot = Pick $ViewerRoot @("PRISM_VIEWER_ROOT") ""
$viewerPrograms = @("prismrt-viewer.exe", "hydra_viewport_host.exe")
$scenePlugins = @(@("usdPbrt", $UsdPbrtRoot), @("usdMitsuba", $UsdMitsubaRoot))
$fileFormats = @(@("usdGltf", $UsdFileformatsRoot), @("usdObj", $UsdFileformatsRoot))
if (-not $shipFileFormats) { $fileFormats = @() }
$UsdviewScript = Pick $UsdviewScript @("PRISM_USDVIEW") ""
if (-not $UsdviewScript -and $env:PRISM_USD_SOURCE_ROOT) {
    $UsdviewScript = Join-Path $env:PRISM_USD_SOURCE_ROOT "pxr\usdImaging\bin\usdview\usdview.py"
}
if (-not $UsdviewScript -or -not (Test-Path -LiteralPath $UsdviewScript)) {
    $candidate = Join-Path $UsdRoot "lib\python\usdview.py"
    if (Test-Path -LiteralPath $candidate) { $UsdviewScript = $candidate }
}
if (-not $DxcDir) {
    # The build's DXC, which wrote its shader pack.
    $dxc = Pick "" @("PRISM_DXC") (Cache-Value "PRISM_DXC_EXECUTABLE")
    $DxcDir = if ($dxc) { Split-Path -Parent $dxc }
              elseif ($env:VULKAN_SDK) { Join-Path $env:VULKAN_SDK "Bin" } else { "" }
}
if (-not $OutputDir) { $OutputDir = Join-Path $root "local\package" }
New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
$OutputDir = (Resolve-Path -LiteralPath $OutputDir).Path

function Require-Path([string] $label, [string] $path) {
    if (-not $path -or -not (Test-Path -LiteralPath $path)) {
        throw "$label not found: '$path'. Pass it as a parameter or set the matching PRISM_* variable."
    }
}
Require-Path "OpenUSD install (-UsdRoot)" (Join-Path $UsdRoot "lib")
Require-Path "usdview.py (-UsdviewScript)" $UsdviewScript
Require-Path "MaterialX libraries (-MaterialXRoot)" (Join-Path $MaterialXRoot "libraries")
Require-Path "oneTBB runtime (-TbbRuntime)" (Join-Path $TbbRuntime $tbbDll)
Require-Path "Embree runtime (-EmbreeRuntime)" (Join-Path $EmbreeRuntime $embreeDll)
if ($buildHasOidn) { Require-Path "Open Image Denoise runtime (-OidnRuntime)" (Join-Path $OidnRuntime "OpenImageDenoise.dll") }
if ($buildHasOpenVdb) { Require-Path "OpenVDB runtime (-OpenVdbRuntime)" (Join-Path $OpenVdbRuntime "openvdb.dll") }
Require-Path "image libraries runtime (-ImageDepsBin)" $ImageDepsBin
Require-Path "Python (-PythonRoot)" (Join-Path $PythonRoot "python.exe")
Require-Path "DXC (-DxcDir)" (Join-Path $DxcDir "dxc.exe")
Require-Path "usd-pbrt (-UsdPbrtRoot, tools/build_scene_plugins.ps1)" (Join-Path $UsdPbrtRoot "plugin\usd\usdPbrt.dll")
Require-Path "usd-mitsuba (-UsdMitsubaRoot, tools/build_scene_plugins.ps1)" (Join-Path $UsdMitsubaRoot "plugin\usd\usdMitsuba.dll")
if ($shipFileFormats) {
    Require-Path "the glTF and OBJ plugins (-UsdFileformatsRoot, tools/build_usd_fileformats.py; -SkipFileFormats: without them)" $UsdFileformatsRoot
    foreach ($file in @("plugin\usd\usdGltf.dll", "plugin\usd\usdObj.dll", "bin\fileformatUtils.dll")) {
        Require-Path "the glTF and OBJ plugins' $file" (Join-Path $UsdFileformatsRoot $file)
    }
}
if (-not $SkipViewer) {
    Require-Path "PrismRT Viewer (-ViewerRoot, tools/build_viewer.py; -SkipViewer: without it)" $ViewerRoot
    foreach ($program in $viewerPrograms) { Require-Path "PrismRT Viewer's $program" (Join-Path $ViewerRoot "bin\$program") }
}
$embedPaths = Select-String -LiteralPath (Join-Path $BuildDir "CMakeCache.txt") -Pattern "^PRISM_EMBED_BUILD_PATHS:[A-Z]+=(.+)$" |
    Select-Object -First 1 -ExpandProperty Matches
if ($embedPaths -and $embedPaths.Groups[1].Value -notin @("OFF", "FALSE", "NO", "0")) {
    throw "The build embeds its configured DXC path: configure with -DPRISM_EMBED_BUILD_PATHS=OFF for a package"
}

# The MDL SDK DLLs live in bin\ (release zip) or nt-x86-64\lib.
$mdlBin = @("bin", "nt-x86-64\lib") | ForEach-Object { Join-Path $MdlSdkRoot $_ } |
    Where-Object { Test-Path -LiteralPath (Join-Path $_ "libmdl_sdk.dll") } | Select-Object -First 1
if (-not $mdlBin) { throw "libmdl_sdk.dll not found under MDL SDK root '$MdlSdkRoot'." }

# Seven characters, as the build information has (cmake/PrismBuildInfoGenerate.cmake): git's
# default length grows with the clone's objects, so a shallow clone would name it differently.
$sha = (& git -C $root rev-parse --short=7 "$Commit^{commit}").Trim()
if ($LASTEXITCODE -or -not $sha) { throw "git rev-parse failed for -Commit $Commit" }
# The label names the zip and its top-level folder: the version for a release build, else
# <version>-dev-g<sha>, as tools/ci/package_version.py gives it. VERSION.txt names the version only.
$cmake = (& git -C $root show "$($Commit):CMakeLists.txt") -join "`n"
if ($cmake -notmatch '(?im)^\s*project\s*\(\s*PrismRT\s+VERSION\s+(\d+\.\d+\.\d+)') { throw "CMakeLists.txt names no project VERSION" }
$version = $Matches[1]
if ($cmake -match '(?m)^set\(PRISM_VERSION_SUFFIX\s+"([^"]*)"\)') { $version += $Matches[1] }
$devLabel = "$version-dev-g$sha"
if ($PackageVersion) {
    if ($PackageVersion -cne $version -and $PackageVersion -cne $devLabel) {
        throw "-PackageVersion $PackageVersion is neither $version nor $devLabel"
    }
    $label = $PackageVersion
} else {
    $tags = @(& git -C $root tag --points-at "$Commit^{commit}")
    $label = if ($tags -contains "v$version") { $version } else { $devLabel }
}
# The folder is prismrt-<label> on every platform: short, for Windows' path limit.
$topFolder = "prismrt-$label"
$pkg = Join-Path $OutputDir $topFolder
$zip = Join-Path $OutputDir "prismrt-$label-windows-x86_64.zip"
Write-Host "Packaging PrismRT $sha into $pkg"
if (Test-Path -LiteralPath $pkg) { Remove-Item -LiteralPath $pkg -Recurse -Force }
if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
New-Item -ItemType Directory -Path $pkg | Out-Null

# robocopy exits 0-7 on success.
function Copy-Tree([string] $src, [string] $dst, [string[]] $excludeFiles = @(), [string[]] $excludeDirs = @()) {
    New-Item -ItemType Directory -Path $dst -Force | Out-Null
    $robo = @($src, $dst, "/E", "/NFL", "/NDL", "/NJH", "/NJS", "/NP", "/R:1", "/W:1")
    if ($excludeFiles.Count) { $robo += "/XF"; $robo += $excludeFiles }
    if ($excludeDirs.Count) { $robo += "/XD"; $robo += $excludeDirs }
    & robocopy @robo | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy failed ($LASTEXITCODE): $src -> $dst" }
    $global:LASTEXITCODE = 0
}
function Copy-Dlls([string] $srcDir, [string] $dst, [string[]] $patterns = @("*.dll")) {
    New-Item -ItemType Directory -Path $dst -Force | Out-Null
    foreach ($pattern in $patterns) {
        Get-ChildItem -LiteralPath $srcDir -Filter $pattern -File | ForEach-Object {
            Copy-Item -LiteralPath $_.FullName -Destination $dst -Force
        }
    }
}
function Copy-IfExists([string] $src, [string] $dstDir, [string] $newName = "") {
    if ($src -and (Test-Path -LiteralPath $src -PathType Leaf)) {
        New-Item -ItemType Directory -Path $dstDir -Force | Out-Null
        $name = if ($newName) { $newName } else { Split-Path -Leaf $src }
        Copy-Item -LiteralPath $src -Destination (Join-Path $dstDir $name) -Force
    }
}
# Copies the one DLL each pattern names (the versions in the names change).
function Copy-NamedDlls([string] $srcDir, [string] $dst, [string[]] $patterns) {
    foreach ($pattern in $patterns) {
        $found = @(Get-ChildItem -LiteralPath $srcDir -Filter $pattern -File)
        if ($found.Count -ne 1) { throw "Expected one $pattern in ${srcDir}, found: $($found.Name -join ', ')" }
        Copy-Item -LiteralPath $found[0].FullName -Destination $dst -Force
    }
}
# Where a prefix may hold a component's licence file: in share\licenses\<name>, then where the
# component's own install puts it ($folders, by default the top level). A bundle has only the first:
# its other folders hold files of several components.
function Installed-License([string] $prefix, [string] $name, [string[]] $files, [string[]] $folders = @("")) {
    if (-not $prefix) { return }
    $own = Join-Path $prefix "share\licenses\$name"
    foreach ($file in $files) { Join-Path $own $file }
    if (Test-Path -LiteralPath (Join-Path $prefix $bundleManifest)) { return }
    foreach ($folder in $folders) { foreach ($file in $files) { Join-Path (Join-Path $prefix $folder) $file } }
}
# A component's licence: the first candidate that exists, copied as $newName.
# A package must not ship a component without its licence, so none found is an
# error (unless it is a file only some installs have, -Optional); nor may two
# components take the same file, since one of them would ship the other's text.
$licenseOwners = @{}
function Copy-License([string] $component, [string[]] $candidates, [string] $dstDir, [string] $newName, [switch] $Optional) {
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path -LiteralPath $candidate -PathType Leaf)) {
            $source = (Get-Item -LiteralPath $candidate).FullName
            if ($licenseOwners.ContainsKey($source) -and $licenseOwners[$source] -ne $component) {
                throw "$source, taken as the licence of $component, is that of $($licenseOwners[$source])"
            }
            $licenseOwners[$source] = $component
            Copy-IfExists $candidate $dstDir $newName
            return
        }
    }
    if (-not $Optional) { throw "Licence of $component not found; looked for: $($candidates -join ', ')" }
}

# 1. PrismRT itself, through the project's install rules.
$stage = Join-Path $OutputDir "_install_stage"
if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
& cmake --install $BuildDir --config $Configuration --prefix $stage | Out-Null
if ($LASTEXITCODE) { throw "cmake --install failed: $LASTEXITCODE" }
New-Item -ItemType Directory -Path (Join-Path $pkg "bin") | Out-Null
Copy-Item -LiteralPath (Join-Path $stage "bin\PrismRT.exe") -Destination (Join-Path $pkg "bin")
# The shared core and USD module, used by PrismRT.exe and hdPrism.dll alike.
foreach ($dll in @("prism.dll", "prism_usd.dll")) {
    Copy-Item -LiteralPath (Join-Path $stage "bin\$dll") -Destination (Join-Path $pkg "bin")
}
# vk_oidn's prefilter weights, read by the Vulkan denoiser from vk_oidn\ beside prism.dll.
if (Test-Path -LiteralPath (Join-Path $stage "bin\vk_oidn")) {
    Copy-Tree (Join-Path $stage "bin\vk_oidn") (Join-Path $pkg "bin\vk_oidn")
}
# The compiled Vulkan shaders, when the build has them (PRISM_SHADER_PACK).
Copy-IfExists (Join-Path $stage "bin\prism_shaders.pack") (Join-Path $pkg "bin")
Copy-Tree (Join-Path $stage "bin\assets") (Join-Path $pkg "bin\assets")
# The material preview's stage, beside prism_usd.dll (docs/material_preview.md).
Copy-Tree (Join-Path $stage "bin\resources") (Join-Path $pkg "bin\resources")
Copy-Tree (Join-Path $stage "lib\usd\plugins") (Join-Path $pkg "lib\usd\plugins") @("*.pdb", "*.lib", "*.exp")
Remove-Item -LiteralPath $stage -Recurse -Force
# The C++ SDK (docs/sdk.md): the public headers, the import libraries of prism.dll and prism_usd.dll and
# their CMake package (find_package(Prism CONFIG)), which name the DLLs in bin.
& cmake --install $BuildDir --config $Configuration --component prism_sdk --prefix $pkg | Out-Null
if ($LASTEXITCODE) { throw "cmake --install of the SDK failed: $LASTEXITCODE" }
foreach ($sdkFile in @("include\prism\renderer.h", "lib\prism.lib", "lib\prism_usd.lib", "lib\cmake\Prism\PrismConfig.cmake", "lib\cmake\Prism\PrismTargets.cmake")) {
    if (-not (Test-Path -LiteralPath (Join-Path $pkg $sdkFile))) { throw "The SDK install has no $sdkFile" }
}

# 2. Runtime dependencies. Every plain DLL goes beside PrismRT.exe (bin), which
#    is also on PATH for hdPrism.dll.
$binDir = Join-Path $pkg "bin"
Copy-Dlls $TbbRuntime $binDir @($tbbDll, "tbbmalloc.dll")
Copy-Dlls $EmbreeRuntime $binDir @($embreeDll)
# The denoiser: OIDN's API, core (with the network weights) and CPU device
# DLLs. Built against the oneTBB above (tools/ci/build_oidn.ps1), so they use
# the package's tbb12.dll; a tbb DLL beside them would be a second oneTBB (the
# bundle's one oneTBB is beside them).
if ($buildHasOidn) {
    if (-not $bundle -and (Get-ChildItem -LiteralPath $OidnRuntime -Filter "tbb*.dll" -File)) {
        throw "$OidnRuntime contains a tbb DLL: use OIDN built against PrismRT's oneTBB (tools/ci/build_oidn.ps1)"
    }
    Copy-Dlls $OidnRuntime $binDir @("OpenImageDenoise*.dll")
    foreach ($dll in @("OpenImageDenoise.dll", "OpenImageDenoise_core.dll", "OpenImageDenoise_device_cpu.dll")) {
        if (-not (Test-Path -LiteralPath (Join-Path $binDir $dll))) { throw "$dll missing from $OidnRuntime" }
    }
} else {
    Write-Host "The build has no denoiser (PRISM_ENABLE_OIDN off): no OIDN DLLs"
}
if ($buildHasOpenVdb) { Copy-Dlls $OpenVdbRuntime $binDir @("openvdb.dll") }
# OpenImageIO, OpenColorIO, libktx and the libraries they load.
$imageDlls = @("OpenImageIO.dll", "OpenImageIO_Util.dll", "OpenColorIO_*.dll", "ktx.dll", "Imath-*.dll", "Iex-*.dll",
    "IlmThread-*.dll", "OpenEXR-*.dll", "OpenEXRCore-*.dll", "OpenEXRUtil-*.dll", "openjph.*.dll", "deflate.dll", "fmt.dll",
    "jpeg62.dll", "libexpat.dll", "libpng16.dll", "libsharpyuv.dll", "libwebp.dll", "libwebpdecoder.dll",
    "libwebpdemux.dll", "libwebpmux.dll", "tiff.dll", "yaml-cpp.dll", "z.dll", "zstd.dll")
Copy-NamedDlls $ImageDepsBin $binDir $imageDlls
# Colour management links OpenColorIO directly; its built-in configs are
# compiled into the DLL, so no config files ship.
$ocioVersion = Get-PrismImageDepVersion opencolorio
$ocioDll = "OpenColorIO_" + (($ocioVersion -split "\.")[0..1] -join "_") + ".dll"
if (-not (Test-Path -LiteralPath (Join-Path $binDir $ocioDll))) { throw "$ocioDll missing from $ImageDepsBin" }
if ($OpenSubdivRoot -and (Test-Path -LiteralPath (Join-Path $OpenSubdivRoot "bin"))) {
    Copy-Dlls (Join-Path $OpenSubdivRoot "bin") $binDir @("osd*.dll")
}
if ($MaterialXRoot -and (Test-Path -LiteralPath (Join-Path $MaterialXRoot "bin"))) {
    Copy-Dlls (Join-Path $MaterialXRoot "bin") $binDir @("MaterialX*.dll")
}

# MSVC runtime: Visual Studio's redistributable folder, else System32.
$crtDir = $null
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (Test-Path -LiteralPath $vswhere) {
    $vsPath = (& $vswhere -latest -products * -property installationPath).Trim()
    if ($vsPath) {
        $crtDir = Get-ChildItem (Join-Path $vsPath "VC\Redist\MSVC\*\x64\Microsoft.VC14*.CRT") -Directory -ErrorAction SilentlyContinue |
            Sort-Object FullName | Select-Object -Last 1 -ExpandProperty FullName
    }
}
if (-not $crtDir) { $crtDir = Join-Path $env:SystemRoot "System32" }
Copy-Dlls $crtDir $binDir @("vcruntime140.dll", "vcruntime140_1.dll", "msvcp140*.dll", "concrt140.dll", "vcomp140.dll")
Write-Host "MSVC runtime from $crtDir"

# OpenUSD: DLLs, Python modules, plugin resources. No .lib/.pdb/headers/tools, and
# nothing else of a lib folder it shares with other components.
$usdOut = Join-Path $pkg "usd"
Copy-Dlls (Join-Path $UsdRoot "lib") (Join-Path $usdOut "lib") @("usd_*.dll")
foreach ($folder in @("usd", "python")) {
    Copy-Tree (Join-Path $UsdRoot "lib\$folder") (Join-Path $usdOut "lib\$folder") `
        @("*.lib", "*.pdb", "*.exp", "*.h", "*.cmake") @("__pycache__", "cmake")
}
if (Test-Path -LiteralPath (Join-Path $UsdRoot "plugin")) {
    Copy-Tree (Join-Path $UsdRoot "plugin") (Join-Path $usdOut "plugin") @("*.lib", "*.pdb", "*.exp")
}
# The pbrt-v4 and Mitsuba 3 scene plugins and the glTF and OBJ plugins, beside USD's own plug-ins:
# USD's plugin\usd\plugInfo.json includes */resources/, so no PXR_PLUGINPATH_NAME.
foreach ($plugin in $scenePlugins + $fileFormats) {
    $pluginDir = Join-Path $plugin[1] "plugin\usd"
    Copy-Item -LiteralPath (Join-Path $pluginDir "$($plugin[0]).dll") -Destination (Join-Path $usdOut "plugin\usd") -Force
    Copy-Tree (Join-Path $pluginDir $plugin[0]) (Join-Path $usdOut "plugin\usd\$($plugin[0])")
}
# The library that usdGltf.dll and usdObj.dll link.
if ($shipFileFormats) { Copy-Item -LiteralPath (Join-Path $UsdFileformatsRoot "bin\fileformatUtils.dll") -Destination $binDir }
Copy-IfExists $UsdviewScript $pkg "usdview.py"
# PrismRT Viewer and its Hydra host: the viewer finds the package and the host from its own folder.
if (-not $SkipViewer) {
    foreach ($program in $viewerPrograms) { Copy-Item -LiteralPath (Join-Path $ViewerRoot "bin\$program") -Destination $binDir }
}

# MaterialX standard libraries (incl. libraries\mdl).
Copy-Tree (Join-Path $MaterialXRoot "libraries") (Join-Path $pkg "materialx\libraries") @("*.pdb")

# MDL SDK runtime: library + plugins, loaded from MDL_SDK_ROOT\bin.
$mdlOut = Join-Path $pkg "mdl\bin"
# Only the SDK itself and the image plug-in the renderer loads (the wheel's list,
# tools/build_wheel.py); libmdl_core.dll and the other plug-ins are never loaded.
$mdlLibraries = @("libmdl_sdk.dll", "nv_openimageio.dll")
foreach ($dll in $mdlLibraries) {
    if (-not (Test-Path -LiteralPath (Join-Path $mdlBin $dll))) { throw "$dll missing from $mdlBin" }
}
Copy-Dlls $mdlBin $mdlOut $mdlLibraries

# DXC compiles the GPU kernel at run time.
$dxcOut = Join-Path $pkg "dxc"
foreach ($f in @("dxc.exe", "dxcompiler.dll", "dxil.dll")) { Copy-IfExists (Join-Path $DxcDir $f) $dxcOut }
# PrismRT.exe imports the Vulkan loader, which machines without a GPU driver
# lack. The SDK does not ship it; use the LunarG runtime, else the system copy.
$loader = @($VulkanLoader, $env:PRISM_VULKAN_LOADER, (Join-Path $env:SystemRoot "System32\vulkan-1.dll")) |
    Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
if (-not $loader) { throw "vulkan-1.dll not found. Pass -VulkanLoader." }
Copy-IfExists $loader $binDir
Write-Host "Vulkan loader from $loader"

# 3. Private Python.
$pyOut = Join-Path $pkg "python"
New-Item -ItemType Directory -Path $pyOut | Out-Null
foreach ($f in @("python.exe", "pythonw.exe", "python3.dll", "LICENSE.txt")) { Copy-IfExists (Join-Path $PythonRoot $f) $pyOut }
Get-ChildItem -LiteralPath $PythonRoot -Filter "python3*.dll" -File | Copy-Item -Destination $pyOut -Force
Get-ChildItem -LiteralPath $PythonRoot -Filter "vcruntime140*.dll" -File | Copy-Item -Destination $pyOut -Force
Copy-Tree (Join-Path $PythonRoot "DLLs") (Join-Path $pyOut "DLLs") @("*.pdb", "*.lib", "_tkinter.pyd", "tcl*.dll", "tk*.dll", "_test*.pyd", "_ctypes_test.pyd") @()
Copy-Tree (Join-Path $PythonRoot "Lib") (Join-Path $pyOut "Lib") @("*.pdb") `
    @("site-packages", "__pycache__", "test", "tests", "idlelib", "tkinter", "turtledemo", "lib2to3", "ensurepip")
New-Item -ItemType Directory -Path (Join-Path $pyOut "Lib\site-packages") -Force | Out-Null
if (-not $SkipPip) {
    $site = Join-Path $pyOut "Lib\site-packages"
    $pythonExe = Join-Path $PythonRoot "python.exe"
    $savedPreference = $ErrorActionPreference; $ErrorActionPreference = "Continue"
    & $pythonExe -m pip install --target $site --no-warn-script-location --disable-pip-version-check `
        --only-binary=:all: --no-deps "PySide6-Essentials==$PySideVersion" "shiboken6==$PySideVersion" @PipPackages
    $pipExit = $LASTEXITCODE; $ErrorActionPreference = $savedPreference
    if ($pipExit) { throw "pip install failed: $pipExit" }
    # Qt developer files and tools are not needed to run usdview.
    foreach ($dir in @("include", "typesystems", "glue", "scripts", "translations", "examples")) {
        $p = Join-Path $site "PySide6\$dir"
        if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Recurse -Force }
    }
    # Of PySide6, only what usdview loads: the modules it imports, the Qt
    # libraries they and the platform, style, icon-engine and image-format
    # plug-ins link. QML, Qt Quick, the Qt tools, the other modules, the
    # software OpenGL, the metatype files and the MSVC runtime copies (bin has
    # the runtime) stay out.
    $pysideDir = Join-Path $site "PySide6"
    $keepModules = @("QtCore", "QtGui", "QtWidgets", "QtOpenGL", "QtOpenGLWidgets")
    $keepQtLibraries = @("Qt6Core", "Qt6Gui", "Qt6Widgets", "Qt6OpenGL", "Qt6OpenGLWidgets", "Qt6Svg")
    $keepPlugins = @{ platforms = @("qwindows.dll", "qoffscreen.dll"); styles = $null; iconengines = $null; imageformats = $null }
    Get-ChildItem -LiteralPath $pysideDir -File | Where-Object {
        ($_.Extension -eq ".pyd" -and $keepModules -notcontains $_.BaseName) -or
        ($_.Name -like "Qt6*.dll" -and $keepQtLibraries -notcontains $_.BaseName) -or
        $_.Name -eq "opengl32sw.dll" -or $_.Name -eq "pyside6qml.abi3.dll"
    } | Remove-Item -Force
    foreach ($dir in @("qml", "resources", "metatypes")) {
        $p = Join-Path $pysideDir $dir
        if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Recurse -Force }
    }
    Get-ChildItem -LiteralPath (Join-Path $pysideDir "plugins") -Directory | ForEach-Object {
        if (-not $keepPlugins.ContainsKey($_.Name)) { Remove-Item -LiteralPath $_.FullName -Recurse -Force; return }
        $names = $keepPlugins[$_.Name]
        if ($names) { Get-ChildItem -LiteralPath $_.FullName -File | Where-Object { $names -notcontains $_.Name } | Remove-Item -Force }
    }
    # The PDF image-format plug-in links Qt6Pdf (Qt WebEngine's), which
    # PySide6 Essentials does not install: it could never load.
    $qpdf = Join-Path $pysideDir "plugins\imageformats\qpdf.dll"
    if (Test-Path -LiteralPath $qpdf) { Remove-Item -LiteralPath $qpdf -Force }
    foreach ($module in $keepModules) {
        if (-not (Test-Path -LiteralPath (Join-Path $pysideDir "$module.pyd"))) { throw "PySide6 $module.pyd missing" }
    }
    # Duplicate MSVC runtime DLLs: bin\ carries the package's, python\ the interpreter's.
    foreach ($dir in @("PySide6", "shiboken6")) {
        Get-ChildItem -LiteralPath (Join-Path $site $dir) -File |
            Where-Object { $_.Name -match '^(vcruntime140.*|msvcp140.*|concrt140|vcamp140|vccorlib140|vcomp140)\.dll$' } |
            Remove-Item -Force
    }
    Get-ChildItem (Join-Path $site "PySide6") -Include "*.exe", "*.lib", "*.pyi" -File -Recurse -ErrorAction SilentlyContinue |
        Remove-Item -Force
    Get-ChildItem $site -Directory -Filter "bin" -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force
    # PyOpenColorIO's wheel carries its own OpenColorIO_2_6.dll and command line
    # tools in PyOpenColorIO\bin. Drop them: the module imports the DLL by name,
    # and usdview has already loaded the package's one in bin (Hdx) by then.
    $ocioBin = Join-Path $site "PyOpenColorIO\bin"
    if (Test-Path -LiteralPath $ocioBin) { Remove-Item -LiteralPath $ocioBin -Recurse -Force }
    # The shiboken generator and its headers are build-time only.
    foreach ($dir in @("shiboken6_generator", "shiboken6\include")) {
        $p = Join-Path $site $dir
        if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Recurse -Force }
    }
}

# 3b. PrismRT's own Python module (prismrt, docs/python.md), built by the project
#     for the private Python's version, in the private Python's site-packages.
#     The extensions link the package's prism.dll and prism_usd.dll in bin (no
#     second copy); a packaged _build_config.py (as the wheel's) names the
#     package's own directories, relative to the module.
$pyModules = Join-Path $BuildDir "python\prismrt"
$pyTag = "cp" + ($deps.python.version -replace "\.", "")
$extensions = @(Get-ChildItem -LiteralPath $pyModules -Filter "_prism*.pyd" -File -ErrorAction SilentlyContinue)
if ($extensions.Count -ne 2 -or @($extensions | Where-Object { $_.Name -notmatch "^_prism\w*(\.$pyTag-win_amd64)?\.pyd$" }).Count) {
    throw "The build has no prismrt extension modules for Python $($deps.python.version) in $pyModules (found: $($extensions.Name -join ', ')). Configure the build with that Python (Python3_EXECUTABLE) and nanobind (nanobind_DIR)."
}
$privatePython = & (Join-Path $PythonRoot "python.exe") -c "import sys; print('%d.%d' % sys.version_info[:2])"
if ($privatePython -ne $deps.python.version) { throw "The private Python is $privatePython, tools/deps.json says $($deps.python.version)" }
# The launchers' Python: python.exe with a UTF-8 code page (tools/package/prism_python.cpp).
Copy-Item -LiteralPath (Join-Path $BuildDir "python\prism_python.exe") -Destination $pyOut
$moduleOut = Join-Path $pyOut "Lib\site-packages\prismrt"
New-Item -ItemType Directory -Path $moduleOut -Force | Out-Null
foreach ($pattern in @("*.py", "*.pyi", "py.typed", "*.pyd")) {
    Get-ChildItem -LiteralPath $pyModules -Filter $pattern -File | Where-Object { $_.Name -ne "_build_config.py" } |
        Copy-Item -Destination $moduleOut -Force
}
# Python runs sitecustomize.py when it starts, so before usdview or a script imports pxr.
Copy-Item -LiteralPath (Join-Path $moduleOut "_platform.py") -Destination (Join-Path $pyOut "Lib\site-packages\sitecustomize.py")
$buildConfig = Get-Content -LiteralPath (Join-Path $pyModules "_build_config.py") -Raw
function Config-Line([string] $name) {
    $m = [regex]::Match($buildConfig, "(?m)^$name = (.+)$")
    if (-not $m.Success) { throw "_build_config.py of the build has no $name" }
    return $m.Groups[1].Value.TrimEnd()
}
$toRoot = "../../../.."   # from python\Lib\site-packages\prismrt to the package
$packagedConfig = @"
"""The package's own configuration (written by tools/package_windows.ps1):
paths relative to this directory (prismrt/_dll.py)."""
PACKAGED = True
COMPANIONS = {}
DLL_DIRECTORIES = ["$toRoot/bin"]
ENVIRONMENT = {
    "PRISM_MATERIALX_LIBRARY_PATH": "$toRoot/materialx/libraries",
    "PXR_MTLX_STDLIB_SEARCH_PATHS": "$toRoot/materialx/libraries",
    "PRISM_MATERIALX_MDL": "$toRoot/materialx/libraries/mdl",
    "MDL_SDK_ROOT": "$toRoot/mdl",
    "PRISM_DXC_DEFAULT": "$toRoot/dxc/dxc.exe",
}
PRELOAD = ["$toRoot/mdl/bin/libmdl_sdk.dll", "$toRoot/mdl/bin/nv_openimageio.dll"]
USD_DLL_DIRECTORIES = ["$toRoot/usd/lib"]
USD_VERSION = $(Config-Line 'USD_VERSION')
USD_LIBRARY = "$toRoot/usd/lib/usd_usd.dll"
MSVC_RUNTIME_MINIMUM = $(Config-Line 'MSVC_RUNTIME_MINIMUM')
"@
[IO.File]::WriteAllText((Join-Path $moduleOut "_build_config.py"), ($packagedConfig -replace "`r?`n", "`n"), (New-Object Text.UTF8Encoding($false)))
if (-not (Test-Path -LiteralPath (Join-Path $usdOut "lib\usd_usd.dll"))) { throw "usd_usd.dll missing from the package's usd\lib" }

# OpenUSD's Hdx (usdview's OpenColorIO colour correction) links the same
# OpenColorIO as PrismRT and loads the DLL in bin: exactly one copy ships
# (the PyOpenColorIO wheel's own copy was removed above).
$ocioCopies = @(Get-ChildItem -LiteralPath $pkg -Recurse -Filter "OpenColorIO*.dll" -File)
if ($ocioCopies.Count -ne 1) {
    throw "Expected one OpenColorIO DLL in the package, found: $($ocioCopies.FullName -join ', ')"
}
# USD, Embree and OIDN share one oneTBB.
$tbbCopies = @(Get-ChildItem -LiteralPath $pkg -Recurse -Filter $tbbDll -File)
if ($tbbCopies.Count -ne 1) {
    throw "Expected one $tbbDll in the package, found: $($tbbCopies.FullName -join ', ')"
}

# 4. Launchers and README (CRLF so cmd.exe is happy whatever the checkout's EOLs).
$templateNames = @("usdview.bat", "prism_render.bat", "prism_python.bat", "list_devices.bat", "env_setup.bat", "README.txt")
if (-not $SkipViewer) { $templateNames += "prism_viewer.bat" }
foreach ($name in $templateNames) {
    $text = [IO.File]::ReadAllText((Join-Path $templates $name))
    $versions = @(
        "  OpenUSD $($deps.openusd.version), MaterialX $($deps.materialx.version), OpenSubdiv $($deps.opensubdiv.version)",
        ("  oneTBB $($deps.onetbb.version), Embree $($deps.embree.version), MDL SDK $($deps.mdl_sdk.version)" +
            $(if ($buildHasOidn) { ", Open Image Denoise $($deps.oidn.version)" } else { "" }) +
            $(if ($buildHasVkOidn) { ", vk_oidn $($deps.vk_oidn.version)" } else { "" }) +
            $(if ($buildHasOpenVdb) { ", OpenVDB $($deps.openvdb.version)" } else { "" })),
        "  OpenImageIO $(Get-PrismImageDepVersion openimageio), OpenColorIO $ocioVersion, Python $($deps.python.version), PySide6 $PySideVersion"
    ) -join "`n"
    $text = $text.Replace("@PRISM_DEPENDENCY_VERSIONS@", $versions) -replace "`r?`n", "`r`n"
    # The README's list items about the viewer.
    if ($SkipViewer) { $text = $text -replace "(?m)^  (- PrismRT Viewer|prism_viewer\.bat) .*\n(    .*\n)*", "" }
    [IO.File]::WriteAllText((Join-Path $pkg $name), $text, (New-Object Text.UTF8Encoding($false)))
}
"$sha`r`nversion $version`r`n" | Set-Content -LiteralPath (Join-Path $pkg "VERSION.txt") -NoNewline -Encoding ascii

# 5. Licences. Every component the package ships or links must have its
#    licence (Copy-License fails otherwise); supplementary files such as
#    third-party lists are copied where the projects ship them.
$lic = Join-Path $pkg "licenses"
$trackedLicenses = Join-Path $root "tools\licenses"
Copy-License "PrismRT" @((Join-Path $root "LICENSE")) $lic "PrismRT-LICENSE.txt"
Copy-License "PrismRT NOTICE" @((Join-Path $root "NOTICE")) $lic "PrismRT-NOTICE.txt"
Copy-License "the third-party notices" @((Join-Path $root "THIRD_PARTY_NOTICES.md")) $lic "THIRD_PARTY_NOTICES.md"
Copy-License "the Standard Shader Ball" @((Join-Path $root "resources\shaderball\LICENCE")) $lic "StandardShaderBall-LICENCE.txt"
$usdSource = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $UsdviewScript))))
foreach ($n in @("LICENSE.txt", "NOTICE.txt")) {
    $candidates = @(Installed-License $UsdRoot "openusd" $n)
    if (-not $bundle) { $candidates += Join-Path $usdSource $n }
    Copy-License "OpenUSD" $candidates $lic "OpenUSD-$n"
}
foreach ($plugin in $scenePlugins) {
    $pluginLicenses = Join-Path $plugin[1] "share\licenses\$($plugin[0])"
    Copy-License $plugin[0] @((Join-Path $pluginLicenses "LICENSE")) $lic "$($plugin[0])-LICENSE"
    Get-ChildItem -LiteralPath $pluginLicenses -File | Where-Object Name -ne "LICENSE" | ForEach-Object {
        Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $lic "$($plugin[0])-$($_.Name)") -Force
    }
}
if ($shipFileFormats) {
    foreach ($name in @("usd-fileformats", "usd-fileformats-fmt", "usd-fileformats-fastfloat",
            "usd-fileformats-nlohmann-json", "usd-fileformats-tinygltf")) {
        $files = @(Get-ChildItem -Path (Join-Path $UsdFileformatsRoot "share\licenses\$name\LICENSE*") -File)
        if (-not $files) { throw "Licence of $name not found in $UsdFileformatsRoot" }
        foreach ($file in $files) { Copy-Item -LiteralPath $file.FullName -Destination (Join-Path $lic "$name-$($file.Name)") }
    }
}
if (-not $SkipViewer) {
    $viewerLicenses = Join-Path $ViewerRoot "share\licenses\prism-viewer"
    foreach ($n in @("PrismRT-Viewer-LICENSE.txt", "PrismRT-Viewer-NOTICE.txt", "PrismRT-Viewer-third-party-notices.txt",
            "PrismRT-Viewer-Rust-COPYRIGHT-library.html", "PrismRT-Viewer-host-LICENSE.txt", "PrismRT-Viewer-host-NOTICE.txt")) {
        Copy-License "PrismRT Viewer ($n)" @((Join-Path $viewerLicenses $n)) $lic $n
    }
}
Copy-License "MaterialX" @(Installed-License $MaterialXRoot "materialx" "LICENSE") $lic "MaterialX-LICENSE.txt"
Copy-License "MaterialX" @(Installed-License $MaterialXRoot "materialx" "THIRD-PARTY.md") $lic "MaterialX-THIRD-PARTY.md" -Optional
# OpenSubdiv is linked statically; its install may not carry the licence.
Copy-License "OpenSubdiv" (@(Installed-License $OpenSubdivRoot "opensubdiv" "LICENSE.txt") +
    @(Join-Path $trackedLicenses "OpenSubdiv-LICENSE.txt")) $lic "OpenSubdiv-LICENSE.txt"
Copy-License "the MDL SDK" @(Installed-License $MdlSdkRoot "mdl-sdk" @("LICENSE.md", "LICENSE.txt", "LICENSE")) $lic "MDL-SDK-LICENSE.md"
# The bundle keeps the name these notices have in the SDK's sources.
Copy-License "the MDL SDK" @(Installed-License $MdlSdkRoot "mdl-sdk" @("LICENSE_THIRDPARTY.md", "LICENSE_THIRD_PARTY.md")) $lic "MDL-SDK-LICENSE_THIRDPARTY.md"
Copy-License "the MDL SDK" @(Installed-License $MdlSdkRoot "mdl-sdk" "LICENSE_IMAGES.md") $lic "MDL-SDK-LICENSE_IMAGES.md" -Optional
$embreeRoot = Split-Path -Parent $EmbreeRuntime
Copy-License "Embree" @(Installed-License $embreeRoot "embree" "LICENSE.txt" @("", "doc")) $lic "Embree-LICENSE.txt"
Copy-License "Embree" @(Installed-License $embreeRoot "embree" "third-party-programs.txt" @("", "doc")) `
    $lic "Embree-third-party-programs.txt" -Optional
if ($buildHasOidn) {
    $oidnRoot = Split-Path -Parent $OidnRuntime
    $oidnDoc = "share\doc\OpenImageDenoise"
    Copy-License "Open Image Denoise" @(Installed-License $oidnRoot "oidn" "LICENSE.txt" $oidnDoc) $lic "OpenImageDenoise-LICENSE.txt"
    foreach ($n in @("third-party-programs.txt", "third-party-programs-oneTBB.txt")) {
        Copy-License "Open Image Denoise" @(Installed-License $oidnRoot "oidn" $n $oidnDoc) $lic "OpenImageDenoise-$n" -Optional
    }
}
# vk_oidn (Apache-2.0, derived from OIDN) and the OIDN weights packed for its prefilters.
if ($buildHasVkOidn) {
    Copy-License "vk_oidn" @((Join-Path $VkOidnRoot "LICENSE")) $lic "vk_oidn-LICENSE.txt"
    Copy-License "vk_oidn NOTICE" @((Join-Path $VkOidnRoot "NOTICE")) $lic "vk_oidn-NOTICE.txt"
    Copy-IfExists (Join-Path $VkOidnRoot "prefilter\LICENSE-oidn-weights.txt") $lic "oidn-weights-LICENSE.txt"
}
# OpenVDB's licence and those of the code it carries (Blosc, FastLZ, LZ4, Imath's half).
if ($buildHasOpenVdb) {
    $openVdbRoot = Split-Path -Parent $OpenVdbRuntime
    $openVdbDoc = "share\doc\OpenVDB"
    Copy-License "OpenVDB" @(Installed-License $openVdbRoot "openvdb" "LICENSE" $openVdbDoc) $lic "OpenVDB-LICENSE.txt"
    Copy-License "the code OpenVDB carries" @(Installed-License $openVdbRoot "openvdb" "THIRD-PARTY.md" $openVdbDoc) `
        $lic "OpenVDB-THIRD-PARTY.md"
}
# A oneTBB of its own has its DLLs in <root>\redist\intel64\vc14.
$tbbRoot = $TbbRuntime
if ($bundle) { $tbbRoot = Split-Path -Parent $TbbRuntime }
else { for ($i = 0; $i -lt 3; $i++) { $tbbRoot = Split-Path -Parent $tbbRoot } }
Copy-License "oneTBB" @(Installed-License $tbbRoot "onetbb" "LICENSE.txt" @("", "licensing", "share\doc\TBB")) $lic "oneTBB-LICENSE.txt"
Copy-License "oneTBB" @(Installed-License $tbbRoot "onetbb" "third-party-programs.txt") $lic "oneTBB-third-party-programs.txt" -Optional
Copy-License "Python" @((Join-Path $PythonRoot "LICENSE.txt")) $lic "Python-LICENSE.txt"
# What the private Python holds (OpenSSL, libffi, SQLite and others): the texts the stack's pins list, from
# the bundle or fetched. In a process of its own, whose deps.psm1 does not replace this script's.
$pythonTexts = $bundle
if (-not $bundle) {
    $pythonTexts = Join-Path $OutputDir "_python_licences"
    if (Test-Path -LiteralPath $pythonTexts) { Remove-Item -LiteralPath $pythonTexts -Recurse -Force }
    & (Get-Process -Id $PID).Path -NoProfile -ExecutionPolicy Bypass -File `
        (Join-Path $root "external\prism-rt-deps\scripts\windows\fetch_python_licences_windows.ps1") -Prefix $pythonTexts
    if ($LASTEXITCODE) { throw "fetching the licences of the private Python's libraries failed: $LASTEXITCODE" }
}
$texts = (Get-Content -LiteralPath (Join-Path $root "external\prism-rt-deps\pins.json") -Raw | ConvertFrom-Json).python_licences.files
if (-not $texts) { throw "external/prism-rt-deps/pins.json lists no python_licences" }
foreach ($text in $texts) {
    Copy-License "Python" @((Join-Path $pythonTexts "share\licenses\cpython\$($text.file)")) $lic "Python-$($text.file)"
}
if (-not $bundle) { Remove-Item -LiteralPath $pythonTexts -Recurse -Force }
# nanobind (compiled into the prismrt extension modules).
$nanobindDir = (Select-String -LiteralPath (Join-Path $BuildDir "CMakeCache.txt") -Pattern "^nanobind_DIR:[A-Z]+=(.+)$" |
    Select-Object -First 1).Matches.Groups[1].Value
if (-not $nanobindDir) { throw "nanobind_DIR is not in the build's CMakeCache.txt" }
$nanobindRoot = Split-Path -Parent (Split-Path -Parent $nanobindDir)
$nanobindLicenses = @(Get-ChildItem -Path (Join-Path $nanobindRoot "nanobind-*.dist-info\licenses\LICENSE") -ErrorAction SilentlyContinue |
    Sort-Object FullName | Select-Object -ExpandProperty FullName) + @(Join-Path $nanobindRoot "LICENSE")
Copy-License "nanobind" $nanobindLicenses $lic "nanobind-LICENSE.txt"
# Compiled into prism.dll from the git submodules (tinygltf also carries
# nlohmann/json and stb_image).
Copy-License "tinygltf" @((Join-Path $root "external\tinygltf\LICENSE")) $lic "tinygltf-LICENSE.txt"
$jsonHeader = Join-Path $root "external\tinygltf\json.hpp"
$jsonNotice = [regex]::Match([IO.File]::ReadAllText($jsonHeader).Replace("`r`n", "`n"), "(?s)Licensed under the MIT License.*?SOFTWARE\.\n")
if (-not $jsonNotice.Success) { throw "no MIT notice at the top of $jsonHeader" }
[IO.File]::WriteAllText((Join-Path $lic "nlohmann-json-LICENSE.txt"), $jsonNotice.Value, (New-Object Text.UTF8Encoding $false))
Copy-License "tinyobjloader" @((Join-Path $root "external\tinyobj\LICENSE")) $lic "tinyobjloader-LICENSE.txt"
Copy-License "NVIDIA OptiX samples" @((Join-Path $trackedLicenses "NVIDIA-OptiX-samples-LICENSE.txt")) $lic "NVIDIA-OptiX-samples-LICENSE.txt"
Copy-License "embree-tinyobj-example" @((Join-Path $trackedLicenses "embree-tinyobj-example-LICENSE.txt")) $lic "embree-tinyobj-example-LICENSE.txt"
# DXC (shipped, compiles the GPU kernels at run time) and the Vulkan loader
# (shipped).
Copy-License "DXC" @((Join-Path $DxcDir "LICENSE.TXT"), (Join-Path $trackedLicenses "DXC-LICENSE.txt")) $lic "DXC-LICENSE.txt"
Copy-License "the Vulkan loader" @((Join-Path $trackedLicenses "Vulkan-Loader-LICENSE.txt")) $lic "Vulkan-Loader-LICENSE.txt"
Copy-IfExists (Join-Path (Split-Path -Parent (Split-Path -Parent $loader)) "VulkanRT-License.txt") $lic "VulkanRT-License.txt"
# The licences of the image libraries tools/deps.json names, which their build installs in
# share\licenses\<name>; a prefix can hold those of other components beside them.
$imageLicenses = Join-Path (Split-Path -Parent $ImageDepsBin) "share\licenses"
New-Item -ItemType Directory -Force -Path (Join-Path $lic "image-libraries") | Out-Null
foreach ($package in $deps.image_deps.packages.name) {
    $folder = Join-Path $imageLicenses $package
    if (-not (Get-ChildItem -LiteralPath $folder -File -ErrorAction SilentlyContinue)) {
        throw "The image library $package has no licence in $imageLicenses"
    }
    Copy-Item -LiteralPath $folder -Destination (Join-Path $lic "image-libraries") -Recurse -Force
}
if (-not $SkipPip) {
    Get-ChildItem (Join-Path $pyOut "Lib\site-packages") -Directory -Filter "*.dist-info" | ForEach-Object {
        $name = $_.Name -replace "\.dist-info$", ""
        foreach ($sub in @("", "licenses")) {
            # The Qt wheels' LicenseRef-Qt-Commercial.txt (matched by the
            # case-insensitive filter) covers commercial licensees only; the
            # terms the package ships Qt under are in PySide6-Qt-NOTICE.txt.
            Get-ChildItem (Join-Path $_.FullName $sub) -File -Filter "LICENSE*" -ErrorAction SilentlyContinue |
                Where-Object { $_.Name -notlike "LicenseRef-*" } |
                ForEach-Object { Copy-IfExists $_.FullName (Join-Path $lic "python") ($name + "-" + $_.Name) }
        }
    }
    # Qt, PySide6 and shiboken6 (LGPL-3.0; their wheels carry no licence
    # text), Qt's third-party code and PyOpenGL (whose wheel has no licence
    # file). Qt on Windows does not use ICU (the wheel's ICU data file is
    # left out with resources).
    $qtNotices = Join-Path $trackedLicenses "Qt-third-party-notices.txt"
    $firstLine = Get-Content -LiteralPath $qtNotices -TotalCount 1 -Encoding UTF8
    if (-not $firstLine.StartsWith("Third-party code in Qt $PySideVersion ")) {
        throw "tools\licenses\Qt-third-party-notices.txt is not for Qt ${PySideVersion}: run tools\qt_third_party_notices.py"
    }
    foreach ($n in @("Qt-LGPL-3.0.txt", "Qt-GPL-3.0.txt", "Qt-third-party-notices.txt", "PyOpenGL-LICENSE.txt")) {
        Copy-License $n @((Join-Path $trackedLicenses $n)) $lic $n
    }
    $qtMajorMinor = ($PySideVersion.Split(".")[0..1]) -join "."
    $packaging = "Every file kept is the wheel's, unchanged, as pip installs it."
    $notice = [IO.File]::ReadAllText((Join-Path $trackedLicenses "PySide6-Qt-NOTICE.txt"))
    $notice = $notice.Replace("@PYSIDE6_VERSION@", $PySideVersion).Replace("@QT_VERSION@", $PySideVersion)
    $notice = $notice.Replace("@QT_MAJOR_MINOR@", $qtMajorMinor).Replace("@SITE_PACKAGES@/", "python\Lib\site-packages\")
    $notice = $notice.Replace("@QT_FILES@", "the Qt libraries beside them and the plug-ins in plugins")
    $notice = $notice.Replace("@PACKAGING@", $packaging).Replace("@ICU@", "") -replace "`r?`n", "`r`n"
    [IO.File]::WriteAllText((Join-Path $lic "PySide6-Qt-NOTICE.txt"), $notice, (New-Object Text.UTF8Encoding($false)))
}

# Byte-code caches are rebuilt on first use; none ships (they carry build paths).
Get-ChildItem -LiteralPath $pkg -Recurse -Directory -Filter "__pycache__" | Remove-Item -Recurse -Force
Get-ChildItem -LiteralPath $pkg -Recurse -File -Filter "*.pyc" | Remove-Item -Force

# 5b. The longest installed paths, for the start-up check against Windows'
#     260-character limit (docs/deployment.md, "Path length"; src/renderer/
#     install_paths.h). "required" covers what the renderer opens (not the
#     private Python, licenses or .pyc caches); "all" everything but .pyc caches.
$pkgFull = (Resolve-Path -LiteralPath $pkg).Path.TrimEnd('\')
$longestRequired = 0; $longestAll = 0
Get-ChildItem -LiteralPath "\\?\$pkgFull" -Recurse -File | ForEach-Object {
    $rel = $_.FullName.Substring(4 + $pkgFull.Length)   # "\bin\prism.dll"
    if ($rel -like "*\__pycache__\*") { return }
    $longestAll = [Math]::Max($longestAll, $rel.Length)
    if ($rel -notlike "\python\*" -and $rel -notlike "\licenses\*") {
        $longestRequired = [Math]::Max($longestRequired, $rel.Length)
    }
}
[IO.File]::WriteAllText((Join-Path $pkg "bin\prism_paths.txt"),
    "root=..`r`nrequired=$longestRequired`r`nall=$longestAll`r`n", (New-Object Text.UTF8Encoding($false)))
Write-Host "Longest installed path: $longestRequired characters (renderer), $longestAll (with Python)"

# The checks run the package's own Python: no byte-code caches from it (any the
# launchers' Python writes are removed again before the zip).
$env:PYTHONDONTWRITEBYTECODE = "1"
# 5c. The finished folder renders the bundled Cornell box on the CPU from an empty
#     cache: the command line must succeed without the warning that the
#     MaterialX libraries differ from the ones the build was checked against.
$checkDir = Join-Path $OutputDir "_package_check"
if (Test-Path -LiteralPath $checkDir) { Remove-Item -LiteralPath $checkDir -Recurse -Force }
New-Item -ItemType Directory -Path $checkDir | Out-Null
$checkLog = Join-Path $checkDir "render.log"
$savedCache = $env:PRISM_CACHE_DIR
$env:PRISM_CACHE_DIR = Join-Path $checkDir "cache"
$savedPreference = $ErrorActionPreference; $ErrorActionPreference = "Continue"
try {
    & (Join-Path $pkg "prism_render.bat") --scene (Join-Path $pkg "bin\assets\scenes\CornellBox.usda") `
        --camera /World/Camera --device cpu --width 32 --height 32 --spp 1 --denoise none `
        --output (Join-Path $checkDir "check.exr") *> $checkLog
    $checkExit = $LASTEXITCODE
} finally { $env:PRISM_CACHE_DIR = $savedCache; $ErrorActionPreference = $savedPreference }
if ($checkExit -or -not (Test-Path -LiteralPath (Join-Path $checkDir "check.exr"))) {
    throw "the packaged command line failed ($checkExit); log: $checkLog"
}
if (Select-String -LiteralPath $checkLog -Pattern "MaterialX libraries" -Quiet) {
    throw "the packaged command line warns about its MaterialX libraries; log: $checkLog"
}
Remove-Item -LiteralPath $checkDir -Recurse -Force
# 5d. The pbrt-v4 and Mitsuba 3 fixtures open with the package alone, through
#     pxr's Usd.Stage.Open, prismrt.usd and the command line (build_wheel.py's
#     check_scene_plugins).
$checkScript = "import sys; sys.path.insert(0, sys.argv[1]); import build_wheel; " +
    "build_wheel.check_scene_plugins(build_wheel.Path(sys.argv[2]), build_wheel.Path(sys.argv[3]))"
& (Join-Path $PythonRoot "python.exe") -I -c $checkScript (Join-Path $root "tools") `
    (Join-Path $pkg "prism_python.bat") (Join-Path $pkg "prism_render.bat")
if ($LASTEXITCODE) { throw "the package does not open the scene plugin fixtures ($LASTEXITCODE)" }
# A small .glb and .obj file too (build_wheel.py's check_file_formats).
$checkScript = "import sys; sys.path.insert(0, sys.argv[1]); import build_wheel; " +
    "build_wheel.check_file_formats(build_wheel.Path(sys.argv[2]), build_wheel.Path(sys.argv[3]), sys.argv[4] == 'True')"
& (Join-Path $PythonRoot "python.exe") -I -c $checkScript (Join-Path $root "tools") `
    (Join-Path $pkg "prism_python.bat") (Join-Path $pkg "prism_render.bat") $shipFileFormats
if ($LASTEXITCODE) { throw "the package does not open the glTF and OBJ fixtures ($LASTEXITCODE)" }
# The packaged library accepts the packaged shader pack.
if (Test-Path -LiteralPath (Join-Path $pkg "bin\prism_shaders.pack")) {
    & (Join-Path $pkg "prism_python.bat") (Join-Path $root "tests\python\wheel_shader_pack.py")
    if ($LASTEXITCODE) { throw "the package does not use its shader pack ($LASTEXITCODE)" }
}
Get-ChildItem -LiteralPath $pkg -Recurse -Directory -Filter "__pycache__" | Remove-Item -Recurse -Force
Get-ChildItem -LiteralPath $pkg -Recurse -File -Filter "*.pyc" | Remove-Item -Force

# 5e. The viewer has this version, and its host loads the package's libraries and lists PrismRT.
if (-not $SkipViewer) {
    $viewerVersion = (& (Join-Path $binDir "prismrt-viewer.exe") --version | Out-String).Trim()
    if ($viewerVersion -cne "PrismRT Viewer $version (preview)") { throw "the packaged viewer is '$viewerVersion', expected version $version" }
    $renderers = & cmd /d /c "call `"$pkg\env_setup.bat`" && `"$binDir\hydra_viewport_host.exe`" --list-renderers" | Out-String
    if ($LASTEXITCODE -or $renderers -notmatch "PrismRT") { throw "the packaged viewer host does not list PrismRT ($LASTEXITCODE): $renderers" }
    # Its About window shows every licence file as text.
    foreach ($file in Get-ChildItem -LiteralPath $lic -Recurse -File) {
        if ([Array]::IndexOf([IO.File]::ReadAllBytes($file.FullName), [byte]0) -ge 0) { throw "licenses\$($file.Name) is not a text file" }
    }
}

# 5f. No file names the staging or the build folder of this machine (ASCII or
#     UTF-16, either slash): the zip would ship that path.
$latin1 = [Text.Encoding]::GetEncoding(28591)
$needles = @()
foreach ($folder in @($pkgFull, $BuildDir.TrimEnd('\'))) {
    foreach ($form in @($folder, $folder.Replace('\', '/'))) {
        $needles += $form
        $needles += $latin1.GetString([Text.Encoding]::Unicode.GetBytes($form))
    }
}
$leaks = @(Get-ChildItem -LiteralPath "\\?\$pkgFull" -Recurse -File | Where-Object {
    $text = $latin1.GetString([IO.File]::ReadAllBytes($_.FullName))
    foreach ($needle in $needles) {
        if ($text.IndexOf($needle, [StringComparison]::OrdinalIgnoreCase) -ge 0) { return $true }
    }
    return $false
} | ForEach-Object { $_.FullName.Substring(4) })
if ($leaks.Count) {
    throw ("the package names folders of the build machine ($pkgFull, $BuildDir) in " +
        "$($leaks.Count) files:`n  " + (($leaks | Select-Object -First 20) -join "`n  "))
}

# 6. Zip. Windows' tar (Git's writes no zip) handles archives above 2 GB, unlike Compress-Archive.
$size = (Get-ChildItem -LiteralPath $pkg -Recurse -File | Measure-Object Length -Sum).Sum
Write-Host ("Package folder: {0:N0} MiB" -f ($size / 1MB))
if (-not $SkipZip) {
    & "$env:SystemRoot\System32\tar.exe" -a -c -f $zip -C $OutputDir $topFolder
    if ($LASTEXITCODE) { throw "tar failed: $LASTEXITCODE" }
    Write-Host ("Zip: {0} ({1:N0} MiB)" -f $zip, ((Get-Item -LiteralPath $zip).Length / 1MB))
}
