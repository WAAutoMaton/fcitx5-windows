#include "diagnostics.h"
#include "dpiawareness.h"
#include "textutil.h"
#include "tsf.h"
#include <new>
#include <textstor.h>

extern void DllAddRef();
extern void DllRelease();

namespace fcitx {

class SnapshotEditSession final : public ITfEditSession {
  public:
    SnapshotEditSession(Tsf *owner, ITfContext *context,
                        PipeClient::KeyReply reply, uint64_t generation)
        : owner_(owner), context_(context), reply_(std::move(reply)),
          generation_(generation) {
        owner_->AddRef();
    }
    ~SnapshotEditSession() { owner_->Release(); }
    STDMETHODIMP QueryInterface(REFIID id, void **result) override {
        if (!result) {
            return E_INVALIDARG;
        }
        *result = nullptr;
        if (id == IID_IUnknown || id == IID_ITfEditSession) {
            *result = static_cast<ITfEditSession *>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override {
        return InterlockedIncrement(&references_);
    }
    STDMETHODIMP_(ULONG) Release() override {
        const auto remaining = InterlockedDecrement(&references_);
        if (!remaining) {
            delete this;
        }
        return remaining;
    }
    STDMETHODIMP DoEditSession(TfEditCookie cookie) override {
        const auto started = GetTickCount64();
        const auto result =
            owner_->applySnapshot(cookie, context_, reply_, generation_);
        if (win32::diagnostic::tsfLogger().enabled())
            win32::diagnostic::tsfLogger().event(
                win32::diagnostic::Level::Debug, "edit_execute",
                {{"generation", generation_},
                 {"valid_context",
                  context_ == owner_->textEditSinkContext_ ? "true" : "false"},
                 {"hr", static_cast<uint32_t>(result)},
                 {"elapsed_ms", GetTickCount64() - started}});
        owner_->finishEdit(generation_, result);
        return result;
    }

  private:
    LONG references_ = 1;
    Tsf *owner_;
    CComPtr<ITfContext> context_;
    PipeClient::KeyReply reply_;
    uint64_t generation_;
};

class CancelEditSession final : public ITfEditSession {
  public:
    explicit CancelEditSession(ITfComposition *composition)
        : composition_(composition) {
        DllAddRef();
    }
    ~CancelEditSession() { DllRelease(); }
    STDMETHODIMP QueryInterface(REFIID id, void **result) override {
        if (!result) {
            return E_INVALIDARG;
        }
        *result = nullptr;
        if (id == IID_IUnknown || id == IID_ITfEditSession) {
            *result = static_cast<ITfEditSession *>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override {
        return InterlockedIncrement(&references_);
    }
    STDMETHODIMP_(ULONG) Release() override {
        const auto remaining = InterlockedDecrement(&references_);
        if (!remaining) {
            delete this;
        }
        return remaining;
    }
    STDMETHODIMP DoEditSession(TfEditCookie cookie) override {
        CComPtr<ITfRange> range;
        const auto result = composition_->GetRange(&range);
        if (FAILED(result) || !range) {
            return E_FAIL;
        }
        const auto textResult = range->SetText(cookie, 0, L"", 0);
        const auto endResult = composition_->EndComposition(cookie);
        return FAILED(textResult) ? textResult : endResult;
    }

  private:
    LONG references_ = 1;
    CComPtr<ITfComposition> composition_;
};

class CandidatePositionEditSession final : public ITfEditSession {
  public:
    CandidatePositionEditSession(Tsf *owner, ITfContext *context,
                                 uint64_t generation)
        : owner_(owner), context_(context), generation_(generation) {
        owner_->AddRef();
    }
    ~CandidatePositionEditSession() { owner_->Release(); }
    STDMETHODIMP QueryInterface(REFIID id, void **result) override {
        if (!result) {
            return E_INVALIDARG;
        }
        *result = nullptr;
        if (id == IID_IUnknown || id == IID_ITfEditSession) {
            *result = static_cast<ITfEditSession *>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override {
        return InterlockedIncrement(&references_);
    }
    STDMETHODIMP_(ULONG) Release() override {
        const auto remaining = InterlockedDecrement(&references_);
        if (!remaining) {
            delete this;
        }
        return remaining;
    }
    STDMETHODIMP DoEditSession(TfEditCookie cookie) override {
        if (generation_ == owner_->generation_) {
            owner_->candidatePositionRequested_ = false;
        }
        owner_->refreshCandidatePosition(cookie, context_, generation_);
        return S_OK;
    }

  private:
    LONG references_ = 1;
    Tsf *owner_;
    CComPtr<ITfContext> context_;
    uint64_t generation_;
};

void Tsf::cancelComposition() {
    if (!composition_ || !textEditSinkContext_) {
        return;
    }
    CComPtr<ITfEditSession> session;
    session.Attach(new (std::nothrow) CancelEditSession(composition_));
    composition_.Release();
    if (session) {
        HRESULT result = E_FAIL;
        textEditSinkContext_->RequestEditSession(
            clientId_, session, TF_ES_ASYNC | TF_ES_READWRITE, &result);
    }
}

bool Tsf::submitSnapshot(PipeClient::KeyReply reply, bool synchronous) {
    if (!textEditSinkContext_ ||
        (reply.revision && reply.revision <= state_.revision)) {
        win32::diagnostic::tsfLogger().event(win32::diagnostic::Level::Debug,
                                             "snapshot_rejected");
        return false;
    }
    acceptInputMethod(reply);
    state_ = reply;
    state_.commit.clear();
    edits_.push_back({textEditSinkContext_, std::move(reply), generation_});
    return editRequested_ || requestNextEdit(synchronous);
}

bool Tsf::requestCandidatePosition() {
    if (candidateLayoutPending_ &&
        GetTickCount64() >= candidateLayoutDeadline_) {
        stopRenderFallbackTimer();
        renderBudget_.cancelPending();
        renderVisualPresented_ = false;
        candidates_.hide();
        layeredCandidates_.hide();
        if (candidateElement_)
            candidateElement_->setVisible(false);
    }
    if (!textEditSinkContext_ || displayedCandidates_.candidates.empty() ||
        candidatePositionRequested_) {
        return false;
    }
    CComPtr<ITfEditSession> session;
    CComPtr<ITfContext> context = textEditSinkContext_;
    const auto generation = generation_;
    session.Attach(new (std::nothrow)
                       CandidatePositionEditSession(this, context, generation));
    if (!session) {
        return false;
    }
    HRESULT result = E_FAIL;
    candidatePositionRequested_ = true;
    auto request = context->RequestEditSession(
        clientId_, session, TF_ES_SYNC | TF_ES_READ, &result);
    if (generation != generation_ || context != textEditSinkContext_) {
        return false;
    }
    if (FAILED(request) || result == TF_E_SYNCHRONOUS ||
        result == TF_E_LOCKED) {
        result = E_FAIL;
        request = context->RequestEditSession(
            clientId_, session, TF_ES_ASYNC | TF_ES_READ, &result);
    }
    if (FAILED(request) || FAILED(result)) {
        candidatePositionRequested_ = false;
        return false;
    }
    return true;
}

void Tsf::refreshCandidatePosition(TfEditCookie cookie, ITfContext *context,
                                   uint64_t generation) {
    if (generation != generation_ || context != textEditSinkContext_ ||
        !foreground_ || displayedCandidates_.candidates.empty()) {
        win32::diagnostic::tsfLogger().event(win32::diagnostic::Level::Debug,
                                             "candidate_refresh_rejected");
        return;
    }
    if (displayedCandidates_.settingsRevision < state_.settingsRevision) {
        hideCandidates();
        return;
    }
    updateCandidates(cookie, context, displayedCandidates_);
}

void Tsf::stopRenderFallbackTimer() {
    if (renderFallbackPending_ && messageWindow_) {
        KillTimer(messageWindow_, kRenderFallbackTimerId);
    }
    renderFallbackPending_ = false;
}

bool Tsf::trackCandidateVisual(const PipeClient::KeyReply &reply) {
    if (reply.activeRenderMode != win32::ipc::CandidateRenderMode::WebView) {
        resetRenderVisualState();
        return false;
    }
    CandidateVisualKey visualKey;
    visualKey.contextId = remoteContextId_;
    visualKey.candidateGeneration = reply.candidateGeneration;
    visualKey.skinRevision = reply.skinRevision;
    visualKey.layout = reply.candidateLayout;
    visualKey.hasPrev = reply.hasPrev;
    visualKey.hasNext = reply.hasNext;
    visualKey.selected = reply.selected;
    visualKey.candidates = reply.candidates;
    if (!hasRenderVisualKey_ || renderVisualKey_ != visualKey) {
        renderVisualKey_ = std::move(visualKey);
        hasRenderVisualKey_ = true;
        expectedRenderRevision_ = reply.revision;
        renderVisualPresented_ = false;
        renderPresentedDpi_ = 0;
        renderPresentedHoverSerial_ = 0;
        pendingHover_.reset();
        return true;
    }
    return false;
}

void Tsf::resetRenderVisualState() {
    hasRenderVisualKey_ = false;
    renderVisualKey_ = {};
    expectedRenderRevision_ = 0;
    renderVisualPresented_ = false;
    renderPresentedDpi_ = 0;
    renderPresentedHoverSerial_ = 0;
    pendingHover_.reset();
}

uint32_t Tsf::currentContextDpi() const {
    HWND window = nullptr;
    if (textEditSinkContext_) {
        CComPtr<ITfContextView> view;
        if (SUCCEEDED(textEditSinkContext_->GetActiveView(&view)) && view) {
            view->GetWnd(&window);
        }
    }
    return LayeredCandidateWindow::monitorDpiForWindow(window);
}

void Tsf::hideCandidates() {
    stopRenderFallbackTimer();
    renderBudget_.resetSession();
    resetRenderVisualState();
    hasCandidateAnchor_ = false;
    lastCandidateOwner_ = nullptr;
    candidates_.hide();
    layeredCandidates_.hide();
    auto element = candidateElement_;
    candidateElement_.Release();
    const auto id = candidateElementId_;
    const auto active = candidateElementActive_;
    candidateElementActive_ = false;
    showOwnCandidates_ = !modernUi_;
    if (element)
        element->detach();
    candidateLayoutPending_ = false;
    candidateLayoutDeadline_ = 0;
    displayedCandidates_ = {};
    candidateView_.Release();
    candidateOwner_ = nullptr;
    if (active && uiElementMgr_) {
        CComPtr<ITfUIElementMgr> manager = uiElementMgr_;
        const auto result = manager->EndUIElement(id);
        diagnosticResult(L"EndUIElement", result);
    }
}

void Tsf::showCandidateUi(bool show) {
    showOwnCandidates_ = show;
    if (!show) {
        stopRenderFallbackTimer();
        renderBudget_.cancelPending();
        renderVisualPresented_ = false;
        candidates_.hide();
        layeredCandidates_.hide();
        if (candidateElement_)
            candidateElement_->setVisible(false);
    } else if (messageWindow_ && !candidateRefreshPosted_) {
        candidateRefreshPosted_ =
            PostMessageW(messageWindow_, kRefreshCandidateMessage, 0, 0) !=
            FALSE;
    }
}

VOID CALLBACK Tsf::renderWaitCallback(PVOID context, BOOLEAN) {
    if (const auto hwnd = static_cast<HWND>(context)) {
        PostMessageW(hwnd, kRenderFrameReadyMessage, 0, 0);
    }
}

void Tsf::detachRenderChannel() {
    stopRenderFallbackTimer();
    renderBudget_.cancelPending();
    renderVisualPresented_ = false;
    renderPresentedDpi_ = 0;
    renderPresentedHoverSerial_ = 0;
    pendingHover_.reset();
    if (renderWait_) {
        UnregisterWaitEx(renderWait_, INVALID_HANDLE_VALUE);
        renderWait_ = nullptr;
    }
    renderReader_.close();
    renderChannelDpi_ = 0;
}

bool Tsf::attachRenderChannelHandles(HANDLE section, HANDLE event,
                                     uint32_t targetDpi) {
    detachRenderChannel();
    if (!renderReader_.attachOwned(section, event,
                                   win32::ipc::kRenderPoolTotalBytes)) {
        return false;
    }
    renderChannelDpi_ = targetDpi;
    if (messageWindow_) {
        if (!RegisterWaitForSingleObject(&renderWait_,
                                         renderReader_.eventHandle(),
                                         renderWaitCallback, messageWindow_,
                                         INFINITE, WT_EXECUTEINWAITTHREAD)) {
            renderWait_ = nullptr;
            renderReader_.close();
            renderChannelDpi_ = 0;
            return false;
        }
    }
    return true;
}

bool Tsf::ensureRenderChannel(uint32_t targetDpi) {
    if (renderReader_.valid() && renderChannelDpi_ == targetDpi) {
        return true;
    }
    if (!pipe_.connected() || !remoteContextId_) {
        return false;
    }
    win32::ipc::RenderChannelRequest req{
        targetDpi, win32::ipc::kRenderMaxWidth, win32::ipc::kRenderMaxHeight};
    win32::ipc::RenderChannelReply reply;
    if (!pipe_.attachRenderChannel(remoteContextId_, req, reply) ||
        !reply.available) {
        return false;
    }
    HANDLE section =
        reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(reply.sectionHandle));
    HANDLE event =
        reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(reply.eventHandle));
    return attachRenderChannelHandles(section, event, targetDpi);
}

bool Tsf::tryPresentWebViewFrame(const PipeClient::KeyReply &reply, HWND owner,
                                 RECT logicalAnchor, uint32_t targetDpi) {
    if (!renderReader_.valid() || !remoteContextId_)
        return false;
    const uint64_t minRevision =
        expectedRenderRevision_ ? expectedRenderRevision_ : reply.revision;
    if (!renderReader_.readMatching(remoteContextId_, reply.candidateGeneration,
                                    renderMeta_, renderPixels_, minRevision)) {
        return false;
    }
    if (renderMeta_.dpi != targetDpi ||
        renderMeta_.skinRevision != reply.skinRevision)
        return false;
    stopRenderFallbackTimer();
    candidates_.hide();
    if (!layeredCandidates_.show(renderMeta_, renderPixels_.data(), owner,
                                 logicalAnchor)) {
        return false;
    }
    const auto stats = renderBudget_.completeFrame(GetTickCount64());
    renderVisualPresented_ = true;
    renderPresentedDpi_ = renderMeta_.dpi;
    renderPresentedHoverSerial_ = renderMeta_.hoverSerial;
    if (win32::diagnostic::tsfLogger().enabled()) {
        win32::diagnostic::tsfLogger().event(
            win32::diagnostic::Level::Debug, "render_frame_present",
            {{"elapsed_ms", stats.elapsedMs},
             {"window_sum_ms", stats.windowSumMs},
             {"window_count", stats.windowCount},
             {"dpi", renderMeta_.dpi},
             {"width", renderMeta_.widthPx},
             {"height", renderMeta_.heightPx}});
        if (stats.exceededBudget) {
            win32::diagnostic::tsfLogger().event(
                win32::diagnostic::Level::Info, "render_fallback_triggered",
                {{"reason", "window_budget_exceeded"},
                 {"elapsed_ms", stats.elapsedMs},
                 {"window_sum_ms", stats.windowSumMs},
                 {"window_count", stats.windowCount},
                 {"budget_ms", RenderFallbackBudget::kWindowBudgetMs}});
        }
    }
    if (candidateElement_)
        candidateElement_->setVisible(layeredCandidates_.visible());
    return true;
}

bool Tsf::tryPresentWebViewHoverFrame(const PipeClient::KeyReply &reply,
                                      HWND owner, RECT logicalAnchor,
                                      uint32_t targetDpi) {
    if (!renderReader_.valid() || !remoteContextId_)
        return false;
    const uint64_t minRevision =
        expectedRenderRevision_ ? expectedRenderRevision_ : reply.revision;
    if (!renderReader_.readMatching(remoteContextId_, reply.candidateGeneration,
                                    renderMeta_, renderPixels_, minRevision)) {
        return false;
    }
    if (renderMeta_.dpi != targetDpi ||
        renderMeta_.skinRevision != reply.skinRevision ||
        renderMeta_.hoverSerial == renderPresentedHoverSerial_) {
        return false;
    }
    if (!layeredCandidates_.show(renderMeta_, renderPixels_.data(), owner,
                                 logicalAnchor)) {
        return false;
    }
    renderPresentedHoverSerial_ = renderMeta_.hoverSerial;
    return true;
}

void Tsf::presentCandidatesForAnchor(const PipeClient::KeyReply &reply,
                                     HWND owner, RECT logicalAnchor) {
    lastCandidateOwner_ = owner;
    lastCandidateAnchor_ = logicalAnchor;
    hasCandidateAnchor_ = true;

    if (reply.activeRenderMode != win32::ipc::CandidateRenderMode::WebView) {
        stopRenderFallbackTimer();
        renderBudget_.resetSession();
        resetRenderVisualState();
        layeredCandidates_.hide();
        candidates_.show(reply, owner, logicalAnchor);
        if (candidateElement_)
            candidateElement_->setVisible(candidates_.visible());
        return;
    }

    if (renderBudget_.sessionFallback()) {
        stopRenderFallbackTimer();
        layeredCandidates_.hide();
        candidates_.show(reply, owner, logicalAnchor);
        if (candidateElement_)
            candidateElement_->setVisible(candidates_.visible());
        return;
    }

    const uint32_t targetDpi =
        LayeredCandidateWindow::monitorDpiForAnchor(owner, logicalAnchor);
    if (!ensureRenderChannel(targetDpi)) {
        stopRenderFallbackTimer();
        renderBudget_.cancelPending();
        if (win32::diagnostic::tsfLogger().enabled()) {
            win32::diagnostic::tsfLogger().event(
                win32::diagnostic::Level::Info, "render_fallback_triggered",
                {{"reason", "channel_unavailable"}, {"dpi", targetDpi}});
        }
        layeredCandidates_.hide();
        candidates_.show(reply, owner, logicalAnchor);
        if (candidateElement_)
            candidateElement_->setVisible(candidates_.visible());
        return;
    }

    const bool visualChanged = trackCandidateVisual(reply);
    if (!visualChanged && renderVisualPresented_ &&
        renderPresentedDpi_ == targetDpi && layeredCandidates_.visible()) {
        layeredCandidates_.updateAnchor(owner, logicalAnchor);
        if (candidateElement_)
            candidateElement_->setVisible(layeredCandidates_.visible());
        return;
    }

    if (tryPresentWebViewFrame(reply, owner, logicalAnchor, targetDpi)) {
        return;
    }

    if (layeredCandidates_.visible()) {
        layeredCandidates_.updateAnchor(owner, logicalAnchor);
    }

    const uint64_t waitMs = renderBudget_.beginPending(GetTickCount64());
    if (waitMs == 0 || !messageWindow_) {
        stopRenderFallbackTimer();
        renderBudget_.forceFallback();
        if (win32::diagnostic::tsfLogger().enabled()) {
            win32::diagnostic::tsfLogger().event(
                win32::diagnostic::Level::Info, "render_fallback_triggered",
                {{"reason",
                  waitMs == 0 ? "budget_exhausted" : "no_timer_window"},
                 {"window_sum_ms", renderBudget_.windowSumMs()},
                 {"window_count", renderBudget_.sampleCount()},
                 {"budget_ms", RenderFallbackBudget::kWindowBudgetMs}});
        }
        layeredCandidates_.hide();
        candidates_.show(reply, owner, logicalAnchor);
    } else if (!renderFallbackPending_) {
        if (SetTimer(messageWindow_, kRenderFallbackTimerId,
                     static_cast<UINT>(waitMs), nullptr)) {
            renderFallbackPending_ = true;
        } else {
            renderBudget_.forceFallback();
            layeredCandidates_.hide();
            candidates_.show(reply, owner, logicalAnchor);
        }
    }
    if (candidateElement_)
        candidateElement_->setVisible(anyCandidateWindowVisible());
}

void Tsf::onRenderFrameReady() {
    if (!foreground_ || displayedCandidates_.candidates.empty() ||
        !showOwnCandidates_ || !hasCandidateAnchor_ ||
        renderBudget_.sessionFallback() ||
        displayedCandidates_.activeRenderMode !=
            win32::ipc::CandidateRenderMode::WebView) {
        return;
    }
    const uint32_t targetDpi = LayeredCandidateWindow::monitorDpiForAnchor(
        lastCandidateOwner_, lastCandidateAnchor_);
    if (renderVisualPresented_ && renderPresentedDpi_ == targetDpi &&
        layeredCandidates_.visible()) {
        tryPresentWebViewHoverFrame(displayedCandidates_, lastCandidateOwner_,
                                    lastCandidateAnchor_, targetDpi);
        return;
    }
    tryPresentWebViewFrame(displayedCandidates_, lastCandidateOwner_,
                           lastCandidateAnchor_, targetDpi);
}

void Tsf::onRenderFallbackTimeout() {
    stopRenderFallbackTimer();
    if (!foreground_ || displayedCandidates_.candidates.empty() ||
        !showOwnCandidates_ || !hasCandidateAnchor_) {
        renderBudget_.cancelPending();
        return;
    }
    const uint64_t now = GetTickCount64();
    if (displayedCandidates_.activeRenderMode ==
            win32::ipc::CandidateRenderMode::WebView &&
        !renderBudget_.sessionFallback()) {
        const uint32_t targetDpi = LayeredCandidateWindow::monitorDpiForAnchor(
            lastCandidateOwner_, lastCandidateAnchor_);
        if (tryPresentWebViewFrame(displayedCandidates_, lastCandidateOwner_,
                                   lastCandidateAnchor_, targetDpi)) {
            return;
        }
        if (!renderBudget_.onTimeout(now)) {
            const uint64_t remaining = renderBudget_.remainingBudgetMs(now);
            if (remaining > 0 && messageWindow_ &&
                SetTimer(messageWindow_, kRenderFallbackTimerId,
                         static_cast<UINT>(remaining), nullptr)) {
                renderFallbackPending_ = true;
                return;
            }
            renderBudget_.forceFallback();
        }
    }
    if (win32::diagnostic::tsfLogger().enabled()) {
        win32::diagnostic::tsfLogger().event(
            win32::diagnostic::Level::Info, "render_fallback_triggered",
            {{"reason", "budget_timeout"},
             {"window_sum_ms", renderBudget_.windowSumMs()},
             {"window_count", renderBudget_.sampleCount()},
             {"budget_ms", RenderFallbackBudget::kWindowBudgetMs}});
    }
    layeredCandidates_.hide();
    candidates_.show(displayedCandidates_, lastCandidateOwner_,
                     lastCandidateAnchor_);
    if (candidateElement_)
        candidateElement_->setVisible(candidates_.visible());
}

bool Tsf::publishCandidates(ITfContext *context,
                            const PipeClient::KeyReply &reply) {
    if (!uiElementMgr_)
        return !modernUi_;
    CComPtr<ITfDocumentMgr> document;
    if (FAILED(context->GetDocumentMgr(&document)))
        return !modernUi_;
    const auto generation = generation_;
    CComPtr<ITfUIElementMgr> manager = uiElementMgr_;
    if (!candidateElement_) {
        CComPtr<CandidateUIElement> element;
        element.Attach(new (std::nothrow) CandidateUIElement(
            [this](bool show) { showCandidateUi(show); },
            [this](ipc::CandidateAction action, uint64_t identity,
                   uint32_t index) {
                return queueCandidateAction(action, identity, index);
            }));
        if (!element)
            return false;
        element->publish(reply, document);
        candidateElement_ = element;
        BOOL show = TRUE;
        DWORD id = 0;
        const auto showSerial = element->showSerial();
        const auto result = manager->BeginUIElement(element, &show, &id);
        if (win32::diagnostic::tsfLogger().enabled())
            win32::diagnostic::tsfLogger().event(
                win32::diagnostic::Level::Debug, "ui_element_begin",
                {{"hr", static_cast<uint32_t>(result)},
                 {"show", show ? "true" : "false"},
                 {"element", id}});
        diagnosticResult(show ? L"BeginUIElement own UI"
                              : L"BeginUIElement host UI",
                         result);
        if (generation != generation_ || context != textEditSinkContext_ ||
            candidateElement_ != element) {
            element->detach();
            if (SUCCEEDED(result))
                manager->EndUIElement(id);
            return false;
        }
        if (FAILED(result)) {
            element->detach();
            candidateElement_.Release();
            showOwnCandidates_ = !modernUi_;
            OutputDebugStringW(L"Fcitx5: BeginUIElement failed.\n");
            return !modernUi_;
        }
        candidateElementId_ = id;
        candidateElementActive_ = true;
        if (!show || element->showSerial() == showSerial)
            showCandidateUi(show != FALSE);
    } else {
        CComPtr<CandidateUIElement> element = candidateElement_;
        const auto changes = element->publish(reply, document);
        if (changes && candidateElementActive_) {
            const auto result = manager->UpdateUIElement(candidateElementId_);
            diagnosticResult(L"UpdateUIElement", result);
            if (FAILED(result)) {
                showCandidateUi(false);
                OutputDebugStringW(L"Fcitx5: UpdateUIElement failed.\n");
                return false;
            }
        }
        if (generation != generation_ || context != textEditSinkContext_ ||
            candidateElement_ != element)
            return false;
    }
    return showOwnCandidates_;
}

HRESULT Tsf::queueCandidateAction(ipc::CandidateAction action,
                                  uint64_t identity, uint32_t index) {
    if (!messageWindow_ || !foreground_ ||
        !contextAllowsInput(textEditSinkContext_) || !remoteContextId_ ||
        !identity || identity != displayedCandidates_.candidateGeneration)
        return E_UNEXPECTED;
    if (candidateActions_.size() >= 32)
        return HRESULT_FROM_WIN32(ERROR_BUSY);
    try {
        candidateActions_.push_back({textEditSinkContext_, generation_,
                                     remoteContextId_, identity, action,
                                     index});
    } catch (const std::bad_alloc &) {
        return E_OUTOFMEMORY;
    }
    if (!PostMessageW(messageWindow_, kCandidateActionMessage, 0, 0)) {
        candidateActions_.pop_back();
        return E_FAIL;
    }
    return S_OK;
}

void Tsf::processCandidateActions() {
    if (candidateActions_.empty())
        return;
    const auto operation = candidateActions_.front();
    candidateActions_.pop_front();
    if (operation.context != textEditSinkContext_ ||
        operation.generation != generation_ ||
        operation.remoteContext != remoteContextId_ || !foreground_)
        return;
    if (!refreshContextPolicy()) {
        clearRemoteContext();
        return;
    }
    const auto previous = state_;
    PipeClient::KeyReply reply;
    if (!pipe_.candidateAction(operation.remoteContext,
                               operation.candidateGeneration, operation.action,
                               operation.index, reply)) {
        candidateActions_.clear();
        hideCandidates();
        OutputDebugStringW(
            L"Fcitx5: candidate action rejected or transport unavailable.\n");
        if (!pipe_.connected())
            clearRemoteContext();
        return;
    }
    if (operation.context != textEditSinkContext_ ||
        operation.generation != generation_ ||
        operation.remoteContext != remoteContextId_)
        return;
    if (operation.action == ipc::CandidateAction::Select &&
        reply.candidates == previous.candidates &&
        reply.preedit == previous.preedit &&
        reply.inputMethod == previous.inputMethod &&
        reply.settingsRevision == previous.settingsRevision) {
        for (auto &queued : candidateActions_)
            if (queued.context == operation.context &&
                queued.generation == operation.generation &&
                queued.candidateGeneration == operation.candidateGeneration)
                queued.candidateGeneration = reply.candidateGeneration;
    } else if ((operation.action == ipc::CandidateAction::PagePrev ||
                operation.action == ipc::CandidateAction::PageNext) &&
               !reply.candidates.empty() && reply.candidateGeneration) {
        for (auto &queued : candidateActions_)
            if (queued.context == operation.context &&
                queued.generation == operation.generation &&
                queued.candidateGeneration == operation.candidateGeneration &&
                (queued.action == ipc::CandidateAction::PagePrev ||
                 queued.action == ipc::CandidateAction::PageNext))
                queued.candidateGeneration = reply.candidateGeneration;
    }
    submitSnapshot(std::move(reply), false);
}

void Tsf::onCandidatePopupSelect(uint32_t index) {
    if (!displayedCandidates_.candidateGeneration ||
        index >= displayedCandidates_.candidates.size()) {
        return;
    }
    queueCandidateAction(ipc::CandidateAction::Finalize,
                         displayedCandidates_.candidateGeneration, index);
}

void Tsf::onCandidatePopupPage(bool next) {
    if (!displayedCandidates_.candidateGeneration)
        return;
    if (next ? !displayedCandidates_.hasNext : !displayedCandidates_.hasPrev)
        return;
    queueCandidateAction(next ? ipc::CandidateAction::PageNext
                              : ipc::CandidateAction::PagePrev,
                         displayedCandidates_.candidateGeneration, 0);
}

void Tsf::onCandidatePopupHover(ipc::CandidateHoverTarget target,
                                uint32_t index) {
    if (!messageWindow_ || !foreground_ ||
        !contextAllowsInput(textEditSinkContext_) || !remoteContextId_ ||
        !displayedCandidates_.candidateGeneration ||
        displayedCandidates_.activeRenderMode !=
            win32::ipc::CandidateRenderMode::WebView ||
        renderBudget_.sessionFallback()) {
        return;
    }
    if (target == ipc::CandidateHoverTarget::Candidate &&
        index >= displayedCandidates_.candidates.size()) {
        return;
    }
    uint32_t serial = ++nextHoverSerial_;
    if (serial == 0)
        serial = ++nextHoverSerial_;
    pendingHover_ = CandidateHoverOperation{
        textEditSinkContext_,
        generation_,
        remoteContextId_,
        displayedCandidates_.candidateGeneration,
        target,
        index,
        serial,
    };
    if (!hoverUpdatePosted_) {
        hoverUpdatePosted_ =
            PostMessageW(messageWindow_, kCandidateHoverMessage, 0, 0) != FALSE;
    }
}

void Tsf::processCandidateHover() {
    hoverUpdatePosted_ = false;
    if (!pendingHover_)
        return;
    const auto operation = *pendingHover_;
    pendingHover_.reset();
    if (operation.context != textEditSinkContext_ ||
        operation.generation != generation_ ||
        operation.remoteContext != remoteContextId_ || !foreground_ ||
        operation.candidateGeneration !=
            displayedCandidates_.candidateGeneration ||
        displayedCandidates_.activeRenderMode !=
            win32::ipc::CandidateRenderMode::WebView ||
        renderBudget_.sessionFallback() || !pipe_.connected()) {
        return;
    }
    pipe_.hoverCandidate(operation.remoteContext, operation.candidateGeneration,
                         operation.target, operation.index,
                         operation.hoverSerial);
}

void Tsf::updateCandidates(TfEditCookie cookie, ITfContext *context,
                           const PipeClient::KeyReply &snapshot) {
    const auto reply = snapshot;
    if (reply.candidates.empty()) {
        hideCandidates();
        return;
    }
    displayedCandidates_ = reply;
    displayedCandidates_.commit.clear();
    trackCandidateVisual(reply);
    if (!publishCandidates(context, reply)) {
        stopRenderFallbackTimer();
        renderBudget_.cancelPending();
        renderVisualPresented_ = false;
        hasCandidateAnchor_ = false;
        candidates_.hide();
        layeredCandidates_.hide();
        return;
    }
    if (candidateElement_)
        candidateElement_->setVisible(false);
    CComPtr<ITfContextView> view;
    HWND window = nullptr;
    DWORD ownerProcess = 0;
    const auto viewResult = context->GetActiveView(&view);
    const auto windowResult =
        SUCCEEDED(viewResult) && view ? view->GetWnd(&window) : E_FAIL;
    diagnosticResult(L"GetActiveView", viewResult);
    diagnosticResult(L"GetWnd", windowResult);
    if (FAILED(viewResult) || !view || FAILED(windowResult) || !window ||
        !IsWindowVisible(window) || IsIconic(window) ||
        !GetWindowThreadProcessId(window, &ownerProcess) ||
        ownerProcess != GetCurrentProcessId()) {
        if (win32::diagnostic::tsfLogger().enabled())
            win32::diagnostic::tsfLogger().event(
                win32::diagnostic::Level::Debug, "candidate_hidden",
                {{"reason", "owner_unavailable"},
                 {"window_present", window ? "true" : "false"},
                 {"visible",
                  window && IsWindowVisible(window) ? "true" : "false"},
                 {"minimized", window && IsIconic(window) ? "true" : "false"},
                 {"owner_matches",
                  ownerProcess == GetCurrentProcessId() ? "true" : "false"}});
        stopRenderFallbackTimer();
        renderBudget_.cancelPending();
        renderVisualPresented_ = false;
        hasCandidateAnchor_ = false;
        candidates_.hide();
        layeredCandidates_.hide();
        return;
    }
    if (view != candidateView_ || window != candidateOwner_) {
        renderVisualPresented_ = false;
        candidates_.hide();
        layeredCandidates_.hide();
        candidateView_ = view;
        candidateOwner_ = window;
    }
    CComPtr<ITfRange> range;
    if (composition_) {
        composition_->GetRange(&range);
    }
    TF_SELECTION selection{};
    ULONG fetched = 0;
    CComPtr<ITfRange> caret;
    if (SUCCEEDED(context->GetSelection(cookie, TF_DEFAULT_SELECTION, 1,
                                        &selection, &fetched)) &&
        fetched) {
        caret.Attach(selection.range);
    }
    if (!range) {
        range = caret;
    }
    if (!range) {
        win32::diagnostic::tsfLogger().event(win32::diagnostic::Level::Debug,
                                             "candidate_hidden",
                                             {{"reason", "no_range"}});
        stopRenderFallbackTimer();
        renderBudget_.cancelPending();
        renderVisualPresented_ = false;
        hasCandidateAnchor_ = false;
        candidates_.hide();
        layeredCandidates_.hide();
        return;
    }
    RECT anchor{};
    BOOL clipped = FALSE;
    ScopedDpiAwareness scope(window ? GetWindowDpiAwarenessContext(window)
                                    : GetThreadDpiAwarenessContext());
    if (!scope.valid()) {
        stopRenderFallbackTimer();
        renderBudget_.cancelPending();
        renderVisualPresented_ = false;
        hasCandidateAnchor_ = false;
        candidates_.hide();
        layeredCandidates_.hide();
        return;
    }
    auto result = view->GetTextExt(cookie, range, &anchor, &clipped);
    diagnosticResult(L"GetTextExt", result);
    bool fallback = false;
    // A clipped or empty composition can still have a usable caret.
    if ((result == TS_E_NOLAYOUT ||
         (SUCCEEDED(result) && (clipped || anchor.bottom <= anchor.top ||
                                anchor.right < anchor.left))) &&
        caret && SUCCEEDED(caret->Collapse(cookie, TF_ANCHOR_END))) {
        result = view->GetTextExt(cookie, caret, &anchor, &clipped);
        fallback = true;
    }
    if (win32::diagnostic::tsfLogger().enabled())
        win32::diagnostic::tsfLogger().event(
            win32::diagnostic::Level::Debug, "candidate_extent",
            {{"hr", static_cast<uint32_t>(result)},
             {"clipped", clipped ? "true" : "false"},
             {"caret_fallback", fallback ? "true" : "false"},
             {"left", anchor.left},
             {"top", anchor.top},
             {"right", anchor.right},
             {"bottom", anchor.bottom}});
    if (result == TS_E_NOLAYOUT) {
        win32::diagnostic::tsfLogger().event(win32::diagnostic::Level::Debug,
                                             "candidate_layout_pending",
                                             {{"reason", "no_layout"}});
        if (!candidateLayoutPending_) {
            candidateLayoutDeadline_ = GetTickCount64() + 250;
            if (messageWindow_ && !candidateRefreshPosted_) {
                candidateRefreshPosted_ =
                    PostMessageW(messageWindow_, kRefreshCandidateMessage, 0,
                                 0) != FALSE;
            }
        }
        candidateLayoutPending_ = true;
        if (GetTickCount64() < candidateLayoutDeadline_) {
            if (reply.activeRenderMode !=
                    win32::ipc::CandidateRenderMode::WebView ||
                !layeredCandidates_.visible()) {
                layeredCandidates_.hide();
                candidates_.update(reply);
            }
        } else {
            stopRenderFallbackTimer();
            renderBudget_.cancelPending();
            renderVisualPresented_ = false;
            candidates_.hide();
            layeredCandidates_.hide();
        }
        if (candidateElement_)
            candidateElement_->setVisible(anyCandidateWindowVisible());
        return;
    }
    // Some game hosts provide only an insertion point, even for the caret.
    // Preserve its coordinates when it lies inside the document display. The
    // all-zero rectangle is TSF's sentinel for text that is not visible.
    bool pointVisible = false;
    if (SUCCEEDED(result) && !clipped && anchor.left == anchor.right &&
        anchor.top == anchor.bottom && (anchor.left || anchor.top)) {
        RECT screen{};
        const auto screenResult = view->GetScreenExt(&screen);
        diagnosticResult(L"GetScreenExt", screenResult);
        pointVisible = SUCCEEDED(screenResult) && anchor.left >= screen.left &&
                       anchor.left < screen.right && anchor.top >= screen.top &&
                       anchor.top < screen.bottom;
        win32::diagnostic::tsfLogger().event(
            win32::diagnostic::Level::Debug, "candidate_point_anchor",
            {{"hr", static_cast<uint32_t>(screenResult)},
             {"visible", pointVisible ? "true" : "false"},
             {"left", screen.left},
             {"top", screen.top},
             {"right", screen.right},
             {"bottom", screen.bottom}});
    }
    bool clippedCaretVisible = false;
    if (SUCCEEDED(result) && clipped && fallback &&
        anchor.bottom > anchor.top && anchor.right >= anchor.left) {
        // Some hosts flag even a visible collapsed caret as clipped. Validate
        // its geometry against the document display before hiding the popup.
        RECT screen{};
        const auto screenResult = view->GetScreenExt(&screen);
        diagnosticResult(L"GetScreenExt", screenResult);
        const bool horizontalOverlap =
            anchor.left == anchor.right
                ? anchor.left >= screen.left && anchor.left < screen.right
                : anchor.left < screen.right && anchor.right > screen.left;
        clippedCaretVisible =
            SUCCEEDED(screenResult) && screen.right > screen.left &&
            screen.bottom > screen.top && horizontalOverlap &&
            anchor.top < screen.bottom && anchor.bottom > screen.top;
        win32::diagnostic::tsfLogger().event(
            win32::diagnostic::Level::Debug, "candidate_clipped_caret",
            {{"hr", static_cast<uint32_t>(screenResult)},
             {"visible", clippedCaretVisible ? "true" : "false"},
             {"left", screen.left},
             {"top", screen.top},
             {"right", screen.right},
             {"bottom", screen.bottom}});
    }
    if (FAILED(result) || (clipped && !clippedCaretVisible) ||
        (anchor.bottom <= anchor.top && !pointVisible) ||
        anchor.right < anchor.left) {
        win32::diagnostic::tsfLogger().event(
            win32::diagnostic::Level::Debug, "candidate_hidden",
            {{"reason", FAILED(result) ? "extent_failed"
                        : clipped      ? "clipped"
                                       : "empty_rectangle"}});
        stopRenderFallbackTimer();
        renderBudget_.cancelPending();
        renderVisualPresented_ = false;
        hasCandidateAnchor_ = false;
        candidates_.hide();
        layeredCandidates_.hide();
        return;
    }
    candidateLayoutPending_ = false;
    candidateLayoutDeadline_ = 0;
    presentCandidatesForAnchor(reply, window, anchor);
}

bool Tsf::requestNextEdit(bool synchronous) {
    if (editRequested_ || edits_.empty()) {
        return true;
    }
    const auto operation = edits_.front();
    CComPtr<ITfEditSession> session;
    session.Attach(new (std::nothrow) SnapshotEditSession(
        this, operation.context, operation.reply, operation.generation));
    if (!session) {
        finishEdit(operation.generation, E_OUTOFMEMORY);
        return false;
    }
    editRequested_ = true;
    HRESULT result = E_FAIL;
    auto request = operation.context->RequestEditSession(
        clientId_, session,
        (synchronous ? TF_ES_SYNC : TF_ES_ASYNC) | TF_ES_READWRITE, &result);
    if (win32::diagnostic::tsfLogger().enabled())
        win32::diagnostic::tsfLogger().event(
            win32::diagnostic::Level::Debug, "edit_request",
            {{"synchronous", synchronous ? "true" : "false"},
             {"queue_length", edits_.size()},
             {"request_hr", static_cast<uint32_t>(request)},
             {"session_hr", static_cast<uint32_t>(result)}});
    if (synchronous && (FAILED(request) || result == TF_E_SYNCHRONOUS ||
                        result == TF_E_LOCKED)) {
        result = E_FAIL;
        request = operation.context->RequestEditSession(
            clientId_, session, TF_ES_ASYNC | TF_ES_READWRITE, &result);
    }
    if (FAILED(request) || FAILED(result)) {
        if (editRequested_ && operation.generation == generation_) {
            finishEdit(operation.generation,
                       FAILED(request) ? request : result);
        }
        return false;
    }
    return true;
}

void Tsf::finishEdit(uint64_t generation, HRESULT result) {
    if (generation != generation_) {
        return;
    }
    editRequested_ = false;
    if (!edits_.empty()) {
        edits_.pop_front();
    }
    if (FAILED(result)) {
        ++generation_;
        candidateActions_.clear();
        candidatePositionRequested_ = false;
        edits_.clear();
        cancelComposition();
        displayedPreedit_.clear();
        displayedCursor_ = 0;
        PipeClient::KeyReply empty;
        if (remoteContextId_) {
            pipe_.reset(remoteContextId_, empty);
        }
        state_ = std::move(empty);
        hideCandidates();
        OutputDebugStringW(
            L"Fcitx5: document edit failed; input state reset\n");
    } else if (!edits_.empty() && messageWindow_) {
        PostMessageW(messageWindow_, WM_APP + 1, 0, 0);
    }
}

HRESULT Tsf::applySnapshot(TfEditCookie cookie, ITfContext *context,
                           const PipeClient::KeyReply &snapshot,
                           uint64_t generation) {
    if (generation != generation_ || context != textEditSinkContext_) {
        win32::diagnostic::tsfLogger().event(win32::diagnostic::Level::Debug,
                                             "edit_stale");
        return S_OK;
    }
    if (!scopeAllowsInputAtEdit(context, cookie))
        return E_ACCESSDENIED;
    auto reply = snapshot;
    // Preserve commits while preventing old schemes from recreating preedit.
    if (reply.settingsRevision < state_.settingsRevision) {
        reply.preedit.clear();
        reply.preeditCursor = 0;
        reply.candidates.clear();
    }
    std::wstring commit, preedit;
    ULONG cursor = 0;
    if (!utf8ToWide(reply.commit, commit) ||
        !preeditToWide(reply.preedit, reply.preeditCursor, preedit, cursor)) {
        return E_INVALIDARG;
    }
    CComPtr<ITfRange> range;
    if (!commit.empty()) {
        hideCandidates();
        if (composition_) {
            CComPtr<ITfComposition> composition = composition_;
            if (FAILED(composition->GetRange(&range)) || !range ||
                FAILED(range->SetText(cookie, 0, commit.c_str(),
                                      static_cast<LONG>(commit.size())))) {
                return E_FAIL;
            }
            CComPtr<ITfProperty> attribute;
            if (SUCCEEDED(
                    context->GetProperty(GUID_PROP_ATTRIBUTE, &attribute)) &&
                attribute) {
                attribute->Clear(cookie, range);
            }
            composition_.Release();
            if (FAILED(composition->EndComposition(cookie))) {
                return E_FAIL;
            }
        } else {
            CComPtr<ITfInsertAtSelection> insertion;
            if (FAILED(context->QueryInterface(IID_PPV_ARGS(&insertion))) ||
                FAILED(insertion->InsertTextAtSelection(
                    cookie, 0, commit.c_str(), static_cast<LONG>(commit.size()),
                    &range)) ||
                !range) {
                return E_FAIL;
            }
        }
        if (FAILED(range->Collapse(cookie, TF_ANCHOR_END))) {
            return E_FAIL;
        }
        TF_SELECTION selection{range, {TF_AE_END, FALSE}};
        if (FAILED(context->SetSelection(cookie, 1, &selection))) {
            return E_FAIL;
        }
        displayedPreedit_.clear();
        displayedCursor_ = 0;
    }
    bool textChanged = displayedPreedit_ != reply.preedit;
    bool selectionChanged =
        textChanged || displayedCursor_ != reply.preeditCursor;
    if (preedit.empty() && composition_) {
        hideCandidates();
        CComPtr<ITfComposition> composition = composition_;
        range.Release();
        if (FAILED(composition->GetRange(&range)) || !range ||
            FAILED(range->SetText(cookie, 0, L"", 0))) {
            return E_FAIL;
        }
        composition_.Release();
        if (FAILED(composition->EndComposition(cookie))) {
            return E_FAIL;
        }
    } else if (!preedit.empty()) {
        if (!composition_) {
            textChanged = selectionChanged = true;
            CComPtr<ITfInsertAtSelection> insertion;
            CComPtr<ITfContextComposition> compositions;
            range.Release();
            if (FAILED(context->QueryInterface(IID_PPV_ARGS(&insertion))) ||
                FAILED(insertion->InsertTextAtSelection(
                    cookie, TF_IAS_QUERYONLY, nullptr, 0, &range)) ||
                !range ||
                FAILED(context->QueryInterface(IID_PPV_ARGS(&compositions))) ||
                FAILED(compositions->StartComposition(cookie, range, this,
                                                      &composition_)) ||
                !composition_) {
                return E_FAIL;
            }
        }
        range.Release();
        if (FAILED(composition_->GetRange(&range)) || !range) {
            return E_FAIL;
        }
        if (textChanged) {
            if (FAILED(range->SetText(cookie, 0, preedit.c_str(),
                                      static_cast<LONG>(preedit.size())))) {
                return E_FAIL;
            }
            if (attributeAtom_ != TF_INVALID_GUIDATOM) {
                CComPtr<ITfProperty> attribute;
                if (SUCCEEDED(context->GetProperty(GUID_PROP_ATTRIBUTE,
                                                   &attribute)) &&
                    attribute) {
                    CComVariant value(static_cast<LONG>(attributeAtom_));
                    attribute->SetValue(cookie, range, &value);
                }
            }
        }
        if (selectionChanged) {
            // Cursor movement must not replace text or reset its display
            // attributes.
            CComPtr<ITfRange> caret;
            LONG moved = 0;
            if (FAILED(range->Clone(&caret)) ||
                FAILED(caret->Collapse(cookie, TF_ANCHOR_START)) ||
                FAILED(caret->ShiftStart(cookie, static_cast<LONG>(cursor),
                                         &moved, nullptr)) ||
                moved != static_cast<LONG>(cursor) ||
                FAILED(caret->Collapse(cookie, TF_ANCHOR_START))) {
                return E_FAIL;
            }
            TF_SELECTION selection{caret, {TF_AE_END, FALSE}};
            if (FAILED(context->SetSelection(cookie, 1, &selection))) {
                return E_FAIL;
            }
        }
    }
    displayedPreedit_ = reply.preedit;
    displayedCursor_ = reply.preeditCursor;
    updateCandidates(cookie, context, reply);
    return S_OK;
}

} // namespace fcitx
