# Fcitx5 Windows

[English](README.md) | [繁體中文](README_zh-tw.md) | [日本語](README_ja.md) | [한국어](README_ko.md)

> [!NOTE]
> 本项目使用 AI 工具开发。如果您对此有所顾虑，或这不符合您的使用预期，建议暂不使用本项目，感谢理解。

面向 AMD64 和 ARM64 的 Fcitx5 Windows 移植版本（持续开发中）。Core 在独立进程中运行；x64 包使用 x64/x86 TSF DLL，Windows on Arm 包使用 **ARM64X** TSF DLL（同时覆盖原生 ARM64 与 Prism 模拟 x64 应用）以及 x86 TSF DLL（覆盖 32 位应用），WinUI 3 设置程序管理输入法列表和引擎配置。

`base` 版提供拼音、双拼和 `fcitx5-chinese-addons` 码表输入法；`full` 版额外提供 Hangul（韩语）、Mozc（日语）、Rime、SKK（日语）、温州话、注音和 `fcitx5-table-extra`。CI/Nightly 同时发布 x64 和 ARM64 的 `base`/`full` 安装包。

## 功能

- **中文与多语言输入**：
  - 全拼与八种内置双拼方案（含小鹤、自然码），支持预编辑、候选选择和中文提交。
  - base 码表：五笔字型、五笔拼音、仓颉、电报码、二笔、冰蟾、晚风和自然码（已安装对应引擎与码表数据时可用）。
  - full 扩展：Hangul（韩语）、Mozc（日语）、Rime、SKK（日语）、温州话、注音及 25 张额外码表（含五笔 98、郑码、嘸蝦米、仓颉五代、粤拼码表等）。
  - 多语言键盘候选：按当前 Windows 键盘布局透传按键。
- **候选窗与皮肤**：
  - 默认启用服务端 **WebView 皮肤模式**（默认皮肤 `win11-fluent`），由单实例 `Fcitx5Renderer.exe`（Microsoft Edge WebView2）离屏渲染，兼容 `fcitx5-macos`（`fcitx5-theme-collection`）与 `fcitx5-js` 皮肤及自定义 CSS；缺少 WebView2 Runtime 或渲染超时/异常时自动回退至 DirectWrite。
  - 保留不抢焦点的原生 DirectWrite/Direct2D 候选浮窗（可手动切换，也作为自动回退路径），支持跟随系统的自动浅色/深色与高对比度主题、彩色字体渲染、软件 DC 回退与 Per-Monitor V2 DPI 定位。
  - 可在**全局设置 → 常规**中切换候选框布局：竖排（默认）或单行横排。
  - 支持数字键、空格或鼠标左键选词，支持悬停高亮、翻页按钮与滚轮翻页，以及面向现代应用宿主渲染的 TSF 候选 UIElement/Behavior。
- **输入法指示器与状态菜单**：
  - 显示当前输入法图标或简短标签（英文键盘显示 `A`），悬停提示显示输入法名称。
  - 右键菜单顶部展示插件提供的动态状态动作与子菜单（如 Rime 方案选择、中英文标点切换），底部保留设置与服务控制命令。
- **设置与快捷键**：
  - 支持添加、删除和排序已启用输入法；独立添加窗口按语言分组，有非键盘输入法的语言排在前面。
  - 可配置轮换快捷键（默认 `Ctrl+Space`）及直接切换第 1～5 项（默认 `Ctrl+Alt+1…5`）；全局快捷键和引擎按键列表选项均支持快捷键录制与手动编辑。
  - 提供第三方拼音词库加载状态页，自动后台热重载词库。
  - **全局设置 → 插件**只读展示已发现 addon 的状态，支持独立插件包发现。
  - 支持简体中文、繁体中文、日语、韩语、英文 UI 以及跟随系统语言。
- **环境兼容与诊断**：
  - 普通桌面 TSF 激活后自动在后台启动 Core；安装器提供可选登录启动项。
  - 支持 UAC 提权桌面应用、AppContainer 受限输入传输，以及通过显式 Pipe 规则实现的 Sandboxie 宿主共享。
  - Core 默认持久化 Fcitx5 引擎日志（默认 `Info`，开启详细日志后即时切到 `Debug`），开启详细日志后另为 Core、TSF 和 Settings 记录结构化开发日志（含 Settings 退出与异常诊断；结构化日志不记录输入文本）。

## 安装

[Nightly 发布](https://github.com/WAAutoMaton/fcitx5-windows/releases/tag/latest)提供四种 x64 安装包和四种 ARM64 安装包，并附带 SHA256 校验文件。x64 安装包适用于 Windows 10 x64 1809（build 17763）及以上版本，包含 x64 Core、x64/x86 TSF DLL 和 Settings：

- `base`：内置 `fcitx5-chinese-addons` 与 3 套基础双态 WebView 皮肤（`macos-default`、`win11-fluent`、`black-gold`）。
- `full`：内置 `fcitx5-chinese-addons`、`fcitx5-hangul`、`fcitx5-mozc`、`fcitx5-rime`、`fcitx5-skk`、`fcitx5-table-extra`、`fcitx5-wenzhounese` 和 `fcitx5-zhuyin`，并额外附带来自 `fcitx5-theme-collection` 的 10 套双态 WebView 皮肤。

每种版本均提供两种运行库组合：

- `Fcitx5-<run>-<base|full>-x64-setup.exe`：附带 Visual C++ 和 Windows App Runtime 安装程序。
- `Fcitx5-<run>-<base|full>-x64-no-runtime-setup.exe`：需预先为当前用户安装 Visual C++ 运行库和 x64 Windows App SDK 1.8 Framework/DDLM >= `8000.994.2142.0`。

ARM64 `base`/`full` 安装包也各自提供两种运行库组合：

- `Fcitx5-<run>-<base|full>-arm64-setup.exe`：附带 ARM64 Visual C++ 和 Windows App Runtime 安装程序。
- `Fcitx5-<run>-<base|full>-arm64-no-runtime-setup.exe`：需预先为当前用户安装 ARM64 Visual C++ 运行库和 ARM64 Windows App SDK 1.8 Framework/DDLM >= `8000.994.2142.0`。

ARM64 包面向 Windows 11 ARM64 build 22000 及以上版本，使用可在 Windows on Arm x86 模拟环境运行的 x86 Inno Setup 引导程序。安装的 Core、Renderer、Settings、helper 和插件均为原生 ARM64；`tsf/fcitx5-arm64.dll` 为 **ARM64X** 混合二进制（同时覆盖原生 ARM64 与 Prism 模拟 x64 进程），并附带 `tsf/x86/fcitx5-x86.dll` 覆盖 32 位应用，全部共享 ARM64 Core。微软运行库安装器均已锁定 SHA256 与签名（其中 ARM64 VC++ Redistributable 使用 x86 引导程序，Windows App Runtime ARM64 使用原生 ARM64 安装器）。x64 包仍使用 x64 Core 和 x64/x86 TSF。安装器将运行树部署到 Program Files，配置安装发起用户的输入法并启动 Core。可选登录启动默认不勾选，且遵守手动关闭服务状态。详见[安装说明](docs/windows-installer-design.md)。

升级时完整暂存新版并在等待重启期间保持当前版本可用，暂存成功返回 `3010`，重启 Windows 后完成提交。状态查询、取消与恢复见[重启升级说明](docs/windows-reboot-upgrade-design.md)。

卸载安装器管理的版本请使用开始菜单中的 **Uninstall Fcitx5** 或 Windows 已安装应用列表。用户数据与共享运行库会保留；被占用的文件将在重启 Windows 后完成删除。下文 PowerShell 注册脚本仅用于开发部署。

## 构建与部署

环境要求：CMake 3.27+、Git、MSYS2 `clang64`（x64）或 `clangarm64`（原生 ARM64）依赖、独立 LLVM（配合 MSVC 14.52+ 时需 LLVM 22+）、ImageMagick，以及带 C++ 工具、Windows SDK、ATL、MSBuild 和 NuGet 的 Visual Studio。运行 Settings 还需对应架构的 Visual C++ 运行库和 Windows App SDK 1.8 Framework/DDLM >= `8000.994.2142.0`。完整依赖与路径见[前置条件](docs/build.md#prerequisites)。

在仓库根目录的 Windows PowerShell 中运行以下命令构建并部署 `base` 版：

```powershell
./scripts/build-and-deploy.ps1
```

脚本会初始化固定版本子模块、应用 Windows 补丁，构建 AMD64 Release 版 Core/Settings、x64/x86 TSF DLL 及安装/升级 helper，运行默认 TSF CTest 测试集，并使用经过 SHA256 校验的预编译词典/模型数据部署到 `dist/pinyin`。后续运行会自动复用构建缓存。

使用同一次构建的 SDK 补齐 `full` 版全部插件与额外 WebView 皮肤：

```powershell
./scripts/build-plugins.ps1 -CorePrefix ./build/all/prefix -Prefix ./dist/pinyin
./scripts/deploy-themes.ps1 -Prefix ./dist/pinyin
```

额外插件构建需要 Git LFS、匹配的 `clang64` librime/方案数据包、注音依赖的 GLib/Berkeley DB、SKK 依赖的 GLib/`libgee`/`json-glib` 以及 Mozc 依赖的 Python 3，详见[插件构建说明](docs/build.md#independent-input-method-plugins)。

更新已有部署前，请先选择**关闭服务**并关闭加载其 TSF DLL 的应用程序。自定义路径、单独构建与集成验证见[构建选项和部署详情](docs/build.md)。

## 输入法插件

输入法可作为独立引擎或资源包构建和安装。`fcitx5-chinese-addons` 随 Core 一起构建；`fcitx5-table-extra` 复用 base 的 `table` 引擎提供 25 张码表；`fcitx5-hangul` 附带由固定版本 libhangul 源码构建的 `libhangul-1.dll` 与汉字/符号词典；`fcitx5-zhuyin` 附带由固定版本 libpinyin 源码构建的 libzhuyin 与编译模型；`fcitx5-skk` 附带由固定版本 libskk 源码构建的 `libskk.dll`、规则定义与 `SKK-JISYO.L`；`fcitx5-mozc` 采用内嵌数据的进程内 `libmozc.dll`；Rime 随包提供共享方案与 OpenCC 数据。

### 安装与启用

插件可安装到以下任一位置：

| 位置 | 用途 |
| --- | --- |
| `%LOCALAPPDATA%/Fcitx5/plugins/<插件包名>` | 当前用户安装，无需管理员权限 |
| `<Core 安装目录>/plugins/<插件包名>` | 随 `bin/Fcitx5.exe` 一起保存的便携部署 |

1. 在输入法指示器右键菜单中选择**关闭服务**。
2. 将包的 `bin`、`lib`、`share`、`licenses` 目录放入 `<插件包名>`（`lib/fcitx5` 放引擎 DLL，`bin` 放私有依赖 DLL，`lib`/`share` 放资源）。Core 扫描直接子目录，同时兼容旧的 `plugins/bin`、`plugins/lib`、`plugins/share` 共用布局。
3. 选择**重启服务**，打开**输入法设置**，将新输入法加入已启用列表。

更新或移除插件前同样先关闭服务，完成后重启；删除 `<插件包名>` 即可移除独立插件包。**全局设置 → 插件**展示已发现 addon 的已加载、未加载或已禁用状态，并提供个人插件目录入口。

### 兼容要求

各插件的构建与打包步骤见各自仓库。插件必须匹配 Core 的架构、Fcitx5/libime 版本、Windows 补丁、Clang Windows GNU 工具链及运行库，并共享宿主提供的 Core/libime 公共运行库。完整布局与 SDK 说明见 [Windows 插件指南](docs/windows-plugins.md)。

## 运行

### 开发部署注册

```powershell
./win32/scripts/install.ps1
```

需要时脚本会请求管理员权限。请保持完整的 `dist/pinyin` 目录树，并重新打开加载过旧 DLL 的应用。使用 `Win+Space` 选择 Fcitx5（若缺失请在 Windows 中文语言选项中添加），激活后 Core 自动启动。

注销开发部署前先选择**关闭服务**，再执行：

```powershell
./win32/scripts/uninstall.ps1
```

重新打开应用以卸载已加载的 DLL。预览、备用路径与占用排查见[注册和 DLL 管理](docs/build.md#registration-and-dll-management)。

### 日常输入与切换

- 使用配置的轮换快捷键（默认 `Ctrl+Space`）或左键点击指示器按已启用列表顺序轮换，自动跳过不可用条目。
- 默认列表为英文键盘和拼音；可在设置中添加双拼、码表、Hangul、Mozc、SKK、Rime、温州话、注音或多语言键盘。
- 使用空格、数字键或鼠标左键选词（支持悬停高亮、翻页按钮与滚轮翻页）；切换输入法或失去焦点时取消未完成的预编辑。
- 在**全局设置 → 快捷键**中配置轮换键及第 1～5 项直切键（清空即禁用）。直切按列表原始位置生效，目标不存在或不可用时透传按键。
- 中英文标点通过指示器状态菜单切换，拼音、双拼及使用标点模块的码表共享同一状态。
- 选中 Rime 后，可通过状态菜单的方案子菜单切换方案，或按 `F4` 打开候选式方案选单。详见[状态菜单说明](docs/windows-status-menu-design.md)。

### 指示器菜单与设置

右键点击输入法指示器，顶部展示当前引擎的状态动作和子菜单，底部固定提供五项命令：

- **输入法设置**：管理已启用列表（即时保存）、编辑引擎选项（点击**应用**保存）并查看第三方拼音词库状态。
- **重启服务**：启动或重启 Core；若 Settings 原本已打开则自动重新打开。
- **关闭服务**：停止 Core 和 Settings，并暂停自动启动，直到再次重启服务。
- **用户数据文件夹**：打开 `%APPDATA%/Fcitx5`（含配置与拼音学习数据）。
- **关于**：显示架构、CI 编号、commit 及项目/许可证链接。

**全局设置**包含五个分页：

- **常规**：选择 UI 语言（应用后重启服务更新 Core 与 Settings；原生菜单和关于窗口在后台刷新）以及候选框布局（**竖排**或**横排**）。
- **插件**：只读查看已发现 addon，并可打开个人插件目录。
- **皮肤**：切换 **WebView**（默认，内置 `win11-fluent`）与原生 **DirectWrite** 渲染模式、查看 WebView2 Runtime 与渲染器状态、选择内置或用户皮肤，并可一键打开用户皮肤目录（`%APPDATA%/Fcitx5/skins`）。用户皮肤支持单文件 `.conf`/`.json`/`.css`、皮肤目录及 `.zip` 皮肤包（兼容 `fcitx5-macos` 与 `fcitx5-js`），同名 ID 优先覆盖内置皮肤，渲染器自动拦截所有外网请求。详见[WebView 皮肤设计](docs/windows-webview-skin-design.md)。
- **快捷键**：配置输入法轮换与第 1～5 项直切快捷键。
- **开发者选项**：即时切换详细日志并打开 `%LOCALAPPDATA%/Fcitx5/logs`。Core 默认持久化引擎日志（默认 `Info`，开启详细日志后为 `Debug`），详细模式同时为 Core、TSF 和 Settings 写入结构化 JSON Lines 日志。日志按 8 MiB 和 UTC 日期自动轮转，保留 7 天并执行 512 MiB 目录配额。详见[开发诊断](docs/windows-developer-logging-design.md)。

### 词库与特殊环境

- **第三方拼音词库**：将兼容的 Fcitx5/libime 二进制 `.dict` 文件放入 `%APPDATA%/Fcitx5/pinyin/dictionaries` 即可自动加载。详见[词库详情](docs/pinyin.md#third-party-dictionaries)。
- **Sandboxie**：按[宿主共享配置指南](docs/windows-sandboxie-design.md)放行 Pipe，且要求宿主 Core 已运行。
- **现代应用 / AppContainer**：CI/Nightly 安装包默认声明现代 TSF category，本地构建需显式传入 `-ModernApps` 并重新注册。要求宿主 Core 已运行，AppContainer 菜单仅保留设置入口。详见[现代应用支持](docs/windows-modern-apps-design.md)。
- **UAC 提权桌面应用**：连接已运行的普通权限宿主 Core，并将服务操作交由宿主执行。详见[UAC 提权客户端说明](docs/windows-uac-ipc-design.md)。

## 文档

- [构建、部署与验证](docs/build.md)
- [Windows 安装说明](docs/windows-installer-design.md)
- [延迟重启升级与恢复](docs/windows-reboot-upgrade-design.md)
- [x86 TSF 构建、部署与验证](docs/windows-x86-tsf-design.md)
- [UAC 提权客户端与宿主服务控制](docs/windows-uac-ipc-design.md)
- [输入法架构与单独构建](docs/pinyin.md)
- [Windows 输入法插件设计与独立构建](docs/windows-plugins.md)
- [Windows 设置设计](docs/windows-settings-design.md)
- [输入法状态菜单与 Rime 方案](docs/windows-status-menu-design.md)
- [候选窗渲染](docs/windows-candidate-rendering.md)
- [WebView 候选窗渲染与皮肤](docs/windows-webview-skin-design.md)
- [UI 语言与国际化](docs/windows-ui-localization-design.md)
- [Sandboxie 宿主共享与配置](docs/windows-sandboxie-design.md)
- [现代应用传输与 TSF UIElement](docs/windows-modern-apps-design.md)
- [开发日志与 Settings 诊断](docs/windows-developer-logging-design.md)

## 致谢

- [fcitx5](https://github.com/fcitx/fcitx5)：LGPL-2.1-or-later
- [weasel](https://github.com/rime/weasel)：GPL-3.0-only
- [fcitx5-webview](https://github.com/fcitx-contrib/fcitx5-webview)：GPL-3.0-or-later
- [fcitx5-theme-collection](https://github.com/fcitx-contrib/fcitx5-theme-collection)：CC-BY-4.0
