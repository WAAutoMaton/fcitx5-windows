#include "../ipc/installation.h"
#include "keypolicy.h"
#include "tsf.h"

namespace fcitx {

bool Tsf::initMessageWindow() {
    HINSTANCE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&messageWindowProc), &module);
    WNDCLASSW windowClass{};
    windowClass.hInstance = module;
    windowClass.lpfnWndProc = messageWindowProc;
    windowClass.lpszClassName = L"Fcitx5WindowsDispatchV2";
    if (!RegisterClassW(&windowClass) &&
        GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    messageWindow_ = CreateWindowExW(0, windowClass.lpszClassName, L"", 0, 0, 0,
                                     0, 0, HWND_MESSAGE, nullptr, module, this);
    return messageWindow_ && SetTimer(messageWindow_, 1, 100, nullptr);
}

LRESULT CALLBACK Tsf::messageWindowProc(HWND window, UINT message,
                                        WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto *creation = reinterpret_cast<CREATESTRUCTW *>(lParam);
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
    }
    auto *self =
        reinterpret_cast<Tsf *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (self && message == WM_TIMER) {
        self->AddRef();
        if (wParam == kRenderFallbackTimerId)
            self->onRenderFallbackTimeout();
        else
            self->pollState();
        self->Release();
        return 0;
    }
    if (self && message == kRenderFrameReadyMessage) {
        self->AddRef();
        self->onRenderFrameReady();
        self->Release();
        return 0;
    }
    if (self && message == WM_APP + 1) {
        self->AddRef();
        self->requestNextEdit(false);
        self->Release();
        return 0;
    }
    if (self && message == WM_APP + 2) {
        self->AddRef();
        self->applyKeyboardMode(false);
        self->Release();
        return 0;
    }
    if (self && message == kModeSwitchMessage) {
        self->AddRef();
        if (self->modeSwitchPending_) {
            const LPARAM details =
                static_cast<LPARAM>(self->modeSwitchScan_ & 0xff) << 16 |
                static_cast<LPARAM>((self->modeSwitchScan_ & 0x100) != 0) << 24;
            self->processKey(self->textEditSinkContext_,
                             self->modeSwitchVirtualKey_, details, false,
                             self->modeSwitchModifiers_);
        } else {
            // Compartment writes from inside OnChange can be rejected.
            self->setKeyboardOpen(self->keyboardOpen_);
        }
        self->Release();
        return 0;
    }
    if (self && message == Tsf::kRefreshCandidateMessage) {
        self->AddRef();
        self->candidateRefreshPosted_ = false;
        self->requestCandidatePosition();
        self->Release();
        return 0;
    }
    if (self && (message == LangBarItem::kStatusMenuMessage ||
                 message == kStatusMenuActionMessage)) {
        self->AddRef();
        if (message == LangBarItem::kStatusMenuMessage)
            self->refreshStatusMenu();
        else
            self->processStatusMenu();
        self->Release();
        return 0;
    }
    if (self && message == kCandidateActionMessage) {
        self->AddRef();
        self->processCandidateActions();
        self->Release();
        return 0;
    }
    if (self && message == kCandidateHoverMessage) {
        self->AddRef();
        self->processCandidateHover();
        self->Release();
        return 0;
    }
    if (self && message == LangBarItem::kToggleMessage) {
        self->AddRef();
        self->toggleMode();
        self->Release();
        return 0;
    }
    if (self && (message == LangBarItem::kSettingsMessage ||
                 message == LangBarItem::kUserDataMessage ||
                 message == LangBarItem::kRestartMessage ||
                 message == LangBarItem::kStopMessage ||
                 message == kEnsureServiceMessage)) {
        self->AddRef();
        self->requestService(message);
        self->Release();
        return 0;
    }
    if (self && message == LangBarItem::kAboutMessage) {
        self->AddRef();
        self->about_.close();
        if (!self->modernUi_ && self->inputAllowed_ &&
            self->aboutUi_.begin(self->uiElementMgr_, L"Fcitx5 About", [self] {
                self->about_.close();
                self->aboutUi_.reset();
            })) {
            if (self->about_.show())
                self->aboutUi_.setVisible(true);
            else
                self->aboutUi_.reset();
        }
        self->Release();
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void Tsf::pollState() {
    if (!inputAllowed_)
        return;
    if (restrictedInput_ && langBarItem_)
        langBarItem_->setAvailable(pipe_.connected());
    if (aboutUi_.active() && !about_.handle())
        aboutUi_.reset();
    if (const auto translation = translationMonitor_.poll()) {
        if (langBarItem_)
            langBarItem_.p->setTranslation(translation);
        about_.setTranslation(translation);
    }
    pollServiceTask();
    if (!win32::ipc::clientInstallationAllowsUse()) {
        detachRenderChannel();
        pipe_.disconnect();
        clearRemoteContext();
        hideCandidates();
        return;
    }
    if (serviceHostClosing_ ||
        serviceCommand_ == LangBarItem::kRestartMessage ||
        serviceCommand_ == LangBarItem::kStopMessage) {
        return;
    }
    if (!textEditSinkContext_ || !foreground_) {
        return;
    }
    if (!refreshContextPolicy()) {
        clearRemoteContext();
        return;
    }
    if (candidateLayoutPending_) {
        requestCandidatePosition();
    }
    if (!pipe_.connected()) {
        if (GetTickCount64() < nextReconnect_) {
            return;
        }
        nextReconnect_ = GetTickCount64() + 2000;
        if (!pipe_.connect()) {
            requestService(kEnsureServiceMessage);
            return;
        }
    }
    if (!(GetKeyState(modeSwitchVirtualKey_) & 0x8000) && !modeSwitchPending_)
        modeSwitchKeyDown_ = false;
    refreshShortcuts();
    if (!remoteContextId_ && !initRemoteContext()) {
        return;
    }
    if (!applyKeyboardMode(false)) {
        return;
    }
    PipeClient::KeyReply reply;
    if (!pipe_.poll(remoteContextId_, reply)) {
        detachRenderChannel();
        clearRemoteContext();
        pipe_.disconnect();
        nextReconnect_ = GetTickCount64() + 2000;
        return;
    }
    if (reply.inputMethod != inputMethod_)
        clearStatusMenu();
    scheduleStatusMenu(reply.statusMenuRevision);
    if (editRequested_ && reply.settingsRevision == state_.settingsRevision &&
        reply.commit.empty()) {
        return;
    }
    if (reply.settingsRevision != state_.settingsRevision) {
        hideCandidates();
    }
    if (!reply.commit.empty() || !reply.preedit.empty() || composition_ ||
        !reply.candidates.empty() || anyCandidateWindowVisible()) {
        submitSnapshot(std::move(reply), false);
    } else {
        const auto previousRenderMode = state_.activeRenderMode;
        acceptInputMethod(reply);
        state_ = std::move(reply);
        if (state_.activeRenderMode ==
                win32::ipc::CandidateRenderMode::WebView &&
            previousRenderMode != win32::ipc::CandidateRenderMode::WebView &&
            !renderReader_.valid()) {
            ensureRenderChannel(currentContextDpi());
        }
    }
}

} // namespace fcitx
