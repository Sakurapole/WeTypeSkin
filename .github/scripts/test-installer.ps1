param([Parameter(Mandatory)][string]$BuildDir)

$ErrorActionPreference = 'Stop'
# Install only on a disposable runner. Setup uses the same AppId as existing installations.
if ($env:GITHUB_ACTIONS -ne 'true') { throw 'Run this smoke test on a GitHub-hosted runner.' }

function Invoke-TestProgram([string]$Path, [string]$Arguments) {
    $process = Start-Process -FilePath $Path -ArgumentList $Arguments -WindowStyle Hidden -PassThru -Wait
    if ($process.ExitCode -ne 0) { throw "$Path exited with $($process.ExitCode)" }
}

$setup = @(Get-ChildItem "$BuildDir/installer/*-setup.exe")
if ($setup.Count -ne 1) { throw 'Expected one freshly built installer.' }
$portable = Join-Path $env:RUNNER_TEMP 'portable'
Expand-Archive -Path "$BuildDir/installer/*-portable.zip" -DestinationPath $portable
$app = Join-Path $env:RUNNER_TEMP 'WeType Skin Manager'
$silent = '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART'
Invoke-TestProgram $setup[0].FullName "$silent /CURRENTUSER /DIR=`"$app`""
$binaries = @('WeTypeSkinMgr.exe', 'WeTypeSkinHook.dll')
if ($env:RUNNER_ARCH -eq 'ARM64') {
    $binaries += 'x64/WeTypeSkinHost.exe', 'x64/WeTypeSkinHook.dll'
}
foreach ($dir in $app, $portable) {
    foreach ($file in $binaries) {
        if ((Get-FileHash "$dir/$file").Hash -ne (Get-FileHash "$BuildDir/bin/$file").Hash) {
            throw "Packaged file differs from tested binary: $dir/$file"
        }
    }
    if (Get-ChildItem $dir -Recurse -Filter '*.ssf') { throw 'Unexpected bundled skin.' }
}

# Exercise the installed CLI and offline renderer without distributing a third-party skin.
$source = New-Item -ItemType Directory -Path (Join-Path $env:RUNNER_TEMP 'fixture')
Copy-Item 'installer/assets/wetypeskin-installer-panel.bmp' "$source/panel.bmp"
@'
[General]
skin_name=Smoke
[Display]
font_ch=Segoe UI
[Scheme_H1]
pic=panel.bmp
layout_horizontal=1,4,4
layout_vertical=1,4,4
'@ | Set-Content "$source/skin.ini" -Encoding utf8
$skin = Join-Path $env:RUNNER_TEMP 'test.ssf'
[System.IO.Compression.ZipFile]::CreateFromDirectory($source.FullName, $skin)
Invoke-TestProgram "$app/WeTypeSkinMgr.exe" "--verify `"$skin`""
Invoke-TestProgram "$portable/WeTypeSkinMgr.exe" "--verify `"$skin`""
& "$BuildDir/bin/test_ssf_and_9slice.exe" $skin "$BuildDir/preview_out"
if ($LASTEXITCODE -ne 0) { throw 'Offline render test failed.' }

Invoke-TestProgram "$app/unins000.exe" $silent
foreach ($file in $binaries) {
    if (Test-Path -LiteralPath "$app/$file") { throw "Uninstallation left $file behind." }
}
