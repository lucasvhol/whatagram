# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds Whatagram's release: dist\Whatagram-<version>\ (the app and what
# it needs), a portable zip, and the Windows installer (Inno Setup 6 with
# per-user / admin selection, or WiX Toolset v3 MSI fallback).
#
#   pwsh tools/release-check.ps1
#   pwsh installer/build-installer.ps1 [-Build out\build\app\RelWithDebInfo]
#
# Only a build that passed tools/release-check.ps1 is packaged. Signing:
# set WHATAGRAM_SIGN_THUMBPRINT (a code-signing certificate in the user's
# store) and the app and installer are signed with signtool; without it
# the release is unsigned and the script says so.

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
$provenancePath = Join-Path $buildDir "build-provenance.json"
$provenance = Get-Content -LiteralPath $provenancePath -Raw | ConvertFrom-Json
if ($provenance.schema -ne 1 -or $provenance.application.name -ne "Whatagram" -or
    $provenance.application.version -ne $Version -or
    -not ($provenance.runtime | Where-Object path -CEQ "Whatagram.exe")) {
    throw "Build provenance does not match Whatagram.exe. Rebuild the application."
}
foreach ($entry in $provenance.runtime) {
    if ($entry.path -cnotmatch '^(?:[a-z]+/)?[a-zA-Z0-9_.+-]+\.(?:dll|exe)$' -or
        $entry.path -eq "Qt6Test.dll") {
        throw "Build provenance has an invalid runtime path."
    }
    $source = Join-Path $buildDir $entry.path
    $file = Get-Item -LiteralPath $source
    if ($file.Length -ne $entry.bytes -or (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash -ne $entry.sha256) {
        throw "Runtime file differs from build provenance: $($entry.path)"
    }
}
# The release gate must have passed for this exact binary.
$stampPath = Join-Path $buildDir "release-check.json"
if (-not (Test-Path -LiteralPath $stampPath)) {
    throw "No release check for this build. Run: pwsh tools/release-check.ps1"
}
$stamp = Get-Content -LiteralPath $stampPath -Raw | ConvertFrom-Json
if ($stamp.exe_sha256 -ne (Get-FileHash -LiteralPath $exe.FullName -Algorithm SHA256).Hash.ToLowerInvariant() -or
    $stamp.provenance_sha256 -ne (Get-FileHash -LiteralPath $provenancePath -Algorithm SHA256).Hash.ToLowerInvariant()) {
    throw "Whatagram.exe changed after the release check. Run: pwsh tools/release-check.ps1"
}

function Find-SignTool {
    $cmd = Get-Command "signtool.exe" -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\signtool.exe" -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
}
function Invoke-Sign([string]$path) {
    if (-not $env:WHATAGRAM_SIGN_THUMBPRINT) {
        Write-Warning "UNSIGNED: $path (set WHATAGRAM_SIGN_THUMBPRINT to sign)."
        return
    }
    $signtool = Find-SignTool
    if (-not $signtool) { throw "signtool.exe was not found (Windows SDK)." }
    & $signtool sign /sha1 $env:WHATAGRAM_SIGN_THUMBPRINT /fd SHA256 `
        /tr "http://timestamp.digicert.com" /td SHA256 /d "Whatagram" $path
    if ($LASTEXITCODE) { throw "signing failed: $path" }
}

foreach ($file in @("Qt6Core.dll", "platforms\qwindows.dll", "imageformats\qico.dll")) {
    if (($file.Replace('\', '/')) -notin $provenance.runtime.path) {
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
foreach ($entry in $provenance.runtime) {
    $to = Join-Path $dist $entry.path
    New-Item -ItemType Directory -Force (Split-Path -Parent $to) | Out-Null
    Copy-Item -LiteralPath (Join-Path $buildDir $entry.path) -Destination $to
}
Copy-Item -LiteralPath $provenancePath -Destination $dist
Copy-Item LICENSE (Join-Path $dist "LICENSE.txt")
Copy-Item docs\THIRD_PARTY.md (Join-Path $dist "THIRD_PARTY.md")
Invoke-Sign (Join-Path $dist "Whatagram.exe")

$zip = Join-Path $root "dist\Whatagram-$Version-x64.zip"
Compress-Archive -LiteralPath $dist -DestinationPath $zip -CompressionLevel Optimal -Force

function Write-ReleaseChecksums([string]$setup) {
    $artifacts = foreach ($path in @($zip, $setup)) {
        $item = Get-Item -LiteralPath $path
        [ordered]@{
            path = $item.Name
            bytes = $item.Length
            sha256 = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
        }
    }
    [ordered]@{
        schema = 1
        version = $Version
        provenance_sha256 = (Get-FileHash -LiteralPath $provenancePath -Algorithm SHA256).Hash.ToLowerInvariant()
        artifacts = @($artifacts)
    } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $distRoot "Whatagram-$Version-checksums.json") -Encoding utf8
}

$iscc = Find-Iscc
if ($iscc) {
    & $iscc "/DMyAppVersion=$Version" "/DMySourceDir=$dist" (Join-Path $PSScriptRoot "whatagram.iss")
    if ($LASTEXITCODE) { throw "ISCC failed" }
    $setup = Join-Path $root "dist\Whatagram-$Version-x64-Setup.exe"
    Invoke-Sign $setup
    Write-ReleaseChecksums $setup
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
Invoke-Sign $msi

Write-ReleaseChecksums $msi
Get-Item $msi, $zip | Select-Object Name, @{ n = "MB"; e = { "{0:N1}" -f ($_.Length / 1MB) } }
