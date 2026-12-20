<#
.SYNOPSIS
  Builds the NVIDIA MDL SDK from source without any CUDA dependency and installs
  libmdl_sdk, libmdl_core, nv_openimageio, dds, mdl_distiller and the headers.

.DESCRIPTION
  The binary MDL SDK 2026.0.x release statically imports nvcuda.dll (the GPU baker),
  so libmdl_sdk.dll fails to load (error 126) on machines without an NVIDIA driver.
  PrismRT only uses the native and HLSL backends, so this script builds the SDK with
  MDL_ENABLE_GPU_BAKER=OFF, which removes the CUDA driver import.

  Runs under Windows PowerShell 5.1 and PowerShell 7. Needs Visual
  Studio 2022, CMake, git, Python 3 and 7-Zip on PATH. Everything else
  is fetched: the MDL SDK at the tag, clang 12.0.1 (mandatory: it compiles the LLVM 12
  bitcode libraries), and the Boost release archive (its headers, checked against the
  SHA-512 in tools/deps.json). The image plugin links the shared OpenImageIO of the
  image libraries' prefix (-ImageDepsPrefix, by default PRISM_IMAGE_DEPS_PREFIX), the
  one PrismRT loads. No vcpkg. The Linux and macOS build is tools/build_mdl_sdk.sh.

  The tag, clang version and Boost archive come from tools/deps.json (mdl_sdk);
  the workflow's cache key is derived from them. The SDK is built as released,
  without source changes. Layout of -Prefix: bin\ with the DLLs and tools,
  include\, LICENSE*.md. Work files go to -WorkDir, which can be deleted
  afterwards (~10 GB).
#>
param(
    [Parameter(Mandatory)] [string] $Prefix,
    # A short folder of its own, not under a user profile (tools/build_image_deps_windows.ps1).
    [string] $WorkDir = (Join-Path ([IO.Path]::GetTempPath()) "prism-mdl-work"),
    # The image libraries' prefix (OpenImageIO for the nv_openimageio plugin).
    [string] $ImageDepsPrefix = $env:PRISM_IMAGE_DEPS_PREFIX,
    [string] $Configuration = "Release",
    [int] $Jobs = 0
)
$ErrorActionPreference = "Stop"
Import-Module (Join-Path (Split-Path -Parent $PSScriptRoot) "deps.psm1") -Force
$deps = Get-PrismDeps
$MdlTag = $deps.mdl_sdk.tag
$Boost = $deps.mdl_sdk.boost
$ClangVersion = $deps.mdl_sdk.clang
$ProgressPreference = "SilentlyContinue"
function Run([string] $what, [scriptblock] $block) {
    Write-Host "::group::$what"
    $sw = [Diagnostics.Stopwatch]::StartNew()
    # Windows PowerShell 5.1 turns a native command's stderr into a terminating error
    # when the output is redirected; the exit code is the check.
    $ErrorActionPreference = "Continue"
    & $block
    if ($LASTEXITCODE) { throw "$what failed: $LASTEXITCODE" }
    Write-Host ("{0} took {1:N0} s" -f $what, $sw.Elapsed.TotalSeconds)
    Write-Host "::endgroup::"
}
function Get-File([string] $url, [string] $file) {
    Save-PrismDownload $url $file
}
function Fwd([string] $path) { return $path.Replace('\', '/') }
if ($Jobs -le 0) { $Jobs = [Environment]::ProcessorCount }

$total = [Diagnostics.Stopwatch]::StartNew()
$WorkDir = [IO.Path]::GetFullPath($WorkDir)
# The work tree's path in the binaries (__FILE__), the PDB paths and the paths in clang's bitcode
# (the libbsdf/libmdlrt runtime libraries) trimmed.
Set-PrismBuildPathTrim -WorkDir $WorkDir
Set-PrismParallelCompile -Jobs $Jobs
$Prefix = [IO.Path]::GetFullPath($Prefix)
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$ciDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$src = Join-Path $WorkDir "MDL-SDK"
$build = Join-Path $WorkDir "build"

# 1. Source at the tag. The LFS payloads are examples and test data, so skip them.
if (-not (Test-Path -LiteralPath (Join-Path $src "CMakeLists.txt"))) {
    if (Test-Path -LiteralPath $src) { Remove-Item -LiteralPath $src -Recurse -Force }
    $env:GIT_LFS_SKIP_SMUDGE = "1"
    # core.autocrlf=false: the checkout matches the repository byte for byte.
    Run "clone MDL SDK $MdlTag" {
        Invoke-PrismRetry "git clone of the MDL SDK" {
            if (Test-Path -LiteralPath $src) { Remove-Item -LiteralPath $src -Recurse -Force }
            git clone --quiet --depth 1 --config core.autocrlf=false --branch $MdlTag https://github.com/NVIDIA/MDL-SDK.git $src
            if ($LASTEXITCODE) { throw "git clone exited with $LASTEXITCODE" }
        }
    }
}

$sevenZip = (Get-Command 7z -ErrorAction SilentlyContinue).Source
if (-not $sevenZip) { $sevenZip = Join-Path $env:ProgramFiles "7-Zip\7z.exe" }

# 2. clang 12.0.1 from the LLVM installer (extracted, not installed).
$clangRoot = Join-Path $WorkDir "clang-$ClangVersion"
$clang = Join-Path $clangRoot "bin\clang.exe"
if (-not (Test-Path -LiteralPath $clang)) {
    $installer = Join-Path $WorkDir "LLVM-$ClangVersion-win64.exe"
    Run "download clang $ClangVersion" {
        Get-File "https://github.com/llvm/llvm-project/releases/download/llvmorg-$ClangVersion/LLVM-$ClangVersion-win64.exe" $installer
        $global:LASTEXITCODE = 0
    }
    Run "extract clang $ClangVersion" {
        & $sevenZip x $installer "-o$clangRoot" -y "bin/clang.exe" "lib/clang/*" '-x!$PLUGINSDIR' | Out-Null
    }
    Remove-Item -LiteralPath $installer -Force
}
& $clang --version | Select-Object -First 1 | Write-Host
if ((& $clang --version | Select-Object -First 1) -notmatch [regex]::Escape($ClangVersion)) {
    throw "clang $ClangVersion expected at $clang"
}

# 3. Boost: the headers of the libraries the SDK includes, installed from the
#    release's CMake build into a work prefix.
if (-not $ImageDepsPrefix -or -not (Test-Path -LiteralPath (Join-Path $ImageDepsPrefix "lib\cmake\OpenImageIO"))) {
    throw "No OpenImageIO package in the image libraries' prefix '$ImageDepsPrefix' (-ImageDepsPrefix)"
}
# The .tar.xz holds a symlink that Windows tar cannot create, so Windows takes the .zip.
$boostArchive = Join-Path $WorkDir "$($Boost.release)-cmake.zip"
if (-not (Test-Path -LiteralPath $boostArchive)) {
    Run "download Boost $($Boost.version)" {
        Get-File "https://github.com/boostorg/boost/releases/download/$($Boost.release)/$($Boost.release)-cmake.zip" "$boostArchive.part"
        Move-Item -LiteralPath "$boostArchive.part" -Destination $boostArchive
        $global:LASTEXITCODE = 0
    }
}
if ((Get-FileHash -LiteralPath $boostArchive -Algorithm SHA512).Hash.ToLowerInvariant() -ne $Boost.sha512_zip) {
    throw "$boostArchive does not match its SHA-512 in tools/deps.json"
}
$boostSrc = Join-Path $WorkDir "boost-$($Boost.version)"
$boostPrefix = Join-Path $WorkDir "boost-$($Boost.version)-install"
if (-not (Test-Path -LiteralPath (Join-Path $boostSrc "CMakeLists.txt"))) {
    if (Test-Path -LiteralPath $boostSrc) { Remove-Item -LiteralPath $boostSrc -Recurse -Force }
    # Windows tar rejects an empty-named entry of the zip; 7-Zip extracts it whole.
    $boostTmp = Join-Path $WorkDir "boost-extract"
    if (Test-Path -LiteralPath $boostTmp) { Remove-Item -LiteralPath $boostTmp -Recurse -Force }
    Run "extract Boost" { & $sevenZip x $boostArchive "-o$boostTmp" -y | Out-Null }
    Move-Item -LiteralPath (Get-ChildItem -LiteralPath $boostTmp -Directory | Select-Object -First 1).FullName -Destination $boostSrc
    Remove-Item -LiteralPath $boostTmp -Recurse -Force
}
Run "configure Boost" {
    cmake -S $boostSrc -B (Join-Path $WorkDir "boost-build") -G "Visual Studio 17 2022" -A x64 `
        "-DCMAKE_INSTALL_PREFIX=$(Fwd $boostPrefix)" -DBUILD_TESTING=OFF `
        "-DBOOST_INCLUDE_LIBRARIES=algorithm;core;dynamic_bitset;functional;intrusive;tokenizer;unordered"
}
Run "install Boost headers" { cmake --build (Join-Path $WorkDir "boost-build") --config Release --target install }

# 4. Configure. MDL_ENABLE_GPU_BAKER=OFF is what drops the nvcuda.dll import; the rest
#    only skips what PrismRT does not ship.
$python = (Get-Command python).Source
# The SDK's CMakeLists.txt aborts on Windows unless some toolchain file is set; it
# expects vcpkg's, but every dependency is found through CMAKE_PREFIX_PATH, so an empty one will do.
$toolchain = Join-Path $WorkDir "empty-toolchain.cmake"
Set-Content -LiteralPath $toolchain -Value "# Intentionally empty." -Encoding Ascii
# CMAKE_MSVC_RUNTIME_LIBRARY: the static runtime the SDK defaults to, set for LLVM's targets
# too (they take it from the CMake variable, not from the SDK's flags). VcpkgEnabled=false
# keeps a machine-wide "vcpkg integrate install" out of the project files.
Run "configure MDL SDK" {
    cmake -S $src -B $build -G "Visual Studio 17 2022" -A x64 -T host=x64 `
        "-DCMAKE_TOOLCHAIN_FILE=$(Fwd $toolchain)" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 `
        -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded "-DCMAKE_VS_GLOBALS=VcpkgEnabled=false" `
        "-DCMAKE_PREFIX_PATH=$(Fwd $boostPrefix);$(Fwd $ImageDepsPrefix)" `
        "-Dclang_PATH=$(Fwd $clang)" "-Dpython_PATH=$(Fwd $python)" `
        "-DCMAKE_INSTALL_PREFIX=$(Fwd $Prefix)" `
        -DMDL_ENABLE_GPU_BAKER=OFF -DMDL_ENABLE_CUDA_EXAMPLES=OFF `
        -DMDL_BUILD_SDK_EXAMPLES=OFF -DMDL_BUILD_CORE_EXAMPLES=OFF `
        -DMDL_ENABLE_D3D12_EXAMPLES=OFF -DMDL_ENABLE_OPENGL_EXAMPLES=OFF -DMDL_ENABLE_VULKAN_EXAMPLES=OFF `
        -DMDL_ENABLE_OPTIX7_EXAMPLES=OFF -DMDL_ENABLE_QT_EXAMPLES=OFF -DMDL_ENABLE_AXF_EXAMPLES=OFF `
        -DMDL_ENABLE_MATERIALX=OFF -DMDL_BUILD_ARNOLD_PLUGIN=OFF `
        -DMDL_BUILD_DOCUMENTATION=OFF -DMDL_ENABLE_UNIT_TESTS=OFF -DMDL_ENABLE_PYTHON_BINDINGS=OFF `
        -DMDL_BUILD_OPENIMAGEIO_PLUGIN=ON
}

# 5. Build and install.
Run "build MDL SDK ($Configuration)" {
    cmake --build $build --config $Configuration --parallel $Jobs
}
Run "install MDL SDK" { cmake --install $build --config $Configuration }

# The install tree has no license files; PrismRT's package script looks for them.
foreach ($n in @("LICENSE.md", "LICENSE_IMAGES.md")) {
    Copy-Item -LiteralPath (Join-Path $src $n) -Destination $Prefix -Force
}
# Boost's headers are compiled into the SDK's libraries.
$boostLicenses = Join-Path $Prefix "share\licenses\boost"
New-Item -ItemType Directory -Force -Path $boostLicenses | Out-Null
Copy-Item -LiteralPath (Join-Path $boostSrc "LICENSE_1_0.txt") -Destination $boostLicenses -Force
Copy-Item -LiteralPath (Join-Path $src "LICENSE_THIRD_PARTY.md") -Destination (Join-Path $Prefix "LICENSE_THIRDPARTY.md") -Force

# A prefix reused from a build with source changes kept them in <Prefix>\patches,
# whose hash goes into the keys of PrismRT's caches of generated code
# (cmake/PrismDeps.cmake): this build has none.
$patchOut = Join-Path $Prefix "patches"
if (Test-Path -LiteralPath $patchOut) { Remove-Item -LiteralPath $patchOut -Recurse -Force }

# 6. Guard: the point of this build is that nothing imports the CUDA driver.
# dumpbin.exe sits next to the linker the build used, which its CMake cache names: the
# Visual Studio that built the SDK, wherever it is installed (the Build Tools included).
$linker = Select-String -LiteralPath (Join-Path $build "CMakeCache.txt") -Pattern '^CMAKE_LINKER:FILEPATH=(.+)$' -ErrorAction SilentlyContinue |
    Select-Object -First 1
$dumpbin = if ($linker) {
    Get-Item -LiteralPath (Join-Path (Split-Path -Parent $linker.Matches[0].Groups[1].Value) "dumpbin.exe") -ErrorAction SilentlyContinue
}
if (-not $dumpbin) {
    throw "dumpbin.exe not found next to the build's linker (CMAKE_LINKER in $build\CMakeCache.txt); cannot verify the build has no nvcuda import."
}
$bad = @()
Get-ChildItem (Join-Path $Prefix "bin") -Include *.dll, *.exe -Recurse | ForEach-Object {
    $deps = & $dumpbin.FullName /dependents $_.FullName
    if ($deps -match 'nvcuda') { $bad += $_.Name }
}
if ($bad) { throw "nvcuda.dll is still imported by: $($bad -join ', ')" }
Get-ChildItem (Join-Path $Prefix "bin") | ForEach-Object { Write-Host ("{0,-28} {1,12:N0}" -f $_.Name, $_.Length) }
Write-Host ("MDL SDK $MdlTag built without CUDA in {0:N1} min -> $Prefix" -f $total.Elapsed.TotalMinutes)
