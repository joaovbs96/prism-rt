<#
.SYNOPSIS
  Builds OpenImageIO, OpenColorIO and libktx with the image libraries they read
  (EXR, PNG, JPEG, TIFF, WebP, ...) from stock upstream sources, without
  patches, into one versioned prefix, on Windows (the Linux and macOS scripts,
  tools/build_image_deps_linux.sh and tools/build_image_deps_macos.sh, build the
  same packages with the same options):

    <Root>\image-deps-oiio<version>-ocio<version>

.DESCRIPTION
  Versions, archives and their SHA-512 digests come from tools/deps.json
  (image_deps.packages, in build order; GitHub archives unless a host is named).
  Each archive is checked against its digest and unpacked into a new directory
  of its own. Shared libraries, RelWithDebInfo (the configuration of the
  OpenUSD prefix), Visual Studio 2022, no Python bindings, no viewers. Nothing
  outside the prefix is used: vcpkg's MSBuild integration is disabled and the
  PATH entries that point into a vcpkg tree are dropped, so the result does not
  depend on what the machine has installed.

  libjpeg-turbo's SIMD code needs NASM: pass -Nasm <nasm.exe>, or have nasm on
  PATH; without it the SIMD code is left out (slower JPEG decoding).

  Each package's licence files go to <prefix>\share\licenses\<name>, where the
  package scripts and the wheel collect them.

  Afterwards point the build at the prefix: PRISM_IMAGE_DEPS_PREFIX (the
  CMAKE_PREFIX_PATH of cmake/PrismLocalDependencies.cmake) and the runtime DLL
  directory PRISM_IMAGE_DEPS_BIN=<prefix>\bin.

.EXAMPLE
  ./tools/build_image_deps_windows.ps1 -WorkDir <work dir> -Root <deps root> -Jobs 6
#>
param(
    # Downloads, sources and build trees; can be deleted afterwards. A short folder of its own,
    # not under a user profile: the build's own folder names must not reach the binaries.
    [string] $WorkDir = "C:\b\image-deps",
    # Where the versioned prefix goes.
    [Parameter(Mandatory)] [string] $Root,
    [int] $Jobs = 6,
    [string] $Nasm = "",
    [string] $Configuration = "RelWithDebInfo",
    # Start again from this package (a name from deps.json); earlier ones must be installed.
    [string] $From = ""
)
$ErrorActionPreference = "Stop"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
Import-Module (Join-Path $PSScriptRoot "deps.psm1") -Force
$packages = @((Get-PrismDeps).image_deps.packages)
function Version-Of([string] $name) { return ($packages | Where-Object { $_.name -eq $name }).version }
function Fwd([string] $path) { return $path.Replace('\', '/') }

New-Item -ItemType Directory -Force -Path $WorkDir, $Root | Out-Null
$work = (Resolve-Path -LiteralPath $WorkDir).Path
# The work tree's path in the binaries (__FILE__) and the PDB paths trimmed.
Set-PrismBuildPathTrim -WorkDir $work
$prefix = Join-Path (Resolve-Path -LiteralPath $Root).Path `
    ("image-deps-oiio{0}-ocio{1}" -f (Version-Of "openimageio"), (Version-Of "opencolorio"))
$downloads = Join-Path $work "downloads"
New-Item -ItemType Directory -Force -Path $downloads, $prefix, (Join-Path $prefix ".built") | Out-Null

# Keep a user-wide vcpkg out: its MSBuild integration prepends its include
# directory and auto-links its libraries, and CMake finds packages through PATH.
$env:VCPkgLocalAppDataDisabled = "1"
$env:MSBUILDDISABLENODEREUSE = "1"
$env:PATH = (($env:PATH -split ';') | Where-Object { $_ -and $_ -notmatch 'vcpkg' -and -not $_.StartsWith((Resolve-Path -LiteralPath $Root).Path, [StringComparison]::OrdinalIgnoreCase) }) -join ';'
Set-PrismParallelCompile -Jobs $Jobs
if ($Nasm) { $env:PATH = "$(Split-Path -Parent $Nasm);$env:PATH" }
$haveNasm = [bool](Get-Command nasm -ErrorAction SilentlyContinue)
if (-not $haveNasm) { Write-Warning "nasm not found: libjpeg-turbo is built without SIMD" }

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

# The unpacked source directory of a package (downloaded and checked first).
function Get-Source($package) {
    $ref = $package.ref
    $archive = Join-Path $downloads "$($package.name)-$ref.tar.gz"
    if (-not (Test-Path -LiteralPath $archive)) {
        $url = "https://github.com/$($package.repository)/archive/$ref.tar.gz"
        if ($package.host -eq "gitlab.com") {
            $leaf = $package.repository.Split('/')[-1]
            $url = "https://gitlab.com/$($package.repository)/-/archive/$ref/$leaf-$ref.tar.gz"
        }
        Invoke-PrismRetry "download of $url" {
            & curl.exe -fsSL --retry 3 -o "$archive.part" $url
            if ($LASTEXITCODE) { throw "download of $url failed ($LASTEXITCODE)" }
        }
        Move-Item -LiteralPath "$archive.part" -Destination $archive
    }
    $digest = (Get-FileHash -LiteralPath $archive -Algorithm SHA512).Hash.ToLowerInvariant()
    if ($digest -ne $package.sha512.ToLowerInvariant()) {
        throw "$archive does not match its SHA-512 in tools/deps.json"
    }
    $dir = Join-Path $work "src\$($package.name)-$($package.version)"
    if (-not (Test-Path -LiteralPath $dir)) {
        $part = "$dir.part"
        if (Test-Path -LiteralPath $part) { Remove-Item -LiteralPath $part -Recurse -Force }
        New-Item -ItemType Directory -Force -Path $part | Out-Null
        # Symbolic links (test fixtures in some archives) cannot be created without a privilege; any other
        # error is fatal.
        $saved = $ErrorActionPreference; $ErrorActionPreference = "Continue"
        $messages = & tar.exe -xzf $archive -C $part --strip-components=1 2>&1 | ForEach-Object { "$_" }
        $ErrorActionPreference = $saved
        $other = @($messages | Where-Object { $_ -and $_ -notmatch "Can't create|Error exit delayed" })
        if ($other.Count) { throw "unpacking $archive failed: $($other -join '; ')" }
        Move-Item -LiteralPath $part -Destination $dir
    }
    if ($package.subdir) { return Join-Path $dir $package.subdir }
    return $dir
}

$common = @("-G", "Visual Studio 17 2022", "-A", "x64", "-DCMAKE_INSTALL_PREFIX=$(Fwd $prefix)",
    "-DCMAKE_PREFIX_PATH=$(Fwd $prefix)", "-DBUILD_SHARED_LIBS=ON", "-DBUILD_TESTING=OFF",
    "-DCMAKE_POLICY_VERSION_MINIMUM=3.5", "-DCMAKE_FIND_PACKAGE_PREFER_CONFIG=ON",
    "-DCMAKE_FIND_PACKAGE_NO_PACKAGE_REGISTRY=ON", "-DCMAKE_FIND_PACKAGE_NO_SYSTEM_PACKAGE_REGISTRY=ON",
    "-DCMAKE_INSTALL_LIBDIR=lib")

# Configures, builds and installs one CMake package with extra options.
function Build([string] $name, [string[]] $options = @(), [string] $source = "") {
    $package = $packages | Where-Object { $_.name -eq $name }
    $stamp = Join-Path $prefix ".built\$name-$($package.version)"
    if (Test-Path -LiteralPath $stamp) { Write-Host "== $name $($package.version) (already built)"; return }
    $sw = [Diagnostics.Stopwatch]::StartNew()
    Write-Host "== $name $($package.version)"
    if (-not $source) { $source = Get-Source $package }
    $build = Join-Path $work "build\$name"
    if (Test-Path -LiteralPath $build) { Remove-Item -LiteralPath $build -Recurse -Force }
    Invoke-Logged (Join-Path $work "$name.configure.log") "cmake" (@("-S", $source, "-B", $build) + $common + $options)
    Invoke-Logged (Join-Path $work "$name.build.log") "cmake" @("--build", $build, "--config", $Configuration, "--parallel", "$Jobs")
    Invoke-Logged (Join-Path $work "$name.install.log") "cmake" @("--install", $build, "--config", $Configuration)
    Set-Content -LiteralPath $stamp -Value "" 
    Write-Host ("   {0:N0} s" -f $sw.Elapsed.TotalSeconds)
}

$simd = if ($haveNasm) { "ON" } else { "OFF" }
$steps = [ordered]@{
    "zlib" = { Build "zlib" @("-DZLIB_BUILD_TESTING=OFF") }
    "libdeflate" = { Build "libdeflate" @("-DLIBDEFLATE_BUILD_STATIC_LIB=OFF", "-DLIBDEFLATE_BUILD_GZIP=OFF") }
    "zstd" = { Build "zstd" @("-DZSTD_BUILD_PROGRAMS=OFF", "-DZSTD_BUILD_TESTS=OFF", "-DZSTD_BUILD_STATIC=OFF", "-DZSTD_BUILD_SHARED=ON") }
    "imath" = { Build "imath" @("-DPYTHON=OFF", "-DIMATH_INSTALL_PKG_CONFIG=ON") }
    "openjph" = { Build "openjph" @("-DOJPH_BUILD_EXECUTABLES=OFF", "-DOJPH_ENABLE_TIFF_SUPPORT=OFF", "-DOJPH_BUILD_TESTS=OFF") }
    "openexr" = { Build "openexr" @("-DOPENEXR_BUILD_TOOLS=OFF", "-DOPENEXR_INSTALL_TOOLS=OFF",
        "-DOPENEXR_BUILD_EXAMPLES=OFF", "-DOPENEXR_INSTALL_EXAMPLES=OFF", "-DOPENEXR_BUILD_PYTHON=OFF",
        "-DOPENEXR_FORCE_INTERNAL_DEFLATE=OFF", "-DOPENEXR_FORCE_INTERNAL_IMATH=OFF",
        "-DOPENEXR_FORCE_INTERNAL_OPENJPH=OFF") }
    "libjpeg-turbo" = { Build "libjpeg-turbo" @("-DENABLE_STATIC=OFF", "-DWITH_TURBOJPEG=OFF", "-DWITH_SIMD=$simd") }
    # libpng generates pnglibconf.h with ZLIB_INCLUDE_DIRS, which only CMake's FindZLIB sets.
    "libpng" = { Build "libpng" @("-DCMAKE_FIND_PACKAGE_PREFER_CONFIG=OFF", "-DPNG_STATIC=OFF", "-DPNG_TESTS=OFF", "-DPNG_TOOLS=OFF") }
    "libwebp" = { Build "libwebp" @("-DWEBP_BUILD_ANIM_UTILS=OFF", "-DWEBP_BUILD_CWEBP=OFF", "-DWEBP_BUILD_DWEBP=OFF",
        "-DWEBP_BUILD_GIF2WEBP=OFF", "-DWEBP_BUILD_IMG2WEBP=OFF", "-DWEBP_BUILD_VWEBP=OFF", "-DWEBP_BUILD_WEBPINFO=OFF",
        "-DWEBP_BUILD_WEBPMUX=OFF", "-DWEBP_BUILD_EXTRAS=OFF") }
    "tiff" = { Build "tiff" @("-Dtiff-tools=OFF", "-Dtiff-tests=OFF", "-Dtiff-contrib=OFF", "-Dtiff-docs=OFF",
        "-Djpeg=ON", "-Dzlib=ON", "-Dlibdeflate=ON", "-Dpixarlog=ON", "-Djbig=OFF", "-Dlerc=OFF", "-Dlzma=OFF",
        "-Dzstd=OFF", "-Dwebp=OFF", "-Dcxx=OFF") }
    # libktx with its own copies of zstd and Basis Universal, without ETC1/ETC2 unpacking (its decoder is not
    # under an open-source licence; the renderer transcodes Basis Universal to RGBA) or OpenGL upload. Its zstd
    # is linked into ktx.dll without being exported, so it does not interpose on the prefix's zstd.dll.
    "ktx" = { Build "ktx" @("-DKTX_GIT_VERSION_FULL=v$(Version-Of 'ktx')", "-DKTX_FEATURE_TESTS=OFF",
        "-DKTX_FEATURE_LOADTEST_APPS=OFF", "-DKTX_FEATURE_TOOLS=OFF", "-DKTX_FEATURE_DOC=OFF",
        "-DKTX_FEATURE_ETC_UNPACK=OFF", "-DKTX_FEATURE_GL_UPLOAD=OFF", "-DKTX_FEATURE_VK_UPLOAD=OFF",
        "-DKTX_FEATURE_JS=OFF", "-DKTX_FEATURE_PY=OFF", "-DKTX_FEATURE_JNI=OFF") }
    "fmt" = { Build "fmt" @("-DFMT_DOC=OFF", "-DFMT_TEST=OFF", "-DFMT_INSTALL=ON") }
    "robin-map" = { Build "robin-map" }
    "expat" = { Build "expat" @("-DEXPAT_BUILD_TOOLS=OFF", "-DEXPAT_BUILD_EXAMPLES=OFF", "-DEXPAT_BUILD_TESTS=OFF",
        "-DEXPAT_BUILD_DOCS=OFF") }
    "yaml-cpp" = { Build "yaml-cpp" @("-DYAML_CPP_BUILD_TESTS=OFF", "-DYAML_CPP_BUILD_TOOLS=OFF",
        "-DYAML_CPP_BUILD_CONTRIB=OFF", "-DYAML_BUILD_SHARED_LIBS=ON") }
    # pystring has no build system of its own: one source file, built as OpenColorIO's
    # FindPystring looks for it (include/pystring/pystring.h, a static library).
    "pystring" = {
        $package = $packages | Where-Object { $_.name -eq "pystring" }
        $source = Get-Source $package
        $project = Join-Path $work "pystring-project"
        New-Item -ItemType Directory -Force -Path $project | Out-Null
        $lists = @(
            "cmake_minimum_required(VERSION 3.20)", "project(pystring CXX)",
            "add_library(pystring STATIC `"$(Fwd $source)/pystring.cpp`")",
            "install(TARGETS pystring ARCHIVE DESTINATION lib)",
            "install(FILES `"$(Fwd $source)/pystring.h`" DESTINATION include/pystring)")
        Set-Content -LiteralPath (Join-Path $project "CMakeLists.txt") -Value $lists
        Build "pystring" @() $project
    }
    # minizip-ng prefers a zlib-ng it finds by its header path; the prefix has zlib. It reads the include
    # directory from CMake's FindZLIB variables, which the zlib package config does not set.
    "minizip-ng" = { Build "minizip-ng" @("-DCMAKE_FIND_PACKAGE_PREFER_CONFIG=OFF", "-DMZ_COMPAT=OFF", "-DMZ_ZLIB=ON", "-DMZ_ZLIB_FLAVOR=zlib", "-DMZ_LIBBSD=OFF",
        "-DMZ_BZIP2=OFF", "-DMZ_LZMA=OFF", "-DMZ_ZSTD=OFF", "-DMZ_LIBCOMP=OFF", "-DMZ_PKCRYPT=OFF", "-DMZ_WZAES=OFF",
        "-DMZ_OPENSSL=OFF", "-DMZ_ICONV=OFF", "-DMZ_FETCH_LIBS=OFF", "-DMZ_FORCE_FETCH_LIBS=OFF",
        "-DMZ_BUILD_TESTS=OFF", "-DMZ_BUILD_UNIT_TESTS=OFF", "-DBUILD_SHARED_LIBS=OFF",
        "-DCMAKE_POSITION_INDEPENDENT_CODE=ON") }
    "opencolorio" = { Build "opencolorio" @("-DOCIO_BUILD_APPS=OFF", "-DOCIO_BUILD_TESTS=OFF", "-DOCIO_BUILD_GPU_TESTS=OFF",
        "-DOCIO_BUILD_PYTHON=OFF", "-DOCIO_BUILD_DOCS=OFF", "-DOCIO_BUILD_OPENFX=OFF", "-DOCIO_INSTALL_EXT_PACKAGES=NONE",
        "-Dpystring_ROOT=$(Fwd $prefix)") }
    "openimageio" = { Build "openimageio" @("-DOIIO_BUILD_TESTS=OFF", "-DOIIO_BUILD_TOOLS=ON", "-DUSE_PYTHON=OFF",
        "-DENABLE_IV=OFF", "-DUSE_QT=OFF", "-DUSE_OPENCOLORIO=ON", "-DUSE_WEBP=ON", "-DUSE_LIBRAW=OFF",
        "-DUSE_FFMPEG=OFF", "-DUSE_FREETYPE=OFF", "-DUSE_GIF=OFF", "-DUSE_JXL=OFF", "-DUSE_OPENCV=OFF",
        "-DUSE_OPENJPEG=OFF", "-DUSE_LIBHEIF=OFF", "-DUSE_DCMTK=OFF", "-DUSE_OpenVDB=OFF", "-DUSE_PTEX=OFF",
        "-DUSE_TBB=OFF", "-DUSE_NUKE=OFF", "-DUSE_OPENGL=OFF", "-DBUILD_MISSING_DEPS=OFF",
        "-DBUILD_MISSING_FMT=OFF", "-DBUILD_MISSING_ROBINMAP=OFF", "-DOIIO_INTERNALIZE_FMT=OFF",
        "-DSTOP_ON_WARNING=OFF", "-DBUILD_DOCS=OFF", "-DINSTALL_DOCS=OFF", "-DINSTALL_FONTS=OFF",
        "-DENABLE_INSTALL_testtex=OFF", "-DREQUIRED_DEPS=fmt;JPEG;PNG;Robinmap;TIFF;OpenEXR;OpenColorIO;WebP") }
}
if ($From -and -not $steps.Contains($From)) { throw "-From: no package $From" }

$total = [Diagnostics.Stopwatch]::StartNew()
$started = -not $From
foreach ($name in $steps.Keys) {
    if ($name -eq $From) { $started = $true }
    if ($started) { & $steps[$name] }
}
# Each package's licence files (and the licences of what it bundles): with the
# licences and notices, the notices of incorporated code (OpenImageIO's and
# OpenColorIO's THIRD-PARTY.md), the patent grants (OpenEXR's and libwebp's
# PATENTS) and the IJG licence libjpeg-turbo's LICENSE.md refers to (README.ijg).
foreach ($package in $packages) {
    $dir = Join-Path $work "src\$($package.name)-$($package.version)"
    if (-not (Test-Path -LiteralPath $dir)) { $null = Get-Source $package }
    $target = Join-Path $prefix "share\licenses\$($package.name)"
    if (Test-Path -LiteralPath $target) { Remove-Item -LiteralPath $target -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $target | Out-Null
    $found = @(Get-ChildItem -LiteralPath $dir | Where-Object { $_.Name -match '^(licen[cs]e|copying|copyright|notice|third-party|patents|readme\.ijg)' })
    if (-not $found) { throw "no licence file in $dir" }
    $found | ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $target -Recurse -Force }
}
if (Get-ChildItem -LiteralPath $prefix -Recurse -File -Include *.cmake, *.pc | Select-String -Pattern 'vcpkg' -List) {
    throw "the prefix refers to a vcpkg tree"
}
Write-Host ("built {0} in {1:N1} min" -f $prefix, $total.Elapsed.TotalMinutes)
