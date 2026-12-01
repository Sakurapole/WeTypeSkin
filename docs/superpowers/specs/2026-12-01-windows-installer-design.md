# Windows Installer Design

## Goal

Provide a reproducible Windows x64 installer for WeType Skin Manager v0.1.1. The setup program must support a user-selected destination, default to a non-admin per-user install, include the user-provided artwork in the wizard UI, and install/uninstall the manager without bundling third-party skin files.

## User Experience

1. The installer opens with a light welcome page and a left-side artwork panel. The image is named `wetypeskin-installer-background.jpg`; the complete artwork is fitted without cropping onto a matching blue panel. The watermark remains intact.
2. The default destination is `%LocalAppData%\Programs\WeType Skin Manager`. The destination page allows browsing to another folder.
3. The installer probes whether the selected directory is writable. If it is not, it offers to restart setup with elevation while preserving the selected directory. Declining elevation returns the user to destination selection. UAC cancellation makes no installation changes.
4. The installer creates a Start Menu shortcut and offers an optional desktop shortcut, unchecked by default. A checked-by-default final option launches the application normally after setup.
5. The uninstaller removes installed binaries and shortcuts. It removes the current-user `WeTypeSkinMgr` Run value only when that value points to the installation being removed. Generated configuration files and user-added `.ssf` files are preserved when the uninstaller can preserve them.

## Installer Payload

Install these files beside each other:

- `WeTypeSkinMgr.exe`
- `WeTypeSkinHook.dll`
- `README.md`
- `QUICK_START.md`
- an empty `skins` directory

Do not include `.ssf` skins, build intermediates, tests, logs, or developer configuration. The setup compiler embeds the artwork; it is not needed by the installed application.

## Architecture

- Use Inno Setup 6 to produce `build/installer/WeTypeSkinMgr-0.1.1-setup.exe`.
- Add `installer/WeTypeSkinMgr.iss` as the setup definition and `installer/build-installer.ps1` as the single local build entry point. The script builds the existing CMake Release targets, validates required payload files, locates `ISCC.exe` from `INNO_SETUP_COMPILER` or common install locations, compiles the setup, and fails with an actionable message if the compiler is missing.
- Store the renamed source artwork in `installer/assets/wetype-installer-background.jpg` and a deterministic panel image generated from it for the setup wizard. Preserve the whole source image using contain/letterbox; do not crop or alter the watermark.
- Add an explicit `--remove-autostart` command-line mode. The uninstaller runs it as the original user before deleting application files and passes the installation directory. The manager deletes the Run value only if its executable path resolves to this installation, preventing removal of another copy's autostart entry.
- Keep runtime skin loading and hook behavior unchanged. The installer does not create an autostart entry; the existing in-app setting remains authoritative.
- Ignore generated setup output under `/build/`; do not automatically publish or upload a GitHub Release.

## Error Handling

- Missing compiler, missing executable/DLL, artwork conversion failure, or Inno compilation failure returns a non-zero build result and identifies the failed prerequisite or file.
- Invalid/unwritable destination never proceeds silently. Elevation denial leaves the install unchanged.
- Uninstall-time autostart cleanup is scoped to the installation path and must not remove a different installation's Run value.

## Verification

- Compile all existing Release targets and run CTest.
- Build the installer and inspect its embedded file list; confirm no `.ssf`, test executable, local INI, or log is bundled.
- Run an install smoke test to a temporary path containing spaces; verify the manager, hook DLL, documentation, and `skins` directory are present.
- Verify Start Menu and optional desktop shortcut entries target the installed executable.
- Verify uninstall removes installed binaries/shortcuts and preserves an unrelated autostart registry value.
- Test protected-path elevation behavior where the environment permits; otherwise document the unverified UAC interaction.
- Verify `--remove-autostart` leaves a Run value pointing to another install untouched.

## Scope Boundaries

- No `.ssf` skin distribution or skin copying into the installer.
- No automatic GitHub Release creation/upload.
- No redesign of the main application UI or changes to rendering/IPC behavior.
