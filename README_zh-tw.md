# Fcitx5 Windows

[English](README.md) | [简体中文](README_zh-cn.md) | [日本語](README_ja.md) | [한국어](README_ko.md)

> [!NOTE]
> 本專案使用 AI 工具開發。如果您對此有所顧慮，或這不符合您的使用預期，建議暫不使用本專案，感謝理解。

面向 AMD64 與 ARM64 的 Fcitx5 Windows 移植版本（持續開發中）。Core 在獨立處理程序中執行；x64 安裝套件使用 x64/x86 TSF DLL，Windows on Arm 安裝套件使用 **ARM64X** TSF DLL（同時涵蓋原生 ARM64 與 Prism 模擬的 x64 應用程式）及 x86 TSF DLL（涵蓋 32 位元應用程式），WinUI 3 設定程式負責管理輸入法清單與引擎選項。

`base` 版提供拼音、雙拼和 `fcitx5-chinese-addons` 碼表輸入法；`full` 版額外提供 Hangul（韓語）、Mozc（日語）、Rime、SKK（日語）、溫州話、注音與 `fcitx5-table-extra`。CI 與 Nightly 發佈流程同時提供 x64 與 ARM64 的 `base`/`full` 安裝程式。

## 功能

- **中文與多語言輸入**：
  - 全拼與八種內建雙拼方案（含小鶴、自然碼），支援預編輯、候選選詞與中文提交。
  - base 碼表：五筆字型、五筆拼音、倉頡、電報碼、二筆、冰蟾、晚風與自然碼（安裝對應引擎與碼表資料後即可使用）。
  - full 擴充：Hangul（韓語）、Mozc（日語）、Rime、SKK（日語）、溫州話、注音及 25 張額外碼表（含五筆 98、鄭碼、嘸蝦米、倉頡五代、粵拼碼表等）。
  - 多語言鍵盤項目：依目前啟用的 Windows 鍵盤配置透傳按鍵。
- **候選視窗與外觀主題**：
  - 預設啟用伺服端 **WebView 主題模式**（預設主題 `win11-fluent`），由單一執行個體 `Fcitx5Renderer.exe`（Microsoft Edge WebView2）離屏渲染，相容 `fcitx5-macos`（`fcitx5-theme-collection`）與 `fcitx5-js` 主題及自訂 CSS；無法使用 WebView2 執行階段或渲染逾時／異常時自動退回至 DirectWrite。
  - 保留不搶焦點的原生 DirectWrite/Direct2D 候選浮動視窗（可手動切換，亦作為自動退回路徑），支援跟隨系統的自動淺色／深色與高對比度主題、彩色字型渲染、軟體 DC 退回與 Per-Monitor V2 DPI 定位。
  - 可在**全域設定 → 一般**中切換候選視窗配置：**直排**（預設）或單行**橫排**。
  - 支援數字鍵、空白鍵或滑鼠左鍵選詞，支援游標懸停高亮、翻頁按鈕與滾輪翻頁，以及供現代應用程式宿主渲染使用的 TSF 候選 UIElement/Behavior。
- **輸入法指示器與狀態選單**：
  - 顯示目前輸入法圖示或簡短標籤（英文鍵盤顯示 `A`），游標懸停時顯示輸入法名稱。
  - 右鍵選單頂部動態顯示目前引擎提供的狀態動作與子選單（例如 Rime 方案切換、中英文標點切換），底部保留設定與服務控制命令。
- **設定與快捷鍵**：
  - 支援新增、刪除與調整已啟用輸入法順序；獨立新增視窗依語言分組，含非鍵盤輸入法的語言會排在前面。
  - 可設定輪換快捷鍵（預設 `Ctrl+Space`）及直接切換第 1～5 項（預設 `Ctrl+Alt+1…5`）；全域快捷鍵與引擎按鍵清單選項皆支援快捷鍵錄製與手動文字編輯。
  - 提供第三方拼音詞庫載入狀態檢視，並於背景自動重新載入詞庫。
  - **全域設定 → 外掛程式**唯讀顯示已偵測到的 addon 狀態，並支援獨立引擎／資源外掛套件自動偵測。
  - 支援簡體中文、繁體中文、日語、韓語、英語介面，以及跟隨系統語言選項。
- **執行環境與診斷**：
  - 一般桌面工作階段在 TSF 啟用時會於背景自動啟動 Core；安裝程式另提供可選的登入時啟動選項。
  - 支援 UAC 提權桌面應用程式（linked-token）、AppContainer 受限輸入傳輸，以及透過明確 Pipe 規則實現的 Sandboxie 宿主共用。
  - Core 預設持續寫入 Fcitx5 引擎日誌（預設 `Info`，開啟詳細日誌記錄後即時切換為 `Debug`）；開啟詳細日誌後另為 Core、TSF 與設定程式記錄結構化開發者日誌（含設定程式結束與例外診斷；結構化日誌不記錄輸入文字）。

## 安裝

[Nightly 發佈](https://github.com/WAAutoMaton/fcitx5-windows/releases/tag/latest)提供四種 x64 安裝程式與四種 ARM64 安裝程式，並附帶 SHA256 校驗檔。x64 安裝程式適用於 Windows 10 x64 版本 1809（build 17763）及以上系統，包含 x64 Core、x64/x86 TSF DLL 與設定程式：

- `base`：內建 `fcitx5-chinese-addons` 與 3 套深淺色自動調整的 WebView 主題（`macos-default`、`win11-fluent`、`black-gold`）。
- `full`：內建 `fcitx5-chinese-addons`、`fcitx5-hangul`、`fcitx5-mozc`、`fcitx5-rime`、`fcitx5-skk`、`fcitx5-table-extra`、`fcitx5-wenzhounese` 與 `fcitx5-zhuyin`，並額外附帶來自 `fcitx5-theme-collection` 的 10 套深淺色自動調整 WebView 主題。

每種版本均提供兩種執行階段組合：

- `Fcitx5-<run>-<base|full>-x64-setup.exe`：隨附 Visual C++ 與 Windows App Runtime 安裝程式。
- `Fcitx5-<run>-<base|full>-x64-no-runtime-setup.exe`：需事先為目前使用者安裝 Visual C++ 執行階段與 x64 Windows App SDK 1.8 Framework/DDLM >= `8000.994.2142.0`。

ARM64 `base`/`full` 安裝程式亦各自提供兩種執行階段組合（適用於 Windows 11 ARM64 build 22000 及以上系統）：

- `Fcitx5-<run>-<base|full>-arm64-setup.exe`：隨附 ARM64 Visual C++ 與 Windows App Runtime 安裝程式。
- `Fcitx5-<run>-<base|full>-arm64-no-runtime-setup.exe`：需事先為目前使用者安裝 ARM64 Visual C++ 執行階段與 ARM64 Windows App SDK 1.8 Framework/DDLM >= `8000.994.2142.0`。

ARM64 套件使用可在 Windows on Arm x86 模擬環境執行的 x86 Inno Setup 引導程式。安裝後的 Core、Renderer、設定程式、輔助工具與外掛程式皆為原生 ARM64；`tsf/fcitx5-arm64.dll` 為 **ARM64X** 混合二進位檔（同時涵蓋原生 ARM64 與 Prism 模擬的 x64 處理程序），並隨附 `tsf/x86/fcitx5-x86.dll` 涵蓋 32 位元應用程式，全部共用 ARM64 Core。微軟執行階段安裝程式皆已鎖定 SHA256 與簽章。x64 套件則維持 x64 Core 與 x64/x86 TSF DLL。安裝程式會將完整執行目錄部署至 Program Files，為執行安裝的使用者設定輸入法並啟動 Core。登入時啟動預設不勾選，且會遵守手動停止服務的狀態。詳見[安裝程式設計](docs/windows-installer-design.md)。

升級時會先完整暫存新版本並在等待重新啟動期間保持現行版本可用，暫存成功後傳回 `3010`，於 Windows 重新啟動後完成套用。狀態查詢、取消與復原方式請見[延遲重啟升級說明](docs/windows-reboot-upgrade-design.md)。

若要移除由安裝程式管理的版本，請使用開始功能表中的 **Uninstall Fcitx5** 或 Windows 的「已安裝的應用程式」。使用者資料與共用執行階段會保留；遭鎖定的檔案將於 Windows 重新啟動後完成刪除。下文的 PowerShell 註冊指令碼僅適用於開發部署。

## 建置與部署

前置條件：CMake 3.27+、Git、MSYS2 `clang64`（x64）或 `clangarm64`（ARM64）套件、獨立 LLVM（搭配 MSVC 14.52+ 時需 LLVM 22+）、ImageMagick，以及含 C++ 工具、Windows SDK、ATL、MSBuild 與 NuGet 的 Visual Studio（建置 ARM64X 另需 ARM64/ARM64EC 工具與 ARM64 ATL）。執行設定程式另需對應架構的 Visual C++ 執行階段與 Windows App SDK 1.8 Framework/DDLM >= `8000.994.2142.0`。完整相依清單請見[前置條件](docs/build.md#prerequisites)。

在儲存庫根目錄的 Windows PowerShell 中執行以下命令建置並部署 `base` 版：

```powershell
./scripts/build-and-deploy.ps1
```

此指令碼會初始化固定版本子模組、套用 Windows 修補程式，建置 AMD64 Release 版 Core/Settings、x64/x86 TSF DLL 及安裝／升級輔助程式，執行預設 TSF CTest 測試集，並搭配經 SHA256 驗證的預先編譯詞典／模型資料部署至 `dist/pinyin`。後續執行會自動重複使用建置快取。

若要使用同一次建置的 SDK 補齊 `full` 版的全部外掛程式與額外 WebView 主題：

```powershell
./scripts/build-plugins.ps1 -CorePrefix ./build/all/prefix -Prefix ./dist/pinyin
./scripts/deploy-themes.ps1 -Prefix ./dist/pinyin
```

額外外掛程式建置需要 Git LFS、Rime 所需的 `clang64` librime／方案資料套件、注音所需的 GLib／Berkeley DB、SKK 所需的 GLib／`libgee`／`json-glib`，以及 Mozc 所需的 Python 3。詳見[獨立外掛程式建置說明](docs/build.md#independent-input-method-plugins)。

覆寫既有部署前，請先選擇**停止服務**並關閉已載入該 TSF DLL 的應用程式。自訂路徑、個別建置與驗證方式請見[建置、部署與驗證指南](docs/build.md)。

## 輸入法外掛程式

輸入法可作為獨立引擎或資源套件建置與安裝。`fcitx5-chinese-addons` 隨 Core 一同建置；`fcitx5-table-extra` 重用 `base` 的 `table` 引擎並提供 25 張碼表；`fcitx5-hangul` 隨附由固定版本 libhangul 原始碼建置的 `libhangul-1.dll` 與漢字／符號詞典；`fcitx5-zhuyin` 隨附由固定版本 libpinyin 原始碼建置的 libzhuyin 與編譯模型；`fcitx5-skk` 隨附由固定版本 libskk 原始碼建置的 `libskk.dll`、規則定義與 `SKK-JISYO.L`；`fcitx5-mozc` 採用內嵌資料的處理程序內 `libmozc.dll`；Rime 則隨套件提供共用方案與 OpenCC 資料。

### 安裝與啟用

將外掛套件放入以下任一目錄：

| 位置 | 用途 |
| --- | --- |
| `%LOCALAPPDATA%/Fcitx5/plugins/<套件名稱>` | 目前使用者安裝，不需系統管理員權限 |
| `<Core 安裝目錄>/plugins/<套件名稱>` | 與 `bin/Fcitx5.exe` 一併保存的可攜式部署 |

1. 在輸入法指示器右鍵選單中選擇**停止服務**。
2. 將套件的 `bin`、`lib`、`share`、`licenses` 目錄放入 `<套件名稱>`（引擎 DLL 放於 `lib/fcitx5`，私有相依 DLL 放於 `bin`，資源放於 `lib`/`share`）。Core 會掃描直接子目錄，同時相容舊版 `plugins/bin`、`plugins/lib`、`plugins/share` 共用配置。
3. 選擇**重新啟動服務**，開啟**輸入法設定**，將新輸入法加入已啟用清單。

更新或移除外掛程式前同樣需先停止服務，完成後再重新啟動；刪除 `<套件名稱>` 目錄即可移除獨立套件。**全域設定 → 外掛程式**會顯示已偵測 addon 的「已載入」、「未載入」或「已停用」狀態，並提供個人外掛程式目錄的開啟入口。

### 相容性

各外掛程式的建置步驟請參閱各自儲存庫。外掛程式必須符合 Core 的架構、Fcitx5/libime 版本、Windows 修補程式、Clang Windows GNU 工具鏈與執行階段程式庫，並應共用 Core 提供的公共執行階段 DLL，而非覆寫它們。目錄配置與 SDK 細節請見 [Windows 外掛程式指南](docs/windows-plugins.md)。

## 使用方式

### 開發部署註冊

```powershell
./win32/scripts/install.ps1
```

需要時指令碼會請求系統管理員權限。請保持完整的 `dist/pinyin` 目錄結構，並重新開啟先前載入過舊版 DLL 的應用程式。使用 `Win+Space` 選擇 Fcitx5（若清單中未出現，請於 Windows 中文語言選項中新增），啟用後 Core 會自動啟動。

取消註冊開發部署前，請先選擇**停止服務**，再執行：

```powershell
./win32/scripts/uninstall.ps1
```

請重新開啟應用程式以卸載已載入的 DLL。預覽模式、替代路徑與遭鎖定 DLL 的釋放輔助工具請見[註冊與 DLL 管理](docs/build.md#registration-and-dll-management)。

### 日常輸入與切換

- 使用設定的輪換快捷鍵（預設 `Ctrl+Space`）或左鍵點選指示器，依已啟用清單順序輪換輸入法，並自動略過無法使用的項目。
- 預設清單包含英文鍵盤與拼音；可在設定中新增雙拼、碼表、Hangul、Mozc、SKK、Rime、溫州話、注音或多語言鍵盤。
- 使用空白鍵、數字鍵或滑鼠左鍵選詞（支援游標懸停高亮、翻頁按鈕與滾輪翻頁）；切換輸入法或失去焦點時會取消未完成的預編輯。
- 可在**全域設定 → 快捷鍵**中設定輪換鍵與第 1～5 項快速切換快捷鍵（清空即停用）。快速切換依清單原始位置生效，若目標不存在或無法使用則透傳按鍵。
- 中英文標點可透過指示器狀態選單切換；拼音、雙拼及使用標點模組的碼表共用同一狀態。
- 選用 Rime 時，可透過狀態選單中的方案子選單切換方案，或按 `F4` 開啟候選式方案選單。詳見[狀態選單設計](docs/windows-status-menu-design.md)。

### 指示器選單與設定

右鍵點選輸入法指示器，頂部會顯示目前引擎的動態狀態動作與子選單，底部固定提供五項命令：

- **輸入法設定**：管理已啟用清單（即時儲存）、編輯引擎選項（點選**套用**儲存）與檢視第三方拼音詞庫狀態。
- **重新啟動服務**：啟動或重新啟動 Core；若設定視窗原本已開啟，會自動重新開啟。
- **停止服務**：停止 Core 與設定程式，並暫停自動啟動，直到再次重新啟動服務。
- **使用者資料資料夾**：開啟 `%APPDATA%/Fcitx5`（包含設定檔與拼音學習資料）。
- **關於**：顯示架構、CI 編號、Commit 及專案／授權條款連結。

**全域設定**包含五個分頁：

- **一般**：選擇介面語言（套用後需重新啟動服務以更新 Core 與設定程式；原生選單與關於視窗會在背景更新）及候選視窗配置（**直排**或**橫排**）。
- **外掛程式**：唯讀檢視已偵測到的 addon，並可開啟個人外掛程式目錄。
- **外觀主題**：切換 **WebView**（預設，內建 `win11-fluent`）與原生 **DirectWrite** 渲染模式、檢視 WebView2 執行階段與渲染器狀態、選擇內建或使用者主題，並可開啟使用者主題資料夾（`%APPDATA%/Fcitx5/skins`）。使用者主題支援單一 `.conf`/`.json`/`.css` 檔案、主題資料夾與 `.zip` 主題壓縮檔（相容 `fcitx5-macos` 與 `fcitx5-js`）；同名 ID 的使用者主題會優先覆蓋內建主題，且渲染器會自動攔截所有外部網路請求。詳見 [WebView 主題設計](docs/windows-webview-skin-design.md)。
- **快捷鍵**：設定輸入法輪換與第 1～5 項快速切換快捷鍵。
- **開發者選項**：即時切換詳細日誌記錄並開啟 `%LOCALAPPDATA%/Fcitx5/logs`。Core 預設持續記錄引擎日誌（預設 `Info`，開啟詳細日誌後為 `Debug`），詳細模式同時為 Core、TSF 與設定程式寫入結構化 JSON Lines 日誌。日誌會在達到 8 MiB 或 UTC 換日時自動輪替，最多保留 7 天並受 512 MiB 目錄上限控管。詳見[開發者日誌設計](docs/windows-developer-logging-design.md)。

### 詞庫與特殊環境

- **第三方拼音詞庫**：將相容的 Fcitx5/libime 二進位 `.dict` 檔案放入 `%APPDATA%/Fcitx5/pinyin/dictionaries` 即可自動載入。詳見[詞庫說明](docs/pinyin.md#third-party-dictionaries)。
- **Sandboxie**：依 [Sandboxie 指南](docs/windows-sandboxie-design.md)設定明確的 Pipe 放行規則，且要求宿主 Core 已在執行中。
- **現代應用程式 / AppContainer**：CI/Nightly 安裝程式預設啟用現代 TSF 類別，本機建置則需明確傳入 `-ModernApps` 並重新註冊。要求宿主 Core 已在執行中，且 AppContainer 選單僅提供設定入口。詳見[現代應用程式支援](docs/windows-modern-apps-design.md)。
- **UAC 提權桌面應用程式**：連線至執行中的一般權限宿主 Core，並將服務操作委派給宿主執行。詳見 [UAC IPC 設計](docs/windows-uac-ipc-design.md)。

## 文件

- [建置、部署與驗證](docs/build.md)
- [Windows 安裝程式](docs/windows-installer-design.md)
- [延遲重啟升級與復原](docs/windows-reboot-upgrade-design.md)
- [x86 TSF 建置、部署與驗證](docs/windows-x86-tsf-design.md)
- [UAC 提權用戶端與宿主服務控制](docs/windows-uac-ipc-design.md)
- [輸入法架構與個別建置](docs/pinyin.md)
- [Windows 獨立輸入法外掛程式與 SDK 建置](docs/windows-plugins.md)
- [Windows 設定程式設計](docs/windows-settings-design.md)
- [輸入法狀態選單與 Rime 方案](docs/windows-status-menu-design.md)
- [候選視窗渲染](docs/windows-candidate-rendering.md)
- [WebView 候選視窗渲染與外觀主題](docs/windows-webview-skin-design.md)
- [介面語言與在地化](docs/windows-ui-localization-design.md)
- [Sandboxie 宿主共用與設定](docs/windows-sandboxie-design.md)
- [現代應用程式傳輸與 TSF UIElement](docs/windows-modern-apps-design.md)
- [開發者日誌與設定程式診斷](docs/windows-developer-logging-design.md)

## 致謝

- [fcitx5](https://github.com/fcitx/fcitx5)：LGPL-2.1-or-later
- [weasel](https://github.com/rime/weasel)：GPL-3.0-only
- [fcitx5-webview](https://github.com/fcitx-contrib/fcitx5-webview)：GPL-3.0-or-later
- [fcitx5-theme-collection](https://github.com/fcitx-contrib/fcitx5-theme-collection)：CC-BY-4.0
