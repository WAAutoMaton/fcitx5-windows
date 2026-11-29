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

    const auto pixels = makePremultipliedFrame(220, 80, 40, 120, 200, 220);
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

    // Case 3: Renderer stalls > 40 ms -> automatic fallback to DirectWrite!
    Reply r3 = r2;
    r3.revision = 3;
    r3.candidateGeneration = 3;
    r3.preedit = "niha";
    r3.preeditCursor = 4;
    r3.candidates = {{"你哈", "1", ""}};
    assert(Access::submit(*tsf, r3));
    pump(75);
    assert(!webWindow.visible() && dwWindow.visible());

    // Case 4: Late WebView frame arrives -> seamlessly resumes WebView popup!
    ipc::RenderedFrameMetadata m3 = m1;
    m3.revision = 3;
    m3.candidateGeneration = 3;
    assert(writer.publish(m3, px1.data(), m3.strideBytes));
    pump(25);
    assert(webWindow.visible() && !dwWindow.visible());
    assert(webWindow.presentedRevision() == 3);

    // Case 5: Switching render mode to DirectWrite immediately hides WebView.
    Reply r4 = r3;
    r4.revision = 4;
    r4.activeRenderMode = ipc::CandidateRenderMode::DirectWrite;
    assert(Access::submit(*tsf, r4));
    assert(!webWindow.visible() && dwWindow.visible());

    Access::detach(*tsf);
    document->Pop(TF_POPF_ALL);
    manager->Deactivate();
}

} // namespace

int main() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    assert(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
    testStandaloneLayeredWindow();
    testTsfAsyncWakeupAndFallback();
    CoUninitialize();
    std::puts("Layered candidate window and 40ms auto-fallback tests passed.");
    return 0;
}
