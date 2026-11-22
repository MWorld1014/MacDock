#include "pch.h"

#include "core/MathUtil.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"
#include "ui/NotificationCenterWindow.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kNotifClass[] = L"MacDockNotificationCenter";
constexpr wchar_t kBannerClass[] = L"MacDockNotificationBanner";
constexpr float kPanelW = 352.0f;
constexpr float kPanelH = 640.0f;
constexpr float kShadowPad = 14.0f;
constexpr float kBannerW = 334.0f;
constexpr float kBannerH = 86.0f;
constexpr float kBannerPad = 12.0f;

constexpr UINT_PTR kTimerTick = 201;
constexpr UINT_PTR kTimerBannerAutoHide = 202;
constexpr UINT_PTR kTimerBannerAnim = 203;

int DaysInMonth(int y, int m) {
    static const int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int d = kDays[std::clamp(m - 1, 0, 11)];
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0))) d = 29;
    return d;
}

int FirstWeekdayOfMonth(int y, int m) {
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) y -= 1;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + 1) % 7;
}

void DrawRingGauge(ID2D1DeviceContext* ctx, float cx, float cy, float radius, float stroke, float pct,
                   ID2D1SolidColorBrush* trackBrush, ID2D1SolidColorBrush* fillBrush) {
    ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius), trackBrush, stroke);
    const int segs = 36;
    const float clamped = mathx::Clamp(pct / 100.0f, 0.0f, 1.0f);
    const int activeSegs = static_cast<int>(std::lround(segs * clamped));
    for (int i = 0; i < activeSegs; ++i) {
        const float a0 = -mathx::kPi * 0.5f + (2.0f * mathx::kPi * static_cast<float>(i)) / segs;
        const float a1 = -mathx::kPi * 0.5f + (2.0f * mathx::kPi * static_cast<float>(i + 1)) / segs;
        ctx->DrawLine(D2D1::Point2F(cx + std::cos(a0) * radius, cy + std::sin(a0) * radius),
                      D2D1::Point2F(cx + std::cos(a1) * radius, cy + std::sin(a1) * radius), fillBrush,
                      stroke);
    }
}

}  // namespace

NotificationCenterWindow::~NotificationCenterWindow() {
    if (m_bannerHwnd) {
        KillTimer(m_bannerHwnd, kTimerBannerAutoHide);
        DestroyWindow(m_bannerHwnd);
    }
    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerTick);
        DestroyWindow(m_hwnd);
    }
}

void NotificationCenterWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                          NotificationFeed& feed, NoteChangedCallback onNoteChanged,
                                          BannerClickCallback onBannerClicked) {
    m_feed = &feed;
    m_onNoteChanged = std::move(onNoteChanged);
    m_onBannerClicked = std::move(onBannerClicked);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &NotificationCenterWindow::WndProc;
    wc.lpszClassName = kNotifClass;
    RegisterClassExW(&wc);

    wc.lpfnWndProc = &NotificationCenterWindow::BannerWndProc;
    wc.lpszClassName = kBannerClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kNotifClass,
                             L"MacDockNotificationCenter", WS_POPUP, 0, 0, 380, 670, nullptr, nullptr, hInst,
                             this);
    if (m_hwnd) {
        const BOOL enableBackdrop = TRUE;
        DwmSetWindowAttribute(m_hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
        m_glass.Attach(m_hwnd, host, gfx, true);
    }

    m_bannerHwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, kBannerClass,
        L"MacDockNotificationBanner", WS_POPUP, 0, 0, 360, 112, nullptr, nullptr, hInst, this);
    if (m_bannerHwnd) {
        const BOOL enableBackdrop = TRUE;
        DwmSetWindowAttribute(m_bannerHwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop,
                              sizeof(enableBackdrop));
        m_bannerGlass.Attach(m_bannerHwnd, host, gfx, true);
    }
}

void NotificationCenterWindow::RefreshNotifications() {
    if (!m_feed) return;
    m_feed->RequestRefresh();
    m_items = m_feed->Items();
    const float maxScroll = std::max(0.0f, static_cast<float>(m_items.size()) * 90.0f - 450.0f);
    m_scrollDip = mathx::Clamp(m_scrollDip, 0.0f, maxScroll);
}

void NotificationCenterWindow::Toggle(const std::wstring& quickNote, HMONITOR monitor, float dpiScale,
                                      const Theme& theme) {
    if (m_visible) {
        Hide();
        return;
    }
    Show(quickNote, monitor, dpiScale, theme);
}

void NotificationCenterWindow::Show(const std::wstring& quickNote, HMONITOR monitor, float dpiScale,
                                    const Theme& theme) {
    if (!m_hwnd) return;
    HideBanner();

    m_note = quickNote;
    m_theme = theme;
    m_dpiScale = std::max(1.0f, dpiScale);
    m_editingNote = false;
    m_hasDetail = false;
    m_hoverCard = -1;
    m_hoverClose = false;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    m_calYear = st.wYear;
    m_calMonth = st.wMonth;
    m_metrics = m_metricsSampler.SampleMetrics();
    RefreshNotifications();

    m_glass.ConfigureCard(kPanelW, kPanelH, kShadowPad, 22.0f, m_dpiScale, m_theme, 30.0f,
                          m_theme.dark ? 0.36f : 0.48f);
    m_bigClockFmt =
        m_glass.CreateTextFormat(28.0f, DWRITE_FONT_WEIGHT_LIGHT, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    m_titleFmt = m_glass.CreateTextFormat(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_bodyFmt = m_glass.CreateTextFormat(12.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    if (m_bodyFmt) {
        m_bodyFmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        m_bodyFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    }
    m_centerFmt = m_glass.CreateTextFormat(11.5f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    m_smallFmt = m_glass.CreateTextFormat(10.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    m_smallLeadFmt =
        m_glass.CreateTextFormat(10.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);

    HMONITOR mon = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    const int padPx = static_cast<int>(m_glass.ShadowPadPx());
    const int left =
        mi.rcMonitor.right - m_glass.WindowWidthPx() + padPx - static_cast<int>(10.0f * m_dpiScale);
    const int top = mi.rcMonitor.top + static_cast<int>(34.0f * m_dpiScale) - padPx;

    Redraw();
    SetWindowPos(m_hwnd, HWND_TOPMOST, left, top, m_glass.WindowWidthPx(), m_glass.WindowHeightPx(),
                 SWP_SHOWWINDOW);
    SetForegroundWindow(m_hwnd);
    SetTimer(m_hwnd, kTimerTick, 1500, nullptr);
    m_visible = true;
}

void NotificationCenterWindow::Hide() {
    if (!m_visible) return;
    m_visible = false;
    m_editingNote = false;
    m_hasDetail = false;
    KillTimer(m_hwnd, kTimerTick);
    ShowWindow(m_hwnd, SW_HIDE);
    m_glass.ReleaseSurfaces();
}

void NotificationCenterWindow::SyncQuickNote(const std::wstring& quickNote) {
    m_note = quickNote;
    if (m_visible && m_activeTab == 1) Redraw();
}

void NotificationCenterWindow::ShowBanner(const SystemNotificationItem& item, HMONITOR monitor, float dpiScale,
                                          const Theme& theme) {
    if (!m_bannerHwnd || m_visible) return;
    m_bannerItem = item;
    m_theme = theme;
    m_dpiScale = std::max(1.0f, dpiScale);
    m_bannerHoverClose = false;
    m_bannerPointerOver = false;

    // iOS 26 / macOS Tahoe 右上角菜单栏正下方液态玻璃弹性通知横幅
    m_bannerGlass.ConfigureCard(kBannerW, kBannerH, kBannerPad, 20.0f, m_dpiScale, m_theme, 30.0f,
                                m_theme.dark ? 0.40f : 0.54f);
    m_bannerTitleFmt =
        m_bannerGlass.CreateTextFormat(12.6f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_bannerBodyFmt =
        m_bannerGlass.CreateTextFormat(11.4f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);

    HMONITOR mon = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    const int padPx = static_cast<int>(m_bannerGlass.ShadowPadPx());
    m_bannerTargetLeftPx =
        mi.rcMonitor.right - m_bannerGlass.WindowWidthPx() + padPx - static_cast<int>(12.0f * m_dpiScale);
    m_bannerTargetTopPx = mi.rcMonitor.top + static_cast<int>(34.0f * m_dpiScale) - padPx;

    m_bannerSlide.Snap(0.0f);
    m_bannerSlide.target = 1.0f;

    RedrawBanner();
    const int startShiftX = static_cast<int>(std::lround(42.0f * m_dpiScale));
    const int startShiftY = static_cast<int>(std::lround(-10.0f * m_dpiScale));
    SetWindowPos(m_bannerHwnd, HWND_TOPMOST, m_bannerTargetLeftPx + startShiftX,
                 m_bannerTargetTopPx + startShiftY, m_bannerGlass.WindowWidthPx(),
                 m_bannerGlass.WindowHeightPx(), SWP_NOACTIVATE | SWP_SHOWWINDOW);
    m_bannerGlass.Root().Opacity(0.0f);
    SetTimer(m_bannerHwnd, kTimerBannerAnim, 16, nullptr);
    SetTimer(m_bannerHwnd, kTimerBannerAutoHide, 5200, nullptr);
    m_bannerVisible = true;
}

void NotificationCenterWindow::StepBannerAnim() {
    if (!m_bannerVisible || !m_bannerHwnd) return;
    const SpringParams sp = SpringParams::FromResponse(0.22f, 0.84f);
    const bool moving = m_bannerSlide.Step(0.016f, sp, 0.004f);
    const float rem = 1.0f - m_bannerSlide.value;
    const int dx = static_cast<int>(std::lround(42.0f * rem * m_dpiScale));
    const int dy = static_cast<int>(std::lround(-10.0f * rem * m_dpiScale));
    SetWindowPos(m_bannerHwnd, HWND_TOPMOST, m_bannerTargetLeftPx + dx, m_bannerTargetTopPx + dy, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE);
    m_bannerGlass.Root().Opacity(mathx::Clamp(m_bannerSlide.value, 0.0f, 1.0f));
    if (!moving) {
        m_bannerGlass.Root().Opacity(1.0f);
        KillTimer(m_bannerHwnd, kTimerBannerAnim);
    }
}

void NotificationCenterWindow::HideBanner() {
    if (!m_bannerVisible) return;
    m_bannerVisible = false;
    m_bannerPointerOver = false;
    if (m_bannerHwnd) {
        KillTimer(m_bannerHwnd, kTimerBannerAutoHide);
        KillTimer(m_bannerHwnd, kTimerBannerAnim);
        ShowWindow(m_bannerHwnd, SW_HIDE);
    }
    m_bannerGlass.ReleaseSurfaces();
}

void NotificationCenterWindow::RedrawBanner() {
    const float s = m_dpiScale;
    const float wPx = m_bannerGlass.CardWidthPx();
    const float hPx = m_bannerGlass.CardHeightPx();
    const float rPx = std::round(20.0f * s);

    m_bannerGlass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        LiquidGlass::DrawGlassShell(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, m_theme.dark, s);

        winrt::com_ptr<ID2D1SolidColorBrush> textB, subB, accentB, closeBg, whiteB;
        ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
        D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
        sc.a *= 0.68f;
        ctx->CreateSolidColorBrush(sc, subB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f), accentB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.22f) : D2D1::ColorF(0, 0, 0, 0.14f), closeBg.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());

        // 左侧蓝色通知铃铛徽章
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(14.0f * s, 21.0f * s, 54.0f * s, 61.0f * s), 11.0f * s, 11.0f * s),
            accentB.get());
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(34.0f * s, 39.0f * s), 7.5f * s, 8.0f * s), whiteB.get());
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(24.0f * s, 44.0f * s, 44.0f * s, 47.5f * s), 1.8f * s, 1.8f * s),
            whiteB.get());

        // 应用名 + 标题 + 正文
        const std::wstring appHdr =
            (m_bannerItem.appName.empty() ? L"系统通知" : m_bannerItem.appName) + L" · 刚刚";
        if (m_bannerBodyFmt) {
            ctx->DrawTextW(appHdr.c_str(), static_cast<UINT32>(appHdr.size()), m_bannerBodyFmt.get(),
                           D2D1::RectF(64.0f * s, 12.0f * s, (kBannerW - 36.0f) * s, 29.0f * s), subB.get());
        }
        const std::wstring title = m_bannerItem.title.empty() ? L"新消息" : m_bannerItem.title;
        if (m_bannerTitleFmt) {
            ctx->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), m_bannerTitleFmt.get(),
                           D2D1::RectF(64.0f * s, 30.0f * s, (kBannerW - 22.0f) * s, 50.0f * s), textB.get());
        }
        if (m_bannerBodyFmt && !m_bannerItem.body.empty()) {
            ctx->DrawTextW(m_bannerItem.body.c_str(), static_cast<UINT32>(m_bannerItem.body.size()),
                           m_bannerBodyFmt.get(),
                           D2D1::RectF(64.0f * s, 50.0f * s, (kBannerW - 18.0f) * s, 74.0f * s), subB.get());
        }

        // 右上角关闭按钮 ×
        const float cx = (kBannerW - 18.0f) * s;
        const float cy = 18.0f * s;
        if (m_bannerHoverClose) {
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 9.0f * s, 9.0f * s), closeBg.get());
        }
        const float d = 3.5f * s;
        ctx->DrawLine(D2D1::Point2F(cx - d, cy - d), D2D1::Point2F(cx + d, cy + d), subB.get(), 1.4f * s);
        ctx->DrawLine(D2D1::Point2F(cx + d, cy - d), D2D1::Point2F(cx - d, cy + d), subB.get(), 1.4f * s);
    });
}

void NotificationCenterWindow::Redraw() {
    const float s = m_dpiScale;
    const float wPx = m_glass.CardWidthPx();
    const float hPx = m_glass.CardHeightPx();
    const float rPx = std::round(22.0f * s);

    SYSTEMTIME now{};
    GetLocalTime(&now);
    static const wchar_t* kDays[] = {L"星期日", L"星期一", L"星期二", L"星期三", L"星期四", L"星期五", L"星期六"};

    m_cardRects.clear();

    m_glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        winrt::com_ptr<ID2D1SolidColorBrush> outerB, innerB, cardBg, cardHover, textB, subB, accentB, redB,
            greenB, whiteB, trackB;
        ctx->CreateSolidColorBrush(m_theme.outerBorder.ToD2D(), outerB.put());
        ctx->CreateSolidColorBrush(m_theme.innerTop.ToD2D(), innerB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.08f) : D2D1::ColorF(0, 0, 0, 0.055f), cardBg.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.095f), cardHover.put());
        ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
        D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
        sc.a *= 0.64f;
        ctx->CreateSolidColorBrush(sc, subB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.94f), accentB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 69 / 255.0f, 58 / 255.0f, 0.95f), redB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(48 / 255.0f, 209 / 255.0f, 88 / 255.0f, 0.94f), greenB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), whiteB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.12f), trackB.put());

        LiquidGlass::DrawGlassShell(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, m_theme.dark, s);

        // 1. 顶部实时时间与日期头卡
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(14.0f * s, 14.0f * s, (kPanelW - 14.0f) * s, 82.0f * s), 12.0f * s,
                              12.0f * s),
            cardBg.get());
        wchar_t timeBuf[32]{};
        swprintf_s(timeBuf, L"%02u:%02u:%02u", now.wHour, now.wMinute, now.wSecond);
        if (m_bigClockFmt) {
            ctx->DrawTextW(timeBuf, static_cast<UINT32>(wcslen(timeBuf)), m_bigClockFmt.get(),
                           D2D1::RectF(24.0f * s, 18.0f * s, 190.0f * s, 54.0f * s), textB.get());
        }
        wchar_t dateBuf[64]{};
        swprintf_s(dateBuf, L"%u年%u月%u日 %s", now.wYear, now.wMonth, now.wDay,
                   kDays[std::clamp<int>(now.wDayOfWeek, 0, 6)]);
        if (m_smallLeadFmt) {
            ctx->DrawTextW(dateBuf, static_cast<UINT32>(wcslen(dateBuf)), m_smallLeadFmt.get(),
                           D2D1::RectF(24.0f * s, 56.0f * s, 210.0f * s, 76.0f * s), subB.get());
        }

        // 右上角：「刷新」与「全部清除」按钮（纯 MacDock 自有通知操作）
        const D2D1_RECT_F btnClear = D2D1::RectF(252.0f * s, 24.0f * s, (kPanelW - 22.0f) * s, 50.0f * s);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(btnClear, 8.0f * s, 8.0f * s),
                                  m_items.empty() ? trackB.get() : redB.get());
        if (m_centerFmt) {
            const wchar_t* clrTxt = L"全部清除";
            ctx->DrawTextW(clrTxt, static_cast<UINT32>(wcslen(clrTxt)), m_centerFmt.get(), btnClear,
                           m_items.empty() ? subB.get() : whiteB.get());
        }
        const D2D1_RECT_F btnRef = D2D1::RectF(202.0f * s, 24.0f * s, 246.0f * s, 50.0f * s);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(btnRef, 8.0f * s, 8.0f * s), cardHover.get());
        if (m_centerFmt) {
            ctx->DrawTextW(L"刷新", 2, m_centerFmt.get(), btnRef, textB.get());
        }

        // 2. 分段切换栏：「系统通知 (N)」 | 「小组件与便签」
        const D2D1_RECT_F segBar = D2D1::RectF(14.0f * s, 92.0f * s, (kPanelW - 14.0f) * s, 124.0f * s);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(segBar, 10.0f * s, 10.0f * s), cardBg.get());
        const float halfW = (kPanelW - 34.0f) * 0.5f;
        const D2D1_RECT_F seg0 = D2D1::RectF(17.0f * s, 95.0f * s, (17.0f + halfW) * s, 121.0f * s);
        const D2D1_RECT_F seg1 =
            D2D1::RectF((17.0f + halfW) * s, 95.0f * s, (kPanelW - 17.0f) * s, 121.0f * s);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(m_activeTab == 0 ? seg0 : seg1, 8.0f * s, 8.0f * s),
                                  accentB.get());
        if (m_centerFmt) {
            const std::wstring tab0 = L"通知中心 (" + std::to_wstring(m_items.size()) + L")";
            const wchar_t* tab1 = L"小组件与便签";
            ctx->DrawTextW(tab0.c_str(), static_cast<UINT32>(tab0.size()), m_centerFmt.get(), seg0,
                           m_activeTab == 0 ? whiteB.get() : textB.get());
            ctx->DrawTextW(tab1, static_cast<UINT32>(wcslen(tab1)), m_centerFmt.get(), seg1,
                           m_activeTab == 1 ? whiteB.get() : textB.get());
        }

        if (m_activeTab == 0) {
            // ---- 视图 0：100% MacDock 自有系统通知中心（列表 + 详情 + 单条/全部清除）----
            if (m_hasDetail) {
                const D2D1_RECT_F backBtn = D2D1::RectF(14.0f * s, 134.0f * s, 108.0f * s, 162.0f * s);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(backBtn, 8.0f * s, 8.0f * s), cardHover.get());
                if (m_centerFmt) {
                    const wchar_t* bk = L"← 返回列表";
                    ctx->DrawTextW(bk, static_cast<UINT32>(wcslen(bk)), m_centerFmt.get(), backBtn, textB.get());
                }
                const D2D1_RECT_F delBtn =
                    D2D1::RectF((kPanelW - 110.0f) * s, 134.0f * s, (kPanelW - 14.0f) * s, 162.0f * s);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(delBtn, 8.0f * s, 8.0f * s), redB.get());
                if (m_centerFmt) {
                    const wchar_t* dl = L"清除此通知";
                    ctx->DrawTextW(dl, static_cast<UINT32>(wcslen(dl)), m_centerFmt.get(), delBtn, whiteB.get());
                }

                const D2D1_RECT_F detailCard =
                    D2D1::RectF(14.0f * s, 172.0f * s, (kPanelW - 14.0f) * s, (kPanelH - 16.0f) * s);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(detailCard, 12.0f * s, 12.0f * s), cardBg.get());

                const std::wstring meta =
                    (m_detailItem.appName.empty() ? L"系统通知" : m_detailItem.appName) + L"  ·  " +
                    m_detailItem.timeText;
                if (m_smallLeadFmt) {
                    ctx->DrawTextW(meta.c_str(), static_cast<UINT32>(meta.size()), m_smallLeadFmt.get(),
                                   D2D1::RectF(26.0f * s, 184.0f * s, (kPanelW - 26.0f) * s, 204.0f * s),
                                   accentB.get());
                }
                if (m_titleFmt) {
                    ctx->DrawTextW(m_detailItem.title.c_str(), static_cast<UINT32>(m_detailItem.title.size()),
                                   m_titleFmt.get(),
                                   D2D1::RectF(26.0f * s, 208.0f * s, (kPanelW - 26.0f) * s, 234.0f * s),
                                   textB.get());
                }
                if (m_bodyFmt) {
                    const std::wstring body =
                        m_detailItem.body.empty() ? L"（该通知无附加正文）" : m_detailItem.body;
                    ctx->DrawTextW(body.c_str(), static_cast<UINT32>(body.size()), m_bodyFmt.get(),
                                   D2D1::RectF(26.0f * s, 240.0f * s, (kPanelW - 26.0f) * s,
                                               (kPanelH - 28.0f) * s),
                                   textB.get());
                }
            } else if (m_items.empty()) {
                const D2D1_RECT_F emptyRc =
                    D2D1::RectF(14.0f * s, 136.0f * s, (kPanelW - 14.0f) * s, 320.0f * s);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(emptyRc, 14.0f * s, 14.0f * s), cardBg.get());
                if (m_centerFmt) {
                    const wchar_t* e1 = L"暂无未读系统通知";
                    ctx->DrawTextW(e1, static_cast<UINT32>(wcslen(e1)), m_centerFmt.get(),
                                   D2D1::RectF(24.0f * s, 198.0f * s, (kPanelW - 24.0f) * s, 224.0f * s),
                                   textB.get());
                }
                if (m_smallFmt) {
                    const wchar_t* e2 =
                        L"MacDock 会实时接管并展示 Windows 系统通知\n无需打开原生系统通知侧栏，新消息到达时右上角自动横幅提醒";
                    ctx->DrawTextW(e2, static_cast<UINT32>(wcslen(e2)), m_smallFmt.get(),
                                   D2D1::RectF(28.0f * s, 230.0f * s, (kPanelW - 28.0f) * s, 290.0f * s),
                                   subB.get());
                }
            } else {
                const D2D1_RECT_F listClip =
                    D2D1::RectF(12.0f * s, 132.0f * s, (kPanelW - 12.0f) * s, (kPanelH - 14.0f) * s);
                ctx->PushAxisAlignedClip(listClip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

                float yDip = 136.0f - m_scrollDip;
                for (size_t i = 0; i < m_items.size(); ++i) {
                    const auto& it = m_items[i];
                    const float cardH = 82.0f;
                    const RectF rc{14.0f, yDip, kPanelW - 28.0f, cardH};
                    const RectF closeRc{rc.x + rc.w - 28.0f, rc.y + 8.0f, 20.0f, 20.0f};
                    if (yDip + cardH >= 130.0f && yDip <= kPanelH - 10.0f) {
                        const size_t visIdx = m_cardRects.size();
                        m_cardRects.push_back({it.id, i, rc, closeRc});
                        const bool hov = (static_cast<int>(visIdx) == m_hoverCard);
                        const D2D1_RECT_F dr =
                            D2D1::RectF(rc.x * s, rc.y * s, (rc.x + rc.w) * s, (rc.y + rc.h) * s);
                        ctx->FillRoundedRectangle(D2D1::RoundedRect(dr, 12.0f * s, 12.0f * s),
                                                  hov ? cardHover.get() : cardBg.get());

                        // 左侧应用色点
                        ctx->FillEllipse(
                            D2D1::Ellipse(D2D1::Point2F((rc.x + 14.0f) * s, (rc.y + 18.0f) * s), 4.0f * s,
                                          4.0f * s),
                            accentB.get());

                        const std::wstring appLbl = it.appName.empty() ? L"系统通知" : it.appName;
                        if (m_smallLeadFmt) {
                            ctx->DrawTextW(appLbl.c_str(), static_cast<UINT32>(appLbl.size()),
                                           m_smallLeadFmt.get(),
                                           D2D1::RectF((rc.x + 24.0f) * s, (rc.y + 8.0f) * s,
                                                       (rc.x + rc.w - 78.0f) * s, (rc.y + 26.0f) * s),
                                           subB.get());
                        }
                        if (m_smallFmt && !it.timeText.empty()) {
                            ctx->DrawTextW(it.timeText.c_str(), static_cast<UINT32>(it.timeText.size()),
                                           m_smallFmt.get(),
                                           D2D1::RectF((rc.x + rc.w - 78.0f) * s, (rc.y + 8.0f) * s,
                                                       (rc.x + rc.w - 30.0f) * s, (rc.y + 26.0f) * s),
                                           subB.get());
                        }
                        if (m_titleFmt) {
                            ctx->DrawTextW(it.title.c_str(), static_cast<UINT32>(it.title.size()),
                                           m_titleFmt.get(),
                                           D2D1::RectF((rc.x + 14.0f) * s, (rc.y + 28.0f) * s,
                                                       (rc.x + rc.w - 14.0f) * s, (rc.y + 48.0f) * s),
                                           textB.get());
                        }
                        if (m_bodyFmt && !it.body.empty()) {
                            ctx->DrawTextW(it.body.c_str(), static_cast<UINT32>(it.body.size()),
                                           m_bodyFmt.get(),
                                           D2D1::RectF((rc.x + 14.0f) * s, (rc.y + 49.0f) * s,
                                                       (rc.x + rc.w - 14.0f) * s, (rc.y + rc.h - 6.0f) * s),
                                           subB.get());
                        }

                        // 右上角单条清除按钮 ×
                        const float cx = (closeRc.x + closeRc.w * 0.5f) * s;
                        const float cy = (closeRc.y + closeRc.h * 0.5f) * s;
                        if (hov && m_hoverClose) {
                            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 9.0f * s, 9.0f * s),
                                             redB.get());
                        }
                        const float d = 3.2f * s;
                        ID2D1SolidColorBrush* xb = (hov && m_hoverClose) ? whiteB.get() : subB.get();
                        ctx->DrawLine(D2D1::Point2F(cx - d, cy - d), D2D1::Point2F(cx + d, cy + d), xb,
                                      1.4f * s);
                        ctx->DrawLine(D2D1::Point2F(cx + d, cy - d), D2D1::Point2F(cx - d, cy + d), xb,
                                      1.4f * s);
                    }
                    yDip += cardH + 8.0f;
                }

                ctx->PopAxisAlignedClip();
            }
        } else {
            // ---- 视图 1：月历 + CPU/内存仪表（修复完整字长）+ 可编辑快捷便签 ----
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(14.0f * s, 134.0f * s, (kPanelW - 14.0f) * s, 340.0f * s),
                                  12.0f * s, 12.0f * s),
                cardBg.get());
            wchar_t ymBuf[32]{};
            swprintf_s(ymBuf, L"%d年 %d月", m_calYear, m_calMonth);
            if (m_titleFmt) {
                ctx->DrawTextW(ymBuf, static_cast<UINT32>(wcslen(ymBuf)), m_titleFmt.get(),
                               D2D1::RectF(26.0f * s, 144.0f * s, 210.0f * s, 166.0f * s), textB.get());
            }
            if (m_centerFmt) {
                ctx->DrawTextW(L"<", 1, m_centerFmt.get(),
                               D2D1::RectF(272.0f * s, 142.0f * s, 298.0f * s, 166.0f * s), textB.get());
                ctx->DrawTextW(L">", 1, m_centerFmt.get(),
                               D2D1::RectF(302.0f * s, 142.0f * s, 328.0f * s, 166.0f * s), textB.get());
            }
            static const wchar_t* kWk[] = {L"日", L"一", L"二", L"三", L"四", L"五", L"六"};
            const float colW = (kPanelW - 44.0f) / 7.0f;
            for (int c = 0; c < 7; ++c) {
                if (m_smallFmt) {
                    ctx->DrawTextW(kWk[c], 1, m_smallFmt.get(),
                                   D2D1::RectF((22.0f + c * colW) * s, 170.0f * s,
                                               (22.0f + (c + 1) * colW) * s, 188.0f * s),
                                   subB.get());
                }
            }
            const int firstWd = FirstWeekdayOfMonth(m_calYear, m_calMonth);
            const int days = DaysInMonth(m_calYear, m_calMonth);
            for (int d = 1; d <= days; ++d) {
                const int cell = firstWd + (d - 1);
                const int r = cell / 7;
                const int c = cell % 7;
                const float x0 = (22.0f + c * colW) * s;
                const float y0 = (190.0f + r * 24.0f) * s;
                const bool isToday = (m_calYear == now.wYear && m_calMonth == now.wMonth && d == now.wDay);
                if (isToday) {
                    ctx->FillEllipse(
                        D2D1::Ellipse(D2D1::Point2F(x0 + colW * 0.5f * s, y0 + 11.0f * s), 10.5f * s,
                                      10.5f * s),
                        redB.get());
                }
                if (m_centerFmt) {
                    const std::wstring ds = std::to_wstring(d);
                    ctx->DrawTextW(ds.c_str(), static_cast<UINT32>(ds.size()), m_centerFmt.get(),
                                   D2D1::RectF(x0, y0, x0 + colW * s, y0 + 22.0f * s),
                                   isToday ? whiteB.get() : textB.get());
                }
            }

            // CPU / RAM 仪表（修复字符长度：使用 wcslen，不再截断「器」）
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(14.0f * s, 350.0f * s, (kPanelW - 14.0f) * s, 462.0f * s),
                                  12.0f * s, 12.0f * s),
                cardBg.get());
            DrawRingGauge(ctx, 96.0f * s, 402.0f * s, 30.0f * s, 5.5f * s, m_metrics.cpuPercent, trackB.get(),
                          accentB.get());
            DrawRingGauge(ctx, 256.0f * s, 402.0f * s, 30.0f * s, 5.5f * s, m_metrics.ramPercent, trackB.get(),
                          greenB.get());
            wchar_t cpuBuf[32]{}, ramBuf[32]{}, ramSub[48]{};
            swprintf_s(cpuBuf, L"%.0f%%", m_metrics.cpuPercent);
            swprintf_s(ramBuf, L"%.0f%%", m_metrics.ramPercent);
            swprintf_s(ramSub, L"内存 %.1f/%.0fGB", m_metrics.ramUsedGb, m_metrics.ramTotalGb);
            if (m_centerFmt) {
                ctx->DrawTextW(cpuBuf, static_cast<UINT32>(wcslen(cpuBuf)), m_centerFmt.get(),
                               D2D1::RectF(60.0f * s, 390.0f * s, 132.0f * s, 414.0f * s), textB.get());
                ctx->DrawTextW(ramBuf, static_cast<UINT32>(wcslen(ramBuf)), m_centerFmt.get(),
                               D2D1::RectF(220.0f * s, 390.0f * s, 292.0f * s, 414.0f * s), textB.get());
            }
            if (m_smallFmt) {
                const wchar_t* cpuLbl = L"CPU 处理器";
                ctx->DrawTextW(cpuLbl, static_cast<UINT32>(wcslen(cpuLbl)), m_smallFmt.get(),
                               D2D1::RectF(24.0f * s, 438.0f * s, 168.0f * s, 456.0f * s), subB.get());
                ctx->DrawTextW(ramSub, static_cast<UINT32>(wcslen(ramSub)), m_smallFmt.get(),
                               D2D1::RectF(180.0f * s, 438.0f * s, 332.0f * s, 456.0f * s), subB.get());
            }

            // 快捷便签
            const D2D1_RECT_F noteCard =
                D2D1::RectF(14.0f * s, 472.0f * s, (kPanelW - 14.0f) * s, (kPanelH - 14.0f) * s);
            ctx->FillRoundedRectangle(D2D1::RoundedRect(noteCard, 12.0f * s, 12.0f * s), cardBg.get());
            if (m_editingNote) {
                ctx->DrawRoundedRectangle(D2D1::RoundedRect(noteCard, 12.0f * s, 12.0f * s), accentB.get(),
                                          1.5f * s);
            }
            if (m_titleFmt) {
                const wchar_t* nt =
                    m_editingNote ? L"快捷便签（正在编辑，按 Esc 完成）" : L"快捷便签（点击编辑）";
                ctx->DrawTextW(nt, static_cast<UINT32>(wcslen(nt)), m_titleFmt.get(),
                               D2D1::RectF(26.0f * s, 480.0f * s, (kPanelW - 26.0f) * s, 502.0f * s),
                               textB.get());
            }
            if (m_bodyFmt) {
                const std::wstring textToDraw = m_editingNote ? (m_note + L"|") : m_note;
                ctx->DrawTextW(textToDraw.c_str(), static_cast<UINT32>(textToDraw.size()), m_bodyFmt.get(),
                               D2D1::RectF(26.0f * s, 506.0f * s, (kPanelW - 26.0f) * s,
                                           (kPanelH - 22.0f) * s),
                               textB.get());
            }
        }
    });
}

LRESULT CALLBACK NotificationCenterWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    NotificationCenterWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<NotificationCenterWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<NotificationCenterWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK NotificationCenterWindow::BannerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    NotificationCenterWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<NotificationCenterWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<NotificationCenterWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleBannerMessage(hwnd, msg, wParam, lParam)
                : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT NotificationCenterWindow::HandleBannerMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_TIMER:
            if (wParam == kTimerBannerAnim) {
                StepBannerAnim();
            } else if (wParam == kTimerBannerAutoHide) {
                if (!m_bannerPointerOver) HideBanner();
            }
            return 0;

        case WM_MOUSEMOVE: {
            if (!m_bannerPointerOver) {
                m_bannerPointerOver = true;
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
            }
            const float padDip = m_bannerGlass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            const bool hc = (lx >= kBannerW - 30.0f && lx <= kBannerW - 6.0f && ly >= 6.0f && ly <= 30.0f);
            if (hc != m_bannerHoverClose) {
                m_bannerHoverClose = hc;
                RedrawBanner();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            m_bannerPointerOver = false;
            if (m_bannerHoverClose) {
                m_bannerHoverClose = false;
                RedrawBanner();
            }
            SetTimer(hwnd, kTimerBannerAutoHide, 2200, nullptr);
            return 0;

        case WM_LBUTTONUP: {
            const float padDip = m_bannerGlass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            const bool hc = (lx >= kBannerW - 30.0f && lx <= kBannerW - 6.0f && ly >= 6.0f && ly <= 30.0f);
            HideBanner();
            if (!hc && m_onBannerClicked) m_onBannerClicked();
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT NotificationCenterWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) Hide();
            return 0;

        case WM_TIMER:
            if (wParam == kTimerTick && m_visible) {
                m_metrics = m_metricsSampler.SampleMetrics();
                if (m_activeTab == 0) RefreshNotifications();
                Redraw();
            }
            return 0;

        case WM_MOUSEWHEEL:
            if (m_activeTab == 0 && !m_hasDetail && !m_items.empty()) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                const float maxScroll = std::max(0.0f, static_cast<float>(m_items.size()) * 90.0f - 450.0f);
                m_scrollDip = mathx::Clamp(m_scrollDip - (delta > 0 ? 48.0f : -48.0f), 0.0f, maxScroll);
                Redraw();
            }
            return 0;

        case WM_MOUSEMOVE: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            int hc = -1;
            bool hcl = false;
            if (m_activeTab == 0 && !m_hasDetail) {
                for (size_t i = 0; i < m_cardRects.size(); ++i) {
                    if (m_cardRects[i].cardRect.Contains(lx, ly)) {
                        hc = static_cast<int>(i);
                        hcl = m_cardRects[i].closeRect.Contains(lx, ly);
                        break;
                    }
                }
            }
            if (hc != m_hoverCard || hcl != m_hoverClose) {
                m_hoverCard = hc;
                m_hoverClose = hcl;
                Redraw();
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;

            // 全部清除按钮
            if (lx >= 252.0f && lx <= kPanelW - 22.0f && ly >= 24.0f && ly <= 50.0f) {
                if (m_feed) m_feed->ClearAll();
                m_items.clear();
                m_hasDetail = false;
                m_scrollDip = 0.0f;
                Redraw();
                return 0;
            }
            // 刷新按钮
            if (lx >= 202.0f && lx <= 246.0f && ly >= 24.0f && ly <= 50.0f) {
                RefreshNotifications();
                Redraw();
                return 0;
            }
            // 分段切换
            if (ly >= 92.0f && ly <= 124.0f && lx >= 14.0f && lx <= kPanelW - 14.0f) {
                m_activeTab = (lx < kPanelW * 0.5f) ? 0 : 1;
                m_editingNote = false;
                m_hasDetail = false;
                Redraw();
                return 0;
            }

            if (m_activeTab == 0) {
                if (m_hasDetail) {
                    if (lx >= 14.0f && lx <= 108.0f && ly >= 134.0f && ly <= 162.0f) {
                        m_hasDetail = false;
                        Redraw();
                        return 0;
                    }
                    if (lx >= kPanelW - 110.0f && lx <= kPanelW - 14.0f && ly >= 134.0f && ly <= 162.0f) {
                        if (m_feed) m_feed->Dismiss(m_detailItem.id);
                        m_hasDetail = false;
                        RefreshNotifications();
                        Redraw();
                        return 0;
                    }
                } else {
                    for (const auto& c : m_cardRects) {
                        if (c.closeRect.Contains(lx, ly)) {
                            if (m_feed) m_feed->Dismiss(c.id);
                            RefreshNotifications();
                            Redraw();
                            return 0;
                        }
                        if (c.cardRect.Contains(lx, ly) && c.itemIndex < m_items.size()) {
                            m_detailItem = m_items[c.itemIndex];
                            m_hasDetail = true;
                            Redraw();
                            return 0;
                        }
                    }
                }
                return 0;
            }

            // Tab 1：月历翻页 & 便签编辑
            if (ly >= 138.0f && ly <= 170.0f && lx >= 270.0f && lx <= 300.0f) {
                if (--m_calMonth < 1) {
                    m_calMonth = 12;
                    --m_calYear;
                }
                Redraw();
                return 0;
            }
            if (ly >= 138.0f && ly <= 170.0f && lx >= 301.0f && lx <= 332.0f) {
                if (++m_calMonth > 12) {
                    m_calMonth = 1;
                    ++m_calYear;
                }
                Redraw();
                return 0;
            }
            m_editingNote = (lx >= 14.0f && lx <= kPanelW - 14.0f && ly >= 472.0f && ly <= kPanelH - 14.0f);
            Redraw();
            return 0;
        }

        case WM_IME_STARTCOMPOSITION:
            if (m_editingNote) {
                if (HIMC himc = ImmGetContext(hwnd)) {
                    COMPOSITIONFORM cf{};
                    cf.dwStyle = CFS_POINT;
                    cf.ptCurrentPos = {static_cast<LONG>((kShadowPad + 28.0f) * m_dpiScale),
                                       static_cast<LONG>((kShadowPad + 536.0f) * m_dpiScale)};
                    ImmSetCompositionWindow(himc, &cf);
                    ImmReleaseContext(hwnd, himc);
                }
            }
            break;

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                if (m_editingNote) {
                    m_editingNote = false;
                    Redraw();
                } else if (m_hasDetail) {
                    m_hasDetail = false;
                    Redraw();
                } else {
                    Hide();
                }
                return 0;
            }
            if (m_editingNote && wParam == VK_BACK && !m_note.empty()) {
                if (m_note.size() >= 2 && m_note.back() >= 0xDC00 && m_note.back() <= 0xDFFF &&
                    m_note[m_note.size() - 2] >= 0xD800 && m_note[m_note.size() - 2] <= 0xDBFF) {
                    m_note.pop_back();
                }
                m_note.pop_back();
                if (m_onNoteChanged) m_onNoteChanged(m_note);
                Redraw();
                return 0;
            }
            if (m_editingNote && wParam == 'V' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
                if (OpenClipboard(hwnd)) {
                    if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
                        if (const auto* wtxt = static_cast<const wchar_t*>(GlobalLock(hData))) {
                            for (size_t i = 0; wtxt[i] && m_note.size() < 500; ++i) {
                                if (wtxt[i] != L'\r' && (wtxt[i] >= 32 || wtxt[i] == L'\n')) {
                                    m_note.push_back(wtxt[i]);
                                }
                            }
                            GlobalUnlock(hData);
                        }
                    }
                    CloseClipboard();
                    if (m_onNoteChanged) m_onNoteChanged(m_note);
                    Redraw();
                }
                return 0;
            }
            if (m_editingNote && wParam == VK_RETURN && m_note.size() < 400) {
                m_note.push_back(L'\n');
                if (m_onNoteChanged) m_onNoteChanged(m_note);
                Redraw();
                return 0;
            }
            break;

        case WM_CHAR:
            if (m_editingNote) {
                const wchar_t ch = static_cast<wchar_t>(wParam);
                if (ch >= 32 && ch != 127 && m_note.size() < 400) {
                    m_note.push_back(ch);
                    if (m_onNoteChanged) m_onNoteChanged(m_note);
                    Redraw();
                }
                return 0;
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
