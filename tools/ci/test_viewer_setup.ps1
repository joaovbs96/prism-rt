<#
.SYNOPSIS
  Installs PrismRT Viewer's setup program, updates it and removes it, as a user does but without its windows.
.DESCRIPTION
  An older version, made here from a few small files, comes first: the new one has to replace it whole. The
  installed folder then passes the package's own checks (tools/package_viewer.py --check). At the end only what
  was there before may be left.
#>
param(
    [Parameter(Mandatory)][string]$Setup,
    [Parameter(Mandatory)][string]$Version,
    [Parameter(Mandatory)][string]$Folder
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$key = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\{B4B8FA6B-7875-4482-AB34-4C6A4C7B3C1A}_is1"
$classes = "HKCU:\Software\Classes"
$types = ".usda", ".usdc", ".usd", ".usdz", ".mtlx"
$shortcut = Join-Path ([Environment]::GetFolderPath("Programs")) "PrismRT Viewer.lnk"
$desktop = Join-Path ([Environment]::GetFolderPath("DesktopDirectory")) "PrismRT Viewer.lnk"
$program = Join-Path $Folder "PrismRT Viewer.exe"
$work = Join-Path ([IO.Path]::GetTempPath()) "viewer setup test"
New-Item -ItemType Directory $work | Out-Null

function Check([bool]$Condition, [string]$What) {
    if (-not $Condition) { throw "the viewer's setup program: $What" }
    Write-Host "ok: $What"
}

# The exit code of a setup program or an uninstaller. Its log is shown when it is not the expected one.
function Invoke-Silent([string]$File, [string[]]$Options) {
    $log = Join-Path $work "$([guid]::NewGuid()).log"
    $process = Start-Process $File -Wait -PassThru -ArgumentList (
        @("/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", "/LOG=`"$log`"") + $Options)
    if ($process.ExitCode -and (Test-Path -LiteralPath $log)) { Get-Content -LiteralPath $log -Tail 40 | Write-Host }
    return $process.ExitCode
}

function Install([string]$File, [string[]]$Options = @()) { return Invoke-Silent $File (@("/DIR=`"$Folder`"") + $Options) }

foreach ($place in $key, "$classes\.usda", "$classes\.mtlx", $Folder) {
    Check (-not (Test-Path -LiteralPath $place)) "this PC has no $place yet"
}
# A type that opens with another program, which has to stay so.
New-Item "$classes\.usda" -Value "Another.Program" | Out-Null

# An older version with a file that the new one does not have.
$old = Join-Path $work "old"
New-Item -ItemType Directory "$old\bin" | Out-Null
Set-Content -LiteralPath "$old\PrismRT Viewer.exe" "a program"
Set-Content -LiteralPath "$old\bin\old library.dll" "a library"
$compiler = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
& $compiler /Qp "/DPackage=$old" /DLabel=0.0.1 /DNumbers=0.0.1 "/O$work" /Fold-setup "$root\tools\package\viewer\setup.iss"
Check ($LASTEXITCODE -eq 0) "an older version is made"
# 160 characters, the first length that is refused.
$long = "$work\".PadRight(160, "x")
$code = Invoke-Silent "$work\old-setup.exe" @("/DIR=`"$long`"")
Check ($code -ne 0 -and -not (Test-Path -LiteralPath $long) -and -not (Test-Path -LiteralPath $key)) "a folder with a long path is refused"
Check ((Install "$work\old-setup.exe") -eq 0) "the older version is installed"
Check (Test-Path -LiteralPath "$Folder\bin\old library.dll") "the older version's files are there"
Set-Content -LiteralPath "$Folder\my file.txt" "of the user"

# A viewer that runs keeps its program open for reading.
$running = [IO.File]::Open($program, "Open", "Read", "Read")
try { $code = Install $Setup } finally { $running.Dispose() }
Check ($code -ne 0 -and (Test-Path -LiteralPath "$Folder\bin\old library.dll")) "a running viewer stops the update, which changes nothing"

foreach ($time in "over the older version", "over itself") {
    # The first time with the choices that a user finds, the second time with the desktop shortcut too.
    $withDesktop = $time -eq "over itself"
    [string[]]$options = @(if ($withDesktop) { "/TASKS=`"openwith,desktop`"" })
    Check ((Install $Setup $options) -eq 0) "it installs $time"
    Check (-not (Test-Path -LiteralPath "$Folder\bin\old library.dll")) "no file of the older version is left"
    Check (Test-Path -LiteralPath "$Folder\my file.txt") "the user's file stays"
    Check (@(Get-ChildItem -LiteralPath $Folder -Filter "unins*.exe").Count -eq 1) "there is one uninstaller"
    $entry = Get-ItemProperty -LiteralPath $key
    Check ($entry.DisplayName -eq "PrismRT Viewer" -and $entry.DisplayVersion -eq $Version -and $entry.Publisher -eq "PrismRT") "the entry in Windows' list of apps: name, version $Version, publisher"
    Check (($entry.DisplayIcon -replace '"|,0$') -eq $program) "the entry's icon"
    Check ((New-Object -ComObject WScript.Shell).CreateShortcut($shortcut).TargetPath -eq $program) "the Start menu entry"
    Check ((Test-Path -LiteralPath $desktop) -eq $withDesktop) "a desktop shortcut only by choice"
    foreach ($type in $types) {
        Check ((Get-Item -LiteralPath "$classes\$type\OpenWithProgids").Property -contains "PrismRTViewer.Scene") "$type is offered under Open with"
    }
    Check ((Get-Item -LiteralPath "$classes\.usda").GetValue("") -eq "Another.Program") ".usda keeps its program"
    Check ((Get-Item -LiteralPath "$classes\PrismRTViewer.Scene\shell\open\command").GetValue("") -eq "`"$program`" `"%1`"") "the command that opens a file"
    Check ((Get-Item -LiteralPath "$classes\PrismRTViewer.Scene\shell\open").GetValue("FriendlyAppName") -eq "PrismRT Viewer") "the name under Open with"
}
$said = & $program --version | Out-String
Check ($said -match "PrismRT Viewer \d") "the installed viewer starts: $said"
python -I "$root\tools\package_viewer.py" --check $Folder
Check ($LASTEXITCODE -eq 0) "the installed package is complete"

$uninstaller = (Get-ItemProperty -LiteralPath $key).UninstallString.Trim('"')
Check ((Invoke-Silent $uninstaller @()) -eq 0) "it is removed"
# The uninstaller deletes itself a moment after it has ended.
for ($i = 0; $i -lt 50 -and (Test-Path -LiteralPath $uninstaller); $i++) { Start-Sleep -Milliseconds 200 }
$left = @(Get-ChildItem -LiteralPath $Folder -Recurse -Force | ForEach-Object Name)
Check ("$left" -eq "my file.txt") "only the user's file is left: $left"
Check (-not (Test-Path -LiteralPath $key) -and -not (Test-Path -LiteralPath $shortcut) -and -not (Test-Path -LiteralPath $desktop)) "the entry and both shortcuts are gone"
Check (-not (Test-Path -LiteralPath "$classes\PrismRTViewer.Scene") -and -not (Test-Path -LiteralPath "$classes\.mtlx")) "its file types are gone"
Check ((Get-Item -LiteralPath "$classes\.usda").GetValue("") -eq "Another.Program") ".usda still has its program"
Check (-not (Test-Path -LiteralPath "$classes\.usda\OpenWithProgids")) ".usda no longer offers the viewer"
Remove-Item -LiteralPath "$classes\.usda" -Recurse
Write-Host "viewer setup: ok"
