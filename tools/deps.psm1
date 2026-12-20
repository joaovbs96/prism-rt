<#
.SYNOPSIS
  Reads tools/deps.json, the single list of PrismRT dependency versions.

.EXAMPLE
  Import-Module ./tools/deps.psm1
  (Get-PrismDeps).openusd.tag          # v26.08
  Get-PrismCacheKey -Stack images      # images-oiio3.1.14.0-ocio-2.6.0-...-<script hash>
  Get-PrismCacheKey -Stack usd         # usd-26.08-osd-3.6.1-...-ocio-2.6.0-...-<script hash>
  Get-PrismCacheKey -Stack mdl         # mdl-2026.0.2-nocuda-clang-...-<script hash>
  Get-PrismCacheKey -Stack oidn        # oidn-2.5.1-ispc-1.30.0-tbb-2022.2.0-...-<script hash>
  Get-PrismImageDepVersion opencolorio # 2.6.0
#>
$script:DepsJson = Join-Path $PSScriptRoot "deps.json"
$script:RepoRoot = Split-Path -Parent $PSScriptRoot

function Get-PrismDeps {
    param([string] $Path = $script:DepsJson)
    return Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json
}

# The version of one of the image libraries (image_deps.packages).
function Get-PrismImageDepVersion {
    param([Parameter(Mandatory)] [string] $Name)
    $package = (Get-PrismDeps).image_deps.packages | Where-Object { $_.name -eq $Name }
    if (-not $package) { throw "tools/deps.json has no image library $Name" }
    return $package.version
}

# The major.minor version of a Python interpreter, and the suffix its builds
# add to prefix and work-folder names: "" for deps.json's version (the
# default), "-py312" for 3.12, so a build for another Python never
# overwrites the stack in use.
# python.exe of an install root (or of a venv: Scripts\python.exe); throws when there is none.
function Get-PrismPythonExe {
    param([Parameter(Mandatory)] [string] $PythonRoot)
    foreach ($relative in @("python.exe", "Scripts\python.exe")) {
        $exe = Join-Path $PythonRoot $relative
        if (Test-Path -LiteralPath $exe) { return $exe }
    }
    throw "python.exe not found in $PythonRoot"
}

function Get-PrismPythonInfo {
    param([Parameter(Mandatory)] [string] $PythonExe)
    $version = (& $PythonExe -c "import sys; print('%d.%d' % sys.version_info[:2])")
    if ($LASTEXITCODE -or -not $version) { throw "Cannot run $PythonExe" }
    $version = "$version".Trim()
    $suffix = if ($version -eq (Get-PrismDeps).python.version) { "" } else { "-py" + $version.Replace(".", "") }
    return [pscustomobject]@{ Version = $version; Suffix = $suffix }
}

# "name==version" for each pip package, in a stable order.
function Get-PrismPipRequirements {
    param([string[]] $Only = @())
    $packages = (Get-PrismDeps).python.packages
    $names = $packages.PSObject.Properties.Name | Sort-Object
    if ($Only.Count) { $names = $names | Where-Object { $Only -contains $_ } }
    return @($names | ForEach-Object { "$_==$($packages.$_)" })
}

# Hash of the files that shape a cache entry. Line endings are normalised so a
# local checkout and the CI runner produce the same key.
function Get-PrismFilesHash {
    param([Parameter(Mandatory)] [string[]] $Files)
    $sha = [Security.Cryptography.SHA256]::Create()
    $all = New-Object System.Collections.Generic.List[byte]
    foreach ($file in $Files) {
        $text = [IO.File]::ReadAllText((Join-Path $script:RepoRoot $file)) -replace "`r`n", "`n"
        $all.AddRange([Text.Encoding]::UTF8.GetBytes("$file`n$text`n"))
    }
    $hash = $sha.ComputeHash($all.ToArray())
    return (($hash | ForEach-Object { $_.ToString("x2") }) -join "").Substring(0, 16)
}

<#
  Cache key of a CI-built dependency stack: the versions that go into it, the
  stack revision (bump it to force a rebuild), the runner image, a hash of
  the scripts that build it and, for a stack that links another CI-built
  stack, a hash of that stack's key: a rebuilt image-libraries prefix (a new
  package list or build script) rebuilds OpenUSD, the wheels' OpenUSD and
  the MDL SDK, which link it, and a rebuilt OpenUSD stack rebuilds the
  wheels' OpenUSD, which links its OpenSubdiv and MaterialX.
#>
function Get-PrismCacheKey {
    param(
        [Parameter(Mandatory)] [ValidateSet("images", "usd", "usd-wheel", "mdl", "oidn")] [string] $Stack,
        [string] $Platform = $(if ($env:ImageOS) { $env:ImageOS } else { "local" })
    )
    $d = Get-PrismDeps
    $links = @()
    switch ($Stack) {
        "images" {
            $files = @("tools/build_image_deps_windows.ps1")
            $list = ((Get-PrismDeps).image_deps.packages | ForEach-Object { "$($_.name)=$($_.version)=$($_.sha512)" }) -join ";"
            $listHash = ([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($list))) -replace "-", "").Substring(0, 16).ToLower()
            $parts = @("images-oiio$(Get-PrismImageDepVersion openimageio)", "ocio-$(Get-PrismImageDepVersion opencolorio)", "pkgs-$listHash")
        }
        "usd" {
            # OpenUSD links the image libraries' OpenColorIO (PRISM_IMAGE_DEPS_PREFIX).
            $files = @("tools/ci/build_usd_stack.ps1", "tools/ci/fetch_prebuilt.ps1")
            $usd = "usd-$($d.openusd.version)"
            $parts = @($usd, "osd-$($d.opensubdiv.version)",
                "mtlx-$($d.materialx.version)", "tbb-$($d.onetbb.version)",
                "ocio-$(Get-PrismImageDepVersion opencolorio)",
                "py$($d.python.version)", ("pip-" + ((Get-PrismPipRequirements) -join "_").Replace("==", "")))
            $links = @("images")
        }
        "usd-wheel" {
            # The wheels' OpenUSD: no GPU support and no Python, against the usd stack's
            # OpenSubdiv and MaterialX (tools/ci/build_usd_stack.ps1 -UsdOnly -NoGpu -NoPython).
            $files = @("tools/ci/build_usd_stack.ps1", "tools/ci/fetch_prebuilt.ps1")
            $parts = @("usd-$($d.openusd.version)-nogpu-nopython", "osd-$($d.opensubdiv.version)",
                "mtlx-$($d.materialx.version)", "tbb-$($d.onetbb.version)",
                "ocio-$(Get-PrismImageDepVersion opencolorio)")
            $links = @("images", "usd")
        }
        "oidn" {
            $files = @("tools/ci/build_oidn.ps1")
            $parts = @("oidn-$($d.oidn.version)", "ispc-$($d.oidn.ispc)", "tbb-$($d.onetbb.version)")
        }
        "mdl" {
            # The image plugin links the image libraries' OpenImageIO.
            $files = @("tools/ci/build_mdl_sdk.ps1")
            $parts = @("mdl-$($d.mdl_sdk.tag)", "nocuda", "clang-$($d.mdl_sdk.clang)",
                "boost-$($d.mdl_sdk.boost.version)", "oiio-$(Get-PrismImageDepVersion openimageio)")
            $links = @("images")
        }
    }
    $parts += @("r$($d.stack_revision)", $Platform, (Get-PrismFilesHash $files))
    if ($links) {
        $linked = ($links | ForEach-Object { "$_=$(Get-PrismCacheKey -Stack $_ -Platform $Platform)" }) -join "`n"
        $linkedHash = [Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($linked))
        $parts += "on-" + (($linkedHash | ForEach-Object { $_.ToString("x2") }) -join "").Substring(0, 16)
    }
    return ($parts -join "-")
}

# Keeps the build machine's folders out of what a Windows dependency build produces. Compiler:
# /d1trimfile drops the work folder from __FILE__ (cl.exe takes the options of CL before its command
# line). Linker: /PDBALTPATH names the PDB by file name only (link.exe takes the options of LINK; %_PDB%
# is expanded by the linker, not by the shell). clang (the MDL SDK's bitcode) reads
# CCC_OVERRIDE_OPTIONS, which adds -ffile-prefix-map to every invocation of the driver.
function Set-PrismBuildPathTrim {
    param([Parameter(Mandatory)] [string] $WorkDir)
    $root = [IO.Path]::GetFullPath($WorkDir).TrimEnd('\')
    $env:CL = ("/d1trimfile:{0}\ {1}" -f $root, $env:CL).Trim()
    $env:LINK = ("/PDBALTPATH:%_PDB% {0}" -f $env:LINK).Trim()
    $env:CCC_OVERRIDE_OPTIONS = ("+-ffile-prefix-map={0}=. +-ffile-prefix-map={1}=." -f $root.Replace('\', '/'), $root)
}

# MSVC compiles the files of each project in parallel (/MP), on top of the
# projects that MSBuild runs in parallel (--parallel). cl.exe appends _CL_
# after the project's own options, so this turns /MP on for projects that do
# not add it and caps the ones that add a bare /MP (one compiler per core).
# Ninja runs one compiler per file and is parallel per file without it.
function Set-PrismParallelCompile {
    param([int] $Jobs = 0)
    $env:_CL_ = if ($Jobs -gt 0) { "/MP$Jobs" } else { "/MP" }
}

# Runs a script block again when it throws, with exponential backoff (5, 10,
# 20 s ...): for downloads and clones, which fail on the network now and then.
# A native command's block must throw on a non-zero $LASTEXITCODE.
function Invoke-PrismRetry {
    param(
        [Parameter(Mandatory)] [string] $What,
        [Parameter(Mandatory)] [scriptblock] $Script,
        [int] $Attempts = 4,
        [int] $DelaySeconds = 5,
        # A retry is also noted in the step summary (a dependency build that
        # passed on its second try must show in the run).
        [string] $SummaryTitle = ""
    )
    for ($attempt = 1; ; $attempt++) {
        try { & $Script; return } catch {
            if ($attempt -ge $Attempts) { throw }
            $wait = $DelaySeconds * [math]::Pow(2, $attempt - 1)
            Write-Host "::warning::$What failed (attempt $attempt of $Attempts): $($_.Exception.Message); retrying in $wait s"
            if ($SummaryTitle -and $env:GITHUB_STEP_SUMMARY) {
                Add-Content -LiteralPath $env:GITHUB_STEP_SUMMARY -Value "- **${SummaryTitle}**: attempt $attempt of $Attempts failed; retried"
            }
            Start-Sleep -Seconds $wait
        }
    }
}

# Downloads a file with retries. -UseBasicParsing is the only option that
# Windows PowerShell 5.1 and PowerShell 7 share.
function Save-PrismDownload {
    param([Parameter(Mandatory)] [string] $Uri, [Parameter(Mandatory)] [string] $OutFile)
    # Progress output makes Windows PowerShell 5.1 download many times slower.
    $ProgressPreference = "SilentlyContinue"
    Invoke-PrismRetry "download of $Uri" { Invoke-WebRequest -Uri $Uri -OutFile $OutFile -UseBasicParsing }
}

Export-ModuleMember -Function Invoke-PrismRetry, Save-PrismDownload, Get-PrismDeps, Get-PrismImageDepVersion, Get-PrismPythonExe, Get-PrismPythonInfo, Get-PrismPipRequirements, Get-PrismFilesHash, Get-PrismCacheKey, Set-PrismBuildPathTrim, Set-PrismParallelCompile
