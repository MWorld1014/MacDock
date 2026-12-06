#include "pch.h"

#include "core/Log.h"
#include "core/MathUtil.h"
#include "core/StringUtil.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"
#include "shell/ClipboardService.h"
#include "ui/MacIcons.h"
#include "ui/QuickSearchWindow.h"
#include "ui/SearchMatchLogic.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kQuickSearchClass[] = L"MacDockQuickSearchWindow";

constexpr float kCardW = 840.0f;
constexpr float kCardH = 538.0f;
constexpr float kShadowPad = 20.0f;
constexpr float kCornerRad = 18.0f;

constexpr float kSearchTop = 14.0f;
constexpr float kSearchBottom = 60.0f;
constexpr float kPillsY = 68.0f;
constexpr float kPillsH = 30.0f;
constexpr float kHeaderDividerY = 108.0f;
constexpr float kListTopY = 116.0f;
constexpr float kRowH = 52.0f;
constexpr int kVisibleRows = 7;
constexpr float kFooterDividerY = 492.0f;

constexpr UINT_PTR kTimerCaret = 961;
constexpr UINT_PTR kTimerSearchDebounce = 962;
constexpr UINT_PTR kTimerToastHide = 963;
constexpr UINT_PTR kTimerAutoPaste = 964;
constexpr UINT_PTR kTimerStatusThrottle = 965;

constexpr UINT kMsgSearchResults = WM_APP + 241;
constexpr UINT kMsgIndexStatus = WM_APP + 242;

constexpr int kCtxOpenFile = 1;
constexpr int kCtxRevealFolder = 2;
constexpr int kCtxCopyPath = 3;
constexpr int kCtxCopyFileDrop = 4;

struct SyntaxHint {
    const wchar_t* code;
    const wchar_t* desc;
};

static constexpr SyntaxHint kSyntaxHints[] = {
    {L"report 2024", L"多个关键词同时匹配"},
    {L"*.psd", L"通配符匹配文件名"},
    {L"ext:pdf;docx 合同", L"按扩展名筛选"},
    {L"macdock\\src", L"包含 \\ 时按路径匹配"},
    {L"notes !draft", L"! 排除关键词"},
    {L"1231+123*2", L"实时计算算式（+ - × ÷ 括号 %）"},
};

bool CopyUnicodeText(HWND owner, const std::wstring& text) {
    if (!OpenClipboard(owner)) return false;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    bool ok = false;
    if (HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void* ptr = GlobalLock(hMem)) {
            std::memcpy(ptr, text.c_str(), bytes);
            GlobalUnlock(hMem);
            if (SetClipboardData(CF_UNICODETEXT, hMem)) {
                ok = true;
            } else {
                GlobalFree(hMem);
            }
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
    return ok;
}

bool CopySingleFileToClipboardDrop(HWND owner, const std::wstring& path) {
    if (path.empty() || !OpenClipboard(owner)) return false;
    EmptyClipboard();
    const size_t bytes = sizeof(DROPFILES) + (path.size() + 2) * sizeof(wchar_t);
    bool ok = false;
    if (HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes)) {
        if (auto* df = static_cast<DROPFILES*>(GlobalLock(hMem))) {
            df->pFiles = sizeof(DROPFILES);
            df->fWide = TRUE;
            auto* dst = reinterpret_cast<wchar_t*>(reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES));
            std::memcpy(dst, path.c_str(), path.size() * sizeof(wchar_t));
            GlobalUnlock(hMem);
            if (SetClipboardData(CF_HDROP, hMem)) {
                ok = true;
            } else {
                GlobalFree(hMem);
            }
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
    return ok;
}

bool PointInRect(float x, float y, float rx, float ry, float rw, float rh) {
    return x >= rx && x <= rx + rw && y >= ry && y <= ry + rh;
}

std::wstring FormatClipboardTimeSmart(uint64_t timestampMs, const SYSTEMTIME& nowLocal) {
    if (timestampMs == 0) return {};
    // Unix epoch ms -> Windows FILETIME (100ns ticks since 1601-01-01)
    const uint64_t ftVal = (timestampMs + 11644473600000ULL) * 10000ULL;
    FILETIME ftUtc{};
    ftUtc.dwLowDateTime = static_cast<DWORD>(ftVal & 0xFFFFFFFFULL);
    ftUtc.dwHighDateTime = static_cast<DWORD>(ftVal >> 32);
    return file_search_logic::FormatFileTimeSmart(ftUtc, nowLocal);
}

IconBitmap ExtractShellIconByAttributes(const std::wstring& nameOrPath, bool isDir, bool byActualPath, int sizePx) {
    SHFILEINFOW sfi{};
    UINT flags = SHGFI_ICON | SHGFI_LARGEICON;
    DWORD attrs = isDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    if (!byActualPath) {
        flags |= SHGFI_USEFILEATTRIBUTES;
    }
    if (!SHGetFileInfoW(nameOrPath.c_str(), attrs, &sfi, sizeof(sfi), flags) || !sfi.hIcon) {
        return {};
    }

    IconBitmap out{};
    const int dim = std::clamp(sizePx, 24, 64);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = dim;
    bi.bmiHeader.biHeight = -dim;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screenDc = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screenDc);
    HBITMAP dib = CreateDIBSection(screenDc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib && bits) {
        HGDIOBJ old = SelectObject(memDc, dib);
        std::memset(bits, 0, static_cast<size_t>(dim) * static_cast<size_t>(dim) * 4);
        DrawIconEx(memDc, 0, 0, sfi.hIcon, dim, dim, 0, nullptr, DI_NORMAL);
        SelectObject(memDc, old);

        out.width = dim;
        out.height = dim;
        out.bgra.resize(static_cast<size_t>(dim) * static_cast<size_t>(dim) * 4);
        const auto* src = static_cast<const uint8_t*>(bits);
        bool anyAlpha = false;
        for (size_t i = 0; i < out.bgra.size(); i += 4) {
            if (src[i + 3] != 0) {
                anyAlpha = true;
                break;
            }
        }
        // D2D 要求预乘 Alpha（Premultiplied BGRA）
        for (size_t i = 0; i < out.bgra.size(); i += 4) {
            const uint8_t b = src[i + 0];
            const uint8_t g = src[i + 1];
            const uint8_t r = src[i + 2];
            const uint8_t a = anyAlpha ? src[i + 3] : ((b | g | r) ? 255 : 0);
            out.bgra[i + 0] = static_cast<uint8_t>((static_cast<uint32_t>(b) * a + 127) / 255);
            out.bgra[i + 1] = static_cast<uint8_t>((static_cast<uint32_t>(g) * a + 127) / 255);
            out.bgra[i + 2] = static_cast<uint8_t>((static_cast<uint32_t>(r) * a + 127) / 255);
            out.bgra[i + 3] = a;
        }
        DeleteObject(dib);
    }
    if (memDc) DeleteDC(memDc);
    if (screenDc) ReleaseDC(nullptr, screenDc);
    DestroyIcon(sfi.hIcon);
    return out;
}

bool ClipboardItemMatchesQuery(const clipboard_logic::ClipboardItem& item, const std::wstring& queryLower) {
    if (queryLower.empty()) return true;
    auto contains = [&](const std::wstring& s) {
        return !s.empty() && file_search_logic::WideLowerCopy(s).find(queryLower) != std::wstring::npos;
    };
    if (contains(item.title) || contains(item.text) || contains(item.subtitle)) return true;
    for (const auto& p : item.filePaths) {
        if (contains(p)) return true;
    }
    // 中文拼音首字母匹配（方便输入英文首字母搜中文剪贴板记录）
    std::wstring initials;
    initials.reserve(item.title.size());
    for (wchar_t ch : item.title) {
        const wchar_t ini = search_match::CharPinyinInitial(ch);
        if (ini != 0) initials.push_back(ini);
    }
    return !initials.empty() && initials.find(queryLower) != std::wstring::npos;
}

void DrawClipboardGlyph(ID2D1DeviceContext* ctx, float cx, float cy, float sz, ID2D1Brush* brush) {
    const float w = sz * 0.72f;
    const float h = sz * 0.86f;
    const float stroke = std::max(1.3f, sz * 0.09f);
    const D2D1_RECT_F body = D2D1::RectF(cx - w * 0.5f, cy - h * 0.42f, cx + w * 0.5f, cy + h * 0.52f);
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(body, sz * 0.14f, sz * 0.14f), brush, stroke);
    const D2D1_RECT_F clip = D2D1::RectF(cx - w * 0.28f, cy - h * 0.54f, cx + w * 0.28f, cy - h * 0.30f);
    ctx->FillRoundedRectangle(D2D1::RoundedRect(clip, sz * 0.08f, sz * 0.08f), brush);
    const float lx1 = cx - w * 0.24f;
    const float lx2 = cx + w * 0.24f;
    ctx->DrawLine(D2D1::Point2F(lx1, cy - h * 0.02f), D2D1::Point2F(lx2, cy - h * 0.02f), brush, stroke * 0.9f);
    ctx->DrawLine(D2D1::Point2F(lx1, cy + h * 0.22f), D2D1::Point2F(cx + w * 0.10f, cy + h * 0.22f), brush,
                  stroke * 0.9f);
}

void DrawCompactKeycap(ID2D1DeviceContext* ctx, IDWriteFactory* dw, IDWriteTextFormat* keyFmt,
                       IDWriteTextFormat* lblFmt, float& cursorX, float centerY, const wchar_t* keyText,
                       const wchar_t* labelText, bool dark, float s, ID2D1Brush* textB, ID2D1Brush* subB) {
    if (!dw || !keyFmt || !lblFmt) return;

    winrt::com_ptr<IDWriteTextLayout> keyLayout;
    dw->CreateTextLayout(keyText, static_cast<UINT32>(wcslen(keyText)), keyFmt, 120.0f * s, 22.0f * s,
                         keyLayout.put());
    DWRITE_TEXT_METRICS km{};
    if (keyLayout) keyLayout->GetMetrics(&km);
    const float keyW = std::max(24.0f * s, km.widthIncludingTrailingWhitespace + 14.0f * s);
    const float keyH = 22.0f * s;
    const D2D1_RECT_F kRc = D2D1::RectF(cursorX, centerY - keyH * 0.5f, cursorX + keyW, centerY + keyH * 0.5f);

    winrt::com_ptr<ID2D1SolidColorBrush> bgB, borderB;
    ctx->CreateSolidColorBrush(
        dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.09f) : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.06f), bgB.put());
    ctx->CreateSolidColorBrush(
        dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.18f) : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.14f), borderB.put());
    const float rad = 6.0f * s;
    ctx->FillRoundedRectangle(D2D1::RoundedRect(kRc, rad, rad), bgB.get());
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(kRc, rad, rad), borderB.get(), std::max(1.0f, s));
    ctx->DrawTextW(keyText, static_cast<UINT32>(wcslen(keyText)), keyFmt, kRc, textB, D2D1_DRAW_TEXT_OPTIONS_CLIP);

    cursorX += keyW + 6.0f * s;

    winrt::com_ptr<IDWriteTextLayout> lblLayout;
    dw->CreateTextLayout(labelText, static_cast<UINT32>(wcslen(labelText)), lblFmt, 140.0f * s, 22.0f * s,
                         lblLayout.put());
    DWRITE_TEXT_METRICS lm{};
    if (lblLayout) lblLayout->GetMetrics(&lm);
    const float lblW = lm.widthIncludingTrailingWhitespace + 4.0f * s;
    const D2D1_RECT_F lRc = D2D1::RectF(cursorX, centerY - 10.0f * s, cursorX + lblW, centerY + 10.0f * s);
    ctx->DrawTextW(labelText, static_cast<UINT32>(wcslen(labelText)), lblFmt, lRc, subB, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    cursorX += lblW + 14.0f * s;
}

}  // namespace

QuickSearchWindow::~QuickSearchWindow() {
    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerCaret);
        KillTimer(m_hwnd, kTimerSearchDebounce);
        KillTimer(m_hwnd, kTimerToastHide);
        KillTimer(m_hwnd, kTimerAutoPaste);
        KillTimer(m_hwnd, kTimerStatusThrottle);
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
}

void QuickSearchWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                   FileIndexEngine* fileIndex, ClipboardService* clipboard,
                                   Callbacks callbacks) {
    m_host = &host;
    m_gfx = &gfx;
    m_fileIndex = fileIndex;
    m_clipboard = clipboard;
    m_callbacks = std::move(callbacks);

    m_ctxMenu.Initialize(hInst, host, gfx);
    m_ctxMenu.SetVisibilityCallback([this](bool visible, HWND, ContextMenuSource) {
        if (!visible) {
            m_suppressDeactivate = false;
        }
    });

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &QuickSearchWindow::WndProc;
    wc.lpszClassName = kQuickSearchClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kQuickSearchClass,
                             L"MacDockQuickSearch", WS_POPUP, 0, 0, 880, 580, nullptr, nullptr, hInst, this);
    if (!m_hwnd) return;

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(m_hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
    m_glass.Attach(m_hwnd, host, gfx, true);
}

void QuickSearchWindow::ConfigureSurface() {
    if (!m_hwnd) return;
    // 复刻截图深邃通透液态毛玻璃卡片（暗色态透明高质感，浅色态柔和冰晶透亮）
    m_glass.ConfigureCard(kCardW, kCardH, kShadowPad, kCornerRad, m_dpiScale, m_theme, 30.0f,
                          m_theme.dark ? 0.56f : 0.72f, true);

    m_inputFmt = m_glass.CreateTextFormat(18.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_inputEditFmt = m_glass.CreateTextFormat(18.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    m_statusFmt = m_glass.CreateTextFormat(11.8f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_TRAILING, true);
    m_pillFmt = m_glass.CreateTextFormat(12.6f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    m_helpTitleFmt = m_glass.CreateTextFormat(14.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    m_helpCodeFmt = m_glass.CreateTextFormat(12.2f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_helpDescFmt = m_glass.CreateTextFormat(12.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_rowTitleFmt = m_glass.CreateTextFormat(14.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_rowSubFmt = m_glass.CreateTextFormat(11.2f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_rowMetaTopFmt = m_glass.CreateTextFormat(12.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_TRAILING, false);
    m_rowMetaSubFmt = m_glass.CreateTextFormat(11.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING, false);
    m_footerKeyFmt = m_glass.CreateTextFormat(10.6f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    m_footerLblFmt = m_glass.CreateTextFormat(11.2f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    m_badgeFmt = m_glass.CreateTextFormat(10.6f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false);
}

void QuickSearchWindow::ShowOrToggle(file_search_logic::QuickSearchMode initialMode, HWND previousForegroundHwnd,
                                     const std::wstring& contextReasonLabel, HMONITOR monitor, float dpiScale,
                                     const Theme& theme) {
    if (!m_hwnd) return;
    if (m_visible) {
        Hide();
        return;
    }

    m_previousForegroundHwnd = previousForegroundHwnd;
    m_contextReasonLabel = contextReasonLabel;
    m_monitor = monitor;
    m_dpiScale = dpiScale;
    m_theme = theme;
    m_mode = initialMode;
    m_fileCategory = file_search_logic::FileCategory::All;
    m_clipCategory = clipboard_logic::ClipboardCategory::All;
    m_query.clear();
    m_editState.ResetToEnd(0);
    m_selectedIndex = 0;
    m_hoverIndex = -1;
    m_scrollOffset = 0;
    m_toastMessage.clear();
    m_toastExpireMs = 0;
    m_fileHits.clear();
    m_clipHits.clear();
    m_calcResult = {};
    m_searchingFiles = false;
    m_visible = true;
    m_caretBlinkOn = true;

    if (m_fileIndex) {
        m_fileIndex->SetWindowOpenHint(true);
    }

    ConfigureSurface();

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(m_monitor, &mi);
    const int winW = m_glass.WindowWidthPx();
    const int winH = m_glass.WindowHeightPx();
    const int left = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - winW) / 2;
    const int top = mi.rcWork.top + std::max(28, static_cast<int>((mi.rcWork.bottom - mi.rcWork.top) * 0.14f));
    SetWindowPos(m_hwnd, HWND_TOPMOST, left, top, winW, winH, SWP_SHOWWINDOW);
    SetForegroundWindow(m_hwnd);
    SetFocus(m_hwnd);

    SetTimer(m_hwnd, kTimerCaret, 520, nullptr);
    TriggerSearchNow();
    Redraw();
    SyncImePos();
}

void QuickSearchWindow::Hide() {
    if (!m_hwnd) return;
    m_visible = false;
    m_selectingQuery = false;
    m_draggingWindow = false;
    m_ctxMenu.Hide();
    KillTimer(m_hwnd, kTimerCaret);
    KillTimer(m_hwnd, kTimerSearchDebounce);
    KillTimer(m_hwnd, kTimerToastHide);
    KillTimer(m_hwnd, kTimerStatusThrottle);
    if (GetCapture() == m_hwnd) ReleaseCapture();
    ShowWindow(m_hwnd, SW_HIDE);
    m_glass.ReleaseSurfaces();
    m_clipThumbCache.clear();
    if (m_iconCache.size() > 48) {
        m_iconCache.clear();
    }
    if (m_fileIndex) {
        m_fileIndex->SetWindowOpenHint(false);
    }
}

void QuickSearchWindow::NotifyIndexStatusChanged() {
    if (!m_hwnd || !m_visible) return;
    PostMessageW(m_hwnd, kMsgIndexStatus, 0, 0);
}

void QuickSearchWindow::NotifyClipboardChanged() {
    if (!m_hwnd || !m_visible) return;
    if (m_mode == file_search_logic::QuickSearchMode::Clipboard) {
        RebuildClipboardResults();
        Redraw();
    }
}

void QuickSearchWindow::SwitchMode(file_search_logic::QuickSearchMode mode) {
    if (m_mode == mode) return;
    m_mode = mode;
    m_selectedIndex = 0;
    m_scrollOffset = 0;
    m_hoverIndex = -1;
    m_contextReasonLabel = (mode == file_search_logic::QuickSearchMode::Clipboard)
                               ? L"已切换 · 剪贴板"
                               : L"已切换 · 全盘文件";
    TriggerSearchNow();
    Redraw();
}

void QuickSearchWindow::TriggerSearchNow() {
    if (m_mode == file_search_logic::QuickSearchMode::Clipboard) {
        RebuildClipboardResults();
        return;
    }

    const bool showHelp =
        m_query.empty() && m_fileCategory == file_search_logic::FileCategory::All;
    if (showHelp) {
        m_fileHits.clear();
        m_searchingFiles = false;
        m_selectedIndex = 0;
        m_scrollOffset = 0;
        return;
    }

    if (!m_fileIndex) return;
    m_searchingFiles = true;
    const HWND targetHwnd = m_hwnd;
    m_activeQueryGen = m_fileIndex->SearchAsync(
        m_query, m_fileCategory, 150,
        [this, targetHwnd](uint64_t gen, std::vector<FileSearchHit> hits) {
            {
                std::lock_guard<std::mutex> lock(m_pendingResultMutex);
                m_pendingResultGen = gen;
                m_pendingFileHits = std::move(hits);
                m_hasPendingFileHits = true;
            }
            if (targetHwnd && IsWindow(targetHwnd)) {
                PostMessageW(targetHwnd, kMsgSearchResults, static_cast<WPARAM>(gen), 0);
            }
        });
}

void QuickSearchWindow::UpdateCalcResult() {
    m_calcResult = math_eval::EvaluateExpression(m_query);
}

int QuickSearchWindow::TotalRowCount() const {
    const int base = (m_mode == file_search_logic::QuickSearchMode::Files)
                         ? static_cast<int>(m_fileHits.size())
                         : static_cast<int>(m_clipHits.size());
    return base + (HasCalcRow() ? 1 : 0);
}

void QuickSearchWindow::ExecuteCalcResult(bool copyFullExpr, bool allowAutoPaste) {
    if (!m_calcResult.valid) return;
    const std::wstring textToCopy =
        copyFullExpr ? (m_calcResult.expressionPretty + L" = " + m_calcResult.copyValue)
                     : m_calcResult.copyValue;
    if (!CopyUnicodeText(m_hwnd, textToCopy)) return;

    if (allowAutoPaste && m_mode == file_search_logic::QuickSearchMode::Clipboard &&
        m_previousForegroundHwnd && IsWindow(m_previousForegroundHwnd) &&
        m_previousForegroundHwnd != m_hwnd) {
        m_pendingPasteTarget = m_previousForegroundHwnd;
        Hide();
        if (m_hwnd) SetTimer(m_hwnd, kTimerAutoPaste, 95, nullptr);
        return;
    }
    SetToast(L"已复制计算结果：" + textToCopy);
}

void QuickSearchWindow::RebuildClipboardResults() {
    m_clipHits.clear();
    if (!m_clipboard) return;
    const auto all = m_clipboard->Items(m_clipCategory);
    const std::wstring qLow = file_search_logic::WideLowerCopy(m_query);
    m_clipHits.reserve(all.size());
    for (const auto& item : all) {
        if (ClipboardItemMatchesQuery(item, qLow)) {
            m_clipHits.push_back(item);
        }
    }
    const int cnt = TotalRowCount();
    m_selectedIndex = (cnt > 0) ? std::clamp(m_selectedIndex, 0, cnt - 1) : 0;
    EnsureSelectionVisible();
}

void QuickSearchWindow::EnsureSelectionVisible() {
    const int total = TotalRowCount();
    if (total <= kVisibleRows) {
        m_scrollOffset = 0;
        return;
    }
    if (m_selectedIndex < m_scrollOffset) {
        m_scrollOffset = m_selectedIndex;
    } else if (m_selectedIndex >= m_scrollOffset + kVisibleRows) {
        m_scrollOffset = m_selectedIndex - kVisibleRows + 1;
    }
    m_scrollOffset = std::clamp(m_scrollOffset, 0, std::max(0, total - kVisibleRows));
}

void QuickSearchWindow::SetToast(const std::wstring& msg) {
    m_toastMessage = msg;
    m_toastExpireMs = GetTickCount64() + 1600;
    if (m_hwnd) SetTimer(m_hwnd, kTimerToastHide, 1650, nullptr);
    Redraw();
}

const IconBitmap* QuickSearchWindow::GetOrLoadFileIcon(const FileSearchHit& hit) {
    const int icoPx = std::clamp(static_cast<int>(std::lround(34.0f * m_dpiScale)), 28, 64);

    std::wstring cacheKey;
    bool useActualPath = false;
    if (hit.isDir) {
        cacheKey = L"::folder";
    } else {
        const size_t dot = hit.name.rfind(L'.');
        std::wstring extLower = (dot != std::wstring::npos) ? file_search_logic::WideLowerCopy(hit.name.substr(dot))
                                                            : L"::noext";
        if (extLower == L".exe" || extLower == L".lnk" || extLower == L".ico" || extLower == L".msi") {
            cacheKey = L"path:" + file_search_logic::WideLowerCopy(hit.fullPath);
            useActualPath = true;
        } else {
            cacheKey = L"ext:" + extLower;
        }
    }

    auto it = m_iconCache.find(cacheKey);
    if (it != m_iconCache.end()) {
        return it->second.Empty() ? nullptr : &it->second;
    }

    if (m_iconCache.size() >= 256) {
        m_iconCache.clear();
    }

    IconBitmap bmp;
    if (useActualPath) {
        bmp = ExtractShellIconByAttributes(hit.fullPath, false, true, icoPx);
    } else {
        bmp = ExtractShellIconByAttributes(hit.isDir ? L"folder" : hit.name, hit.isDir, false, icoPx);
    }
    auto [insIt, _] = m_iconCache.emplace(std::move(cacheKey), std::move(bmp));
    return insIt->second.Empty() ? nullptr : &insIt->second;
}

const IconBitmap* QuickSearchWindow::GetOrLoadClipboardThumb(const clipboard_logic::ClipboardItem& item) {
    if (!m_clipboard || item.category != clipboard_logic::ClipboardCategory::Image) return nullptr;
    auto it = m_clipThumbCache.find(item.id);
    if (it != m_clipThumbCache.end()) {
        return it->second.Empty() ? nullptr : &it->second;
    }
    if (m_clipThumbCache.size() >= 96) {
        m_clipThumbCache.clear();
    }
    IconBitmap thumb = m_clipboard->GetThumbnailForItem(item);
    auto [insIt, _] = m_clipThumbCache.emplace(item.id, std::move(thumb));
    return insIt->second.Empty() ? nullptr : &insIt->second;
}

void QuickSearchWindow::SyncImePos() {
    if (!m_hwnd) return;
    if (HIMC himc = ImmGetContext(m_hwnd)) {
        const float padPx = m_glass.ShadowPadPx();
        const LONG cx = static_cast<LONG>(std::lround(padPx + 56.0f * m_dpiScale + m_caretRes.caretRelX));
        const LONG cy = static_cast<LONG>(std::lround(padPx + 52.0f * m_dpiScale));
        COMPOSITIONFORM cf{};
        cf.dwStyle = CFS_POINT;
        cf.ptCurrentPos = {cx, cy};
        ImmSetCompositionWindow(himc, &cf);
        CANDIDATEFORM cand{};
        cand.dwIndex = 0;
        cand.dwStyle = CFS_CANDIDATEPOS;
        cand.ptCurrentPos = {cx, cy};
        ImmSetCandidateWindow(himc, &cand);
        ImmReleaseContext(m_hwnd, himc);
    }
}

void QuickSearchWindow::Redraw() {
    if (!m_visible || !m_hwnd) return;

    const float s = m_dpiScale;
    const float wPx = m_glass.CardWidthPx();
    const float hPx = m_glass.CardHeightPx();
    const float rPx = std::round(kCornerRad * s);
    const float line = std::max(1.0f, std::round(1.0f * s));
    const bool dark = m_theme.dark;

    SYSTEMTIME nowLocal{};
    GetLocalTime(&nowLocal);

    const FileIndexStats idxStats = m_fileIndex ? m_fileIndex->Stats() : FileIndexStats{};
    const size_t clipTotal = m_clipboard ? m_clipboard->TotalCount() : 0;

    m_categoryPills.clear();
    m_helpExamplePills.clear();

    m_glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        // 1. iOS 26 / macOS 液态毛玻璃外框高光与柔和边线
        LiquidGlass::DrawIos26LiquidGlassFrame(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, dark, s);

        winrt::com_ptr<ID2D1SolidColorBrush> textB, subB, mutedB, sepB, accentB, whiteB, pillHoverB,
            pillBgB, greenDotB, cyanDotB, amberDotB, handleB, clearBgB, codeBgB, codeBorderB, rowHoverB,
            pinGoldB;
        ctx->CreateSolidColorBrush(
            dark ? D2D1::ColorF(0.96f, 0.97f, 0.99f, 0.97f) : D2D1::ColorF(0.08f, 0.09f, 0.12f, 0.96f),
            textB.put());
        ctx->CreateSolidColorBrush(
            dark ? D2D1::ColorF(0.84f, 0.87f, 0.93f, 0.68f) : D2D1::ColorF(0.18f, 0.20f, 0.26f, 0.68f),
            subB.put());
        ctx->CreateSolidColorBrush(
            dark ? D2D1::ColorF(0.75f, 0.79f, 0.86f, 0.48f) : D2D1::ColorF(0.24f, 0.27f, 0.34f, 0.50f),
            mutedB.put());
        ctx->CreateSolidColorBrush(
            dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.11f) : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.09f), sepB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f), accentB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f), whiteB.put());
        ctx->CreateSolidColorBrush(
            dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f) : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.08f),
            pillHoverB.put());
        ctx->CreateSolidColorBrush(
            dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.07f) : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.05f),
            pillBgB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(48 / 255.0f, 209 / 255.0f, 88 / 255.0f, 1.0f), greenDotB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(100 / 255.0f, 210 / 255.0f, 1.0f, 1.0f), cyanDotB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 214 / 255.0f, 10 / 255.0f, 1.0f), amberDotB.put());
        ctx->CreateSolidColorBrush(
            dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.24f) : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.18f),
            handleB.put());
        ctx->CreateSolidColorBrush(
            dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.18f) : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.14f),
            clearBgB.put());
        ctx->CreateSolidColorBrush(
            dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.09f) : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.06f),
            codeBgB.put());
        ctx->CreateSolidColorBrush(
            dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.15f) : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.12f),
            codeBorderB.put());
        ctx->CreateSolidColorBrush(
            dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.07f) : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.05f),
            rowHoverB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 204 / 255.0f, 0.0f, 0.96f), pinGoldB.put());

        // 顶部居中极简拖拽把手胶囊（1:1 复刻截图顶部横条）
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF((kCardW * 0.5f - 22.0f) * s, 6.0f * s, (kCardW * 0.5f + 22.0f) * s,
                                          9.5f * s),
                              2.0f * s, 2.0f * s),
            handleB.get());

        // 2. 顶部搜索栏
        const bool isFiles = (m_mode == file_search_logic::QuickSearchMode::Files);
        if (isFiles) {
            MacIcons::DrawSearch(ctx, 30.0f * s, 37.0f * s, 19.0f * s,
                                 m_query.empty() ? subB.get() : accentB.get());
        } else {
            DrawClipboardGlyph(ctx, 30.0f * s, 37.0f * s, 19.0f * s,
                               m_query.empty() ? subB.get() : accentB.get());
        }

        const float inputRightDip = kCardW - 228.0f;
        IDWriteTextFormat* editFmt = m_inputEditFmt ? m_inputEditFmt.get() : m_inputFmt.get();
        if (editFmt && m_gfx && m_gfx->DWriteFactory()) {
            const D2D1_RECT_F inpRc =
                D2D1::RectF(54.0f * s, kSearchTop * s, (inputRightDip - 28.0f) * s, kSearchBottom * s);
            const wchar_t* placeholder = isFiles
                                             ? L"搜索全盘文件和文件夹..."
                                             : L"搜索剪贴板历史（文字、链接、图片、文件）...";
            m_caretRes = text_edit::DrawEditableText(
                ctx, m_gfx->DWriteFactory(), editFmt, inpRc, m_query, placeholder, m_editState, true,
                m_caretBlinkOn, false, dark, s, textB.get(), mutedB.get());
        }

        // 清空圆钮
        if (!m_query.empty()) {
            const float cx = (inputRightDip - 14.0f) * s;
            const float cy = 37.0f * s;
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 8.2f * s, 8.2f * s), clearBgB.get());
            const float d = 3.0f * s;
            ctx->DrawLine(D2D1::Point2F(cx - d, cy - d), D2D1::Point2F(cx + d, cy + d), textB.get(), 1.35f * s);
            ctx->DrawLine(D2D1::Point2F(cx + d, cy - d), D2D1::Point2F(cx - d, cy + d), textB.get(), 1.35f * s);
        }

        // 右上角实时索引状态绿点（1:1 复刻 ● 2,746,801 项 · 实时）
        std::wstring statusText;
        ID2D1Brush* dotBrush = greenDotB.get();
        if (isFiles) {
            if (idxStats.indexing) {
                dotBrush = cyanDotB.get();
                statusText = L"正在索引 " + file_search_logic::FormatCountWithCommas(idxStats.totalItems) + L" 项...";
            } else if (idxStats.realTimeUsn) {
                dotBrush = greenDotB.get();
                statusText = file_search_logic::FormatCountWithCommas(idxStats.totalItems) + L" 项 · 实时";
            } else if (idxStats.ready) {
                dotBrush = amberDotB.get();
                statusText = file_search_logic::FormatCountWithCommas(idxStats.totalItems) + L" 项 · 常规";
            } else {
                dotBrush = cyanDotB.get();
                statusText = L"正在启动全盘索引...";
            }
        } else {
            dotBrush = cyanDotB.get();
            statusText = std::to_wstring(clipTotal) + L" 条历史 · 实时";
        }

        if (m_statusFmt && m_gfx && m_gfx->DWriteFactory()) {
            winrt::com_ptr<IDWriteTextLayout> stLayout;
            m_gfx->DWriteFactory()->CreateTextLayout(statusText.c_str(), static_cast<UINT32>(statusText.size()),
                                                     m_statusFmt.get(), 210.0f * s, 24.0f * s, stLayout.put());
            DWRITE_TEXT_METRICS stm{};
            if (stLayout) stLayout->GetMetrics(&stm);
            const float rightEdge = (kCardW - 22.0f) * s;
            const float textLeft = rightEdge - stm.widthIncludingTrailingWhitespace;
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(textLeft - 9.0f * s, 37.0f * s), 3.6f * s, 3.6f * s),
                             dotBrush);
            ctx->DrawTextW(statusText.c_str(), static_cast<UINT32>(statusText.size()), m_statusFmt.get(),
                           D2D1::RectF((kCardW - 224.0f) * s, 26.0f * s, rightEdge, 48.0f * s), subB.get(),
                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }

        // 3. 分类过滤胶囊栏 + 右侧「文件 | 剪贴板」极速切换胶囊
        float pillX = 20.0f;
        if (isFiles) {
            for (int i = 0; i < file_search_logic::kFileCategoryCount; ++i) {
                const auto cat = static_cast<file_search_logic::FileCategory>(i);
                const wchar_t* lbl = file_search_logic::FileCategoryLabel(cat);
                const float pw = (wcslen(lbl) >= 3) ? 72.0f : 62.0f;
                const bool active = (m_fileCategory == cat);
                const bool hovered = (m_hoverPillId == i);
                m_categoryPills.push_back({pillX, kPillsY, pw, kPillsH, i});

                const D2D1_RECT_F rc =
                    D2D1::RectF(pillX * s, kPillsY * s, (pillX + pw) * s, (kPillsY + kPillsH) * s);
                if (active) {
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(rc, 15.0f * s, 15.0f * s), accentB.get());
                } else if (hovered) {
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(rc, 15.0f * s, 15.0f * s), pillHoverB.get());
                }
                if (m_pillFmt) {
                    ctx->DrawTextW(lbl, static_cast<UINT32>(wcslen(lbl)), m_pillFmt.get(), rc,
                                   active ? whiteB.get() : subB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
                pillX += pw + 8.0f;
            }
        } else {
            for (int i = 0; i < 6; ++i) {
                const auto cat = static_cast<clipboard_logic::ClipboardCategory>(i);
                const wchar_t* lbl = clipboard_logic::CategoryLabel(cat);
                const float pw = 62.0f;
                const bool active = (m_clipCategory == cat);
                const bool hovered = (m_hoverPillId == i);
                m_categoryPills.push_back({pillX, kPillsY, pw, kPillsH, i});

                const D2D1_RECT_F rc =
                    D2D1::RectF(pillX * s, kPillsY * s, (pillX + pw) * s, (kPillsY + kPillsH) * s);
                if (active) {
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(rc, 15.0f * s, 15.0f * s), accentB.get());
                } else if (hovered) {
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(rc, 15.0f * s, 15.0f * s), pillHoverB.get());
                }
                if (m_pillFmt) {
                    ctx->DrawTextW(lbl, static_cast<UINT32>(wcslen(lbl)), m_pillFmt.get(), rc,
                                   active ? whiteB.get() : subB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
                pillX += pw + 8.0f;
            }
        }

        // 右侧双模式分段切换胶囊（全盘文件 | 剪贴板）
        const float segW = 148.0f;
        const float segX = kCardW - 20.0f - segW;
        const D2D1_RECT_F segBg = D2D1::RectF(segX * s, kPillsY * s, (segX + segW) * s, (kPillsY + kPillsH) * s);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(segBg, 15.0f * s, 15.0f * s), pillBgB.get());
        ctx->DrawRoundedRectangle(D2D1::RoundedRect(segBg, 15.0f * s, 15.0f * s), codeBorderB.get(), line);

        const float halfW = (segW - 4.0f) * 0.5f;
        m_modeFilePill = {segX + 2.0f, kPillsY + 2.0f, halfW, kPillsH - 4.0f, 0};
        m_modeClipPill = {segX + 2.0f + halfW, kPillsY + 2.0f, halfW, kPillsH - 4.0f, 1};

        auto drawSegBtn = [&](const PillRect& pr, const wchar_t* lbl, bool active, bool hovered) {
            const D2D1_RECT_F rc = D2D1::RectF(pr.x * s, pr.y * s, (pr.x + pr.w) * s, (pr.y + pr.h) * s);
            if (active) {
                ctx->FillRoundedRectangle(D2D1::RoundedRect(rc, 13.0f * s, 13.0f * s), accentB.get());
            } else if (hovered) {
                ctx->FillRoundedRectangle(D2D1::RoundedRect(rc, 13.0f * s, 13.0f * s), pillHoverB.get());
            }
            if (m_pillFmt) {
                ctx->DrawTextW(lbl, static_cast<UINT32>(wcslen(lbl)), m_pillFmt.get(), rc,
                               active ? whiteB.get() : subB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        };
        drawSegBtn(m_modeFilePill, L"文件", isFiles, m_hoverModeBtn == 0);
        drawSegBtn(m_modeClipPill, L"剪贴板", !isFiles, m_hoverModeBtn == 1);

        // 顶部分割线
        ctx->DrawLine(D2D1::Point2F(16.0f * s, kHeaderDividerY * s),
                      D2D1::Point2F((kCardW - 16.0f) * s, kHeaderDividerY * s), sepB.get(), line);

        // 4. 主内容区
        const auto bmpProps = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

        const bool hasCalc = HasCalcRow();
        const int calcOff = hasCalc ? 1 : 0;
        auto drawCalcRow = [&](float ryDip, float rowRightDip, bool sel, bool hov) {
            const D2D1_RECT_F rowRc =
                D2D1::RectF(12.0f * s, ryDip * s, rowRightDip * s, (ryDip + kRowH - 4.0f) * s);
            if (sel) {
                LiquidGlass::DrawVibrantSelectionRow(ctx, rowRc, 10.5f * s, false, s);
            } else if (hov) {
                ctx->FillRoundedRectangle(D2D1::RoundedRect(rowRc, 10.5f * s, 10.5f * s), rowHoverB.get());
            } else {
                winrt::com_ptr<ID2D1SolidColorBrush> calcTintB;
                ctx->CreateSolidColorBrush(
                    dark ? D2D1::ColorF(1.0f, 0.62f, 0.04f, 0.12f) : D2D1::ColorF(1.0f, 0.58f, 0.0f, 0.10f),
                    calcTintB.put());
                ctx->FillRoundedRectangle(D2D1::RoundedRect(rowRc, 10.5f * s, 10.5f * s), calcTintB.get());
            }

            // 左侧 macOS 计算器风格橙色圆角 "=" 徽标
            const float icoX = 22.0f * s;
            const float icoY = (ryDip + 6.0f) * s;
            const float icoSz = 36.0f * s;
            const D2D1_RECT_F icoRc = D2D1::RectF(icoX, icoY, icoX + icoSz, icoY + icoSz);
            winrt::com_ptr<ID2D1SolidColorBrush> calcBadgeB, selSubB;
            ctx->CreateSolidColorBrush(
                sel ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.24f) : D2D1::ColorF(1.0f, 0.58f, 0.04f, 0.94f),
                calcBadgeB.put());
            ctx->FillRoundedRectangle(D2D1::RoundedRect(icoRc, 9.0f * s, 9.0f * s), calcBadgeB.get());
            // 矢量双横等号 "="
            const float eqW = 14.0f * s;
            const float eqX0 = icoX + (icoSz - eqW) * 0.5f;
            const float eqCy = icoY + icoSz * 0.5f;
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(eqX0, eqCy - 4.2f * s, eqX0 + eqW, eqCy - 1.5f * s), 1.3f * s, 1.3f * s),
                whiteB.get());
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(eqX0, eqCy + 1.5f * s, eqX0 + eqW, eqCy + 4.2f * s), 1.3f * s, 1.3f * s),
                whiteB.get());

            if (sel) ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.86f), selSubB.put());

            const std::wstring mainTitle = L"= " + m_calcResult.displayValue;
            const std::wstring subTitle = L"实时算式计算 · " + m_calcResult.expressionPretty;
            const float textLeft = 68.0f * s;
            const float textRight = (rowRightDip - 156.0f) * s;
            if (m_rowTitleFmt) {
                ctx->DrawTextW(mainTitle.c_str(), static_cast<UINT32>(mainTitle.size()), m_rowTitleFmt.get(),
                               D2D1::RectF(textLeft, (ryDip + 5.0f) * s, textRight, (ryDip + 26.0f) * s),
                               sel ? whiteB.get() : textB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
            if (m_rowSubFmt) {
                ctx->DrawTextW(subTitle.c_str(), static_cast<UINT32>(subTitle.size()), m_rowSubFmt.get(),
                               D2D1::RectF(textLeft, (ryDip + 26.0f) * s, textRight, (ryDip + 44.0f) * s),
                               sel ? selSubB.get() : subB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }

            const float metaLeft = (rowRightDip - 152.0f) * s;
            const float metaRight = (rowRightDip - 14.0f) * s;
            const wchar_t* actTop =
                (m_mode == file_search_logic::QuickSearchMode::Clipboard) ? L"↵ 粘贴 / 复制" : L"↵ 复制结果";
            const wchar_t* actSub = L"Ctrl+↵ 复制完整算式";
            if (m_rowMetaTopFmt) {
                ctx->DrawTextW(actTop, static_cast<UINT32>(wcslen(actTop)), m_rowMetaTopFmt.get(),
                               D2D1::RectF(metaLeft, (ryDip + 6.0f) * s, metaRight, (ryDip + 25.0f) * s),
                               sel ? whiteB.get() : pinGoldB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
            if (m_rowMetaSubFmt) {
                ctx->DrawTextW(actSub, static_cast<UINT32>(wcslen(actSub)), m_rowMetaSubFmt.get(),
                               D2D1::RectF(metaLeft, (ryDip + 26.0f) * s, metaRight, (ryDip + 44.0f) * s),
                               sel ? selSubB.get() : mutedB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        };

        if (isFiles) {
            const bool showHelp =
                !hasCalc && m_query.empty() && m_fileCategory == file_search_logic::FileCategory::All;
            if (showHelp) {
                // 1:1 复刻截图 1 的居中语法帮助引导页
                if (m_helpTitleFmt) {
                    const wchar_t* title = L"输入文件名即可搜索全部磁盘，或输入算式实时计算";
                    ctx->DrawTextW(title, static_cast<UINT32>(wcslen(title)), m_helpTitleFmt.get(),
                                   D2D1::RectF(40.0f * s, 162.0f * s, (kCardW - 40.0f) * s, 190.0f * s),
                                   textB.get());
                }
                const float tableX = (kCardW - 404.0f) * 0.5f;
                for (int i = 0; i < static_cast<int>(ARRAYSIZE(kSyntaxHints)); ++i) {
                    const float rowY = 202.0f + i * 36.0f;
                    const PillRect pr{tableX, rowY, 192.0f, 28.0f, i};
                    m_helpExamplePills.push_back(pr);

                    const D2D1_RECT_F codeRc =
                        D2D1::RectF(pr.x * s, pr.y * s, (pr.x + pr.w) * s, (pr.y + pr.h) * s);
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(codeRc, 7.0f * s, 7.0f * s),
                                              (m_hoverHelpIdx == i) ? pillHoverB.get() : codeBgB.get());
                    ctx->DrawRoundedRectangle(D2D1::RoundedRect(codeRc, 7.0f * s, 7.0f * s), codeBorderB.get(),
                                              line);
                    if (m_helpCodeFmt) {
                        ctx->DrawTextW(kSyntaxHints[i].code, static_cast<UINT32>(wcslen(kSyntaxHints[i].code)),
                                       m_helpCodeFmt.get(),
                                       D2D1::RectF((pr.x + 12.0f) * s, pr.y * s, (pr.x + pr.w - 8.0f) * s,
                                                   (pr.y + pr.h) * s),
                                       textB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }
                    if (m_helpDescFmt) {
                        ctx->DrawTextW(kSyntaxHints[i].desc, static_cast<UINT32>(wcslen(kSyntaxHints[i].desc)),
                                       m_helpDescFmt.get(),
                                       D2D1::RectF((tableX + 210.0f) * s, rowY * s, (tableX + 430.0f) * s,
                                                   (rowY + 28.0f) * s),
                                       subB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }
                }
            } else if (TotalRowCount() == 0) {
                const wchar_t* emptyMsg = m_searchingFiles
                                              ? L"正在极速检索全盘文件..."
                                              : L"未找到匹配的文件或文件夹，可尝试缩短关键词或切换类型";
                if (m_helpTitleFmt) {
                    ctx->DrawTextW(emptyMsg, static_cast<UINT32>(wcslen(emptyMsg)), m_helpTitleFmt.get(),
                                   D2D1::RectF(40.0f * s, 276.0f * s, (kCardW - 40.0f) * s, 312.0f * s),
                                   subB.get());
                }
            } else {
                // 高密度文件结果列表（含顶部虚拟计算器行）
                const int total = TotalRowCount();
                const int endIdx = std::min(total, m_scrollOffset + kVisibleRows);
                const bool hasScrollbar = (total > kVisibleRows);
                const float rowRightDip = hasScrollbar ? (kCardW - 22.0f) : (kCardW - 14.0f);

                for (int idx = m_scrollOffset; idx < endIdx; ++idx) {
                    const int slot = idx - m_scrollOffset;
                    const bool sel = (idx == m_selectedIndex);
                    const bool hov = (!sel && idx == m_hoverIndex);
                    const float ryDip = kListTopY + slot * kRowH;
                    if (hasCalc && idx == 0) {
                        drawCalcRow(ryDip, rowRightDip, sel, hov);
                        continue;
                    }
                    const auto& hit = m_fileHits[static_cast<size_t>(idx - calcOff)];
                    const D2D1_RECT_F rowRc =
                        D2D1::RectF(12.0f * s, ryDip * s, rowRightDip * s, (ryDip + kRowH - 4.0f) * s);

                    if (sel) {
                        LiquidGlass::DrawVibrantSelectionRow(ctx, rowRc, 10.5f * s, false, s);
                    } else if (hov) {
                        ctx->FillRoundedRectangle(D2D1::RoundedRect(rowRc, 10.5f * s, 10.5f * s), rowHoverB.get());
                    }

                    // 图标
                    const float icoX = 22.0f * s;
                    const float icoY = (ryDip + 7.0f) * s;
                    const float icoSz = 34.0f * s;
                    if (const IconBitmap* ico = GetOrLoadFileIcon(hit)) {
                        winrt::com_ptr<ID2D1Bitmap1> bmp;
                        if (SUCCEEDED(ctx->CreateBitmap(
                                D2D1::SizeU(static_cast<UINT32>(ico->width), static_cast<UINT32>(ico->height)),
                                ico->bgra.data(), static_cast<UINT32>(ico->width) * 4, bmpProps, bmp.put())) &&
                            bmp) {
                            const D2D1_RECT_F dst = D2D1::RectF(icoX, icoY, icoX + icoSz, icoY + icoSz);
                            ctx->DrawBitmap(bmp.get(), &dst, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                        }
                    } else {
                        ctx->FillRoundedRectangle(
                            D2D1::RoundedRect(D2D1::RectF(icoX, icoY, icoX + icoSz, icoY + icoSz), 7.0f * s,
                                              7.0f * s),
                            sel ? clearBgB.get() : codeBgB.get());
                    }

                    winrt::com_ptr<ID2D1SolidColorBrush> selSubB;
                    if (sel) ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.85f), selSubB.put());

                    // 主标题（文件名）+ 副标题（父目录路径）
                    const float textLeft = 66.0f * s;
                    const float textRight = (rowRightDip - 128.0f) * s;
                    if (m_rowTitleFmt) {
                        ctx->DrawTextW(hit.name.c_str(), static_cast<UINT32>(hit.name.size()), m_rowTitleFmt.get(),
                                       D2D1::RectF(textLeft, (ryDip + 5.0f) * s, textRight, (ryDip + 26.0f) * s),
                                       sel ? whiteB.get() : textB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }
                    if (m_rowSubFmt) {
                        ctx->DrawTextW(hit.parentDir.c_str(), static_cast<UINT32>(hit.parentDir.size()),
                                       m_rowSubFmt.get(),
                                       D2D1::RectF(textLeft, (ryDip + 26.0f) * s, textRight, (ryDip + 44.0f) * s),
                                       sel ? selSubB.get() : subB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }

                    // 右侧：大小 + 智能相对修改时间（1:1 复刻截图 2 的「40.9 MB / 今天 11:07」）
                    const float metaLeft = (rowRightDip - 124.0f) * s;
                    const float metaRight = (rowRightDip - 14.0f) * s;
                    const std::wstring sizeStr =
                        hit.metaLoaded ? file_search_logic::FormatFileSizeSmart(hit.sizeBytes, hit.isDir)
                                       : (hit.isDir ? L"文件夹" : L"—");
                    const std::wstring timeStr =
                        hit.metaLoaded ? file_search_logic::FormatFileTimeSmart(hit.lastWriteUtc, nowLocal) : L"";
                    if (m_rowMetaTopFmt) {
                        ctx->DrawTextW(sizeStr.c_str(), static_cast<UINT32>(sizeStr.size()), m_rowMetaTopFmt.get(),
                                       D2D1::RectF(metaLeft, (ryDip + 6.0f) * s, metaRight, (ryDip + 25.0f) * s),
                                       sel ? whiteB.get() : subB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }
                    if (m_rowMetaSubFmt && !timeStr.empty()) {
                        ctx->DrawTextW(timeStr.c_str(), static_cast<UINT32>(timeStr.size()), m_rowMetaSubFmt.get(),
                                       D2D1::RectF(metaLeft, (ryDip + 26.0f) * s, metaRight, (ryDip + 44.0f) * s),
                                       sel ? selSubB.get() : mutedB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }
                }

                // 右侧极细滚动条指示器
                if (hasScrollbar) {
                    const float trackTop = kListTopY * s;
                    const float trackH = (kVisibleRows * kRowH - 6.0f) * s;
                    const float thumbH =
                        std::max(28.0f * s, trackH * (static_cast<float>(kVisibleRows) / static_cast<float>(total)));
                    const float maxScroll = static_cast<float>(std::max(1, total - kVisibleRows));
                    const float frac = static_cast<float>(m_scrollOffset) / maxScroll;
                    const float thumbY = trackTop + frac * (trackH - thumbH);
                    ctx->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF((kCardW - 12.0f) * s, thumbY, (kCardW - 7.5f) * s,
                                                      thumbY + thumbH),
                                          2.2f * s, 2.2f * s),
                        handleB.get());
                }
            }
        } else {
            // 剪贴板模式列表（同样置顶支持实时算式计算结果，完全贴合图 4 场景！）
            if (TotalRowCount() == 0) {
                const wchar_t* emptyMsg = m_query.empty()
                                              ? L"暂无剪贴板历史，复制文字、截图或文件后会自动收录"
                                              : L"未找到匹配的剪贴板记录";
                if (m_helpTitleFmt) {
                    ctx->DrawTextW(emptyMsg, static_cast<UINT32>(wcslen(emptyMsg)), m_helpTitleFmt.get(),
                                   D2D1::RectF(40.0f * s, 276.0f * s, (kCardW - 40.0f) * s, 312.0f * s),
                                   subB.get());
                }
            } else {
                const int total = TotalRowCount();
                const int endIdx = std::min(total, m_scrollOffset + kVisibleRows);
                const bool hasScrollbar = (total > kVisibleRows);
                const float rowRightDip = hasScrollbar ? (kCardW - 22.0f) : (kCardW - 14.0f);

                for (int idx = m_scrollOffset; idx < endIdx; ++idx) {
                    const int slot = idx - m_scrollOffset;
                    const bool sel = (idx == m_selectedIndex);
                    const bool hov = (!sel && idx == m_hoverIndex);
                    const float ryDip = kListTopY + slot * kRowH;
                    if (hasCalc && idx == 0) {
                        drawCalcRow(ryDip, rowRightDip, sel, hov);
                        continue;
                    }
                    const auto& item = m_clipHits[static_cast<size_t>(idx - calcOff)];
                    const D2D1_RECT_F rowRc =
                        D2D1::RectF(12.0f * s, ryDip * s, rowRightDip * s, (ryDip + kRowH - 4.0f) * s);

                    if (sel) {
                        LiquidGlass::DrawVibrantSelectionRow(ctx, rowRc, 10.5f * s, false, s);
                    } else if (hov) {
                        ctx->FillRoundedRectangle(D2D1::RoundedRect(rowRc, 10.5f * s, 10.5f * s), rowHoverB.get());
                    }

                    const float icoX = 22.0f * s;
                    const float icoY = (ryDip + 6.0f) * s;
                    const float icoSz = 36.0f * s;
                    const D2D1_RECT_F icoRc = D2D1::RectF(icoX, icoY, icoX + icoSz, icoY + icoSz);

                    const IconBitmap* thumb = GetOrLoadClipboardThumb(item);
                    if (thumb) {
                        winrt::com_ptr<ID2D1Bitmap1> bmp;
                        if (SUCCEEDED(ctx->CreateBitmap(
                                D2D1::SizeU(static_cast<UINT32>(thumb->width), static_cast<UINT32>(thumb->height)),
                                thumb->bgra.data(), static_cast<UINT32>(thumb->width) * 4, bmpProps, bmp.put())) &&
                            bmp) {
                            ctx->DrawBitmap(bmp.get(), &icoRc, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                        }
                    } else {
                        D2D1_COLOR_F badgeCol = D2D1::ColorF(0.28f, 0.56f, 1.0f, 0.28f);
                        const wchar_t* tagCh = L"文";
                        switch (item.category) {
                            case clipboard_logic::ClipboardCategory::Link:
                                badgeCol = D2D1::ColorF(0.18f, 0.78f, 0.88f, 0.28f);
                                tagCh = L"链";
                                break;
                            case clipboard_logic::ClipboardCategory::Image:
                                badgeCol = D2D1::ColorF(0.88f, 0.42f, 0.74f, 0.28f);
                                tagCh = L"图";
                                break;
                            case clipboard_logic::ClipboardCategory::File:
                                badgeCol = D2D1::ColorF(0.95f, 0.65f, 0.20f, 0.28f);
                                tagCh = L"档";
                                break;
                            case clipboard_logic::ClipboardCategory::Video:
                                badgeCol = D2D1::ColorF(0.62f, 0.42f, 0.98f, 0.28f);
                                tagCh = L"影";
                                break;
                            default: break;
                        }
                        if (sel) badgeCol = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.22f);
                        winrt::com_ptr<ID2D1SolidColorBrush> bCol;
                        ctx->CreateSolidColorBrush(badgeCol, bCol.put());
                        ctx->FillRoundedRectangle(D2D1::RoundedRect(icoRc, 8.5f * s, 8.5f * s), bCol.get());
                        if (m_pillFmt) {
                            ctx->DrawTextW(tagCh, 1, m_pillFmt.get(), icoRc, sel ? whiteB.get() : textB.get());
                        }
                    }

                    winrt::com_ptr<ID2D1SolidColorBrush> selSubB;
                    if (sel) ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.85f), selSubB.put());

                    std::wstring dispTitle = item.title;
                    if (item.pinned) dispTitle = L"★ " + dispTitle;
                    std::wstring dispSub = item.subtitle;
                    if (dispSub.empty()) {
                        if (!item.filePaths.empty()) dispSub = item.filePaths[0];
                        else dispSub = item.text;
                    }
                    // 单行化展示避免换行撑出单元格
                    for (wchar_t& c : dispTitle) {
                        if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
                    }
                    for (wchar_t& c : dispSub) {
                        if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
                    }

                    const float textLeft = 68.0f * s;
                    const float textRight = (rowRightDip - 128.0f) * s;
                    if (m_rowTitleFmt) {
                        ctx->DrawTextW(dispTitle.c_str(), static_cast<UINT32>(dispTitle.size()), m_rowTitleFmt.get(),
                                       D2D1::RectF(textLeft, (ryDip + 5.0f) * s, textRight, (ryDip + 26.0f) * s),
                                       sel ? whiteB.get() : textB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }
                    if (m_rowSubFmt) {
                        ctx->DrawTextW(dispSub.c_str(), static_cast<UINT32>(dispSub.size()), m_rowSubFmt.get(),
                                       D2D1::RectF(textLeft, (ryDip + 26.0f) * s, textRight, (ryDip + 44.0f) * s),
                                       sel ? selSubB.get() : subB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }

                    const float metaLeft = (rowRightDip - 124.0f) * s;
                    const float metaRight = (rowRightDip - 14.0f) * s;
                    const wchar_t* catLbl = clipboard_logic::CategoryLabel(item.category);
                    const std::wstring timeStr = FormatClipboardTimeSmart(item.timestampMs, nowLocal);
                    if (m_rowMetaTopFmt) {
                        ctx->DrawTextW(catLbl, static_cast<UINT32>(wcslen(catLbl)), m_rowMetaTopFmt.get(),
                                       D2D1::RectF(metaLeft, (ryDip + 6.0f) * s, metaRight, (ryDip + 25.0f) * s),
                                       item.pinned ? (sel ? whiteB.get() : pinGoldB.get())
                                                   : (sel ? whiteB.get() : subB.get()),
                                       D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }
                    if (m_rowMetaSubFmt && !timeStr.empty()) {
                        ctx->DrawTextW(timeStr.c_str(), static_cast<UINT32>(timeStr.size()), m_rowMetaSubFmt.get(),
                                       D2D1::RectF(metaLeft, (ryDip + 26.0f) * s, metaRight, (ryDip + 44.0f) * s),
                                       sel ? selSubB.get() : mutedB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }
                }

                if (hasScrollbar) {
                    const float trackTop = kListTopY * s;
                    const float trackH = (kVisibleRows * kRowH - 6.0f) * s;
                    const float thumbH =
                        std::max(28.0f * s, trackH * (static_cast<float>(kVisibleRows) / static_cast<float>(total)));
                    const float maxScroll = static_cast<float>(std::max(1, total - kVisibleRows));
                    const float frac = static_cast<float>(m_scrollOffset) / maxScroll;
                    const float thumbY = trackTop + frac * (trackH - thumbH);
                    ctx->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF((kCardW - 12.0f) * s, thumbY, (kCardW - 7.5f) * s,
                                                      thumbY + thumbH),
                                          2.2f * s, 2.2f * s),
                        handleB.get());
                }
            }
        }

        // 5. 底栏快捷键提示条（1:1 复刻截图底栏）
        ctx->DrawLine(D2D1::Point2F(16.0f * s, kFooterDividerY * s),
                      D2D1::Point2F((kCardW - 16.0f) * s, kFooterDividerY * s), sepB.get(), line);

        const float footCenterY = (kFooterDividerY + (kCardH - kFooterDividerY) * 0.5f) * s;
        float fx = 20.0f * s;
        IDWriteFactory* dw = m_gfx ? m_gfx->DWriteFactory() : nullptr;
        if (isFiles) {
            DrawCompactKeycap(ctx, dw, m_footerKeyFmt.get(), m_footerLblFmt.get(), fx, footCenterY, L"↵", L"打开",
                              dark, s, textB.get(), subB.get());
            DrawCompactKeycap(ctx, dw, m_footerKeyFmt.get(), m_footerLblFmt.get(), fx, footCenterY, L"Ctrl ↵",
                              L"打开位置", dark, s, textB.get(), subB.get());
            DrawCompactKeycap(ctx, dw, m_footerKeyFmt.get(), m_footerLblFmt.get(), fx, footCenterY, L"Ctrl C",
                              L"复制路径", dark, s, textB.get(), subB.get());
            DrawCompactKeycap(ctx, dw, m_footerKeyFmt.get(), m_footerLblFmt.get(), fx, footCenterY, L"Tab",
                              L"切换类型", dark, s, textB.get(), subB.get());
            DrawCompactKeycap(ctx, dw, m_footerKeyFmt.get(), m_footerLblFmt.get(), fx, footCenterY, L"Shift Tab",
                              L"剪贴板", dark, s, textB.get(), subB.get());
            DrawCompactKeycap(ctx, dw, m_footerKeyFmt.get(), m_footerLblFmt.get(), fx, footCenterY, L"Esc", L"关闭",
                              dark, s, textB.get(), subB.get());
        } else {
            DrawCompactKeycap(ctx, dw, m_footerKeyFmt.get(), m_footerLblFmt.get(), fx, footCenterY, L"↵",
                              L"直接粘贴", dark, s, textB.get(), subB.get());
            DrawCompactKeycap(ctx, dw, m_footerKeyFmt.get(), m_footerLblFmt.get(), fx, footCenterY, L"Ctrl C",
                              L"仅复制", dark, s, textB.get(), subB.get());
            DrawCompactKeycap(ctx, dw, m_footerKeyFmt.get(), m_footerLblFmt.get(), fx, footCenterY, L"Ctrl P",
                              L"置顶", dark, s, textB.get(), subB.get());
            DrawCompactKeycap(ctx, dw, m_footerKeyFmt.get(), m_footerLblFmt.get(), fx, footCenterY, L"Tab",
                              L"切换类型", dark, s, textB.get(), subB.get());
            DrawCompactKeycap(ctx, dw, m_footerKeyFmt.get(), m_footerLblFmt.get(), fx, footCenterY, L"Shift Tab",
                              L"文件", dark, s, textB.get(), subB.get());
            DrawCompactKeycap(ctx, dw, m_footerKeyFmt.get(), m_footerLblFmt.get(), fx, footCenterY, L"Esc", L"关闭",
                              dark, s, textB.get(), subB.get());
        }

        // 右下角智能场景识别 / 轻提示标签
        const bool hasToast = !m_toastMessage.empty() && GetTickCount64() < m_toastExpireMs;
        const std::wstring& rightHint = hasToast ? m_toastMessage : m_contextReasonLabel;
        if (!rightHint.empty() && m_statusFmt) {
            ctx->DrawTextW(rightHint.c_str(), static_cast<UINT32>(rightHint.size()), m_statusFmt.get(),
                           D2D1::RectF((kCardW - 210.0f) * s, footCenterY - 10.0f * s, (kCardW - 20.0f) * s,
                                       footCenterY + 10.0f * s),
                           hasToast ? greenDotB.get() : mutedB.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    });
}

void QuickSearchWindow::ExecuteSelectedFile(int index, bool revealInExplorer) {
    if (index < 0 || static_cast<size_t>(index) >= m_fileHits.size()) return;
    const std::wstring path = m_fileHits[static_cast<size_t>(index)].fullPath;
    Hide();
    if (revealInExplorer) {
        const std::wstring args = L"/select,\"" + path + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    } else {
        ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

void QuickSearchWindow::CopySelectedFilePath(int index) {
    if (index < 0 || static_cast<size_t>(index) >= m_fileHits.size()) return;
    if (CopyUnicodeText(m_hwnd, m_fileHits[static_cast<size_t>(index)].fullPath)) {
        SetToast(L"已复制完整路径");
    }
}

void QuickSearchWindow::CopySelectedFileObject(int index) {
    if (index < 0 || static_cast<size_t>(index) >= m_fileHits.size()) return;
    if (CopySingleFileToClipboardDrop(m_hwnd, m_fileHits[static_cast<size_t>(index)].fullPath)) {
        SetToast(L"已复制文件到剪贴板");
    }
}

void QuickSearchWindow::ExecuteSelectedClipboard(int index, bool autoPaste) {
    if (!m_clipboard || index < 0 || static_cast<size_t>(index) >= m_clipHits.size()) return;
    const std::wstring id = m_clipHits[static_cast<size_t>(index)].id;
    const HWND pasteTarget = m_previousForegroundHwnd;
    if (!m_clipboard->CopyItemToClipboard(id)) return;

    Hide();
    if (autoPaste && pasteTarget && IsWindow(pasteTarget)) {
        m_pendingPasteTarget = pasteTarget;
        SetForegroundWindow(pasteTarget);
        SetTimer(m_hwnd, kTimerAutoPaste, 55, nullptr);
    }
}

void QuickSearchWindow::PerformDeferredAutoPaste() {
    KillTimer(m_hwnd, kTimerAutoPaste);
    HWND target = m_pendingPasteTarget;
    m_pendingPasteTarget = nullptr;
    if (!target || !IsWindow(target)) return;

    if (m_callbacks.onBeforeSyntheticPaste) {
        m_callbacks.onBeforeSyntheticPaste();
    }

    if (GetForegroundWindow() != target) {
        SetForegroundWindow(target);
    }

    // 释放可能残留的修饰键，再发送干净的 Ctrl+V
    std::vector<INPUT> seq;
    seq.reserve(8);
    auto pushKey = [&](WORD vk, DWORD flags) {
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wVk = vk;
        in.ki.dwFlags = flags;
        seq.push_back(in);
    };
    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) pushKey(VK_SHIFT, KEYEVENTF_KEYUP);
    if (GetAsyncKeyState(VK_MENU) & 0x8000) pushKey(VK_MENU, KEYEVENTF_KEYUP);
    if (GetAsyncKeyState(VK_LWIN) & 0x8000) pushKey(VK_LWIN, KEYEVENTF_KEYUP);
    if (GetAsyncKeyState(VK_RWIN) & 0x8000) pushKey(VK_RWIN, KEYEVENTF_KEYUP);

    pushKey(VK_CONTROL, 0);
    pushKey('V', 0);
    pushKey('V', KEYEVENTF_KEYUP);
    pushKey(VK_CONTROL, KEYEVENTF_KEYUP);
    SendInput(static_cast<UINT>(seq.size()), seq.data(), sizeof(INPUT));
}

void QuickSearchWindow::ShowFileContextMenu(int index, POINT screenPt) {
    if (index < 0 || static_cast<size_t>(index) >= m_fileHits.size()) return;
    m_selectedIndex = index;
    Redraw();

    std::vector<ContextMenuItem> items = {
        {kCtxOpenFile, L"打开", true, false, false, false},
        {kCtxRevealFolder, L"打开所在文件夹", true, false, false, false},
        ContextMenuItem::Separator(),
        {kCtxCopyPath, L"复制完整路径", true, false, false, false},
        {kCtxCopyFileDrop, L"复制文件（可直接在微信/文件夹粘贴）", true, false, false, false},
    };
    m_suppressDeactivate = true;
    m_ctxMenu.Show(screenPt.x, screenPt.y, items, m_theme, m_dpiScale, [this, index](int cmdId) {
        m_suppressDeactivate = false;
        if (cmdId == kCtxOpenFile) ExecuteSelectedFile(index, false);
        else if (cmdId == kCtxRevealFolder) ExecuteSelectedFile(index, true);
        else if (cmdId == kCtxCopyPath) CopySelectedFilePath(index);
        else if (cmdId == kCtxCopyFileDrop) CopySelectedFileObject(index);
        if (m_visible && m_hwnd) {
            SetForegroundWindow(m_hwnd);
            SetFocus(m_hwnd);
        }
    });
}

LRESULT CALLBACK QuickSearchWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    QuickSearchWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<QuickSearchWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<QuickSearchWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->HandleMessage(hwnd, msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT QuickSearchWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto scheduleSearch = [&]() {
        m_selectedIndex = 0;
        m_scrollOffset = 0;
        m_caretBlinkOn = true;
        UpdateCalcResult();
        SetTimer(hwnd, kTimerCaret, 520, nullptr);
        if (m_mode == file_search_logic::QuickSearchMode::Clipboard) {
            RebuildClipboardResults();
            Redraw();
        } else {
            // 25ms 极短防抖：连续打字只跑最新一次全盘扫描，体验依然零延迟
            SetTimer(hwnd, kTimerSearchDebounce, 25, nullptr);
            Redraw();
        }
        SyncImePos();
    };

    switch (msg) {
        case WM_ERASEBKGND: return 1;

        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE && m_visible && !m_suppressDeactivate) {
                Hide();
            }
            return 0;

        case WM_TIMER:
            if (wParam == kTimerCaret) {
                if (m_visible) {
                    m_caretBlinkOn = !m_caretBlinkOn;
                    Redraw();
                }
                return 0;
            }
            if (wParam == kTimerSearchDebounce) {
                KillTimer(hwnd, kTimerSearchDebounce);
                if (m_visible) {
                    TriggerSearchNow();
                    Redraw();
                }
                return 0;
            }
            if (wParam == kTimerToastHide) {
                KillTimer(hwnd, kTimerToastHide);
                m_toastMessage.clear();
                if (m_visible) Redraw();
                return 0;
            }
            if (wParam == kTimerAutoPaste) {
                PerformDeferredAutoPaste();
                return 0;
            }
            if (wParam == kTimerStatusThrottle) {
                KillTimer(hwnd, kTimerStatusThrottle);
                if (m_visible) Redraw();
                return 0;
            }
            break;

        case kMsgSearchResults: {
            std::vector<FileSearchHit> arrived;
            uint64_t gen = 0;
            {
                std::lock_guard<std::mutex> lock(m_pendingResultMutex);
                if (!m_hasPendingFileHits) return 0;
                gen = m_pendingResultGen;
                arrived = std::move(m_pendingFileHits);
                m_hasPendingFileHits = false;
            }
            if (gen == m_activeQueryGen && m_visible &&
                m_mode == file_search_logic::QuickSearchMode::Files) {
                m_fileHits = std::move(arrived);
                m_searchingFiles = false;
                const int cnt = TotalRowCount();
                m_selectedIndex = (cnt > 0) ? std::clamp(m_selectedIndex, 0, cnt - 1) : 0;
                EnsureSelectionVisible();
                Redraw();
            }
            return 0;
        }

        case kMsgIndexStatus: {
            if (m_visible) {
                // 合并高频索引进度更新，每 250ms 最多刷一次状态计数
                SetTimer(hwnd, kTimerStatusThrottle, 250, nullptr);
            }
            return 0;
        }

        case WM_IME_STARTCOMPOSITION:
            SyncImePos();
            return 0;

        case WM_IME_COMPOSITION: {
            if (HIMC himc = ImmGetContext(hwnd)) {
                if (lParam & GCS_RESULTSTR) {
                    const LONG bytes = ImmGetCompositionStringW(himc, GCS_RESULTSTR, nullptr, 0);
                    if (bytes > 0) {
                        std::wstring committed(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
                        ImmGetCompositionStringW(himc, GCS_RESULTSTR, committed.data(), static_cast<DWORD>(bytes));
                        m_editState.imeComp.clear();
                        if (text_edit::InsertText(m_query, m_editState, committed, 128)) {
                            scheduleSearch();
                        }
                    }
                } else if (lParam & GCS_COMPSTR) {
                    const LONG bytes = ImmGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0);
                    if (bytes > 0) {
                        std::wstring comp(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
                        ImmGetCompositionStringW(himc, GCS_COMPSTR, comp.data(), static_cast<DWORD>(bytes));
                        m_editState.imeComp = std::move(comp);
                    } else {
                        m_editState.imeComp.clear();
                    }
                    m_caretBlinkOn = true;
                    Redraw();
                    SyncImePos();
                }
                ImmReleaseContext(hwnd, himc);
            }
            return 0;
        }

        case WM_IME_ENDCOMPOSITION:
            if (!m_editState.imeComp.empty()) {
                m_editState.imeComp.clear();
                Redraw();
            }
            return 0;

        case WM_KEYDOWN: {
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

            if (wParam == VK_ESCAPE) {
                if (!m_query.empty()) {
                    m_query.clear();
                    m_editState.ResetToEnd(0);
                    scheduleSearch();
                } else {
                    Hide();
                }
                return 0;
            }
            if (wParam == VK_TAB) {
                if (shift || ctrl) {
                    SwitchMode(m_mode == file_search_logic::QuickSearchMode::Files
                                   ? file_search_logic::QuickSearchMode::Clipboard
                                   : file_search_logic::QuickSearchMode::Files);
                } else if (m_mode == file_search_logic::QuickSearchMode::Files) {
                    const int next = (static_cast<int>(m_fileCategory) + 1) % file_search_logic::kFileCategoryCount;
                    m_fileCategory = static_cast<file_search_logic::FileCategory>(next);
                    m_selectedIndex = 0;
                    m_scrollOffset = 0;
                    TriggerSearchNow();
                    Redraw();
                } else {
                    const int next = (static_cast<int>(m_clipCategory) + 1) % 6;
                    m_clipCategory = static_cast<clipboard_logic::ClipboardCategory>(next);
                    m_selectedIndex = 0;
                    m_scrollOffset = 0;
                    RebuildClipboardResults();
                    Redraw();
                }
                return 0;
            }
            if (ctrl && wParam == 'A') {
                text_edit::SelectAll(m_query, m_editState);
                m_caretBlinkOn = true;
                Redraw();
                return 0;
            }
            if (ctrl && wParam == 'C') {
                if (m_editState.HasSelection()) {
                    const std::wstring sel = text_edit::GetSelectedText(m_query, m_editState);
                    if (!sel.empty()) CopyUnicodeText(hwnd, sel);
                } else if (HasCalcRow() && m_selectedIndex == 0) {
                    ExecuteCalcResult(false, false);
                } else if (m_mode == file_search_logic::QuickSearchMode::Files) {
                    const int fileIdx = m_selectedIndex - (HasCalcRow() ? 1 : 0);
                    CopySelectedFilePath(fileIdx);
                } else if (m_clipboard) {
                    const int clipIdx = m_selectedIndex - (HasCalcRow() ? 1 : 0);
                    if (clipIdx >= 0 && static_cast<size_t>(clipIdx) < m_clipHits.size()) {
                        if (m_clipboard->CopyItemToClipboard(m_clipHits[static_cast<size_t>(clipIdx)].id)) {
                            SetToast(L"已复制到剪贴板");
                        }
                    }
                }
                return 0;
            }
            if (ctrl && wParam == 'X' && m_editState.HasSelection()) {
                const std::wstring sel = text_edit::GetSelectedText(m_query, m_editState);
                if (!sel.empty()) CopyUnicodeText(hwnd, sel);
                if (text_edit::DeleteSelection(m_query, m_editState)) scheduleSearch();
                return 0;
            }
            if (ctrl && wParam == 'V') {
                if (OpenClipboard(hwnd)) {
                    std::wstring piece;
                    if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
                        if (const auto* wtxt = static_cast<const wchar_t*>(GlobalLock(hData))) {
                            for (size_t i = 0; wtxt[i] && piece.size() < 128; ++i) {
                                if (wtxt[i] >= 32 && wtxt[i] != L'\r' && wtxt[i] != L'\n') piece.push_back(wtxt[i]);
                            }
                            GlobalUnlock(hData);
                        }
                    }
                    CloseClipboard();
                    if (!piece.empty() && text_edit::InsertText(m_query, m_editState, piece, 128)) {
                        scheduleSearch();
                    }
                }
                return 0;
            }
            if (ctrl && wParam == 'P' && m_mode == file_search_logic::QuickSearchMode::Clipboard && m_clipboard) {
                if (m_selectedIndex >= 0 && static_cast<size_t>(m_selectedIndex) < m_clipHits.size()) {
                    const auto& it = m_clipHits[static_cast<size_t>(m_selectedIndex)];
                    const bool willPin = !it.pinned;
                    m_clipboard->TogglePin(it.id);
                    RebuildClipboardResults();
                    SetToast(willPin ? L"已置顶该条剪贴板记录" : L"已取消置顶");
                }
                return 0;
            }
            if (wParam == VK_LEFT) {
                text_edit::MoveLeft(m_query, m_editState, shift);
                m_caretBlinkOn = true;
                Redraw();
                SyncImePos();
                return 0;
            }
            if (wParam == VK_RIGHT) {
                text_edit::MoveRight(m_query, m_editState, shift);
                m_caretBlinkOn = true;
                Redraw();
                SyncImePos();
                return 0;
            }
            if (wParam == VK_HOME) {
                text_edit::MoveHome(m_query, m_editState, shift, false);
                m_caretBlinkOn = true;
                Redraw();
                SyncImePos();
                return 0;
            }
            if (wParam == VK_END) {
                text_edit::MoveEnd(m_query, m_editState, shift, false);
                m_caretBlinkOn = true;
                Redraw();
                SyncImePos();
                return 0;
            }
            if (wParam == VK_DELETE) {
                if (m_mode == file_search_logic::QuickSearchMode::Clipboard && m_query.empty() && m_clipboard &&
                    m_selectedIndex >= 0 && static_cast<size_t>(m_selectedIndex) < m_clipHits.size()) {
                    m_clipboard->RemoveItem(m_clipHits[static_cast<size_t>(m_selectedIndex)].id);
                    RebuildClipboardResults();
                    SetToast(L"已删除该条剪贴板记录");
                } else if (text_edit::DeleteForward(m_query, m_editState)) {
                    scheduleSearch();
                }
                return 0;
            }
            if (wParam == VK_BACK && !m_query.empty()) {
                if (text_edit::Backspace(m_query, m_editState)) {
                    scheduleSearch();
                }
                return 0;
            }

            const int total = TotalRowCount();
            if (wParam == VK_DOWN && total > 0) {
                m_selectedIndex = (m_selectedIndex + 1) % total;
                EnsureSelectionVisible();
                Redraw();
                return 0;
            }
            if (wParam == VK_UP && total > 0) {
                m_selectedIndex = (m_selectedIndex - 1 + total) % total;
                EnsureSelectionVisible();
                Redraw();
                return 0;
            }
            if (wParam == VK_NEXT && total > 0) {
                m_selectedIndex = std::min(total - 1, m_selectedIndex + kVisibleRows);
                EnsureSelectionVisible();
                Redraw();
                return 0;
            }
            if (wParam == VK_PRIOR && total > 0) {
                m_selectedIndex = std::max(0, m_selectedIndex - kVisibleRows);
                EnsureSelectionVisible();
                Redraw();
                return 0;
            }
            if (wParam == VK_RETURN && total > 0) {
                const int calcOff = HasCalcRow() ? 1 : 0;
                if (HasCalcRow() && m_selectedIndex == 0) {
                    ExecuteCalcResult(ctrl, !ctrl);
                } else if (m_mode == file_search_logic::QuickSearchMode::Files) {
                    ExecuteSelectedFile(m_selectedIndex - calcOff, ctrl);
                } else if (ctrl && m_clipboard && m_selectedIndex >= calcOff &&
                           static_cast<size_t>(m_selectedIndex - calcOff) < m_clipHits.size()) {
                    const std::wstring id = m_clipHits[static_cast<size_t>(m_selectedIndex - calcOff)].id;
                    Hide();
                    m_clipboard->OpenItem(id);
                } else {
                    ExecuteSelectedClipboard(m_selectedIndex - calcOff, true);
                }
                return 0;
            }
            break;
        }

        case WM_CHAR: {
            const wchar_t ch = static_cast<wchar_t>(wParam);
            if (ch >= 32 && ch != 127) {
                m_editState.imeComp.clear();
                if (text_edit::InsertText(m_query, m_editState, std::wstring(1, ch), 128)) {
                    scheduleSearch();
                }
            }
            return 0;
        }

        case WM_MOUSEWHEEL: {
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            const int total = TotalRowCount();
            if (total > kVisibleRows) {
                const int step = (delta > 0) ? -2 : 2;
                const int next = std::clamp(m_scrollOffset + step, 0, total - kVisibleRows);
                if (next != m_scrollOffset) {
                    m_scrollOffset = next;
                    Redraw();
                }
            }
            return 0;
        }

        case WM_LBUTTONDOWN: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;

            // 搜索输入框光标定位/框选
            const float inputRightDip = kCardW - 228.0f;
            if (ly >= kSearchTop && ly <= kSearchBottom && lx >= 50.0f && lx <= inputRightDip - 28.0f) {
                IDWriteTextFormat* editFmt = m_inputEditFmt ? m_inputEditFmt.get() : m_inputFmt.get();
                if (editFmt && m_gfx && m_gfx->DWriteFactory()) {
                    const float relX = std::max(0.0f, (lx - 54.0f) * m_dpiScale + m_editState.scrollX);
                    const size_t idx = text_edit::HitTestCaretIndex(
                        m_gfx->DWriteFactory(), editFmt, m_query, (inputRightDip - 82.0f) * m_dpiScale,
                        (kSearchBottom - kSearchTop) * m_dpiScale, relX, 22.0f * m_dpiScale, false);
                    m_editState.caret = idx;
                    if ((GetKeyState(VK_SHIFT) & 0x8000) == 0) m_editState.anchor = idx;
                    m_selectingQuery = true;
                    m_caretBlinkOn = true;
                    SetTimer(hwnd, kTimerCaret, 520, nullptr);
                    SetCapture(hwnd);
                    Redraw();
                    SyncImePos();
                }
                return 0;
            }

            // 顶部拖拽条或右上状态区可拖动移动面板
            if (ly >= 0.0f && ly <= kSearchBottom && (ly <= 14.0f || lx >= inputRightDip)) {
                m_draggingWindow = true;
                GetCursorPos(&m_dragStartScreen);
                RECT wr{};
                GetWindowRect(hwnd, &wr);
                m_dragWinOrigin = {wr.left, wr.top};
                SetCapture(hwnd);
                return 0;
            }
            return 0;
        }

        case WM_MOUSEMOVE: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;

            if (m_draggingWindow) {
                POINT cur{};
                GetCursorPos(&cur);
                SetWindowPos(hwnd, HWND_TOPMOST, m_dragWinOrigin.x + (cur.x - m_dragStartScreen.x),
                             m_dragWinOrigin.y + (cur.y - m_dragStartScreen.y), 0, 0,
                             SWP_NOSIZE | SWP_NOACTIVATE);
                return 0;
            }
            if (m_selectingQuery) {
                const float inputRightDip = kCardW - 228.0f;
                IDWriteTextFormat* editFmt = m_inputEditFmt ? m_inputEditFmt.get() : m_inputFmt.get();
                if (editFmt && m_gfx && m_gfx->DWriteFactory()) {
                    const float relX = std::max(0.0f, (lx - 54.0f) * m_dpiScale + m_editState.scrollX);
                    m_editState.caret = text_edit::HitTestCaretIndex(
                        m_gfx->DWriteFactory(), editFmt, m_query, (inputRightDip - 82.0f) * m_dpiScale,
                        (kSearchBottom - kSearchTop) * m_dpiScale, relX, 22.0f * m_dpiScale, false);
                    m_caretBlinkOn = true;
                    Redraw();
                }
                return 0;
            }

            const float inputRightDip = kCardW - 228.0f;
            if (ly >= kSearchTop && ly <= kSearchBottom && lx >= 50.0f && lx <= inputRightDip - 28.0f) {
                SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
            } else {
                SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            }

            int nextPill = -1;
            for (const auto& pr : m_categoryPills) {
                if (PointInRect(lx, ly, pr.x, pr.y, pr.w, pr.h)) {
                    nextPill = pr.id;
                    break;
                }
            }
            int nextModeBtn = -1;
            if (PointInRect(lx, ly, m_modeFilePill.x, m_modeFilePill.y, m_modeFilePill.w, m_modeFilePill.h)) {
                nextModeBtn = 0;
            } else if (PointInRect(lx, ly, m_modeClipPill.x, m_modeClipPill.y, m_modeClipPill.w, m_modeClipPill.h)) {
                nextModeBtn = 1;
            }
            int nextHelp = -1;
            for (const auto& pr : m_helpExamplePills) {
                if (PointInRect(lx, ly, pr.x, pr.y, pr.w, pr.h)) {
                    nextHelp = pr.id;
                    break;
                }
            }

            int nextHoverRow = -1;
            if (ly >= kListTopY && ly < kFooterDividerY) {
                const int slot = static_cast<int>((ly - kListTopY) / kRowH);
                const int idx = m_scrollOffset + slot;
                const int total = TotalRowCount();
                if (slot >= 0 && slot < kVisibleRows && idx >= 0 && idx < total) {
                    nextHoverRow = idx;
                }
            }

            if (nextPill != m_hoverPillId || nextModeBtn != m_hoverModeBtn || nextHelp != m_hoverHelpIdx ||
                nextHoverRow != m_hoverIndex) {
                m_hoverPillId = nextPill;
                m_hoverModeBtn = nextModeBtn;
                m_hoverHelpIdx = nextHelp;
                m_hoverIndex = nextHoverRow;
                Redraw();
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (m_draggingWindow) {
                m_draggingWindow = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                return 0;
            }
            if (m_selectingQuery) {
                m_selectingQuery = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                return 0;
            }

            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;

            // 清空按钮
            const float inputRightDip = kCardW - 228.0f;
            if (!m_query.empty() && PointInRect(lx, ly, inputRightDip - 26.0f, 24.0f, 24.0f, 26.0f)) {
                m_query.clear();
                m_editState.ResetToEnd(0);
                scheduleSearch();
                return 0;
            }

            // 模式切换分段胶囊
            if (PointInRect(lx, ly, m_modeFilePill.x, m_modeFilePill.y, m_modeFilePill.w, m_modeFilePill.h)) {
                SwitchMode(file_search_logic::QuickSearchMode::Files);
                return 0;
            }
            if (PointInRect(lx, ly, m_modeClipPill.x, m_modeClipPill.y, m_modeClipPill.w, m_modeClipPill.h)) {
                SwitchMode(file_search_logic::QuickSearchMode::Clipboard);
                return 0;
            }

            // 分类胶囊点击
            for (const auto& pr : m_categoryPills) {
                if (PointInRect(lx, ly, pr.x, pr.y, pr.w, pr.h)) {
                    if (m_mode == file_search_logic::QuickSearchMode::Files) {
                        m_fileCategory = static_cast<file_search_logic::FileCategory>(pr.id);
                    } else {
                        m_clipCategory = static_cast<clipboard_logic::ClipboardCategory>(pr.id);
                    }
                    m_selectedIndex = 0;
                    m_scrollOffset = 0;
                    TriggerSearchNow();
                    Redraw();
                    return 0;
                }
            }

            // 语法示例点击快速填入试用
            for (const auto& pr : m_helpExamplePills) {
                if (PointInRect(lx, ly, pr.x, pr.y, pr.w, pr.h) && pr.id >= 0 &&
                    pr.id < static_cast<int>(ARRAYSIZE(kSyntaxHints))) {
                    m_query = kSyntaxHints[pr.id].code;
                    m_editState.ResetToEnd(m_query.size());
                    scheduleSearch();
                    return 0;
                }
            }

            // 列表项点击直接复制计算结果/打开文件/粘贴剪贴板
            if (ly >= kListTopY && ly < kFooterDividerY) {
                const int slot = static_cast<int>((ly - kListTopY) / kRowH);
                const int idx = m_scrollOffset + slot;
                const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                const int calcOff = HasCalcRow() ? 1 : 0;
                if (HasCalcRow() && idx == 0) {
                    ExecuteCalcResult(ctrl, !ctrl);
                } else if (m_mode == file_search_logic::QuickSearchMode::Files) {
                    const int fileIdx = idx - calcOff;
                    if (fileIdx >= 0 && static_cast<size_t>(fileIdx) < m_fileHits.size()) {
                        ExecuteSelectedFile(fileIdx, ctrl);
                    }
                } else {
                    const int clipIdx = idx - calcOff;
                    if (clipIdx >= 0 && static_cast<size_t>(clipIdx) < m_clipHits.size()) {
                        ExecuteSelectedClipboard(clipIdx, !ctrl);
                    }
                }
            }
            return 0;
        }

        case WM_RBUTTONUP: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            if (m_mode == file_search_logic::QuickSearchMode::Files && ly >= kListTopY && ly < kFooterDividerY) {
                const int slot = static_cast<int>((ly - kListTopY) / kRowH);
                const int idx = m_scrollOffset + slot;
                const int calcOff = HasCalcRow() ? 1 : 0;
                const int fileIdx = idx - calcOff;
                if (fileIdx >= 0 && static_cast<size_t>(fileIdx) < m_fileHits.size()) {
                    POINT pt{};
                    GetCursorPos(&pt);
                    ShowFileContextMenu(fileIdx, pt);
                }
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
