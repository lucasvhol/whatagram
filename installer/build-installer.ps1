# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds Whatagram's release: dist\Whatagram-<version>\ (the app and what
# it needs), a portable zip, and the Windows installer (Inno Setup 6 with
# per-user / admin selection, or WiX Toolset v3 MSI fallback).
#
#   pwsh installer/build-installer.ps1 [-Version 1.3.0]

param(
    [string]$Version = "1.3.0",
    [string]$Build = "out\extras-build"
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

# The release folder: everything the build deployed, without debug files.
$dist = Join-Path $root "dist\Whatagram-$Version"
if (Test-Path $dist) { Remove-Item -Recurse -Force $dist }
New-Item -ItemType Directory -Force $dist | Out-Null
Get-ChildItem $Build | Where-Object { $_.Extension -notin ".pdb", ".ilk", ".exp", ".lib" } |
    ForEach-Object { Copy-Item $_.FullName -Destination $dist -Recurse }
Copy-Item LICENSE (Join-Path $dist "LICENSE.txt")
Copy-Item THIRD_PARTY.md (Join-Path $dist "THIRD_PARTY.md")
Copy-Item third_party\Resources\PROVENANCE.md (Join-Path $dist "RESOURCES_PROVENANCE.md")

$zip = Join-Path $root "dist\Whatagram-$Version-x64.zip"
if (Test-Path $zip) { Remove-Item $zip }
Compress-Archive -Path $dist -DestinationPath $zip -CompressionLevel Optimal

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
