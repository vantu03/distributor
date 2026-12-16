# SPDX-License-Identifier: MIT
# Cross-compiles Distributor for Windows ARM64 on a Windows x64 host.
#
# Automatically locates Visual Studio (2022/2026 / Build Tools) via vswhere.exe,
# verifies the MSVC ARM64 cross-toolset is installed, loads `vcvarsall.bat amd64_arm64`,
# configures and builds the `windows-arm64-*` CMake preset (with vcpkg Manifest Mode),
# and runs the host-safe ARM64 PE/ABI/Installed-SDK audit (`ctest --preset windows-arm64-cross`).
#
# Usage:
#   .\scripts\build-windows-arm64.ps1
#   .\scripts\build-windows-arm64.ps1 -Preset windows-arm64-debug
#   .\scripts\build-windows-arm64.ps1 -Package -Clean
[CmdletBinding()]
param(
    [ValidateSet("windows-arm64-release", "windows-arm64-debug")]
    [string]$Preset = "windows-arm64-release",

    [string]$VcpkgRoot = $env:VCPKG_ROOT,

    [switch]$Clean,
    [switch]$SkipAudit,
    [switch]$Package
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path

function Find-VsInstallPath {
    $vswhereCandidates = @(
        "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe",
        "$env:ProgramFiles\Microsoft Visual Studio\Installer\vswhere.exe"
    )
    $vswhere = $vswhereCandidates | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
    if (-not $vswhere) {
        throw "vswhere.exe not found. Install Visual Studio 2022/2026 or Visual Studio Build Tools with C++ ARM64 build tools."
    }

    # Prefer an installation that already includes the MSVC ARM64 cross-toolset.
    $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.ARM64 -property installationPath
    if (-not $vsPath) {
        $anyVs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        $hint = if ($anyVs) { "Found Visual Studio at '$anyVs', but the ARM64 C++ component is missing." } else { "No Visual Studio C++ installation found." }
        throw "$hint`nInstall component 'Microsoft.VisualStudio.Component.VC.Tools.ARM64' (MSVC C++ ARM64/ARM64EC build tools) in Visual Studio Installer."
    }
    return $vsPath.Trim()
}

function Import-VcVarsEnvironment {
    param(
        [Parameter(Mandatory = $true)][string]$VcVarsAllPath,
        [Parameter(Mandatory = $true)][string]$ArchArg
    )
    Write-Host "Loading MSVC environment: $VcVarsAllPath $ArchArg" -ForegroundColor Cyan
    $cmd = "`"$VcVarsAllPath`" $ArchArg >nul && set"
    $lines = & cmd.exe /d /s /c $cmd
    if ($LASTEXITCODE -ne 0) {
        throw "vcvarsall.bat $ArchArg failed with exit code $LASTEXITCODE"
    }
    foreach ($line in $lines) {
        if ($line -match "^([^=]+)=(.*)$") {
            [System.Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], "Process")
        }
    }
}

function Resolve-VcpkgRoot {
    param([string]$Requested)
    if ($Requested -and (Test-Path (Join-Path $Requested "scripts\buildsystems\vcpkg.cmake"))) {
        return (Resolve-Path $Requested).Path
    }
    $candidates = @(
        "C:\vcpkg",
        "C:\src\vcpkg",
        (Join-Path $HOME "vcpkg"),
        (Join-Path $HOME "Developer\vcpkg")
    )
    foreach ($c in $candidates) {
        if (Test-Path (Join-Path $c "scripts\buildsystems\vcpkg.cmake")) {
            return (Resolve-Path $c).Path
        }
    }
    throw "VCPKG_ROOT is not set and vcpkg was not found in common locations. Pass -VcpkgRoot <path> or set `$env:VCPKG_ROOT."
}

$vsInstall = Find-VsInstallPath
$vcvarsall = Join-Path $vsInstall "VC\Auxiliary\Build\vcvarsall.bat"
if (-not (Test-Path $vcvarsall)) {
    throw "vcvarsall.bat not found under '$vsInstall'."
}

$hostIsArm64 = ($env:PROCESSOR_ARCHITECTURE -eq "ARM64")
$vcArch = if ($hostIsArm64) { "arm64" } else { "amd64_arm64" }
Import-VcVarsEnvironment -VcVarsAllPath $vcvarsall -ArchArg $vcArch

$resolvedVcpkg = Resolve-VcpkgRoot -Requested $VcpkgRoot
$env:VCPKG_ROOT = $resolvedVcpkg

$clPath = (Get-Command cl.exe -ErrorAction Stop).Source
Write-Host "Using MSVC cl.exe: $clPath" -ForegroundColor Green
Write-Host "Using VCPKG_ROOT : $resolvedVcpkg" -ForegroundColor Green

Push-Location $RepoRoot
try {
    $buildDir = Join-Path $RepoRoot "build\$Preset"
    if ($Clean -and (Test-Path $buildDir)) {
        Write-Host "Removing existing build directory: $buildDir" -ForegroundColor Yellow
        Remove-Item -Recurse -Force $buildDir
    }

    Write-Host "`n==> Configuring preset '$Preset'..." -ForegroundColor Cyan
    & cmake --preset $Preset
    if ($LASTEXITCODE -ne 0) { throw "cmake configure failed ($LASTEXITCODE)" }

    Write-Host "`n==> Building preset '$Preset'..." -ForegroundColor Cyan
    & cmake --build --preset $Preset
    if ($LASTEXITCODE -ne 0) { throw "cmake build failed ($LASTEXITCODE)" }

    if (-not $SkipAudit) {
        if ($hostIsArm64) {
            Write-Host "`n==> Running full native ARM64 CTest suite..." -ForegroundColor Cyan
            & ctest --preset $Preset --output-on-failure
            if ($LASTEXITCODE -ne 0) { throw "ctest failed ($LASTEXITCODE)" }
        } else {
            Write-Host "`n==> Running cross-compile ARM64 PE/ABI & Installed SDK audit..." -ForegroundColor Cyan
            & ctest --preset windows-arm64-cross --output-on-failure
            if ($LASTEXITCODE -ne 0) { throw "ctest cross audit failed ($LASTEXITCODE)" }
        }

        Write-Host "`n==> Verifying PE machine headers for all ARM64 binaries..." -ForegroundColor Cyan
        $artifacts = @(
            (Join-Path $buildDir "bin\distributor.dll"),
            (Join-Path $buildDir "bin\distributor.exe"),
            (Join-Path $buildDir "bin\distributor-launcher.exe"),
            (Join-Path $buildDir "bin\distributor-cli-shim.exe"),
            (Join-Path $buildDir "bin\distributor-updater.exe")
        )
        foreach ($bin in $artifacts) {
            if (-not (Test-Path $bin)) {
                throw "Expected ARM64 binary missing: $bin"
            }
            $hdr = (& dumpbin /nologo /headers $bin | Out-String)
            if ($hdr -notmatch "AA64 machine \(ARM64\)") {
                throw "Binary is not ARM64 PE (expected AA64 machine): $bin"
            }
            Write-Host "  [OK] AA64 (ARM64): $(Split-Path -Leaf $bin)" -ForegroundColor Green
        }
    }

    if ($Package) {
        Write-Host "`n==> Packaging Windows ARM64 Native SDK ZIP via CPack..." -ForegroundColor Cyan
        Push-Location $buildDir
        try {
            & cpack -G ZIP
            if ($LASTEXITCODE -ne 0) { throw "cpack failed ($LASTEXITCODE)" }
        } finally {
            Pop-Location
        }
    }

    Write-Host "`nWindows ARM64 build completed cleanly: $buildDir" -ForegroundColor Green
} finally {
    Pop-Location
}
