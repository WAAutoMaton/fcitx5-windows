#include "layeredcandidatewindow.h"
#include "diagnostics.h"
#include "dpiawareness.h"
#include <algorithm>
#include <cstring>
#include <windowsx.h>

namespace fcitx {
namespace {

constexpr wchar_t kLayeredWindowClass[] = L"Fcitx5WindowsLayeredCandidatesV1";

bool workArea(const RECT &anchor, RECT &work) {
    MONITORINFO monitor{sizeof(MONITORINFO)};
    if (!GetMonitorInfoW(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST),
                         &monitor)) {
        return false;
    }
    work = monitor.rcWork;
    return work.right > work.left && work.bottom > work.top;
}

bool convertAnchorWithRoot(HWND owner, DPI_AWARENESS_CONTEXT ownerContext,
                           RECT &anchor) {
    const auto root = GetAncestor(owner, GA_ROOT);
    if (!root || root == owner ||
        !AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(root),
                                      ownerContext) ||
        MonitorFromWindow(root, MONITOR_DEFAULTTONEAREST) !=
            MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST)) {
        return false;
    }
    POINT start{anchor.left, anchor.top};
    POINT end{anchor.right, anchor.bottom};
    if (!LogicalToPhysicalPointForPerMonitorDPI(root, &start) ||
        !LogicalToPhysicalPointForPerMonitorDPI(root, &end)) {
        return false;
    }
    anchor = {start.x, start.y, end.x, end.y};
    return true;
}

UINT queryMonitorDpi(HMONITOR monitor, HWND fallbackOwner) {
    using GetDpiForMonitorFn = HRESULT(WINAPI *)(HMONITOR, int, UINT *, UINT *);
    static const auto fn = []() -> GetDpiForMonitorFn {
        HMODULE shcore = LoadLibraryExW(L"Shcore.dll", nullptr,
                                        LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!shcore)
            return nullptr;
        return reinterpret_cast<GetDpiForMonitorFn>(
            GetProcAddress(shcore, "GetDpiForMonitor"));
    }();
    if (fn && monitor) {
        UINT dpiX = 96;
        UINT dpiY = 96;
        // MDT_EFFECTIVE_DPI == 0
        if (SUCCEEDED(fn(monitor, 0, &dpiX, &dpiY)) && dpiX >= 48 &&
            dpiX <= 384) {
            return dpiX;
        }
    }
    if (fallbackOwner) {
        const UINT ownerDpi = GetDpiForWindow(fallbackOwner);
        if (ownerDpi >= 48 && ownerDpi <= 384)
            return ownerDpi;
    }
    return 96;
}

} // namespace

LayeredCandidateWindow::~LayeredCandidateWindow() {
    releaseDib();
    if (window_) {
        DestroyWindow(window_);
        window_ = nullptr;
    }
    if (module_) {
        UnregisterClassW(kLayeredWindowClass, module_);
        module_ = nullptr;
    }
}

bool LayeredCandidateWindow::resolvePhysicalAnchor(HWND owner, RECT &anchor) {
    const auto ownerContext =
        owner ? GetWindowDpiAwarenessContext(owner) : nullptr;
    const auto ownerAwareness =
        owner ? GetAwarenessFromDpiAwarenessContext(ownerContext)
              : DPI_AWARENESS_INVALID;
    if (owner && ownerAwareness != DPI_AWARENESS_PER_MONITOR_AWARE) {
        POINT start{anchor.left, anchor.top};
        POINT end{anchor.right, anchor.bottom};
        const auto startConverted =
            LogicalToPhysicalPointForPerMonitorDPI(owner, &start);
        if (startConverted &&
            LogicalToPhysicalPointForPerMonitorDPI(owner, &end)) {
            anchor = {start.x, start.y, end.x, end.y};
        } else if (!startConverted ||
                   !convertAnchorWithRoot(owner, ownerContext, anchor)) {
            return false;
        }
    }
    return true;
}

UINT LayeredCandidateWindow::monitorDpiForAnchor(HWND owner,
                                                 RECT logicalAnchor) {
    RECT physical = logicalAnchor;
    resolvePhysicalAnchor(owner, physical);
    ScopedDpiAwareness scope(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HMONITOR mon = MonitorFromRect(&physical, MONITOR_DEFAULTTONEAREST);
    return queryMonitorDpi(mon, owner);
}

UINT LayeredCandidateWindow::monitorDpiForWindow(HWND owner) {
    ScopedDpiAwareness scope(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HMONITOR mon =
        owner ? MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST)
              : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    return queryMonitorDpi(mon, owner);
}

void LayeredCandidateWindow::releaseDib() {
    if (memDc_) {
        if (oldBitmap_) {
            SelectObject(memDc_, oldBitmap_);
            oldBitmap_ = nullptr;
        }
        DeleteDC(memDc_);
        memDc_ = nullptr;
    }
    if (dib_) {
        DeleteObject(dib_);
        dib_ = nullptr;
    }
    dibBits_ = nullptr;
    dibCapWidth_ = 0;
    dibCapHeight_ = 0;
}

bool LayeredCandidateWindow::ensureDibCapacity(uint32_t widthPx,
                                               uint32_t heightPx) {
    if (widthPx == 0 || heightPx == 0 ||
        widthPx > win32::ipc::kRenderMaxWidth ||
        heightPx > win32::ipc::kRenderMaxHeight) {
        return false;
    }
    if (memDc_ && dib_ && dibBits_ && dibCapWidth_ >= widthPx &&
        dibCapHeight_ >= heightPx) {
        return true;
    }
    releaseDib();

    const uint32_t capW = std::min(win32::ipc::kRenderMaxWidth,
                                   ((widthPx + 63U) / 64U) * 64U);
    const uint32_t capH = std::min(win32::ipc::kRenderMaxHeight,
                                   ((heightPx + 63U) / 64U) * 64U);

    HDC screenDc = GetDC(nullptr);
    memDc_ = CreateCompatibleDC(screenDc);
    if (screenDc)
        ReleaseDC(nullptr, screenDc);
    if (!memDc_)
        return false;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(capW);
    // Negative height = top-down DIB matching shared-memory row order.
    bmi.bmiHeader.biHeight = -static_cast<LONG>(capH);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = nullptr;
    dib_ = CreateDIBSection(memDc_, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib_ || !bits) {
        releaseDib();
        return false;
    }
    oldBitmap_ = SelectObject(memDc_, dib_);
    dibBits_ = static_cast<uint8_t *>(bits);
    dibCapWidth_ = capW;
    dibCapHeight_ = capH;
    return true;
}

bool LayeredCandidateWindow::ensureWindow(HWND owner,
                                          const RECT &physicalAnchor) {
    HINSTANCE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&windowProc), &module);
    if (!window_) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = windowProc;
        wc.hInstance = module;
        wc.lpszClassName = kLayeredWindowClass;
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        if (!RegisterClassW(&wc) &&
            GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return false;
        }
        module_ = module;
        window_ = CreateWindowExW(
            WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
            kLayeredWindowClass, L"Fcitx5WebCandidates", WS_POPUP,
            physicalAnchor.left, physicalAnchor.top, 1, 1, owner, nullptr,
            module, this);
        if (!window_)
            return false;
    }
    SetWindowLongPtrW(window_, GWLP_HWNDPARENT,
                      reinterpret_cast<LONG_PTR>(owner));
    return true;
}

POINT LayeredCandidateWindow::computeWindowOrigin(
    const RECT &physicalAnchor, const win32::ipc::RenderedFrameMetadata &meta,
    bool &ok) const {
    ok = false;
    RECT work{};
    if (!workArea(physicalAnchor, work)) {
        return {0, 0};
    }
    const LONG w = static_cast<LONG>(meta.widthPx);
    const LONG h = static_cast<LONG>(meta.heightPx);
    const LONG inL = std::min<LONG>(w - 1, meta.contentInsetLeftPx);
    const LONG inT = std::min<LONG>(h - 1, meta.contentInsetTopPx);
    const LONG inR = std::min<LONG>(w - inL - 1, meta.contentInsetRightPx);
    const LONG inB = std::min<LONG>(h - inT - 1, meta.contentInsetBottomPx);

    const LONG panelW = std::max<LONG>(1, w - inL - inR);
    const LONG panelH = std::max<LONG>(1, h - inT - inB);

    const LONG maxPanelLeft = std::max(work.left, work.right - panelW);
    const LONG panelLeft =
        std::clamp(physicalAnchor.left, work.left, maxPanelLeft);

    LONG panelTop = physicalAnchor.bottom;
    if (panelTop + panelH > work.bottom) {
        panelTop = physicalAnchor.top - panelH;
    }
    const LONG maxPanelTop = std::max(work.top, work.bottom - panelH);
    panelTop = std::clamp(panelTop, work.top, maxPanelTop);

    ok = true;
    return {panelLeft - inL, panelTop - inT};
}

bool LayeredCandidateWindow::show(
    const win32::ipc::RenderedFrameMetadata &meta, const uint8_t *bgraPixels,
    HWND owner, RECT logicalAnchor) {
    if (!bgraPixels || meta.widthPx == 0 || meta.heightPx == 0 ||
        meta.strideBytes < meta.widthPx * 4U ||
        (owner && (!IsWindowVisible(owner) || IsIconic(owner)))) {
        hide();
        return false;
    }
    RECT physical = logicalAnchor;
    if (!resolvePhysicalAnchor(owner, physical)) {
        hide();
        return false;
    }

    ScopedDpiAwareness scope(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!scope.valid() || !ensureWindow(owner, physical) ||
        !ensureDibCapacity(meta.widthPx, meta.heightPx)) {
        hide();
        return false;
    }

    bool originOk = false;
    const POINT ptDst = computeWindowOrigin(physical, meta, originOk);
    if (!originOk) {
        hide();
        return false;
    }

    const size_t dstPitch = static_cast<size_t>(dibCapWidth_) * 4U;
    const size_t rowBytes = static_cast<size_t>(meta.widthPx) * 4U;
    for (uint32_t y = 0; y < meta.heightPx; ++y) {
        std::memcpy(dibBits_ + static_cast<size_t>(y) * dstPitch,
                    bgraPixels + static_cast<size_t>(y) * meta.strideBytes,
                    rowBytes);
    }

    SIZE sizeWnd{static_cast<LONG>(meta.widthPx),
                 static_cast<LONG>(meta.heightPx)};
    POINT ptSrc{0, 0};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};

    HDC screenDc = GetDC(nullptr);
    POINT dst = ptDst;
    const BOOL updated = UpdateLayeredWindow(
        window_, screenDc, &dst, &sizeWnd, memDc_, &ptSrc, 0, &blend, ULW_ALPHA);
    if (screenDc)
        ReleaseDC(nullptr, screenDc);

    if (!updated) {
        hide();
        return false;
    }

    SetWindowPos(window_, HWND_TOPMOST, dst.x, dst.y, sizeWnd.cx, sizeWnd.cy,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);

    const bool sameCandidateSet =
        hasFrame_ &&
        lastMeta_.candidateGeneration == meta.candidateGeneration &&
        lastMeta_.skinRevision == meta.skinRevision;
    anchor_ = physical;
    lastMeta_ = meta;
    hasFrame_ = true;
    presentedRevision_ = meta.revision;
    presentedSkinRevision_ = meta.skinRevision;
    if (!sameCandidateSet) {
        hovered_ = {};
        pressed_ = {};
    }
    return true;
}

bool LayeredCandidateWindow::updateAnchor(HWND owner, RECT logicalAnchor) {
    if (!visible() || !hasFrame_)
        return false;
    if (owner && (!IsWindowVisible(owner) || IsIconic(owner))) {
        hide();
        return false;
    }
    RECT physical = logicalAnchor;
    if (!resolvePhysicalAnchor(owner, physical)) {
        hide();
        return false;
    }
    ScopedDpiAwareness scope(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!scope.valid()) {
        hide();
        return false;
    }
    bool originOk = false;
    const POINT ptDst = computeWindowOrigin(physical, lastMeta_, originOk);
    if (!originOk) {
        hide();
        return false;
    }
    anchor_ = physical;
    return SetWindowPos(window_, HWND_TOPMOST, ptDst.x, ptDst.y, 0, 0,
                        SWP_NOACTIVATE | SWP_NOSIZE | SWP_SHOWWINDOW) != FALSE;
}

void LayeredCandidateWindow::hide() {
    if (window_) {
        ShowWindow(window_, SW_HIDE);
    }
    hasFrame_ = false;
    hovered_ = {};
    pressed_ = {};
    trackingMouse_ = false;
    wheelDelta_ = 0;
}

LayeredCandidateWindow::HitResult LayeredCandidateWindow::hitTest(int xPx,
                                                                  int yPx) const {
    if (!hasFrame_ || xPx < 0 || yPx < 0 ||
        static_cast<uint32_t>(xPx) >= lastMeta_.widthPx ||
        static_cast<uint32_t>(yPx) >= lastMeta_.heightPx) {
        return {};
    }
    if ((lastMeta_.hitFlags & win32::ipc::kRenderHitPrevEnabled) != 0 &&
        lastMeta_.prevPageRect.contains(xPx, yPx)) {
        return {win32::ipc::CandidateHoverTarget::PrevPage, 0};
    }
    if ((lastMeta_.hitFlags & win32::ipc::kRenderHitNextEnabled) != 0 &&
        lastMeta_.nextPageRect.contains(xPx, yPx)) {
        return {win32::ipc::CandidateHoverTarget::NextPage, 0};
    }
    const uint32_t count =
        std::min<uint32_t>(lastMeta_.candidateRectCount,
                           win32::ipc::kMaxRenderHitCandidates);
    for (uint32_t i = 0; i < count; ++i) {
        if (lastMeta_.candidateRects[i].contains(xPx, yPx)) {
            return {win32::ipc::CandidateHoverTarget::Candidate, i};
        }
    }
    return {};
}

bool LayeredCandidateWindow::pointInInteractivePanel(int xPx, int yPx) const {
    if (!hasFrame_ || xPx < 0 || yPx < 0 ||
        static_cast<uint32_t>(xPx) >= lastMeta_.widthPx ||
        static_cast<uint32_t>(yPx) >= lastMeta_.heightPx) {
        return false;
    }
    if (hitTest(xPx, yPx).target != win32::ipc::CandidateHoverTarget::None)
        return true;
    const int32_t panelLeft = std::max<int32_t>(0, lastMeta_.contentInsetLeftPx);
    const int32_t panelTop = std::max<int32_t>(0, lastMeta_.contentInsetTopPx);
    const int32_t panelRight =
        std::max<int32_t>(panelLeft,
                          static_cast<int32_t>(lastMeta_.widthPx) -
                              std::max<int32_t>(0, lastMeta_.contentInsetRightPx));
    const int32_t panelBottom =
        std::max<int32_t>(panelTop,
                          static_cast<int32_t>(lastMeta_.heightPx) -
                              std::max<int32_t>(0, lastMeta_.contentInsetBottomPx));
    if (xPx < panelLeft || xPx >= panelRight || yPx < panelTop ||
        yPx >= panelBottom) {
        return false;
    }
    if (dibBits_ && static_cast<uint32_t>(xPx) < dibCapWidth_ &&
        static_cast<uint32_t>(yPx) < dibCapHeight_) {
        const size_t offset =
            (static_cast<size_t>(yPx) * dibCapWidth_ + static_cast<size_t>(xPx)) *
            4U;
        if (dibBits_[offset + 3] < 16)
            return false;
    }
    return true;
}

void LayeredCandidateWindow::updateHover(HitResult hit) {
    if (hit == hovered_)
        return;
    hovered_ = hit;
    if ((lastMeta_.hitFlags & win32::ipc::kRenderHitHoverSupported) != 0 &&
        callbacks_.onHover) {
        callbacks_.onHover(hit.target, hit.index);
    }
}

void LayeredCandidateWindow::handleMouseMove(int xPx, int yPx) {
    if (!trackingMouse_ && window_) {
        TRACKMOUSEEVENT tme{sizeof(TRACKMOUSEEVENT), TME_LEAVE, window_, 0};
        if (TrackMouseEvent(&tme))
            trackingMouse_ = true;
    }
    updateHover(hitTest(xPx, yPx));
}

void LayeredCandidateWindow::handleMouseLeave() {
    trackingMouse_ = false;
    pressed_ = {};
    updateHover({});
}

void LayeredCandidateWindow::handleLeftButtonDown(int xPx, int yPx) {
    const HitResult hit = hitTest(xPx, yPx);
    pressed_ = hit;
    updateHover(hit);
}

void LayeredCandidateWindow::handleLeftButtonUp(int xPx, int yPx) {
    const HitResult pressed = pressed_;
    pressed_ = {};
    if (pressed.target == win32::ipc::CandidateHoverTarget::None)
        return;
    const HitResult hit = hitTest(xPx, yPx);
    if (hit != pressed)
        return;
    switch (hit.target) {
    case win32::ipc::CandidateHoverTarget::Candidate:
        if (callbacks_.onSelectCandidate)
            callbacks_.onSelectCandidate(hit.index);
        break;
    case win32::ipc::CandidateHoverTarget::PrevPage:
        if (callbacks_.onPage)
            callbacks_.onPage(false);
        break;
    case win32::ipc::CandidateHoverTarget::NextPage:
        if (callbacks_.onPage)
            callbacks_.onPage(true);
        break;
    case win32::ipc::CandidateHoverTarget::None:
        break;
    }
}

void LayeredCandidateWindow::handleMouseWheel(int delta) {
    if (!delta || !callbacks_.onPage)
        return;
    if ((wheelDelta_ > 0 && delta < 0) || (wheelDelta_ < 0 && delta > 0)) {
        wheelDelta_ = 0;
    }
    wheelDelta_ += delta;
    if (wheelDelta_ >= WHEEL_DELTA) {
        wheelDelta_ = 0;
        callbacks_.onPage(false);
    } else if (wheelDelta_ <= -WHEEL_DELTA) {
        wheelDelta_ = 0;
        callbacks_.onPage(true);
    }
}

LRESULT CALLBACK LayeredCandidateWindow::windowProc(HWND window, UINT message,
                                                    WPARAM wParam,
                                                    LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto *creation = reinterpret_cast<CREATESTRUCTW *>(lParam);
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
    }
    auto *self = reinterpret_cast<LayeredCandidateWindow *>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_MOUSEACTIVATE) {
        return MA_NOACTIVATE;
    }
    if (message == WM_NCHITTEST) {
        if (!self || !self->hasFrame_)
            return HTTRANSPARENT;
        POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (!ScreenToClient(window, &pt))
            return HTTRANSPARENT;
        return self->pointInInteractivePanel(pt.x, pt.y) ? HTCLIENT
                                                         : HTTRANSPARENT;
    }
    if (self) {
        switch (message) {
        case WM_MOUSEMOVE:
            self->handleMouseMove(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;
        case WM_MOUSELEAVE:
            self->handleMouseLeave();
            return 0;
        case WM_LBUTTONDOWN:
            self->handleLeftButtonDown(GET_X_LPARAM(lParam),
                                       GET_Y_LPARAM(lParam));
            return 0;
        case WM_LBUTTONUP:
            self->handleLeftButtonUp(GET_X_LPARAM(lParam),
                                     GET_Y_LPARAM(lParam));
            return 0;
        case WM_MOUSEWHEEL:
            self->handleMouseWheel(GET_WHEEL_DELTA_WPARAM(wParam));
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                POINT pt{};
                bool interactive = false;
                if (GetCursorPos(&pt) && ScreenToClient(window, &pt)) {
                    interactive = self->hitTest(pt.x, pt.y).target !=
                                  win32::ipc::CandidateHoverTarget::None;
                }
                SetCursor(LoadCursorW(
                    nullptr, MAKEINTRESOURCEW(interactive ? 32649 : 32512)));
                return TRUE;
            }
            break;
        case WM_NCDESTROY:
            self->window_ = nullptr;
            self->hasFrame_ = false;
            self->hovered_ = {};
            self->pressed_ = {};
            self->trackingMouse_ = false;
            self->wheelDelta_ = 0;
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            break;
        }
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

} // namespace fcitx
