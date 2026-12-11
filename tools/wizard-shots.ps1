param(
    [string]$ExePath = "",
    [string]$OutDir = "docs/wizard/baseline",
    [int]$Jobs = 6,
    [int]$DelayMs = 2200,
    # Lists also take one comma-separated string ("100,150"), as pwsh -File
    # and wizard-shots.sh pass them.
    [string[]]$Stages = @("3", "4", "5", "6"),
    [string[]]$Scales = @("100", "150", "200"),
    [string[]]$Themes = @("forest-day", "forest-dusk", "forest-night", "ocean-day", "ocean-dusk", "ocean-night", "christmas", "new-year", "valentine", "halloween"),
    [string[]]$Sizes = @("900x640", "1280x800", "maximized"),
    # "offscreen" renders without showing windows (Qt's qoffscreen plugin,
    # found through the build's CMAKE_PREFIX_PATH or -QtDir); "windows"
    # shows each window on the desktop. "maximized" is the primary
    # screen's working area either way.
    [ValidateSet("offscreen", "windows")]
    [string]$Platform = "offscreen",
    [string]$QtDir = ""
)

$ErrorActionPreference = "Stop"
function Split-List([string[]]$Values) {
    @($Values | ForEach-Object { $_ -split "," } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
}
$Stages = @(Split-List $Stages | ForEach-Object { [int]$_ })
$Scales = @(Split-List $Scales | ForEach-Object { [int]$_ })
$Themes = Split-List $Themes
$Sizes = Split-List $Sizes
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

$pluginPath = ""
if ($Platform -eq "offscreen") {
    if (-not $QtDir) {
        # <build>/app/<Config>/Whatagram.exe -> <build>/CMakeCache.txt
        $buildDir = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $ExePath))
        $cache = Join-Path $buildDir "CMakeCache.txt"
        if (Test-Path $cache) {
            $line = Select-String -Path $cache -Pattern "^CMAKE_PREFIX_PATH:[^=]*=(.+)$" | Select-Object -First 1
            if ($line) { $QtDir = $line.Matches[0].Groups[1].Value.Split(";")[0] }
        }
    }
    if ($QtDir) { $pluginPath = Join-Path $QtDir "plugins/platforms" }
    if (-not $pluginPath -or -not (Test-Path (Join-Path $pluginPath "qoffscreen.dll"))) {
        throw "qoffscreen.dll not found. Pass -QtDir (the Qt install) or -Platform windows."
    }
}

if (-not [System.IO.Path]::IsPathRooted($OutDir)) {
    $OutDir = Join-Path $RepoRoot $OutDir
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

Add-Type -AssemblyName System.Windows.Forms
$wa = [System.Windows.Forms.Screen]::PrimaryScreen.WorkingArea
$maxSize = "$($wa.Width)x$($wa.Height)"

# Window::Theme::Kind values from app/SourceFiles/window/theme.h
# Festive ones are a base theme plus a custom season with its theme on.
$themeMap = @{
    "ocean-day"    = @{ id = 0; season = "" }
    "ocean-night"  = @{ id = 1; season = "" }
    "forest-night" = @{ id = 2; season = "" }
    "forest-dusk"  = @{ id = 3; season = "" }
    "forest-day"   = @{ id = 4; season = "" }
    "ocean-dusk"   = @{ id = 5; season = "" }
    "christmas"    = @{ id = 3; season = "christmas" }
    "new-year"     = @{ id = 3; season = "new_year" }
    "valentine"    = @{ id = 3; season = "valentine" }
    "halloween"    = @{ id = 3; season = "halloween" }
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
    param($WorkerId, $Bucket, $ExePath, $WorkRoot, $DelayMs, $ThemeMap, $PluginPath)
    $dataDir = Join-Path $WorkRoot "w$WorkerId"
    New-Item -ItemType Directory -Force -Path $dataDir | Out-Null
    $env:WHATAGRAM_DEBUG_HOOKS = "1"
    $env:WHATAGRAM_OFFLINE = "1"
    $env:WHATAGRAM_DATA_DIR = $dataDir
    if ($PluginPath) {
        $env:QT_QPA_PLATFORM = "offscreen"
        $env:QT_QPA_PLATFORM_PLUGIN_PATH = $PluginPath
    }

    foreach ($item in $Bucket) {
        $t = $ThemeMap[$item.Theme]
        $seasonalBlock = if ($t.season) {
            "[seasonal]`r`nmode=1`r`ncustom=$($t.season)`r`nchristmas_theme=true"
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
    $jobObjs += Start-Job -ScriptBlock $scriptBlock -ArgumentList $w, $buckets[$w], $ExePath, $workRoot, $DelayMs, $themeMap, $pluginPath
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
