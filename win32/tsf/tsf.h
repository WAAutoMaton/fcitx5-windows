#pragma once

#include "../ipc/diagnostic_log.h"
#include "../ipc/renderframe.h"
#include "../ipc/shortcuts.h"
#include "aboutwindow.h"
#include "candidateuielement.h"
#include "candidatewindow.h"
#include "langbaritem.h"
#include "layeredcandidatewindow.h"
#include "pipeclient.h"
#include "renderfallback.h"
#include <atlcomcli.h>
#include <bitset>
#include <deque>
#include <future>
#include <msctf.h>
#include <optional>
#include <string>

namespace fcitx {
class Tsf : public ITfTextInputProcessorEx,
            public ITfThreadMgrEventSink,
            public ITfTextEditSink,
            public ITfKeyEventSink,
            public ITfCompartmentEventSink,
            public ITfCompositionSink,
            public ITfDisplayAttributeProvider,
            public ITfTextLayoutSink {
  public:
    Tsf();
    ~Tsf();

    STDMETHODIMP QueryInterface(REFIID riid, void **ppvObject) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    STDMETHODIMP Activate(ITfThreadMgr *pThreadMgr,
                          TfClientId tfClientId) override;
    STDMETHODIMP Deactivate() override;
    STDMETHODIMP ActivateEx(ITfThreadMgr *pThreadMgr, TfClientId tfClientId,
                            DWORD dwFlags) override;

    STDMETHODIMP OnInitDocumentMgr(ITfDocumentMgr *pDocMgr) override;
    STDMETHODIMP OnUninitDocumentMgr(ITfDocumentMgr *pDocMgr) override;
    STDMETHODIMP OnSetFocus(ITfDocumentMgr *pDocMgrFocus,
                            ITfDocumentMgr *pDocMgrPrevFocus) override;
    STDMETHODIMP OnPushContext(ITfContext *pContext) override;
    STDMETHODIMP OnPopContext(ITfContext *pContext) override;

    STDMETHODIMP OnEndEdit(ITfContext *pic, TfEditCookie ecReadOnly,
                           ITfEditRecord *pEditRecord) override;

    STDMETHODIMP OnSetFocus(BOOL fForeground) override;
    STDMETHODIMP OnTestKeyDown(ITfContext *pContext, WPARAM wParam,
                               LPARAM lParam, BOOL *pfEaten) override;
    STDMETHODIMP OnKeyDown(ITfContext *pContext, WPARAM wParam, LPARAM lParam,
                           BOOL *pfEaten) override;
    STDMETHODIMP OnTestKeyUp(ITfContext *pContext, WPARAM wParam, LPARAM lParam,
                             BOOL *pfEaten) override;
    STDMETHODIMP OnKeyUp(ITfContext *pContext, WPARAM wParam, LPARAM lParam,
                         BOOL *pfEaten) override;
    STDMETHODIMP OnPreservedKey(ITfContext *pContext, REFGUID rguid,
                                BOOL *pfEaten) override;
    STDMETHODIMP OnChange(REFGUID guid) override;

    STDMETHODIMP OnCompositionTerminated(TfEditCookie ecWrite,
                                         ITfComposition *pComposition) override;
    STDMETHODIMP OnLayoutChange(ITfContext *context, TfLayoutCode code,
                                ITfContextView *view) override;
    STDMETHODIMP
    EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo **result) override;
    STDMETHODIMP
    GetDisplayAttributeInfo(REFGUID guid,
                            ITfDisplayAttributeInfo **result) override;

  private:
    friend class SnapshotEditSession;
    friend class CandidatePositionEditSession;
    friend struct TsfCandidateTestAccess;
    HRESULT initThreadMgrEventSink();
    void uninitThreadMgrEventSink();
    bool initTextEditSink(CComPtr<ITfDocumentMgr> documentMgr);
    void refreshCandidatePosition(TfEditCookie cookie, ITfContext *context,
                                  uint64_t generation);
    bool requestCandidatePosition();
    void updateCandidates(TfEditCookie cookie, ITfContext *context,
                          const PipeClient::KeyReply &reply);
    void hideCandidates();
    bool anyCandidateWindowVisible() const {
        return candidates_.visible() || layeredCandidates_.visible();
    }
    bool ensureRenderChannel(uint32_t targetDpi);
    uint32_t currentContextDpi() const;
    bool trackCandidateVisual(const PipeClient::KeyReply &reply);
    void resetRenderVisualState();
    void stopRenderFallbackTimer();
    void detachRenderChannel();
    bool attachRenderChannelHandles(HANDLE section, HANDLE event,
                                    uint32_t targetDpi);
    bool tryPresentWebViewFrame(const PipeClient::KeyReply &reply, HWND owner,
                                RECT logicalAnchor, uint32_t targetDpi);
    bool tryPresentWebViewHoverFrame(const PipeClient::KeyReply &reply,
                                     HWND owner, RECT logicalAnchor,
                                     uint32_t targetDpi);
    void presentCandidatesForAnchor(const PipeClient::KeyReply &reply,
                                    HWND owner, RECT logicalAnchor);
    void onRenderFrameReady();
    void onRenderFallbackTimeout();
    static VOID CALLBACK renderWaitCallback(PVOID context, BOOLEAN);
    bool publishCandidates(ITfContext *context,
                           const PipeClient::KeyReply &reply);
    void showCandidateUi(bool show);
    HRESULT queueCandidateAction(ipc::CandidateAction action,
                                 uint64_t candidateGeneration, uint32_t index);
    void processCandidateActions();
    void onCandidatePopupSelect(uint32_t index);
    void onCandidatePopupPage(bool next);
    void onCandidatePopupHover(ipc::CandidateHoverTarget target,
                               uint32_t index);
    void processCandidateHover();
    bool contextAllowsInput(ITfContext *context) const;
    bool refreshContextPolicy();
    bool scopeAllowsInputAtEdit(ITfContext *context, TfEditCookie cookie) const;
    HRESULT initKeyEventSink();
    void uninitKeyEventSink();
    void refreshShortcuts();
    void updatePreservedShortcuts();
    bool pressedCycleShortcut(UINT &key, UINT &scan, unsigned &modifiers) const;
    HRESULT initKeyboardCompartment();
    void uninitKeyboardCompartment();
    HRESULT initLangBarItem();
    void uninitLangBarItem();
    void notifyLangBarItem();
    bool cycleMode(bool synchronous);
    void acceptInputMethod(const PipeClient::KeyReply &reply);
    void toggleMode();
    HRESULT setKeyboardOpen(bool enabled);
    bool applyKeyboardMode(bool synchronous);
    bool initRemoteContext();
    void clearRemoteContext();
    BOOL processKey(ITfContext *context, WPARAM wParam, LPARAM lParam,
                    bool release, uint32_t modifiers = UINT32_MAX);
    bool submitSnapshot(PipeClient::KeyReply reply, bool synchronous);
    bool requestNextEdit(bool synchronous);
    HRESULT applySnapshot(TfEditCookie cookie, ITfContext *context,
                          const PipeClient::KeyReply &reply,
                          uint64_t generation);
    void finishEdit(uint64_t generation, HRESULT result);
    void cancelComposition();
    void pollState();
    void clearStatusMenu();
    void scheduleStatusMenu(uint64_t revision);
    void refreshStatusMenu();
    bool statusMenuBindingValid(const StatusMenuBinding &binding) const;
    HRESULT queueStatusMenu(const StatusMenuSelection &selection);
    void processStatusMenu();
    static constexpr UINT kStatusMenuActionMessage = WM_APP + 14;
    std::shared_ptr<const StatusMenuCache> statusMenuCache_;
    std::deque<StatusMenuSelection> statusMenuActions_;
    bool statusMenuRefreshPosted_ = false;
    uint64_t statusMenuRevision_ = 0;
    ULONGLONG nextStatusMenuQuery_ = 0;
    void requestService(UINT command);
    void pollServiceTask();
    bool initMessageWindow();
    static LRESULT CALLBACK messageWindowProc(HWND window, UINT message,
                                              WPARAM wParam, LPARAM lParam);

    LONG refCount_ = 1;
    CComPtr<ITfThreadMgr> threadMgr_;
    DWORD activationFlags_ = 0;
    DWORD activeFlags_ = 0;
    HRESULT activeFlagsResult_ = E_FAIL;
    bool activationTokenKnown_ = false, activationPackage_ = false;
    bool inputAllowed_ = true;
    bool scopeAllowed_ = true;
    bool modernUi_ = false;
    bool restrictedInput_ = false;
    CComPtr<ITfUIElementMgr> uiElementMgr_;
    CComPtr<CandidateUIElement> candidateElement_;
    DWORD candidateElementId_ = 0;
    bool candidateElementActive_ = false;
    bool showOwnCandidates_ = true;
    struct CandidateOperation {
        CComPtr<ITfContext> context;
        uint64_t generation;
        uint64_t remoteContext;
        uint64_t candidateGeneration;
        ipc::CandidateAction action;
        uint32_t index;
    };
    struct CandidateHoverOperation {
        CComPtr<ITfContext> context;
        uint64_t generation = 0;
        uint64_t remoteContext = 0;
        uint64_t candidateGeneration = 0;
        ipc::CandidateHoverTarget target = ipc::CandidateHoverTarget::None;
        uint32_t index = 0;
        uint32_t hoverSerial = 0;
    };
    std::deque<CandidateOperation> candidateActions_;
    std::optional<CandidateHoverOperation> pendingHover_;
    bool hoverUpdatePosted_ = false;
    uint32_t nextHoverSerial_ = 0;
    static constexpr UINT kCandidateActionMessage = WM_APP + 12;
    static constexpr UINT kCandidateHoverMessage = WM_APP + 16;
    TfClientId clientId_ = TF_CLIENTID_NULL;
    DWORD threadMgrEventSinkCookie_ = TF_INVALID_COOKIE;
    DWORD textEditSinkCookie_ = TF_INVALID_COOKIE;
    DWORD textLayoutSinkCookie_ = TF_INVALID_COOKIE;
    CComPtr<ITfContext> textEditSinkContext_;
    uint64_t remoteContextId_ = 0;
    PipeClient pipe_;

    CComPtr<ITfComposition> composition_;
    struct EditOperation {
        CComPtr<ITfContext> context;
        PipeClient::KeyReply reply;
        uint64_t generation;
    };
    std::deque<EditOperation> edits_;
    bool editRequested_ = false;
    bool candidateRefreshPosted_ = false;
    bool candidatePositionRequested_ = false;
    bool candidateLayoutPending_ = false;
    ULONGLONG candidateLayoutDeadline_ = 0;
    PipeClient::KeyReply displayedCandidates_;
    CComPtr<ITfContextView> candidateView_;
    HWND candidateOwner_ = nullptr;
    uint64_t generation_ = 0;
    PipeClient::KeyReply state_;
    std::string displayedPreedit_;
    uint32_t displayedCursor_ = 0;
    std::bitset<256> handledKeys_;
    CandidateWindow candidates_;
    LayeredCandidateWindow layeredCandidates_;
    win32::ipc::FramePoolReader renderReader_;
    HANDLE renderWait_ = nullptr;
    uint32_t renderChannelDpi_ = 0;
    win32::ipc::RenderedFrameMetadata renderMeta_{};
    std::vector<uint8_t> renderPixels_;
    HWND lastCandidateOwner_ = nullptr;
    RECT lastCandidateAnchor_{};
    bool hasCandidateAnchor_ = false;
    bool renderFallbackPending_ = false;
    RenderFallbackBudget renderBudget_;
    struct CandidateVisualKey {
        uint64_t contextId = 0;
        uint64_t candidateGeneration = 0;
        uint64_t skinRevision = 0;
        win32::ipc::CandidateLayout layout =
            win32::ipc::CandidateLayout::Vertical;
        bool hasPrev = false;
        bool hasNext = false;
        uint32_t selected = UINT32_MAX;
        std::vector<win32::ipc::Candidate> candidates;
        bool operator==(const CandidateVisualKey &) const = default;
    };
    bool hasRenderVisualKey_ = false;
    CandidateVisualKey renderVisualKey_{};
    uint64_t expectedRenderRevision_ = 0;
    bool renderVisualPresented_ = false;
    uint32_t renderPresentedDpi_ = 0;
    uint32_t renderPresentedHoverSerial_ = 0;
    static constexpr UINT kRenderFrameReadyMessage = WM_APP + 15;
    static constexpr UINT_PTR kRenderFallbackTimerId = 2;
    AboutWindow about_;
    AuxiliaryUI aboutUi_;
    win32::i18n::TranslationMonitor translationMonitor_;
    HWND messageWindow_ = nullptr;
    ULONGLONG nextReconnect_ = 0;
    bool foreground_ = true;
    static constexpr UINT kEnsureServiceMessage = WM_APP + 7;
    static constexpr UINT kRefreshCandidateMessage = WM_APP + 8;
    struct ServiceResult {
        DWORD error;
        bool closingHost = false;
    };
    std::future<ServiceResult> serviceTask_;
    UINT serviceCommand_ = 0;
    UINT pendingServiceCommand_ = 0;
    bool serviceHostClosing_ = false;
    TfGuidAtom attributeAtom_ = TF_INVALID_GUIDATOM;
    bool keyEventSinkAdvised_ = false;
    ipc::Shortcuts shortcuts_ = ipc::defaultShortcuts();
    ULONGLONG nextShortcutCheck_ = 0;
    struct PreservedShortcut {
        GUID guid;
        TF_PRESERVEDKEY key;
        UINT scan;
        unsigned modifiers;
    };
    std::vector<PreservedShortcut> preservedShortcuts_;
    uint32_t preservedShortcutSequence_ = 0;
    UINT modeSwitchVirtualKey_ = VK_SPACE;
    UINT modeSwitchScan_ = 0;
    unsigned modeSwitchModifiers_ = 2;
    bool modeSwitchKeyDown_ = false;
    bool modeSwitchPending_ = false;
    static constexpr UINT kModeSwitchMessage = WM_APP + 9;
    static_assert(LangBarItem::kUserDataMessage != kRefreshCandidateMessage);
    static_assert(LangBarItem::kUserDataMessage != kModeSwitchMessage);
    static_assert(LangBarItem::kAboutMessage != kRefreshCandidateMessage);
    static_assert(LangBarItem::kAboutMessage != kModeSwitchMessage);
    CComPtr<ITfCompartment> keyboardCompartment_;
    DWORD keyboardCompartmentCookie_ = TF_INVALID_COOKIE;
    bool keyboardOpen_ = true;
    std::string inputMethod_;
    CComPtr<ITfLangBarItemMgr> langBarItemManager_;
    CComPtr<LangBarItem> langBarItem_;
};
} // namespace fcitx
