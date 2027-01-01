#!/usr/bin/env pwsh
param(
    [switch]$SkipBuild,
    [ValidateSet('x64', 'ARM64')]
    [string]$Arch = 'x64'
)

$ErrorActionPreference = 'Stop'
$InstallerDir = $PSScriptRoot
$ProjectRoot = Split-Path -Parent $InstallerDir
$Arch = $Arch.ToLowerInvariant()
$BuildFolder = if ($Arch -eq 'arm64') { 'build-arm64' } else { 'build' }
$BuildDir = Join-Path $ProjectRoot $BuildFolder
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

function Assert-PayloadArchitecture([string]$Path, [string]$ExpectedArch = $Arch) {
    $reader = [System.IO.BinaryReader]::new([System.IO.File]::OpenRead($Path))
    try {
        if ($reader.ReadUInt16() -ne 0x5A4D) { Fail "Missing MZ signature: $Path" }
        $reader.BaseStream.Position = 0x3C
        $reader.BaseStream.Position = $reader.ReadUInt32()
        if ($reader.ReadUInt32() -ne 0x4550) { Fail "Missing PE signature: $Path" }
        $machine = $reader.ReadUInt16()
        $expected = if ($ExpectedArch -eq 'arm64') { 0xAA64 } else { 0x8664 }
        if ($machine -ne $expected) {
            Fail ("Expected $ExpectedArch payload, found PE machine 0x{0:X4} in $Path" -f $machine)
        }
    } finally { $reader.Dispose() }
}

if (-not $SkipBuild) {
    & (Join-Path $ProjectRoot 'build.ps1') -Config Release -Arch $Arch
    if ($LASTEXITCODE -ne 0) { Fail 'Release build failed.' }
}

# Never archive the whole bin or skins directory: both can contain local user data.
$Payload = [ordered]@{
    'WeTypeSkinMgr.exe'  = Join-Path $BinDir 'WeTypeSkinMgr.exe'
    'WeTypeSkinHook.dll' = Join-Path $BinDir 'WeTypeSkinHook.dll'
    'README.md'          = Join-Path $ProjectRoot 'README.md'
    'QUICK_START.md'     = Join-Path $ProjectRoot 'QUICK_START.md'
    'skins/.gitkeep'     = Join-Path $ProjectRoot 'skins\.gitkeep'
    'LICENSE-ImGui.txt'  = Join-Path $BuildDir 'imgui\LICENSE.txt'
}
if ($Arch -eq 'arm64') {
    $Payload['x64/WeTypeSkinHost.exe'] = Join-Path $BinDir 'x64\WeTypeSkinHost.exe'
    $Payload['x64/WeTypeSkinHook.dll'] = Join-Path $BinDir 'x64\WeTypeSkinHook.dll'
}
foreach ($File in @($Payload.Values) + @($ImageSource, $LanguageFile, $SetupScript)) {
    if (-not (Test-Path -LiteralPath $File -PathType Leaf)) { Fail "Required payload file is missing: $File" }
}
Assert-PayloadArchitecture $Payload['WeTypeSkinMgr.exe']
Assert-PayloadArchitecture $Payload['WeTypeSkinHook.dll']
if ($Arch -eq 'arm64') {
    Assert-PayloadArchitecture $Payload['x64/WeTypeSkinHost.exe'] 'x64'
    Assert-PayloadArchitecture $Payload['x64/WeTypeSkinHook.dll'] 'x64'
}

$VersionLine = Select-String -LiteralPath $SetupScript -Pattern '^#define AppVersion "([0-9.]+)"'
if (-not $VersionLine) { Fail "Missing AppVersion in $SetupScript" }
$Version = $VersionLine.Matches[0].Groups[1].Value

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
& $Compiler "/DTargetArch=$Arch" $SetupScript
if ($LASTEXITCODE -ne 0) { Fail "Inno Setup compilation failed with exit code $LASTEXITCODE." }

$Installer = Join-Path $OutputDir "WeTypeSkinMgr-$Version-$Arch-setup.exe"
if (-not (Test-Path -LiteralPath $Installer -PathType Leaf)) { Fail "Compiler completed but expected output was not found: $Installer" }
Write-Host "Installer created: $Installer" -ForegroundColor Green

Add-Type -AssemblyName System.IO.Compression.FileSystem
$Portable = Join-Path $OutputDir "WeTypeSkinMgr-$Version-$Arch-portable.zip"
$archive = [System.IO.Compression.ZipArchive]::new(
    [System.IO.File]::Create($Portable), [System.IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($entry in $Payload.GetEnumerator()) {
        [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
            $archive, $entry.Value, $entry.Key) | Out-Null
    }
} finally { $archive.Dispose() }
Write-Host "Portable archive created: $Portable" -ForegroundColor Green
