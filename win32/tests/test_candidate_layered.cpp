#include "../tsf/tsf.h"
#include "textstore.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
LONG dllReferences = 0;
}

void DllAddRef() { ++dllReferences; }
void DllRelease() { --dllReferences; }

namespace fcitx {

struct LayeredCandidateWindowTestAccess {
    static HWND window(const LayeredCandidateWindow &view) {
        return view.window_;
    }
    static const uint8_t *dibBits(const LayeredCandidateWindow &view) {
        return view.dibBits_;
    }
    static uint32_t dibStride(const LayeredCandidateWindow &view) {
        return view.dibCapWidth_ * 4U;
    }
};

struct TsfCandidateTestAccess {
    static void initialize(Tsf &tsf, TfClientId client,
                           ITfDocumentMgr *document, uint64_t remoteContextId) {
        tsf.clientId_ = client;
        assert(tsf.initMessageWindow());
        KillTimer(tsf.messageWindow_, 1);
        assert(tsf.initTextEditSink(document));
        tsf.remoteContextId_ = remoteContextId;
    }
    static bool attachChannel(Tsf &tsf, HANDLE section, HANDLE event,
                              uint32_t dpi) {
        return tsf.attachRenderChannelHandles(section, event, dpi);
    }
    static bool submit(Tsf &tsf, PipeClient::KeyReply reply) {
        return tsf.submitSnapshot(std::move(reply), true);
    }
    static CandidateWindow &candidates(Tsf &tsf) { return tsf.candidates_; }
    static LayeredCandidateWindow &layered(Tsf &tsf) {
        return tsf.layeredCandidates_;
    }
    static size_t budgetSamples(const Tsf &tsf) {
        return tsf.renderBudget_.sampleCount();
    }
    static bool budgetFallback(const Tsf &tsf) {
        return tsf.renderBudget_.sessionFallback();
    }
    static void detach(Tsf &tsf) {
        tsf.detachRenderChannel();
        tsf.initTextEditSink(nullptr);
    }
};

} // namespace fcitx

namespace {

using Access = fcitx::TsfCandidateTestAccess;
using LayeredAccess = fcitx::LayeredCandidateWindowTestAccess;
using Reply = fcitx::PipeClient::KeyReply;
namespace ipc = fcitx::win32::ipc;

void pump(DWORD durationMs = 20) {
    const auto deadline = GetTickCount64() + durationMs;
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 5, QS_ALLINPUT);
    } while (GetTickCount64() < deadline);
}

std::vector<uint8_t> makePremultipliedFrame(uint32_t w, uint32_t h, uint8_t b,
                                            uint8_t g, uint8_t r, uint8_t a) {
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4U, 0);
    for (size_t i = 0; i < px.size(); i += 4) {
        px[i + 0] = static_cast<uint8_t>((static_cast<unsigned>(b) * a) / 255U);
        px[i + 1] = static_cast<uint8_t>((static_cast<unsigned>(g) * a) / 255U);
        px[i + 2] = static_cast<uint8_t>((static_cast<unsigned>(r) * a) / 255U);
        px[i + 3] = a;
    }
    return px;
}

void testRenderFallbackBudget() {
    fcitx::RenderFallbackBudget budget;
    static_assert(fcitx::RenderFallbackBudget::kWindowFrames == 4);
    static_assert(fcitx::RenderFallbackBudget::kTargetFrameMs == 45);
    static_assert(fcitx::RenderFallbackBudget::kWindowBudgetMs == 180);

    // Single slow frame (95 ms > 45 ms, <= 180 ms) must not trigger fallback.
    assert(!budget.sessionFallback());
    assert(budget.beginPending(1000) == 180);
    assert(!budget.onTimeout(1095));
    const auto c1 = budget.completeFrame(1095);
    assert(c1.elapsedMs == 95 && c1.windowSumMs == 95 && c1.windowCount == 1);
    assert(!c1.exceededBudget && !budget.sessionFallback());

    // Subsequent fast frames keep the 4-frame sum within 180 ms.
    assert(budget.beginPending(1200) == 85);
    assert(!budget.completeFrame(1215).exceededBudget); // [95, 15] = 110
    assert(budget.beginPending(1300) == 70);
    assert(!budget.completeFrame(1315).exceededBudget); // [95, 15, 15] = 125
    assert(budget.beginPending(1400) == 55);
    const auto c4 = budget.completeFrame(1415); // [95, 15, 15, 15] = 140
    assert(c4.windowSumMs == 140 && c4.windowCount == 4 && !c4.exceededBudget);

    // Sliding window evicts the initial 95 ms spike on the 5th frame.
    // Prior 3 frames are [15, 15, 15] = 45 ms -> remaining budget = 135 ms.
    assert(budget.beginPending(1500) == 135);
    const auto c5 = budget.completeFrame(1515); // [15, 15, 15, 15] = 60
    assert(c5.windowSumMs == 60 && c5.windowCount == 4 && !c5.exceededBudget);

    // Sustained slow frames trigger fallback once projected sum hits 180 ms.
    budget.resetSession();
    assert(budget.beginPending(2000) == 180);
    assert(!budget.completeFrame(2070).exceededBudget); // 70 ms
    assert(budget.beginPending(2100) == 110);
    assert(!budget.completeFrame(2165).exceededBudget); // 70 + 65 = 135 ms
    assert(budget.beginPending(2200) == 45);
    // Early OS timer wakeup before remaining budget expires must not fall back.
    assert(!budget.onTimeout(2240));
    assert(!budget.sessionFallback());
    assert(budget.remainingBudgetMs(2240) == 5);
    // At 2245 ms, projected sum = 135 + 45 = 180 ms -> fallback activates.
    assert(budget.onTimeout(2245));
    assert(budget.sessionFallback());
    assert(budget.beginPending(2300) == 0);

    // Single stalled first frame hits the full 180 ms budget.
    budget.resetSession();
    assert(budget.beginPending(3000) == 180);
    assert(!budget.onTimeout(3120));
    assert(budget.onTimeout(3180));
    assert(budget.sessionFallback());

    // Late completion past the budget also latches session fallback.
    budget.resetSession();
    assert(budget.beginPending(4000) == 180);
    const auto late = budget.completeFrame(4210);
    assert(late.elapsedMs == 210 && late.exceededBudget);
    assert(budget.sessionFallback());

    // Hiding the candidate window resets the session back to WebView mode.
    budget.resetSession();
    assert(!budget.sessionFallback() && budget.sampleCount() == 0 &&
           budget.windowSumMs() == 0);
    assert(budget.beginPending(5000) == 180);
}

void testStandaloneLayeredWindow() {
    fcitx::LayeredCandidateWindow window;
    ipc::RenderedFrameMetadata meta;
    meta.contextId = 1;
    meta.revision = 10;
    meta.candidateGeneration = 2;
    meta.skinRevision = 3;
    meta.dpi = 96;
    meta.widthPx = 220;
    meta.heightPx = 80;
    meta.strideBytes = 220 * 4U;
    meta.contentInsetLeftPx = 12;
    meta.contentInsetTopPx = 10;
    meta.contentInsetRightPx = 12;
    meta.contentInsetBottomPx = 16;
    meta.hitFlags = ipc::kRenderHitPrevEnabled | ipc::kRenderHitNextEnabled |
                    ipc::kRenderHitHoverSupported;
    meta.candidateRectCount = 2;
    meta.candidateRects[0] = {16, 14, 96, 54};
    meta.candidateRects[1] = {98, 14, 164, 54};
    meta.prevPageRect = {168, 14, 186, 54};
    meta.nextPageRect = {188, 14, 206, 54};

    std::vector<uint32_t> clickedCandidates;
    std::vector<bool> pageActions;
    std::vector<std::pair<ipc::CandidateHoverTarget, uint32_t>> hoverEvents;
    window.setCallbacks({
        [&](uint32_t idx) { clickedCandidates.push_back(idx); },
        [&](bool next) { pageActions.push_back(next); },
        [&](ipc::CandidateHoverTarget target, uint32_t idx) {
            hoverEvents.emplace_back(target, idx);
        },
    });

    auto pixels = makePremultipliedFrame(220, 80, 40, 120, 200, 220);
    // Mark an outer shadow patch (excluding (0, 0) verified below) as transparent.
    for (uint32_t y = 2; y < 10; ++y) {
        for (uint32_t x = 2; x < 12; ++x) {
            const size_t idx = (static_cast<size_t>(y) * 220U + x) * 4U;
            pixels[idx + 0] = pixels[idx + 1] = pixels[idx + 2] = 0;
            pixels[idx + 3] = 0;
        }
    }
    RECT anchor{200, 180, 220, 200};
    assert(window.show(meta, pixels.data(), nullptr, anchor));
    assert(window.visible());
    assert(window.presentedRevision() == 10);
    assert(window.presentedSkinRevision() == 3);

    const HWND hwnd = LayeredAccess::window(window);
    assert(hwnd != nullptr);
    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    assert((exStyle & WS_EX_LAYERED) != 0);
    assert((exStyle & WS_EX_NOACTIVATE) != 0);
    assert((exStyle & WS_EX_TOOLWINDOW) != 0);
    assert(SendMessageW(hwnd, WM_MOUSEACTIVATE, 0, 0) == MA_NOACTIVATE);
    assert(SendMessageW(hwnd, WM_NCHITTEST, 0, 0) == HTTRANSPARENT);

    RECT winRect{};
    assert(GetWindowRect(hwnd, &winRect));
    assert(winRect.right - winRect.left == 220);
    assert(winRect.bottom - winRect.top == 80);
    // Content panel top-left aligns with (anchor.left, anchor.bottom), so outer
    // shadow window starts at (200 - 12, 200 - 10) = (188, 190).
    assert(winRect.left == 188);
    assert(winRect.top == 190);

    // Outer transparent shadow corner passes through; interactive panel returns HTCLIENT.
    assert(SendMessageW(hwnd, WM_NCHITTEST, 0,
                        MAKELPARAM(winRect.left + 4, winRect.top + 4)) ==
           HTTRANSPARENT);
    assert(SendMessageW(hwnd, WM_NCHITTEST, 0,
                        MAKELPARAM(winRect.left + 40, winRect.top + 30)) ==
           HTCLIENT);

    // Hover events fire when moving across candidate, paging button, and leaving.
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(40, 30));
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(45, 32)); // same target -> dedup
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(195, 30));
    SendMessageW(hwnd, WM_MOUSELEAVE, 0, 0);
    assert(hoverEvents.size() == 3);
    assert(hoverEvents[0].first == ipc::CandidateHoverTarget::Candidate &&
           hoverEvents[0].second == 0);
    assert(hoverEvents[1].first == ipc::CandidateHoverTarget::NextPage);
    assert(hoverEvents[2].first == ipc::CandidateHoverTarget::None);

    // Click candidate 1, prev button, next button, and drag-out cancellation.
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 30));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(120, 30));
    assert(clickedCandidates.empty());
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(120, 30));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(120, 30));
    assert(clickedCandidates.size() == 1 && clickedCandidates.back() == 1);

    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(176, 30));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(176, 30));
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(196, 30));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(196, 30));
    assert(pageActions.size() == 2 && pageActions[0] == false &&
           pageActions[1] == true);

    // Mouse wheel triggers paging.
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), 0);
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
    assert(pageActions.size() == 4 && pageActions[2] == true &&
           pageActions[3] == false);

    // Skin without hover support and disabled prev button suppresses hover & prev click.
    hoverEvents.clear();
    pageActions.clear();
    meta.hitFlags = ipc::kRenderHitNextEnabled;
    meta.candidateGeneration = 3;
    assert(window.show(meta, pixels.data(), nullptr, anchor));
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(40, 30));
    assert(hoverEvents.empty());
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(176, 30));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(176, 30));
    assert(pageActions.empty());

    const uint8_t *bits = LayeredAccess::dibBits(window);
    assert(bits != nullptr);
    assert(bits[3] == 220);

    // Anchor move without re-uploading pixels.
    RECT moved{260, 180, 280, 200};
    assert(window.updateAnchor(nullptr, moved));
    assert(GetWindowRect(hwnd, &winRect));
    assert(winRect.left == 248);
    assert(winRect.top == 190);

    window.hide();
    assert(!window.visible());
}

void testTsfAsyncWakeupAndFallback() {
    CComPtr<ITfThreadMgrEx> manager;
    assert(SUCCEEDED(manager.CoCreateInstance(CLSID_TF_ThreadMgr)));
    TfClientId client = TF_CLIENTID_NULL;
    assert(SUCCEEDED(manager->ActivateEx(&client, TF_TMAE_NOACTIVATETIP)));

    CComPtr<fcitx::test::TextStore> store;
    store.Attach(new fcitx::test::TextStore);
    ShowWindow(store->window(), SW_SHOWNOACTIVATE);

    CComPtr<ITfDocumentMgr> document;
    CComPtr<ITfContext> context;
    TfEditCookie cookie{};
    assert(SUCCEEDED(manager->CreateDocumentMgr(&document)));
    assert(SUCCEEDED(document->CreateContext(
        client, 0, static_cast<ITextStoreACP *>(store.p), &context, &cookie)));
    assert(SUCCEEDED(document->Push(context)));

    constexpr uint64_t kRemoteContextId = 77;
    CComPtr<fcitx::Tsf> tsf;
    tsf.Attach(new fcitx::Tsf);
    Access::initialize(*tsf, client, document, kRemoteContextId);

    const uint32_t targetDpi = fcitx::LayeredCandidateWindow::monitorDpiForAnchor(
        store->window(), {100, 100, 120, 120});

    HANDLE writerSection = CreateFileMappingW(
        INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
        ipc::kRenderPoolTotalBytes, nullptr);
    HANDLE writerEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    assert(writerSection && writerEvent);
    void *initView = MapViewOfFile(writerSection, FILE_MAP_WRITE, 0, 0,
                                   ipc::kRenderPoolTotalBytes);
    assert(initView != nullptr);
    ipc::initializeFramePoolMemory(initView, ipc::kRenderPoolTotalBytes);
    UnmapViewOfFile(initView);

    ipc::FramePoolWriter writer;
    assert(writer.attach(writerSection, writerEvent, true));

    HANDLE readerSection = nullptr;
    HANDLE readerEvent = nullptr;
    assert(DuplicateHandle(GetCurrentProcess(), writerSection,
                           GetCurrentProcess(), &readerSection, FILE_MAP_READ,
                           FALSE, 0));
    assert(DuplicateHandle(GetCurrentProcess(), writerEvent,
                           GetCurrentProcess(), &readerEvent, SYNCHRONIZE,
                           FALSE, 0));
    assert(Access::attachChannel(*tsf, readerSection, readerEvent, targetDpi));

    auto &dwWindow = Access::candidates(*tsf);
    auto &webWindow = Access::layered(*tsf);

    // Case 1: Frame already published before snapshot arrives -> immediate show.
    const auto px1 = makePremultipliedFrame(240, 64, 30, 60, 90, 240);
    ipc::RenderedFrameMetadata m1{};
    m1.contextId = kRemoteContextId;
    m1.revision = 1;
    m1.candidateGeneration = 1;
    m1.skinRevision = 5;
    m1.dpi = targetDpi;
    m1.widthPx = 240;
    m1.heightPx = 64;
    m1.strideBytes = 240 * 4U;
    m1.contentInsetLeftPx = 8;
    m1.contentInsetTopPx = 8;
    assert(writer.publish(m1, px1.data(), m1.strideBytes));

    Reply r1;
    r1.revision = 1;
    r1.candidateGeneration = 1;
    r1.preedit = "ni";
    r1.preeditCursor = 2;
    r1.candidates = {{"你", "1", ""}, {"泥", "2", ""}};
    r1.selected = 0;
    r1.activeRenderMode = ipc::CandidateRenderMode::WebView;
    r1.skinRevision = 5;
    assert(Access::submit(*tsf, r1));
    assert(webWindow.visible() && !dwWindow.visible());
    assert(webWindow.presentedRevision() == 1);

    // Case 2: Next keystroke arrives BEFORE renderer finishes -> async wakeup
    // presents revision 2 without falling back to DirectWrite!
    Reply r2 = r1;
    r2.revision = 2;
    r2.candidateGeneration = 2;
    r2.preedit = "nih";
    r2.preeditCursor = 3;
    r2.candidates = {{"你好", "1", ""}};
    assert(Access::submit(*tsf, r2));
    assert(webWindow.visible() && !dwWindow.visible());

    ipc::RenderedFrameMetadata m2 = m1;
    m2.revision = 2;
    m2.candidateGeneration = 2;
    assert(writer.publish(m2, px1.data(), m2.strideBytes));
    pump(25);
    assert(webWindow.visible() && !dwWindow.visible());
    assert(webWindow.presentedRevision() == 2);

    // Case 3: Visually identical snapshots (e.g. KeyUp / PollState bumping only
    // revision) must not reject the frame published for the original revision.
    Reply r3 = r2;
    r3.revision = 3;
    r3.candidateGeneration = 3;
    r3.preedit = "niha";
    r3.preeditCursor = 4;
    r3.candidates = {{"你哈", "1", ""}};
    assert(Access::submit(*tsf, r3));
    Reply r4SameVisual = r3;
    r4SameVisual.revision = 4;
    assert(Access::submit(*tsf, r4SameVisual));

    ipc::RenderedFrameMetadata m3 = m1;
    m3.revision = 3;
    m3.candidateGeneration = 3;
    assert(writer.publish(m3, px1.data(), m3.strideBytes));
    pump(25);
    assert(webWindow.visible() && !dwWindow.visible());
    assert(webWindow.presentedRevision() == 3);

    // Another visually identical PollState keeps the presented WebView frame.
    Reply r5SameVisual = r4SameVisual;
    r5SameVisual.revision = 5;
    assert(Access::submit(*tsf, r5SameVisual));
    assert(webWindow.visible() && !dwWindow.visible());
    assert(webWindow.presentedRevision() == 3);

    // Case 4: Single frame slower than 45 ms (e.g. 70 ms) does NOT fall back
    // prematurely; when it arrives within the 4*45=180 ms window budget it
    // renders directly in WebView without flashing DirectWrite.
    Reply r6 = r5SameVisual;
    r6.revision = 6;
    r6.candidateGeneration = 4;
    r6.preedit = "nihao";
    r6.preeditCursor = 5;
    r6.candidates = {{"你好呀", "1", ""}};
    assert(Access::submit(*tsf, r6));
    pump(70);
    assert(webWindow.visible() && !dwWindow.visible());

    ipc::RenderedFrameMetadata m6 = m1;
    m6.revision = 6;
    m6.candidateGeneration = 4;
    assert(writer.publish(m6, px1.data(), m6.strideBytes));
    pump(25);
    assert(webWindow.visible() && !dwWindow.visible());
    assert(webWindow.presentedRevision() == 6);

    // Case 5: Exhausting the k*n=180 ms window budget falls back to DirectWrite
    // and latches for the remainder of the popup session (ignoring late frames
    // to prevent flickering).
    Reply r7 = r6;
    r7.revision = 7;
    r7.candidateGeneration = 5;
    r7.preedit = "nihaoa";
    r7.preeditCursor = 6;
    r7.candidates = {{"你好啊", "1", ""}};
    assert(Access::submit(*tsf, r7));
    pump(220);
    assert(!webWindow.visible() && dwWindow.visible());

    ipc::RenderedFrameMetadata m7 = m1;
    m7.revision = 7;
    m7.candidateGeneration = 5;
    assert(writer.publish(m7, px1.data(), m7.strideBytes));
    pump(25);
    assert(!webWindow.visible() && dwWindow.visible());

    // Case 6: Hiding the candidate window (commit / clear) resets fallback
    // state so the next candidate popup starts in WebView mode again.
    Reply r8Clear;
    r8Clear.revision = 8;
    r8Clear.commit = "你好啊";
    r8Clear.activeRenderMode = ipc::CandidateRenderMode::WebView;
    r8Clear.skinRevision = 5;
    assert(Access::submit(*tsf, r8Clear));
    assert(!webWindow.visible() && !dwWindow.visible());

    ipc::RenderedFrameMetadata m9 = m1;
    m9.revision = 9;
    m9.candidateGeneration = 6;
    assert(writer.publish(m9, px1.data(), m9.strideBytes));

    Reply r9 = r1;
    r9.revision = 9;
    r9.candidateGeneration = 6;
    r9.preedit = "sh";
    r9.preeditCursor = 2;
    r9.candidates = {{"是", "1", ""}};
    assert(Access::submit(*tsf, r9));
    assert(webWindow.visible() && !dwWindow.visible());
    assert(webWindow.presentedRevision() == 9);

    // Case 7: TS_E_NOLAYOUT with interleaved visually identical PollState /
    // KeyUp replies must preserve expectedRenderRevision_ from the first
    // snapshot that introduced the visual change (no false budget_timeout).
    Reply r10Clear;
    r10Clear.revision = 10;
    r10Clear.commit = "是";
    r10Clear.activeRenderMode = ipc::CandidateRenderMode::WebView;
    r10Clear.skinRevision = 5;
    assert(Access::submit(*tsf, r10Clear));
    assert(!webWindow.visible() && !dwWindow.visible());

    store->geometryResult = TS_E_NOLAYOUT;
    Reply r11 = r9;
    r11.revision = 11;
    r11.candidateGeneration = 7;
    r11.preedit = "f";
    r11.preeditCursor = 1;
    r11.candidates = {{"发", "1", ""}, {"法", "2", ""}};
    assert(Access::submit(*tsf, r11));

    // Renderer finishes frame for revision 11 while layout is still pending,
    // and visually identical PollState / KeyUp bump revision to 12 and 13.
    ipc::RenderedFrameMetadata m11 = m1;
    m11.revision = 11;
    m11.candidateGeneration = 7;
    assert(writer.publish(m11, px1.data(), m11.strideBytes));

    Reply r12Poll = r11;
    r12Poll.revision = 12;
    assert(Access::submit(*tsf, r12Poll));
    Reply r13KeyUp = r11;
    r13KeyUp.revision = 13;
    assert(Access::submit(*tsf, r13KeyUp));

    // Layout completes -> must immediately present revision 11 without waiting
    // for a non-existent revision 13 frame or falling back to DirectWrite.
    store->geometryResult = S_OK;
    assert(SUCCEEDED(store->notifyLayout()));
    pump(220);
    assert(webWindow.visible() && !dwWindow.visible());
    assert(!Access::budgetFallback(*tsf));
    assert(webWindow.presentedRevision() == 11);
    assert(Access::budgetSamples(*tsf) == 1);

    // Case 8: While already visible, TS_E_NOLAYOUT + interleaved PollState +
    // early onRenderFrameReady before layout completes must present once, then
    // only reposition on layout completion without double-counting the frame or
    // arming a spurious fallback timer.
    store->geometryResult = TS_E_NOLAYOUT;
    Reply r14 = r11;
    r14.revision = 14;
    r14.candidateGeneration = 8;
    r14.preedit = "fa";
    r14.preeditCursor = 2;
    r14.candidates = {{"发", "1", ""}, {"发展", "2", ""}};
    assert(Access::submit(*tsf, r14));

    Reply r15Poll = r14;
    r15Poll.revision = 15;
    assert(Access::submit(*tsf, r15Poll));

    ipc::RenderedFrameMetadata m14 = m1;
    m14.revision = 14;
    m14.candidateGeneration = 8;
    assert(writer.publish(m14, px1.data(), m14.strideBytes));
    pump(30);
    assert(webWindow.visible() && !dwWindow.visible());
    assert(webWindow.presentedRevision() == 14);
    assert(Access::budgetSamples(*tsf) == 2);

    store->anchorX = 80;
    store->geometryResult = S_OK;
    assert(SUCCEEDED(store->notifyLayout()));
    pump(220);
    assert(webWindow.visible() && !dwWindow.visible());
    assert(!Access::budgetFallback(*tsf));
    assert(webWindow.presentedRevision() == 14);
    assert(Access::budgetSamples(*tsf) == 2);

    // Case 8b: Hover frame update (same revision/generation, incremented
    // hoverSerial) repaints layered window without consuming fallback budget.
    ipc::RenderedFrameMetadata m14Hover = m14;
    m14Hover.hoverSerial = 1;
    m14Hover.hitFlags = ipc::kRenderHitHoverSupported;
    m14Hover.hoverTargetKind =
        static_cast<uint8_t>(ipc::CandidateHoverTarget::Candidate);
    m14Hover.hoverTargetIndex = 1;
    const auto pxHover = makePremultipliedFrame(240, 80, 10, 200, 40, 255);
    assert(writer.publish(m14Hover, pxHover.data(), m14Hover.strideBytes));
    pump(30);
    assert(webWindow.visible() && !dwWindow.visible());
    assert(!Access::budgetFallback(*tsf));
    assert(Access::budgetSamples(*tsf) == 2);
    assert(LayeredAccess::dibBits(webWindow)[0] == 10 &&
           LayeredAccess::dibBits(webWindow)[1] == 200 &&
           LayeredAccess::dibBits(webWindow)[2] == 40);

    // Case 9: Switching render mode to DirectWrite immediately hides WebView.
    Reply r16 = r15Poll;
    r16.revision = 16;
    r16.activeRenderMode = ipc::CandidateRenderMode::DirectWrite;
    assert(Access::submit(*tsf, r16));
    assert(!webWindow.visible() && dwWindow.visible());

    Access::detach(*tsf);
    document->Pop(TF_POPF_ALL);
    manager->Deactivate();
}

} // namespace

int main() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    assert(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
    testRenderFallbackBudget();
    testStandaloneLayeredWindow();
    testTsfAsyncWakeupAndFallback();
    CoUninitialize();
    std::puts(
        "Layered candidate window and sliding-window fallback tests passed.");
    return 0;
}
