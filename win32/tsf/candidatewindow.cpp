#include "candidatewindow.h"
#include "diagnostics.h"
#include "dpiawareness.h"
#include "textutil.h"
#include <algorithm>
#include <cmath>
#include <windowsx.h>

namespace fcitx {
namespace {
constexpr wchar_t kWindowClass[] = L"Fcitx5WindowsCandidatesV3";
constexpr float kPadding = 8;
constexpr float kGap = 10;
constexpr float kHorizontalMargin = 4;
constexpr float kHorizontalItemPadding = 8;
constexpr float kHorizontalLabelGap = 4;
constexpr float kHorizontalCommentGap = 6;
constexpr float kVerticalMinWidth = 180;
constexpr float kVerticalMaxWidth = 640;
constexpr float kHorizontalMaxWidth = 1280;
constexpr float kBorder = 1;
constexpr UINT_PTR kPaintRetryTimer = 1;

void distributeHorizontalWidths(std::vector<float> &widths, float available) {
    if (widths.empty()) {
        return;
    }
    float total = 0;
    for (const float width : widths) {
        total += width;
    }
    if (total <= available) {
        return;
    }
    // Water-filling keeps shorter candidates intact and trims only the widest
    // items so the whole page stays on one horizontal row.
    std::vector<float> sorted = widths;
    std::sort(sorted.begin(), sorted.end());
    float remaining = available;
    float cap = sorted.back();
    for (size_t i = 0; i < sorted.size(); ++i) {
        const float share = remaining / static_cast<float>(sorted.size() - i);
        if (sorted[i] <= share) {
            remaining -= sorted[i];
        } else {
            cap = share;
            break;
        }
    }
    for (float &width : widths) {
        width = std::min(width, cap);
    }
}

D2D1_COLOR_F colorFromColorRef(COLORREF color) {
    return D2D1::ColorF(GetRValue(color) / 255.f, GetGValue(color) / 255.f,
                        GetBValue(color) / 255.f);
}

const char *themeModeName(CandidateWindow::ThemeMode mode) {
    switch (mode) {
    case CandidateWindow::ThemeMode::Light:
        return "light";
    case CandidateWindow::ThemeMode::Dark:
        return "dark";
    case CandidateWindow::ThemeMode::HighContrast:
        return "high_contrast";
    }
    return "light";
}

bool palettesEqual(const CandidateWindow::Palette &lhs,
                   const CandidateWindow::Palette &rhs) {
    return lhs.background == rhs.background && lhs.border == rhs.border &&
           lhs.highlight == rhs.highlight && lhs.text == rhs.text &&
           lhs.label == rhs.label && lhs.comment == rhs.comment &&
           lhs.highlightText == rhs.highlightText &&
           lhs.highlightLabel == rhs.highlightLabel &&
           lhs.highlightComment == rhs.highlightComment &&
           lhs.hover == rhs.hover && lhs.hoverText == rhs.hoverText &&
           lhs.hoverLabel == rhs.hoverLabel &&
           lhs.hoverComment == rhs.hoverComment;
}

bool isHighContrastEnabled() {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) !=
               FALSE &&
           (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

bool queryRegistryThemeDword(const wchar_t *valueName, DWORD &outValue) {
    DWORD size = sizeof(outValue);
    return RegGetValueW(
               HKEY_CURRENT_USER,
               L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\"
               L"Personalize",
               valueName, RRF_RT_REG_DWORD, nullptr, &outValue,
               &size) == ERROR_SUCCESS;
}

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
    // A text extent can start inside a child edit and end outside it.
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
} // namespace

CandidateWindow::~CandidateWindow() {
    if (window_) {
        DestroyWindow(window_);
    }
    if (module_) {
        UnregisterClassW(kWindowClass, module_);
    }
}

CandidateWindow::ThemeMode CandidateWindow::detectSystemTheme() {
    if (isHighContrastEnabled()) {
        return ThemeMode::HighContrast;
    }
    DWORD light = 1;
    if (queryRegistryThemeDword(L"AppsUseLightTheme", light)) {
        return light == 0 ? ThemeMode::Dark : ThemeMode::Light;
    }
    if (queryRegistryThemeDword(L"SystemUsesLightTheme", light)) {
        return light == 0 ? ThemeMode::Dark : ThemeMode::Light;
    }
    return ThemeMode::Light;
}

CandidateWindow::Palette CandidateWindow::paletteForTheme(ThemeMode mode) {
    switch (mode) {
    case ThemeMode::Dark:
        return {
            RGB(0x2C, 0x2C, 0x2C), // background
            RGB(0x45, 0x45, 0x45), // border
            RGB(0x00, 0x5F, 0xB8), // highlight
            RGB(0xF3, 0xF3, 0xF3), // text
            RGB(0xB5, 0xB5, 0xB5), // label
            RGB(0xA6, 0xA6, 0xA6), // comment
            RGB(0xFF, 0xFF, 0xFF), // highlightText
            RGB(0xFF, 0xFF, 0xFF), // highlightLabel
            RGB(0xE0, 0xEE, 0xFF), // highlightComment
            RGB(0x3D, 0x3D, 0x3D), // hover
            RGB(0xFF, 0xFF, 0xFF), // hoverText
            RGB(0xC8, 0xC8, 0xC8), // hoverLabel
            RGB(0xB8, 0xB8, 0xB8), // hoverComment
        };
    case ThemeMode::HighContrast:
        return {
            GetSysColor(COLOR_WINDOW),        GetSysColor(COLOR_3DSHADOW),
            GetSysColor(COLOR_HIGHLIGHT),     GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_WINDOWTEXT),    GetSysColor(COLOR_GRAYTEXT),
            GetSysColor(COLOR_HIGHLIGHTTEXT), GetSysColor(COLOR_HIGHLIGHTTEXT),
            GetSysColor(COLOR_HIGHLIGHTTEXT), GetSysColor(COLOR_HOTLIGHT),
            GetSysColor(COLOR_WINDOWTEXT),    GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_GRAYTEXT),
        };
    case ThemeMode::Light:
    default:
        return {
            RGB(0xF9, 0xF9, 0xF9), // background
            RGB(0xD1, 0xD1, 0xD1), // border
            RGB(0x00, 0x67, 0xC0), // highlight
            RGB(0x1B, 0x1B, 0x1B), // text
            RGB(0x5D, 0x5D, 0x5D), // label
            RGB(0x6E, 0x6E, 0x6E), // comment
            RGB(0xFF, 0xFF, 0xFF), // highlightText
            RGB(0xFF, 0xFF, 0xFF), // highlightLabel
            RGB(0xE0, 0xEE, 0xFF), // highlightComment
            RGB(0xE9, 0xE9, 0xE9), // hover
            RGB(0x1B, 0x1B, 0x1B), // hoverText
            RGB(0x5D, 0x5D, 0x5D), // hoverLabel
            RGB(0x6E, 0x6E, 0x6E), // hoverComment
        };
    }
}

bool CandidateWindow::isThemeSettingChange(WPARAM wParam, LPARAM lParam) {
    if (wParam == SPI_SETHIGHCONTRAST || lParam == 0) {
        return true;
    }
    const auto *section = reinterpret_cast<const wchar_t *>(lParam);
    return lstrcmpiW(section, L"ImmersiveColorSet") == 0 ||
           lstrcmpiW(section, L"HighContrast") == 0;
}

void CandidateWindow::refreshTheme() {
    const auto previousMode = themeMode_;
    const auto previousPalette = palette_;
    const auto mode = themeDetector_ ? themeDetector_() : detectSystemTheme();
    const auto palette = paletteForTheme(mode);
    const bool changed = themeDirty_ || mode != previousMode ||
                         !palettesEqual(palette, previousPalette);
    themeMode_ = mode;
    palette_ = palette;
    themeDirty_ = false;
    if (changed && win32::diagnostic::tsfLogger().enabled()) {
        win32::diagnostic::tsfLogger().event(win32::diagnostic::Level::Debug,
                                             "popup_theme_change",
                                             {{"mode", themeModeName(mode)}});
    }
}

void CandidateWindow::hide() {
    if (window_) {
        KillTimer(window_, kPaintRetryTimer);
        ShowWindow(window_, SW_HIDE);
        win32::diagnostic::tsfLogger().event(win32::diagnostic::Level::Debug,
                                             "popup_hide");
    }
    paintFailures_ = 0;
    hovered_ = UINT32_MAX;
    pressed_ = UINT32_MAX;
    trackingMouse_ = false;
    wheelDelta_ = 0;
}

bool CandidateWindow::initialize() {
    if (textFormat_) {
        return true;
    }
    if (!drawingFactory_) {
        const auto result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                              &drawingFactory_);
        diagnosticResult(L"D2D1CreateFactory", result);
        if (FAILED(result))
            return false;
    }
    if (!textFactory_) {
        const auto result = DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown **>(&textFactory_));
        diagnosticResult(L"DWriteCreateFactory", result);
        if (FAILED(result))
            return false;
    }
    CComPtr<IDWriteTextFormat> primary;
    CComPtr<IDWriteTextFormat> secondary;
    if (FAILED(textFactory_->CreateTextFormat(
            L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 16, L"zh-CN",
            &primary)) ||
        FAILED(textFactory_->CreateTextFormat(
            L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13, L"zh-CN",
            &secondary)) ||
        FAILED(primary->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP)) ||
        FAILED(secondary->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP))) {
        return false;
    }
    CComPtr<IDWriteInlineObject> ellipsis;
    if (FAILED(textFactory_->CreateEllipsisTrimmingSign(primary, &ellipsis))) {
        return false;
    }
    textFormat_ = std::move(primary);
    secondaryFormat_ = std::move(secondary);
    ellipsis_ = std::move(ellipsis);
    return true;
}

bool CandidateWindow::createText(Text &text, IDWriteTextFormat *format) {
    if (FAILED(textFactory_->CreateTextLayout(
            text.value.data(), static_cast<UINT32>(text.value.size()), format,
            100000, 1024, &text.layout))) {
        return false;
    }
    // VS15 requests text presentation; prefer monochrome symbol glyphs.
    for (UINT32 i = 1; i < text.value.size(); ++i) {
        if (text.value[i] != L'\ufe0e') {
            continue;
        }
        auto start = i - 1;
        if (start > 0 && text.value[start] >= 0xdc00 &&
            text.value[start] <= 0xdfff && text.value[start - 1] >= 0xd800 &&
            text.value[start - 1] <= 0xdbff) {
            --start;
        }
        if (FAILED(text.layout->SetFontFamilyName(L"Segoe UI Symbol",
                                                  {start, i - start + 1}))) {
            return false;
        }
    }
    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(text.layout->GetMetrics(&metrics)) ||
        FAILED(text.layout->SetMaxHeight(metrics.height))) {
        return false;
    }
    DWRITE_OVERHANG_METRICS overhang{};
    if (FAILED(text.layout->GetOverhangMetrics(&overhang))) {
        return false;
    }
    text.width = metrics.widthIncludingTrailingWhitespace +
                 std::max(0.f, overhang.left) + std::max(0.f, overhang.right);
    text.overhangTop = std::max(0.f, overhang.top);
    text.height =
        metrics.height + text.overhangTop + std::max(0.f, overhang.bottom);
    const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    return SUCCEEDED(text.layout->SetTrimming(&trimming, ellipsis_));
}

bool CandidateWindow::updateRows(const PipeClient::KeyReply &reply) {
    std::vector<Row> rows(reply.candidates.size());
    bool changed = rows.size() != rows_.size() ||
                   reply.candidateLayout != candidateLayout_;
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto &source = reply.candidates[i];
        auto &row = rows[i];
        if (!utf8ToWide(source.label, row.label.value) ||
            !utf8ToWide(source.text, row.text.value) ||
            !utf8ToWide(source.comment, row.comment.value)) {
            return false;
        }
        auto update = [&](Text &text, const Text *previous,
                          IDWriteTextFormat *format) {
            if (previous && previous->value == text.value) {
                text = *previous;
                return true;
            }
            changed = true;
            return createText(text, format);
        };
        const auto *previous = i < rows_.size() ? &rows_[i] : nullptr;
        if (!update(row.label, previous ? &previous->label : nullptr,
                    secondaryFormat_) ||
            !update(row.text, previous ? &previous->text : nullptr,
                    textFormat_) ||
            !update(row.comment, previous ? &previous->comment : nullptr,
                    secondaryFormat_)) {
            return false;
        }
    }
    rows_ = std::move(rows);
    candidateLayout_ = reply.candidateLayout;
    layoutDirty_ = layoutDirty_ || changed;
    if (changed) {
        hovered_ = UINT32_MAX;
        pressed_ = UINT32_MAX;
    } else if (hovered_ >= rows_.size()) {
        hovered_ = UINT32_MAX;
    }
    return true;
}

bool CandidateWindow::fitText(Row &row, Placement &placement, float labelWidth,
                              float bodyWidth, float commentWidth,
                              const LayoutMetrics &metrics, bool horizontal) {
    const auto &bounds = placement.bounds;
    const auto contentWidth =
        std::max(0.f, bounds.right - bounds.left - 2 * metrics.itemPaddingX);
    const auto labelGap = labelWidth > 0 ? metrics.labelGap : 0.f;
    labelWidth =
        std::min(labelWidth, std::max(0.f, contentWidth - labelGap - 1));
    placement.textLeft = bounds.left + metrics.itemPaddingX + labelWidth +
                         (labelWidth > 0 ? metrics.labelGap : 0);
    const auto remaining =
        std::max(1.f, bounds.right - metrics.itemPaddingX - placement.textLeft);
    if (commentWidth > 0 &&
        bodyWidth + metrics.commentGap + commentWidth > remaining + .01f) {
        const auto maxComment =
            horizontal ? std::max(remaining - bodyWidth - metrics.commentGap,
                                  remaining * .35f - metrics.commentGap)
                       : remaining * .35f - metrics.commentGap;
        commentWidth = std::min(commentWidth, std::max(0.f, maxComment));
    }
    bodyWidth = std::max(
        1.f,
        remaining - (commentWidth > 0 ? metrics.commentGap + commentWidth : 0));
    placement.commentLeft = placement.textLeft + bodyWidth + metrics.commentGap;
    return SUCCEEDED(
               row.label.layout->SetMaxWidth(std::max(1.f, labelWidth))) &&
           SUCCEEDED(row.text.layout->SetMaxWidth(bodyWidth)) &&
           SUCCEEDED(
               row.comment.layout->SetMaxWidth(std::max(1.f, commentWidth)));
}

bool CandidateWindow::layout() {
    RECT work{};
    if (!workArea(anchor_, work)) {
        return false;
    }
    const bool horizontal =
        candidateLayout_ == win32::ipc::CandidateLayout::Horizontal;
    const auto workWidth = (work.right - work.left) * 96.f / dpi_;
    const auto widthLimit = std::min(
        horizontal ? kHorizontalMaxWidth : kVerticalMaxWidth, workWidth);
    if (!layoutDirty_ && layoutWidthLimit_ == widthLimit) {
        return true;
    }
    layoutDirty_ = true;
    const LayoutMetrics metrics =
        horizontal ? LayoutMetrics{kHorizontalItemPadding, kHorizontalLabelGap,
                                   kHorizontalCommentGap}
                   : LayoutMetrics{kPadding, kGap, kGap};
    const auto preferredWidth = [&](float label, float body, float comment) {
        return 2 * metrics.itemPaddingX + label + body + comment +
               (label > 0 ? metrics.labelGap : 0) +
               (comment > 0 ? metrics.commentGap : 0);
    };
    float labelWidth = 0;
    float bodyWidth = 0;
    float commentWidth = 0;
    float rowHeight = 32;
    for (const auto &row : rows_) {
        labelWidth = std::max(labelWidth, row.label.width);
        bodyWidth = std::max(bodyWidth, row.text.width);
        commentWidth = std::max(commentWidth, row.comment.width);
        rowHeight = std::max(
            rowHeight,
            std::max({row.label.height, row.text.height, row.comment.height}) +
                12);
    }
    placements_.resize(rows_.size());
    if (horizontal) {
        const auto outerMargin =
            std::min(kHorizontalMargin, std::max(0.f, (widthLimit - 1.f) / 2));
        const auto available = std::max(1.f, widthLimit - 2 * outerMargin);
        std::vector<float> labelWidths(rows_.size());
        std::vector<float> commentWidths(rows_.size());
        std::vector<float> itemWidths(rows_.size());
        for (size_t index = 0; index < rows_.size(); ++index) {
            const auto &row = rows_[index];
            labelWidths[index] = std::min(row.label.width, 80.f);
            commentWidths[index] = std::min(row.comment.width, 240.f);
            itemWidths[index] = preferredWidth(
                labelWidths[index], row.text.width, commentWidths[index]);
        }
        distributeHorizontalWidths(itemWidths, available);
        float left = outerMargin;
        const float top = outerMargin;
        for (size_t index = 0; index < rows_.size(); ++index) {
            auto &row = rows_[index];
            auto &placement = placements_[index];
            const auto right = left + itemWidths[index];
            placement.bounds = D2D1::RectF(left, top, right, top + rowHeight);
            if (!fitText(row, placement, labelWidths[index], row.text.width,
                         commentWidths[index], metrics, true)) {
                return false;
            }
            left = right;
        }
        width_ = std::min(widthLimit, left + outerMargin);
        height_ = rows_.empty() ? 0.f : 2 * outerMargin + rowHeight;
    } else {
        labelWidth = std::min(labelWidth, 80.f);
        commentWidth = std::min(commentWidth, 240.f);
        width_ = std::min(
            widthLimit,
            std::max(std::min(widthLimit, kVerticalMinWidth),
                     preferredWidth(labelWidth, bodyWidth, commentWidth)));
        float top = kPadding;
        for (size_t index = 0; index < rows_.size(); ++index) {
            auto &row = rows_[index];
            auto &placement = placements_[index];
            placement.bounds = D2D1::RectF(0, top, width_, top + rowHeight);
            if (!fitText(row, placement, labelWidth, bodyWidth, commentWidth,
                         metrics, false)) {
                return false;
            }
            top += rowHeight;
        }
        height_ = top + kPadding;
    }
    layoutWidthLimit_ = widthLimit;
    layoutDirty_ = false;
    return true;
}

void CandidateWindow::position() {
    if (positioning_ || !window_) {
        return;
    }
    RECT work{};
    if (!workArea(anchor_, work)) {
        hide();
        return;
    }
    positioning_ = true;
    // Select the anchor's monitor before measuring, even for DPI-unaware
    // owners.
    if (MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST) !=
        MonitorFromRect(&anchor_, MONITOR_DEFAULTTONEAREST)) {
        SetWindowPos(window_, nullptr,
                     std::clamp(anchor_.left, work.left, work.right - 1),
                     std::clamp(anchor_.top, work.top, work.bottom - 1), 0, 0,
                     SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE);
    }
    dpi_ = GetDpiForWindow(window_);
    if (!dpi_ || !layout()) {
        positioning_ = false;
        hide();
        return;
    }
    const auto width =
        std::min(static_cast<LONG>(std::ceil(width_ * dpi_ / 96)),
                 work.right - work.left);
    const auto height =
        std::min(static_cast<LONG>(std::ceil(height_ * dpi_ / 96)),
                 work.bottom - work.top);
    const auto left = std::clamp(anchor_.left, work.left, work.right - width);
    auto top = anchor_.bottom;
    if (top + height > work.bottom) {
        top = anchor_.top - height;
    }
    top = std::clamp(top, work.top, work.bottom - height);
    const auto positioned =
        SetWindowPos(window_, HWND_TOPMOST, left, top, width, height,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
    const auto positionError = positioned ? ERROR_SUCCESS : GetLastError();
    if (win32::diagnostic::tsfLogger().enabled())
        win32::diagnostic::tsfLogger().event(win32::diagnostic::Level::Debug,
                                             "popup_position",
                                             {{"error", positionError},
                                              {"dpi", dpi_},
                                              {"left", left},
                                              {"top", top},
                                              {"width", width},
                                              {"height", height},
                                              {"work_left", work.left},
                                              {"work_top", work.top},
                                              {"work_right", work.right},
                                              {"work_bottom", work.bottom}});
    positioning_ = false;
    InvalidateRect(window_, nullptr, FALSE);
    UpdateWindow(window_);
}

void CandidateWindow::show(const PipeClient::KeyReply &reply, HWND owner,
                           RECT anchor) {
    if (reply.candidates.empty() || (owner && !IsWindowVisible(owner))) {
        hide();
        return;
    }
    const auto ownerContext =
        owner ? GetWindowDpiAwarenessContext(owner) : nullptr;
    const auto ownerAwareness =
        owner ? GetAwarenessFromDpiAwarenessContext(ownerContext)
              : DPI_AWARENESS_INVALID;
    // Per-monitor-aware owners already use physical screen coordinates. An
    // input-site HWND can have a zero-sized client area and reject conversion.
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
            if (win32::diagnostic::tsfLogger().enabled()) {
                RECT client{};
                GetClientRect(owner, &client);
                win32::diagnostic::tsfLogger().event(
                    win32::diagnostic::Level::Warning,
                    "popup_coordinate_conversion_failed",
                    {{"corner", startConverted ? "end" : "start"},
                     {"owner_awareness", static_cast<int>(ownerAwareness)},
                     {"owner_dpi", GetDpiForWindow(owner)},
                     {"owner_width", client.right - client.left},
                     {"owner_height", client.bottom - client.top},
                     {"left", anchor.left},
                     {"top", anchor.top},
                     {"right", anchor.right},
                     {"bottom", anchor.bottom}});
            }
            hide();
            return;
        }
    }
    ScopedDpiAwareness scope(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    win32::diagnostic::tsfLogger().event(
        win32::diagnostic::Level::Debug, "popup_dpi_awareness",
        {{"valid", scope.valid() ? "true" : "false"},
         {"owner_awareness", static_cast<int>(ownerAwareness)}});
    if (!scope.valid() || !initialize() || !updateRows(reply)) {
        hide();
        return;
    }
    if (!visible() || themeDirty_) {
        refreshTheme();
    }
    anchor_ = anchor;
    selected_ = reply.selected;
    HINSTANCE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&windowProc), &module);
    if (!window_) {
        WNDCLASSW windowClass{};
        windowClass.lpfnWndProc = windowProc;
        windowClass.hInstance = module;
        windowClass.lpszClassName = kWindowClass;
        windowClass.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        if (!RegisterClassW(&windowClass) &&
            GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return;
        }
        module_ = module;
        window_ =
            CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, kWindowClass,
                            L"Fcitx5", WS_POPUP, anchor.left, anchor.top, 1, 1,
                            owner, nullptr, module, this);
        const auto error = window_ ? ERROR_SUCCESS : GetLastError();
        if (win32::diagnostic::tsfLogger().enabled())
            win32::diagnostic::tsfLogger().event(
                win32::diagnostic::Level::Info, "popup_create",
                {{"error", error},
                 {"owner_dpi", owner ? GetDpiForWindow(owner) : 0}});
        if (!window_) {
            return;
        }
    }
    SetWindowLongPtrW(window_, GWLP_HWNDPARENT,
                      reinterpret_cast<LONG_PTR>(owner));
    position();
}

bool CandidateWindow::update(const PipeClient::KeyReply &reply) {
    if (!visible()) {
        return false;
    }
    const auto owner = GetWindow(window_, GW_OWNER);
    ScopedDpiAwareness scope(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (reply.candidates.empty() ||
        (owner && (!IsWindowVisible(owner) || IsIconic(owner))) ||
        !scope.valid() || !initialize() || !updateRows(reply)) {
        hide();
        return false;
    }
    if (themeDirty_) {
        refreshTheme();
    }
    selected_ = reply.selected;
    position();
    return IsWindowVisible(window_) != FALSE;
}

void CandidateWindow::discardTarget() {
    brush_.Release();
    target_.Release();
    dcTarget_.Release();
}

HRESULT CandidateWindow::createTarget(HDC dc) {
    RECT client{};
    if (!GetClientRect(window_, &client))
        return HRESULT_FROM_WIN32(GetLastError());
    const auto size = D2D1::SizeU(client.right, client.bottom);
    if (target_) {
        target_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
        const auto previous = target_->GetPixelSize();
        if ((previous.width != size.width || previous.height != size.height) &&
            FAILED(target_->Resize(size)))
            discardTarget();
    }
    if (!target_ && !useDcTarget_) {
        const auto properties = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(),
            static_cast<float>(dpi_), static_cast<float>(dpi_));
        // Keep display refresh waits off the application's TSF thread.
        const auto result = drawingFactory_->CreateHwndRenderTarget(
            properties,
            D2D1::HwndRenderTargetProperties(window_, size,
                                             D2D1_PRESENT_OPTIONS_IMMEDIATELY),
            &target_);
        diagnosticResult(L"CreateHwndRenderTarget", result);
        if (FAILED(result)) {
            discardTarget();
            useDcTarget_ = true;
            win32::diagnostic::tsfLogger().event(
                win32::diagnostic::Level::Warning, "popup_render_fallback",
                {{"hr", static_cast<uint32_t>(result)},
                 {"backend", "dc_software"}});
        }
    }
    if (useDcTarget_) {
        // Avoid the HWND presentation path rejected by some modern hosts.
        if (!dcTarget_) {
            const auto properties = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                  D2D1_ALPHA_MODE_IGNORE),
                static_cast<float>(dpi_), static_cast<float>(dpi_));
            const auto result =
                drawingFactory_->CreateDCRenderTarget(&properties, &dcTarget_);
            diagnosticResult(L"CreateDCRenderTarget", result);
            if (FAILED(result))
                return result;
        }
        dcTarget_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
        const auto result = dcTarget_->BindDC(dc, &client);
        diagnosticResult(L"BindDC", result);
        if (FAILED(result))
            return result;
    }
    ID2D1RenderTarget *drawingTarget =
        useDcTarget_ ? static_cast<ID2D1RenderTarget *>(dcTarget_.p)
                     : target_.p;
    if (themeDirty_) {
        refreshTheme();
    }
    if (!brush_) {
        const auto result = drawingTarget->CreateSolidColorBrush(
            colorFromColorRef(palette_.text), &brush_);
        diagnosticResult(L"CreateSolidColorBrush", result);
        if (FAILED(result)) {
            discardTarget();
            return result;
        }
        drawingTarget->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    }
    return S_OK;
}

HRESULT CandidateWindow::draw(ID2D1RenderTarget *target,
                              ID2D1SolidColorBrush *brush) {
    if (themeDirty_) {
        refreshTheme();
    }
    target->BeginDraw();
    target->Clear(colorFromColorRef(palette_.background));
    const auto size = target->GetSize();
    const bool horizontal =
        candidateLayout_ == win32::ipc::CandidateLayout::Horizontal;
    const auto itemPaddingX = horizontal ? kHorizontalItemPadding : kPadding;
    for (size_t index = 0; index < rows_.size(); ++index) {
        const auto &placement = placements_[index];
        const auto &bounds = placement.bounds;
        const auto rowHeight = bounds.bottom - bounds.top;
        const bool selected = index == selected_;
        const bool hovered = !selected && index == hovered_;
        if (selected) {
            brush->SetColor(colorFromColorRef(palette_.highlight));
            const auto highlight =
                horizontal ? bounds
                           : D2D1::RectF(bounds.left + kBorder, bounds.top,
                                         bounds.right - kBorder, bounds.bottom);
            target->FillRectangle(highlight, brush);
        } else if (hovered) {
            const auto highlight =
                horizontal ? bounds
                           : D2D1::RectF(bounds.left + kBorder, bounds.top,
                                         bounds.right - kBorder, bounds.bottom);
            if (themeMode_ == ThemeMode::HighContrast) {
                brush->SetColor(colorFromColorRef(palette_.highlight));
                target->DrawRectangle(
                    D2D1::RectF(highlight.left + .5f, highlight.top + .5f,
                                highlight.right - .5f, highlight.bottom - .5f),
                    brush, kBorder);
            } else {
                brush->SetColor(colorFromColorRef(palette_.hover));
                target->FillRectangle(highlight, brush);
            }
        }
        const auto &row = rows_[index];
        target->PushAxisAlignedClip(bounds, D2D1_ANTIALIAS_MODE_ALIASED);
        auto draw = [&](const Text &text, float left, COLORREF color) {
            if (text.value.empty() || left >= bounds.right - itemPaddingX) {
                return;
            }
            brush->SetColor(colorFromColorRef(color));
            target->DrawTextLayout(
                D2D1::Point2F(left, bounds.top + (rowHeight - text.height) / 2 +
                                        text.overhangTop),
                text.layout, brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        };
        draw(row.label, bounds.left + itemPaddingX,
             selected ? palette_.highlightLabel
                      : (hovered ? palette_.hoverLabel : palette_.label));
        draw(row.text, placement.textLeft,
             selected ? palette_.highlightText
                      : (hovered ? palette_.hoverText : palette_.text));
        draw(row.comment, placement.commentLeft,
             selected ? palette_.highlightComment
                      : (hovered ? palette_.hoverComment : palette_.comment));
        target->PopAxisAlignedClip();
    }
    brush->SetColor(colorFromColorRef(palette_.border));
    target->DrawRectangle(
        D2D1::RectF(.5f, .5f, size.width - .5f, size.height - .5f), brush,
        kBorder);
    return target->EndDraw();
}

void CandidateWindow::paint() {
    PAINTSTRUCT paint{};
    const auto dc = BeginPaint(window_, &paint);
    auto result = dc ? createTarget(dc) : E_FAIL;
    if (SUCCEEDED(result))
        result =
            draw(useDcTarget_ ? static_cast<ID2D1RenderTarget *>(dcTarget_.p)
                              : target_.p,
                 brush_);
    EndPaint(window_, &paint);
    finishPaint(result);
}

void CandidateWindow::finishPaint(HRESULT result) {
    if (win32::diagnostic::tsfLogger().enabled())
        win32::diagnostic::tsfLogger().event(
            FAILED(result) ? win32::diagnostic::Level::Warning
                           : win32::diagnostic::Level::Debug,
            "popup_paint",
            {{"hr", static_cast<uint32_t>(result)}, {"retry", paintFailures_}});
    if (SUCCEEDED(result)) {
        paintFailures_ = 0;
        KillTimer(window_, kPaintRetryTimer);
        return;
    }
    discardTarget();
    // Recover device loss without hiding; bound retries on the host thread.
    if (result == D2DERR_RECREATE_TARGET && visible() &&
        ++paintFailures_ <= 2 &&
        SetTimer(window_, kPaintRetryTimer, 16 * paintFailures_, nullptr)) {
        return;
    }
    OutputDebugStringW(L"Fcitx5: candidate drawing failed\n");
    hide();
}

uint32_t CandidateWindow::hitTest(int xPx, int yPx) const {
    if (placements_.empty() || rows_.empty())
        return UINT32_MAX;
    const float scale = static_cast<float>(dpi_ ? dpi_ : 96) / 96.f;
    const float x = static_cast<float>(xPx) / scale;
    const float y = static_cast<float>(yPx) / scale;
    const size_t count = std::min(placements_.size(), rows_.size());
    for (size_t i = 0; i < count; ++i) {
        const auto &bounds = placements_[i].bounds;
        if (x >= bounds.left && x < bounds.right && y >= bounds.top &&
            y < bounds.bottom) {
            return static_cast<uint32_t>(i);
        }
    }
    return UINT32_MAX;
}

void CandidateWindow::setHovered(uint32_t index) {
    if (index == hovered_)
        return;
    hovered_ = index;
    if (window_ && IsWindowVisible(window_)) {
        InvalidateRect(window_, nullptr, FALSE);
        UpdateWindow(window_);
    }
}

void CandidateWindow::handleMouseMove(int xPx, int yPx) {
    if (!trackingMouse_ && window_) {
        TRACKMOUSEEVENT tme{sizeof(TRACKMOUSEEVENT), TME_LEAVE, window_, 0};
        if (TrackMouseEvent(&tme))
            trackingMouse_ = true;
    }
    setHovered(hitTest(xPx, yPx));
}

void CandidateWindow::handleMouseLeave() {
    trackingMouse_ = false;
    pressed_ = UINT32_MAX;
    setHovered(UINT32_MAX);
}

void CandidateWindow::handleLeftButtonDown(int xPx, int yPx) {
    const uint32_t hit = hitTest(xPx, yPx);
    pressed_ = hit;
    setHovered(hit);
}

void CandidateWindow::handleLeftButtonUp(int xPx, int yPx) {
    const uint32_t pressed = pressed_;
    pressed_ = UINT32_MAX;
    if (pressed == UINT32_MAX)
        return;
    const uint32_t hit = hitTest(xPx, yPx);
    if (hit == pressed && hit < rows_.size() && callbacks_.onSelectCandidate) {
        callbacks_.onSelectCandidate(hit);
    }
}

void CandidateWindow::handleMouseWheel(int delta) {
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

LRESULT CALLBACK CandidateWindow::windowProc(HWND window, UINT message,
                                             WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto *creation = reinterpret_cast<CREATESTRUCTW *>(lParam);
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
    }
    auto *self = reinterpret_cast<CandidateWindow *>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_MOUSEACTIVATE) {
        return MA_NOACTIVATE;
    }
    if (self) {
        switch (message) {
        case WM_PAINT:
            self->paint();
            return 0;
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
                bool overCandidate = false;
                if (GetCursorPos(&pt) && ScreenToClient(window, &pt)) {
                    overCandidate = self->hitTest(pt.x, pt.y) != UINT32_MAX;
                }
                SetCursor(LoadCursorW(
                    nullptr, MAKEINTRESOURCEW(overCandidate ? 32649 : 32512)));
                return TRUE;
            }
            break;
        case WM_TIMER:
            if (wParam == kPaintRetryTimer) {
                KillTimer(window, kPaintRetryTimer);
                if (self->visible()) {
                    InvalidateRect(window, nullptr, FALSE);
                    UpdateWindow(window);
                }
                return 0;
            }
            break;
        case WM_ERASEBKGND:
            return 1;
        case WM_DPICHANGED:
            win32::diagnostic::tsfLogger().event(
                win32::diagnostic::Level::Debug, "popup_dpi_changed");
            self->dpi_ = HIWORD(wParam);
            if (!self->positioning_ && IsWindowVisible(window)) {
                self->position();
            }
            return 0;
        case WM_SIZE:
            if (win32::diagnostic::tsfLogger().enabled())
                win32::diagnostic::tsfLogger().event(
                    win32::diagnostic::Level::Debug, "popup_window_change",
                    {{"message", message}});
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        case WM_SETTINGCHANGE:
            if (isThemeSettingChange(wParam, lParam)) {
                self->themeDirty_ = true;
                self->refreshTheme();
                if (win32::diagnostic::tsfLogger().enabled())
                    win32::diagnostic::tsfLogger().event(
                        win32::diagnostic::Level::Debug, "popup_window_change",
                        {{"message", message}});
                if (IsWindowVisible(window)) {
                    InvalidateRect(window, nullptr, FALSE);
                }
            }
            return 0;
        case WM_SYSCOLORCHANGE:
        case WM_THEMECHANGED:
            self->themeDirty_ = true;
            self->refreshTheme();
            if (win32::diagnostic::tsfLogger().enabled())
                win32::diagnostic::tsfLogger().event(
                    win32::diagnostic::Level::Debug, "popup_window_change",
                    {{"message", message}});
            if (IsWindowVisible(window)) {
                InvalidateRect(window, nullptr, FALSE);
            }
            return 0;
        case WM_DISPLAYCHANGE:
            win32::diagnostic::tsfLogger().event(
                win32::diagnostic::Level::Debug, "popup_display_change");
            if (IsWindowVisible(window)) {
                self->position();
            }
            return 0;
        case WM_NCDESTROY:
            self->paintFailures_ = 0;
            self->hovered_ = UINT32_MAX;
            self->pressed_ = UINT32_MAX;
            self->trackingMouse_ = false;
            self->wheelDelta_ = 0;
            self->window_ = nullptr;
            self->discardTarget();
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            break;
        }
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

} // namespace fcitx
