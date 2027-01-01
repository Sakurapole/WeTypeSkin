# Quick Start

## Choose a Windows package

Choose a package for your Windows device.

- On Windows 11 ARM64, choose **arm64**. Starting in 0.1.3, the native manager automatically uses the bundled `x64\WeTypeSkinHost.exe` and x64 DLL when `wetype_renderer.exe` runs under x64 emulation.
- On Windows 10/11 x64, choose **x64**. This package also works with x64 WeType on Windows 11 ARM64.

Run the matching `-setup.exe` or extract the entire `-portable.zip` to a writable folder. Keep the DLLs and subfolders together. Before an upgrade, exit the manager from the tray and close the WeType renderer. Disabling the skin restores native drawing and releases the skin resources. The DLL stays mapped until the renderer exits so pending I/O calls can return safely.

## 1. Build

Open PowerShell in the repository directory and run:

```powershell
.\build.ps1 -Config Release
.\build.ps1 -Config Release -Arch ARM64
```

Use Visual Studio 2022 with CMake 3.21+ or Visual Studio 2026 with CMake 4.2+. Install the C++ desktop tools, MSVC x64 tools and Windows SDK. ARM64 packages need both ARM64 and x64 MSVC tools. The build script builds the companion in a separate x64 configuration. The first build downloads Dear ImGui.

The default x64 build uses `build\`. ARM64 uses `build-arm64\`. Substitute this folder in the commands below when running on ARM64.

With Inno Setup 6.3+ (6.x), choose a packaging command for your architecture.

```powershell
.\installer\build-installer.ps1
.\installer\build-installer.ps1 -Arch ARM64
```

The setup program and portable ZIP are written to `build\installer\` or `build-arm64\installer\`. Pass `-SkipBuild` to reuse a Release build. If Inno Setup is installed in a custom location, set `INNO_SETUP_COMPILER` to its `ISCC.exe` path. The installer defaults to a per-user location. Neither package contains third-party skins.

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

Confirm that the package is complete, the skin validates with `--verify` and the renderer runs at the same privilege level as the manager. For x64 WeType with the ARM64 manager, check that the `x64` folder contains both `WeTypeSkinHost.exe` and `WeTypeSkinHook.dll`.
