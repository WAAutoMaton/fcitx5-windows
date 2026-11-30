#pragma once

#include "pipeclient.h"
#include <atlbase.h>
#include <d2d1.h>
#include <dwrite.h>
#include <string>
#include <vector>

namespace fcitx {

class CandidateWindow {
  public:
    enum class ThemeMode { Light, Dark, HighContrast };
    struct Palette {
        COLORREF background = 0;
        COLORREF border = 0;
        COLORREF highlight = 0;
        COLORREF text = 0;
        COLORREF label = 0;
        COLORREF comment = 0;
        COLORREF highlightText = 0;
        COLORREF highlightLabel = 0;
        COLORREF highlightComment = 0;
    };

    CandidateWindow() = default;
    CandidateWindow(const CandidateWindow &) = delete;
    CandidateWindow &operator=(const CandidateWindow &) = delete;
    ~CandidateWindow();
    static ThemeMode detectSystemTheme();
    static Palette paletteForTheme(ThemeMode mode);
    // anchor is in the owner's logical screen coordinates (TSF GetTextExt).
    void show(const PipeClient::KeyReply &reply, HWND owner, RECT anchor);
    // Keep the current screen anchor while the owner's text layout catches up.
    bool update(const PipeClient::KeyReply &reply);
    void hide();
    bool visible() const { return window_ && IsWindowVisible(window_); }

  private:
    friend struct CandidateWindowTestAccess;
    using ThemeDetector = ThemeMode (*)();
    struct Text {
        std::wstring value;
        CComPtr<IDWriteTextLayout> layout;
        float width = 0;
        float height = 0;
        float overhangTop = 0;
    };
    struct Row {
        Text label;
        Text text;
        Text comment;
    };
    struct Placement {
        D2D1_RECT_F bounds;
        float textLeft;
        float commentLeft;
    };
    struct LayoutMetrics {
        float itemPaddingX;
        float labelGap;
        float commentGap;
    };
    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam,
                                       LPARAM lParam);
    static bool isThemeSettingChange(WPARAM wParam, LPARAM lParam);
    void refreshTheme();
    bool initialize();
    bool createText(Text &text, IDWriteTextFormat *format);
    bool updateRows(const PipeClient::KeyReply &reply);
    bool fitText(Row &row, Placement &placement, float labelWidth,
                 float bodyWidth, float commentWidth,
                 const LayoutMetrics &metrics, bool horizontal);
    bool layout();
    void position();
    HRESULT createTarget(HDC dc);
    void discardTarget();
    HRESULT draw(ID2D1RenderTarget *target, ID2D1SolidColorBrush *brush);
    void finishPaint(HRESULT result);
    void paint();
    HWND window_ = nullptr;
    HINSTANCE module_ = nullptr;
    std::vector<Row> rows_;
    std::vector<Placement> placements_;
    win32::ipc::CandidateLayout candidateLayout_ =
        win32::ipc::CandidateLayout::Vertical;
    uint32_t selected_ = UINT32_MAX;
    RECT anchor_{};
    UINT dpi_ = 96;
    float width_ = 180;
    float height_ = 0;
    float layoutWidthLimit_ = 0;
    bool positioning_ = false;
    bool layoutDirty_ = true;
    bool useDcTarget_ = false;
    unsigned paintFailures_ = 0;
    ThemeDetector themeDetector_ = nullptr;
    ThemeMode themeMode_ = ThemeMode::Light;
    Palette palette_{};
    bool themeDirty_ = true;
    CComPtr<ID2D1Factory> drawingFactory_;
    CComPtr<IDWriteFactory> textFactory_;
    CComPtr<IDWriteTextFormat> textFormat_;
    CComPtr<IDWriteTextFormat> secondaryFormat_;
    CComPtr<IDWriteInlineObject> ellipsis_;
    CComPtr<ID2D1HwndRenderTarget> target_;
    CComPtr<ID2D1DCRenderTarget> dcTarget_;
    CComPtr<ID2D1SolidColorBrush> brush_;
};

} // namespace fcitx
