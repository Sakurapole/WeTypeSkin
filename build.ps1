#!/usr/bin/env pwsh
# Build script for WeType Skin Manager with modern ImGUI UI

param(
    [string]$Config = "Release",
    [switch]$Clean = $false,
    [switch]$Rebuild = $false,
    [ValidateSet('x64', 'ARM64')]
    [string]$Arch = 'x64'
)

$ErrorActionPreference = "Stop"

# Get script directory
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$ProjectRoot = $ScriptDir
$Platform = if ($Arch -eq 'ARM64') { 'ARM64' } else { 'x64' }
$BuildFolder = if ($Platform -eq 'ARM64') { 'build-arm64' } else { 'build' }
$BuildDir = Join-Path $ProjectRoot $BuildFolder
$BinDir = Join-Path $BuildDir "bin"

Write-Host "WeType Skin Manager Build Script" -ForegroundColor Cyan
Write-Host "=================================" -ForegroundColor Cyan
Write-Host "Project: $ProjectRoot"
Write-Host "Config: $Config"
Write-Host "Platform: $Platform"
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
        Remove-Item -LiteralPath $BuildDir -Recurse -Force
        Write-Host "✓ Build directory cleaned" -ForegroundColor Green
    }
}

# Create build directory
if (!(Test-Path $BuildDir)) {
    New-Item -ItemType Directory -Path $BuildDir | Out-Null
    Write-Host "✓ Build directory created" -ForegroundColor Green
}

# Let CMake select the installed Visual Studio version (2022 or 2026).
Write-Host "[3/4] Configuring CMake..." -ForegroundColor Yellow
& cmake -S $ProjectRoot -B $BuildDir -A $Platform
if ($LASTEXITCODE -ne 0) {
    Write-Host "ERROR: CMake configuration failed. Check the Visual Studio C++ tools for $Platform." -ForegroundColor Red
    exit 1
}
Write-Host "✓ CMake configured" -ForegroundColor Green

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

# WeType can use an x64 renderer even when the system and TIP are ARM64.
# Keep the compatibility build separate from the standalone x64 package.
if ($Platform -eq 'ARM64') {
    $CompatBuild = Join-Path $BuildDir 'compat-x64'
    & cmake -S $ProjectRoot -B $CompatBuild -A x64 -DWETYPE_X64_HOST_ONLY=ON
    if ($LASTEXITCODE -ne 0) { throw 'The ARM64 package also requires the MSVC x64 build tools.' }
    & cmake --build $CompatBuild --config $Config --parallel 4
    if ($LASTEXITCODE -ne 0) { throw 'Failed to build the x64 renderer components.' }
    $CompatBin = New-Item -ItemType Directory -Force -Path (Join-Path $BinDir 'x64')
    foreach ($file in 'WeTypeSkinHost.exe', 'WeTypeSkinHook.dll') {
        Copy-Item -LiteralPath (Join-Path $CompatBuild "bin\$file") -Destination $CompatBin.FullName -Force
    }
}

Write-Host ""
Write-Host "✓ Build completed successfully!" -ForegroundColor Green
Write-Host ""
Write-Host "Output directory: $BinDir"
Write-Host ""

foreach ($name in 'WeTypeSkinMgr.exe', 'WeTypeSkinHook.dll') {
    if (!(Test-Path -LiteralPath (Join-Path $BinDir $name) -PathType Leaf)) {
        Write-Host "ERROR: $name was not produced in $BinDir" -ForegroundColor Red
        exit 1
    }
}

if (Test-Path -LiteralPath $BinDir) {
    Write-Host "Built executables:" -ForegroundColor Cyan
    Get-ChildItem -LiteralPath $BinDir -Filter "*.exe" | ForEach-Object {
        Write-Host "  - $($_.Name)"
    }
}

Write-Host ""
Write-Host "Run on Windows $Platform : .\$BuildFolder\bin\WeTypeSkinMgr.exe" -ForegroundColor Cyan
