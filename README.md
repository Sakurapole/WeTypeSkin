# WeType Skin Manager

**WeType Skin Manager 是一个为微信输入法适配搜狗输入法 `.ssf` 格式皮肤的 Windows 桌面工具。**它解析 `.ssf` 皮肤资源，并通过渲染 Hook 将候选窗皮肤效果应用到微信输入法。

<p align="center">
  <img src="docs/images/wetypeskin-manager-preview.png" alt="WeType Skin Manager 运行截图" width="100%">
</p>

> 本项目提供的是微信输入法侧的 `.ssf` 格式适配与渲染能力，不是搜狗输入法本身，也不附带第三方皮肤文件。请使用你有权使用的 `.ssf` 文件。

## 功能

- 从皮肤列表选择已管理的 `.ssf` 文件，也可以浏览并添加其他位置的皮肤。
- 预览皮肤候选窗效果以及名称、作者、字体和字号信息。
- 将选中皮肤应用到微信输入法候选窗，或禁用皮肤并恢复默认效果。
- 通过系统托盘管理程序窗口，并可设置当前 Windows 用户登录时启动。
- 开机自启动时静默进入托盘，不自动打开主窗口。
- 从命令行校验 `.ssf` 文件，并运行离线解析与九宫格渲染测试。

## 安装

从 [GitHub Releases](https://github.com/Sakurapole/WeTypeSkin/releases) 下载对应的 Windows 版本。自 0.1.3 起，ARM64 包可自动适配两种微信输入法渲染进程。

| 使用环境 | 下载文件名中的架构 |
| --- | --- |
| Windows 11 ARM64，微信输入法渲染进程为 ARM64 或 x64 | `arm64` |
| Windows 10/11 x64，微信输入法渲染进程为 x64 | `x64` |

ARM64 管理器原生运行。应用皮肤时，管理器检查 `wetype_renderer.exe` 的架构。对于 x64 渲染进程，管理器启动包内 `x64\WeTypeSkinHost.exe` 加载配套的 x64 DLL。禁用皮肤或退出管理器时，兼容进程随之退出。独立的 x64 包也可在 Windows 11 ARM64 上配合 x64 渲染进程使用。

选择 `-setup.exe` 安装，或完整解压 `-portable.zip` 后运行 `WeTypeSkinMgr.exe`。请保留同一包内的 DLL 和子目录。升级前请从托盘退出管理器，并退出微信输入法的渲染进程。禁用时会恢复原生绘制并释放皮肤资源，DLL 会保留到渲染进程退出，以便仍在等待 I/O 的线程安全返回。两个架构共用安装目录，默认按当前用户安装到

```text
%LocalAppData%\Programs\WeType Skin Manager
```

安装程序支持自定义目录，并提供开始菜单快捷方式、可选桌面快捷方式和安装后启动选项。项目不打包或分发第三方 `.ssf` 皮肤；安装后可通过“浏览 .ssf”添加皮肤。

## 从源码构建

### 环境要求

- Windows x64 或 ARM64 开发机
- Visual Studio 2022 或 2026，安装“使用 C++ 的桌面开发”、Windows SDK 和 MSVC x64 构建工具。构建 ARM64 版时还需安装 MSVC ARM64 构建工具，构建脚本会一并生成 x64 兼容组件
- 支持所用 Visual Studio 版本的 CMake（VS 2022 需要 3.21+，VS 2026 需要 4.2+）
- 首次配置时需要联网获取 Dear ImGui

在仓库根目录的 PowerShell 中运行：

```powershell
.\build.ps1 -Config Release                # 默认 x64
.\build.ps1 -Config Release -Arch ARM64
```

程序和 Hook DLL 分别输出到 `build\bin\` 和 `build-arm64\bin\`。请在对应架构的 Windows 上运行。

```powershell
.\build\bin\WeTypeSkinMgr.exe
.\build-arm64\bin\WeTypeSkinMgr.exe
```

清理并重新构建：

```powershell
.\build.ps1 -Clean -Rebuild -Config Release
```

### 构建 Windows 安装程序

安装 Inno Setup 6.3 或更高的 6.x 版本后，按需选择构建命令。

```powershell
.\installer\build-installer.ps1
.\installer\build-installer.ps1 -Arch ARM64
```

安装程序和免安装 ZIP 分别生成于 `build\installer\`（x64）和 `build-arm64\installer\`（ARM64）。文件名包含版本号和架构。已完成对应架构的 Release 构建时可加 `-SkipBuild`。脚本打包前会校验管理器和 DLL 的 PE 架构。如 Inno Setup 安装在自定义位置，可将 `INNO_SETUP_COMPILER` 设置为 `ISCC.exe` 的完整路径。

## 使用 `.ssf` 皮肤

1. 启动 WeType Skin Manager。
2. 在皮肤列表中选择已有皮肤，或点击“浏览 .ssf”选择文件并添加到管理列表。
3. 查看预览效果和皮肤基本信息。
4. 点击“应用皮肤”，并打开微信输入法候选窗查看效果。
5. 点击“禁用皮肤”可恢复默认候选窗效果。

程序会扫描安装目录旁的 `skins/` 目录。仓库不包含第三方 `.ssf` 文件；请将有权使用的皮肤放入该目录，或使用程序内浏览功能添加。

## 校验与测试

以下命令以 x64 为例。测试 ARM64 产物时，请在 ARM64 Windows 上将路径中的 `build` 换成 `build-arm64`。GitHub Actions 也会分别在两种原生环境中构建并测试安装包。

校验单个皮肤文件：

```powershell
.\build\bin\WeTypeSkinMgr.exe --verify ".\skins\my-skin.ssf"
```

退出码 `0` 表示成功加载，退出码 `2` 表示加载失败。

离线解析与九宫格渲染测试：

```powershell
New-Item -ItemType Directory -Force .\build\preview_out | Out-Null
.\build\bin\test_ssf_and_9slice.exe `
  ".\skins\my-skin.ssf" `
  ".\build\preview_out"
```

运行自动化测试：

```powershell
ctest --test-dir build -C Release --output-on-failure
```

## 项目结构

```text
src/common/   共享 IPC 与配置定义
src/hook/     候选窗皮肤渲染 Hook DLL
src/manager/  Win32 托盘程序、ImGui 界面与 D3D11 渲染器
src/ssf/      SSF 解析、图像加载与解压
src/tests/    SSF、渲染及界面辅助逻辑测试
installer/    Inno Setup 安装程序定义与构建脚本
skins/        本地皮肤目录；第三方皮肤文件不纳入 Git
```

## 许可与皮肤版权

本仓库尚未声明项目代码许可证，因此目前未授予代码再使用或再分发许可。Dear ImGui 在构建时单独获取，并遵循其上游许可证。第三方 `.ssf` 皮肤的版权和使用条件由各自权利人决定；本项目不附带这些皮肤文件。
