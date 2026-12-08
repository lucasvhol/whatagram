# SPDX-License-Identifier: GPL-3.0-or-later
#
# The release gate: builds every target, runs every test suite and checks
# provenance. installer/build-installer.ps1 packages only a build that
# passed it (the stamp below must match the exact Whatagram.exe).
#
#   pwsh tools/release-check.ps1 [-Build out\build] [-Config RelWithDebInfo]

param(
    [string]$Build = "out\build",
    [string]$Config = "RelWithDebInfo"
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$started = Get-Date
$steps = [ordered]@{}

function Invoke-Step([string]$name, [scriptblock]$body) {
    Write-Host "== $name" -ForegroundColor Cyan
    $watch = [Diagnostics.Stopwatch]::StartNew()
    & $body
    if ($LASTEXITCODE) {
        throw "release check failed at '$name' (exit $LASTEXITCODE)"
    }
    $steps[$name] = "{0:N0} s" -f $watch.Elapsed.TotalSeconds
}

# Tracked sources must match the commit the binary will claim.
$dirty = git status --porcelain --untracked-files=no
if ($dirty) {
    throw "Tracked files have uncommitted changes; commit them first:`n$dirty"
}
$revision = (git rev-parse HEAD).Trim()

Invoke-Step "build (all targets)" {
    cmake --build $Build --config $Config --parallel
}
Invoke-Step "C++ tests (ctest)" {
    # A test executable that is missing counts as a failure ("Not Run").
    ctest --test-dir $Build -C $Config --output-on-failure --no-tests=error
}
# Cargo reads core/.cargo/config.toml (OpenSSL for SQLCipher) from the
# current directory, so it runs inside core/.
Invoke-Step "Rust tests" {
    Push-Location core
    try { cargo test --workspace --release } finally { Pop-Location }
}
Invoke-Step "Rust lints (clippy errors)" {
    Push-Location core
    try { cargo clippy --workspace --release --all-targets --quiet } finally { Pop-Location }
}

# TST-05: no dependency with a known vulnerability ships (RustSec database;
# yanked crates only warn). Media, JSON and protobuf parsers read data from
# strangers. Needs `cargo install --locked cargo-audit`.
Invoke-Step "Rust dependency audit (cargo audit)" {
    if (-not (Get-Command cargo-audit -ErrorAction SilentlyContinue)) {
        throw "cargo-audit is not installed: cargo install --locked cargo-audit"
    }
    Push-Location core
    try { cargo audit } finally { Pop-Location }
}

$appDir = Join-Path $Build "app\$Config"
$exe = Join-Path $appDir "Whatagram.exe"
$provenancePath = Join-Path $appDir "build-provenance.json"
$provenance = Get-Content -LiteralPath $provenancePath -Raw | ConvertFrom-Json
if ($provenance.source.revision -ne $revision -or $provenance.source.dirty) {
    throw "build-provenance.json describes $($provenance.source.revision) (dirty=$($provenance.source.dirty)), not $revision."
}

$stamp = [ordered]@{
    schema = 1
    revision = $revision
    version = $provenance.application.version
    exe_sha256 = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant()
    provenance_sha256 = (Get-FileHash -LiteralPath $provenancePath -Algorithm SHA256).Hash.ToLowerInvariant()
    checked_at = $started.ToUniversalTime().ToString("o")
    steps = $steps
}
$stamp | ConvertTo-Json -Depth 3 | Set-Content -LiteralPath (Join-Path $appDir "release-check.json") -Encoding utf8
Write-Host "Release check passed for $revision ($($stamp.version))." -ForegroundColor Green
