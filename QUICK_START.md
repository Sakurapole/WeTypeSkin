# Quick Start

## 1. Build

Open PowerShell in the repository directory and run:

```powershell
.\build.ps1 -Config Release
```

Requirements: Windows 10/11 x64, Visual Studio 2022 with C++ desktop tools and Windows SDK, CMake 3.20+, and network access for the first Dear ImGui fetch.

To build the Windows installer, install Inno Setup 6 and run:

```powershell
.\installer\build-installer.ps1
```

The setup file is written to `build\installer\WeTypeSkinMgr-0.1.1-setup.exe`. If Inno Setup is installed in a custom location, set `INNO_SETUP_COMPILER` to its `ISCC.exe` path before running the script. The installer defaults to a per-user location and does not include skin files.

To clean and rebuild:

```powershell
.\build.ps1 -Clean -Rebuild -Config Release
```

## 2. Launch

```powershell
.\build\bin\WeTypeSkinMgr.exe
```

The app starts with an empty local `skins/` folder unless you add skin files. This repository intentionally does not distribute `.ssf` skins. Put a skin you have permission to use in `skins/`, or use **Browse .ssf** to select one from another location.

## 3. Apply a skin

1. Select a skin from the dropdown or click **Browse .ssf**.
2. Confirm the preview shows the expected name, author, and font.
3. Click **Apply Skin**. The status area reports whether the manager attached to the WeType renderer or is waiting for it to start.
4. To restore the original candidate window, click **Disable Skin**.

The manager can minimize to the notification area. Closing the window hides it to the tray; choose **Exit** from the tray menu to quit. Autostart is optional and applies to the current Windows user. At sign-in it starts quietly in the tray without opening the main window; click the tray icon or choose **Show** to open it.

## Validate a skin from the command line

```powershell
.\build\bin\WeTypeSkinMgr.exe --verify ".\skins\my-skin.ssf"
```

Exit code `0` indicates the skin loaded successfully; exit code `2` indicates a load failure.

## Troubleshooting

### CMake cannot find Visual Studio or the Windows SDK

Install Visual Studio 2022's **Desktop development with C++** workload and a Windows 10/11 SDK, then rerun:

```powershell
.\build.ps1 -Clean -Rebuild -Config Release
```

### No skins appear

The repository does not contain `.ssf` files. Add a compatible file to `skins/` or choose it with **Browse .ssf**.

### The status says it is waiting for the renderer

Start WeType/the input method and trigger its candidate window. The manager retries hook attachment while a skin is enabled.

### The renderer does not load the skin

Confirm that `WeTypeSkinHook.dll` is beside `WeTypeSkinMgr.exe` in `build\bin\`, that the skin validates with `--verify`, and that the WeType renderer is running at the same privilege level as the manager.
