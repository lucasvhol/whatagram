param(
    [string]$ExePath = "",
    [string]$OutDir = "docs/wizard/baseline",
    [int]$Jobs = 6,
    [int]$DelayMs = 2200,
    [int[]]$Stages = @(3, 4, 5, 6),
    [int[]]$Scales = @(100, 150, 200),
    [string[]]$Themes = @("forest-day", "forest-dusk", "forest-night", "ocean-day", "ocean-night", "christmas"),
    [string[]]$Sizes = @("1280x800", "maximized")
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
if (-not $ExePath) {
    $candidates = @(
        (Join-Path $RepoRoot "out/build/app/RelWithDebInfo/Whatagram.exe"),
        (Join-Path $RepoRoot "out/build/app/Release/Whatagram.exe")
    )
    $ExePath = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
}
if (-not $ExePath -or -not (Test-Path $ExePath)) {
    throw "Whatagram.exe not found. Pass -ExePath."
}
$ExePath = (Resolve-Path $ExePath).Path

if (-not [System.IO.Path]::IsPathRooted($OutDir)) {
    $OutDir = Join-Path $RepoRoot $OutDir
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

Add-Type -AssemblyName System.Windows.Forms
$wa = [System.Windows.Forms.Screen]::PrimaryScreen.WorkingArea
$maxSize = "$($wa.Width)x$($wa.Height)"

# Window::Theme::Kind values from app/SourceFiles/window/theme.h
$themeMap = @{
    "ocean-day"    = @{ id = 0; christmas = $false }
    "ocean-night"  = @{ id = 1; christmas = $false }
    "forest-night" = @{ id = 2; christmas = $false }
    "forest-dusk"  = @{ id = 3; christmas = $false }
    "forest-day"   = @{ id = 4; christmas = $false }
    "christmas"    = @{ id = 3; christmas = $true  }
}

function Write-WizardSettings {
    param([string]$DataDir, [string]$ThemeKey, [int]$Scale)
    New-Item -ItemType Directory -Force -Path $DataDir | Out-Null
    $t = $themeMap[$ThemeKey]
    $seasonalBlock = if ($t.christmas) {
        @"
[seasonal]
mode=1
custom=christmas
christmas_theme=true
"@
    } else {
        @"
[seasonal]
mode=2
christmas_theme=false
"@
    }
    $ini = @"
[ui]
scale=$Scale
theme=$($t.id)
whatsapp_theme_offered=true

$seasonalBlock
"@
    Set-Content -Path (Join-Path $DataDir "settings.ini") -Value $ini -Encoding Ascii
}

$tasks = New-Object System.Collections.Generic.List[object]
foreach ($theme in $Themes) {
    if (-not $themeMap.ContainsKey($theme)) {
        throw "Unknown theme key: $theme"
    }
    foreach ($scale in $Scales) {
        foreach ($sizeKey in $Sizes) {
            $winSize = if ($sizeKey -eq "maximized") { $maxSize } else { $sizeKey }
            foreach ($stage in $Stages) {
                $name = "step${stage}_${theme}_s${scale}_${sizeKey}.png"
                $tasks.Add([pscustomobject]@{
                    Theme   = $theme
                    Scale   = $scale
                    SizeKey = $sizeKey
                    WinSize = $winSize
                    Stage   = $stage
                    OutFile = (Join-Path $OutDir $name)
                })
            }
        }
    }
}

$workRoot = Join-Path $RepoRoot "out/wizard-shots-tmp"
if (Test-Path $workRoot) {
    Remove-Item -Recurse -Force $workRoot
}
New-Item -ItemType Directory -Force -Path $workRoot | Out-Null

$workerCount = [Math]::Max(1, [Math]::Min($Jobs, $tasks.Count))
$buckets = New-Object System.Collections.Generic.List[object]
for ($w = 0; $w -lt $workerCount; $w++) {
    $buckets.Add((New-Object System.Collections.Generic.List[object]))
}
for ($i = 0; $i -lt $tasks.Count; $i++) {
    $buckets[$i % $workerCount].Add($tasks[$i])
}

Write-Host "Capturing $($tasks.Count) wizard screenshots to $OutDir using $workerCount worker(s)..."

$scriptBlock = {
    param($WorkerId, $Bucket, $ExePath, $WorkRoot, $DelayMs, $ThemeMap)
    $dataDir = Join-Path $WorkRoot "w$WorkerId"
    New-Item -ItemType Directory -Force -Path $dataDir | Out-Null
    $env:WHATAGRAM_DEBUG_HOOKS = "1"
    $env:WHATAGRAM_OFFLINE = "1"
    $env:WHATAGRAM_DATA_DIR = $dataDir

    foreach ($item in $Bucket) {
        $t = $ThemeMap[$item.Theme]
        $seasonalBlock = if ($t.christmas) {
            "[seasonal]`r`nmode=1`r`ncustom=christmas`r`nchristmas_theme=true"
        } else {
            "[seasonal]`r`nmode=2`r`nchristmas_theme=false"
        }
        $ini = "[ui]`r`nscale=$($item.Scale)`r`ntheme=$($t.id)`r`nwhatsapp_theme_offered=true`r`n`r`n$seasonalBlock`r`n"
        Set-Content -Path (Join-Path $dataDir "settings.ini") -Value $ini -Encoding Ascii

        $args = @(
            "--window-size", $item.WinSize,
            "--onboarding-step", "$($item.Stage)",
            "--screenshot", $item.OutFile, "$DelayMs"
        )
        $p = Start-Process -FilePath $ExePath -ArgumentList $args -Wait -PassThru
        if ($p.ExitCode -ne 0 -or -not (Test-Path $item.OutFile)) {
            throw "Failed on $($item.OutFile) (exit $($p.ExitCode))"
        }
    }
}

$jobObjs = @()
for ($w = 0; $w -lt $workerCount; $w++) {
    $jobObjs += Start-Job -ScriptBlock $scriptBlock -ArgumentList $w, $buckets[$w], $ExePath, $workRoot, $DelayMs, $themeMap
}

$jobObjs | Wait-Job | Out-Null
$failed = $false
foreach ($j in $jobObjs) {
    if ($j.State -ne "Completed") {
        $failed = $true
        Receive-Job $j -ErrorAction Continue
    }
    Remove-Job $j
}
Remove-Item -Recurse -Force $workRoot -ErrorAction SilentlyContinue

if ($failed) {
    throw "One or more screenshot workers failed."
}

$count = (Get-ChildItem -Path $OutDir -Filter "*.png").Count
Write-Host "Done: $count PNGs in $OutDir"
