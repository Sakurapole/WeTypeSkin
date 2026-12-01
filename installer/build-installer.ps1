#!/usr/bin/env pwsh
param(
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'
$InstallerDir = $PSScriptRoot
$ProjectRoot = Split-Path -Parent $InstallerDir
$BuildDir = Join-Path $ProjectRoot 'build'
$BinDir = Join-Path $BuildDir 'bin'
$OutputDir = Join-Path $BuildDir 'installer'
$ImageSource = Join-Path $InstallerDir 'assets\wetypeskin-installer-background.jpg'
$PanelImage = Join-Path $InstallerDir 'assets\wetypeskin-installer-panel.bmp'
$IconPath = Join-Path $InstallerDir 'assets\wetypeskin-installer.ico'
$LanguageFile = Join-Path $InstallerDir 'languages\ChineseSimplified.isl'
$SetupScript = Join-Path $InstallerDir 'WeTypeSkinMgr.iss'

function Fail([string]$Message) {
    [Console]::Error.WriteLine("ERROR: $Message")
    exit 1
}

if (-not $SkipBuild) {
    & (Join-Path $ProjectRoot 'build.ps1') -Config Release
    if ($LASTEXITCODE -ne 0) { Fail 'Release build failed.' }
}

$RequiredPayload = @(
    (Join-Path $BinDir 'WeTypeSkinMgr.exe'),
    (Join-Path $BinDir 'WeTypeSkinHook.dll'),
    (Join-Path $ProjectRoot 'README.md'),
    (Join-Path $ProjectRoot 'QUICK_START.md'),
    (Join-Path $ProjectRoot 'skins\.gitkeep'),
    $ImageSource,
    $LanguageFile,
    $SetupScript
)
foreach ($File in $RequiredPayload) {
    if (-not (Test-Path -LiteralPath $File -PathType Leaf)) { Fail "Required payload file is missing: $File" }
}

try {
    Add-Type -AssemblyName System.Drawing
    $source = [System.Drawing.Image]::FromFile($ImageSource)
    try {
        $width = 164
        $height = 314
        $panel = [System.Drawing.Bitmap]::new($width, $height, [System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
        try {
            $graphics = [System.Drawing.Graphics]::FromImage($panel)
            try {
                $graphics.Clear([System.Drawing.Color]::FromArgb(102, 204, 255))
                $graphics.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
                $scale = [Math]::Min($width / $source.Width, $height / $source.Height)
                $drawWidth = [int][Math]::Round($source.Width * $scale)
                $drawHeight = [int][Math]::Round($source.Height * $scale)
                $x = [int](($width - $drawWidth) / 2)
                $y = [int](($height - $drawHeight) / 2)
                $graphics.DrawImage($source, $x, $y, $drawWidth, $drawHeight)
            } finally { $graphics.Dispose() }
            $panel.Save($PanelImage, [System.Drawing.Imaging.ImageFormat]::Bmp)
        } finally { $panel.Dispose() }
    } finally { $source.Dispose() }

    if (-not (Test-Path -LiteralPath $IconPath)) {
        $icon = [System.Drawing.Icon]::ExtractAssociatedIcon((Join-Path $BinDir 'WeTypeSkinMgr.exe'))
        if ($null -eq $icon) { Fail 'Could not extract the application icon for Setup.' }
        try {
            $stream = [System.IO.File]::Create($IconPath)
            try { $icon.Save($stream) } finally { $stream.Dispose() }
        } finally { $icon.Dispose() }
    }
} catch {
    Fail "Could not prepare installer artwork: $($_.Exception.Message)"
}

$CompilerCandidates = @()
if ($env:INNO_SETUP_COMPILER) { $CompilerCandidates += $env:INNO_SETUP_COMPILER }
$CompilerCandidates += @(
    (Join-Path $env:ProgramFiles 'Inno Setup 6\ISCC.exe'),
    (Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6\ISCC.exe'),
    (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe')
)
$CompilerCommand = Get-Command ISCC.exe -ErrorAction SilentlyContinue
if ($CompilerCommand) { $CompilerCandidates += $CompilerCommand.Source }
$Compiler = $CompilerCandidates | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) } | Select-Object -First 1
if (-not $Compiler) {
    Fail 'Inno Setup 6 compiler (ISCC.exe) was not found. Install Inno Setup 6 or set INNO_SETUP_COMPILER to the full ISCC.exe path.'
}

New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
& $Compiler $SetupScript
if ($LASTEXITCODE -ne 0) { Fail "Inno Setup compilation failed with exit code $LASTEXITCODE." }

$Installer = Join-Path $OutputDir 'WeTypeSkinMgr-0.1.1-setup.exe'
if (-not (Test-Path -LiteralPath $Installer -PathType Leaf)) { Fail "Compiler completed but expected output was not found: $Installer" }
Write-Host "Installer created: $Installer" -ForegroundColor Green
