# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds Whatagram's release: dist\Whatagram-<version>\ (the app and what
# it needs), a portable zip, and the Windows installer (Inno Setup 6 with
# per-user / admin selection, or WiX Toolset v3 MSI fallback).
#
#   pwsh installer/build-installer.ps1 [-Build out\build\app\RelWithDebInfo]

param(
    [string]$Version,
    [string]$Build = "out\build\app\RelWithDebInfo"
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

function Find-Iscc {
    $cmd = Get-Command "ISCC.exe" -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    foreach ($dir in @(
        "$env:LocalAppData\Programs\Inno Setup 6",
        "${env:ProgramFiles(x86)}\Inno Setup 6",
        "${env:ProgramFiles}\Inno Setup 6"
    )) {
        if ($dir -and (Test-Path "$dir\ISCC.exe")) { return "$dir\ISCC.exe" }
    }
    return $null
}

function Find-Wix([string]$tool) {
    $cmd = Get-Command $tool -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    foreach ($dir in @("$env:WIX\bin", "${env:ProgramFiles(x86)}\WiX Toolset v3.14\bin", "${env:ProgramFiles(x86)}\WiX Toolset v3.11\bin")) {
        if ($dir -and (Test-Path "$dir\$tool.exe")) { return "$dir\$tool.exe" }
    }
    throw "Neither Inno Setup 6 (ISCC.exe) nor WiX Toolset v3 ($tool.exe) was found."
}

$buildDir = (Resolve-Path -LiteralPath $Build).Path
$exe = Get-Item -LiteralPath (Join-Path $buildDir "Whatagram.exe")
$versionInfo = $exe.VersionInfo
$builtVersion = "$($versionInfo.ProductMajorPart).$($versionInfo.ProductMinorPart).$($versionInfo.ProductBuildPart)"
if ($versionInfo.ProductName -ne "Whatagram" -or $builtVersion -eq "0.0.0") {
    throw "Whatagram.exe is missing its product metadata."
}
if ($Version -and $Version -ne $builtVersion) {
    throw "Requested version $Version does not match Whatagram.exe ($builtVersion)."
}
$Version = $builtVersion
$plugins = @("generic", "iconengines", "imageformats", "multimedia",
    "networkinformation", "platforms", "styles", "tls")
foreach ($file in @("Qt6Core.dll", "platforms\qwindows.dll", "imageformats\qico.dll")) {
    if (-not (Test-Path -LiteralPath (Join-Path $buildDir $file) -PathType Leaf)) {
        throw "Missing deployed runtime file: $file"
    }
}

# Copy the deployed runtime and the public notices. Build and test artifacts
# can share the build directory but are outside this package's file list.
$distRoot = (New-Item -ItemType Directory -Force (Join-Path $root "dist")).FullName
if ($distRoot -ne (Join-Path $root "dist") -or
    (Get-Item -LiteralPath $distRoot).Attributes.HasFlag([IO.FileAttributes]::ReparsePoint)) {
    throw "The distribution directory must be local to the checkout."
}
$dist = Join-Path $distRoot "Whatagram-$Version"
if (Test-Path -LiteralPath $dist) {
    $existing = Get-Item -LiteralPath $dist -Force
    if ($existing.FullName -ne $dist -or $existing.Attributes.HasFlag([IO.FileAttributes]::ReparsePoint)) {
        throw "Unexpected distribution path: $dist"
    }
    Remove-Item -LiteralPath $dist -Recurse -Force
}
New-Item -ItemType Directory -Force $dist | Out-Null
Copy-Item -LiteralPath $exe.FullName -Destination $dist
Get-ChildItem -LiteralPath $buildDir -File -Filter "*.dll" |
    Where-Object { $_.Name -ne "Qt6Test.dll" } |
    ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $dist }
foreach ($plugin in $plugins) {
    $from = Join-Path $buildDir $plugin
    if (Test-Path -LiteralPath $from -PathType Container) {
        $to = (New-Item -ItemType Directory (Join-Path $dist $plugin)).FullName
        Get-ChildItem -LiteralPath $from -File -Filter "*.dll" |
            ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $to }
    }
}
Copy-Item LICENSE (Join-Path $dist "LICENSE.txt")
Copy-Item docs\THIRD_PARTY.md (Join-Path $dist "THIRD_PARTY.md")

$zip = Join-Path $root "dist\Whatagram-$Version-x64.zip"
Compress-Archive -LiteralPath $dist -DestinationPath $zip -CompressionLevel Optimal -Force

$iscc = Find-Iscc
if ($iscc) {
    & $iscc "/DMyAppVersion=$Version" "/DMySourceDir=$dist" (Join-Path $PSScriptRoot "whatagram.iss")
    if ($LASTEXITCODE) { throw "ISCC failed" }
    $setup = Join-Path $root "dist\Whatagram-$Version-x64-Setup.exe"
    Get-Item $setup, $zip | Select-Object Name, @{ n = "MB"; e = { "{0:N1}" -f ($_.Length / 1MB) } }
    exit 0
}

$heat = Find-Wix "heat"
$candle = Find-Wix "candle"
$light = Find-Wix "light"

# The license page wants RTF: the GPL's text, as plain paragraphs.
$work = Join-Path $root "out\installer"
New-Item -ItemType Directory -Force $work | Out-Null
# (.NET replacement text is literal but for '$': '\\' doubles each backslash.)
$text = (Get-Content LICENSE -Raw) -replace '\\', '\\' -replace '\{', '\{' -replace '\}', '\}'
$rtf = "{\rtf1\ansi\deff0{\fonttbl{\f0 Segoe UI;}}\fs18 " + ($text -replace "`r?`n", "\par ") + "}"
Set-Content (Join-Path $work "license.rtf") $rtf -Encoding ascii

# Harvest the app's files, compile and link.
& $heat dir $dist -nologo -cg AppFiles -dr INSTALLFOLDER -gg -g1 -srd -sfrag -sreg -scom `
    -var var.SourceDir -out (Join-Path $work "files.wxs")
if ($LASTEXITCODE) { throw "heat failed" }
& $candle -nologo -arch x64 -ext WixUtilExtension `
    "-dVersion=$Version" "-dSourceDir=$dist" `
    "-dIconFile=$root\app\Resources\whatagram.ico" "-dLicenseRtf=$work\license.rtf" `
    -out "$work\" (Join-Path $PSScriptRoot "whatagram.wxs") (Join-Path $work "files.wxs")
if ($LASTEXITCODE) { throw "candle failed" }
$msi = Join-Path $root "dist\Whatagram-$Version-x64.msi"
& $light -nologo -ext WixUIExtension -ext WixUtilExtension -spdb `
    -sice:ICE38 -sice:ICE64 -sice:ICE91 `
    -out $msi "$work\whatagram.wixobj" "$work\files.wixobj"
if ($LASTEXITCODE) { throw "light failed" }

Get-Item $msi, $zip | Select-Object Name, @{ n = "MB"; e = { "{0:N1}" -f ($_.Length / 1MB) } }
