<#
.SYNOPSIS
  Builds OpenVDB (core library and the NanoVDB headers) from the stock upstream
  source, without patches, into one versioned prefix, on Windows:

    <Root>\openvdb-<version>

.DESCRIPTION
  The version, tag and the SHA-512 of the GitHub source archive come from
  tools/deps.json (openvdb). The archive is checked against its digest and
  unpacked into a new directory of its own. Shared library, RelWithDebInfo (the
  configuration of the other prefixes), Visual Studio 2022, no command-line
  tools, no Python module, no AX. OpenVDB needs no Boost and no external Blosc
  (it carries a reduced copy); it links oneTBB (-TbbRoot) and zstd and zlib
  from the image libraries' prefix (-ImageDepsPrefix, built by
  tools/build_image_deps_windows.ps1). Nothing else is used: vcpkg's MSBuild
  integration is disabled and the PATH entries that point into a vcpkg tree
  are dropped.

  The licence files go to <prefix>\share\licenses\openvdb, where the package
  scripts collect them.

  Afterwards point the build at the prefix: PRISM_OPENVDB_ROOT (see
  cmake/PrismLocalDependencies.cmake.example); the runtime DLLs are in
  <prefix>\bin.

.EXAMPLE
  ./tools/build_openvdb_windows.ps1 -WorkDir <work dir> -Root <deps root> -TbbRoot <oneTBB root> -ImageDepsPrefix <image prefix>
#>
param(
    # Download, source and build tree; can be deleted afterwards. A short folder of its own, not
    # under a user profile: the build's own folder names must not reach the binaries.
    [string] $WorkDir = "C:\b\openvdb",
    # Where the versioned prefix goes.
    [Parameter(Mandatory)] [string] $Root,
    # oneTBB root (with lib\cmake\tbb), the one PrismRT links.
    [Parameter(Mandatory)] [string] $TbbRoot,
    # The image libraries' prefix (zstd, zlib; default PRISM_IMAGE_DEPS_PREFIX).
    [string] $ImageDepsPrefix = $env:PRISM_IMAGE_DEPS_PREFIX,
    [int] $Jobs = 6,
    [string] $Configuration = "RelWithDebInfo"
)
$ErrorActionPreference = "Stop"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
Import-Module (Join-Path $PSScriptRoot "deps.psm1") -Force
$package = (Get-PrismDeps).openvdb
function Fwd([string] $path) { return $path.Replace('\', '/') }
if (-not $ImageDepsPrefix) { throw "No image libraries' prefix: pass -ImageDepsPrefix or set PRISM_IMAGE_DEPS_PREFIX" }
$tbbConfig = Join-Path $TbbRoot "lib\cmake\tbb"
if (-not (Test-Path -LiteralPath (Join-Path $tbbConfig "TBBConfig.cmake"))) { throw "Not a oneTBB root: $TbbRoot" }

New-Item -ItemType Directory -Force -Path $WorkDir, $Root | Out-Null
$work = (Resolve-Path -LiteralPath $WorkDir).Path
# The work tree's path in the binaries (__FILE__) and the PDB paths trimmed.
Set-PrismBuildPathTrim -WorkDir $work
$prefix = Join-Path (Resolve-Path -LiteralPath $Root).Path "openvdb-$($package.version)"
$downloads = Join-Path $work "downloads"
New-Item -ItemType Directory -Force -Path $downloads | Out-Null

# Keep a user-wide vcpkg out: its MSBuild integration prepends its include
# directory and auto-links its libraries, and CMake finds packages through PATH.
$env:VCPkgLocalAppDataDisabled = "1"
$env:MSBUILDDISABLENODEREUSE = "1"
$env:PATH = (($env:PATH -split ';') | Where-Object { $_ -and $_ -notmatch 'vcpkg' -and -not $_.StartsWith((Resolve-Path -LiteralPath $Root).Path, [StringComparison]::OrdinalIgnoreCase) }) -join ';'
Set-PrismParallelCompile -Jobs $Jobs

# Runs a native command with its output in a log; the exit code is the verdict.
function Invoke-Logged([string] $log, [string] $exe, [string[]] $arguments) {
    $quoted = $arguments | ForEach-Object { if ($_ -match '[\s;]') { '"' + $_ + '"' } else { $_ } }
    $process = Start-Process -FilePath $exe -ArgumentList $quoted -NoNewWindow -PassThru `
        -RedirectStandardOutput $log -RedirectStandardError "$log.err"
    # WaitForExit, not -Wait: Start-Process -Wait also waits for processes the build leaves behind (MSBuild nodes).
    $null = $process.Handle   # keeps the exit code available after the wait
    $process.WaitForExit()
    if ($process.ExitCode -ne 0) {
        Get-Content -LiteralPath $log -Tail 30
        if (Test-Path "$log.err") { Get-Content -LiteralPath "$log.err" -Tail 30 }
        throw "$exe failed ($($process.ExitCode)); log: $log"
    }
}

$archive = Join-Path $downloads "openvdb-$($package.tag).tar.gz"
if (-not (Test-Path -LiteralPath $archive)) {
    $url = "https://github.com/$($package.repository)/archive/refs/tags/$($package.tag).tar.gz"
    & curl.exe -fsSL --retry 3 -o "$archive.part" $url
    if ($LASTEXITCODE) { throw "download of $url failed ($LASTEXITCODE)" }
    Move-Item -LiteralPath "$archive.part" -Destination $archive
}
$digest = (Get-FileHash -LiteralPath $archive -Algorithm SHA512).Hash.ToLowerInvariant()
if ($digest -ne $package.sha512.ToLowerInvariant()) { throw "$archive does not match its SHA-512 in tools/deps.json" }
$source = Join-Path $work "src\openvdb-$($package.version)"
if (-not (Test-Path -LiteralPath $source)) {
    $part = "$source.part"
    if (Test-Path -LiteralPath $part) { Remove-Item -LiteralPath $part -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $part | Out-Null
    # Symbolic links (test fixtures) cannot be created without a privilege; any other error is fatal.
    $saved = $ErrorActionPreference; $ErrorActionPreference = "Continue"
    $messages = & tar.exe -xzf $archive -C $part --strip-components=1 2>&1 | ForEach-Object { "$_" }
    $ErrorActionPreference = $saved
    $other = @($messages | Where-Object { $_ -and $_ -notmatch "Can't create|Error exit delayed" })
    if ($other.Count) { throw "unpacking $archive failed: $($other -join '; ')" }
    Move-Item -LiteralPath $part -Destination $source
}

$sw = [Diagnostics.Stopwatch]::StartNew()
$build = Join-Path $work "build"
if (Test-Path -LiteralPath $build) { Remove-Item -LiteralPath $build -Recurse -Force }
# Config files are not preferred: the image prefix's zstd config would otherwise be taken for the
# Zstd package, whose own find module defines the target OpenVDB links.
$options = @("-G", "Visual Studio 17 2022", "-A", "x64", "-DCMAKE_INSTALL_PREFIX=$(Fwd $prefix)",
    "-DCMAKE_PREFIX_PATH=$(Fwd $ImageDepsPrefix)", "-DTBB_DIR=$(Fwd $tbbConfig)",
    "-DCMAKE_POLICY_VERSION_MINIMUM=3.5", "-DCMAKE_FIND_PACKAGE_PREFER_CONFIG=OFF", "-DCMAKE_CXX_STANDARD=20",
    "-DCMAKE_FIND_PACKAGE_NO_PACKAGE_REGISTRY=ON", "-DCMAKE_FIND_PACKAGE_NO_SYSTEM_PACKAGE_REGISTRY=ON",
    "-DCMAKE_INSTALL_LIBDIR=lib", "-DBUILD_TESTING=OFF",
    "-DOPENVDB_BUILD_CORE=ON", "-DOPENVDB_CORE_SHARED=ON", "-DOPENVDB_CORE_STATIC=OFF",
    "-DOPENVDB_BUILD_BINARIES=OFF", "-DOPENVDB_BUILD_PYTHON_MODULE=OFF", "-DOPENVDB_BUILD_UNITTESTS=OFF",
    "-DOPENVDB_BUILD_DOCS=OFF", "-DOPENVDB_BUILD_AX=OFF", "-DOPENVDB_BUILD_NANOVDB=ON",
    "-DOPENVDB_INSTALL_CMAKE_MODULES=ON", "-DUSE_NANOVDB=ON", "-DNANOVDB_BUILD_TOOLS=OFF",
    "-DNANOVDB_USE_CUDA=OFF", "-DNANOVDB_ALLOW_FETCHCONTENT=OFF", "-DUSE_CCACHE=OFF", "-DUSE_EXR=OFF")
Invoke-Logged (Join-Path $work "configure.log") "cmake" (@("-S", $source, "-B", $build) + $options)
Invoke-Logged (Join-Path $work "build.log") "cmake" @("--build", $build, "--config", $Configuration, "--parallel", "$Jobs")
Invoke-Logged (Join-Path $work "install.log") "cmake" @("--install", $build, "--config", $Configuration)

# Licences: OpenVDB's own, and the notices and licences of the code it carries (ext\).
$target = Join-Path $prefix "share\licenses\openvdb"
if (Test-Path -LiteralPath $target) { Remove-Item -LiteralPath $target -Recurse -Force }
New-Item -ItemType Directory -Force -Path $target | Out-Null
Copy-Item -LiteralPath (Join-Path $source "LICENSE") -Destination $target
Copy-Item -LiteralPath (Join-Path $source "ext\THIRD-PARTY.md") -Destination $target
$blosc = Join-Path $source "ext\blosc\openvdb\ext\blosc"
Copy-Item -LiteralPath (Join-Path $blosc "LICENSE.txt") -Destination (Join-Path $target "blosc-LICENSE.txt")
Copy-Item -LiteralPath (Join-Path $blosc "LICENSES") -Destination (Join-Path $target "blosc-LICENSES") -Recurse
if (Get-ChildItem -LiteralPath $prefix -Recurse -File -Include *.cmake, *.pc | Select-String -Pattern 'vcpkg' -List) {
    throw "the prefix refers to a vcpkg tree"
}
Write-Host ("built {0} in {1:N1} min" -f $prefix, $sw.Elapsed.TotalMinutes)
