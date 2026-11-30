#pragma once

#include "../ipc/renderframe.h"
#include <cstdint>
#include <windows.h>

namespace fcitx {

class LayeredCandidateWindow {
  public:
    LayeredCandidateWindow() = default;
    LayeredCandidateWindow(const LayeredCandidateWindow &) = delete;
    LayeredCandidateWindow &operator=(const LayeredCandidateWindow &) = delete;
    ~LayeredCandidateWindow();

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

    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam,
                                       LPARAM lParam);
    bool ensureWindow(HWND owner, const RECT &physicalAnchor);
    bool ensureDibCapacity(uint32_t widthPx, uint32_t heightPx);
    void releaseDib();
    POINT computeWindowOrigin(const RECT &physicalAnchor,
                              const win32::ipc::RenderedFrameMetadata &meta,
                              bool &ok) const;

    HWND window_ = nullptr;
    HINSTANCE module_ = nullptr;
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
};

} // namespace fcitx
