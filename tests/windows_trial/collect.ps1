# Collects what is needed to look into a problem, for the test in WINDOWS_TEST.md.
#   powershell -ExecutionPolicy Bypass -File collect.ps1
# Writes one new folder on the desktop. It sends nothing and changes nothing else on the PC.
# User, computer and domain names, e-mail addresses and card numbers are taken out of every text. It reads no serial numbers.
param([string]$Root = "$env:SystemDrive\prism-test")
$ErrorActionPreference = "Continue"

$out = Join-Path ([Environment]::GetFolderPath("DesktopDirectory")) ("PrismRT-test-" + (Get-Date -Format "yyyyMMdd-HHmmss"))
New-Item -ItemType Directory -Path $out | Out-Null

$names = @($env:USERNAME, $env:COMPUTERNAME, $env:USERDOMAIN, $env:USERDNSDOMAIN)
try {
    $names += Get-CimInstance Win32_UserAccount -Filter "LocalAccount=True" -ErrorAction Stop |
        Where-Object { $_.Name -eq $env:USERNAME } | ForEach-Object { $_.FullName }
} catch { }
$names = @($names | Where-Object { $_ -and $_.Length -ge 2 } | Select-Object -Unique | Sort-Object Length -Descending)

function Hide([string]$Text) {
    $options = [Text.RegularExpressions.RegexOptions]::IgnoreCase
    $Text = [regex]::Replace($Text, '[a-z]:[\\/]+Users[\\/]+[^\\/:*?"<>|\r\n]+', '%USERPROFILE%', $options)
    foreach ($name in $names) {
        foreach ($form in @($name, [uri]::EscapeDataString($name)) | Select-Object -Unique) {
            $Text = [regex]::Replace($Text, '(?<!\w)' + [regex]::Escape($form) + '(?!\w)', '<name>', $options)
        }
    }
    $Text = [regex]::Replace($Text, '[\w.+-]+@[\w-]+\.[\w.-]+', '<address>', $options)
    return [regex]::Replace($Text, 'GPU-[0-9a-f-]{20,}', '<card>', $options)
}

$report = New-Object System.Collections.Generic.List[string]
function Section([string]$Title, [scriptblock]$Read) {
    $report.Add("")
    $report.Add("== $Title ==")
    try { $text = (& $Read | Out-String -Width 200).Trim() } catch { $text = "not read: $($_.Exception.Message)" }
    if (-not $text) { $text = "nothing" }
    $report.Add($text)
}

Section "Windows" {
    Get-CimInstance Win32_OperatingSystem | Format-List Caption, Version, BuildNumber, OSArchitecture
}
Section "Processor and memory" {
    Get-CimInstance Win32_Processor | Format-List Name, NumberOfCores, NumberOfLogicalProcessors
    "Memory (GB): " + [math]::Round((Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory / 1GB)
    "Laptop battery: " + [bool](Get-CimInstance Win32_Battery)
}
Section "Graphics cards" {
    Get-CimInstance Win32_VideoController |
        Format-List Name, DriverVersion, DriverDate, CurrentHorizontalResolution, CurrentVerticalResolution, Status
}
Section "NVIDIA driver" {
    if (Get-Command nvidia-smi -ErrorAction SilentlyContinue) {
        & nvidia-smi --query-gpu=name,driver_version,memory.total --format=csv
    }
}
Section "Smart App Control (0 off, 1 on, 2 evaluation)" {
    (Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Control\CI\Policy" -ErrorAction Stop).VerifiedAndReputablePolicyState
}
Section "Installed viewer" {
    Get-ItemProperty "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\{B4B8FA6B-7875-4482-AB34-4C6A4C7B3C1A}_is1" `
        -ErrorAction SilentlyContinue | Format-List DisplayName, DisplayVersion
}
Section "Test folder" {
    Get-ChildItem -LiteralPath $Root -ErrorAction Stop | Format-Table Name, Length
    foreach ($folder in Get-ChildItem -LiteralPath $Root -Directory) {
        $version = Join-Path $folder.FullName "VERSION.txt"
        if (Test-Path -LiteralPath $version) { "$($folder.Name):"; Get-Content -LiteralPath $version -TotalCount 5 }
    }
}
Section "Names of the PrismRT settings in the environment" {
    Get-ChildItem Env: | Where-Object { $_.Name -like "PRISM_*" -or $_.Name -like "VK_*" -or $_.Name -eq "OCIO" } |
        ForEach-Object { $_.Name }
}
# Only the time and the number of an event: its text can hold names.
Section "Graphics driver events of the last two days" {
    Get-WinEvent -FilterHashtable @{ LogName = "System"; StartTime = (Get-Date).AddDays(-2) } -ErrorAction SilentlyContinue |
        Where-Object { $_.ProviderName -in "Display", "nvlddmkm", "amdkmdag", "igfx" } | Select-Object -First 50 |
        Format-Table TimeCreated, ProviderName, Id
}
Section "Crashes of the last two days (program, module, code)" {
    Get-WinEvent -FilterHashtable @{ LogName = "Application"; ProviderName = "Application Error"; Id = 1000
                                     StartTime = (Get-Date).AddDays(-2) } -ErrorAction SilentlyContinue |
        Where-Object { $_.Properties.Count -gt 6 -and $_.Properties[0].Value -match "prism|hydra_viewport" } |
        ForEach-Object { "$($_.TimeCreated)  $($_.Properties[0].Value)  $($_.Properties[3].Value)  $($_.Properties[6].Value)" }
}
Hide ($report -join "`r`n") | Set-Content -LiteralPath (Join-Path $out "computer.txt") -Encoding UTF8

# The viewer keeps the logs of runs with an error. The self-test writes its report where it was started.
$files = @()
$logs = Join-Path $env:TEMP "prismrt-viewer"
if (Test-Path -LiteralPath $logs) { $files += Get-ChildItem -LiteralPath $logs -Recurse -File -Filter "*.log" }
foreach ($place in $Root, $env:TEMP) {
    if (Test-Path -LiteralPath $place) {
        $files += Get-ChildItem -Path (Join-Path $place "prismrt-self-test-*.txt") -File -ErrorAction SilentlyContinue
        $files += Get-ChildItem -Path (Join-Path $place "*\prismrt-self-test-*.txt") -File -ErrorAction SilentlyContinue
    }
}
$number = 0
foreach ($file in $files | Sort-Object LastWriteTime -Descending | Select-Object -First 30) {
    $number++
    try {
        $text = (Get-Content -LiteralPath $file.FullName -Encoding UTF8 -Tail 5000 -ErrorAction Stop) -join "`r`n"
        Hide $text | Set-Content -LiteralPath (Join-Path $out ("{0:00}-{1}" -f $number, (Hide $file.Name))) -Encoding UTF8
    } catch { Write-Host "Not copied: $($file.Name)" }
}

# The folders of fast_path.bat: its table, its logs and its pictures, which show only our sample.
$folders = @(Get-ChildItem -Path (Join-Path $Root "fast-path-*") -Directory -ErrorAction SilentlyContinue |
    Sort-Object LastWriteTime -Descending | Select-Object -First 5)
foreach ($folder in $folders) {
    foreach ($file in Get-ChildItem -LiteralPath $folder.FullName -Recurse -File | Where-Object { $_.Extension -in ".txt", ".json", ".png" }) {
        $place = Join-Path $out (Join-Path $folder.Name $file.FullName.Substring($folder.FullName.Length + 1))
        New-Item -ItemType Directory -Path (Split-Path $place) -Force | Out-Null
        try {
            if ($file.Extension -eq ".png") {
                Copy-Item -LiteralPath $file.FullName -Destination $place -ErrorAction Stop
            } else {
                $text = (Get-Content -LiteralPath $file.FullName -Encoding UTF8 -Tail 5000 -ErrorAction Stop) -join "`r`n"
                Hide $text | Set-Content -LiteralPath $place -Encoding UTF8
            }
        } catch { Write-Host "Not copied: $($folder.Name)\$($file.Name)" }
    }
}

Write-Host "Done: $number logs, $($folders.Count) folders of fast_path.bat and computer.txt are in"
Write-Host "  $out"
Write-Host "Nothing was sent. Look into the folder before you send it."
if ($out -match "OneDrive") { Write-Host "Your desktop is in OneDrive: OneDrive copies this folder to your own account." }
