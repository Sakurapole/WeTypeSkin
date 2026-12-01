# WeType Skin Manager

Windows desktop utility for previewing and applying Sogou/WeType `.ssf` candidate-window skins. The manager is a native Win32 application rendered with Dear ImGui and Direct3D 11; the rendering hook and SSF parser are built as separate components.

## Features

- Scan the local `skins/` directory and select `.ssf` files, or browse for a skin elsewhere.
- Preview skin name, author, font, and font size.
- Apply or disable the custom candidate-window skin.
- Minimize to the system tray and optionally start with the current Windows user.
- Autostart launches quietly to the system tray without opening the main window.
- Validate SSF files from the command line and render sample 9-slice previews.

> This repository does not include third-party `.ssf` skin files. Add skins you have permission to use to `skins/`, or select them with **Browse .ssf**.

## Requirements

- Windows 10/11 x64
- Visual Studio 2022 with the Desktop development with C++ workload and Windows SDK
- CMake 3.20 or later
- Network access on the first configure/build to fetch Dear ImGui through CMake FetchContent

## Build

From PowerShell at the repository root:

```powershell
.\build.ps1 -Config Release
```

The executable and hook DLL are written to `build\bin\`:

```powershell
.\build\bin\WeTypeSkinMgr.exe
```

The build script also supports a clean rebuild:

```powershell
.\build.ps1 -Clean -Rebuild -Config Release
```

## Validate a skin

```powershell
.\build\bin\WeTypeSkinMgr.exe --verify ".\skins\my-skin.ssf"
```

Exit code `0` means the skin was loaded; exit code `2` means it could not be loaded.

The offline parser/renderer test accepts a skin file and output directory:

```powershell
New-Item -ItemType Directory -Force .\build\preview_out | Out-Null
.\build\bin\test_ssf_and_9slice.exe `
  ".\skins\my-skin.ssf" `
  ".\build\preview_out"
```

## Repository layout

```text
src/common/   Shared IPC and configuration definitions
src/hook/     Candidate-window rendering hook DLL
src/manager/  Win32 tray manager, ImGui UI, and D3D11 renderer
src/ssf/      SSF parser, image loading, and decompression
src/tests/    SSF validation and 9-slice rendering test
skins/        Local skin files (not tracked by Git)
```

Generated build output, local settings, logs, and `.ssf` files are excluded from Git.

## License

No license has been specified for this repository yet. Until a license is added, no license to reuse or redistribute this code is granted. Dear ImGui is fetched separately at build time and remains subject to its upstream license.
