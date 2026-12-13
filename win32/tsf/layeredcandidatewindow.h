#pragma once

#include "../ipc/protocol.h"
#include "../ipc/renderframe.h"
#include <cstdint>
#include <functional>
#include <windows.h>

namespace fcitx {

class LayeredCandidateWindow {
  public:
    struct Callbacks {
        std::function<void(uint32_t index)> onSelectCandidate;
        std::function<void(bool next)> onPage;
        std::function<void(win32::ipc::CandidateHoverTarget target,
                           uint32_t index)>
            onHover;
    };

    LayeredCandidateWindow() = default;
    LayeredCandidateWindow(const LayeredCandidateWindow &) = delete;
    LayeredCandidateWindow &operator=(const LayeredCandidateWindow &) = delete;
    ~LayeredCandidateWindow();

    void setCallbacks(Callbacks callbacks) {
        callbacks_ = std::move(callbacks);
    }

    static bool resolvePhysicalAnchor(HWND owner, RECT &anchor);
    static UINT monitorDpiForAnchor(HWND owner, RECT logicalAnchor);
    static UINT monitorDpiForWindow(HWND owner);

    bool show(const win32::ipc::RenderedFrameMetadata &meta,
              const uint8_t *bgraPixels, HWND owner, RECT logicalAnchor);
    bool updateAnchor(HWND owner, RECT logicalAnchor);
    void hide();
    bool visible() const { return window_ && IsWindowVisible(window_); }

    uint64_t presentedRevision() const { return presentedRevision_; }
    uint64_t presentedSkinRevision() const { return presentedSkinRevision_; }

  private:
    friend struct LayeredCandidateWindowTestAccess;

    struct HitResult {
        win32::ipc::CandidateHoverTarget target =
            win32::ipc::CandidateHoverTarget::None;
        uint32_t index = 0;
        bool operator==(const HitResult &) const = default;
    };

    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam,
                                       LPARAM lParam);
    bool ensureWindow(HWND owner, const RECT &physicalAnchor);
    bool ensureDibCapacity(uint32_t widthPx, uint32_t heightPx);
    void releaseDib();
    POINT computeWindowOrigin(const RECT &physicalAnchor,
                              const win32::ipc::RenderedFrameMetadata &meta,
                              bool &ok) const;
    HitResult hitTest(int xPx, int yPx) const;
    bool pointInInteractivePanel(int xPx, int yPx) const;
    void updateHover(HitResult hit);
    void handleMouseMove(int xPx, int yPx);
    void handleMouseLeave();
    void handleLeftButtonDown(int xPx, int yPx);
    void handleLeftButtonUp(int xPx, int yPx);
    void handleMouseWheel(int delta);

    HWND window_ = nullptr;
    HINSTANCE module_ = nullptr;
    Callbacks callbacks_;
    HDC memDc_ = nullptr;
    HBITMAP dib_ = nullptr;
    HGDIOBJ oldBitmap_ = nullptr;
    uint8_t *dibBits_ = nullptr;
    uint32_t dibCapWidth_ = 0;
    uint32_t dibCapHeight_ = 0;

    RECT anchor_{};
    win32::ipc::RenderedFrameMetadata lastMeta_{};
    bool hasFrame_ = false;
    uint64_t presentedRevision_ = 0;
    uint64_t presentedSkinRevision_ = 0;
    HitResult hovered_{};
    HitResult pressed_{};
    bool trackingMouse_ = false;
    int wheelDelta_ = 0;
};

} // namespace fcitx
