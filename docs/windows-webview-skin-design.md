# Windows 服务端 WebView 候选渲染与皮肤设计

本文档定义 Fcitx5 Windows 的服务端候选窗渲染（Server-Side Rendering，SSR）与皮肤系统方案，在保留现有 TSF 进程内 DirectWrite/Direct2D 渲染路径的基础上，新增单实例 WebView2 离屏渲染进程，兼容 `fcitx5-macos` 与 `fcitx5-js` 皮肤生态，并在 WinUI 3 设置程序中提供模式切换与皮肤管理。

## 设计目标与当前基线

当前基线升级为 IPC **v19**、`conf/windows-ui.conf` **v5**，在保留 TSF 进程内 DirectWrite/Direct2D 自绘候选窗（见 [候选渲染](windows-candidate-rendering.md) 与 [设置设计](windows-settings-design.md)）的基础上提供以下能力：

1. **单实例服务端渲染（SSR）**：WebView 渲染集中于当前用户会话的单一进程中执行；各宿主进程内的 x86/x64 TSF DLL 不加载浏览器运行库，仅通过共享内存接收已合成的预乘 BGRA 位图并提交上屏。
2. **复用前端与兼容皮肤生态**：直接复用 `fcitx-contrib/fcitx5-webview` 的前端渲染层（DOM 结构、SCSS 基线与 `globalThis.fcitx` 接口），重写 Windows 离屏宿主层，兼容 `fcitx5-macos`（`fcitx5-theme-collection`）与 `fcitx5-js` 皮肤包及自定义 CSS。
3. **无卡顿输入与性能核验**：按键消费与文档内预编辑同步链路同 WebView 渲染彻底解耦；建立帧代次精确同步、固定大画布子区域读回与超时热回退机制，配套端到端延迟基准测试核验无卡顿。
4. **全局设置“皮肤”标签页**：在 `Fcitx5Settings.exe` 的全局设置中新增**皮肤**分页，支持一键切换原生 DirectWrite 模式与 WebView 模式，并在 WebView 模式下查看当前生效皮肤、浏览与切换皮肤、一键打开皮肤文件目录。

---

## 总体架构与进程划分

### 合并至 Core 与独立渲染进程对比

| 维度 | 方案 A：合并在 `Fcitx5.exe`（Core 进程） | 方案 B：独立单实例 `Fcitx5Renderer.exe`（采用） |
| --- | --- | --- |
| 工具链与 ABI | 冲突：Core 使用 MSYS2 `clang64`（GNU ABI / `libc++`），与 WebView2 SDK、C++/WinRT `Windows.UI.Composition` 的 MSVC ABI 不兼容 | 一致：归入 `win32/render/`，使用与 TSF 相同的 LLVM + Windows SDK（MSVC ABI）独立构建 |
| 故障隔离 | WebView2 子进程异常、GPU 驱动挂起或病态 CSS 会阻塞甚至终止输入法引擎 | 渲染进程崩溃或卡死不影响按键解码与词句提交，TSF 即时自动回退至本地 DirectWrite |
| 内存与生命周期 | 切回 DirectWrite 模式后难以彻底卸载进程内 COM/Chromium 资源 | 切回 DirectWrite 模式时直接退出 `Fcitx5Renderer.exe`，完整释放浏览器进程树内存且不丢失引擎状态 |
| 线程模型 | Core `EventLoop` 需额外桥接 STA UI 消息泵 | 渲染进程主线程天然作为 STA 消息循环托管 WebView2 与 DirectComposition |

### 进程拓扑与职责边界

```mermaid
flowchart LR
    TSF["应用进程 TSF DLL (x86/x64/UAC/AppContainer)"] -->|"1. KeyDown / CandidateAction (Named Pipe)"| Core["宿主 Core 进程 (bin/Fcitx5.exe)"]
    Core -->|"2. 立即返回 KeyReply (含代次与兜底候选)"| TSF
    Core -->|"3. 异步推送最新候选快照与皮肤指令"| Renderer["单实例渲染进程 (render/Fcitx5Renderer.exe)"]
    Renderer -->|"4. 写入当前焦点专属只读共享内存槽 + 帧就绪事件"| TSF
    Settings["设置程序 (settings/Fcitx5Settings.exe)"] -->|"模式切换 / GetSkins / 切换皮肤"| Core
```

- **Core（`bin/Fcitx5.exe`）**：唯一配置写入者、输入法状态权威源与进程协调者。仅当运行环境为 `HostServices` 且全局配置启用 `WebView` 模式时，按自身安装树固定绝对路径拉起相邻 `render/Fcitx5Renderer.exe`（不搜索 `PATH`，不接受外部传入路径，遵守会话手动停止状态）。
- **Renderer（`render/Fcitx5Renderer.exe`）**：每登录会话单实例运行（由会话级 Named Mutex 保护），拒绝在 Sandboxie、AppContainer、低完整性或未知环境中启动。仅与本地宿主 Core 建立受认证控制通道，负责托管离屏 WebView2、解析皮肤资源并将渲染结果写入目标连接的共享内存帧池。
- **TSF DLL（`win32/tsf/`）**：保持无外部动态运行库依赖。收到 `KeyReply` 后立即完成按键消费、文档 composition 更新与 `CandidateUIElement` 快照发布；在允许自绘候选浮窗时，根据激活模式选择原有的 `CandidateWindow`（DirectWrite）或极简的 `LayeredCandidateWindow` 将帧画上屏幕。

---

## 高性能跨进程帧传输与上屏方案

### 异步解耦与代次合并

1. **按键主路径零阻塞**：`WindowsPipeServer` 在 Core 主线程生成 `KeyReply` 后立即写回客户端 Pipe，绝不在 `KeyDown` 同步回复前等待 WebView 排版或光栅化。
2. **最新代次覆盖（Latest-Wins Coalescing）**：Core 向 Renderer 推送渲染状态 `{contextId, candidateGeneration, skinRevision, dpi, workAreaWidth, workAreaHeight, layout, systemDark, accentColor, preedit, candidates, selected, hasPrev, hasNext}`。若高速连续击键期间 Renderer 尚在处理旧帧，挂起槽直接覆盖为最新 `candidateGeneration`，跳过已被取代的中间帧，消除排队积压。

### 共享内存帧池与跨沙盒隐私隔离

为避免通过 Named Pipe 拷贝 MB 级位图造成的内核缓冲开销与 `kMaxPayloadSize` 限制，同时防止非焦点进程跨连接旁路读取当前输入候选画面，帧传输采用**按焦点连接隔离的匿名页文件共享内存（Anonymous File Mapping Section）+ 内核句柄复制**：

- **连接专属只读映射**：
  - Core（`WindowsRenderCoordinator::attachChannel`）通过 `CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, ...)` 为当前活动客户端创建并初始化一块包含 **3 个槽位（Triple Buffer，每槽 4 MiB，`kRenderPoolVersion = 2`）** 的共享内存区与一个自动重置帧就绪 `Event`。三缓冲保证“TSF 正在读取上屏槽 A、最新完成槽 B 待读、Renderer 正在写入槽 C”全程无锁互不阻塞。
  - 复用 `win32/ipc/pipeidentity.h` 中 `DuplicateHandle` 跨边界分发句柄的模型：Core 将可写 Section 句柄（`FILE_MAP_WRITE`）和 `EVENT_MODIFY_STATE | SYNCHRONIZE` 事件句柄复制给单实例 Renderer；对已通过身份校验的焦点连接（含普通桌面、x86 WOW64、Sandboxie 及 AppContainer `-input` 连接），以最小权限复制**仅含 `FILE_MAP_READ` 的 Section 句柄**和**仅含 `SYNCHRONIZE` 的帧事件句柄**至目标客户端进程，通过 IPC 下发固定 64 位句柄值（UAC 提权进程在普通权限 Core 下无法打开 `PROCESS_DUP_HANDLE`，通道附着返回不可用并自动回退本地 DirectWrite）。
  - **安全与隐私属性**：
    1. 客户端（即使为受陷的 AppContainer 进程）仅持有内核层只读映射权限，调用可写 `MapViewOfFile` 会被内核直接拒绝，无法篡改头部破坏服务或其他进程；
    2. 非当前焦点的后台应用进程不会收到活动焦点 `contextId` 的帧写入，失焦时立即停止向旧连接投递像素，杜绝后台进程窥探其他应用的输入候选词。

- **跨架构固定内存布局（`win32/ipc/renderframe.h`，`kRenderPoolVersion = 2`）**：
  所有字段使用显式宽度整数与 `alignas(64)` 对齐（固定 512 字节），确保 x86 TSF 与 x64 Renderer 二进制布局完全一致：

```cpp
struct alignas(64) SharedFrameSlotHeader {
    std::atomic<uint64_t> sequence; // Seqlock：奇数表示写入中，偶数表示可读稳定帧
    uint64_t contextId;
    uint64_t revision;              // 单调递增视觉版本号（用于帧匹配与防旧帧回退）
    uint64_t candidateGeneration;
    uint64_t skinRevision;
    uint32_t dpi;
    uint32_t widthPx;               // 裁剪后整图物理像素宽（含外阴影）
    uint32_t heightPx;              // 裁剪后整图物理像素高（含外阴影）
    uint32_t strideBytes;           // 行跨度（widthPx * 4）
    int32_t  contentInsetLeftPx;    // 面板主体相对整图左边缘内缩（扣除阴影/挂件外扩）
    int32_t  contentInsetTopPx;     // 面板主体相对整图上边缘内缩
    int32_t  contentInsetRightPx;
    int32_t  contentInsetBottomPx;
    uint32_t pixelOffsetBytes;      // 槽内像素起始偏移
    uint32_t pixelByteCount;        // 实际有效字节数
    uint64_t producedTickUs;        // 产出时间戳（微秒）
    uint32_t hoverSerial;           // 悬停刷新序号
    uint16_t candidateRectCount;    // 候选项命中矩形数量（最多 32）
    uint8_t  hitFlags;              // prevEnabled / nextEnabled / hoverSupported
    uint8_t  hoverTargetKind;       // 当前悬停目标类型
    int32_t  hoverTargetIndex;      // 当前悬停候选项索引
    uint32_t reserved0;
    RenderHitRect prevPageRect;
    RenderHitRect nextPageRect;
    RenderHitRect candidateRects[32];
    uint8_t  reservedPad[104];
};
```

### TSF 端极简上屏（`LayeredCandidateWindow`）

现有 DirectWrite 候选窗使用不透明矩形 `ID2D1HwndRenderTarget`，无法呈现 WebView 皮肤的圆角外透明区域、CSS `box-shadow` 半透明阴影及异形装饰挂件。WebView 模式下 TSF 侧采用分层窗口上屏路径：

1. **窗口样式与命中穿透**：使用 `WS_POPUP` 配合 `WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED`，在 `WM_MOUSEACTIVATE` 返回 `MA_NOACTIVATE` 保持宿主输入焦点。`WM_NCHITTEST` 对面板主体与有效命中区域返回 `HTCLIENT`，对外围透明阴影及透明圆角区域返回 `HTTRANSPARENT`。
2. **鼠标交互与悬停高亮**：每帧共享内存槽原子携带候选项、上一页/下一页按钮的相对物理像素命中区域与皮肤能力标志（`prevEnabled`、`nextEnabled`、`hoverSupported`）。TSF 端处理左键点击选词（`CandidateAction::Finalize`）、点击启用的皮肤翻页按钮及滚轮翻页（`CandidateAction::PagePrev` / `PageNext`）；当皮肤启用悬停行为（`HoverBehavior` 为 `Add` 或 `Move`）时，仅在命中项切换或鼠标移出时通过 `HoverCandidate` 经 Core 转发给 Renderer 刷新悬停帧（以 `hoverSerial` 标识，不计入超时回退预算）。
3. **读取与边界校验**：帧事件触发后（合并投递至 TSF 所属线程），读取 `latestSlot` 并按 Seqlock 校验前后 `sequence` 一致且为偶数；严格验证 `contextId` 与当前焦点、`candidateGeneration` 与最新已应用快照一致，同时校验 `widthPx`、`heightPx`、`strideBytes`、`pixelOffsetBytes + pixelByteCount` 均未越出映射视图大小。
4. **锚点对齐与工作区裁剪**：定位时以“扣除 `contentInsetLeftPx / contentInsetTopPx` 后的面板主体左上角”对齐 TSF `GetTextExt` 转换后的物理光标锚点，使外发光/阴影自然向外延伸而不推偏候选文字；主体矩形按显示器工作区边界与上下翻转策略修正（复用现有 PMv2 DPI 与多屏定位规则）。
5. **单次系统调用上屏**：将校验后的预乘 BGRA8 像素拷入预分配复用的本地 `DIBSection`，调用 `UpdateLayeredWindow(window_, screenDc, &windowPos, &windowSize, memDc, &origin, 0, &blendPreMultiplied, ULW_ALPHA)` 直接交由 DWM 合成。该路径无需在每个宿主进程内初始化 D3D11 设备，在桌面、x86、UAC、Sandboxie、AppContainer、RDP 与软件渲染环境下表现一致。

---

## WebView 渲染引擎与皮肤兼容设计

### `fcitx5-webview` 复用评估与边界划分

`fcitx-contrib/fcitx5-webview` 包含前端 TypeScript/SCSS 渲染包与基于 `webview/webview` 的 C++ 窗口封装两层，复用策略如下：

| 层级 | `fcitx5-webview` 原实现 | 复用结论 | 理由与处理方式 |
| --- | --- | --- | --- |
| **Web 前端层**（DOM 结构、SCSS、`globalThis.fcitx` 接口） | 维护 `#fcitx-theme`、`.fcitx-decoration` 九宫格、`.fcitx-panel`、`.fcitx-candidate-background` 防圆角鬼影层及亮暗/强调色状态类 | **直接复用** | `fcitx5-macos` 与 `fcitx5-js` 皮肤的预置参数映射及自定义 CSS 选择器强依赖此 DOM 层级与类名规范；直接复用前端源码编译内联资源包可保证最高兼容性，仅需注入轻量级 Windows 尺寸测量与帧信标桥接脚本 |
| **C++ 宿主包装层**（`webview/webview` + 补丁） | 面向单进程直接创建屏幕可见原生窗口（`NSPanel` / 可见 `HWND`），不支持无窗口合成捕获、帧代次同步与共享内存输出 | **重新编写** | 在 `win32/render/` 中直接基于官方 `WebView2.h`（静态链接 `WebView2LoaderStatic.lib`）与 `ICoreWebView2CompositionController` 编写专用离屏宿主 |

### 离屏捕获管线与无闪烁帧同步

WebView2 不提供类似 CEF `OnPaint` 的同步 CPU 像素回调，而传统的 `PrintWindow(PW_RENDERFULLCONTENT)` 阻塞开销大（> 15–30 ms），CDP `Page.captureScreenshot` 存在 PNG 编码与 Base64 往返开销。本方案采用 **Visual Hosting + Windows Graphics Capture（`CreateFromVisual`）+ 固定大画布像素信标同步**：

```mermaid
sequenceDiagram
    participant C as Core
    participant R as Fcitx5Renderer (STA + D3D11)
    participant W as WebView2 (固定虚拟画布)
    participant G as Direct3D11CaptureFramePool
    participant T as TSF (LayeredCandidateWindow)

    C->>R: RenderRequest(rev, gen=42, dpi=144, candidates)
    R->>W: PostWebMessage (更新 DOM + 测量包围盒/命中区 + 写入顶部像素信标 rev48/dpi/hover)
    W-->>G: DirectComposition 提交新视觉帧
    G->>R: FrameArrived (ID3D11Texture2D, BGRA8 Premultiplied)
    R->>R: 先读回左上 512x32 信标条校验 rev48/CRC16 并匹配 frameLayout
    R->>R: CopySubresourceRegion 仅拷贝有效包围盒至 Staging 并写入共享内存槽
    R->>T: SetEvent(frameReadyEvent)
    T->>T: 校验 contextId/gen/minRevision，UpdateLayeredWindow 上屏
```

1. **透明背景与后台防节流初始化**：
   - 启动前设置 `WEBVIEW2_DEFAULT_BACKGROUND_COLOR=00000000`，初始化后调用 `ICoreWebView2Controller2::put_DefaultBackgroundColor({0, 0, 0, 0})` 启用全透明预乘合成。
   - 传入浏览器参数 `--disable-background-timer-throttling --disable-renderer-backgrounding --disable-features=CalculateNativeWinOcclusion --no-proxy-server --disable-extensions`，防止无可见顶层窗口时 Chromium 将渲染子进程判定为后台隐藏页而降频休眠，消除空闲后首键唤醒卡顿。
2. **固定虚拟画布免 Resize**：
   - `ICoreWebView2Controller::put_Bounds` 固定设为 `2560 × 1440` 物理像素上限（`kRenderMaxWidth × kRenderMaxHeight`），通过 `put_RasterizationScale(dpi / 96.0)` 对齐目标显示器 DPI。
   - 日常候选词长短变化仅改变 HTML 内部节点尺寸，**不触发 WebView 视口与底层交换链重建**，彻底规避动态调整 WebView 尺寸带来的白闪和重排延迟。
3. **像素信标（Pixel Beacon）严格对齐帧与尺寸**：
   - 异步流式捕获中，JS 测得的包围盒/命中区消息（`frameLayout`）与 GPU `FrameArrived` 到达时间独立，若用新尺寸裁剪尚未刷新的旧纹理会导致画面残缺或跳动。
   - 桥接脚本（`win32/render/web/page/ssr-bridge.ts`）在画布顶部绘制由 12 个 `4×4` CSS 像素不透明色块组成的 `48×4` Canvas 信标（共 36 字节，含 `FSR`/`RSF` 魔数、`revision` 低 48 位、`dpi`、裁剪矩形 `(cropX, cropY, cropW, cropH)`、内缩量、`hoverSerial` 低 8 位与 `CRC16`，见 `win32/ipc/renderbeacon.h`）；候选容器 `#fcitx-ssr-stage` 从 `top: 16px`（`kBeaconStageTopCssPx = 16`）起渲染。
   - `FrameArrived`（基于 Windows 10 1809 / build 17763 原生支持的 `GraphicsCaptureItem::CreateFromVisual`；在支持 API Contract v12+ 的系统上额外设置 `IsBorderRequired(false)` 与 `IsCursorCaptureEnabled(false)`，且因捕获源为进程内离屏 `ContainerVisual` 而非桌面 `HWND`，全版本均不在桌面产生录制黄框）触发后采用两阶段 GPU 读回：
     - 先拷贝左上 `512 × 32` 物理像素条解码信标，校验魔数、`CRC16`、`rev48`、`dpi` 及 `hoverSerial`，并与 JS `frameLayout` 上报的命中矩形匹配；
     - 若落后于最新挂起目标则直接丢弃；若匹配则调用 `ID3D11DeviceContext::CopySubresourceRegion` **仅拷贝信标指定的 `(cropX, cropY, cropW, cropH)` 有效子矩形**至 CPU 可读 Staging 纹理（常规候选窗仅 80–250 KB），随即写入共享内存槽并唤醒 TSF；TSF 端通过 `FramePoolReader::readMatching` 同时校验 `contextId`、`candidateGeneration` 与 `minRevision`。
   - 硬件 D3D11 不可用时自动切换 `D3D_DRIVER_TYPE_WARP`；捕获会话发生设备丢失时重建 D3D11/Composition 管线，恢复期间 TSF 无缝使用内置 DirectWrite 兜底。

### `fcitx5-macos` 与 `fcitx5-js` 皮肤兼容规范

渲染器内置统一皮肤加载器，支持两端存量皮肤格式：

1. **支持的皮肤形态**：
   - **单文件 INI 主题**：`<skins>/<skin-id>.conf`（直接兼容 `fcitx5-theme-collection` 的 `theme/` 双态与 `theme-single/` 单态配置）；
   - **文件夹形式**：`<skins>/<skin-id>/`（含 `.conf`、`style.json`/`theme.json`/`manifest.json`、`user.css`/`style.css` 及静态图片字体资产，可直接编辑调试）；
   - **归档包形式**：`<skins>/<skin-id>.zip`（兼容从 `fcitx5-macos` 主题编辑器导出的压缩包或 `fcitx5-js` 皮肤包，由内置无外部依赖 DEFLATE 解包器在内存中只读读取，拦截路径穿越与压缩炸弹）。
2. **元数据与样式映射**：
   - 解析 `fcitx5-macos` 主题配置（包括亮/暗双态主题 `theme/` 与单态主题 `theme-single/` 的面板背景色、高亮色、候选文字/标签/注释颜色、字体字号、圆角半径、内边距、阴影、九宫格背景贴图与“有图片时保留面板颜色”等参数）并转换为与 `fcitx5-macos` 一致的内联 CSS 规则，再按优先级叠加皮肤自带的自定义 CSS（`user.css` / `style.css`）。
   - 解析 `fcitx5-js` 风格主题包（`theme.json` / `manifest.json` + CSS 与静态图片/字体资产）。
3. **平台特性适配**：
   - **系统深浅色与强调色**：监听 Windows 系统主题与 DWM 强调色变化，调用 `fcitx.setTheme(1 | 2)` 切换 `.fcitx-light` / `.fcitx-dark`，并将系统强调色映射到最接近的 `fcitx-*` 预设色类（如 `.fcitx-blue`、`.fcitx-purple` 等），同时注入 `--fcitx-accent-color` 精确色值变量。
   - **毛玻璃（Vibrancy / Blur）回退**：离屏位图无法实时穿透采样未知宿主窗口背后的桌面背景进行高斯模糊；对启用背景模糊但面板完全透明的 macOS 皮肤，Windows 适配层自动套用高可读性的半透明底色回退（混合皮肤面板色与深浅色基调），避免文字悬浮在全透明底上难以辨认。
   - **候选布局联动**：复用全局设置中的竖排/横排配置调用 `fcitx.setLayout()`；当皮肤显式锁定排版方向或启用特色模式（如卷轴展开）时按皮肤规则渲染。
4. **网络与文件安全隔离（防隐私泄露）**：
   - `Fcitx5Renderer.exe` 使用独立受控的用户数据目录 `%LOCALAPPDATA%/Fcitx5/webview2-cache`。
   - 所有内置前端（编译内联的 `kWebViewPageHtml` 位于 `https://app.fcitx.local/`）与当前激活皮肤静态资产（`https://skin.fcitx.local/`，无论目录还是 `.zip` 包）统一通过 `WebResourceRequested` 内存流（`SHCreateMemStream`）只读响应，不使用磁盘目录映射，严格拦截 `..` 路径穿越。
   - 注入强制 CSP（`default-src 'none'; style-src 'self' 'unsafe-inline' https://skin.fcitx.local; img-src 'self' data: https://skin.fcitx.local; font-src 'self' data: https://skin.fcitx.local; script-src 'self' 'unsafe-inline'`，允许内联打包后的 `<script type="module">` 前端入口）并在 `WebResourceRequested` 层**以 `403 Forbidden` 拒绝一切外网 HTTP/HTTPS/WebSocket 请求与外部脚本执行**，从根源阻断恶意第三方皮肤通过远程图片/字体 URL 外带用户输入内容。

---

## 全局设置“皮肤”标签页与配置协议

### 目录约定

| 位置 | 路径 | 说明 |
| --- | --- | --- |
| 内置皮肤目录 | `<Core 安装目录>/share/fcitx5/skins/` | 随安装包部署内置皮肤，只读；`base` 含 `win32/skins/` 下的 3 套基础双态皮肤（`macos-default`、`win11-fluent`、`black-gold`），`full` 通过 `scripts/deploy-themes.ps1` 额外随包部署 `themes/fcitx5-theme-collection/theme/` 中去重后的 10 套双态皮肤（跳过与本地重复的 `BlackGold.conf`、`win11.conf`，不打包 `theme-single/`） |
| 用户皮肤目录 | `%APPDATA%/Fcitx5/skins/` | 用户导入或手动放置皮肤文件夹/`.zip` 包的位置，缺失时自动创建；同名 ID 优先于内置皮肤（保留内置默认回退项） |

### WinUI 3 设置界面设计（**全局设置 → 皮肤**）

在 `win32/settings/SettingsWindow.*` 的全局设置 `TabView` 中新增**皮肤**标签页（位于**插件**与**快捷键**之间），交互与保存语义同现有全局设置完全一致：

1. **渲染模式开关区（顶部卡片）**：
   - **候选窗渲染模式**（`ToggleSwitch`）：开启为**WebView 皮肤模式**（默认，服务端渲染，支持 `fcitx5-macos` / `fcitx5-js` 皮肤），关闭为**原生 DirectWrite 模式**（极轻量系统原生绘制）。
   - **运行状态提示**：实时展示 WebView2 Runtime 检测结果与渲染进程状态（就绪 / 运行中 / 未检测到 WebView2 Runtime 并已自动回退至 DirectWrite，或具体错误摘要）。若缺少 WebView2 Runtime，保持开关可切回或给出引导说明而不崩溃。
2. **皮肤管理区（WebView 模式启用时展示，DirectWrite 模式下折叠隐藏并显示当前模式摘要）**：
   - **当前生效皮肤**：顶部状态栏明确展示 Core/Renderer 当前实际加载生效的皮肤名称、标识、来源（内置 / 用户目录）及状态（正常加载 / 加载失败已回退默认皮肤及具体错误摘要）。
   - **皮肤列表与切换**：`ListView` 列出内置与用户目录中扫描到的全部皮肤（展示皮肤显示名、目录/文件名、作者与亮暗模式标签；格式损坏的皮肤标为不可用并附简短原因）。用户点击条目更新当前草稿选择。
   - **目录与刷新操作**：提供只读的用户皮肤目录路径展示、**打开皮肤文件夹**按钮（目录不存在时自动创建并用资源管理器打开，Core 未运行时亦可本地打开 `%APPDATA%/Fcitx5/skins`）以及**刷新列表**按钮（标签页可见时支持定时轻量同步 `GetSkins`）。
3. **草稿与底部按钮语义**：
   - 修改渲染模式开关或选中新皮肤均进入未保存草稿状态；点击底部**应用**后通过 `SetGlobalSettings` 原子保存并即时热切换渲染模式或皮肤（无需重启 Core 或目标应用）；点击**重置为默认值**将草稿恢复为 `WebView` 模式与默认皮肤（`win11-fluent`）；有未应用草稿切换页面时弹出统一的保存/放弃/取消对话框。
   - 所有新增文案接入 `win32/i18n` gettext 翻译目录（覆盖 `zh_CN`、`zh_TW`、`en`、`ja`、`ko`）。

### 配置持久化与 IPC v18–v19 变更

`win32/ipc/protocol.h` 的修改同步覆盖 Core、TSF DLL、Renderer 与 Settings：

1. **`conf/windows-ui.conf` v4 → v5**：
   - 新增 `CandidateRenderMode=directwrite|webview`（默认值为 `webview`，v1–v4 迁移默认值为 `webview`）与 `ActiveSkin=<skin-id>`（默认值为 `win11-fluent`），与 UI 语言、详细日志、快捷键、候选框布局共享全局设置原子写入与 `revision`。
2. **协议结构扩展（v18 皮肤/渲染通道 + v19 鼠标悬停与翻页）**：
   - 新增 `enum class CandidateRenderMode : uint8_t { DirectWrite = 0, WebView = 1 };`、`enum class CandidateHoverTarget : uint8_t { None, Candidate, PrevPage, NextPage };`，以及 `CandidateAction::PagePrev = 3`、`PageNext = 4`。
   - `GlobalSettings` 增加 `CandidateRenderMode candidateRenderMode = CandidateRenderMode::WebView;` 与 `std::string activeSkin = "win11-fluent";`。
   - `KeyReply` 增加 `selected`、`hasPrev`、`hasNext`、当前生效的 `CandidateRenderMode activeRenderMode`（当配置为 `WebView` 但渲染进程不可用或未就绪时，Core/TSF 据此无缝走 `DirectWrite` 回退）与 `uint64_t skinRevision`。
   - 新增全局管理消息 `GetSkins` / `SkinsReply`（强制 `contextId = 0`，AppContainer `-input` 入口拒绝访问）：

```cpp
enum class SkinSource : uint8_t { Builtin = 0, User = 1 };
enum class SkinStatus : uint8_t { Valid = 0, Active = 1, Invalid = 2 };

struct SkinInfo {
    std::string id;
    std::string name;
    std::string author;
    std::string description;
    SkinSource source = SkinSource::User;
    SkinStatus status = SkinStatus::Valid;
    bool supportsLightDark = false;
    std::string error; // Invalid 时返回简短诊断原因
};

struct SkinsReply {
    std::string userDirectory;
    bool webViewRuntimeAvailable = false;
    bool rendererRunning = false;
    std::string activeSkinId;
    std::string loadedSkinId; // 实际加载成功的皮肤（回退时可能不同于 activeSkinId）
    std::string rendererError;
    std::vector<SkinInfo> skins;
};
```

   - 新增渲染帧通道绑定消息 `AttachRenderChannel` / `RenderChannelReply`（允许桌面管理入口与 AppContainer `-input` 入口对拥有当前焦点的连接请求复制只读 Section 句柄与帧事件句柄，附带配额与频率限制）以及悬停转发消息 `HoverCandidate`（同样开放给 AppContainer `-input` 入口）。

---

## 性能预算、防卡顿策略与核验方案

### 关键性能指标（SLO）

在主流办公/开发配置（核显或独显、Windows 10 1809+ / Windows 11、100%–200% 缩放、每页 5–10 个候选词）下，实现必须通过以下指标核验：

| 指标 | 目标红线 | 说明 |
| --- | --- | --- |
| 按键同步往返（`KeyDown` → `KeyReply`） | P50 ≤ 0.8 ms，P99 ≤ 2.5 ms | 不得高于纯 DirectWrite 基线的 +0.2 ms 误差范围 |
| 候选窗端到端上屏（`KeyDown` → `UpdateLayeredWindow` 完成） | P50 ≤ 8 ms，P95 ≤ 14 ms，P99 ≤ 16.6 ms | 控制在 60 Hz 单帧周期（16.6 ms）内，肉眼无滞后感 |
| 宿主应用 UI 线程单帧绘制开销 | P99 ≤ 0.5 ms | 仅含只读共享内存校验、小矩形 `memcpy` 与 `UpdateLayeredWindow` |
| 20 keys/s 连续高速盲打压测 | 0 丢键、0 帧队列积压、0 旧尺寸错位闪烁 | 过期 `candidateGeneration` 自动跳过，上屏帧严格单调递增 |
| 皮肤热切换耗时 | ≤ 80 ms | 切换皮肤无需重启 WebView2 进程，仅重载样式与虚拟主机映射 |

### 防卡顿兜底策略

1. **常驻预热**：切换至 WebView 模式或 Core 启动时（若已配置为 WebView 模式），`Fcitx5Renderer.exe` 在后台异步完成 WebView2 环境初始化、首帧空白预热与 D3D11/WGC 帧池建立，用户首次打字时无需承受数百毫秒的浏览器冷启动。
2. **滑动窗口预算回退与会话内防闪烁**：TSF 在单次候选会话内按最近 $k = 4$ 帧、目标均帧 $n = 45\text{ ms}$（总预算 $k \times n = 180\text{ ms}$）统计 WebView 渲染耗时。单帧偶发抖动不立即回退，避免候选窗刚弹出时先闪现 DirectWrite 再跳变 WebView；当最近 $k$ 帧总耗时或当前在途帧预计总耗时超过 $180\text{ ms}$ 时，立即切至本地 DirectWrite 并在本次候选会话内锁定（忽略迟到帧），待候选窗隐藏消失后自动重置回 WebView 模式。同时，Core 侧跳过未变化视觉内容的重复推送及只读 `GetGlobalSettings` 的皮肤重载，TSF 在上下文激活与切入 WebView 模式时预绑定渲染通道，消除首帧冷绑定丢帧与无效重绘。
3. **日志与遥测边界**：开启详细日志时，在结构化 JSON Lines 中仅记录元数据：Core 侧 `renderer_status`（`ready`、`skin_revision`）与 TSF 侧 `render_frame_present`（`elapsed_ms`、`window_sum_ms`、`window_count`、`dpi`、`width`、`height`）及 `render_fallback_triggered`（`reason`、`window_sum_ms`、`window_count`、`budget_ms`）；遵守 [开发日志设计](windows-developer-logging-design.md)，绝不记录候选词文本、预编辑内容、CSS 原文或用户绝对路径。

### 验证与基准测试

1. **已接入的免注册单元与协议测试（默认 CTest）**：
   - `test_protocol`：覆盖 v19 `GlobalSettings`（`v1–v4 → v5` 迁移）、`SkinsReply`、`AttachRenderChannel`、`HoverCandidate` 与 `PagePrev`/`PageNext` 编解码及非法枚举/超长边界拒绝。
   - `test_renderframe`：覆盖跨架构 `SharedFrameSlotHeader`（v2、512 字节）静态尺寸/偏移断言、Seqlock 并发读写一致性、命中区与 `minRevision` 校验、越界 `strideBytes`/`pixelByteCount` 防御校验。
   - `test_renderbeacon`：覆盖 12×`4×4` 像素信标编解码、`FSR`/`RSF` 魔数与 `CRC16` 篡改检测。
   - `test_skinloader`：覆盖 `fcitx5-macos` 双态/单态皮肤目录、`.zip` 皮肤包、`fcitx5-js` 皮肤解析、损坏配置回退、`..` 路径穿越拦截与外链过滤。
   - `test_candidate_layered`：注入合成预乘 BGRA 帧（含半透明阴影、`contentInset` 与命中矩形），验证 `LayeredCandidateWindow` 的锚点对齐、多 DPI 边界翻转、代次/视觉版本号过滤、鼠标悬停/点击/滚轮翻页及滑动窗口超时自动回退至 DirectWrite。
   - `test_Fcitx5Renderer_runtime_imports`：审计 `Fcitx5Renderer.exe` 静态 CRT 与普通/延迟 PE imports。
2. **端到端渲染与性能基准工具（`webview_render_bench`）**：
   - 独立免注册命令行基准程序，拉起真实 `Fcitx5Renderer.exe` 与模拟高频输入流（覆盖短词、长句、横竖排、悬停、200% DPI 及复杂阴影皮肤），采集端到端上屏延迟分位数（P50 / P95 / P99 / Max）并可导出 PNG 检查透明圆角、外阴影及无截断边缘。
3. **UI 与主题部署自动化（已接入）**：
   - `scripts/test-settings-skin.ps1`（隔离 `FCITX5_TEST_USER_ROOT`）：覆盖全局设置**皮肤**标签页展示与 Tab 顺序、DirectWrite ↔ WebView 开关切换、草稿未保存提示、皮肤列表加载与切换、打开皮肤目录及缺少 WebView2 Runtime 时的优雅降级显示。
   - `scripts/test-deploy-themes.ps1`：验证 `full` 版 10 套 `fcitx5-theme-collection` 双态皮肤部署及去重规则。
4. **待补充自动化与实机验收范围**：
   - 待扩展 `appcontainer_probe` / `modern_input_probe`：在真实 AppContainer token 下验证只读帧 Section 句柄映射、`FILE_MAP_WRITE` 拒绝、失焦隔离及 `-input` 拒绝 `GetSkins`（目前单元层 `test_isolationpolicy` 已覆盖消息白名单与拒绝规则）。
   - Windows 10 1809 / 22H2 与 Windows 11 真实桌面应用（记事本、浏览器、VS Code、Windows Terminal）、x86 应用、UAC 提权应用及 UWP 应用中的候选窗透明度、阴影边缘、跨屏混合 DPI 拖动与深浅色动态切换。
   - 社区主流 `fcitx5-theme-collection` 皮肤包导入、切换与长时间驻留内存稳定性验证。
