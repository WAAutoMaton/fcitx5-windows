# Fcitx5 Windows 开发指南

本文件适用于整个仓库。子目录中的 `AGENTS.md` 更具体时，以子目录规则为准。默认使用中文沟通，代码标识符、接口名和命令保留原文。

## 项目定位

- 使用 C++20、CMake、PowerShell 和 Windows SDK 的 Fcitx5 Windows 移植版本，最低支持 Windows 10 1809 x64（build 17763）。
- 根工程、`win32` TSF 工程和 `win32/settings` WinUI 工程彼此独立，不得混用它们的编译器、头文件、运行库或构建缓存。
- Core 是独立进程，TSF DLL 加载到应用进程；两者通过用户级 Named Pipe 通信，不跨进程共享 C++ 对象、分配器或引擎 ABI。Settings 也通过 IPC 访问 Core。
- `win32/ipc/protocol.h` 的协议变更必须同步更新 Core、TSF DLL 和 Settings。x64/x86 与 ARM64X/x86 TSF 使用独立构建树，分别共享同架构 64 位 Core（x64 Core 或 ARM64 Core）；CI 构建并打包 x64 与 Windows 11 ARM64（ARM64 Core + ARM64X/x86 TSF）。
- 报告结果时明确区分自动化 probe、免注册测试和真实系统/应用验证。

## 目录与文档

- `src/`、`CMakeLists.txt`：Core 宿主和根工程。
- `win32/dll/`、`win32/tsf/`、`win32/ipc/`：COM/注册、TSF、候选窗（DirectWrite 与 WebView 分层上屏）、语言栏和 Pipe 客户端。
- `win32/render/`、`win32/skins/`：独立单实例 WebView2 离屏渲染进程（`Fcitx5Renderer.exe`）与内置基础皮肤配置。
- `win32/settings/`：独立 WinUI 3 Settings 工程。
- `win32/setup/`、`installer/`：安装/卸载 helper、延迟升级维护程序与 Inno Setup 7 打包脚本。
- `fcitx5/`、`libime/`、`plugins/`、`themes/`、`windows-cross/`：固定版本子模块。未经要求不得升级或提交子模块版本变化。
- `scripts/`、`win32/scripts/`、`win32/tests/`：构建、部署、主题打包、测试与注册辅助脚本。
- 文档索引：
  - 构建、架构与插件：`docs/build.md`、`docs/pinyin.md`、`docs/windows-plugins.md`
  - UI 与渲染：`docs/windows-settings-design.md`、`docs/windows-candidate-rendering.md`、`docs/windows-webview-skin-design.md`、`docs/windows-status-menu-design.md`、`docs/windows-ui-localization-design.md`
  - 隔离、权限与日志：`docs/windows-sandboxie-design.md`、`docs/windows-modern-apps-design.md`、`docs/windows-uac-ipc-design.md`、`docs/windows-developer-logging-design.md`
  - 安装、双架构与升级：`docs/windows-installer-design.md`、`docs/windows-x86-tsf-design.md`、`docs/windows-reboot-upgrade-design.md`

## 架构边界

### 工具链与进程部署

- **根工程（Core）**：MSYS2 `clang64`（ARM64 使用 `clangarm64`），默认关闭 X11、Wayland、DBus、server 和上游 keyboard engine。Windows `StandardPaths` 要求宿主位于安装树的 `bin`，资源位于 `share`/`share/fcitx5`。
- **TSF 工程（`win32`）**：独立 LLVM（配合 MSVC 14.52+ 时需 LLVM 22+，`clang`/`clang++`/`llvm-rc`）+ Windows SDK/ATL；TIP（x64/x86 及由 ARM64 + ARM64EC 切片链接而成的 ARM64X `fcitx5-arm64.dll`）、helper、渲染器（`Fcitx5Renderer.exe`）与原生翻译库统一静态链接 MSVC CRT，部署前审计普通和延迟 PE imports（ARM64X 另审计 LoadConfig/DVRT 与 COM 导出）。
- **Settings 工程（`win32/settings`）**：独立 MSBuild 工程与动态 CRT（framework-dependent Windows App SDK 1.8）。共享翻译、日志和协议源码在各工程分别编译，不共享运行库二进制。
- TSF 激活后在后台启动相邻安装树中的 `bin/Fcitx5.exe`；部署树中的 Settings 位于 `settings/Fcitx5Settings.exe`，WebView2 离屏渲染进程位于 `render/Fcitx5Renderer.exe`（WebView 模式下由 Core 按固定相对路径单实例拉起）。部署脚本不执行注册、注销或服务启动。

### 线程、IPC 与安全隔离

- Core 主线程拥有核心状态，Pipe 服务线程通过 `EventDispatcher` 投递请求。TSF 文档编辑必须在正确的 edit session 中执行，校验原始 context、代次和快照，拒绝迟到请求写入新焦点。
- 按键测试回调只观察状态，不执行 IPC 或编辑；按键是否消费以 Core 回复为准。IPC 使用用户/session 范围 Named Pipe、ACL 与可取消 overlapped I/O，超时请求不重放，跨进程故障不提供 exactly-once 保证。
- 当前 IPC 为 **v21**，覆盖输入法目录与有序列表、引擎与共享插件配置（`GetAddonConfig`/`SetAddonConfig`，如 `chttrans`）、全局配置与 7 槽快捷键、只读插件/词库/皮肤查询、渲染帧通道附着（`AttachRenderChannel`）、候选动作与悬停、状态菜单查询/动作及结构化 `ErrorReply` 错误契约。
- 桌面与 Sandboxie Pipe 名保留历史 `v2` 前缀；AppContainer 使用专用 `-input` 入口，服务端校验实际 token 并限制消息白名单（允许输入、只读全局配置、限流 `OpenSettings`、候选动作、`AttachRenderChannel` 与 `HoverCandidate`）与资源额度，拒绝 `GetAddonConfig`/`SetAddonConfig`、`GetSkins`、状态菜单及配置写入。
- Sandboxie 和 AppContainer 均不启动本地 Core/Settings/Renderer；Core、Settings 与 `Fcitx5Renderer.exe` 均拒绝在受限或未知环境启动。Sandboxie 安全模式的匿名 token 兼容仅限已有用户 DACL 保护的管理入口。
- 桌面管理入口支持同用户/session 的 UAC linked-token 登录匹配，`sameLogin()` 保持严格。提权或 elevation 查询失败的桌面 TSF 将服务操作路由给已运行的宿主 Core，连接失败不回退到本地提权启动。
- 服务互斥和手动停止状态按当前用户/session/logon 维度管理，仅重启服务可解除停止状态。服务控制不得按进程名强制结束用户应用。

### 核心功能与配置约定

- **候选窗与渲染**：候选 UIElement/Behavior 与 popup 定位分离，支持竖排（默认）与单行横排布局。默认启用服务端 WebView 皮肤渲染（默认皮肤 `win11-fluent`，由 `Fcitx5Renderer.exe` 离屏渲染并经只读共享内存帧池送至 TSF `LayeredCandidateWindow` 上屏；缺失 Runtime 或异常时自动回退 DirectWrite/Direct2D）。候选动作绑定原 context、稳定候选代次与索引。受限/密码/只读/禁用 context 透传按键。
- **状态菜单与标点**：通用桥接读取 Fcitx `StatusArea` / `Action/Menu`，桌面 `HMENU` 与系统托管 `ITfMenu` 均使用冻结视图，动作绑定原 context、输入法与菜单代次。中英文标点由上游 `punctuation` 模块管理（`conf/punctuation.conf`），TSF 将空闲 OEM 标点与 Shift+数字交由 Core 决定转换或消费。
- **繁简转换（OpenCC）**：`base` 默认启用 OpenCC 版 `chttrans`（含 `share/opencc` 配置与词典），Core 对预编辑、候选词及提交文本应用 `OutputFilter`/`CommitFilter`。支持通过状态菜单与全局快捷键（默认 `Ctrl+Shift+F`）在受支持的中文输入法（`zh_CN`/`zh_HK`/`zh_TW`/`wuu`/`yue`）中切换，Settings 常规页暴露引擎（`OpenCC`/`Native`）及 S2T/T2S 方案。
- **全局配置与国际化**：UI 使用 gettext + 各工具链按 `cmake/native-boost-lock.json` 匹配已安装 Boost 头文件版本独立构建的 Boost.Locale（当前锁定 1.92/1.93），支持简中、繁中、日、韩、英及跟随系统。`conf/windows-ui.conf` **v6** 保存 UI 语言、详细日志开关、7 槽全局快捷键（轮换 `Ctrl+Space`、直切 1–5 `Ctrl+Alt+1…5`、繁简切换 `Ctrl+Shift+F`）、候选框布局、渲染模式与当前皮肤，并兼容 v1–v5 迁移（与旧快捷键冲突时置空新增槽位）。语言设置重启服务生效；其余配置与快捷键即时生效（候选布局在下一次 `KeyReply` 生效）。
- **日志边界**：Core 默认持久化纯文本引擎日志（`fcitx5-YYYYMMDD.log`，默认 `Info`，开启详细日志后切至 `Debug`，上游 `key_trace` 保持关闭）。结构化 JSON Lines 详细日志仅记录诊断元数据，不记录按键字符/Unicode、输入/候选文本、payload、配置值、窗口标题或用户路径。
- **输入法、词库、插件与安装包**：`windowskeyboard` 提供多语言键盘透传条目；第三方拼音词库监听 `%APPDATA%/Fcitx5/pinyin/dictionaries` 的 `.dict`/`.disable` 文件。Core 扫描安装树与 `%LOCALAPPDATA%/Fcitx5/plugins` 直接子目录（插件变更需重启 Core）。`base` 含 `fcitx5-chinese-addons`（含 OpenCC）与 3 套内置皮肤；`full` 另含 `hangul`/`mozc`/`rime`/`skk`/`table-extra`/`wenzhounese`/`zhuyin` 插件与 10 套 `fcitx5-theme-collection` 双态皮肤。安装包提供 `base`/`full` × 含/不含运行库四种形态，默认启用延迟升级（重启前暂停双视图 COM 入口，重启后提交）。CI 默认启用 `UIELEMENTENABLED`/`IMMERSIVESUPPORT`（本地需 `-ModernApps`）；新增 category、profile 图标或注册元数据后需重新注册生效。

## 开始任务前

1. 运行 `git status --short`，保留用户已有修改；确认任务属于根工程、TSF 工程或两者桥接。
2. 检查目标目录的更具体 `AGENTS.md`、相关 CMake 文件和调用链。
3. 运行 `git submodule status`。缺少源码时使用 `git submodule update --init --recursive`；不要使用 `git submodule update --remote`。
4. 初始化子模块后按需运行 `scripts/apply-pinyin-patches.ps1`。补丁作用于子模块工作树，不要将其误判为需丢弃的修改，也不要创建子模块提交。

## 构建与验证

- AMD64 完整链路优先使用 `scripts/build-and-deploy.ps1`，用 `-Prefix`/`-BuildRoot` 隔离构建和部署；`-WhatIf` 无副作用。完整选项见 `docs/build.md`。
- 统一脚本构建 `base`；`full` 需再运行 `scripts/build-plugins.ps1 -CorePrefix <同次构建的 SDK 前缀> -Prefix <部署前缀>`（执行 `git lfs pull`，需 Git LFS 与匹配依赖，SDK 必须使用原 staging 路径）和 `scripts/deploy-themes.ps1 -Prefix <部署前缀>` 部署 `fcitx5-theme-collection` 双态主题。
- 状态菜单集成验证使用 `scripts/test-status-menu.ps1`（需独立 `FCITX5_UI_TEST` 构建，设置独立 `FCITX5_TEST_USER_ROOT`，`-Rime` 验证 Rime 方案动作，`-PeerTsfBuild` 增加跨架构并发）；根工程可启用 `-DENABLE_WINDOWS_STATUS_MENU_TESTS=ON` 运行 `test_windowsstatusmenu`。
- 根工程单独构建（仅构建 Core 宿主，不含 libime/插件/数据）：

  ```powershell
  cmake -B build/x86_64 -G Ninja -DCMAKE_BUILD_TYPE=Debug -DARCH=AMD64
  cmake --build build/x86_64
  ```

- ARM64 Core 使用 `-DARCH=ARM64` 与对应 `clangarm64` sysroot。编译器必须匹配目标工具链，先检查 PATH 和 CMake cache，不要改源码掩盖环境错误。
- TSF 工程在已初始化 VS/Windows SDK/ATL 环境中使用 `llvm-rc` 构建：

  ```powershell
  cmake -S win32 -B win32/build -G Ninja -DCMAKE_BUILD_TYPE=Debug
  cmake --build win32/build
  ctest --test-dir win32/build --output-on-failure
  ```

- 每次变更后必须完整运行一轮相关测试（包括对应工程的完整 `ctest` 及可隔离执行的集成/回归测试脚本），确认全部通过后再结束任务或提交推送；若因环境边界（如宿主机已运行用户服务占用 Named Pipe）导致某项集成测试无法执行，须明确报告原因和未验证范围。
- 修改 COM/TSF 行为时补充回归测试；先跑受影响目标，再扩大范围。真实系统派发、注册状态、物理 DPI 和安装器行为除非当次实测，否则明确标注待验证。
- 遵循各目录 `.clang-format`，需要时运行 `win32/scripts/format.ps1` 和 `win32/scripts/lint.ps1`。报告阻塞时提供实际命令、错误和未验证范围。

## 代码与系统安全

- 保持改动聚焦，复用现有抽象；未经要求不重写架构、升级依赖、创建提交或新分支。
- COM 方法检查输入指针、初始化输出、返回正确 HRESULT，妥善处理引用计数和失败路径；跨线程调用遵守 Core 事件循环与 TSF 线程边界。
- 真实输入依据 Core 结果消费按键并提交文本。
- `install.ps1`、`uninstall.ps1` 和 `release-tsf.ps1` 的真实注册、注销、提权、终止占用进程和系统输入法修改需用户明确要求；普通测试只使用 `-WhatIf`、模拟系统调用或隔离前缀。
- 不自动修改注册表、复制到系统目录、执行安装包、停止用户服务或按进程名结束应用。DLL 被占用时优先使用隔离构建目录；确认精确 DLL 路径后才可按授权处理占用。
- 修改完成后报告变更文件、行为影响、实际验证命令和剩余风险。不要在本文件追加单次修复、截图、构建目录或历史测试日志；长期设计写入对应 `docs/`。
- 文档编写原则：直接描述当前行为、前提和具体限制，避免无有效信息的防御性措辞（如重复的“不包含 xxx”“不代表 xxx”“不宣称 xxx”）；有实际意义的权限、隐私和验证边界应集中、清晰地说明。
