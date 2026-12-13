#include "../ipc/diagnostic_log.h"
#include "../ipc/pipeidentity.h"
#include "../ipc/renderbeacon.h"
#include "../ipc/renderframe.h"
#include "../ipc/renderprotocol.h"
#include "../ipc/service.h"
#include "../ipc/skinloader.h"
#include "webview_page_html.h"

#include <DispatcherQueue.h>
#include <WebView2.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <windows.ui.composition.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.UI.Composition.Desktop.h>
#include <winrt/Windows.UI.Composition.h>
#include <wrl/client.h>
#include <wrl/event.h>

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
namespace ipc = fcitx::win32::ipc;
namespace skin = fcitx::win32::skin;
namespace diag = fcitx::win32::diagnostic;
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kMsgProcessQueue = WM_APP + 10;
constexpr UINT kMsgPipeDisconnected = WM_APP + 11;
constexpr uint32_t kCanvasWidthPx = 2560;
constexpr uint32_t kCanvasHeightPx = 1440;
constexpr uint32_t kBeaconStripWidthPx = 512;
constexpr uint32_t kBeaconStripHeightPx = 32;

uint64_t steadyMicros() {
    LARGE_INTEGER freq{}, counter{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&counter);
    if (!freq.QuadPart)
        return GetTickCount64() * 1000ULL;
    return static_cast<uint64_t>(
        (counter.QuadPart * 1000000ULL) / freq.QuadPart);
}

std::wstring utf8ToWide(std::string_view input) {
    if (input.empty())
        return {};
    const int len = MultiByteToWideChar(CP_UTF8, 0, input.data(),
                                        static_cast<int>(input.size()), nullptr,
                                        0);
    if (len <= 0)
        return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, input.data(),
                        static_cast<int>(input.size()), out.data(), len);
    return out;
}

std::string wideToUtf8(std::wstring_view input) {
    if (input.empty())
        return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, input.data(),
                                        static_cast<int>(input.size()), nullptr,
                                        0, nullptr, nullptr);
    if (len <= 0)
        return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, input.data(),
                        static_cast<int>(input.size()), out.data(), len,
                        nullptr, nullptr);
    return out;
}

void appendJsonEscaped(std::wstring &out, std::string_view utf8) {
    out.push_back(L'"');
    const std::wstring wide = utf8ToWide(utf8);
    for (wchar_t ch : wide) {
        switch (ch) {
        case L'"':
            out += L"\\\"";
            break;
        case L'\\':
            out += L"\\\\";
            break;
        case L'\b':
            out += L"\\b";
            break;
        case L'\f':
            out += L"\\f";
            break;
        case L'\n':
            out += L"\\n";
            break;
        case L'\r':
            out += L"\\r";
            break;
        case L'\t':
            out += L"\\t";
            break;
        default:
            if (ch < 0x20) {
                wchar_t buf[8]{};
                std::swprintf(buf, std::size(buf), L"\\u%04x",
                              static_cast<unsigned>(ch));
                out += buf;
            } else {
                out.push_back(ch);
            }
            break;
        }
    }
    out.push_back(L'"');
}

bool querySystemDarkMode() {
    DWORD light = 1;
    DWORD size = sizeof(light);
    if (RegGetValueW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light,
            &size) == ERROR_SUCCESS) {
        return light == 0;
    }
    return false;
}

std::string querySystemAccentHex() {
    DWORD abgr = 0;
    DWORD size = sizeof(abgr);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM",
                     L"AccentColor", RRF_RT_REG_DWORD, nullptr, &abgr,
                     &size) == ERROR_SUCCESS &&
        abgr != 0) {
        const unsigned r = abgr & 0xffU;
        const unsigned g = (abgr >> 8) & 0xffU;
        const unsigned b = (abgr >> 16) & 0xffU;
        char hex[16]{};
        std::snprintf(hex, sizeof(hex), "#%02x%02x%02x", r, g, b);
        return hex;
    }
    return "#0078d4";
}

fs::path webViewUserDataDir(bool standalone) {
    wchar_t testRoot[32768]{};
    const DWORD testLen = GetEnvironmentVariableW(
        L"FCITX5_TEST_USER_ROOT", testRoot,
        static_cast<DWORD>(std::size(testRoot)));
    if (testLen > 0 && testLen < std::size(testRoot)) {
        return fs::path(testRoot) / "local" / "Fcitx5" /
               (standalone
                    ? (L"webview2-bench-" +
                       std::to_wstring(GetCurrentProcessId()))
                    : std::wstring(L"webview2-cache"));
    }
    PWSTR local = nullptr;
    const auto hr = SHGetKnownFolderPath(FOLDERID_LocalAppData,
                                         KF_FLAG_DONT_VERIFY, nullptr, &local);
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> guard(local,
                                                             &CoTaskMemFree);
    fs::path base = SUCCEEDED(hr) && local ? fs::path(local)
                                           : fs::temp_directory_path();
    return base / "Fcitx5" /
           (standalone
                ? (L"webview2-bench-" + std::to_wstring(GetCurrentProcessId()))
                : std::wstring(L"webview2-cache"));
}

struct __declspec(uuid("A9B3D012-3DF2-4EE3-B8D1-8695F457D3C1"))
    IDirect3DDxgiInterfaceAccess : ::IUnknown {
    virtual HRESULT __stdcall GetInterface(GUID const &id, void **object) = 0;
};

class RendererApp {
  public:
    RendererApp(std::wstring pipeName, bool standalone)
        : pipeName_(std::move(pipeName)), standalone_(standalone) {}

    ~RendererApp() { shutdown(); }

    int run(ipc::ServiceProcess *service) {
        if (!initHostWindow())
            return 10;
        if (!connectPipe())
            return 11;
        if (!initGraphicsAndComposition()) {
            sendStatus(false, 0, {}, "Failed to initialize Direct3D11/Composition");
            return 12;
        }
        if (!initWebView()) {
            sendStatus(false, 0, {}, "Failed to initialize WebView2 runtime");
            return 13;
        }

        MSG msg{};
        for (;;) {
            if (service && service->stopping())
                break;
            if (pipeClosed_.load(std::memory_order_acquire))
                break;

            HANDLE waits[1]{};
            DWORD waitCount = 0;
            if (serverProcess_) {
                waits[0] = serverProcess_;
                waitCount = 1;
            }
            const DWORD result = MsgWaitForMultipleObjectsEx(
                waitCount, waitCount ? waits : nullptr, 50, QS_ALLINPUT,
                MWMO_INPUTAVAILABLE);
            if (waitCount && result == WAIT_OBJECT_0) {
                // Parent Core process exited; terminate immediately.
                break;
            }
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT)
                    return 0;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        return 0;
    }

  private:
    struct FrameLayoutEntry {
        uint64_t rev48 = 0;
        uint32_t skinRev24 = 0;
        uint32_t dpi = 96;
        uint8_t hitFlags = 0;
        uint16_t candidateRectCount = 0;
        ipc::RenderHitRect prevPageRect{};
        ipc::RenderHitRect nextPageRect{};
        std::array<ipc::RenderHitRect, ipc::kMaxRenderHitCandidates>
            candidateRects{};
    };

    static LRESULT CALLBACK hostWndProc(HWND hwnd, UINT message, WPARAM wParam,
                                        LPARAM lParam) {
        if (message == WM_NCCREATE) {
            const auto *cs = reinterpret_cast<const CREATESTRUCTW *>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        }
        auto *self =
            reinterpret_cast<RendererApp *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self) {
            if (message == kMsgProcessQueue) {
                self->drainIncomingQueue();
                return 0;
            }
            if (message == kMsgPipeDisconnected) {
                PostQuitMessage(0);
                return 0;
            }
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    bool initHostWindow() {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = hostWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"Fcitx5WebRendererHostV1";
        if (!RegisterClassExW(&wc) &&
            GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return false;
        hostHwnd_ = CreateWindowExW(
            WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"",
            WS_POPUP, -32000, -32000, 1, 1, nullptr, nullptr, wc.hInstance,
            this);
        return hostHwnd_ != nullptr;
    }

    bool connectPipe() {
        for (int attempt = 0; attempt < 25; ++attempt) {
            pipe_ = CreateFileW(pipeName_.c_str(),
                                GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                OPEN_EXISTING, ipc::kPipeClientFlags, nullptr);
            if (pipe_ != INVALID_HANDLE_VALUE)
                break;
            if (GetLastError() == ERROR_PIPE_BUSY)
                WaitNamedPipeW(pipeName_.c_str(), 100);
            else
                Sleep(40);
        }
        if (pipe_ == INVALID_HANDLE_VALUE)
            return false;
        DWORD mode = PIPE_READMODE_MESSAGE;
        if (!SetNamedPipeHandleState(pipe_, &mode, nullptr, nullptr))
            return false;

        DWORD serverPid = 0;
        if (!ipc::pipeServerIdentity(pipe_, ipc::clientEnvironment(),
                                     serverPid)) {
            CloseHandle(pipe_);
            pipe_ = INVALID_HANDLE_VALUE;
            return false;
        }
        if (!standalone_) {
            const auto expectedCore =
                ipc::installationRootForAddress(
                    reinterpret_cast<const void *>(&RendererApp::hostWndProc)) /
                "bin" / "Fcitx5.exe";
            HANDLE proc = OpenProcess(
                PROCESS_QUERY_LIMITED_INFORMATION | READ_CONTROL | SYNCHRONIZE,
                FALSE, serverPid);
            if (!proc) {
                CloseHandle(pipe_);
                pipe_ = INVALID_HANDLE_VALUE;
                return false;
            }
            if (!ipc::verifiedServerHandle(pipe_, proc, ipc::clientEnvironment(),
                                           expectedCore.wstring())) {
                CloseHandle(proc);
                CloseHandle(pipe_);
                pipe_ = INVALID_HANDLE_VALUE;
                return false;
            }
            serverProcess_ = proc;
        } else {
            serverProcess_ = OpenProcess(SYNCHRONIZE, FALSE, serverPid);
        }

        LPWSTR versionStr = nullptr;
        std::string runtimeVersion;
        if (SUCCEEDED(GetAvailableCoreWebView2BrowserVersionString(
                nullptr, &versionStr)) &&
            versionStr) {
            runtimeVersion = wideToUtf8(versionStr);
            CoTaskMemFree(versionStr);
        }

        ipc::RendererHelloMsg hello{GetCurrentProcessId(), runtimeVersion};
        if (!sendFrame(ipc::makeRendererFrame(
                ipc::RendererMessageType::Hello,
                ipc::encodeRendererHello(hello)))) {
            return false;
        }

        stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        readerThread_ = std::thread([this]() { pipeReadLoop(); });
        return true;
    }

    void pipeReadLoop() {
        ipc::Frame frame;
        while (!stopping_.load(std::memory_order_acquire) &&
               ipc::readFrame(pipe_, frame, INFINITE, stopEvent_)) {
            const auto type =
                static_cast<ipc::RendererMessageType>(
                    static_cast<uint16_t>(frame.type));
            bool wake = false;
            {
                std::lock_guard<std::mutex> lock(queueMutex_);
                switch (type) {
                case ipc::RendererMessageType::Configure: {
                    ipc::RendererConfigureMsg cfg;
                    if (ipc::decodeRendererConfigure(frame.payload, cfg)) {
                        pendingConfig_ = std::move(cfg);
                        wake = true;
                    }
                    break;
                }
                case ipc::RendererMessageType::BindClient: {
                    ipc::RendererBindClientMsg bind;
                    if (ipc::decodeRendererBindClient(frame.payload, bind)) {
                        pendingBinds_.push_back(bind);
                        wake = true;
                    }
                    break;
                }
                case ipc::RendererMessageType::UnbindClient: {
                    uint64_t clientId = 0;
                    if (ipc::decodeRendererUnbindClient(frame.payload,
                                                        clientId)) {
                        pendingUnbinds_.push_back(clientId);
                        wake = true;
                    }
                    break;
                }
                case ipc::RendererMessageType::UpdateCandidates: {
                    ipc::RendererUpdateCandidatesMsg upd;
                    if (ipc::decodeRendererUpdateCandidates(frame.payload,
                                                            upd)) {
                        // Latest-wins coalescing: overwrite any unrendered update!
                        pendingUpdate_ = std::move(upd);
                        pendingClear_.reset();
                        pendingHover_.reset();
                        wake = true;
                    }
                    break;
                }
                case ipc::RendererMessageType::ClearCandidates: {
                    ipc::RendererClearCandidatesMsg clr;
                    if (ipc::decodeRendererClearCandidates(frame.payload,
                                                           clr)) {
                        pendingClear_ = clr;
                        if (pendingUpdate_ &&
                            pendingUpdate_->clientId == clr.clientId &&
                            pendingUpdate_->contextId == clr.contextId) {
                            pendingUpdate_.reset();
                        }
                        if (pendingHover_ &&
                            pendingHover_->clientId == clr.clientId &&
                            pendingHover_->contextId == clr.contextId) {
                            pendingHover_.reset();
                        }
                        wake = true;
                    }
                    break;
                }
                case ipc::RendererMessageType::HoverCandidate: {
                    ipc::RendererHoverCandidateMsg hov;
                    if (ipc::decodeRendererHoverCandidate(frame.payload, hov)) {
                        pendingHover_ = hov;
                        wake = true;
                    }
                    break;
                }
                default:
                    break;
                }
            }
            if (wake && hostHwnd_)
                PostMessageW(hostHwnd_, kMsgProcessQueue, 0, 0);
        }
        pipeClosed_.store(true, std::memory_order_release);
        if (hostHwnd_)
            PostMessageW(hostHwnd_, kMsgPipeDisconnected, 0, 0);
    }

    bool sendFrame(const ipc::Frame &frame) {
        std::lock_guard<std::mutex> lock(writeMutex_);
        if (pipe_ == INVALID_HANDLE_VALUE)
            return false;
        return ipc::writeFrame(pipe_, frame, 1000, stopEvent_);
    }

    void sendStatus(bool ready, uint64_t skinRev, const std::string &skinId,
                    const std::string &error) {
        ipc::RendererStatusMsg status{ready, skinRev, skinId, error};
        sendFrame(ipc::makeRendererFrame(ipc::RendererMessageType::Status,
                                         ipc::encodeRendererStatus(status)));
    }

    bool initGraphicsAndComposition() {
        coreMessaging_ = LoadLibraryExW(L"CoreMessaging.dll", nullptr,
                                        LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!coreMessaging_)
            return false;
        using CreateDqcFn = HRESULT(WINAPI *)(
            DispatcherQueueOptions,
            ABI::Windows::System::IDispatcherQueueController **);
        const auto createDqc = reinterpret_cast<CreateDqcFn>(
            GetProcAddress(coreMessaging_, "CreateDispatcherQueueController"));
        if (!createDqc)
            return false;
        DispatcherQueueOptions dqOpts{sizeof(DispatcherQueueOptions),
                                      DQTYPE_THREAD_CURRENT, DQTAT_COM_STA};
        if (FAILED(createDqc(dqOpts, &dispatcherQueueController_)))
            return false;

        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1,
                                      D3D_FEATURE_LEVEL_11_0,
                                      D3D_FEATURE_LEVEL_10_1,
                                      D3D_FEATURE_LEVEL_10_0};
        D3D_FEATURE_LEVEL level{};
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
            static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
            &d3dDevice_, &level, &d3dContext_);
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels,
                static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                &d3dDevice_, &level, &d3dContext_);
        }
        if (FAILED(hr) || !d3dDevice_ || !d3dContext_)
            return false;

        D3D11_TEXTURE2D_DESC beaconDesc{};
        beaconDesc.Width = kBeaconStripWidthPx;
        beaconDesc.Height = kBeaconStripHeightPx;
        beaconDesc.MipLevels = 1;
        beaconDesc.ArraySize = 1;
        beaconDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        beaconDesc.SampleDesc.Count = 1;
        beaconDesc.Usage = D3D11_USAGE_STAGING;
        beaconDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(d3dDevice_->CreateTexture2D(&beaconDesc, nullptr,
                                               &beaconStaging_)))
            return false;

        D3D11_TEXTURE2D_DESC cropDesc = beaconDesc;
        cropDesc.Width = kCanvasWidthPx;
        cropDesc.Height = kCanvasHeightPx;
        if (FAILED(d3dDevice_->CreateTexture2D(&cropDesc, nullptr,
                                               &cropStaging_)))
            return false;

        ComPtr<IDXGIDevice> dxgiDevice;
        if (FAILED(d3dDevice_.As(&dxgiDevice)))
            return false;
        winrt::com_ptr<::IInspectable> inspectableDevice;
        if (FAILED(CreateDirect3D11DeviceFromDXGIDevice(
                dxgiDevice.Get(), inspectableDevice.put())))
            return false;
        winrtDevice_ = inspectableDevice
                           .as<winrt::Windows::Graphics::DirectX::Direct3D11::
                                   IDirect3DDevice>();

        try {
            compositor_ = winrt::Windows::UI::Composition::Compositor();
            rootVisual_ = compositor_.CreateContainerVisual();
            rootVisual_.Size({static_cast<float>(kCanvasWidthPx),
                              static_cast<float>(kCanvasHeightPx)});
            webVisual_ = compositor_.CreateContainerVisual();
            webVisual_.Size({static_cast<float>(kCanvasWidthPx),
                             static_cast<float>(kCanvasHeightPx)});
            nudgeVisual_ = compositor_.CreateSpriteVisual();
            nudgeVisual_.Size({1.0f, 1.0f});
            nudgeVisual_.Opacity(0.0f);
            rootVisual_.Children().InsertAtTop(webVisual_);
            rootVisual_.Children().InsertAtTop(nudgeVisual_);

            captureItem_ = winrt::Windows::Graphics::Capture::
                GraphicsCaptureItem::CreateFromVisual(rootVisual_);
            if (!captureItem_)
                return false;

            framePool_ = winrt::Windows::Graphics::Capture::
                Direct3D11CaptureFramePool::Create(
                    winrtDevice_,
                    winrt::Windows::Graphics::DirectX::DirectXPixelFormat::
                        B8G8R8A8UIntNormalized,
                    2,
                    {static_cast<int32_t>(kCanvasWidthPx),
                     static_cast<int32_t>(kCanvasHeightPx)});
            frameArrivedRevoker_ = framePool_.FrameArrived(
                winrt::auto_revoke,
                [this](auto const &, auto const &) { onFrameArrived(); });
            captureSession_ = framePool_.CreateCaptureSession(captureItem_);
            try {
                captureSession_.IsCursorCaptureEnabled(false);
            } catch (...) {
            }
            try {
                // Available on Windows 10 2104+ / Windows 11 (API contract v12).
                captureSession_.IsBorderRequired(false);
            } catch (...) {
            }
            captureSession_.StartCapture();
        } catch (...) {
            return false;
        }
        return true;
    }

    bool initWebView() {
        SetEnvironmentVariableW(L"WEBVIEW2_DEFAULT_BACKGROUND_COLOR",
                                L"00000000");
        SetEnvironmentVariableW(
            L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS",
            L"--disable-background-timer-throttling "
            L"--disable-renderer-backgrounding "
            L"--disable-features=CalculateNativeWinOcclusion,msSmartScreenProtection "
            L"--disable-extensions "
            L"--disable-component-update "
            L"--no-proxy-server "
            L"--mute-audio");
        const auto userData = webViewUserDataDir(standalone_);
        std::error_code ec;
        fs::create_directories(userData, ec);

        const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
            nullptr, userData.c_str(), nullptr,
            Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                [this](HRESULT result,
                       ICoreWebView2Environment *environment) -> HRESULT {
                    if (FAILED(result) || !environment) {
                        sendStatus(false, 0, {},
                                   "CreateCoreWebView2Environment failed");
                        return S_OK;
                    }
                    env_ = environment;
                    ComPtr<ICoreWebView2Environment3> env3;
                    if (FAILED(env_.As(&env3))) {
                        sendStatus(
                            false, 0, {},
                            "ICoreWebView2Environment3 is not supported");
                        return S_OK;
                    }
                    return env3->CreateCoreWebView2CompositionController(
                        hostHwnd_,
                        Callback<
                            ICoreWebView2CreateCoreWebView2CompositionControllerCompletedHandler>(
                            [this](
                                HRESULT ctrlResult,
                                ICoreWebView2CompositionController *compCtrl)
                                -> HRESULT {
                                onCompositionControllerCreated(ctrlResult,
                                                               compCtrl);
                                return S_OK;
                            })
                            .Get());
                })
                .Get());
        return SUCCEEDED(hr);
    }

    void onCompositionControllerCreated(
        HRESULT result, ICoreWebView2CompositionController *compCtrl) {
        if (FAILED(result) || !compCtrl) {
            sendStatus(false, 0, {},
                       "CreateCoreWebView2CompositionController failed");
            return;
        }
        compController_ = compCtrl;
        if (FAILED(compController_.As(&controller_)) ||
            FAILED(controller_->get_CoreWebView2(&webview_)) || !webview_) {
            sendStatus(false, 0, {}, "Failed to query ICoreWebView2");
            return;
        }

        ComPtr<ICoreWebView2Controller2> ctrl2;
        if (SUCCEEDED(controller_.As(&ctrl2))) {
            COREWEBVIEW2_COLOR transparent{0, 0, 0, 0};
            ctrl2->put_DefaultBackgroundColor(transparent);
        }
        controller_.As(&controller3_);
        if (controller3_) {
            controller3_->put_ShouldDetectMonitorScaleChanges(FALSE);
            controller3_->put_BoundsMode(COREWEBVIEW2_BOUNDS_MODE_USE_RAW_PIXELS);
            controller3_->put_RasterizationScale(1.0);
        }
        RECT bounds{0, 0, static_cast<LONG>(kCanvasWidthPx),
                    static_cast<LONG>(kCanvasHeightPx)};
        controller_->put_Bounds(bounds);
        controller_->put_IsVisible(TRUE);

        auto visualUnknown = webVisual_.as<::IUnknown>();
        if (FAILED(compController_->put_RootVisualTarget(visualUnknown.get()))) {
            sendStatus(false, 0, {}, "put_RootVisualTarget failed");
            return;
        }

        ComPtr<ICoreWebView2Settings> settings;
        if (SUCCEEDED(webview_->get_Settings(&settings)) && settings) {
            settings->put_AreDefaultContextMenusEnabled(FALSE);
            settings->put_AreDefaultScriptDialogsEnabled(FALSE);
            settings->put_IsStatusBarEnabled(FALSE);
            settings->put_IsZoomControlEnabled(FALSE);
        }

        webview_->AddWebResourceRequestedFilter(
            L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
        webview_->add_WebResourceRequested(
            Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                [this](ICoreWebView2 *,
                       ICoreWebView2WebResourceRequestedEventArgs *args)
                    -> HRESULT { return onWebResourceRequested(args); })
                .Get(),
            &resourceToken_);

        webview_->add_WebMessageReceived(
            Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                [this](ICoreWebView2 *,
                       ICoreWebView2WebMessageReceivedEventArgs *args)
                    -> HRESULT { return onWebMessageReceived(args); })
                .Get(),
            &messageToken_);

        webview_->Navigate(L"https://app.fcitx.local/index.html");
    }

    HRESULT
    onWebResourceRequested(ICoreWebView2WebResourceRequestedEventArgs *args) {
        ComPtr<ICoreWebView2WebResourceRequest> req;
        if (FAILED(args->get_Request(&req)) || !req)
            return S_OK;
        LPWSTR rawUri = nullptr;
        if (FAILED(req->get_Uri(&rawUri)) || !rawUri)
            return S_OK;
        const std::string uri = wideToUtf8(rawUri);
        CoTaskMemFree(rawUri);

        auto respondBytes = [&](const uint8_t *data, size_t size,
                                std::string_view mime) -> HRESULT {
            ComPtr<IStream> stream;
            stream.Attach(SHCreateMemStream(
                data, static_cast<UINT>(size)));
            const std::wstring headers =
                L"Content-Type: " + utf8ToWide(mime) +
                L"\r\nCache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\n";
            ComPtr<ICoreWebView2WebResourceResponse> resp;
            if (SUCCEEDED(env_->CreateWebResourceResponse(
                    stream.Get(), 200, L"OK", headers.c_str(), &resp))) {
                args->put_Response(resp.Get());
            }
            return S_OK;
        };

        if (uri.starts_with("https://app.fcitx.local/")) {
            return respondBytes(fcitx::win32::render::kWebViewPageHtml,
                                fcitx::win32::render::kWebViewPageHtmlSize,
                                "text/html; charset=utf-8");
        }

        constexpr std::string_view kSkinPrefix = "https://skin.fcitx.local/";
        if (uri.starts_with(kSkinPrefix)) {
            const auto rel =
                skin::sanitizeAssetPath(uri.substr(kSkinPrefix.size()));
            std::string lower = rel;
            for (char &c : lower)
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
            const auto it = currentSkin_.assets.find(lower);
            if (!lower.empty() && it != currentSkin_.assets.end()) {
                return respondBytes(it->second.data(), it->second.size(),
                                    skin::guessMimeType(lower));
            }
            ComPtr<ICoreWebView2WebResourceResponse> notFound;
            if (SUCCEEDED(env_->CreateWebResourceResponse(
                    nullptr, 404, L"Not Found", L"", &notFound))) {
                args->put_Response(notFound.Get());
            }
            return S_OK;
        }

        // Strict offline sandbox: block every external URL.
        ComPtr<ICoreWebView2WebResourceResponse> forbidden;
        if (SUCCEEDED(env_->CreateWebResourceResponse(
                nullptr, 403, L"Forbidden", L"", &forbidden))) {
            args->put_Response(forbidden.Get());
        }
        return S_OK;
    }

    static ipc::RenderHitRect
    parseHitRectNode(const boost::property_tree::ptree &node) {
        int vals[4]{};
        int i = 0;
        for (const auto &entry : node) {
            if (i >= 4)
                break;
            vals[i++] = entry.second.get_value<int>(0);
        }
        if (i != 4 || vals[2] <= vals[0] || vals[3] <= vals[1])
            return {};
        auto clamp16 = [](int v) -> int16_t {
            return static_cast<int16_t>(std::clamp(v, 0, 32767));
        };
        return {clamp16(vals[0]), clamp16(vals[1]), clamp16(vals[2]),
                clamp16(vals[3])};
    }

    void handleFrameLayoutMessage(const std::string &msg) {
        try {
            std::istringstream ss(msg);
            boost::property_tree::ptree tree;
            boost::property_tree::read_json(ss, tree);
            if (tree.get<std::string>("type", "") != "frameLayout")
                return;

            FrameLayoutEntry entry;
            const uint64_t genLow = tree.get<uint64_t>("genLow", 0);
            const uint64_t genHigh = tree.get<uint64_t>("genHigh", 0);
            entry.rev48 =
                (genLow & 0xffffffffULL) | ((genHigh & 0xffffULL) << 32);
            entry.skinRev24 = tree.get<uint32_t>("skinRev", 0) & 0xffffffU;
            entry.dpi = tree.get<uint32_t>("dpi", 96);
            if (tree.get<bool>("prevEnabled", false))
                entry.hitFlags |= ipc::kRenderHitPrevEnabled;
            if (tree.get<bool>("nextEnabled", false))
                entry.hitFlags |= ipc::kRenderHitNextEnabled;
            if (tree.get<bool>("hoverSupported", false))
                entry.hitFlags |= ipc::kRenderHitHoverSupported;
            if (const auto prev = tree.get_child_optional("prev"))
                entry.prevPageRect = parseHitRectNode(*prev);
            if (const auto next = tree.get_child_optional("next"))
                entry.nextPageRect = parseHitRectNode(*next);
            if (const auto cands = tree.get_child_optional("candidates")) {
                uint16_t count = 0;
                for (const auto &item : *cands) {
                    if (count >= ipc::kMaxRenderHitCandidates)
                        break;
                    entry.candidateRects[count++] =
                        parseHitRectNode(item.second);
                }
                entry.candidateRectCount = count;
            }

            for (auto &existing : layouts_) {
                if (existing.rev48 == entry.rev48 &&
                    existing.skinRev24 == entry.skinRev24 &&
                    existing.dpi == entry.dpi) {
                    existing = entry;
                    nudgeCompositionIfUnpublished(entry);
                    return;
                }
            }
            if (layouts_.size() >= 8)
                layouts_.pop_front();
            layouts_.push_back(entry);
            nudgeCompositionIfUnpublished(entry);
        } catch (...) {
        }
    }

    void nudgeCompositionIfUnpublished(const FrameLayoutEntry &entry) {
        if (!activeCandidateUpdate_ || !nudgeVisual_)
            return;
        const auto &target = *activeCandidateUpdate_;
        const uint64_t targetRev48 = target.revision & 0xffffffffffffULL;
        const uint32_t targetDpi = std::clamp(target.dpi, 48U, 384U);
        if (entry.rev48 != targetRev48 ||
            entry.skinRev24 != (target.skinRevision & 0xffffffU) ||
            entry.dpi != targetDpi) {
            return;
        }
        if (lastPublishedClient_ == target.clientId &&
            lastPublishedContext_ == target.contextId &&
            lastPublishedRevision_ == target.revision &&
            lastPublishedSkinRevision_ == target.skinRevision &&
            lastPublishedHoverSerial_ == activeHoverSerial_) {
            return;
        }
        nudgeToggle_ = !nudgeToggle_;
        nudgeVisual_.Offset({nudgeToggle_ ? 1.0f : 0.0f, 0.0f, 0.0f});
    }

    const FrameLayoutEntry *findLayout(uint64_t rev48, uint32_t skinRev24,
                                       uint32_t dpi) const {
        for (auto it = layouts_.rbegin(); it != layouts_.rend(); ++it) {
            if (it->rev48 == rev48 && it->skinRev24 == skinRev24 &&
                it->dpi == dpi) {
                return &(*it);
            }
        }
        return nullptr;
    }

    HRESULT
    onWebMessageReceived(ICoreWebView2WebMessageReceivedEventArgs *args) {
        LPWSTR rawMsg = nullptr;
        if (FAILED(args->TryGetWebMessageAsString(&rawMsg)) || !rawMsg)
            return S_OK;
        const std::string msg = wideToUtf8(rawMsg);
        CoTaskMemFree(rawMsg);

        if (msg.find("\"frameLayout\"") != std::string::npos) {
            handleFrameLayoutMessage(msg);
        } else if (msg.find("\"ssrReady\"") != std::string::npos) {
            ssrPageReady_ = true;
            applyCurrentSkin();
            drainIncomingQueue();
        } else if (msg.find("\"skinLoaded\"") != std::string::npos) {
            webViewReady_ = true;
            sendStatus(true, configuredSkinRevision_, currentSkin_.info.id, {});
            if (activeCandidateUpdate_)
                dispatchCandidateRender(*activeCandidateUpdate_);
        }
        return S_OK;
    }

    void applyCurrentSkin() {
        bool fallback = false;
        currentSkin_ = skin::loadSkin(builtinSkinDir_, userSkinDir_,
                                      configuredSkinId_, &fallback);
        if (!ssrPageReady_ || !webview_)
            return;
        std::wstring script = L"window.fcitxSsrApplySkin(";
        appendJsonEscaped(script, currentSkin_.styleJson);
        script += L", " + std::to_wstring(configuredSkinRevision_ & 0xffffffU) +
                  L");";
        webview_->ExecuteScript(script.c_str(), nullptr);
    }

    void resetActiveHover() {
        activeHoverTarget_ = ipc::CandidateHoverTarget::None;
        activeHoverIndex_ = -1;
        activeHoverSerial_ = 0;
    }

    void drainIncomingQueue() {
        std::optional<ipc::RendererConfigureMsg> cfg;
        std::vector<ipc::RendererBindClientMsg> binds;
        std::vector<uint64_t> unbinds;
        std::optional<ipc::RendererUpdateCandidatesMsg> update;
        std::optional<ipc::RendererClearCandidatesMsg> clear;
        std::optional<ipc::RendererHoverCandidateMsg> hover;
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            cfg = std::move(pendingConfig_);
            pendingConfig_.reset();
            binds.swap(pendingBinds_);
            unbinds.swap(pendingUnbinds_);
            update = std::move(pendingUpdate_);
            pendingUpdate_.reset();
            clear = std::move(pendingClear_);
            pendingClear_.reset();
            hover = std::move(pendingHover_);
            pendingHover_.reset();
        }

        for (uint64_t id : unbinds) {
            clientPools_.erase(id);
            if (activeCandidateUpdate_ &&
                activeCandidateUpdate_->clientId == id) {
                activeCandidateUpdate_.reset();
                resetActiveHover();
                clearWebViewCandidates();
            }
        }
        for (const auto &b : binds) {
            auto writer = std::make_unique<ipc::FramePoolWriter>();
            HANDLE section = reinterpret_cast<HANDLE>(
                static_cast<ULONG_PTR>(b.sectionHandle));
            HANDLE event =
                reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(b.eventHandle));
            if (writer->attach(section, event, false)) {
                clientPools_[b.clientId] = std::move(writer);
            } else {
                if (section)
                    CloseHandle(section);
                if (event)
                    CloseHandle(event);
            }
        }
        if (cfg) {
            diag::coreLogger().setEnabled(cfg->detailedLogging);
            configuredSkinRevision_ = cfg->skinRevision;
            configuredSkinId_ = cfg->activeSkinId;
            builtinSkinDir_ = fs::path(utf8ToWide(cfg->builtinSkinDir));
            userSkinDir_ = fs::path(utf8ToWide(cfg->userSkinDir));
            resetActiveHover();
            layouts_.clear();
            applyCurrentSkin();
        }
        if (clear) {
            if (auto it = clientPools_.find(clear->clientId);
                it != clientPools_.end()) {
                it->second->clear();
            }
            if (activeCandidateUpdate_ &&
                activeCandidateUpdate_->clientId == clear->clientId &&
                activeCandidateUpdate_->contextId == clear->contextId) {
                activeCandidateUpdate_.reset();
                resetActiveHover();
                clearWebViewCandidates();
            }
        }
        if (update) {
            activeCandidateUpdate_ = std::move(update);
            resetActiveHover();
            if (ssrPageReady_ && webViewReady_) {
                dispatchCandidateRender(*activeCandidateUpdate_);
            }
        }
        if (hover && activeCandidateUpdate_ &&
            hover->clientId == activeCandidateUpdate_->clientId &&
            hover->contextId == activeCandidateUpdate_->contextId &&
            hover->candidateGeneration ==
                activeCandidateUpdate_->candidateGeneration &&
            ssrPageReady_ && webViewReady_) {
            activeHoverTarget_ = hover->target;
            activeHoverIndex_ =
                hover->target == ipc::CandidateHoverTarget::Candidate
                    ? static_cast<int32_t>(hover->index)
                    : -1;
            activeHoverSerial_ = hover->hoverSerial;
            dispatchHoverRender(hover->target, hover->index,
                                hover->hoverSerial);
        }
    }

    void dispatchHoverRender(ipc::CandidateHoverTarget target, uint32_t index,
                             uint32_t hoverSerial) {
        if (!webview_ || !ssrPageReady_)
            return;
        const int signedIndex =
            target == ipc::CandidateHoverTarget::Candidate
                ? static_cast<int>(index)
                : -1;
        std::wstring script = L"window.fcitxSsrSetHover(";
        script += std::to_wstring(static_cast<unsigned>(target));
        script += L",";
        script += std::to_wstring(signedIndex);
        script += L",";
        script += std::to_wstring(hoverSerial);
        script += L");";
        webview_->ExecuteScript(script.c_str(), nullptr);
        if (nudgeVisual_) {
            nudgeToggle_ = !nudgeToggle_;
            nudgeVisual_.Offset({nudgeToggle_ ? 1.0f : 0.0f, 0.0f, 0.0f});
        }
    }

    void clearWebViewCandidates() {
        if (ssrPageReady_ && webview_)
            webview_->ExecuteScript(L"window.fcitxSsrClear();", nullptr);
    }

    void dispatchCandidateRender(const ipc::RendererUpdateCandidatesMsg &msg) {
        if (!webview_ || !ssrPageReady_)
            return;
        const uint32_t clampedDpi = std::clamp(msg.dpi, 48U, 384U);
        const double scale = static_cast<double>(clampedDpi) / 96.0;
        if (controller3_ && std::abs(scale - currentScale_) > 0.005) {
            controller3_->put_RasterizationScale(scale);
            currentScale_ = scale;
        }

        const bool dark = querySystemDarkMode();
        const std::string accent = querySystemAccentHex();
        // In fcitx5-webview: HORIZONTAL = 0, VERTICAL = 1.
        int webLayout =
            msg.layout == ipc::CandidateLayout::Horizontal ? 0 : 1;
        if (currentSkin_.layoutOverride == "horizontal")
            webLayout = 0;
        else if (currentSkin_.layoutOverride == "vertical")
            webLayout = 1;

        const uint64_t rev48 = msg.revision & 0xffffffffffffULL;
        const uint32_t genLow = static_cast<uint32_t>(rev48 & 0xffffffffULL);
        const uint32_t genHigh = static_cast<uint32_t>((rev48 >> 32) & 0xffffULL);
        const int selectedIndex =
            msg.selected == UINT32_MAX ? -1 : static_cast<int>(msg.selected);

        std::wstring script;
        script.reserve(512 + msg.candidates.size() * 96);
        script += L"window.fcitxSsrRender({genLow:";
        script += std::to_wstring(genLow);
        script += L",genHigh:";
        script += std::to_wstring(genHigh);
        script += L",skinRev:";
        script += std::to_wstring(msg.skinRevision & 0xffffffU);
        script += L",dpi:";
        script += std::to_wstring(clampedDpi);
        script += L",layout:";
        script += std::to_wstring(webLayout);
        script += L",theme:";
        script += dark ? L"2" : L"1";
        script += L",accent:";
        appendJsonEscaped(script, accent);
        script += L",selected:";
        script += std::to_wstring(selectedIndex);
        script += L",hasPrev:";
        script += msg.hasPrev ? L"true" : L"false";
        script += L",hasNext:";
        script += msg.hasNext ? L"true" : L"false";
        script += L",candidates:[";
        for (size_t i = 0; i < msg.candidates.size(); ++i) {
            if (i > 0)
                script.push_back(L',');
            script += L"{text:";
            appendJsonEscaped(script, msg.candidates[i].text);
            script += L",label:";
            appendJsonEscaped(script, msg.candidates[i].label);
            script += L",comment:";
            appendJsonEscaped(script, msg.candidates[i].comment);
            script.push_back(L'}');
        }
        script += L"]});";

        dispatchedAtUs_ = steadyMicros();
        webview_->ExecuteScript(script.c_str(), nullptr);

        // Nudge invisible composition visual so DirectComposition always emits
        // a fresh frame even when candidate pixel bounds happen to be tiny.
        if (nudgeVisual_) {
            nudgeToggle_ = !nudgeToggle_;
            nudgeVisual_.Offset({nudgeToggle_ ? 1.0f : 0.0f, 0.0f, 0.0f});
        }
    }

    void onFrameArrived() {
        auto frame = framePool_.TryGetNextFrame();
        if (!frame || !activeCandidateUpdate_)
            return;

        const auto &target = *activeCandidateUpdate_;
        if (lastPublishedClient_ == target.clientId &&
            lastPublishedContext_ == target.contextId &&
            lastPublishedRevision_ == target.revision &&
            lastPublishedSkinRevision_ == target.skinRevision &&
            lastPublishedHoverSerial_ == activeHoverSerial_) {
            return;
        }

        auto surface = frame.Surface();
        if (!surface)
            return;
        auto access = surface.try_as<IDirect3DDxgiInterfaceAccess>();
        if (!access)
            return;
        ComPtr<ID3D11Texture2D> gpuTex;
        if (FAILED(access->GetInterface(IID_PPV_ARGS(&gpuTex))) || !gpuTex)
            return;

        D3D11_TEXTURE2D_DESC desc{};
        gpuTex->GetDesc(&desc);
        if (desc.Width < 48 || desc.Height < 16)
            return;

        // Stage 1: Copy only the tiny 512x32 top-left strip to inspect the 12
        // opaque 4x4 beacon blocks (~0.01 ms).
        const UINT stripW = std::min(desc.Width, kBeaconStripWidthPx);
        const UINT stripH = std::min(desc.Height, kBeaconStripHeightPx);
        D3D11_BOX beaconBox{0, 0, 0, stripW, stripH, 1};
        d3dContext_->CopySubresourceRegion(beaconStaging_.Get(), 0, 0, 0, 0,
                                           gpuTex.Get(), 0, &beaconBox);

        D3D11_MAPPED_SUBRESOURCE beaconMap{};
        if (FAILED(d3dContext_->Map(beaconStaging_.Get(), 0, D3D11_MAP_READ, 0,
                                    &beaconMap)))
            return;
        ipc::BeaconPayload beacon;
        const uint32_t clampedDpi = std::clamp(target.dpi, 48U, 384U);
        const double expectedScale = static_cast<double>(clampedDpi) / 96.0;
        const bool beaconOk = ipc::decodeBeaconFromBgraStrip(
            static_cast<const uint8_t *>(beaconMap.pData), beaconMap.RowPitch,
            stripW, stripH, expectedScale, beacon);
        d3dContext_->Unmap(beaconStaging_.Get(), 0);

        if (!beaconOk)
            return;
        const uint64_t expectedRev48 = target.revision & 0xffffffffffffULL;
        if (beacon.generationLow48 != expectedRev48 ||
            beacon.dpi != clampedDpi ||
            beacon.flags != static_cast<uint8_t>(activeHoverSerial_ & 0xffU)) {
            return;
        }
        const auto *layout = findLayout(
            expectedRev48, target.skinRevision & 0xffffffU, clampedDpi);
        if (!layout)
            return;
        if (static_cast<uint32_t>(beacon.cropX) + beacon.cropW > desc.Width ||
            static_cast<uint32_t>(beacon.cropY) + beacon.cropH > desc.Height ||
            beacon.cropW > ipc::kRenderMaxWidth ||
            beacon.cropH > ipc::kRenderMaxHeight) {
            return;
        }

        auto poolIt = clientPools_.find(target.clientId);
        if (poolIt == clientPools_.end() || !poolIt->second->valid())
            return;

        // Stage 2: Copy only the tight cropped candidate rectangle to staging.
        D3D11_BOX cropBox{beacon.cropX,
                          beacon.cropY,
                          0,
                          static_cast<UINT>(beacon.cropX + beacon.cropW),
                          static_cast<UINT>(beacon.cropY + beacon.cropH),
                          1};
        d3dContext_->CopySubresourceRegion(cropStaging_.Get(), 0, 0, 0, 0,
                                           gpuTex.Get(), 0, &cropBox);

        D3D11_MAPPED_SUBRESOURCE cropMap{};
        if (FAILED(d3dContext_->Map(cropStaging_.Get(), 0, D3D11_MAP_READ, 0,
                                    &cropMap)))
            return;

        ipc::RenderedFrameMetadata meta;
        meta.contextId = target.contextId;
        meta.revision = target.revision;
        meta.candidateGeneration = target.candidateGeneration;
        meta.skinRevision = target.skinRevision;
        meta.dpi = clampedDpi;
        meta.widthPx = beacon.cropW;
        meta.heightPx = beacon.cropH;
        meta.strideBytes = static_cast<uint32_t>(beacon.cropW) * 4U;
        meta.contentInsetLeftPx = beacon.insetLeft;
        meta.contentInsetTopPx = beacon.insetTop;
        meta.contentInsetRightPx = beacon.insetRight;
        meta.contentInsetBottomPx = beacon.insetBottom;
        meta.producedTickUs = steadyMicros();
        meta.hoverSerial = activeHoverSerial_;
        meta.hitFlags = layout->hitFlags;
        meta.hoverTargetKind = static_cast<uint8_t>(activeHoverTarget_);
        meta.hoverTargetIndex = activeHoverIndex_;
        meta.candidateRectCount = layout->candidateRectCount;
        meta.prevPageRect = layout->prevPageRect;
        meta.nextPageRect = layout->nextPageRect;
        meta.candidateRects = layout->candidateRects;

        const bool published = poolIt->second->publish(
            meta, static_cast<const uint8_t *>(cropMap.pData),
            cropMap.RowPitch);
        d3dContext_->Unmap(cropStaging_.Get(), 0);

        if (published) {
            lastPublishedClient_ = target.clientId;
            lastPublishedContext_ = target.contextId;
            lastPublishedRevision_ = target.revision;
            lastPublishedSkinRevision_ = target.skinRevision;
            lastPublishedHoverSerial_ = activeHoverSerial_;
        }
    }

    void shutdown() {
        stopping_.store(true, std::memory_order_release);
        if (stopEvent_)
            SetEvent(stopEvent_);
        if (pipe_ != INVALID_HANDLE_VALUE) {
            CancelIoEx(pipe_, nullptr);
            CloseHandle(pipe_);
            pipe_ = INVALID_HANDLE_VALUE;
        }
        if (readerThread_.joinable())
            readerThread_.join();
        if (stopEvent_) {
            CloseHandle(stopEvent_);
            stopEvent_ = nullptr;
        }
        if (serverProcess_) {
            CloseHandle(serverProcess_);
            serverProcess_ = nullptr;
        }
        clientPools_.clear();

        try {
            frameArrivedRevoker_.revoke();
            if (captureSession_) {
                captureSession_.Close();
                captureSession_ = nullptr;
            }
            if (framePool_) {
                framePool_.Close();
                framePool_ = nullptr;
            }
            captureItem_ = nullptr;
        } catch (...) {
        }

        if (webview_) {
            webview_->remove_WebResourceRequested(resourceToken_);
            webview_->remove_WebMessageReceived(messageToken_);
        }
        if (controller_)
            controller_->Close();
        controller3_.Reset();
        controller_.Reset();
        compController_.Reset();
        webview_.Reset();
        env_.Reset();

        nudgeVisual_ = nullptr;
        webVisual_ = nullptr;
        rootVisual_ = nullptr;
        compositor_ = nullptr;
        winrtDevice_ = nullptr;
        cropStaging_.Reset();
        beaconStaging_.Reset();
        d3dContext_.Reset();
        d3dDevice_.Reset();
        dispatcherQueueController_.Reset();
        if (coreMessaging_) {
            FreeLibrary(coreMessaging_);
            coreMessaging_ = nullptr;
        }
        if (hostHwnd_) {
            DestroyWindow(hostHwnd_);
            hostHwnd_ = nullptr;
        }
    }

    std::wstring pipeName_;
    bool standalone_ = false;
    HWND hostHwnd_ = nullptr;
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    HANDLE serverProcess_ = nullptr;
    HANDLE stopEvent_ = nullptr;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> pipeClosed_{false};
    std::thread readerThread_;
    std::mutex writeMutex_;
    std::mutex queueMutex_;

    std::optional<ipc::RendererConfigureMsg> pendingConfig_;
    std::vector<ipc::RendererBindClientMsg> pendingBinds_;
    std::vector<uint64_t> pendingUnbinds_;
    std::optional<ipc::RendererUpdateCandidatesMsg> pendingUpdate_;
    std::optional<ipc::RendererClearCandidatesMsg> pendingClear_;
    std::optional<ipc::RendererHoverCandidateMsg> pendingHover_;

    std::unordered_map<uint64_t, std::unique_ptr<ipc::FramePoolWriter>>
        clientPools_;
    std::optional<ipc::RendererUpdateCandidatesMsg> activeCandidateUpdate_;
    ipc::CandidateHoverTarget activeHoverTarget_ =
        ipc::CandidateHoverTarget::None;
    int32_t activeHoverIndex_ = -1;
    uint32_t activeHoverSerial_ = 0;
    std::deque<FrameLayoutEntry> layouts_;
    uint64_t configuredSkinRevision_ = 1;
    std::string configuredSkinId_{ipc::kDefaultSkinId};
    fs::path builtinSkinDir_ = skin::defaultBuiltinSkinDirectory();
    fs::path userSkinDir_ = skin::defaultUserSkinDirectory();
    skin::LoadedSkin currentSkin_;

    bool ssrPageReady_ = false;
    bool webViewReady_ = false;
    double currentScale_ = 1.0;
    bool nudgeToggle_ = false;
    uint64_t dispatchedAtUs_ = 0;
    uint64_t lastPublishedClient_ = 0;
    uint64_t lastPublishedContext_ = 0;
    uint64_t lastPublishedRevision_ = 0;
    uint64_t lastPublishedSkinRevision_ = 0;
    uint32_t lastPublishedHoverSerial_ = 0;

    HMODULE coreMessaging_ = nullptr;
    ComPtr<ABI::Windows::System::IDispatcherQueueController>
        dispatcherQueueController_;
    ComPtr<ID3D11Device> d3dDevice_;
    ComPtr<ID3D11DeviceContext> d3dContext_;
    ComPtr<ID3D11Texture2D> beaconStaging_;
    ComPtr<ID3D11Texture2D> cropStaging_;
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice
        winrtDevice_{nullptr};
    winrt::Windows::UI::Composition::Compositor compositor_{nullptr};
    winrt::Windows::UI::Composition::ContainerVisual rootVisual_{nullptr};
    winrt::Windows::UI::Composition::ContainerVisual webVisual_{nullptr};
    winrt::Windows::UI::Composition::SpriteVisual nudgeVisual_{nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureItem captureItem_{nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool framePool_{
        nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::
        FrameArrived_revoker frameArrivedRevoker_;
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession captureSession_{
        nullptr};

    ComPtr<ICoreWebView2Environment> env_;
    ComPtr<ICoreWebView2CompositionController> compController_;
    ComPtr<ICoreWebView2Controller> controller_;
    ComPtr<ICoreWebView2Controller3> controller3_;
    ComPtr<ICoreWebView2> webview_;
    EventRegistrationToken resourceToken_{};
    EventRegistrationToken messageToken_{};
};

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring customPipe;
    bool standalone = false;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            if (std::wstring_view(argv[i]) == L"--standalone-pipe" &&
                i + 1 < argc) {
                customPipe = argv[++i];
                standalone = true;
            }
        }
        LocalFree(argv);
    }

    try {
        if (!standalone) {
            if (!ipc::serviceAutoStartAllowed())
                return 0;
            ipc::ServiceProcess service(L"Renderer");
            if (!service.acquire())
                return 0;
            const auto pipeName = ipc::renderPipeName();
            if (pipeName.empty())
                return 2;
            RendererApp app(pipeName, false);
            const int rc = app.run(&service);
            service.closeStopEvent();
            return rc;
        } else {
            ipc::requireHostServices();
            RendererApp app(customPipe, true);
            return app.run(nullptr);
        }
    } catch (...) {
        return 1;
    }
}
