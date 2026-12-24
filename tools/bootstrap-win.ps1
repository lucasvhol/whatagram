# Whatagram Windows bootstrap: fetches Qt and vcpkg into a tools folder (nothing
# system-wide), installs native deps, and configures the CMake build.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Prerequisites: Git, Python 3.10+, CMake 3.25+, Rust (rustup; the toolchain
# is pinned by core/rust-toolchain.toml), Visual Studio 2022 Build Tools with
# the C++ workload and Windows SDK 10.0.26100.
#
# usage: pwsh tools/bootstrap-win.ps1 [-Tools D:\tools] [-Qt D:\Qt\6.12.1]

param(
    [string]$Tools = "D:\tools",
    [string]$Qt = "D:\Qt\6.12.1",
    [string]$VcpkgCommit = "9fa95bf687fa6ae7f2da0673a8067e5fc1515c27"
)
$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
New-Item -ItemType Directory -Force $Tools | Out-Null

git -C $Root submodule update --init

# Qt 6.12.1, MSVC 2022 x64 (qtbase, qtsvg, qtdeclarative, qttools...) + imageformats
# + multimedia (the app's find_package needs Multimedia and MultimediaWidgets).
if (-not (Test-Path "$Qt\lib\cmake\Qt6Multimedia")) {
    $venv = Join-Path $Tools "aqt-venv"
    if (-not (Test-Path $venv)) { python -m venv $venv; & "$venv\Scripts\python" -m pip install -q aqtinstall }
    & "$venv\Scripts\python" -I "$PSScriptRoot\qtfetch.py" `
        "https://download.qt.io/online/qtsdkrepository/windows_x86/desktop/qt6_6121/qt6_6121_msvc2022_64" `
        $Qt qt.qt6.6121.win64_msvc2022_64 qt.qt6.6121.addons.qtimageformats.win64_msvc2022_64 `
        qt.qt6.6121.addons.qtmultimedia.win64_msvc2022_64
}

# vcpkg at the manifest's baseline (OpenSSL, zlib, libjpeg-turbo, lz4).
$vcpkg = Join-Path $Tools "vcpkg"
if (-not (Test-Path "$vcpkg\vcpkg.exe")) {
    if (-not (Test-Path $vcpkg)) { git clone https://github.com/microsoft/vcpkg.git $vcpkg }
    git -C $vcpkg fetch --depth 200 origin $VcpkgCommit
    & "$vcpkg\bootstrap-vcpkg.bat" -disableMetrics
}
& "$vcpkg\vcpkg.exe" install --triplet x64-windows-static-md `
    --x-manifest-root=$Root --x-install-root="$Root\out\vcpkg_installed"

cmake -S $Root -B "$Root\out\build" -G "Visual Studio 17 2022" -A x64 `
    "-DCMAKE_TOOLCHAIN_FILE=$vcpkg\scripts\buildsystems\vcpkg.cmake" `
    "-DVCPKG_INSTALLED_DIR=$Root\out\vcpkg_installed" `
    "-DCMAKE_PREFIX_PATH=$Qt"

Write-Host "Configured. Build with: cmake --build out\build --config RelWithDebInfo"
