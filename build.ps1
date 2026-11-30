#!/usr/bin/env pwsh
# Build script for WeType Skin Manager with modern ImGUI UI

param(
    [string]$Config = "Release",
    [switch]$Clean = $false,
    [switch]$Rebuild = $false
)

$ErrorActionPreference = "Stop"

# Get script directory
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$ProjectRoot = $ScriptDir
$BuildDir = Join-Path $ProjectRoot "build"
$BinDir = Join-Path $BuildDir "bin"

Write-Host "WeType Skin Manager Build Script" -ForegroundColor Cyan
Write-Host "=================================" -ForegroundColor Cyan
Write-Host "Project: $ProjectRoot"
Write-Host "Config: $Config"
Write-Host ""

# Check CMake
Write-Host "[1/4] Checking CMake..." -ForegroundColor Yellow
$cmake = Get-Command cmake -ErrorAction SilentlyContinue
if (!$cmake) {
    Write-Host "ERROR: CMake not found. Please install CMake 3.20 or later." -ForegroundColor Red
    exit 1
}
Write-Host "✓ CMake found: $($cmake.Source)" -ForegroundColor Green

# Clean if requested
if ($Clean -or $Rebuild) {
    Write-Host "[2/4] Cleaning build directory..." -ForegroundColor Yellow
    if (Test-Path $BuildDir) {
        Remove-Item -Recurse -Force $BuildDir
        Write-Host "✓ Build directory cleaned" -ForegroundColor Green
    }
}

# Create build directory
if (!(Test-Path $BuildDir)) {
    New-Item -ItemType Directory -Path $BuildDir | Out-Null
    Write-Host "✓ Build directory created" -ForegroundColor Green
}

# Configure
Write-Host "[3/4] Configuring CMake..." -ForegroundColor Yellow
Push-Location $BuildDir
try {
    & cmake -G "Visual Studio 17 2022" -A x64 ..
    if ($LASTEXITCODE -ne 0) {
        Write-Host "ERROR: CMake configuration failed" -ForegroundColor Red
        exit 1
    }
    Write-Host "✓ CMake configured" -ForegroundColor Green
} finally {
    Pop-Location
}

# Build
Write-Host "[4/4] Building project..." -ForegroundColor Yellow
# CMake has no portable `--rebuild` command. Use --clean-first with --build
# so the documented -Rebuild switch works with the Visual Studio generator.
$buildArgs = @("--build", $BuildDir, "--config", $Config)
if ($Rebuild) {
    $buildArgs += "--clean-first"
}
$buildArgs += @("--parallel", "4")
& cmake @buildArgs

if ($LASTEXITCODE -ne 0) {
    Write-Host "ERROR: Build failed" -ForegroundColor Red
    exit 1
}

Write-Host ""
Write-Host "✓ Build completed successfully!" -ForegroundColor Green
Write-Host ""
Write-Host "Output directory: $BinDir"
Write-Host ""

# List built executables and fail if the documented application was not produced.
$mainExe = Join-Path $BinDir "WeTypeSkinMgr.exe"
if (!(Test-Path -LiteralPath $mainExe)) {
    Write-Host "ERROR: WeTypeSkinMgr.exe was not produced in $BinDir" -ForegroundColor Red
    exit 1
}

if (Test-Path -LiteralPath $BinDir) {
    Write-Host "Built executables:" -ForegroundColor Cyan
    Get-ChildItem -LiteralPath $BinDir -Filter "*.exe" | ForEach-Object {
        Write-Host "  - $($_.Name)"
    }
}

Write-Host ""
Write-Host "Next steps:" -ForegroundColor Cyan
Write-Host "1. Run WeTypeSkinMgr.exe to launch the UI"
Write-Host "2. Or run: .\build\bin\WeTypeSkinMgr.exe"
